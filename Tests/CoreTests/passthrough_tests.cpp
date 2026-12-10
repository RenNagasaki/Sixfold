#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "sixfold/passthrough.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <limits>
#include <random>
#include <vector>

namespace {

using sixfold::Passthrough;

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;
constexpr std::size_t kFrames = 4096;
constexpr std::size_t kRamp = 2400;

struct Buffers {
    std::array<std::vector<float>, 8> in;
    std::array<std::vector<float>, 6> out;
    std::array<const float*, 8> inPointers{};
    std::array<float*, 6> outPointers{};

    explicit Buffers(std::size_t wiredRoles) {
        for (std::size_t r = 0; r < 8; ++r) {
            in[r].assign(kFrames, 0.0f);
            inPointers[r] = r < wiredRoles ? in[r].data() : nullptr;
        }
        for (std::size_t c = 0; c < 6; ++c) {
            out[c].assign(kFrames, 123.0f);
            outPointers[c] = out[c].data();
        }
    }
};

// Random data with negative zeros, denormals and extremes mixed in.
void fillSpecial(std::vector<float>& v, std::mt19937& rng) {
    std::uniform_real_distribution<float> uniform(-1.0f, 1.0f);
    const float specials[] = {-0.0f,
                              0.0f,
                              std::numeric_limits<float>::denorm_min(),
                              -std::numeric_limits<float>::denorm_min(),
                              1e-40f,
                              -3e-39f,
                              std::numeric_limits<float>::max(),
                              -1.0f};
    for (std::size_t i = 0; i < v.size(); ++i) {
        v[i] = i % 7 == 0 ? specials[(i / 7) % 8] : uniform(rng);
    }
}

double rampGain(std::size_t k) {
    if (k + 1 >= kRamp) {
        return 1.0;
    }
    return static_cast<float>(0.5 - 0.5 * std::cos(kPi * static_cast<double>(k + 1) / static_cast<double>(kRamp)));
}

}

TEST_CASE("passthrough with the fold settled off is a bitwise copy for 6 and 8 roles") {
    for (const std::size_t roles : {std::size_t{6}, std::size_t{8}}) {
        CAPTURE(roles);
        std::mt19937 rng(static_cast<unsigned>(roles));
        Buffers b(roles);
        for (std::size_t r = 0; r < roles; ++r) {
            fillSpecial(b.in[r], rng);
        }
        Passthrough stage;
        stage.prepare(kRate, kFrames);
        stage.process(b.inPointers.data(), b.outPointers.data(), kFrames);
        for (std::size_t c = 0; c < 6; ++c) {
            CAPTURE(c);
            CHECK(std::memcmp(b.out[c].data(), b.in[c].data(), kFrames * sizeof(float)) == 0);
        }
        CHECK(std::signbit(b.out[0][0]));
    }
}

TEST_CASE("passthrough writes exact zeros for unwired roles") {
    Buffers b(2);
    std::mt19937 rng(5);
    fillSpecial(b.in[0], rng);
    fillSpecial(b.in[1], rng);
    Passthrough stage;
    stage.prepare(kRate, kFrames);
    stage.process(b.inPointers.data(), b.outPointers.data(), kFrames);
    for (std::size_t c = 2; c < 6; ++c) {
        CAPTURE(c);
        for (float x : b.out[c]) {
            REQUIRE(x == 0.0f);
            REQUIRE_FALSE(std::signbit(x));
        }
    }
    CHECK(std::memcmp(b.out[1].data(), b.in[1].data(), kFrames * sizeof(float)) == 0);
}

TEST_CASE("passthrough fold reaches 0.70710678 * (Ls + Lb) after 50 ms with a click-free ramp") {
    Buffers b(8);
    for (std::size_t i = 0; i < kFrames; ++i) {
        const double t = static_cast<double>(i) / kRate;
        b.in[4][i] = static_cast<float>(0.5 * std::sin(2.0 * kPi * 1000.0 * t));
        b.in[5][i] = static_cast<float>(0.4 * std::sin(2.0 * kPi * 700.0 * t));
        b.in[6][i] = static_cast<float>(0.3 * std::sin(2.0 * kPi * 1300.0 * t + 1.0));
        b.in[7][i] = static_cast<float>(-0.25 * std::sin(2.0 * kPi * 450.0 * t));
    }
    Passthrough stage;
    stage.prepare(kRate, kFrames);
    CHECK(stage.rampFrames() == kRamp);
    stage.setFold(true);
    stage.process(b.inPointers.data(), b.outPointers.data(), kFrames);

    double click = 0.0;
    double settled = 0.0;
    for (std::size_t i = 0; i < kFrames; ++i) {
        const double p = rampGain(i);
        const double g = 1.0 + p * (Passthrough::kFoldGain - 1.0);
        const double f = p * Passthrough::kFoldGain;
        for (std::size_t s = 0; s < 2; ++s) {
            const double ideal = g * b.in[4 + s][i] + f * b.in[6 + s][i];
            const double error = std::fabs(b.out[4 + s][i] - ideal);
            if (i < kRamp) {
                click = std::max(click, error);
            } else {
                settled = std::max(settled, std::fabs(b.out[4 + s][i] - 0.70710678 * (b.in[4 + s][i] + b.in[6 + s][i])));
            }
        }
    }
    MESSAGE("fold ramp click metric " << click << ", settled error " << settled);
    CHECK(click <= 0.001);
    CHECK(settled <= 1e-6);
    CHECK(stage.settled());
    for (std::size_t c = 0; c < 4; ++c) {
        CHECK(std::memcmp(b.out[c].data(), b.in[c].data(), kFrames * sizeof(float)) == 0);
    }
}

TEST_CASE("passthrough fold back off ramps to a bitwise copy again") {
    Buffers b(8);
    std::mt19937 rng(9);
    for (std::size_t r = 0; r < 8; ++r) {
        fillSpecial(b.in[r], rng);
        for (float& x : b.in[r]) {
            x = std::fabs(x) > 1.0f ? 0.5f : x;
        }
    }
    Passthrough stage;
    stage.prepare(kRate, kFrames);
    stage.setFold(true);
    stage.snapFold();
    stage.setFold(false);
    stage.process(b.inPointers.data(), b.outPointers.data(), kRamp);
    CHECK(stage.settled());
    stage.process(b.inPointers.data(), b.outPointers.data(), kFrames);
    for (std::size_t c = 0; c < 6; ++c) {
        CHECK(std::memcmp(b.out[c].data(), b.in[c].data(), kFrames * sizeof(float)) == 0);
    }
}

TEST_CASE("passthrough fold without back roles wired scales Ls/Rs and treats Lb/Rb as 0") {
    Buffers b(6);
    std::fill(b.in[4].begin(), b.in[4].end(), 0.5f);
    Passthrough stage;
    stage.prepare(kRate, kFrames);
    stage.setFold(true);
    stage.snapFold();
    stage.process(b.inPointers.data(), b.outPointers.data(), 16);
    CHECK(std::fabs(b.out[4][0] - 0.5 * 0.70710678) <= 1e-7);
    CHECK(b.out[5][0] == 0.0f);
}

TEST_CASE("passthrough process does not allocate, also during the fold ramp") {
    Buffers b(8);
    Passthrough stage;
    stage.prepare(kRate, kFrames);
    sixfold::test::AllocationScope scope;
    stage.setFold(true);
    stage.process(b.inPointers.data(), b.outPointers.data(), kFrames);
    stage.setFold(false);
    stage.process(b.inPointers.data(), b.outPointers.data(), kFrames);
    CHECK(scope.allocations() == 0);
    CHECK(scope.deallocations() == 0);
}
