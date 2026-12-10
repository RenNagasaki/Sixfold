#pragma once

#include "clock_sim.hpp"
#include "sixfold/route.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace sixfold::test {

inline constexpr double kRate = 48000.0;
inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kClickLimit = 0.001;
inline constexpr double kAmplitude = 0.5;
inline constexpr double kToneHz = 1000.0;
inline constexpr std::size_t kStartFade = 480;
inline constexpr std::size_t kStopFade = 960;
inline constexpr std::uint8_t kMask51 = 0x3F;
inline constexpr std::uint8_t kMask71 = 0xFF;

inline UpmixParams plainUpmix() {
    UpmixParams params;
    params.intensity = 0.0f;
    return params;
}

inline double sineAt(std::uint64_t frame, double hz, double amplitude = kAmplitude) {
    return amplitude * std::sin(2.0 * kPi * hz * static_cast<double>(frame) / kRate);
}

using Roles = std::array<float, Route::kRoles>;

// Drives one Route through the role API: the input signal is a function of the delivered input frame index,
// the output keeps L' (and optionally all channels) indexed by output frame.
class Harness {
public:
    using Signal = std::function<void(std::uint64_t frame, Roles& roles)>;
    using StereoSignal = std::function<void(std::uint64_t frame, float& left, float& right)>;

    Harness(const RouteFormat& format, const UpmixParams& params, Signal signal, bool captureAll = false,
            std::uint8_t wiredMask = Route::kStereoMask)
        : signal_(std::move(signal)), captureAll_(captureAll) {
        route.prepare(format, params, wiredMask);
        for (std::size_t r = 0; r < Route::kRoles; ++r) {
            input_[r].assign(Route::kMaxBlockFrames * 2, 0.0f);
            inputPointers_[r] = ((wiredMask | Route::kStereoMask) >> r) & 1u ? input_[r].data() : nullptr;
        }
        for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
            block_[c].assign(Route::kMaxBlockFrames * 2, 0.0f);
            pointers_[c] = block_[c].data();
        }
    }

    Harness(const RouteFormat& format, const UpmixParams& params, StereoSignal stereo, bool captureAll = false)
        : Harness(
              format, params,
              [stereo = std::move(stereo)](std::uint64_t frame, Roles& roles) {
                  stereo(frame, roles[0], roles[1]);
              },
              captureAll) {}

    void push(std::size_t frames, double timeSec, bool seamBefore = false) {
        Roles roles{};
        for (std::size_t i = 0; i < frames; ++i) {
            roles.fill(0.0f);
            signal_(inputFrames + i, roles);
            for (std::size_t r = 0; r < Route::kRoles; ++r) {
                input_[r][i] = roles[r];
            }
        }
        route.push(inputPointers_.data(), frames, timeSec, seamBefore);
        inputFrames += frames;
    }

    void pull(std::size_t frames, double timeSec, bool gapBefore = false) {
        route.pull(pointers_.data(), frames, timeSec, gapBefore);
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
    Signal signal_;
    bool captureAll_;
    std::array<std::vector<float>, Route::kRoles> input_;
    std::array<const float*, Route::kRoles> inputPointers_{};
    std::array<std::vector<float>, Route::kChannelsOut> block_;
    std::array<float*, Route::kChannelsOut> pointers_{};
};

inline Harness::StereoSignal sineOnLeft() {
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
    double amplitude() const { return std::hypot(a, b); }
    // Phase of A*sin(omega*n + phase).
    double phase() const { return std::atan2(b, a); }
};

// Least squares a*sin(wn) + b*cos(wn) over [from, to).
inline SineFit fitSine(const std::vector<float>& y, std::size_t from, std::size_t to, double omega) {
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

inline double fitResidualPeak(const std::vector<float>& y, const SineFit& fit, std::size_t from, std::size_t to) {
    double worst = 0.0;
    for (std::size_t n = from; n < to; ++n) {
        worst = std::max(worst, std::fabs(static_cast<double>(y[n]) - fit.at(n)));
    }
    return worst;
}

// Raised-cosine gains of Fade: frame k of a fade over length frames.
inline double fadeInGain(long k, std::size_t length) {
    if (k < 0) {
        return 0.0;
    }
    if (k >= static_cast<long>(length) - 1) {
        return 1.0;
    }
    return static_cast<float>(0.5 - 0.5 * std::cos(kPi * static_cast<double>(k + 1) / static_cast<double>(length)));
}

inline double fadeOutGain(long k, std::size_t length) {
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
inline double clickMetric(const std::vector<float>& y, const SineFit& s, std::size_t from, std::size_t to,
                          const std::function<double(long)>& gain, std::size_t origin) {
    double worst = 0.0;
    for (std::size_t n = from; n < to; ++n) {
        const double ideal = s.at(n) * gain(static_cast<long>(n) - static_cast<long>(origin));
        worst = std::max(worst, std::fabs(static_cast<double>(y[n]) - ideal));
    }
    return worst;
}

inline double outputOmega(double ratio) {
    return 2.0 * kPi * kToneHz / kRate * ratio;
}

// Peak position of an impulse response with parabolic refinement.
inline double peakPosition(const std::vector<float>& y, std::size_t from, std::size_t to) {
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

struct ImpulseSetup {
    double driftPpm = 0.0;
    std::size_t inBlock = 512;
    std::size_t outBlock = 512;
    double endSec = 4.0;
    std::uint64_t firstFrame = 0;
    std::uint64_t spacing = 9001;
    std::uint8_t wiredMask = Route::kStereoMask;
    RouteMode mode = RouteMode::Auto;
    std::size_t inputRole = 0;
    std::size_t outputChannel = 0;
};

// Impulses on one role every spacing frames from firstFrame; delay = output play time - input capture time.
inline ImpulseResult measureImpulses(const ImpulseSetup& s) {
    const RouteFormat format{kRate, kRate, std::max(s.inBlock, s.outBlock), 2.0};
    Harness h(
        format, plainUpmix(),
        [s](std::uint64_t frame, Roles& roles) {
            roles[s.inputRole] = frame >= s.firstFrame && (frame - s.firstFrame) % s.spacing == 0 ? 0.5f : 0.0f;
        },
        true, s.wiredMask);
    h.route.setMode(s.mode);
    const DeviceClock input{kRate, s.driftPpm, s.inBlock, s.inBlock, 0.0, 0.0};
    const DeviceClock output{kRate, 0.0, s.outBlock, s.outBlock, 0.0, 0.0};
    ClockSim sim(input, output, 11);
    std::vector<double> latencyAtFrame;
    sim.runUntil(
        s.endSec, [&](std::size_t frames, double t) { h.push(frames, t); },
        [&](std::size_t frames, double t) {
            h.pull(frames, t);
            latencyAtFrame.insert(latencyAtFrame.end(), frames, h.route.internalLatencyMs());
        });
    const double inputRate = sim.trueRate(input);
    const double outputRate = sim.trueRate(output);
    ImpulseResult result;
    const std::vector<float>& y = h.output[s.outputChannel];
    for (std::uint64_t j = s.firstFrame; j + s.spacing < h.inputFrames; j += s.spacing) {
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
