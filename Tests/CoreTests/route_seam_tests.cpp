#include "doctest/doctest.h"

#include "route_harness.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

using namespace sixfold::test;
using sixfold::Route;
using sixfold::RouteFormat;
using sixfold::RouteStats;

namespace {

constexpr std::size_t kDip = 120;
constexpr std::uint64_t kCut = 100;
// A multiple of 48 frames: the 1 kHz input is at a zero crossing, so a 100-frame cut jumps by 0.25.
constexpr std::uint64_t kSeam = 60 * 512;

struct Dip {
    std::uint64_t first = 0;
    std::uint64_t last = 0;
    std::size_t fall = kDip;
    std::size_t rise = kDip;
};

double dipGain(const std::vector<Dip>& dips, std::uint64_t j) {
    double g = 1.0;
    for (const Dip& d : dips) {
        if (j + d.fall >= d.first && j < d.first) {
            g *= fadeOutGain(static_cast<long>(j + d.fall - d.first), d.fall);
        } else if (j >= d.first && j < d.last) {
            g = 0.0;
        } else if (j >= d.last && j < d.last + d.rise) {
            g *= fadeInGain(static_cast<long>(j - d.last), d.rise);
        }
    }
    return g;
}

// 1 kHz sine whose source position skips kCut frames at every seam (the audio that was cut away).
std::function<double(std::uint64_t)> cutSine(std::vector<std::uint64_t> seams) {
    return [seams = std::move(seams)](std::uint64_t j) {
        const auto cuts = static_cast<std::uint64_t>(std::upper_bound(seams.begin(), seams.end(), j) - seams.begin());
        return sineAt(j + cuts * kCut, kToneHz);
    };
}

struct Lane {
    std::function<double(std::uint64_t)> source;
    bool flagSeams = false;
    std::vector<std::size_t> gapBlocks = {};
};

struct SeamRun {
    std::size_t block = 512;
    double safetyMs = 2.0;
    std::vector<std::uint64_t> seams;
    double seconds = 1.5;
    std::size_t preRollBlocks = 0;
};

// Runs the lanes in lockstep on one deterministic clock: before output block k the input up to frame
// k * block (+ pre-roll) is pushed, split at the seam positions; lanes with flagSeams mark them.
using Lanes = std::vector<std::unique_ptr<Harness>>;

Lanes runLanes(const SeamRun& run, const std::vector<Lane>& lanes,
               const std::function<void(std::size_t, Lanes&)>& beforePull = {}) {
    Lanes harnesses;
    for (const Lane& lane : lanes) {
        auto source = lane.source;
        harnesses.push_back(std::make_unique<Harness>(
            RouteFormat{kRate, kRate, run.block, run.safetyMs}, plainUpmix(),
            [source](std::uint64_t frame, Roles& roles) {
                roles[0] = static_cast<float>(source(frame));
                roles[1] = roles[0];
            },
            true));
    }
    std::size_t nextSeam = 0;
    const auto blocks = static_cast<std::size_t>(run.seconds * kRate) / run.block;
    for (std::size_t k = 0; k < blocks; ++k) {
        const std::uint64_t target = static_cast<std::uint64_t>((k + run.preRollBlocks) * run.block);
        std::uint64_t position = harnesses[0]->inputFrames;
        while (position < target) {
            std::size_t marks = 0;
            while (nextSeam < run.seams.size() && run.seams[nextSeam] == position) {
                ++marks;
                ++nextSeam;
            }
            const std::uint64_t stop =
                nextSeam < run.seams.size() ? std::min(target, run.seams[nextSeam]) : target;
            const auto frames = static_cast<std::size_t>(stop - position);
            const double time = static_cast<double>(stop) / kRate;
            for (std::size_t i = 0; i < harnesses.size(); ++i) {
                const bool flag = lanes[i].flagSeams && marks > 0;
                for (std::size_t extra = 1; flag && extra < marks; ++extra) {
                    harnesses[i]->push(0, time, true);
                }
                harnesses[i]->push(frames, time, flag);
            }
            position = stop;
        }
        if (beforePull) {
            beforePull(k, harnesses);
        }
        for (std::size_t i = 0; i < harnesses.size(); ++i) {
            const auto& gaps = lanes[i].gapBlocks;
            const bool gap = std::find(gaps.begin(), gaps.end(), k) != gaps.end();
            harnesses[i]->pull(run.block, static_cast<double>(k * run.block) / kRate, gap);
        }
    }
    return harnesses;
}

double maxDifference(const Harness& a, const Harness& b) {
    double worst = 0.0;
    for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
        for (std::size_t n = 0; n < a.output[c].size(); ++n) {
            worst = std::max(worst, std::fabs(static_cast<double>(a.output[c][n]) - b.output[c][n]));
        }
    }
    return worst;
}

double peakSecondDifference(const std::vector<float>& y, std::size_t from, std::size_t to) {
    double worst = 0.0;
    for (std::size_t n = std::max<std::size_t>(from, 1); n < to && n + 1 < y.size(); ++n) {
        worst = std::max(worst, std::fabs(static_cast<double>(y[n + 1]) - 2.0 * y[n] + y[n - 1]));
    }
    return worst;
}

std::size_t argmaxSecondDifference(const std::vector<float>& y, std::size_t from, std::size_t to) {
    std::size_t best = from;
    double worst = -1.0;
    for (std::size_t n = from; n < to; ++n) {
        const double d = std::fabs(static_cast<double>(y[n + 1]) - 2.0 * y[n] + y[n - 1]);
        if (d > worst) {
            worst = d;
            best = n;
        }
    }
    return best;
}

// Output frame with the lowest 24-frame energy in [from, to): the bottom of a dip.
std::size_t dipBottom(const std::vector<float>& y, std::size_t from, std::size_t to) {
    std::size_t best = from;
    double lowest = 1e30;
    for (std::size_t n = from; n + 24 < to; ++n) {
        double e = 0.0;
        for (std::size_t i = n; i < n + 24; ++i) {
            e += static_cast<double>(y[i]) * y[i];
        }
        if (e < lowest) {
            lowest = e;
            best = n + 12;
        }
    }
    return best;
}

double raisedCosine(double phase) {
    phase = std::clamp(phase, 0.0, 1.0);
    return 0.5 - 0.5 * std::cos(kPi * phase);
}

// Click metric of one dip in the output domain: y against fitted sines before/after the cut times the
// ideal fall/rise curves. The cut position (fractional output frame) is the best-aligned one.
double dipClickMetric(const std::vector<float>& y, double omega, std::size_t bottom, std::size_t fall,
                      std::size_t rise, std::size_t fitBeforeTo, std::size_t fitAfterFrom, std::size_t fitLength) {
    const SineFit before = fitSine(y, fitBeforeTo - fitLength, fitBeforeTo, omega);
    const SineFit after = fitSine(y, fitAfterFrom, fitAfterFrom + fitLength, omega);
    const std::size_t from = bottom - fall - 64;
    const std::size_t to = bottom + rise + 64;
    auto metric = [&](double origin) {
        double worst = 0.0;
        for (std::size_t n = from; n < to; ++n) {
            const double u = static_cast<double>(n) - origin;
            double ideal = 0.0;
            if (u <= -1.0) {
                ideal = raisedCosine(-(u + 1.0) / static_cast<double>(fall)) * before.at(n);
            } else if (u >= 0.0) {
                ideal = raisedCosine((u + 1.0) / static_cast<double>(rise)) * after.at(n);
            }
            worst = std::max(worst, std::fabs(static_cast<double>(y[n]) - ideal));
        }
        return worst;
    };
    double best = 1e30;
    double bestOrigin = static_cast<double>(bottom);
    for (double origin = static_cast<double>(bottom) - 8.0; origin <= static_cast<double>(bottom) + 8.0;
         origin += 0.25) {
        const double m = metric(origin);
        if (m < best) {
            best = m;
            bestOrigin = origin;
        }
    }
    for (double origin = bestOrigin - 0.25; origin <= bestOrigin + 0.25; origin += 0.01) {
        best = std::min(best, metric(origin));
    }
    return best;
}

}

TEST_CASE("route input seam dip is click-free against the ideal dip, counted once, latency unchanged") {
    const std::vector<std::uint64_t> seams{kSeam};
    const auto source = cutSine(seams);
    const std::vector<Dip> dips{Dip{kSeam, kSeam}};
    SeamRun run;
    run.seams = seams;
    double latencyAtSeam = 0.0;
    const Lanes lanes = runLanes(
        run,
        {Lane{source, true},
         Lane{[source, dips](std::uint64_t j) { return source(j) * dipGain(dips, j); }, false},
         Lane{source, false}, Lane{[](std::uint64_t j) { return sineAt(j, kToneHz); }, false}},
        [&](std::size_t k, Lanes& running) {
            if (k * 512 == kSeam) {
                latencyAtSeam = running[0]->route.internalLatencyMs();
            }
        });
    const Harness& dipped = *lanes[0];
    const Harness& ideal = *lanes[1];
    const Harness& undipped = *lanes[2];
    const Harness& continuous = *lanes[3];
    const RouteStats stats = dipped.route.stats();
    const double click = maxDifference(dipped, ideal);
    MESSAGE("seam dip click metric against the ideal dip: " << click);
    CHECK(click <= kClickLimit);
    CHECK(stats.inputSeamFades == 1);
    CHECK(stats.inputSeamsSkipped == 0);
    CHECK(stats.underruns == 0);
    CHECK(undipped.route.stats().inputSeamFades == 0);
    CHECK(std::fabs(stats.internalLatencyMs - undipped.route.stats().internalLatencyMs) * 48.0 <= 1.0);
    CHECK(std::fabs(stats.internalLatencyMs - continuous.route.stats().internalLatencyMs) * 48.0 <= 1.0);

    const auto estimate = static_cast<std::size_t>(static_cast<double>(kSeam) + latencyAtSeam * 48.0);
    const std::size_t centre = argmaxSecondDifference(undipped.output[0], estimate - 300, estimate + 300);
    const std::size_t from = centre - kDip;
    const std::size_t to = centre + kDip;
    const double reference = peakSecondDifference(continuous.output[0], from, to);
    const double withoutDip = peakSecondDifference(undipped.output[0], from, to);
    const double withDip = peakSecondDifference(dipped.output[0], from, to);
    MESSAGE("peak second difference within +-2.5 ms of the seam: continuous " << reference << ", undipped "
                                                                             << withoutDip << " ("
                                                                             << withoutDip / reference
                                                                             << "x), dipped " << withDip << " ("
                                                                             << withDip / reference << "x)");
    CHECK(withoutDip >= 10.0 * reference);
    CHECK(withDip <= 1.5 * reference);
    CHECK(static_cast<double>(centre) == doctest::Approx(static_cast<double>(estimate)).epsilon(0.0005));
}

TEST_CASE("route three seams 512 frames apart before the output reaches the first get three dips") {
    const std::vector<std::uint64_t> seams{kSeam, kSeam + 512, kSeam + 1024};
    const auto source = cutSine(seams);
    const std::vector<Dip> dips{Dip{seams[0], seams[0]}, Dip{seams[1], seams[1]}, Dip{seams[2], seams[2]}};
    SeamRun run;
    run.seams = seams;
    const auto lanes = runLanes(
        run, {Lane{source, true}, Lane{[source, dips](std::uint64_t j) { return source(j) * dipGain(dips, j); }, false}});
    const double click = maxDifference(*lanes[0], *lanes[1]);
    MESSAGE("three seams: click metric " << click);
    CHECK(click <= kClickLimit);
    CHECK(lanes[0]->route.stats().inputSeamFades == 3);
    CHECK(lanes[0]->route.stats().inputSeamsSkipped == 0);
}

TEST_CASE("route merges two seams at one position or closer than 5 ms into one dip and counts both") {
    for (const std::uint64_t distance : {std::uint64_t{0}, std::uint64_t{144}}) {
        CAPTURE(distance);
        const std::vector<std::uint64_t> seams{kSeam, kSeam + distance};
        const auto source = cutSine(seams);
        const std::vector<Dip> dips{Dip{kSeam, kSeam + distance}};
        SeamRun run;
        run.seams = seams;
        const auto lanes = runLanes(
            run,
            {Lane{source, true}, Lane{[source, dips](std::uint64_t j) { return source(j) * dipGain(dips, j); }, false}});
        const double click = maxDifference(*lanes[0], *lanes[1]);
        MESSAGE("two seams " << distance << " frames apart: click metric " << click);
        CHECK(click <= kClickLimit);
        CHECK(lanes[0]->route.stats().inputSeamFades == 2);
        CHECK(lanes[0]->route.stats().inputSeamsSkipped == 0);
    }
}

TEST_CASE("route skips a seam inside the priming trim") {
    const std::vector<std::uint64_t> seams{256};
    const auto source = cutSine(seams);
    SeamRun run;
    run.seams = seams;
    run.seconds = 0.5;
    run.preRollBlocks = 8;
    const auto lanes = runLanes(run, {Lane{source, true}, Lane{source, false}});
    const RouteStats stats = lanes[0]->route.stats();
    CHECK(stats.inputSeamFades == 0);
    CHECK(stats.inputSeamsSkipped == 1);
    CHECK_FALSE(stats.priming);
    for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
        CHECK(lanes[0]->output[c] == lanes[1]->output[c]);
    }
}

TEST_CASE("route with 32-frame blocks and safety 0 shortens the fall (reported)") {
    const std::uint64_t seam = 960 * 32;
    const std::vector<std::uint64_t> seams{seam};
    const auto source = cutSine(seams);
    SeamRun run;
    run.block = 32;
    run.safetyMs = 0.0;
    run.seams = seams;
    double latencyAtSeam = 0.0;
    const Lanes lanes = runLanes(
        run, {Lane{source, true}, Lane{[](std::uint64_t j) { return sineAt(j, kToneHz); }, false}},
        [&](std::size_t k, Lanes& running) {
            if (k * 32 == seam) {
                latencyAtSeam = running[0]->route.internalLatencyMs();
            }
        });
    const RouteStats stats = lanes[0]->route.stats();
    CHECK(stats.inputSeamFades == 1);
    CHECK(stats.inputSeamsSkipped == 0);
    CHECK(stats.underruns == 0);
    const std::vector<float>& y = lanes[0]->output[0];
    const auto estimate = static_cast<std::size_t>(static_cast<double>(seam) + latencyAtSeam * 48.0);
    const std::size_t bottom = dipBottom(y, estimate - 200, estimate + 200);
    const double omega = outputOmega(stats.ratio);
    double best = 1e30;
    std::size_t bestFall = 0;
    for (std::size_t fall = 1; fall <= kDip; ++fall) {
        const double m = dipClickMetric(y, omega, bottom, fall, kDip, bottom - kDip - 100, bottom + kDip + 80, 2048);
        if (m < best) {
            best = m;
            bestFall = fall;
        }
    }
    const double full = dipClickMetric(y, omega, bottom, kDip, kDip, bottom - kDip - 100, bottom + kDip + 80, 2048);
    const double reference = peakSecondDifference(lanes[1]->output[0], bottom - 200, bottom + 200);
    const double dipped = peakSecondDifference(y, bottom - 200, bottom + 200);
    MESSAGE("32/32 blocks, safety 0: fall shortened to about " << bestFall << " frames, click metric against that fall "
                                                               << best << " (against the full 2.5 ms fall " << full
                                                               << "), peak second difference " << dipped / reference
                                                               << "x the continuous sine");
}

TEST_CASE("route smooths an excess discard with a dip and counts it as a seam fade") {
    Harness h(RouteFormat{kRate, kRate, 512, 2.0}, plainUpmix(), sineOnLeft());
    const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
    ClockSim sim(clock, clock, 83);
    bool injected = false;
    std::size_t excessBlock = 0;
    sim.runUntil(
        2.0,
        [&](std::size_t frames, double t) {
            if (!injected && sim.now() >= 1.0) {
                injected = true;
                frames += 4 * 512 + 64;
            }
            h.push(frames, t);
        },
        [&](std::size_t frames, double t) {
            const std::size_t first = h.outputFrames;
            const std::uint64_t before = h.route.stats().excessDiscards;
            h.pull(frames, t);
            if (h.route.stats().excessDiscards != before) {
                excessBlock = first;
            }
        });
    const RouteStats stats = h.route.stats();
    REQUIRE(stats.excessDiscards == 1);
    CHECK(stats.inputSeamFades == 1);
    CHECK(stats.inputSeamsSkipped == 0);
    CHECK(stats.underruns == 0);
    const std::vector<float>& y = h.output[0];
    const double omega = outputOmega(stats.ratio);
    const std::size_t bottom = dipBottom(y, excessBlock, excessBlock + 512);
    const double click = dipClickMetric(y, omega, bottom, kDip, kDip, excessBlock, bottom + 400, 2048);
    MESSAGE("excess discard dip: click metric " << click << " (dip bottom at output frame " << bottom
                                                << ", block start " << excessBlock << ")");
    CHECK(click <= kClickLimit);
}

TEST_CASE("route smooths an overrun short write like a seam") {
    Harness h(RouteFormat{kRate, kRate, 512, 2.0}, plainUpmix(), sineOnLeft());
    const DeviceClock clock{kRate, 0.0, 512, 512, 0.0, 0.0};
    ClockSim sim(clock, clock, 89);
    bool injected = false;
    std::size_t excessBlock = 0;
    sim.runUntil(
        2.0,
        [&](std::size_t frames, double t) {
            if (!injected && sim.now() >= 1.0) {
                injected = true;
                frames += 9000;
            }
            h.push(frames, t);
        },
        [&](std::size_t frames, double t) {
            const std::size_t first = h.outputFrames;
            const std::uint64_t before = h.route.stats().excessDiscards;
            h.pull(frames, t);
            if (h.route.stats().excessDiscards != before) {
                excessBlock = first;
            }
        });
    const RouteStats stats = h.route.stats();
    REQUIRE(stats.overruns == 1);
    REQUIRE(stats.excessDiscards == 1);
    CHECK(stats.inputSeamFades == 2);
    CHECK(stats.inputSeamsSkipped == 0);
    CHECK(stats.underruns == 0);
    const std::vector<float>& y = h.output[0];
    const double omega = outputOmega(stats.ratio);
    const std::size_t excessBottom = dipBottom(y, excessBlock, excessBlock + 512);
    const std::size_t overrunBottom = dipBottom(y, excessBottom + 400, excessBottom + 4000);
    REQUIRE(overrunBottom > excessBottom + 2 * kDip + 300);
    const std::size_t between = overrunBottom - excessBottom - 2 * kDip - 160;
    const double excessClick =
        dipClickMetric(y, omega, excessBottom, kDip, kDip, excessBlock, excessBottom + kDip + 80, between);
    const double overrunClick = dipClickMetric(y, omega, overrunBottom, kDip, kDip, overrunBottom - kDip - 80,
                                               overrunBottom + kDip + 80, between);
    MESSAGE("overrun: excess discard dip click metric " << excessClick << ", overrun cut dip click metric "
                                                        << overrunClick << " (" << overrunBottom - excessBottom
                                                        << " frames apart)");
    CHECK(excessClick <= kClickLimit);
    CHECK(overrunClick <= kClickLimit);
}

TEST_CASE("route output gap starts the next block with a 2.5 ms raised-cosine fade-in") {
    const auto source = [](std::uint64_t j) { return sineAt(j, kToneHz); };
    SeamRun run;
    run.seconds = 1.0;
    const std::size_t gapBlock = 60 * 512;
    const auto lanes = runLanes(run, {Lane{source, false, {60}}, Lane{source, false}});
    const RouteStats stats = lanes[0]->route.stats();
    CHECK(stats.outputGapFades == 1);
    double worst = 0.0;
    for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
        const auto& a = lanes[0]->output[c];
        const auto& b = lanes[1]->output[c];
        for (std::size_t n = 0; n < a.size(); ++n) {
            const double g = n < gapBlock ? 1.0 : fadeInGain(static_cast<long>(n - gapBlock), kDip);
            worst = std::max(worst, std::fabs(static_cast<double>(a[n]) - g * b[n]));
        }
    }
    MESSAGE("output gap fade-in max deviation " << worst);
    CHECK(worst <= 1e-6);
}

TEST_CASE("route output gap is a no-op while priming and after the stop fade") {
    const auto source = [](std::uint64_t j) { return sineAt(j, kToneHz); };
    SeamRun run;
    run.seconds = 1.0;
    const Lanes lanes =
        runLanes(run, {Lane{source, false, {0, 80}}, Lane{source, false}}, [&](std::size_t k, Lanes& running) {
            if (k == 0) {
                REQUIRE(running[0]->route.priming());
            }
            if (k == 40) {
                running[0]->route.requestStop();
                running[1]->route.requestStop();
            }
            if (k == 80) {
                REQUIRE(running[0]->route.isSilent());
            }
        });
    CHECK(lanes[0]->route.stats().outputGapFades == 0);
    for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
        CHECK(lanes[0]->output[c] == lanes[1]->output[c]);
    }
}
