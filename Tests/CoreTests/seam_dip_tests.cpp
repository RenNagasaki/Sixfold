#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "sixfold/seam_dip.hpp"

#include <cmath>
#include <cstdint>
#include <vector>

namespace {

using sixfold::SeamDip;
using sixfold::SeamQueue;

constexpr double kPi = 3.14159265358979323846;

double curve(double phase) {
    return static_cast<float>(0.5 - 0.5 * std::cos(kPi * phase));
}

}

TEST_CASE("seam queue delivers positions in order") {
    SeamQueue queue;
    queue.reset();
    std::uint64_t position = 0;
    CHECK_FALSE(queue.front(position));
    queue.push(100);
    queue.push(100);
    queue.push(700);
    for (const std::uint64_t expected : {100u, 100u, 700u}) {
        REQUIRE(queue.front(position));
        CHECK(position == expected);
        queue.pop();
    }
    CHECK_FALSE(queue.front(position));
    CHECK(queue.dropped() == 0);
}

TEST_CASE("seam queue overflow drops the oldest entries and counts them") {
    SeamQueue queue;
    queue.reset();
    for (std::uint64_t i = 0; i < SeamQueue::kCapacity + 4; ++i) {
        queue.push(1000 + i);
    }
    std::uint64_t position = 0;
    REQUIRE(queue.front(position));
    CHECK(position == 1004);
    CHECK(queue.dropped() == 4);
    std::uint64_t count = 0;
    while (queue.front(position)) {
        CHECK(position == 1004 + count);
        queue.pop();
        ++count;
    }
    CHECK(count == SeamQueue::kCapacity);
}

TEST_CASE("seam dip shortens the fall to the frames left before the seam and rises over the full length") {
    SeamQueue queue;
    queue.reset();
    SeamDip dip;
    dip.prepare(8, 16);
    std::vector<float> samples(40, 1.0f);
    float* channels[1] = {samples.data()};
    dip.apply(queue, channels, 1, 0, 10);
    queue.push(13);
    float* later[1] = {samples.data() + 10};
    dip.apply(queue, later, 1, 10, 30);
    for (std::size_t i = 0; i < 10; ++i) {
        CHECK(samples[i] == 1.0f);
    }
    for (std::size_t k = 0; k < 3; ++k) {
        CHECK(samples[10 + k] == doctest::Approx(curve(1.0 - static_cast<double>(k + 1) / 3.0)));
    }
    CHECK(samples[12] == 0.0f);
    for (std::size_t k = 0; k < 8; ++k) {
        CHECK(samples[13 + k] == doctest::Approx(curve(static_cast<double>(k + 1) / 8.0)));
    }
    for (std::size_t i = 21; i < 40; ++i) {
        CHECK(samples[i] == 1.0f);
    }
    CHECK(dip.fades() == 1);
    CHECK(dip.skipped() == 0);
}

TEST_CASE("seam dip skips seams behind the position and counts a dip interrupted by a reset as skipped") {
    SeamQueue queue;
    queue.reset();
    SeamDip dip;
    dip.prepare(8, 16);
    queue.push(5);
    queue.push(50);
    dip.skipBehind(queue, 20);
    CHECK(dip.skipped() == 1);
    std::vector<float> samples(64, 1.0f);
    float* channels[1] = {samples.data() + 20};
    dip.apply(queue, channels, 1, 20, 26);
    CHECK(samples[45] < 1.0f);
    dip.reset();
    CHECK(dip.skipped() == 2);
    CHECK(dip.fades() == 0);
    std::uint64_t position = 0;
    CHECK_FALSE(queue.front(position));
}

TEST_CASE("seam queue and dip do not allocate") {
    SeamQueue queue;
    queue.reset();
    SeamDip dip;
    dip.prepare(120, 240);
    std::vector<float> samples(4096, 0.5f);
    float* channels[1] = {samples.data()};
    sixfold::test::AllocationScope scope;
    for (std::uint64_t s = 1000; s < 4000; s += 700) {
        queue.push(s);
    }
    dip.apply(queue, channels, 1, 0, 4096);
    CHECK(scope.allocations() == 0);
    CHECK(scope.deallocations() == 0);
    CHECK(dip.fades() == 5);
}
