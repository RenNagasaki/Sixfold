#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "sixfold/ring_buffer.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <random>
#include <thread>
#include <vector>

namespace {

using sixfold::RingBuffer;

struct Frames {
    std::vector<float> left;
    std::vector<float> right;

    explicit Frames(std::size_t count, float start = 0.0f) : left(count), right(count) {
        for (std::size_t i = 0; i < count; ++i) {
            left[i] = start + static_cast<float>(i);
            right[i] = -(start + static_cast<float>(i));
        }
    }

    std::array<const float*, 2> in() const { return {left.data(), right.data()}; }
    std::array<float*, 2> out() { return {left.data(), right.data()}; }
};

std::size_t write(RingBuffer& ring, const Frames& frames, std::size_t count) {
    const auto channels = frames.in();
    return ring.write(channels.data(), count);
}

std::size_t read(RingBuffer& ring, Frames& frames, std::size_t count) {
    const auto channels = frames.out();
    return ring.read(channels.data(), count);
}

void moveFrames(std::uint64_t totalFrames) {
    RingBuffer ring(2, 1000);
    std::thread producer([&ring, totalFrames] {
        std::mt19937_64 rng(11);
        std::uniform_int_distribution<std::size_t> blocks(1, 700);
        std::vector<float> left(700);
        std::vector<float> right(700);
        std::uint64_t next = 0;
        while (next < totalFrames) {
            const std::size_t wanted =
                static_cast<std::size_t>(std::min<std::uint64_t>(blocks(rng), totalFrames - next));
            for (std::size_t i = 0; i < wanted; ++i) {
                left[i] = static_cast<float>(next + i);
                right[i] = -static_cast<float>(next + i);
            }
            const std::array<const float*, 2> channels{left.data(), right.data()};
            std::size_t done = 0;
            while (done < wanted) {
                const std::array<const float*, 2> offset{channels[0] + done, channels[1] + done};
                const std::size_t written = ring.write(offset.data(), wanted - done);
                if (written == 0) {
                    std::this_thread::yield();
                }
                done += written;
            }
            next += wanted;
        }
    });

    std::mt19937_64 rng(12);
    std::uniform_int_distribution<std::size_t> blocks(1, 700);
    std::vector<float> left(700);
    std::vector<float> right(700);
    std::uint64_t expected = 0;
    std::uint64_t mismatches = 0;
    while (expected < totalFrames) {
        const std::array<float*, 2> channels{left.data(), right.data()};
        const std::size_t got = ring.read(channels.data(), blocks(rng));
        if (got == 0) {
            std::this_thread::yield();
            continue;
        }
        for (std::size_t i = 0; i < got; ++i) {
            if (left[i] != static_cast<float>(expected + i) || right[i] != -static_cast<float>(expected + i)) {
                ++mismatches;
            }
        }
        expected += got;
    }
    producer.join();
    CHECK(mismatches == 0);
    CHECK(expected == totalFrames);
    CHECK(ring.availableToRead() == 0);
}

}

TEST_CASE("ring buffer wraps around the capacity boundary in order") {
    RingBuffer ring(2, 8);
    CHECK(write(ring, Frames(5, 0.0f), 5) == 5);
    Frames first(3, 100.0f);
    CHECK(read(ring, first, 3) == 3);
    CHECK(first.left == std::vector<float>{0.0f, 1.0f, 2.0f});
    CHECK(first.right == std::vector<float>{-0.0f, -1.0f, -2.0f});

    CHECK(write(ring, Frames(6, 5.0f), 6) == 6);
    CHECK(ring.availableToRead() == 8);
    CHECK(ring.availableToWrite() == 0);

    Frames rest(8, 100.0f);
    CHECK(read(ring, rest, 8) == 8);
    CHECK(rest.left == std::vector<float>{3.0f, 4.0f, 5.0f, 6.0f, 7.0f, 8.0f, 9.0f, 10.0f});
    CHECK(rest.right == std::vector<float>{-3.0f, -4.0f, -5.0f, -6.0f, -7.0f, -8.0f, -9.0f, -10.0f});
    CHECK(ring.availableToRead() == 0);
    CHECK(ring.availableToWrite() == 8);
}

TEST_CASE("ring buffer drops the excess of a write when full") {
    RingBuffer ring(2, 8);
    CHECK(write(ring, Frames(10, 0.0f), 10) == 8);
    CHECK(write(ring, Frames(3, 50.0f), 3) == 0);
    CHECK(ring.availableToRead() == 8);

    Frames out(8, 100.0f);
    CHECK(read(ring, out, 8) == 8);
    CHECK(out.left == std::vector<float>{0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f});
}

TEST_CASE("ring buffer read returns the shortfall and leaves the rest of the target untouched") {
    RingBuffer ring(2, 8);
    Frames empty(4, 100.0f);
    CHECK(read(ring, empty, 4) == 0);
    CHECK(empty.left == std::vector<float>{100.0f, 101.0f, 102.0f, 103.0f});

    CHECK(write(ring, Frames(3, 0.0f), 3) == 3);
    Frames out(5, 100.0f);
    CHECK(read(ring, out, 5) == 3);
    CHECK(out.left == std::vector<float>{0.0f, 1.0f, 2.0f, 103.0f, 104.0f});
    CHECK(out.right == std::vector<float>{-0.0f, -1.0f, -2.0f, -103.0f, -104.0f});
}

TEST_CASE("ring buffer discard skips frames and stops at the available count") {
    RingBuffer ring(1, 8);
    std::vector<float> data{0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f};
    const float* in[] = {data.data()};
    CHECK(ring.write(in, 6) == 6);
    CHECK(ring.discard(4) == 4);
    std::vector<float> out(2, -1.0f);
    float* outChannels[] = {out.data()};
    CHECK(ring.read(outChannels, 2) == 2);
    CHECK(out == std::vector<float>{4.0f, 5.0f});
    CHECK(ring.write(in, 3) == 3);
    CHECK(ring.discard(10) == 3);
    CHECK(ring.availableToRead() == 0);
}

TEST_CASE("ring buffer reset empties it") {
    RingBuffer ring(2, 8);
    CHECK(write(ring, Frames(6, 0.0f), 6) == 6);
    ring.reset();
    CHECK(ring.availableToRead() == 0);
    CHECK(ring.availableToWrite() == 8);
    CHECK(write(ring, Frames(8, 20.0f), 8) == 8);
    Frames out(8, 0.0f);
    CHECK(read(ring, out, 8) == 8);
    CHECK(out.left == std::vector<float>{20.0f, 21.0f, 22.0f, 23.0f, 24.0f, 25.0f, 26.0f, 27.0f});
}

TEST_CASE("ring buffer write, read and discard do not allocate") {
    RingBuffer ring(8, 512);
    std::vector<std::vector<float>> data(8, std::vector<float>(256, 0.5f));
    std::array<const float*, 8> in{};
    std::array<float*, 8> out{};
    for (std::size_t c = 0; c < 8; ++c) {
        in[c] = data[c].data();
        out[c] = data[c].data();
    }
    sixfold::test::AllocationScope scope;
    for (int i = 0; i < 10; ++i) {
        ring.write(in.data(), 256);
        ring.read(out.data(), 200);
        ring.discard(56);
    }
    CHECK(scope.allocations() == 0);
    CHECK(scope.deallocations() == 0);
}

TEST_CASE("ring buffer moves 10^6 frames between two threads in order") {
    moveFrames(1'000'000);
}

TEST_SUITE("long") {
    TEST_CASE("ring buffer moves 10^7 frames between two threads in order") {
        moveFrames(10'000'000);
    }
}
