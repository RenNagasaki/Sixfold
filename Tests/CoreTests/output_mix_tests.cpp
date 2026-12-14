#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "route_harness.hpp"
#include "sixfold/output_mix.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace {

using sixfold::MeterSnapshot;
using sixfold::OutputMix;
using sixfold::PeakLimiter;
using sixfold::TestTone;

constexpr double kMixRate = 48000.0;
constexpr double kTwoPi = 6.28318530717958647692;
constexpr std::size_t kChannels = OutputMix::kChannels;
constexpr std::size_t kBlock = 32;
constexpr double kMinus12Db = 0.251;

using Signal = std::array<std::vector<float>, kChannels>;

Signal sines(std::size_t length, double amplitude, double baseHz, double phase) {
    Signal s;
    for (std::size_t c = 0; c < kChannels; ++c) {
        s[c].resize(length);
        const double hz = baseHz + 113.0 * static_cast<double>(c);
        for (std::size_t n = 0; n < length; ++n) {
            s[c][n] = static_cast<float>(
                amplitude * std::sin(kTwoPi * hz * static_cast<double>(n) / kMixRate + phase * (1.0 + c)));
        }
    }
    return s;
}

Signal zeros(std::size_t length) {
    Signal s;
    for (std::vector<float>& channel : s) {
        channel.assign(length, 0.0f);
    }
    return s;
}

struct MixRun {
    Signal out;
    std::uint64_t allocations = 0;
};

// Renders the bus over whole blocks; inputs may be empty (no route added).
MixRun runMix(OutputMix& mix, const std::vector<const Signal*>& inputs, std::size_t length,
              std::size_t block = kBlock) {
    MixRun r;
    r.out = zeros(length);
    sixfold::test::AllocationScope scope;
    for (std::size_t start = 0; start < length; start += block) {
        const std::size_t count = std::min(block, length - start);
        mix.begin(count);
        for (const Signal* input : inputs) {
            const float* channels[kChannels];
            for (std::size_t c = 0; c < kChannels; ++c) {
                channels[c] = (*input)[c].data() + start;
            }
            mix.add(channels, count);
        }
        float* out[kChannels];
        for (std::size_t c = 0; c < kChannels; ++c) {
            out[c] = r.out[c].data() + start;
        }
        mix.finish(out, count);
    }
    r.allocations = scope.allocations() + scope.deallocations();
    return r;
}

double rms(const std::vector<float>& s, std::size_t from, std::size_t count) {
    double sum = 0.0;
    for (std::size_t n = from; n < from + count; ++n) {
        sum += static_cast<double>(s[n]) * s[n];
    }
    return std::sqrt(sum / static_cast<double>(count));
}

}

TEST_CASE("output mix sums two routes at unity, delayed by the limiter lookahead") {
    OutputMix mix;
    mix.prepare(kMixRate, 512);
    const std::size_t lookahead = mix.lookaheadFrames();
    CHECK(lookahead == 72);
    CHECK(std::fabs(mix.lookaheadMs() - 1.5) <= 1e-12);
    const std::size_t length = 24000;
    const Signal a = sines(length, kMinus12Db, 440.0, 0.0);
    const Signal b = sines(length, kMinus12Db, 1250.0, 0.4);

    const MixRun r = runMix(mix, {&a, &b}, length);
    double worst = 0.0;
    for (std::size_t c = 0; c < kChannels; ++c) {
        for (std::size_t n = 0; n < length; ++n) {
            const double expected =
                n < lookahead ? 0.0 : static_cast<double>(a[c][n - lookahead]) + b[c][n - lookahead];
            worst = std::max(worst, std::fabs(static_cast<double>(r.out[c][n]) - expected));
        }
    }
    CHECK(worst <= 1e-6);
    CHECK(mix.limiterEngagements() == 0);
    CHECK(mix.limiterMaxReductionDb() == 0.0);
    CHECK(r.allocations == 0);
}

TEST_CASE("output mix with one route is a bitwise delayed copy") {
    OutputMix mix;
    mix.prepare(kMixRate, 256);
    const std::size_t lookahead = mix.lookaheadFrames();
    const std::size_t length = 9600;
    const Signal a = sines(length, 0.9, 700.0, 0.2);

    const MixRun r = runMix(mix, {&a}, length, 256);
    bool exact = true;
    for (std::size_t c = 0; c < kChannels; ++c) {
        for (std::size_t n = 0; n < length; ++n) {
            const float expected = n < lookahead ? 0.0f : a[c][n - lookahead];
            exact = exact && r.out[c][n] == expected;
        }
    }
    CHECK(exact);
}

TEST_CASE("output mix test tone on C replaces the summed program") {
    OutputMix mix;
    mix.prepare(kMixRate, 512);
    const std::size_t lookahead = mix.lookaheadFrames();
    const std::size_t length = 24000;
    const Signal a = sines(length, kMinus12Db, 440.0, 0.0);
    const Signal b = sines(length, kMinus12Db, 1250.0, 0.4);
    mix.setTestTone(2);
    CHECK(mix.testTone() == 2);

    const MixRun r = runMix(mix, {&a, &b}, length);
    const std::size_t settled = 960 + lookahead;
    bool othersZero = true;
    for (std::size_t c = 0; c < kChannels; ++c) {
        if (c == 2) {
            continue;
        }
        othersZero = othersZero && std::all_of(r.out[c].begin() + static_cast<std::ptrdiff_t>(settled),
                                               r.out[c].end(), [](float v) { return v == 0.0f; });
    }
    CHECK(othersZero);
    CHECK(std::fabs(rms(r.out[2], settled, 4800) - TestTone::kRms) <= 1e-3);
    CHECK(mix.limiterEngagements() == 0);
    CHECK_FALSE(mix.isToneSilent());
}

TEST_CASE("output mix meter reads the post-limiter peak") {
    OutputMix mix;
    mix.prepare(kMixRate, 512);
    const std::size_t length = 9600;
    const Signal loud = sines(length, 1.0, 1000.0, 0.0);
    const Signal loudToo = sines(length, 1.0, 1000.0, 0.0);
    MeterSnapshot snapshot;
    mix.readMeter(snapshot);

    const MixRun r = runMix(mix, {&loud, &loudToo}, length);
    mix.readMeter(snapshot);
    const Signal silent = zeros(kBlock);
    runMix(mix, {&silent}, kBlock);
    mix.readMeter(snapshot);

    CHECK(snapshot.channels == kChannels);
    CHECK(snapshot.frames == length);
    for (std::size_t c = 0; c < kChannels; ++c) {
        CAPTURE(c);
        float peak = 0.0f;
        for (const float v : r.out[c]) {
            peak = std::max(peak, std::fabs(v));
        }
        CHECK(snapshot.peak[c] == peak);
        CHECK(snapshot.peak[c] <= PeakLimiter::kCeiling);
    }
    CHECK(snapshot.peak[0] >= PeakLimiter::kCeiling - 1e-3f);
    CHECK(mix.limiterEngagements() == 1);
    const double expectedDb = 20.0 * std::log10(2.0 / static_cast<double>(PeakLimiter::kCeiling));
    MESSAGE("bus with two 0 dBFS routes: limiter reduction " << mix.limiterMaxReductionDb() << " dB");
    CHECK(mix.limiterMaxReductionDb() <= expectedDb + 1e-6);
    CHECK(mix.limiterMaxReductionDb() >= expectedDb - 0.05);
}

TEST_CASE("output mix test tone passes through the speaker calibration before limiter and meter") {
    const float trims[kChannels] = {0.0f, 0.0f, -6.0f, 0.0f, 0.0f, 0.0f};
    const float delays[kChannels] = {0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 0.0f};
    OutputMix plain;
    plain.prepare(kMixRate, 512);
    plain.setTestTone(2);
    OutputMix calibrated;
    calibrated.prepare(kMixRate, 512);
    calibrated.setTestTone(2);
    calibrated.setCalibration(trims, delays);
    const std::size_t lookahead = calibrated.lookaheadFrames();
    MeterSnapshot snapshot;
    calibrated.readMeter(snapshot);

    const std::size_t length = 4800;
    const MixRun plainRun = runMix(plain, {}, length);
    const MixRun settle = runMix(calibrated, {}, length);
    calibrated.readMeter(snapshot);
    const MixRun window = runMix(calibrated, {}, length);
    calibrated.readMeter(snapshot);
    runMix(calibrated, {}, kBlock);
    calibrated.readMeter(snapshot);

    auto onset = [](const std::vector<float>& s) {
        return static_cast<std::size_t>(std::find_if(s.begin(), s.end(), [](float v) { return v != 0.0f; }) -
                                        s.begin());
    };
    CHECK(onset(plainRun.out[2]) == lookahead + 1);
    CHECK(onset(settle.out[2]) == lookahead + 1 + 96);
    CHECK(calibrated.maxCalibrationDelayFrames() == 96);
    const double expectedRms = TestTone::kRms * 0.501187;
    CHECK(std::fabs(rms(window.out[2], 0, length) / expectedRms - 1.0) <= 0.01);
    bool othersZero = true;
    for (std::size_t c = 0; c < kChannels; ++c) {
        if (c != 2) {
            othersZero = othersZero && std::all_of(settle.out[c].begin(), settle.out[c].end(),
                                                   [](float v) { return v == 0.0f; }) &&
                         std::all_of(window.out[c].begin(), window.out[c].end(), [](float v) { return v == 0.0f; });
        }
    }
    CHECK(othersZero);
    CHECK(snapshot.frames == length);
    CHECK(std::fabs(static_cast<double>(snapshot.rms[2]) / 0.0501 - 1.0) <= 0.01);
    for (std::size_t c = 0; c < kChannels; ++c) {
        if (c != 2) {
            CAPTURE(c);
            CHECK(snapshot.rms[c] == 0.0f);
            CHECK(snapshot.peak[c] == 0.0f);
        }
    }
    CHECK(calibrated.limiterEngagements() == 0);
    CHECK(window.allocations == 0);
}

TEST_CASE("output mix tone fade-out request silences the tone after 20 ms") {
    OutputMix mix;
    mix.prepare(kMixRate, 512);
    const std::size_t lookahead = mix.lookaheadFrames();
    CHECK(mix.isToneSilent());
    mix.setTestTone(2);
    runMix(mix, {}, 4800);
    CHECK_FALSE(mix.isToneSilent());

    mix.requestToneFadeOut();
    CHECK_FALSE(mix.isToneSilent());
    const MixRun during = runMix(mix, {}, 928);
    CHECK_FALSE(mix.isToneSilent());
    const MixRun after = runMix(mix, {}, 64 + lookahead);
    CHECK(mix.isToneSilent());
    CHECK(std::fabs(during.out[2][lookahead + 100]) > 0.0f);
    // The 960-frame fade ends 32 frames into this run; the output trails by the lookahead.
    CHECK(std::fabs(after.out[2][lookahead + 30]) > 0.0f);
    CHECK(std::all_of(after.out[2].begin() + static_cast<std::ptrdiff_t>(32 + lookahead), after.out[2].end(),
                      [](float v) { return v == 0.0f; }));

    mix.setTestTone(4);
    CHECK_FALSE(mix.isToneSilent());
    const MixRun again = runMix(mix, {}, 4800);
    CHECK(std::fabs(rms(again.out[4], 2400, 2400) - TestTone::kRms) <= 1e-3);
}

TEST_CASE("output mix rendered-frame counter advances by the frames finished") {
    OutputMix mix;
    mix.prepare(kMixRate, 64);
    CHECK(mix.renderedFrames() == 0);
    runMix(mix, {}, 32, 32);
    runMix(mix, {}, 17, 17);
    runMix(mix, {}, 5, 5);
    CHECK(mix.renderedFrames() == 54);
    mix.prepare(kMixRate, 64);
    CHECK(mix.renderedFrames() == 0);
}

TEST_CASE("output mix plus 8 route pulls at 32-frame blocks: CPU time (reported)") {
    using namespace sixfold;
    using namespace sixfold::test;
    std::vector<std::unique_ptr<Harness>> routes;
    for (std::size_t i = 0; i < 8; ++i) {
        routes.push_back(std::make_unique<Harness>(
            RouteFormat{kRate, kRate, kBlock, 2.0}, UpmixParams{},
            [i](std::uint64_t frame, Roles& roles) {
                for (std::size_t r = 0; r < 6; ++r) {
                    roles[r] = static_cast<float>(sineAt(frame + 7 * i, 500.0 + 50.0 * r, 0.25));
                }
            },
            false, kMask51));
        routes.back()->capture = false;
    }
    OutputMix mix;
    mix.prepare(kRate, kBlock);
    std::array<std::vector<float>, kChannels> outBuffer;
    std::array<float*, kChannels> out{};
    for (std::size_t c = 0; c < kChannels; ++c) {
        outBuffer[c].assign(kBlock, 0.0f);
        out[c] = outBuffer[c].data();
    }
    const DeviceClock clock{kRate, 0.0, kBlock, kBlock, 0.0, 0.0};
    ClockSim sim(clock, clock, 83);
    using Clock = std::chrono::steady_clock;
    Clock::duration total{};
    Clock::duration worst{};
    std::uint64_t timed = 0;
    AllocationScope scope;
    sim.runUntil(
        5.0,
        [&](std::size_t frames, double t) {
            for (const auto& route : routes) {
                route->push(frames, t);
            }
        },
        [&](std::size_t frames, double t) {
            const auto start = Clock::now();
            mix.begin(frames);
            for (const auto& route : routes) {
                route->pull(frames, t);
                const float* block[kChannels];
                for (std::size_t c = 0; c < kChannels; ++c) {
                    block[c] = route->lastBlock(c).data();
                }
                mix.add(block, frames);
            }
            mix.finish(out.data(), frames);
            const auto elapsed = Clock::now() - start;
            if (sim.now() >= 1.0) {
                total += elapsed;
                worst = std::max(worst, elapsed);
                ++timed;
            }
        });
    CHECK(scope.allocations() == 0);
    CHECK(scope.deallocations() == 0);
    for (const auto& route : routes) {
        CHECK(route->route.stats().underruns == 0);
        CHECK(route->route.stats().activeMode == ActiveMode::Passthrough);
    }
    CHECK(mix.limiterEngagements() >= 1);
    const double meanUs = std::chrono::duration<double, std::micro>(total).count() / static_cast<double>(timed);
    const double worstUs = std::chrono::duration<double, std::micro>(worst).count();
    MESSAGE("output mix + 8 route pulls at 32-frame blocks (limiter engaged): mean "
            << meanUs << " us, max " << worstUs << " us over " << timed << " blocks (block period 666.7 us)");
    CHECK(timed == 6000);
}
