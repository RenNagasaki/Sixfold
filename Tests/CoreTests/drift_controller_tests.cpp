#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "clock_sim.hpp"
#include "sixfold/drift_controller.hpp"
#include "sixfold/fill_estimator.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

namespace {

using sixfold::DriftController;
using sixfold::FillEstimator;
using sixfold::test::ClockSim;
using sixfold::test::CounterRoute;
using sixfold::test::CounterRouteConfig;
using sixfold::test::DeviceClock;

constexpr double kSettleSec = 10.0;
constexpr double kAverageWindowSec = 60.0;
constexpr double kSafetyMs = 2.0;

struct DriftCase {
    const char* name;
    double rate;
    std::size_t inputMin;
    std::size_t inputMax;
    std::size_t outputMin;
    std::size_t outputMax;
    double callbackJitterSec;
    double driftCheckFromSec;
};

struct DriftResult {
    double lastFillOutsideSec = 0.0;
    double maxFillError = 0.0;
    double fillTolerance = 0.0;
    double maxDriftError = 0.0;
    double averageDriftError = 0.0;
    std::uint64_t underruns = 0;
    std::uint64_t overruns = 0;
    std::uint64_t excessDiscards = 0;
};

// The fill check uses the timestamp-corrected estimate the controller regulates; underruns and
// overruns are checked by CounterRoute against the real ring counters.
DriftResult simulate(const DriftCase& c, double driftPpm, double steadySec) {
    const DeviceClock input{c.rate, driftPpm, c.inputMin, c.inputMax, 0.0, c.callbackJitterSec};
    const DeviceClock output{c.rate, 0.0, c.outputMin, c.outputMax, 0.0, c.callbackJitterSec};
    CounterRoute route(CounterRouteConfig{c.rate, c.rate, c.inputMax, c.outputMax, kSafetyMs});
    ClockSim sim(input, output, 0x5eed + static_cast<std::uint64_t>(driftPpm + 1000.0));

    const double nominalOutputBuffer = c.outputMin == c.outputMax ? static_cast<double>(c.outputMax) : 512.0;
    DriftResult result;
    result.fillTolerance = 0.25 * nominalOutputBuffer;
    const double endSec = kSettleSec + steadySec;
    double previousSec = 0.0;
    double weightedDrift = 0.0;
    double weightSec = 0.0;
    sim.runUntil(
        endSec, [&route](std::size_t frames, double t) { route.onInput(frames, t); },
        [&](std::size_t frames, double t) {
            route.onOutput(frames, t);
            const double now = sim.now();
            const double fillError = std::fabs(route.lastEstimate() - route.controller().target());
            if (route.priming() || fillError > result.fillTolerance) {
                result.lastFillOutsideSec = now;
            }
            if (now >= kSettleSec) {
                result.maxFillError = std::max(result.maxFillError, fillError);
            }
            const double drift = route.controller().driftPpm();
            if (now >= c.driftCheckFromSec) {
                result.maxDriftError = std::max(result.maxDriftError, std::fabs(drift - driftPpm));
            }
            if (now >= endSec - kAverageWindowSec) {
                weightedDrift += drift * (now - previousSec);
                weightSec += now - previousSec;
            }
            previousSec = now;
        });
    result.averageDriftError = weightedDrift / weightSec - driftPpm;
    result.underruns = route.underruns();
    result.overruns = route.overruns();
    result.excessDiscards = route.excessDiscards();
    return result;
}

// 0..1 ms callback jitter per side leaves 0.41 ms fill noise; no estimator gets the drift within
// 5 ppm by 10 s from that (Cramer-Rao: sigma 4.6 ppm), so its drift bound starts at 30 s.
constexpr DriftCase kCases[] = {
    {"jittered 64..1024 @48k", 48000.0, 64, 1024, 64, 1024, 0.0, kSettleSec},
    {"fixed 512/512 @48k", 48000.0, 512, 512, 512, 512, 0.0, kSettleSec},
    {"fixed 256/480 @48k", 48000.0, 256, 256, 480, 480, 0.0, kSettleSec},
    {"fixed 1024/64 @48k", 48000.0, 1024, 1024, 64, 64, 0.0, kSettleSec},
    {"jittered 64..1024 @44.1k", 44100.0, 64, 1024, 64, 1024, 0.0, kSettleSec},
    {"jittered 64..1024 @96k", 96000.0, 64, 1024, 64, 1024, 0.0, kSettleSec},
    {"fixed 512/512 @48k, 1 ms callback jitter", 48000.0, 512, 512, 512, 512, 0.001, 30.0},
};

void checkAllCases(double steadySec) {
    for (const DriftCase& c : kCases) {
        for (double drift : {-300.0, 0.0, 300.0}) {
            CAPTURE(c.name);
            CAPTURE(drift);
            const DriftResult r = simulate(c, drift, steadySec);
            MESSAGE(std::string(c.name) << " d=" << drift << ": fill inside +-" << r.fillTolerance << " from "
                           << r.lastFillOutsideSec << " s, max fill error " << r.maxFillError
                           << ", max drift error " << r.maxDriftError << " ppm, 60 s average error "
                           << r.averageDriftError << " ppm");
            CHECK(r.lastFillOutsideSec <= kSettleSec);
            CHECK(r.maxFillError <= r.fillTolerance);
            CHECK(r.underruns == 0);
            CHECK(r.overruns == 0);
            CHECK(r.excessDiscards == 0);
            CHECK(std::fabs(r.averageDriftError) <= 2.0);
            CHECK(r.maxDriftError <= 5.0);
        }
    }
}

DriftController settledController() {
    DriftController controller(1.0, 48000.0, 1000.0);
    controller.update(1000.0, 480);
    return controller;
}

}

TEST_CASE("clock sim fires callbacks at the drifted device times in time order") {
    const DeviceClock input{48000.0, 1000.0, 512, 512, 0.25, 0.0};
    const DeviceClock output{48000.0, 0.0, 480, 480, 0.0, 0.0};
    ClockSim sim(input, output, 1);
    std::vector<double> inputTimes;
    std::vector<double> outputTimes;
    double last = -1.0;
    bool ordered = true;
    sim.runUntil(
        1.0,
        [&](std::size_t frames, double t) {
            CHECK(frames == 512);
            inputTimes.push_back(t);
            ordered = ordered && sim.now() >= last;
            last = sim.now();
        },
        [&](std::size_t frames, double t) {
            CHECK(frames == 480);
            outputTimes.push_back(t);
            ordered = ordered && sim.now() >= last;
            last = sim.now();
        });
    CHECK(ordered);
    REQUIRE(inputTimes.size() == 93);
    REQUIRE(outputTimes.size() == 100);
    CHECK(inputTimes[0] == doctest::Approx(512.0 / 48048.0 + 0.25).epsilon(1e-12));
    CHECK(inputTimes[92] == doctest::Approx(93.0 * 512.0 / 48048.0 + 0.25).epsilon(1e-12));
    CHECK(outputTimes[0] == 0.0);
    CHECK(outputTimes[99] == doctest::Approx(99.0 * 0.01).epsilon(1e-12));
    CHECK(sim.now() == 1.0);
}

TEST_CASE("clock sim jitter delays reported times by at most the configured amount") {
    const DeviceClock input{48000.0, 0.0, 64, 1024, 0.0, 0.001};
    const DeviceClock output{48000.0, 0.0, 256, 256, 0.0, 0.0};
    ClockSim sim(input, output, 7);
    double inputFrames = 0.0;
    double minDelay = 1.0;
    double maxDelay = 0.0;
    std::size_t smallest = 4096;
    std::size_t largest = 0;
    sim.runUntil(
        10.0,
        [&](std::size_t frames, double t) {
            inputFrames += static_cast<double>(frames);
            const double delay = t - inputFrames / 48000.0;
            minDelay = std::min(minDelay, delay);
            maxDelay = std::max(maxDelay, delay);
            smallest = std::min(smallest, frames);
            largest = std::max(largest, frames);
        },
        [](std::size_t, double) {});
    CHECK(minDelay >= 0.0);
    CHECK(minDelay < 0.00002);
    CHECK(maxDelay <= 0.001 + 1e-12);
    CHECK(maxDelay > 0.00098);
    CHECK(smallest < 80);
    CHECK(largest > 1000);
}

TEST_CASE("counter route detects underruns on the real ring while the estimate still looks full") {
    CounterRoute route(CounterRouteConfig{48000.0, 48000.0, 1024, 64, 0.0});
    route.onInput(1024, 0.0);
    route.onOutput(64, 0.0);
    CHECK(route.priming());
    CHECK(route.realFill() == 1024);

    // 1774 estimated vs target 1088: the surplus of 686 is discarded, then 64 frames are read.
    route.onOutput(64, 0.015625);
    CHECK_FALSE(route.priming());
    CHECK(route.realFill() == 1024 - 686 - 64);

    // The input stalls; four more pulls of 64 leave 18 frames, so the 6th pull underruns.
    int pulls = 1;
    while (route.underruns() == 0 && pulls < 20) {
        ++pulls;
        route.onOutput(64, 0.015625 + (pulls - 1) * 64.0 / 48000.0);
    }
    CHECK(pulls == 6);
    CHECK(route.lastEstimate() == 1088.0);
    CHECK(route.controller().target() == 1088.0);
    CHECK(route.realFill() == 0);
    CHECK(route.priming());
    CHECK(route.overruns() == 0);
}

TEST_CASE("counter route counts an overrun when a write exceeds the ring capacity") {
    CounterRoute route(CounterRouteConfig{48000.0, 48000.0, 512, 512, 2.0});
    REQUIRE(route.capacity() == 8965);
    for (int i = 0; i < 17; ++i) {
        route.onInput(512, i * 0.01);
    }
    CHECK(route.overruns() == 0);
    route.onInput(512, 0.18);
    CHECK(route.overruns() == 1);
    CHECK(route.realFill() == 8965);
}

TEST_CASE("fill estimator extrapolates the last write to the read callback time") {
    FillEstimator estimator;
    CHECK_FALSE(estimator.hasWrite());
    CHECK(estimator.estimate(0, 5.0, 48000.0) == 0.0);

    estimator.onWrite(1000, 2.0);
    CHECK(estimator.hasWrite());
    CHECK(estimator.estimate(400, 2.0, 48000.0) == 600.0);
    CHECK(estimator.estimate(400, 2.0 + 0.0078125, 48000.0) == 975.0);

    estimator.onWrite(1512, 2.25);
    CHECK(estimator.estimate(1000, 2.25 + 0.0078125, 48000.0) == 887.0);

    estimator.reset();
    CHECK_FALSE(estimator.hasWrite());
    CHECK(estimator.estimate(7, 9.0, 48000.0) == -7.0);
}

TEST_CASE("fill estimator never returns a torn (written, time) pair across threads") {
    FillEstimator estimator;
    std::atomic<bool> done{false};
    constexpr std::uint64_t kWrites = 2'000'000;
    std::thread writer([&estimator, &done] {
        for (std::uint64_t n = 1; n <= kWrites; ++n) {
            estimator.onWrite(n, 2.0 * static_cast<double>(n));
        }
        done.store(true);
    });
    std::uint64_t reads = 0;
    std::uint64_t torn = 0;
    while (!done.load()) {
        if (estimator.estimate(0, 0.0, 0.5) != 0.0) {
            ++torn;
        }
        ++reads;
    }
    writer.join();
    CHECK(torn == 0);
    CHECK(estimator.estimate(0, 0.0, 0.0) == static_cast<double>(kWrites));
    MESSAGE("torn-pair test: " << reads << " reads during " << kWrites << " writes");
}

TEST_CASE("drift controller raises the ratio when the fill is above target") {
    DriftController controller = settledController();
    for (int i = 0; i < 100; ++i) {
        controller.update(1048.0, 480);
    }
    CHECK(controller.ratio() > 1.0);
    CHECK(controller.driftPpm() > 0.0);

    DriftController below = settledController();
    for (int i = 0; i < 100; ++i) {
        below.update(952.0, 480);
    }
    CHECK(below.ratio() < 1.0);
    CHECK(below.driftPpm() < 0.0);
    CHECK(below.driftPpm() == doctest::Approx(-controller.driftPpm()).epsilon(1e-9));
}

TEST_CASE("drift controller clamps the correction to 2000 ppm and holds the integral while saturated") {
    DriftController controller = settledController();
    for (int i = 0; i < 1000; ++i) {
        controller.update(1000.0 + 48000.0, 480);
    }
    CHECK(controller.ratio() == 1.0 * (1.0 + 2000e-6));
    CHECK(controller.driftPpm() == 0.0);

    for (int i = 0; i < 1000; ++i) {
        controller.update(1000.0 - 48000.0, 480);
    }
    CHECK(controller.ratio() == 1.0 * (1.0 - 2000e-6));
    CHECK(controller.driftPpm() == 0.0);
}

TEST_CASE("drift controller keeps the integral while frozen and resumes from it") {
    DriftController controller(48000.0 / 44100.0, 44100.0, 2000.0);
    for (int i = 0; i < 200; ++i) {
        controller.update(2010.0, 441);
    }
    const double learned = controller.driftPpm();
    REQUIRE(learned > 0.0);

    controller.freeze(true);
    for (int i = 0; i < 200; ++i) {
        controller.update(0.0, 441);
    }
    CHECK(controller.driftPpm() == learned);
    CHECK(controller.ratio() == doctest::Approx((48000.0 / 44100.0) * (1.0 + learned * 1e-6)).epsilon(1e-12));
    CHECK(controller.smoothedFill() == 0.0);

    controller.freeze(false);
    controller.update(2000.0, 441);
    CHECK(controller.smoothedFill() == 2000.0);
    CHECK(controller.driftPpm() == learned);
    controller.update(2001.0, 441);
    CHECK(controller.smoothedFill() == doctest::Approx(2000.0 + 1.0 * (1.0 - std::exp(-0.01 / 0.05))));
    CHECK(controller.driftPpm() > learned);
}

TEST_CASE("drift controller smooths the fill with a 50 ms time constant") {
    DriftController controller(1.0, 48000.0, 1000.0);
    controller.update(1000.0, 480);
    CHECK(controller.smoothedFill() == 1000.0);
    controller.update(2000.0, 2400);
    CHECK(controller.smoothedFill() == doctest::Approx(1000.0 + 1000.0 * (1.0 - std::exp(-1.0))));
}

TEST_CASE("drift controller bandwidth narrows from 1.5 to 0.05 rad/s") {
    DriftController controller = settledController();
    CHECK(controller.bandwidth() == 1.5);
    for (int i = 0; i < 398; ++i) {
        controller.update(1000.0, 480);
    }
    CHECK(controller.bandwidth() == 1.5);
    for (int i = 0; i < 301; ++i) {
        controller.update(1000.0, 480);
    }
    CHECK(controller.bandwidth() == doctest::Approx(0.75));
    for (int i = 0; i < 100000; ++i) {
        controller.update(1000.0, 480);
    }
    CHECK(controller.bandwidth() == 0.05);
}

TEST_CASE("drift controller reset and setTarget") {
    DriftController controller = settledController();
    for (int i = 0; i < 100; ++i) {
        controller.update(1100.0, 480);
    }
    controller.setTarget(1100.0);
    CHECK(controller.target() == 1100.0);
    controller.freeze(true);
    controller.reset();
    CHECK(controller.ratio() == 1.0);
    CHECK(controller.driftPpm() == 0.0);
    CHECK_FALSE(controller.frozen());
    CHECK(controller.bandwidth() == 1.5);
    controller.update(1234.0, 480);
    CHECK(controller.smoothedFill() == 1234.0);
}

TEST_CASE("drift controller update and fill estimate do not allocate") {
    DriftController controller(1.0, 48000.0, 1000.0);
    FillEstimator estimator;
    sixfold::test::AllocationScope scope;
    for (int i = 0; i < 1000; ++i) {
        estimator.onWrite(static_cast<std::uint64_t>(i) * 512, i * 0.01);
        controller.update(estimator.estimate(static_cast<std::uint64_t>(i) * 500, i * 0.01 + 0.002, 48000.0), 512);
    }
    CHECK(scope.allocations() == 0);
    CHECK(scope.deallocations() == 0);
}

TEST_CASE("drift control settles and tracks +-300 ppm in every block configuration (60 s)") {
    checkAllCases(60.0);
}

TEST_SUITE("long") {
    TEST_CASE("drift control settles and tracks +-300 ppm in every block configuration (1 h)") {
        checkAllCases(3600.0);
    }
}
