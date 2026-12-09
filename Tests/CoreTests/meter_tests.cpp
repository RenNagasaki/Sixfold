#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "sixfold/meter.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <thread>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

std::vector<float> sine(std::size_t frames, double amplitude) {
    std::vector<float> s(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        s[i] = static_cast<float>(amplitude * std::sin(2.0 * kPi * 1000.0 * static_cast<double>(i) / 48000.0));
    }
    return s;
}

void feed(sixfold::Meter& meter, const std::vector<float>& a, const std::vector<float>& b) {
    for (std::size_t start = 0; start < a.size(); start += 480) {
        const float* channels[2] = {a.data() + start, b.data() + start};
        meter.process(channels, std::min<std::size_t>(480, a.size() - start));
    }
}

}

TEST_CASE("meter reports peak and RMS of a known sine per channel") {
    sixfold::Meter meter(2);
    const std::vector<float> loud = sine(48000, 0.5);
    const std::vector<float> quiet = sine(48000, 0.125);
    feed(meter, loud, quiet);
    meter.requestWindow();
    const float* none[2] = {loud.data(), quiet.data()};
    meter.process(none, 0);

    const sixfold::MeterSnapshot snapshot = meter.latest();
    CHECK(snapshot.channels == 2);
    CHECK(snapshot.frames == 48000);
    CHECK(std::fabs(snapshot.peak[0] - 0.5f) <= 1e-4);
    CHECK(std::fabs(snapshot.rms[0] - 0.5 / std::sqrt(2.0)) <= 1e-4);
    CHECK(std::fabs(snapshot.peak[1] - 0.125f) <= 1e-4);
    CHECK(std::fabs(snapshot.rms[1] - 0.125 / std::sqrt(2.0)) <= 1e-4);
}

TEST_CASE("meter windows: nothing before a request, then each request closes one window") {
    sixfold::Meter meter(2);
    const std::vector<float> loud = sine(4800, 0.5);
    const std::vector<float> quiet = sine(4800, 0.125);

    feed(meter, loud, loud);
    CHECK(meter.latest().window == 0);
    CHECK(meter.latest().peak[0] == 0.0f);

    meter.requestWindow();
    feed(meter, quiet, quiet);
    sixfold::MeterSnapshot first = meter.latest();
    CHECK(first.window == 1);
    CHECK(first.frames == 4800);
    CHECK(std::fabs(first.peak[0] - 0.5f) <= 1e-4);

    meter.requestWindow();
    feed(meter, loud, loud);
    sixfold::MeterSnapshot second = meter.latest();
    CHECK(second.window == 2);
    CHECK(second.frames == 4800);
    CHECK(std::fabs(second.peak[1] - 0.125f) <= 1e-4);
    CHECK(std::fabs(second.rms[1] - 0.125 / std::sqrt(2.0)) <= 1e-4);
}

TEST_CASE("meter channel count is limited to 1..8") {
    CHECK(sixfold::Meter(0).channels() == 1);
    CHECK(sixfold::Meter(6).channels() == 6);
    CHECK(sixfold::Meter(9).channels() == 8);
}

TEST_CASE("meter read and new window from a second thread never yield RMS above peak") {
    sixfold::Meter meter(1);
    std::vector<float> loud(64, 0.9f);
    std::vector<float> quiet(64, 0.001f);
    std::atomic<bool> done{false};
    std::atomic<long> violations{0};
    std::atomic<long> reads{0};

    std::thread ui([&] {
        while (!done.load(std::memory_order_acquire)) {
            meter.requestWindow();
            const sixfold::MeterSnapshot s = meter.latest();
            if (s.rms[0] > s.peak[0]) {
                violations.fetch_add(1);
            }
            reads.fetch_add(1);
        }
    });

    for (int i = 0; i < 400000; ++i) {
        const float* channels[1] = {(i % 3 == 0) ? loud.data() : quiet.data()};
        meter.process(channels, 1 + static_cast<std::size_t>(i % 64));
    }
    done.store(true, std::memory_order_release);
    ui.join();

    CHECK(reads.load() > 0);
    CHECK(violations.load() == 0);
}

TEST_CASE("meter process does not allocate") {
    sixfold::Meter meter(2);
    const std::vector<float> s = sine(512, 0.5);
    const float* channels[2] = {s.data(), s.data()};
    sixfold::test::AllocationScope scope;
    meter.process(channels, 512);
    meter.requestWindow();
    meter.process(channels, 512);
    CHECK(scope.allocations() == 0);
}
