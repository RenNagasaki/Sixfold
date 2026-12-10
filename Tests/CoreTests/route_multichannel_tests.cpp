#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "route_harness.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

using namespace sixfold::test;
using sixfold::ActiveMode;
using sixfold::InputFormat;
using sixfold::MeterSnapshot;
using sixfold::Route;
using sixfold::RouteFormat;
using sixfold::RouteMode;
using sixfold::RouteStats;
using sixfold::UpmixParams;

namespace {

constexpr std::size_t kCrossfade = 4800;

// The route under test plus two references with the same input forced to upmix and to passthrough.
struct Trio {
    Trio(const RouteFormat& format, const Harness::Signal& signal, std::uint8_t mask)
        : x(format, UpmixParams{}, signal, true, mask),
          upmix(format, UpmixParams{}, signal, true, mask),
          passthrough(format, UpmixParams{}, signal, true, mask) {
        upmix.route.setMode(RouteMode::Upmix);
        passthrough.route.setMode(RouteMode::Passthrough);
    }

    void push(std::size_t frames, double t) {
        x.push(frames, t);
        upmix.push(frames, t);
        passthrough.push(frames, t);
    }

    void pull(std::size_t frames, double t) {
        x.pull(frames, t);
        upmix.pull(frames, t);
        passthrough.pull(frames, t);
    }

    Harness x;
    Harness upmix;
    Harness passthrough;
};

struct MixEvent {
    std::uint64_t frame = 0;
    bool toPassthrough = false;
    std::size_t length = kCrossfade;
};

// Upmix weight per output frame: raised cosine on a phase that moves linearly from its current value to the
// target over the event's length (Fade semantics, also for a reversal).
std::vector<double> idealMix(std::size_t frames, const std::vector<MixEvent>& events) {
    std::vector<double> a(frames, 1.0);
    double phase = 1.0;
    double from = 1.0;
    double to = 1.0;
    std::size_t length = 1;
    std::uint64_t start = 0;
    bool active = false;
    std::size_t next = 0;
    for (std::size_t n = 0; n < frames; ++n) {
        if (next < events.size() && events[next].frame == n) {
            from = phase;
            to = events[next].toPassthrough ? 0.0 : 1.0;
            length = events[next].length;
            start = n;
            active = true;
            ++next;
        }
        if (active) {
            const std::size_t k = n - start;
            if (k + 1 >= length) {
                phase = to;
                active = false;
            } else {
                phase = from + (to - from) * static_cast<double>(k + 1) / static_cast<double>(length);
            }
        }
        a[n] = 0.5 - 0.5 * std::cos(kPi * phase);
    }
    return a;
}

// max |x - (a * upmix + (1 - a) * passthrough)| over all outputs and [from, to).
double mixError(const Trio& t, const std::vector<double>& a, std::size_t from, std::size_t to) {
    double worst = 0.0;
    for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
        for (std::size_t n = from; n < to; ++n) {
            const double ideal = a[n] * t.upmix.output[c][n] + (1.0 - a[n]) * t.passthrough.output[c][n];
            worst = std::max(worst, std::fabs(t.x.output[c][n] - ideal));
        }
    }
    return worst;
}

void recordSwitch(Harness& h, std::uint64_t& seen, std::vector<MixEvent>& events, std::uint64_t blockStart,
                  std::size_t length) {
    const RouteStats s = h.route.stats();
    if (s.modeSwitches == seen) {
        return;
    }
    seen = s.modeSwitches;
    CHECK(s.crossfadeStartFrame == blockStart);
    events.push_back(MixEvent{s.crossfadeStartFrame, s.activeMode == ActiveMode::Passthrough, length});
}

float tableSine(std::uint64_t frame, double amplitude) {
    return static_cast<float>(amplitude * std::sin(2.0 * kPi * static_cast<double>(frame % 48) / 48.0));
}

}

TEST_CASE("route in passthrough is transparent for 6 and 8 roles: residual, amplitude, phase per output") {
    for (const std::uint8_t mask : {kMask51, kMask71}) {
        CAPTURE(static_cast<int>(mask));
        Harness h(
            RouteFormat{kRate, kRate, 512, 2.0}, plainUpmix(),
            [mask](std::uint64_t frame, Roles& roles) {
                for (std::size_t r = 0; r < Route::kRoles; ++r) {
                    roles[r] = (mask >> r) & 1u ? static_cast<float>(sineAt(frame, kToneHz)) : 0.0f;
                }
            },
            true, mask);
        h.route.setMode(RouteMode::Passthrough);
        const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
        ClockSim sim(clock, clock, 31);
        sim.runUntil(
            3.0, [&](std::size_t frames, double t) { h.push(frames, t); },
            [&](std::size_t frames, double t) { h.pull(frames, t); });
        const RouteStats stats = h.route.stats();
        CHECK(stats.inputFormat == (mask == kMask71 ? InputFormat::Surround71 : InputFormat::Surround51));
        CHECK(stats.activeMode == ActiveMode::Passthrough);
        CHECK(stats.modeSwitches == 0);
        CHECK(stats.underruns == 0);

        const std::size_t from = 72000;
        const std::size_t to = from + 60000;
        const double omega = outputOmega(stats.ratio);
        double phases[Route::kChannelsOut] = {};
        for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
            CAPTURE(c);
            const SineFit fit = fitSine(h.output[c], from, to, omega);
            const double residual = fitResidualPeak(h.output[c], fit, from, to);
            const bool folded = mask == kMask71 && (c == 4 || c == 5);
            const double expected = folded ? 0.70710678 * (kAmplitude + kAmplitude) : kAmplitude;
            phases[c] = fit.phase();
            MESSAGE((mask == kMask71 ? "8 roles" : "6 roles")
                    << " output " << c << ": residual " << residual << ", amplitude " << fit.amplitude()
                    << " (expected " << expected << "), phase " << phases[c] << " rad");
            CHECK(residual <= 1e-4);
            CHECK(std::fabs(fit.amplitude() - expected) <= 1e-4);
        }
        for (std::size_t c = 1; c < Route::kChannelsOut; ++c) {
            CHECK(std::fabs(phases[c] - phases[0]) <= 1e-3);
        }
    }
}

TEST_CASE("route in passthrough delivers an impulse on every 5.1 role after the reported latency +-1 frame") {
    for (std::size_t role = 0; role < 6; ++role) {
        CAPTURE(role);
        ImpulseSetup setup;
        setup.firstFrame = 2 * 48000 + 123;
        setup.wiredMask = kMask51;
        setup.mode = RouteMode::Passthrough;
        setup.inputRole = role;
        setup.outputChannel = role;
        const ImpulseResult r = measureImpulses(setup);
        MESSAGE("role " << role << ": " << r.impulses << " impulses, max |delay - reported latency| = "
                        << r.maxErrorFrames << " frames");
        CHECK(r.impulses >= 10);
        CHECK(r.maxErrorFrames <= 1.0);
    }
}

TEST_CASE("route auto switches stereo -> 5.1 -> stereo with click-free crossfades") {
    const auto signal = [](std::uint64_t frame, Roles& roles) {
        roles[0] = static_cast<float>(sineAt(frame, kToneHz));
        roles[1] = static_cast<float>(sineAt(frame, 1500.0, 0.4));
        if (frame >= 24000 && frame < 48000) {
            roles[2] = static_cast<float>(sineAt(frame, 700.0, 0.3));
        }
    };
    Trio t(RouteFormat{kRate, kRate, 512, 2.0}, signal, kMask51);
    t.x.route.setDetectHold(5.0f);
    const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
    ClockSim sim(clock, clock, 41);
    std::vector<MixEvent> events;
    std::uint64_t seen = 0;
    sim.runUntil(
        6.8, [&](std::size_t frames, double time) { t.push(frames, time); },
        [&](std::size_t frames, double time) {
            const std::uint64_t blockStart = t.x.outputFrames;
            t.pull(frames, time);
            recordSwitch(t.x, seen, events, blockStart, kCrossfade);
        });
    const RouteStats stats = t.x.route.stats();
    REQUIRE(events.size() == 2);
    CHECK(events[0].toPassthrough);
    CHECK_FALSE(events[1].toPassthrough);
    MESSAGE("switch to passthrough at output frame " << events[0].frame << ", back to upmix at " << events[1].frame);
    CHECK(events[0].frame >= 24000);
    CHECK(events[0].frame <= 24000 + 2400);
    CHECK(events[1].frame >= 48000 + 5 * 48000 - 2400);
    CHECK(events[1].frame <= 48000 + 5 * 48000 + 2400);
    CHECK(stats.inputFormat == InputFormat::Stereo);
    CHECK(stats.activeMode == ActiveMode::Upmix);
    CHECK(stats.underruns == 0);
    CHECK(stats.excessDiscards == 0);

    const std::vector<double> a = idealMix(t.x.output[0].size(), events);
    const double error = mixError(t, a, 0, t.x.output[0].size());
    MESSAGE("auto switch click metric " << error);
    CHECK(error <= kClickLimit);
}

TEST_CASE("route manual overrides and a reversal 50 ms into a crossfade are click-free") {
    const auto signal = [](std::uint64_t frame, Roles& roles) {
        roles[0] = static_cast<float>(sineAt(frame, kToneHz));
        roles[1] = static_cast<float>(sineAt(frame, 1500.0, 0.4));
        roles[3] = static_cast<float>(sineAt(frame, 60.0, 0.2));
    };
    Trio t(RouteFormat{kRate, kRate, 512, 2.0}, signal, kMask51);
    const DeviceClock input{kRate, 0.0, 512, 512, 0.0, 0.0};
    const DeviceClock output{kRate, 0.0, 480, 480, 0.0, 0.0};
    ClockSim sim(input, output, 43);
    t.x.route.setMode(RouteMode::Upmix);
    std::vector<MixEvent> events;
    std::uint64_t seen = 0;
    int step = 0;
    int blocksSinceReverse = -1;
    sim.runUntil(
        4.5, [&](std::size_t frames, double time) { t.push(frames, time); },
        [&](std::size_t frames, double time) {
            const double now = sim.now();
            std::size_t length = kCrossfade;
            if (step == 0 && now >= 1.0) {
                t.x.route.setMode(RouteMode::Passthrough);
                ++step;
            } else if (step == 1 && now >= 2.0) {
                t.x.route.setMode(RouteMode::Upmix);
                ++step;
            } else if (step == 2 && now >= 3.0) {
                t.x.route.setMode(RouteMode::Passthrough);
                blocksSinceReverse = 0;
                ++step;
            } else if (step == 3 && blocksSinceReverse == 5) {
                t.x.route.setMode(RouteMode::Upmix);
                length = 2400;
                ++step;
            } else if (step == 4 && now >= 4.0) {
                t.x.route.setMode(RouteMode::Auto);
                ++step;
            }
            const std::uint64_t blockStart = t.x.outputFrames;
            t.pull(frames, time);
            recordSwitch(t.x, seen, events, blockStart, length);
            if (blocksSinceReverse >= 0) {
                ++blocksSinceReverse;
            }
        });
    REQUIRE(step == 5);
    REQUIRE(events.size() == 5);
    CHECK(events[3].frame - events[2].frame == 2400);
    CHECK_FALSE(events[3].toPassthrough);
    CHECK(events[4].toPassthrough);
    const RouteStats stats = t.x.route.stats();
    CHECK(stats.modeSwitches == 5);
    CHECK(stats.activeMode == ActiveMode::Passthrough);
    CHECK(stats.inputFormat == InputFormat::Surround51);
    CHECK(stats.underruns == 0);

    const std::vector<double> a = idealMix(t.x.output[0].size(), events);
    const double error = mixError(t, a, 0, t.x.output[0].size());
    MESSAGE("manual overrides and reversal click metric " << error);
    CHECK(error <= kClickLimit);
}

TEST_CASE("route underrun during a crossfade resumes in the target mode without an extra switch") {
    const auto signal = [](std::uint64_t frame, Roles& roles) {
        roles[0] = static_cast<float>(sineAt(frame, kToneHz));
        roles[1] = static_cast<float>(sineAt(frame, 1500.0, 0.4));
    };
    Trio t(RouteFormat{kRate, kRate, 512, 2.0}, signal, kMask51);
    const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
    ClockSim sim(clock, clock, 47);
    std::vector<MixEvent> events;
    std::uint64_t seen = 0;
    bool requested = false;
    std::uint64_t underrunBlock = 0;
    std::uint64_t resumeBlock = 0;
    sim.runUntil(
        2.0,
        [&](std::size_t frames, double time) {
            if (sim.now() < 1.02 || sim.now() >= 1.07) {
                t.push(frames, time);
            }
        },
        [&](std::size_t frames, double time) {
            if (!requested && sim.now() >= 1.0) {
                requested = true;
                t.x.route.setMode(RouteMode::Passthrough);
            }
            const std::uint64_t blockStart = t.x.outputFrames;
            const std::uint64_t underrunsBefore = t.x.route.stats().underruns;
            t.pull(frames, time);
            recordSwitch(t.x, seen, events, blockStart, kCrossfade);
            const RouteStats s = t.x.route.stats();
            if (s.underruns != underrunsBefore) {
                underrunBlock = blockStart;
            }
            if (underrunBlock != 0 && resumeBlock == 0 && !s.priming) {
                resumeBlock = blockStart;
            }
        });
    REQUIRE(events.size() == 1);
    REQUIRE(underrunBlock != 0);
    REQUIRE(resumeBlock != 0);
    CHECK(underrunBlock < events[0].frame + kCrossfade);
    const RouteStats stats = t.x.route.stats();
    CHECK(stats.modeSwitches == 1);
    CHECK(stats.underruns == 1);
    CHECK(stats.activeMode == ActiveMode::Passthrough);

    const std::vector<double> a = idealMix(t.x.output[0].size(), events);
    const double before = mixError(t, a, 0, static_cast<std::size_t>(resumeBlock));
    MESSAGE("crossfade until the underrun: click metric " << before);
    CHECK(before <= kClickLimit);
    for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
        CAPTURE(c);
        const auto& x = t.x.output[c];
        const auto& p = t.passthrough.output[c];
        CHECK(std::equal(x.begin() + static_cast<long>(resumeBlock), x.end(), p.begin() + static_cast<long>(resumeBlock)));
    }
}

TEST_CASE("route mode change while priming jumps to the target without a crossfade or a switch count") {
    for (const int pullsBefore : {0, 1}) {
        CAPTURE(pullsBefore);
        const auto signal = [](std::uint64_t frame, Roles& roles) {
            roles[0] = static_cast<float>(sineAt(frame, kToneHz));
            roles[1] = static_cast<float>(sineAt(frame, 1500.0, 0.4));
        };
        Trio t(RouteFormat{kRate, kRate, 512, 2.0}, signal, kMask51);
        const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
        ClockSim sim(clock, clock, 53);
        int pulls = 0;
        sim.runUntil(
            1.0, [&](std::size_t frames, double time) { t.push(frames, time); },
            [&](std::size_t frames, double time) {
                if (pulls++ == pullsBefore) {
                    REQUIRE(t.x.route.priming());
                    t.x.route.setMode(RouteMode::Passthrough);
                }
                t.pull(frames, time);
            });
        CHECK(t.x.route.stats().modeSwitches == 0);
        CHECK(t.x.route.stats().activeMode == ActiveMode::Passthrough);
        for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
            CAPTURE(c);
            CHECK(t.x.output[c] == t.passthrough.output[c]);
        }
    }
}

TEST_CASE("route test tone on C in passthrough appears only on output C") {
    Harness h(
        RouteFormat{kRate, kRate, 512, 2.0}, plainUpmix(),
        [](std::uint64_t frame, Roles& roles) {
            for (std::size_t r = 0; r < 6; ++r) {
                roles[r] = static_cast<float>(sineAt(frame, kToneHz));
            }
        },
        true, kMask51);
    h.route.setMode(RouteMode::Passthrough);
    const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
    ClockSim sim(clock, clock, 59);
    auto run = [&](double until) {
        sim.runUntil(
            until, [&](std::size_t frames, double t) { h.push(frames, t); },
            [&](std::size_t frames, double t) { h.pull(frames, t); });
    };
    run(0.5);
    const std::size_t toneStart = h.outputFrames;
    h.route.setTestTone(2);
    run(0.9);
    const std::size_t from = toneStart + 4800;
    const std::size_t to = h.outputFrames;
    for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
        if (c == 2) {
            continue;
        }
        CAPTURE(c);
        for (std::size_t n = from; n < to; ++n) {
            REQUIRE(h.output[c][n] == 0.0f);
        }
    }
    double sum = 0.0;
    REQUIRE(from + 9600 <= to);
    for (std::size_t n = from; n < from + 9600; ++n) {
        sum += static_cast<double>(h.output[2][n]) * h.output[2][n];
    }
    CHECK(std::sqrt(sum / 9600.0) == doctest::Approx(0.1).epsilon(1e-4));
}

TEST_CASE("route test tone keeps 0.1 RMS without modulation through a mode crossfade") {
    Harness h(
        RouteFormat{kRate, kRate, 512, 2.0}, UpmixParams{},
        [](std::uint64_t frame, Roles& roles) {
            roles[0] = static_cast<float>(sineAt(frame, kToneHz));
            roles[1] = static_cast<float>(sineAt(frame, 1500.0, 0.4));
        },
        true, kMask51);
    const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
    ClockSim sim(clock, clock, 61);
    std::size_t switchFrame = 0;
    sim.runUntil(
        1.0, [&](std::size_t frames, double t) { h.push(frames, t); },
        [&](std::size_t frames, double t) {
            if (sim.now() >= 0.3) {
                h.route.setTestTone(2);
            }
            if (switchFrame == 0 && sim.now() >= 0.6) {
                switchFrame = h.outputFrames;
                h.route.setMode(RouteMode::Passthrough);
            }
            h.pull(frames, t);
        });
    REQUIRE(h.route.stats().modeSwitches == 1);
    double lowest = 1.0;
    double highest = 0.0;
    for (std::size_t start = switchFrame - 9600; start + 480 <= switchFrame + 9600; start += 480) {
        double sum = 0.0;
        for (std::size_t n = start; n < start + 480; ++n) {
            sum += static_cast<double>(h.output[2][n]) * h.output[2][n];
        }
        const double rms = std::sqrt(sum / 480.0);
        lowest = std::min(lowest, rms);
        highest = std::max(highest, rms);
    }
    MESSAGE("tone RMS per 10 ms window around the crossfade: " << lowest << " .. " << highest);
    CHECK(std::fabs(lowest - 0.1) <= 1e-4);
    CHECK(std::fabs(highest - 0.1) <= 1e-4);
    for (std::size_t c : {0, 1, 3, 4, 5}) {
        for (std::size_t n = switchFrame - 9600; n < switchFrame + 9600; ++n) {
            REQUIRE(h.output[c][n] == 0.0f);
        }
    }
}

TEST_CASE("route with only Lb/Rb active detects 7.1 and folds them into Ls/Rs at 0.70710678") {
    Harness h(
        RouteFormat{kRate, kRate, 512, 2.0}, UpmixParams{},
        [](std::uint64_t frame, Roles& roles) {
            roles[6] = static_cast<float>(sineAt(frame, kToneHz));
            roles[7] = static_cast<float>(-sineAt(frame, kToneHz));
        },
        true, kMask71);
    const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
    ClockSim sim(clock, clock, 67);
    sim.runUntil(
        2.0, [&](std::size_t frames, double t) { h.push(frames, t); },
        [&](std::size_t frames, double t) { h.pull(frames, t); });
    const RouteStats stats = h.route.stats();
    CHECK(stats.inputFormat == InputFormat::Surround71);
    CHECK(stats.activeMode == ActiveMode::Passthrough);
    const double omega = outputOmega(stats.ratio);
    for (std::size_t c : {4, 5}) {
        CAPTURE(c);
        const SineFit fit = fitSine(h.output[c], 48000, 96000, omega);
        const double residual = fitResidualPeak(h.output[c], fit, 48000, 96000);
        MESSAGE("output " << c << ": amplitude " << fit.amplitude() << ", residual " << residual);
        CHECK(std::fabs(fit.amplitude() - 0.70710678 * kAmplitude) <= 1e-4);
        CHECK(residual <= 1e-4);
    }
    for (std::size_t c = 0; c < 4; ++c) {
        CAPTURE(c);
        for (float x : h.output[c]) {
            REQUIRE(x == 0.0f);
        }
    }
}

TEST_CASE("route meters report every wired input role by role index, unwired roles 0") {
    for (const std::uint8_t mask : {kMask71, std::uint8_t{0x0F}}) {
        CAPTURE(static_cast<int>(mask));
        Harness h(
            RouteFormat{kRate, kRate, 512, 2.0}, plainUpmix(),
            [](std::uint64_t frame, Roles& roles) {
                for (std::size_t r = 0; r < Route::kRoles; ++r) {
                    roles[r] = tableSine(frame, 0.05 * static_cast<double>(r + 1));
                }
            },
            false, mask);
        const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
        ClockSim sim(clock, clock, 71);
        auto run = [&](double until) {
            sim.runUntil(
                until, [&](std::size_t frames, double t) { h.push(frames, t); },
                [&](std::size_t frames, double t) { h.pull(frames, t); });
        };
        MeterSnapshot input;
        MeterSnapshot output;
        run(0.5);
        h.route.readMeters(input, output);
        run(0.52);
        h.route.readMeters(input, output);
        CHECK(input.channels == (mask == kMask71 ? 8u : 4u));
        CHECK(input.frames == 46 * 512);
        for (std::size_t r = 0; r < Route::kRoles; ++r) {
            CAPTURE(r);
            if ((mask >> r) & 1u) {
                CHECK(input.peak[r] == doctest::Approx(0.05 * static_cast<double>(r + 1)).epsilon(1e-5));
                CHECK(input.rms[r] == doctest::Approx(0.05 * static_cast<double>(r + 1) / std::sqrt(2.0)).epsilon(1e-4));
            } else {
                CHECK(input.peak[r] == 0.0f);
                CHECK(input.rms[r] == 0.0f);
            }
        }
    }
}

TEST_CASE("route push and pull with 8 roles do not allocate through detector, crossfades, fold, seams and gaps") {
    Harness h(
        RouteFormat{44100.0, 48000.0, 1024, 5.0}, UpmixParams{},
        [](std::uint64_t frame, Roles& roles) {
            const double t = static_cast<double>(frame) / 44100.0;
            roles[0] = tableSine(frame, 0.5);
            roles[1] = tableSine(frame + 7, 0.4);
            if (t >= 0.5 && t < 1.5) {
                roles[2] = tableSine(frame, 0.3);
            }
            if (t >= 1.0 && t < 2.0) {
                roles[6] = tableSine(frame, 0.2);
            }
        },
        false, kMask71);
    h.capture = false;
    h.route.setDetectHold(5.0f);
    const DeviceClock input{44100.0, 120.0, 441, 441, 0.0, 0.0005};
    const DeviceClock output{48000.0, 0.0, 1024, 1024, 0.0, 0.0005};
    ClockSim sim(input, output, 73);
    bool injected = false;
    int seamPushes = 0;
    int gaps = 0;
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
            bool seam = false;
            if (now >= 2.5 && seamPushes < 2) {
                ++seamPushes;
                seam = true;
            }
            h.push(frames, t, seam);
        },
        [&](std::size_t frames, double t) {
            const double now = sim.now();
            if (now >= 2.2 && now < 2.22) {
                h.route.setMode(RouteMode::Upmix);
            }
            if (now >= 2.25 && now < 2.27) {
                h.route.setMode(RouteMode::Passthrough);
            }
            if (now >= 2.6 && now < 2.62) {
                h.route.setTestTone(static_cast<int>(now * 1000.0) % 6);
            }
            if (now >= 2.7 && now < 2.72) {
                h.route.setTestTone(-1);
            }
            bool gap = false;
            if ((gaps == 0 && now >= 1.2) || (gaps == 1 && now >= 4.5)) {
                ++gaps;
                gap = true;
            }
            if (now >= 5.5) {
                h.route.requestStop();
            }
            h.pull(frames, t, gap);
        });
    const RouteStats stats = h.route.stats();
    CHECK(scope.allocations() == 0);
    CHECK(scope.deallocations() == 0);
    MESSAGE("switches " << stats.modeSwitches << ", seam fades " << stats.inputSeamFades << ", skipped "
                        << stats.inputSeamsSkipped << ", gap fades " << stats.outputGapFades);
    CHECK(stats.modeSwitches >= 3);
    CHECK(stats.inputSeamFades == 3);
    CHECK(stats.inputSeamsSkipped == 0);
    CHECK(stats.outputGapFades == 2);
    CHECK(stats.underruns == 1);
    CHECK(stats.excessDiscards == 1);
    CHECK(h.route.isSilent());
}

TEST_CASE("route pull CPU time with 8 roles at 32-frame blocks (reported)") {
    Harness h(
        RouteFormat{kRate, kRate, 32, 2.0}, UpmixParams{},
        [](std::uint64_t frame, Roles& roles) {
            for (std::size_t r = 0; r < Route::kRoles; ++r) {
                roles[r] = tableSine(frame + r, 0.3);
            }
        },
        false, kMask71);
    const DeviceClock clock{kRate, 0.0, 32, 32, 0.0, 0.0};
    ClockSim sim(clock, clock, 79);
    using Clock = std::chrono::steady_clock;
    Clock::duration total{};
    Clock::duration worst{};
    std::uint64_t timed = 0;
    sim.runUntil(
        5.0, [&](std::size_t frames, double t) { h.push(frames, t); },
        [&](std::size_t frames, double t) {
            const auto start = Clock::now();
            h.pull(frames, t);
            const auto elapsed = Clock::now() - start;
            if (sim.now() >= 1.0) {
                total += elapsed;
                worst = std::max(worst, elapsed);
                ++timed;
            }
        });
    const RouteStats stats = h.route.stats();
    CHECK(stats.inputFormat == InputFormat::Surround71);
    CHECK(stats.activeMode == ActiveMode::Passthrough);
    CHECK(stats.underruns == 0);
    const double meanUs = std::chrono::duration<double, std::micro>(total).count() / static_cast<double>(timed);
    const double worstUs = std::chrono::duration<double, std::micro>(worst).count();
    MESSAGE("pull with 8 roles at 32-frame blocks: mean " << meanUs << " us, max " << worstUs << " us over "
                                                           << timed << " blocks (block period 666.7 us)");
    CHECK(timed == 6000);
}

namespace {

struct LongRunResult {
    double maxDriftError = 0.0;
    double averageDriftError = 0.0;
    double maxFillError = 0.0;
    RouteStats stats;
};

// 6 roles in passthrough at +300 ppm, 512/512 blocks; checked after a 10 s settle like the M1 drift runs.
LongRunResult runPassthroughDrift(double seconds) {
    const double drift = 300.0;
    Harness h(
        RouteFormat{kRate, kRate, 512, 2.0}, plainUpmix(),
        [](std::uint64_t frame, Roles& roles) {
            for (std::size_t r = 0; r < 6; ++r) {
                roles[r] = tableSine(frame, 0.5);
            }
        },
        false, kMask51);
    h.capture = false;
    h.route.setMode(RouteMode::Passthrough);
    const DeviceClock input{kRate, drift, 512, 512, 0.0, 0.0};
    const DeviceClock output{kRate, 0.0, 512, 512, 0.0, 0.0};
    ClockSim sim(input, output, 97);
    LongRunResult result;
    double weighted = 0.0;
    double weight = 0.0;
    double previous = 0.0;
    sim.runUntil(
        seconds, [&](std::size_t frames, double t) { h.push(frames, t); },
        [&](std::size_t frames, double t) {
            h.pull(frames, t);
            const double now = sim.now();
            const RouteStats s = h.route.stats();
            if (now >= 10.0) {
                result.maxDriftError = std::max(result.maxDriftError, std::fabs(s.driftPpm - drift));
                result.maxFillError = std::max(result.maxFillError, std::fabs(s.fillFrames - s.targetFillFrames));
            }
            if (now >= seconds - 60.0) {
                weighted += s.driftPpm * (now - previous);
                weight += now - previous;
            }
            previous = now;
        });
    result.averageDriftError = weighted / weight - drift;
    result.stats = h.route.stats();
    return result;
}

void checkPassthroughDrift(double seconds) {
    const LongRunResult r = runPassthroughDrift(seconds);
    MESSAGE("6 roles passthrough +300 ppm for " << seconds << " s: max drift error " << r.maxDriftError
                                                << " ppm, last 60 s average error " << r.averageDriftError
                                                << " ppm, max fill error " << r.maxFillError << " frames, latency "
                                                << r.stats.internalLatencyMs << " ms");
    CHECK(r.maxDriftError <= 5.0);
    CHECK(std::fabs(r.averageDriftError) <= 2.0);
    CHECK(r.maxFillError <= 128.0);
    CHECK(r.stats.underruns == 0);
    CHECK(r.stats.overruns == 0);
    CHECK(r.stats.excessDiscards == 0);
    CHECK(r.stats.modeSwitches == 0);
    CHECK(r.stats.inputFormat == InputFormat::Surround51);
    CHECK(r.stats.activeMode == ActiveMode::Passthrough);
}

}

TEST_CASE("route with 6 roles in passthrough tracks +300 ppm within the M1 limits (70 s)") {
    checkPassthroughDrift(70.0);
}

TEST_SUITE("long") {
    TEST_CASE("route with 6 roles in passthrough tracks +300 ppm within the M1 limits (1 h)") {
        checkPassthroughDrift(3600.0);
    }
}
