#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "sixfold/channel_calibration.hpp"
#include "sixfold/smoothed_value.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <random>
#include <vector>

namespace {

using sixfold::ChannelCalibration;

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;
constexpr std::size_t kChannels = ChannelCalibration::kChannels;

using Signal = std::array<std::vector<float>, kChannels>;
using Values = std::array<float, kChannels>;

struct Change {
    std::size_t frame;
    Values trimDb;
    Values delayMs;
};

Values all(float value) {
    Values v;
    v.fill(value);
    return v;
}

Signal constant(std::size_t length, float value) {
    Signal s;
    for (std::vector<float>& channel : s) {
        channel.assign(length, value);
    }
    return s;
}

Signal sine(std::size_t length, double hz, double amplitude, double rate = kRate) {
    Signal s;
    for (std::vector<float>& channel : s) {
        channel.resize(length);
        for (std::size_t n = 0; n < length; ++n) {
            channel[n] = static_cast<float>(amplitude * std::sin(2.0 * kPi * hz * static_cast<double>(n) / rate));
        }
    }
    return s;
}

struct Run {
    Signal out;
    std::vector<std::size_t> taps;
    std::vector<std::size_t> maxTaps;
    std::uint64_t allocations = 0;
};

// Applies each change before the block starting at its frame; records delayFrames(0) and maxDelayFrames per block.
Run run(ChannelCalibration& cal, const Signal& in, std::size_t block, const std::vector<Change>& changes) {
    Run r;
    r.out = in;
    const std::size_t length = in[0].size();
    r.taps.reserve(length / block + 1);
    r.maxTaps.reserve(length / block + 1);
    for (const Change& change : changes) {
        REQUIRE(change.frame % block == 0);
    }
    sixfold::test::AllocationScope scope;
    for (std::size_t start = 0; start < length; start += block) {
        for (const Change& change : changes) {
            if (change.frame == start) {
                cal.set(change.trimDb.data(), change.delayMs.data());
            }
        }
        const std::size_t count = std::min(block, length - start);
        float* channels[kChannels];
        for (std::size_t c = 0; c < kChannels; ++c) {
            channels[c] = r.out[c].data() + start;
        }
        cal.process(channels, count);
        r.taps.push_back(cal.delayFrames(0));
        r.maxTaps.push_back(cal.maxDelayFrames());
    }
    r.allocations = scope.allocations() + scope.deallocations();
    return r;
}

double maxStep(const std::vector<float>& s, std::size_t from, std::size_t to) {
    double worst = 0.0;
    for (std::size_t n = std::max<std::size_t>(from, 1); n < to; ++n) {
        worst = std::max(worst, std::fabs(static_cast<double>(s[n]) - s[n - 1]));
    }
    return worst;
}

double crossfadeGain(std::size_t position, std::size_t length) {
    return 0.5 - 0.5 * std::cos(kPi * static_cast<double>(position) / static_cast<double>(length));
}

void checkImpulseDelay(double rate, float delayMs, std::size_t expectedFrames) {
    CAPTURE(rate);
    ChannelCalibration cal;
    cal.prepare(rate, 512);
    cal.set(all(0.0f).data(), all(delayMs).data());
    const std::size_t length = 4096;
    Signal in = constant(length, 0.0f);
    for (std::vector<float>& channel : in) {
        channel[0] = 1.0f;
    }
    const Run r = run(cal, in, 512, {});
    for (std::size_t c = 0; c < kChannels; ++c) {
        CAPTURE(c);
        std::size_t mismatches = 0;
        for (std::size_t n = 0; n < length; ++n) {
            const float expected = n == expectedFrames ? 1.0f : 0.0f;
            mismatches += r.out[c][n] != expected ? 1 : 0;
        }
        CHECK(mismatches == 0);
        CHECK(cal.delayFrames(c) == expectedFrames);
    }
}

}

TEST_CASE("channel calibration trim settles at 10^(dB/20) after smoothing and clamps to +-12 dB") {
    ChannelCalibration cal;
    cal.prepare(kRate, 512);
    const std::size_t change = 512;
    const std::size_t length = change + 4800;
    const Signal in = constant(length, 0.5f);
    const Values trims{6.0f, -12.0f, 20.0f, -30.0f, std::numeric_limits<float>::quiet_NaN(), 0.0f};

    const Run r = run(cal, in, 512, {{change, trims, all(0.0f)}});
    CHECK(r.out[0][change - 1] == 0.5f);
    CHECK(r.out[0][change] > 0.5f);
    CHECK(r.out[0][change] < 0.5f * 1.01f);
    const std::array<double, kChannels> expected{0.5 * 1.99526, 0.5 * 0.251189, 0.5 * 3.98107,
                                                 0.5 * 0.251189, 0.5,           0.5};
    for (std::size_t c = 0; c < kChannels; ++c) {
        CAPTURE(c);
        CHECK(std::fabs(static_cast<double>(r.out[c][length - 1]) - expected[c]) <= 1e-5);
    }
}

TEST_CASE("channel calibration delay 10 ms shifts an impulse by exactly 480 frames at 48 kHz, 441 at 44.1 kHz") {
    checkImpulseDelay(48000.0, 10.0f, 480);
    checkImpulseDelay(44100.0, 10.0f, 441);
}

TEST_CASE("channel calibration delay 30 ms at 96 kHz reaches the 2880-frame capacity limit without overflow") {
    ChannelCalibration cal;
    cal.prepare(96000.0, 512);
    CHECK(cal.capacityFrames() == 2880 + 512);
    Values delays = all(30.0f);
    delays[5] = 45.0f;
    cal.set(all(0.0f).data(), delays.data());
    const std::size_t length = 5000;
    Signal in = constant(length, 0.0f);
    for (std::vector<float>& channel : in) {
        channel[0] = 1.0f;
        channel[1000] = -0.5f;
    }
    const Run r = run(cal, in, 512, {});
    for (std::size_t c = 0; c < kChannels; ++c) {
        CAPTURE(c);
        std::size_t mismatches = 0;
        for (std::size_t n = 0; n < length; ++n) {
            const float expected = n == 2880 ? 1.0f : n == 3880 ? -0.5f : 0.0f;
            mismatches += r.out[c][n] != expected ? 1 : 0;
        }
        CHECK(mismatches == 0);
        CHECK(cal.delayFrames(c) == 2880);
    }
    CHECK(cal.maxDelayFrames() == 2880);
}

TEST_CASE("channel calibration at trim 0 and delay 0 is a bitwise identity over random blocks") {
    std::mt19937 random(7);
    std::uniform_real_distribution<float> sample(-1.0f, 1.0f);
    std::uniform_int_distribution<std::size_t> blockSize(1, 512);
    const std::size_t length = 20000;
    Signal noise;
    for (std::vector<float>& channel : noise) {
        channel.resize(length);
        for (float& v : channel) {
            v = sample(random);
        }
    }

    auto checkIdentity = [&](ChannelCalibration& cal) {
        Signal out = noise;
        for (std::size_t start = 0; start < length;) {
            const std::size_t count = std::min(blockSize(random), length - start);
            float* channels[kChannels];
            for (std::size_t c = 0; c < kChannels; ++c) {
                channels[c] = out[c].data() + start;
            }
            cal.process(channels, count);
            start += count;
        }
        for (std::size_t c = 0; c < kChannels; ++c) {
            CAPTURE(c);
            CHECK(out[c] == noise[c]);
        }
    };

    ChannelCalibration fresh;
    fresh.prepare(kRate, 512);
    checkIdentity(fresh);

    ChannelCalibration returned;
    returned.prepare(kRate, 512);
    const Signal warmup = sine(14400, 440.0, 0.5);
    run(returned, warmup, 480, {{0, all(3.0f), all(1.0f)}, {4800, all(0.0f), all(0.0f)}});
    CHECK(returned.maxDelayFrames() == 0);
    checkIdentity(returned);
}

TEST_CASE("channel calibration applies values set before the first process without ramp or crossfade") {
    ChannelCalibration cal;
    cal.prepare(kRate, 512);
    Values trims = all(0.0f);
    trims[0] = 6.0f;
    Values delays = all(0.0f);
    delays[0] = 1.0f;
    cal.set(trims.data(), delays.data());
    const Run r = run(cal, constant(2048, 0.5f), 512, {});
    const float settled = static_cast<float>(0.5 * std::pow(10.0, 6.0 / 20.0));
    CHECK(std::all_of(r.out[0].begin(), r.out[0].begin() + 48, [](float v) { return v == 0.0f; }));
    CHECK(std::all_of(r.out[0].begin() + 48, r.out[0].end(), [&](float v) { return v == settled; }));
    CHECK(std::all_of(r.out[1].begin(), r.out[1].end(), [](float v) { return v == 0.5f; }));
}

TEST_CASE("channel calibration live delay change crossfades without a click and ends bitwise on the new tap") {
    ChannelCalibration cal;
    cal.prepare(kRate, 512);
    CHECK(cal.crossfadeFrames() == 960);
    const std::size_t change = 5120;
    const std::size_t tap = 252;
    const std::size_t length = change + 960 + 2048;
    const Signal in = sine(length, 1000.0, 0.5);

    const Run r = run(cal, in, 512, {{change, all(0.0f), all(5.25f)}});
    CHECK(r.allocations == 0);
    CHECK(cal.delayFrames(0) == tap);

    std::vector<float> instant(length);
    for (std::size_t n = 0; n < length; ++n) {
        instant[n] = n < change ? in[0][n] : in[0][n - tap];
    }
    const double instantStep = maxStep(instant, change - 1, change + 960 + 1);
    const double sineStep = 2.0 * 0.5 * std::sin(kPi / 48.0);
    MESSAGE("crossfade max step " << maxStep(r.out[0], change - 1, change + 960 + 1) << ", instant switch "
                                  << instantStep);
    for (std::size_t c = 0; c < kChannels; ++c) {
        CAPTURE(c);
        const double step = maxStep(r.out[c], change - 1, change + 960 + 1);
        CHECK(step <= 0.0654 + 1e-3);
        CHECK(step <= sineStep + 1e-3);
        std::size_t mismatches = 0;
        for (std::size_t n = change + 960; n < length; ++n) {
            mismatches += r.out[c][n] != in[c][n - tap] ? 1 : 0;
        }
        CHECK(mismatches == 0);
    }
    CHECK(instantStep > 0.5);
}

TEST_CASE("channel calibration delay change during a crossfade waits for it, latest wins") {
    const std::size_t length = 9216;
    const Signal in = sine(length, 997.0, 0.5);
    const std::vector<Change> changes{
        {5120, all(0.0f), all(5.25f)}, {5376, all(0.0f), all(10.5f)}, {5632, all(0.0f), all(20.25f)}};

    ChannelCalibration single;
    single.prepare(kRate, 512);
    const Run r = run(single, in, 1, changes);
    ChannelCalibration blocked;
    blocked.prepare(kRate, 512);
    const Run b = run(blocked, in, 256, changes);

    CHECK(std::find(r.taps.begin(), r.taps.end(), 504) == r.taps.end());
    std::size_t wrongTaps = 0;
    for (std::size_t n = 5120; n < length; ++n) {
        wrongTaps += r.taps[n] != (n < 6079 ? 252u : 972u) ? 1 : 0;
    }
    CHECK(wrongTaps == 0);
    CHECK(r.maxTaps[5200] == 252);
    CHECK(r.maxTaps[5632] == 972);

    for (std::size_t c = 0; c < kChannels; ++c) {
        CAPTURE(c);
        CHECK(r.out[c] == b.out[c]);
    }
    const std::vector<float>& x = in[0];
    const std::vector<float>& y = r.out[0];
    CHECK(y[6080] == x[6080 - 252]);
    CHECK(y[6081] != x[6081 - 252]);
    const std::size_t mid = 6080 + 480;
    CHECK(std::fabs(static_cast<double>(y[mid]) - (0.5 * x[mid - 252] + 0.5 * x[mid - 972])) <= 1e-6);
    std::size_t mismatches = 0;
    for (std::size_t n = 7040; n < length; ++n) {
        mismatches += y[n] != x[n - 972] ? 1 : 0;
    }
    CHECK(mismatches == 0);
}

TEST_CASE("channel calibration re-sending the settled delay starts no crossfade") {
    const std::size_t length = 10240;
    const Signal in = sine(length, 997.0, 0.5);

    ChannelCalibration resent;
    resent.prepare(kRate, 512);
    const Run a = run(resent, in, 256,
                      {{5120, all(0.0f), all(5.25f)}, {7168, all(0.0f), all(5.25f)}, {7424, all(0.0f), all(10.5f)}});
    ChannelCalibration plain;
    plain.prepare(kRate, 512);
    const Run b = run(plain, in, 256, {{5120, all(0.0f), all(5.25f)}, {7424, all(0.0f), all(10.5f)}});

    for (std::size_t c = 0; c < kChannels; ++c) {
        CAPTURE(c);
        CHECK(a.out[c] == b.out[c]);
    }
    std::size_t mismatches = 0;
    for (std::size_t n = 7424 + 960; n < length; ++n) {
        mismatches += a.out[0][n] != in[0][n - 504] ? 1 : 0;
    }
    CHECK(mismatches == 0);
}

TEST_CASE("channel calibration maxDelayFrames includes the crossfade source tap") {
    ChannelCalibration cal;
    cal.prepare(kRate, 512);
    CHECK(cal.maxDelayFrames() == 0);
    cal.set(all(0.0f).data(), all(30.0f).data());
    const Signal in = sine(4096, 440.0, 0.5);

    const Run r = run(cal, in, 1, {{512, all(0.0f), all(0.0f)}});
    CHECK(r.maxTaps[511] == 1440);
    CHECK(r.taps[511] == 1440);
    std::size_t wrong = 0;
    for (std::size_t n = 512; n < in[0].size(); ++n) {
        wrong += r.maxTaps[n] != (n < 512 + 959 ? 1440u : 0u) ? 1 : 0;
        wrong += r.taps[n] != 0 ? 1 : 0;
    }
    CHECK(wrong == 0);
}

TEST_CASE("channel calibration trim smoothing and delay crossfade at once match gain(n) * crossfade(n)") {
    ChannelCalibration cal;
    cal.prepare(kRate, 512);
    const std::size_t change = 4800;
    const std::size_t tap = 252;
    const std::size_t length = change + 4800;
    const Signal in = sine(length, 997.0, 0.5);
    Values trims = all(0.0f);
    trims[0] = 6.0f;
    Values delays = all(0.0f);
    delays[0] = 5.25f;

    const Run r = run(cal, in, 64, {{change, trims, delays}});
    sixfold::SmoothedValue gain;
    gain.prepare(kRate);
    gain.setImmediate(1.0);
    gain.setTarget(std::pow(10.0, 6.0 / 20.0));
    const std::vector<float>& x = in[0];
    double worst = 0.0;
    for (std::size_t n = change; n < length; ++n) {
        const std::size_t k = n - change;
        double faded = x[n - tap];
        if (k < 960) {
            const double f = crossfadeGain(k, 960);
            faded = static_cast<double>(x[n]) * (1.0 - f) + static_cast<double>(x[n - tap]) * f;
        }
        worst = std::max(worst, std::fabs(static_cast<double>(r.out[0][n]) - faded * gain.next()));
    }
    CHECK(worst <= 1e-6);
    CHECK(std::equal(r.out[0].begin(), r.out[0].begin() + change, x.begin()));
    CHECK(r.out[1] == in[1]);
}

TEST_CASE("channel calibration gives identical output for blocks of 1, 32 and 512 frames") {
    const std::size_t length = 6144;
    Signal in;
    for (std::size_t c = 0; c < kChannels; ++c) {
        in[c].resize(length);
        for (std::size_t n = 0; n < length; ++n) {
            in[c][n] = static_cast<float>(
                0.4 * std::sin(2.0 * kPi * (300.0 + 97.0 * c) * static_cast<double>(n) / kRate));
        }
    }
    const std::vector<Change> changes{
        {1024, {-6.0f, 3.0f, 0.0f, 12.0f, -12.0f, 1.5f}, {3.0f, 0.0f, 7.5f, 1.0f, 30.0f, 0.1f}},
        {1536, {0.0f, 3.0f, -3.0f, 0.0f, -12.0f, 1.5f}, {7.0f, 2.0f, 7.5f, 0.0f, 12.0f, 0.1f}}};
    std::array<Run, 3> runs;
    const std::array<std::size_t, 3> blocks{1, 32, 512};
    for (std::size_t i = 0; i < blocks.size(); ++i) {
        ChannelCalibration cal;
        cal.prepare(kRate, 512);
        runs[i] = run(cal, in, blocks[i], changes);
    }
    for (std::size_t c = 0; c < kChannels; ++c) {
        CAPTURE(c);
        CHECK(runs[0].out[c] == runs[1].out[c]);
        CHECK(runs[0].out[c] == runs[2].out[c]);
        CHECK(runs[0].out[c] != in[c]);
    }
}

TEST_CASE("channel calibration process allocates nothing while smoothing and crossfading") {
    ChannelCalibration cal;
    cal.prepare(kRate, 512);
    const Signal in = sine(8192, 997.0, 0.5);
    const Run r = run(cal, in, 32,
                      {{0, all(3.0f), all(2.0f)},
                       {1024, all(-6.0f), all(12.0f)},
                       {1280, all(6.0f), all(25.0f)}});
    CHECK(r.allocations == 0);
    CHECK(cal.delayFrames(0) == 1200);
}
