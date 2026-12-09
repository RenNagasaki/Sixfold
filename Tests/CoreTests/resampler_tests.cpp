#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "sixfold/resampler.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <random>
#include <vector>

namespace {

using sixfold::Resampler;

constexpr double kPi = 3.14159265358979323846;

std::vector<float> sine(double frequency, double rate, std::size_t frames, double amplitude = 0.5) {
    std::vector<float> out(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        out[i] = static_cast<float>(amplitude * std::sin(2.0 * kPi * frequency * static_cast<double>(i) / rate));
    }
    return out;
}

std::vector<float> noise(std::size_t frames, unsigned seed) {
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    std::vector<float> out(frames);
    for (float& v : out) {
        v = dist(rng);
    }
    return out;
}

// Pulls blocks of at most `block` output frames, feeding exactly the input each call requires.
// `ratioAt(producedFrames)` gives the ratio of the next call.
template <typename RatioAt>
std::vector<float> pull(Resampler& resampler, const std::vector<float>& input, std::size_t block, RatioAt ratioAt) {
    std::vector<float> output;
    std::vector<float> chunk(block);
    std::size_t consumed = 0;
    for (;;) {
        const double ratio = ratioAt(output.size());
        const std::size_t required = resampler.inputFramesRequired(block, ratio);
        if (consumed + required > input.size()) {
            break;
        }
        const float* in[] = {input.data() + consumed};
        float* out[] = {chunk.data()};
        resampler.process(in, required, out, block, ratio);
        consumed += required;
        output.insert(output.end(), chunk.begin(), chunk.end());
    }
    return output;
}

std::vector<float> pullConstant(Resampler& resampler, const std::vector<float>& input, std::size_t block,
                                double ratio) {
    return pull(resampler, input, block, [ratio](std::size_t) { return ratio; });
}

double maxStep(const std::vector<float>& signal, std::size_t from) {
    double result = 0.0;
    for (std::size_t i = from + 1; i < signal.size(); ++i) {
        result = std::max(result, std::fabs(static_cast<double>(signal[i]) - signal[i - 1]));
    }
    return result;
}

}

TEST_CASE("resampler reports 72 taps, 512 phases and 36 frames latency for ratios up to 1") {
    Resampler resampler(1);
    resampler.prepare(512, 1.0);
    CHECK(Resampler::kPhases == 512);
    CHECK(resampler.tapCount(1.0) == 72);
    CHECK(resampler.tapCount(0.5) == 72);
    CHECK(resampler.tapCount(2.0) == 144);
    CHECK(resampler.latencyFrames() == 36.0);
}

TEST_CASE("resampler delays an impulse by exactly latencyFrames at ratio 1") {
    Resampler resampler(1);
    resampler.prepare(256, 1.0);
    std::vector<float> input(4096, 0.0f);
    input[1000] = 1.0f;
    const std::vector<float> output = pullConstant(resampler, input, 256, 1.0);
    const auto peak = std::max_element(output.begin(), output.end());
    CHECK(static_cast<double>(peak - output.begin()) == 1000.0 + resampler.latencyFrames());
    CHECK(*peak == doctest::Approx(0.9).epsilon(0.01));
}

TEST_CASE("resampler at ratio 1 passes a 1 kHz sine with SNR >= 90 dB") {
    Resampler resampler(1);
    resampler.prepare(512, 1.0);
    const std::vector<float> input = sine(1000.0, 48000.0, 96000);
    const std::vector<float> output = pullConstant(resampler, input, 512, 1.0);
    const auto latency = static_cast<std::size_t>(resampler.latencyFrames());
    REQUIRE(output.size() > 90000);
    double signal = 0.0;
    double error = 0.0;
    for (std::size_t n = 4 * latency; n < output.size(); ++n) {
        const double reference = input[n - latency];
        signal += reference * reference;
        error += (output[n] - reference) * (output[n] - reference);
    }
    const double snrDb = 10.0 * std::log10(signal / error);
    MESSAGE("SNR at ratio 1: " << snrDb << " dB");
    CHECK(snrDb >= 90.0);
}

TEST_CASE("resampler 44.1 -> 48 kHz keeps a 1 kHz sine at 1 kHz with THD+N <= -80 dB") {
    const double ratio = 44100.0 / 48000.0;
    Resampler resampler(1);
    resampler.prepare(480, ratio);
    const std::vector<float> input = sine(1000.0, 44100.0, 44100 * 3);
    const std::vector<float> output = pullConstant(resampler, input, 480, ratio);
    const std::size_t start = 24000;
    const std::size_t length = 96000;
    REQUIRE(output.size() >= start + length);

    double sinSum = 0.0;
    double cosSum = 0.0;
    for (std::size_t n = 0; n < length; ++n) {
        const double phase = 2.0 * kPi * 1000.0 * static_cast<double>(n) / 48000.0;
        sinSum += output[start + n] * std::sin(phase);
        cosSum += output[start + n] * std::cos(phase);
    }
    const double a = 2.0 * sinSum / static_cast<double>(length);
    const double b = 2.0 * cosSum / static_cast<double>(length);
    double fundamental = 0.0;
    double residual = 0.0;
    for (std::size_t n = 0; n < length; ++n) {
        const double phase = 2.0 * kPi * 1000.0 * static_cast<double>(n) / 48000.0;
        const double fit = a * std::sin(phase) + b * std::cos(phase);
        fundamental += fit * fit;
        residual += (output[start + n] - fit) * (output[start + n] - fit);
    }
    const double thdnDb = 10.0 * std::log10(residual / fundamental);

    double firstCrossing = -1.0;
    double lastCrossing = -1.0;
    int crossings = 0;
    for (std::size_t n = start + 1; n < start + length; ++n) {
        if (output[n - 1] < 0.0f && output[n] >= 0.0f) {
            const double at = static_cast<double>(n - 1) + output[n - 1] / (output[n - 1] - output[n]);
            if (firstCrossing < 0.0) {
                firstCrossing = at;
            }
            lastCrossing = at;
            ++crossings;
        }
    }
    const double frequency = static_cast<double>(crossings - 1) * 48000.0 / (lastCrossing - firstCrossing);

    MESSAGE("44.1 -> 48 kHz: f = " << frequency << " Hz, THD+N = " << thdnDb << " dB");
    CHECK(std::fabs(frequency - 1000.0) <= 0.1);
    CHECK(std::sqrt(a * a + b * b) == doctest::Approx(0.5).epsilon(0.001));
    CHECK(thdnDb <= -80.0);
}

TEST_CASE("resampler output is bit-identical for any output block split at a constant ratio") {
    const double ratio = 0.919;
    const std::vector<float> input = noise(4000, 3);
    const std::size_t total = 3996;

    Resampler single(1);
    single.prepare(total, ratio);
    std::vector<float> reference(total);
    const std::size_t required = single.inputFramesRequired(total, ratio);
    REQUIRE(required <= input.size());
    const float* in[] = {input.data()};
    float* out[] = {reference.data()};
    single.process(in, required, out, total, ratio);

    for (std::size_t block : {std::size_t{1}, std::size_t{7}, std::size_t{64}, std::size_t{333}}) {
        CAPTURE(block);
        Resampler split(1);
        split.prepare(block, ratio);
        std::vector<float> output(total);
        std::size_t produced = 0;
        std::size_t consumed = 0;
        while (produced < total) {
            const std::size_t frames = std::min(block, total - produced);
            const std::size_t need = split.inputFramesRequired(frames, ratio);
            const float* blockIn[] = {input.data() + consumed};
            float* blockOut[] = {output.data() + produced};
            split.process(blockIn, need, blockOut, frames, ratio);
            consumed += need;
            produced += frames;
        }
        CHECK(consumed == required);
        CHECK(std::memcmp(output.data(), reference.data(), total * sizeof(float)) == 0);
    }
}

TEST_CASE("resampler processes all channels identically") {
    const std::vector<float> left = noise(2000, 5);
    std::vector<float> right(left.size());
    for (std::size_t i = 0; i < left.size(); ++i) {
        right[i] = -0.5f * left[i];
    }
    Resampler stereo(2);
    stereo.prepare(1500, 1.25);
    const std::size_t required = stereo.inputFramesRequired(1500, 1.25);
    std::vector<float> outLeft(1500);
    std::vector<float> outRight(1500);
    const float* in[] = {left.data(), right.data()};
    float* out[] = {outLeft.data(), outRight.data()};
    stereo.process(in, required, out, 1500, 1.25);

    Resampler mono(1);
    mono.prepare(1500, 1.25);
    std::vector<float> monoOut(1500);
    const float* monoIn[] = {left.data()};
    float* monoOutChannels[] = {monoOut.data()};
    mono.process(monoIn, required, monoOutChannels, 1500, 1.25);

    CHECK(std::memcmp(outLeft.data(), monoOut.data(), monoOut.size() * sizeof(float)) == 0);
    std::size_t mismatches = 0;
    for (std::size_t i = 0; i < outRight.size(); ++i) {
        if (outRight[i] != -0.5f * outLeft[i]) {
            ++mismatches;
        }
    }
    CHECK(mismatches == 0);
}

TEST_CASE("resampler 500 ppm ratio steps stay within the sine's own maximum step + 1 %") {
    const std::vector<float> input = sine(1000.0, 48000.0, 96000);
    for (double base : {1.0, 44100.0 / 48000.0}) {
        CAPTURE(base);
        // The output sine runs at 1 kHz * ratio; amplitude 0.5 gives a largest step of 2 * 0.5 * sin(w / 2).
        const double sineStep = std::sin(kPi * 1000.0 * base * 1.0005 / 48000.0);
        Resampler resampler(1);
        resampler.prepare(64, base * 1.0005);
        const std::vector<float> output = pull(resampler, input, 64, [base](std::size_t produced) {
            const std::size_t phase = (produced / 6400) % 2;
            return phase == 0 ? base : base * 1.0005;
        });
        REQUIRE(output.size() > 64000);
        const double step = maxStep(output, 1024);
        MESSAGE("ratio " << base << ": max step " << step << " vs sine step " << sineStep);
        CHECK(step <= sineStep * 1.01);
    }
}

TEST_CASE("resampler maxOutputFrames is the exact inverse of inputFramesRequired over 10^5 random calls") {
    Resampler resampler(1);
    resampler.prepare(16, Resampler::kMaxRatio);
    const std::vector<float> input = noise(80, 7);
    std::vector<float> output(16);
    std::mt19937_64 rng(9);
    std::uniform_real_distribution<double> ratios(Resampler::kMinRatio, Resampler::kMaxRatio);
    std::uniform_int_distribution<std::size_t> available(0, 4096);
    std::uniform_int_distribution<std::size_t> frames(0, 16);
    std::size_t violations = 0;
    for (int call = 0; call < 100000; ++call) {
        const double ratio = ratios(rng);
        const std::size_t avail = available(rng);
        const std::size_t n = resampler.maxOutputFrames(avail, ratio);
        if (resampler.inputFramesRequired(n, ratio) > avail || resampler.inputFramesRequired(n + 1, ratio) <= avail) {
            ++violations;
        }
        const std::size_t count = frames(rng);
        const std::size_t need = resampler.inputFramesRequired(count, ratio);
        const float* in[] = {input.data()};
        float* out[] = {output.data()};
        resampler.process(in, need, out, count, ratio);
    }
    CHECK(violations == 0);
}

TEST_CASE("resampler consumes in total what one call for all frames requires") {
    const double ratio = 1.37;
    Resampler whole(1);
    whole.prepare(5000, ratio);
    const std::size_t expected = whole.inputFramesRequired(5000, ratio);

    Resampler split(1);
    split.prepare(97, ratio);
    const std::vector<float> input = noise(expected, 13);
    std::vector<float> output(97);
    std::mt19937 rng(21);
    std::uniform_int_distribution<std::size_t> blocks(0, 97);
    std::size_t produced = 0;
    std::size_t consumed = 0;
    while (produced < 5000) {
        const std::size_t count = std::min(blocks(rng), 5000 - produced);
        const std::size_t need = split.inputFramesRequired(count, ratio);
        const float* in[] = {input.data() + consumed};
        float* out[] = {output.data()};
        split.process(in, need, out, count, ratio);
        consumed += need;
        produced += count;
    }
    CHECK(consumed == expected);
    CHECK(expected == 6849);
}

TEST_CASE("resampler reset restores the initial state") {
    const std::vector<float> input = noise(3000, 17);
    Resampler resampler(1);
    resampler.prepare(500, 1.1);
    const std::vector<float> first = pullConstant(resampler, input, 500, 1.1);
    resampler.reset();
    const std::vector<float> second = pullConstant(resampler, input, 500, 1.1);
    REQUIRE(first.size() == 2500);
    CHECK(first == second);
}

TEST_CASE("resampler process does not allocate") {
    Resampler resampler(8);
    resampler.prepare(512, 4.0);
    std::vector<std::vector<float>> in(8, std::vector<float>(2100, 0.25f));
    std::vector<std::vector<float>> out(8, std::vector<float>(512));
    const float* inChannels[8];
    float* outChannels[8];
    for (std::size_t c = 0; c < 8; ++c) {
        inChannels[c] = in[c].data();
        outChannels[c] = out[c].data();
    }
    sixfold::test::AllocationScope scope;
    for (double ratio : {0.25, 1.0, 1.002, 4.0}) {
        const std::size_t need = resampler.inputFramesRequired(512, ratio);
        resampler.process(inChannels, need, outChannels, 512, ratio);
    }
    CHECK(scope.allocations() == 0);
    CHECK(scope.deallocations() == 0);
}
