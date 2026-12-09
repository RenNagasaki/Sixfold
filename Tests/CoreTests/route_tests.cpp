#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "clock_sim.hpp"
#include "sixfold/route.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <random>
#include <vector>

namespace {

using sixfold::MeterSnapshot;
using sixfold::Route;
using sixfold::RouteFormat;
using sixfold::RouteStats;
using sixfold::UpmixParams;
using sixfold::test::ClockSim;
using sixfold::test::DeviceClock;

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;
constexpr double kClickLimit = 0.001;
constexpr double kAmplitude = 0.5;
constexpr double kToneHz = 1000.0;
constexpr std::size_t kStartFade = 480;
constexpr std::size_t kStopFade = 960;

UpmixParams passThrough() {
    UpmixParams params;
    params.intensity = 0.0f;
    return params;
}

double sineAt(std::uint64_t frame, double hz) {
    return kAmplitude * std::sin(2.0 * kPi * hz * static_cast<double>(frame) / kRate);
}

// Drives one Route from a ClockSim: the input signal is a function of the delivered input frame
// index, the output keeps L' (and optionally all channels) indexed by output frame.
class Harness {
public:
    using Signal = std::function<void(std::uint64_t frame, float& left, float& right)>;

    Harness(const RouteFormat& format, const UpmixParams& params, Signal signal, bool captureAll = false)
        : format_(format), signal_(std::move(signal)), captureAll_(captureAll) {
        route.prepare(format, params);
        left_.assign(Route::kMaxBlockFrames, 0.0f);
        right_.assign(Route::kMaxBlockFrames, 0.0f);
        for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
            block_[c].assign(Route::kMaxBlockFrames, 0.0f);
            pointers_[c] = block_[c].data();
        }
    }

    void push(std::size_t frames, double timeSec) {
        for (std::size_t i = 0; i < frames; ++i) {
            signal_(inputFrames + i, left_[i], right_[i]);
        }
        route.push(left_.data(), right_.data(), frames, timeSec);
        inputFrames += frames;
    }

    void pull(std::size_t frames, double timeSec) {
        route.pull(pointers_.data(), frames, timeSec);
        if (capture) {
            for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
                if (c == 0 || captureAll_) {
                    output[c].insert(output[c].end(), block_[c].begin(), block_[c].begin() + frames);
                }
            }
        }
        outputFrames += frames;
    }

    const std::vector<float>& lastBlock(std::size_t channel) const { return block_[channel]; }

    Route route;
    bool capture = true;
    std::uint64_t inputFrames = 0;
    std::uint64_t outputFrames = 0;
    std::array<std::vector<float>, Route::kChannelsOut> output;

private:
    RouteFormat format_;
    Signal signal_;
    bool captureAll_;
    std::vector<float> left_;
    std::vector<float> right_;
    std::array<std::vector<float>, Route::kChannelsOut> block_;
    std::array<float*, Route::kChannelsOut> pointers_{};
};

Harness::Signal sineOnLeft() {
    return [](std::uint64_t frame, float& left, float& right) {
        left = static_cast<float>(sineAt(frame, kToneHz));
        right = static_cast<float>(sineAt(frame, 1500.0));
    };
}

struct SineFit {
    double a = 0.0;
    double b = 0.0;
    double omega = 0.0;

    double at(std::size_t n) const {
        const double x = omega * static_cast<double>(n);
        return a * std::sin(x) + b * std::cos(x);
    }
};

// Least squares a*sin(wn) + b*cos(wn) over [from, to).
SineFit fitSine(const std::vector<float>& y, std::size_t from, std::size_t to, double omega) {
    double ss = 0.0;
    double sc = 0.0;
    double cc = 0.0;
    double ys = 0.0;
    double yc = 0.0;
    for (std::size_t n = from; n < to; ++n) {
        const double s = std::sin(omega * static_cast<double>(n));
        const double c = std::cos(omega * static_cast<double>(n));
        ss += s * s;
        sc += s * c;
        cc += c * c;
        ys += y[n] * s;
        yc += y[n] * c;
    }
    const double det = ss * cc - sc * sc;
    return SineFit{(ys * cc - yc * sc) / det, (yc * ss - ys * sc) / det, omega};
}

double fadeInGain(long k, std::size_t length) {
    if (k < 0) {
        return 0.0;
    }
    if (k >= static_cast<long>(length) - 1) {
        return 1.0;
    }
    return static_cast<float>(0.5 - 0.5 * std::cos(kPi * static_cast<double>(k + 1) / static_cast<double>(length)));
}

double fadeOutGain(long k, std::size_t length) {
    if (k < 0) {
        return 1.0;
    }
    if (k >= static_cast<long>(length) - 1) {
        return 0.0;
    }
    return static_cast<float>(
        0.5 - 0.5 * std::cos(kPi * (1.0 - static_cast<double>(k + 1) / static_cast<double>(length))));
}

// max |y - s * g| over [from, to): the click metric against the ideal curve g.
double clickMetric(const std::vector<float>& y, const SineFit& s, std::size_t from, std::size_t to,
                   const std::function<double(long)>& gain, std::size_t origin) {
    double worst = 0.0;
    for (std::size_t n = from; n < to; ++n) {
        const double ideal = s.at(n) * gain(static_cast<long>(n) - static_cast<long>(origin));
        worst = std::max(worst, std::fabs(static_cast<double>(y[n]) - ideal));
    }
    return worst;
}

double outputOmega(double ratio) {
    return 2.0 * kPi * kToneHz / kRate * ratio;
}

// Peak position of an impulse response with parabolic refinement.
double peakPosition(const std::vector<float>& y, std::size_t from, std::size_t to) {
    std::size_t best = from;
    for (std::size_t n = from; n < to; ++n) {
        if (std::fabs(y[n]) > std::fabs(y[best])) {
            best = n;
        }
    }
    const double l = y[best - 1];
    const double c = y[best];
    const double r = y[best + 1];
    const double denominator = l - 2.0 * c + r;
    const double offset = denominator == 0.0 ? 0.0 : 0.5 * (l - r) / denominator;
    return static_cast<double>(best) + offset;
}

struct ImpulseResult {
    std::size_t impulses = 0;
    double maxErrorFrames = 0.0;
};

// Impulses on L every spacing frames from firstFrame; delay = output play time - input capture time.
ImpulseResult measureImpulses(double driftPpm, std::size_t inBlock, std::size_t outBlock, double endSec,
                              std::uint64_t firstFrame, std::uint64_t spacing) {
    const RouteFormat format{kRate, kRate, std::max(inBlock, outBlock), 2.0};
    Harness h(format, passThrough(), [firstFrame, spacing](std::uint64_t frame, float& left, float& right) {
        left = frame >= firstFrame && (frame - firstFrame) % spacing == 0 ? 0.5f : 0.0f;
        right = 0.0f;
    });
    const DeviceClock input{kRate, driftPpm, inBlock, inBlock, 0.0, 0.0};
    const DeviceClock output{kRate, 0.0, outBlock, outBlock, 0.0, 0.0};
    ClockSim sim(input, output, 11);
    std::vector<double> latencyAtFrame;
    sim.runUntil(
        endSec, [&](std::size_t frames, double t) { h.push(frames, t); },
        [&](std::size_t frames, double t) {
            h.pull(frames, t);
            latencyAtFrame.insert(latencyAtFrame.end(), frames, h.route.internalLatencyMs());
        });
    const double inputRate = sim.trueRate(input);
    const double outputRate = sim.trueRate(output);
    ImpulseResult result;
    const std::vector<float>& y = h.output[0];
    for (std::uint64_t j = firstFrame; j + spacing < h.inputFrames; j += spacing) {
        const double expectedOut = static_cast<double>(j) / inputRate * outputRate;
        const auto from = static_cast<std::size_t>(expectedOut);
        const std::size_t to = from + 4000;
        if (to + 1 >= y.size()) {
            break;
        }
        const double peak = peakPosition(y, from, to);
        const double delaySec = peak / outputRate - static_cast<double>(j) / inputRate;
        const double reportedSec = latencyAtFrame[static_cast<std::size_t>(peak)] * 1e-3;
        result.maxErrorFrames = std::max(result.maxErrorFrames, std::fabs(delaySec - reportedSec) * kRate);
        ++result.impulses;
    }
    return result;
}

}

TEST_CASE("route sizes the ring from the largest target it can reach") {
    Route route;
    route.prepare(RouteFormat{48000.0, 48000.0, 512, 2.0}, passThrough());
    // maxTarget = 512 * 1.002 + 512 + 960 = 1985.024 -> 4 * maxTarget + 2 * 512 = 8964.1 -> 8965
    CHECK(route.ringCapacityFrames() == 8965);

    Route small;
    small.prepare(RouteFormat{44100.0, 48000.0, 64, 0.0}, passThrough());
    CHECK(small.ringCapacityFrames() == 8192);

    const RouteStats stats = small.stats();
    CHECK(stats.priming);
    CHECK(stats.underruns == 0);
    CHECK(stats.ratio == 44100.0 / 48000.0);
}

TEST_CASE("route stays silent and priming until the fill reaches the target") {
    Harness h(RouteFormat{kRate, kRate, 512, 2.0}, passThrough(), sineOnLeft());
    h.pull(512, 0.0);
    CHECK(h.route.priming());
    h.push(512, 512.0 / kRate);
    h.pull(512, 512.0 / kRate);
    CHECK(h.route.priming());
    CHECK(h.route.stats().targetFillFrames == 512.0 + 512.0 + 96.0);
    for (float x : h.output[0]) {
        REQUIRE(x == 0.0f);
    }
    for (int i = 2; i < 6; ++i) {
        h.push(512, (i * 512.0) / kRate);
        h.pull(512, (i * 512.0) / kRate);
    }
    CHECK_FALSE(h.route.priming());
    CHECK(h.route.stats().underruns == 0);

    h.push(1024, 4096.0 / kRate);
    h.pull(512, 3584.0 / kRate);
    CHECK(h.route.stats().inputBlockFrames == 512);
    CHECK(h.route.stats().targetFillFrames == 512.0 + 512.0 + 96.0);
}

TEST_CASE("route raises the target when a larger block is seen, capped at maxBlockFrames") {
    Harness h(RouteFormat{kRate, kRate, 1024, 2.0}, passThrough(), sineOnLeft());
    h.push(256, 256.0 / kRate);
    h.pull(128, 0.0);
    CHECK(h.route.stats().targetFillFrames == 128.0 + 256.0 + 96.0);
    h.push(4000, 4256.0 / kRate);
    h.pull(480, 128.0 / kRate);
    const RouteStats stats = h.route.stats();
    CHECK(stats.inputBlockFrames == 1024);
    CHECK(stats.outputBlockFrames == 480);
    CHECK(stats.targetFillFrames == 480.0 + 1024.0 + 96.0);
}

TEST_CASE("route at drift 0 delivers an impulse on L after the reported internal latency +-1 frame") {
    const ImpulseResult r = measureImpulses(0.0, 512, 512, 4.0, 2 * 48000 + 123, 9001);
    MESSAGE("drift 0: " << r.impulses << " impulses, max |delay - reported latency| = " << r.maxErrorFrames
                        << " frames");
    CHECK(r.impulses >= 10);
    CHECK(r.maxErrorFrames <= 1.0);
}

TEST_CASE("route at +-300 ppm keeps the impulse delay within a quarter output block of the reported latency") {
    struct Case {
        double drift;
        std::size_t inBlock;
        std::size_t outBlock;
    };
    for (const Case c : {Case{300.0, 512, 512}, Case{-300.0, 512, 512}, Case{300.0, 256, 480},
                         Case{-300.0, 1024, 64}}) {
        CAPTURE(c.drift);
        CAPTURE(c.inBlock);
        CAPTURE(c.outBlock);
        const ImpulseResult r = measureImpulses(c.drift, c.inBlock, c.outBlock, 30.0, 12 * 48000 + 7, 12007);
        const double tolerance = 0.25 * static_cast<double>(c.outBlock) + 1.0;
        MESSAGE("drift " << c.drift << " blocks " << c.inBlock << "/" << c.outBlock << ": " << r.impulses
                         << " impulses, max error " << r.maxErrorFrames << " frames (limit " << tolerance << ")");
        CHECK(r.impulses >= 60);
        CHECK(r.maxErrorFrames <= tolerance);
    }
}

TEST_CASE("route start fade-in and requestStop fade-out are click-free") {
    Harness h(RouteFormat{kRate, kRate, 512, 2.0}, passThrough(), sineOnLeft());
    const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
    ClockSim sim(clock, clock, 3);
    std::size_t fadeInStart = 0;
    bool started = false;
    sim.runUntil(
        1.0, [&](std::size_t frames, double t) { h.push(frames, t); },
        [&](std::size_t frames, double t) {
            const std::size_t first = h.outputFrames;
            h.pull(frames, t);
            if (!started && !h.route.priming()) {
                started = true;
                fadeInStart = first;
            }
        });
    REQUIRE(started);
    const std::vector<float>& y = h.output[0];
    for (std::size_t n = 0; n < fadeInStart; ++n) {
        REQUIRE(y[n] == 0.0f);
    }
    const double omega = outputOmega(h.route.stats().ratio);
    const SineFit startFit = fitSine(y, fadeInStart + kStartFade + 128, fadeInStart + kStartFade + 128 + 2048, omega);
    const double startClick = clickMetric(
        y, startFit, fadeInStart > 512 ? fadeInStart - 512 : 0, fadeInStart + kStartFade + 512,
        [](long k) { return fadeInGain(k, kStartFade); }, fadeInStart);
    MESSAGE("start fade-in click metric " << startClick << " (fade starts at output frame " << fadeInStart << ")");
    CHECK(std::fabs(std::hypot(startFit.a, startFit.b) - kAmplitude) < 0.001);
    CHECK(startClick <= kClickLimit);

    h.route.requestStop();
    CHECK_FALSE(h.route.isSilent());
    const std::size_t stopStart = h.outputFrames;
    sim.runUntil(
        1.1, [&](std::size_t frames, double t) { h.push(frames, t); },
        [&](std::size_t frames, double t) { h.pull(frames, t); });
    CHECK(h.route.isSilent());
    const SineFit stopFit = fitSine(y, stopStart - 2048, stopStart, outputOmega(h.route.stats().ratio));
    const double stopClick = clickMetric(
        y, stopFit, stopStart - 512, y.size(), [](long k) { return fadeOutGain(k, kStopFade); }, stopStart);
    MESSAGE("stop fade-out click metric " << stopClick);
    CHECK(stopClick <= kClickLimit);
    CHECK(y.back() == 0.0f);
}

TEST_CASE("route survives a 50 ms input stall click-free with one underrun and keeps its drift estimate") {
    const double drift = 300.0;
    const double stallStart = 30.0;
    const double stallEnd = 30.05;
    Harness h(RouteFormat{kRate, kRate, 512, 2.0}, passThrough(), sineOnLeft());
    const DeviceClock input{kRate, drift, 512, 512, 0.0, 0.0};
    const DeviceClock output{kRate, 0.0, 512, 512, 0.0, 0.0};
    ClockSim sim(input, output, 5);

    double driftBefore = 0.0;
    std::size_t underrunStart = 0;
    std::size_t resumeStart = 0;
    double driftAtResume = 0.0;
    bool resumed = false;
    std::uint64_t underrunsBefore = 0;
    sim.runUntil(
        stallStart + 1.0,
        [&](std::size_t frames, double t) {
            if (sim.now() < stallStart || sim.now() >= stallEnd) {
                h.push(frames, t);
            }
        },
        [&](std::size_t frames, double t) {
            const std::size_t first = h.outputFrames;
            const std::uint64_t before = h.route.stats().underruns;
            h.pull(frames, t);
            const RouteStats stats = h.route.stats();
            if (sim.now() < stallStart) {
                driftBefore = stats.driftPpm;
                underrunsBefore = stats.underruns;
            }
            if (stats.underruns != before && underrunStart == 0) {
                underrunStart = first;
            }
            if (underrunStart != 0 && !resumed && !stats.priming) {
                resumed = true;
                resumeStart = first;
                driftAtResume = stats.driftPpm;
            }
        });
    REQUIRE(underrunStart != 0);
    REQUIRE(resumed);
    const RouteStats end = h.route.stats();
    CHECK(underrunsBefore == 0);
    CHECK(end.underruns == 1);
    CHECK(end.overruns == 0);
    CHECK(end.excessDiscards == 0);
    CHECK_FALSE(end.priming);
    MESSAGE("drift before stall " << driftBefore << " ppm, at resume " << driftAtResume << " ppm, 1 s later "
                                  << end.driftPpm << " ppm");
    CHECK(std::fabs(driftAtResume - driftBefore) < 1.0);
    CHECK(std::fabs(end.driftPpm - driftBefore) < 1.0);

    const std::vector<float>& y = h.output[0];
    std::size_t lastAudible = underrunStart;
    for (std::size_t n = underrunStart; n < underrunStart + 512; ++n) {
        if (y[n] != 0.0f) {
            lastAudible = n;
        }
    }
    const std::size_t fadeOut = lastAudible + 2 - underrunStart;
    const double omega = outputOmega(end.ratio);
    const SineFit before = fitSine(y, underrunStart - 2048, underrunStart, omega);
    const double underrunClick = clickMetric(
        y, before, underrunStart - 512, resumeStart, [fadeOut](long k) { return fadeOutGain(k, fadeOut); },
        underrunStart);
    const SineFit after = fitSine(y, resumeStart + kStartFade + 128, resumeStart + kStartFade + 128 + 2048, omega);
    const double resumeClick = clickMetric(
        y, after, underrunStart + 512, resumeStart + kStartFade + 512, [](long k) { return fadeInGain(k, kStartFade); },
        resumeStart);
    MESSAGE("underrun fade-out over " << fadeOut << " frames: click metric " << underrunClick
                                      << ", resume fade-in click metric " << resumeClick << ", silent gap "
                                      << (resumeStart - underrunStart) << " frames");
    CHECK(underrunClick <= kClickLimit);
    CHECK(resumeClick <= kClickLimit);
    CHECK(std::fabs(std::hypot(after.a, after.b) - kAmplitude) < 0.001);
}

TEST_CASE("route discards a surplus above target + 4 output blocks exactly once") {
    for (const int extra : {-64, 64}) {
        CAPTURE(extra);
        Harness h(RouteFormat{kRate, kRate, 512, 2.0}, passThrough(), sineOnLeft());
        h.capture = false;
        const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
        ClockSim sim(clock, clock, 9);
        bool injected = false;
        sim.runUntil(
            8.0,
            [&](std::size_t frames, double t) {
                if (!injected && sim.now() >= 5.0) {
                    injected = true;
                    frames += static_cast<std::size_t>(4 * 512 + extra);
                }
                h.push(frames, t);
            },
            [&](std::size_t frames, double t) { h.pull(frames, t); });
        const RouteStats stats = h.route.stats();
        CHECK(stats.excessDiscards == (extra > 0 ? 1u : 0u));
        CHECK(stats.underruns == 0);
        CHECK(stats.overruns == 0);
    }
}

TEST_CASE("route counts an overrun when the output stops pulling") {
    Harness h(RouteFormat{kRate, kRate, 512, 2.0}, passThrough(), sineOnLeft());
    const std::size_t capacity = h.route.ringCapacityFrames();
    std::size_t pushes = 0;
    while (h.inputFrames + 512 <= capacity) {
        h.push(512, static_cast<double>(++pushes) * 512.0 / kRate);
    }
    CHECK(h.route.stats().overruns == 0);
    h.push(512, static_cast<double>(++pushes) * 512.0 / kRate);
    CHECK(h.route.stats().overruns == 1);
    h.push(512, static_cast<double>(++pushes) * 512.0 / kRate);
    CHECK(h.route.stats().overruns == 2);
    CHECK(h.route.stats().pushes == pushes);
}

TEST_CASE("route test tone on channel 3 replaces the upmix and appears only on output 3") {
    UpmixParams params;
    params.intensity = 1.0f;
    Harness h(RouteFormat{kRate, kRate, 512, 2.0}, params,
              [](std::uint64_t frame, float& left, float& right) {
                  left = static_cast<float>(sineAt(frame, kToneHz));
                  right = left;
              },
              true);
    const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
    ClockSim sim(clock, clock, 13);
    auto run = [&](double until) {
        sim.runUntil(
            until, [&](std::size_t frames, double t) { h.push(frames, t); },
            [&](std::size_t frames, double t) { h.pull(frames, t); });
    };
    run(0.5);
    const std::size_t toneStart = h.outputFrames;
    h.route.setTestTone(3);
    run(0.8);
    const std::size_t from = toneStart + 4800;
    const std::size_t to = h.outputFrames;
    for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
        if (c == 3) {
            continue;
        }
        CAPTURE(c);
        double peak = 0.0;
        for (std::size_t n = from; n < to; ++n) {
            peak = std::max(peak, static_cast<double>(std::fabs(h.output[c][n])));
        }
        CHECK(peak == 0.0);
    }
    double sum = 0.0;
    for (std::size_t n = from; n < to; ++n) {
        sum += static_cast<double>(h.output[3][n]) * h.output[3][n];
    }
    // 50 Hz at -20 dBFS RMS over a whole number of periods (12000 frames = 12.5 periods, so about).
    CHECK(std::sqrt(sum / static_cast<double>(to - from)) == doctest::Approx(0.1).epsilon(0.02));

    h.route.setTestTone(-1);
    const std::size_t offStart = h.outputFrames;
    run(1.0);
    double centre = 0.0;
    for (std::size_t n = offStart + 4800; n < h.outputFrames; ++n) {
        centre = std::max(centre, static_cast<double>(std::fabs(h.output[2][n])));
    }
    CHECK(centre == doctest::Approx(kAmplitude).epsilon(0.01));
}

TEST_CASE("route pull of 3 * maxBlockFrames + 7 equals the chunked calls") {
    const std::size_t maxBlock = 64;
    UpmixParams params;
    params.intensity = 1.0f;
    params.smallMask = 0x3;
    const RouteFormat format{44100.0, 48000.0, maxBlock, 2.0};
    std::mt19937 rng(21);
    std::uniform_real_distribution<float> noise(-0.5f, 0.5f);
    std::vector<float> noiseLeft(1 << 20);
    std::vector<float> noiseRight(1 << 20);
    for (std::size_t i = 0; i < noiseLeft.size(); ++i) {
        noiseLeft[i] = noise(rng);
        noiseRight[i] = noise(rng);
    }
    auto signal = [&](std::uint64_t frame, float& left, float& right) {
        left = noiseLeft[frame % noiseLeft.size()];
        right = noiseRight[frame % noiseRight.size()];
    };
    Harness whole(format, params, signal, true);
    Harness chunked(format, params, signal, true);

    double inputTime = 0.0;
    double outputTime = 0.0;
    for (int i = 0; i < 400; ++i) {
        inputTime += 64.0 / 44100.0;
        whole.push(64, inputTime);
        chunked.push(64, inputTime);
        whole.pull(64, outputTime);
        chunked.pull(64, outputTime);
        outputTime += 64.0 / 48000.0;
    }
    REQUIRE_FALSE(whole.route.priming());
    for (int round = 0; round < 20; ++round) {
        for (int i = 0; i < 4; ++i) {
            inputTime += 64.0 / 44100.0;
            whole.push(64, inputTime);
            chunked.push(64, inputTime);
        }
        const std::size_t frames = 3 * maxBlock + 7;
        whole.pull(frames, outputTime);
        std::size_t done = 0;
        for (std::size_t chunk : {maxBlock, maxBlock, maxBlock, std::size_t{7}}) {
            chunked.pull(chunk, outputTime + static_cast<double>(done) / 48000.0);
            done += chunk;
        }
        outputTime += static_cast<double>(frames) / 48000.0;
    }
    for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
        CAPTURE(c);
        REQUIRE(whole.output[c].size() == chunked.output[c].size());
        CHECK(whole.output[c] == chunked.output[c]);
    }
    CHECK(whole.route.stats().ratio == chunked.route.stats().ratio);
    CHECK(whole.route.stats().fillFrames == chunked.route.stats().fillFrames);
    CHECK(whole.route.stats().underruns == 0);
    double energy = 0.0;
    for (float x : whole.output[0]) {
        energy += static_cast<double>(x) * x;
    }
    CHECK(energy > 1.0);
}

TEST_CASE("route meters return the window that ended at the previous read") {
    Harness h(RouteFormat{kRate, kRate, 512, 2.0}, passThrough(), sineOnLeft());
    MeterSnapshot input;
    MeterSnapshot output;
    const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
    ClockSim sim(clock, clock, 17);
    auto run = [&](double until) {
        sim.runUntil(
            until, [&](std::size_t frames, double t) { h.push(frames, t); },
            [&](std::size_t frames, double t) { h.pull(frames, t); });
    };
    h.route.readMeters(input, output);
    CHECK(input.frames == 0);
    run(0.5);
    h.route.readMeters(input, output);
    run(0.52);
    h.route.readMeters(input, output);
    CHECK(input.channels == 2);
    CHECK(input.frames == 46 * 512);
    CHECK(input.peak[0] == doctest::Approx(kAmplitude).epsilon(1e-4));
    CHECK(input.rms[0] == doctest::Approx(kAmplitude / std::sqrt(2.0)).epsilon(1e-3));
    CHECK(output.channels == 6);
    CHECK(output.peak[0] == doctest::Approx(kAmplitude).epsilon(1e-3));
    CHECK(output.peak[2] == 0.0f);
    CHECK(output.rms[3] == 0.0f);
}

TEST_CASE("route push and pull do not allocate, through priming, params, tone, discard, underrun and stop") {
    UpmixParams params;
    params.intensity = 0.7f;
    Harness h(RouteFormat{44100.0, 48000.0, 1024, 5.0}, params, sineOnLeft());
    h.capture = false;
    const DeviceClock input{44100.0, 120.0, 441, 441, 0.0, 0.0005};
    const DeviceClock output{48000.0, 0.0, 1024, 1024, 0.0, 0.0005};
    ClockSim sim(input, output, 23);
    bool injected = false;
    sixfold::test::AllocationScope scope;
    sim.runUntil(
        6.0,
        [&](std::size_t frames, double t) {
            const double now = sim.now();
            if (now >= 3.0 && now < 3.1) {
                return;
            }
            if (!injected && now >= 4.0) {
                injected = true;
                frames += 8000;
            }
            h.push(frames, t);
        },
        [&](std::size_t frames, double t) {
            const double now = sim.now();
            if (now >= 1.0 && now < 1.02) {
                UpmixParams changed;
                changed.intensity = 0.2f;
                changed.smallMask = 0x37;
                changed.crossoverHz = 120.0f;
                h.route.setParams(changed);
                h.route.setTestTone(static_cast<int>(now * 1000.0) % 6);
            }
            if (now >= 2.0 && now < 2.02) {
                h.route.setTestTone(-1);
            }
            if (now >= 5.5) {
                h.route.requestStop();
            }
            h.pull(frames, t);
        });
    const RouteStats stats = h.route.stats();
    CHECK(scope.allocations() == 0);
    CHECK(scope.deallocations() == 0);
    CHECK(stats.underruns == 1);
    CHECK(stats.excessDiscards == 1);
    CHECK(h.route.isSilent());
}
