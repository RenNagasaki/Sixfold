#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "sixfold/input_format_detector.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace {

using sixfold::InputFormat;
using sixfold::InputFormatDetector;

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;
constexpr std::uint8_t kAll = 0xFF;

double dbfs(double db) {
    return std::pow(10.0, db / 20.0);
}

// Per role: sine amplitude (0 = silent) and frequency; the signal continues across feeds.
class Feeder {
public:
    explicit Feeder(std::uint8_t mask = kAll, float holdSec = 10.0f) {
        detector.setWiredMask(mask);
        detector.prepare(kRate);
        detector.setHoldSec(holdSec);
        for (std::size_t r = 0; r < InputFormatDetector::kRoles; ++r) {
            buffers_[r].assign(8192, 0.0f);
            pointers_[r] = buffers_[r].data();
        }
    }

    void set(std::size_t role, double amplitude, double hz = 1000.0) {
        amplitude_[role] = amplitude;
        hz_[role] = hz;
    }

    void silenceAll() { amplitude_.fill(0.0); }

    void feed(std::size_t chunk) {
        for (std::size_t r = 0; r < InputFormatDetector::kRoles; ++r) {
            for (std::size_t i = 0; i < chunk; ++i) {
                const double t = static_cast<double>(frame_ + i) / kRate;
                buffers_[r][i] = static_cast<float>(amplitude_[r] * std::sin(2.0 * kPi * hz_[r] * t));
            }
        }
        detector.process(pointers_.data(), chunk);
        frame_ += chunk;
    }

    void feedFrames(std::size_t chunk, std::uint64_t frames) {
        for (std::uint64_t done = 0; done < frames; done += chunk) {
            feed(chunk);
        }
    }

    InputFormat format() const { return detector.format(); }
    std::uint64_t frame() const { return frame_; }

    InputFormatDetector detector;

private:
    std::array<std::vector<float>, InputFormatDetector::kRoles> buffers_;
    std::array<const float*, InputFormatDetector::kRoles> pointers_{};
    std::array<double, InputFormatDetector::kRoles> amplitude_{};
    std::array<double, InputFormatDetector::kRoles> hz_{};
    std::uint64_t frame_ = 0;
};

// Brings a feeder to 5.1 with L, R and C at -20 dBFS (one second of 512-frame chunks).
void reach51(Feeder& f) {
    f.set(0, 0.1);
    f.set(1, 0.1);
    f.set(2, 0.1);
    f.feedFrames(512, 48128);
    REQUIRE(f.format() == InputFormat::Surround51);
}

}

TEST_CASE("detector reports none until a wired role is active, stereo for L/R only") {
    Feeder f;
    CHECK(f.format() == InputFormat::None);
    f.feedFrames(512, 5120);
    CHECK(f.format() == InputFormat::None);
    f.set(0, 0.5);
    f.set(1, 0.5);
    f.feed(512);
    CHECK(f.format() == InputFormat::Stereo);
    f.feedFrames(512, 48128);
    CHECK(f.format() == InputFormat::Stereo);
}

TEST_CASE("detector attack: C at -70 dBFS is 5.1 after the 2nd 512-frame chunk, not after the 1st") {
    Feeder f;
    f.set(0, 0.5);
    f.set(1, 0.5);
    f.set(2, dbfs(-70.0));
    f.feed(512);
    CHECK(f.format() == InputFormat::Stereo);
    f.feed(512);
    CHECK(f.format() == InputFormat::Surround51);
}

TEST_CASE("detector attack: a 40 Hz LFE-only sine at -70 dBFS with 32-frame chunks is 5.1 within 40 ms") {
    Feeder f;
    f.set(3, dbfs(-70.0), 40.0);
    std::uint64_t detectedAt = 0;
    while (f.frame() < 48000 && detectedAt == 0) {
        f.feed(32);
        if (f.format() == InputFormat::Surround51) {
            detectedAt = f.frame();
        }
    }
    MESSAGE("LFE-only 40 Hz at -70 dBFS detected after " << detectedAt << " frames");
    CHECK(detectedAt == 960);
    CHECK(detectedAt <= 1920);
}

TEST_CASE("detector ignores C at -90 dBFS") {
    Feeder f;
    f.set(0, 0.5);
    f.set(1, 0.5);
    f.set(2, dbfs(-90.0));
    f.feedFrames(512, 10 * 48128);
    CHECK(f.format() == InputFormat::Stereo);
}

TEST_CASE("detector accumulates peaks across chunks until the 10 ms window is full") {
    Feeder f;
    f.set(0, 0.5);
    f.set(1, 0.5);
    // C is active in one 32-frame chunk of every 15-chunk (480-frame) window.
    for (int window = 0; window < 2; ++window) {
        for (int chunk = 0; chunk < 15; ++chunk) {
            f.set(2, chunk == 3 ? 0.1 : 0.0);
            f.feed(32);
        }
        CHECK(f.format() == (window == 0 ? InputFormat::Stereo : InputFormat::Surround51));
    }
}

TEST_CASE("detector release: 5.1 after hold - 1 window, stereo after hold + 1 window") {
    for (const float hold : {10.0f, 5.0f}) {
        CAPTURE(hold);
        Feeder f(kAll, hold);
        reach51(f);
        f.set(2, 0.0);
        const auto lastHeld = static_cast<std::uint64_t>(std::floor(hold * kRate / 512.0));
        for (std::uint64_t w = 0; w < lastHeld; ++w) {
            f.feed(512);
        }
        CHECK(f.format() == InputFormat::Surround51);
        CHECK(static_cast<double>(lastHeld * 512) > hold * kRate - 512.0);
        f.feed(512);
        CHECK(f.format() == InputFormat::Stereo);
        CHECK(static_cast<double>((lastHeld + 1) * 512) < hold * kRate + 512.0);
    }
}

TEST_CASE("detector hold change during a release applies to the frames already counted") {
    SUBCASE("10 s -> 5 s after 7 s releases at the next window") {
        Feeder f(kAll, 10.0f);
        reach51(f);
        f.set(2, 0.0);
        f.feedFrames(512, 7 * 48000);
        CHECK(f.format() == InputFormat::Surround51);
        f.detector.setHoldSec(5.0f);
        f.feed(512);
        CHECK(f.format() == InputFormat::Stereo);
    }
    SUBCASE("10 s -> 20 s after 7 s holds until 20 s + 1 window") {
        Feeder f(kAll, 10.0f);
        reach51(f);
        f.set(2, 0.0);
        const std::uint64_t releaseStart = f.frame();
        f.feedFrames(512, 7 * 48000);
        f.detector.setHoldSec(20.0f);
        f.feedFrames(512, 12 * 48000);
        CHECK(f.format() == InputFormat::Surround51);
        CHECK(f.frame() - releaseStart >= 19 * 48000);
        while (f.format() == InputFormat::Surround51 && f.frame() < 40 * 48000) {
            f.feed(512);
        }
        CHECK(f.format() == InputFormat::Stereo);
        const std::uint64_t released = f.frame() - releaseStart;
        CHECK(released >= 20 * 48000);
        CHECK(released <= 20 * 48000 + 512);
    }
}

TEST_CASE("detector keeps 5.1 through 120 s of total silence; silence does not count towards release") {
    Feeder f(kAll, 10.0f);
    reach51(f);
    f.set(2, 0.0);
    f.feedFrames(512, 6 * 48000);
    f.silenceAll();
    f.feedFrames(512, 120 * 48000);
    CHECK(f.format() == InputFormat::Surround51);
    f.set(0, 0.1);
    f.set(1, 0.1);
    f.feedFrames(512, 3 * 48000);
    CHECK(f.format() == InputFormat::Surround51);
    f.feedFrames(512, 2 * 48000);
    CHECK(f.format() == InputFormat::Stereo);
}

TEST_CASE("detector reports 7.1 for Lb at -60 dBFS, with and without the 5.1 group") {
    SUBCASE("with the 5.1 group active") {
        Feeder f;
        reach51(f);
        f.set(6, dbfs(-60.0));
        f.feedFrames(512, 1024);
        CHECK(f.format() == InputFormat::Surround71);
    }
    SUBCASE("with the 5.1 group silent") {
        Feeder f;
        f.set(0, 0.1);
        f.set(1, 0.1);
        f.set(6, dbfs(-60.0));
        f.feed(512);
        CHECK(f.format() == InputFormat::Stereo);
        f.feed(512);
        CHECK(f.format() == InputFormat::Surround71);
        f.feedFrames(512, 60 * 48000);
        CHECK(f.format() == InputFormat::Surround71);
    }
}

TEST_CASE("detector falls from 7.1 to 5.1 when Lb/Rb stay silent for the hold while only C is active") {
    Feeder f(kAll, 5.0f);
    f.set(2, 0.1);
    f.set(6, 0.1);
    f.set(7, 0.1);
    f.feedFrames(512, 48128);
    REQUIRE(f.format() == InputFormat::Surround71);
    f.set(6, 0.0);
    f.set(7, 0.0);
    f.feedFrames(512, 468 * 512);
    CHECK(f.format() == InputFormat::Surround71);
    f.feed(512);
    CHECK(f.format() == InputFormat::Surround51);
}

TEST_CASE("detector ignores unwired roles") {
    SUBCASE("C unwired") {
        Feeder f(0x03);
        f.set(0, 0.1);
        f.set(1, 0.1);
        f.set(2, 0.5);
        f.feedFrames(512, 48128);
        CHECK(f.format() == InputFormat::Stereo);
    }
    SUBCASE("only an unwired role carries signal") {
        Feeder f(0x3F);
        f.set(6, 0.5);
        f.set(7, 0.5);
        f.feedFrames(512, 48128);
        CHECK(f.format() == InputFormat::None);
    }
    SUBCASE("null pointer for a wired role reads as silence") {
        InputFormatDetector detector;
        detector.setWiredMask(kAll);
        detector.prepare(kRate);
        std::vector<float> loud(512, 0.5f);
        const float* roles[8] = {loud.data(), loud.data(), nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
        detector.process(roles, 512);
        detector.process(roles, 512);
        CHECK(detector.format() == InputFormat::Stereo);
    }
}

TEST_CASE("detector hold is clamped to 5..60 s and ignores non-finite values") {
    InputFormatDetector detector;
    detector.prepare(kRate);
    CHECK(detector.holdSec() == 10.0f);
    detector.setHoldSec(2.0f);
    CHECK(detector.holdSec() == 5.0f);
    detector.setHoldSec(75.0f);
    CHECK(detector.holdSec() == 60.0f);
    detector.setHoldSec(std::numeric_limits<float>::quiet_NaN());
    CHECK(detector.holdSec() == 60.0f);
    detector.setHoldSec(std::numeric_limits<float>::infinity());
    CHECK(detector.holdSec() == 60.0f);
    detector.setHoldSec(17.5f);
    CHECK(detector.holdSec() == 17.5f);
}

TEST_CASE("detector process does not allocate") {
    Feeder f;
    f.set(0, 0.1);
    f.set(2, 0.1);
    f.set(6, 0.1);
    sixfold::test::AllocationScope scope;
    f.feedFrames(32, 48000);
    CHECK(scope.allocations() == 0);
    CHECK(scope.deallocations() == 0);
    CHECK(f.format() == InputFormat::Surround71);
}
