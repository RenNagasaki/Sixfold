#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "sixfold/test_tone.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace {

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;

using Outputs = std::array<std::vector<float>, 6>;

void render(sixfold::TestTone& tone, Outputs& out, std::size_t frames, std::size_t block = 256) {
    const std::size_t offset = out[0].size();
    for (std::vector<float>& channel : out) {
        channel.resize(offset + frames);
    }
    for (std::size_t start = 0; start < frames; start += block) {
        float* dest[6];
        for (int c = 0; c < 6; ++c) {
            dest[c] = out[c].data() + offset + start;
        }
        tone.process(dest, std::min(block, frames - start));
    }
}

double rms(const std::vector<float>& s, std::size_t from, std::size_t count) {
    double sum = 0.0;
    for (std::size_t i = from; i < from + count; ++i) {
        sum += static_cast<double>(s[i]) * s[i];
    }
    return std::sqrt(sum / static_cast<double>(count));
}

bool zeroFrom(const std::vector<float>& s, std::size_t from) {
    return std::all_of(s.begin() + static_cast<std::ptrdiff_t>(from), s.end(), [](float v) { return v == 0.0f; });
}

float maxStep(const std::vector<float>& s) {
    float step = 0.0f;
    for (std::size_t i = 1; i < s.size(); ++i) {
        step = std::max(step, std::fabs(s[i] - s[i - 1]));
    }
    return step;
}

double toneStep(double hz) {
    return sixfold::TestTone::kRms * std::sqrt(2.0) * 2.0 * std::sin(kPi * hz / kRate);
}

}

TEST_CASE("test tone is -20 dBFS RMS on the selected channel only") {
    for (int channel = 0; channel < 6; ++channel) {
        CAPTURE(channel);
        sixfold::TestTone tone;
        tone.prepare(kRate);
        tone.setChannel(channel);
        Outputs out;
        render(tone, out, 4800 + 48000);
        CHECK(std::fabs(rms(out[channel], 4800, 48000) / 0.1 - 1.0) <= 0.01);
        for (int other = 0; other < 6; ++other) {
            if (other != channel) {
                CHECK(zeroFrom(out[other], 0));
            }
        }
    }
}

TEST_CASE("test tone frequencies: 1 kHz on mains, 50 Hz on LFE") {
    sixfold::TestTone tone;
    tone.prepare(kRate);
    tone.setChannel(sixfold::TestTone::kLfeChannel);
    Outputs out;
    render(tone, out, 48000);
    CHECK(maxStep(out[3]) <= toneStep(50.0) * 1.0001);
    CHECK(maxStep(out[3]) >= toneStep(50.0) * 0.99);

    tone.setChannel(0);
    render(tone, out, 48000);
    const std::vector<float> left(out[0].begin() + 60000, out[0].end());
    CHECK(maxStep(left) <= toneStep(1000.0) * 1.0001);
    CHECK(maxStep(left) >= toneStep(1000.0) * 0.99);
}

TEST_CASE("test tone off gives exact zeros, also after a fade-out") {
    sixfold::TestTone tone;
    tone.prepare(kRate);
    Outputs out;
    render(tone, out, 4800);
    for (const std::vector<float>& channel : out) {
        CHECK(zeroFrom(channel, 0));
    }
    tone.setChannel(2);
    render(tone, out, 4800);
    tone.setChannel(sixfold::TestTone::kOff);
    render(tone, out, 4800);
    CHECK(zeroFrom(out[2], 9600 + 960));
    CHECK(tone.soundingChannel() == sixfold::TestTone::kOff);
}

TEST_CASE("test tone channel switches never step more than the tone itself") {
    const double limit = toneStep(1000.0) * 1.01;
    sixfold::TestTone tone;
    tone.prepare(kRate);
    Outputs out;
    const int sequence[] = {0, 1, 4, 4, 5, 2, 0, -1, 1, 0, 2};
    std::size_t frames = 37;
    for (int channel : sequence) {
        tone.setChannel(channel);
        render(tone, out, frames, 61);
        frames = frames * 3 % 2000 + 100;
    }
    tone.setChannel(4);
    render(tone, out, 3000, 61);
    for (int channel : {0, 1, 2, 4, 5}) {
        CAPTURE(channel);
        CHECK(maxStep(out[channel]) <= limit);
    }
    CHECK(maxStep(out[3]) == 0.0f);
    for (int channel : {0, 1, 2, 5}) {
        CHECK(zeroFrom(out[channel], out[channel].size() - 1000));
    }
    CHECK(tone.soundingChannel() == 4);
}

TEST_CASE("test tone switch fades the old channel out before the new one starts") {
    sixfold::TestTone tone;
    tone.prepare(kRate);
    Outputs out;
    tone.setChannel(0);
    render(tone, out, 4800);
    tone.setChannel(1);
    render(tone, out, 4800);
    std::size_t lastLeft = 0;
    std::size_t firstRight = out[1].size();
    for (std::size_t i = 0; i < out[0].size(); ++i) {
        if (out[0][i] != 0.0f) {
            lastLeft = i;
        }
        if (out[1][i] != 0.0f && firstRight == out[1].size()) {
            firstRight = i;
        }
    }
    CHECK(lastLeft < firstRight);
    CHECK(lastLeft <= 4800 + 960);
    CHECK(firstRight <= 4800 + 960 + 2);
}

TEST_CASE("test tone process does not allocate") {
    sixfold::TestTone tone;
    tone.prepare(kRate);
    std::vector<float> buffers(6 * 512);
    float* dest[6];
    for (int c = 0; c < 6; ++c) {
        dest[c] = buffers.data() + c * 512;
    }
    sixfold::test::AllocationScope scope;
    for (int i = 0; i < 20; ++i) {
        tone.setChannel(i % 7 - 1);
        tone.process(dest, 512);
    }
    CHECK(scope.allocations() == 0);
    CHECK(scope.deallocations() == 0);
}
