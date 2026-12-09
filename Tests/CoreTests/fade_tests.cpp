#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "sixfold/fade.hpp"

#include <cmath>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

std::vector<float> gains(sixfold::Fade& fade, std::size_t frames) {
    std::vector<float> g(frames);
    for (float& value : g) {
        value = fade.nextGain();
    }
    return g;
}

}

TEST_CASE("fade in follows the raised cosine and ends exactly at 1") {
    sixfold::Fade fade(100);
    CHECK(fade.isSilent());
    fade.fadeIn();
    const std::vector<float> g = gains(fade, 100);
    for (std::size_t k = 0; k < g.size(); ++k) {
        const double expected = 0.5 - 0.5 * std::cos(kPi * static_cast<double>(k + 1) / 100.0);
        CHECK(std::fabs(g[k] - expected) <= 1e-6);
        if (k > 0) {
            CHECK(g[k] > g[k - 1]);
        }
    }
    CHECK(g.back() == 1.0f);
    CHECK(fade.isOn());
    CHECK(fade.nextGain() == 1.0f);
}

TEST_CASE("fade out is monotonic, ends exactly at 0 and is silent only after the last frame") {
    sixfold::Fade fade(64);
    fade.setOn();
    fade.fadeOut();
    float previous = 1.0f;
    for (int k = 0; k < 64; ++k) {
        CHECK_FALSE(fade.isSilent());
        const float g = fade.nextGain();
        CHECK(g < previous);
        previous = g;
    }
    CHECK(previous == 0.0f);
    CHECK(fade.isSilent());
    CHECK(fade.nextGain() == 0.0f);
}

TEST_CASE("fade reversal continues from the current gain without a jump") {
    sixfold::Fade fade(100);
    fade.fadeIn();
    gains(fade, 50);
    const float before = fade.gain();
    fade.fadeOut();
    const std::vector<float> down = gains(fade, 100);
    CHECK(before - down.front() > 0.0f);
    CHECK(before - down.front() <= 0.02f);
    for (std::size_t k = 1; k < down.size(); ++k) {
        CHECK(down[k] < down[k - 1]);
    }
    CHECK(down.back() == 0.0f);
    CHECK(fade.isSilent());
}

TEST_CASE("fade shortened to the frames that exist reaches the end exactly there") {
    sixfold::Fade fade(960);
    fade.setOn();
    fade.fadeOut(10);
    const std::vector<float> g = gains(fade, 10);
    CHECK(g[8] > 0.0f);
    CHECK(g[9] == 0.0f);
    CHECK(fade.isSilent());

    fade.fadeIn(0);
    CHECK(fade.isOn());
    fade.fadeOut(0);
    CHECK(fade.isSilent());
}

TEST_CASE("fade apply scales every channel, leaves On bit-exact and zeroes Silent") {
    std::vector<float> a(8, -0.5f);
    std::vector<float> b(8, 0.25f);
    float* channels[2] = {a.data(), b.data()};

    sixfold::Fade fade(4);
    fade.setOn();
    fade.apply(channels, 2, 8);
    CHECK(a == std::vector<float>(8, -0.5f));

    fade.fadeOut();
    fade.apply(channels, 2, 8);
    CHECK(a[0] == doctest::Approx(-0.5 * (0.5 - 0.5 * std::cos(kPi * 0.75))));
    CHECK(b[1] == doctest::Approx(0.25 * 0.5));
    for (int k = 3; k < 8; ++k) {
        CHECK(a[k] == 0.0f);
        CHECK_FALSE(std::signbit(a[k]));
        CHECK(b[k] == 0.0f);
    }

    std::vector<float> c(4, 1.0f);
    float* single[1] = {c.data()};
    fade.apply(single, 1, 4);
    CHECK(c == std::vector<float>(4, 0.0f));
}

TEST_CASE("fade apply does not allocate") {
    std::vector<float> a(512, 1.0f);
    float* channels[1] = {a.data()};
    sixfold::Fade fade(960);
    sixfold::test::AllocationScope scope;
    fade.fadeIn();
    fade.apply(channels, 1, 512);
    fade.fadeOut(100);
    fade.apply(channels, 1, 512);
    CHECK(scope.allocations() == 0);
}
