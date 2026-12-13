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
    explicit Feeder(std::uint8_t mask = kAll, float holdSec = 10.0f, double rate = kRate) : rate_(rate) {
        detector.setWiredMask(mask);
        detector.prepare(rate);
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
    void stereo(double amplitude = 0.1) {
        set(0, amplitude);
        set(1, amplitude);
    }

    void feed(std::size_t chunk) {
        for (std::size_t r = 0; r < InputFormatDetector::kRoles; ++r) {
            for (std::size_t i = 0; i < chunk; ++i) {
                const double t = static_cast<double>(frame_ + i) / rate_;
                buffers_[r][i] = static_cast<float>(amplitude_[r] * std::sin(2.0 * kPi * hz_[r] * t));
            }
        }
        detector.process(pointers_.data(), chunk);
        frame_ += chunk;
    }

    void feedChunks(std::size_t chunk, std::uint64_t count) {
        for (std::uint64_t i = 0; i < count; ++i) {
            feed(chunk);
        }
    }

    // Feeds chunks until the format is target or maxFrames are fed; returns the frame reached, 0 if never.
    std::uint64_t feedUntil(std::size_t chunk, InputFormat target, std::uint64_t maxFrames) {
        const std::uint64_t end = frame_ + maxFrames;
        while (frame_ < end) {
            feed(chunk);
            if (format() == target) {
                return frame_;
            }
        }
        return 0;
    }

    // Feeds count chunks and returns how many of them left the format at something other than expected.
    std::uint64_t feedChunksExpecting(std::size_t chunk, std::uint64_t count, InputFormat expected) {
        std::uint64_t misses = 0;
        for (std::uint64_t i = 0; i < count; ++i) {
            feed(chunk);
            if (format() != expected) {
                ++misses;
            }
        }
        return misses;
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
    double rate_;
};

// Brings a feeder to 5.1 with L, R and C at -20 dBFS (2.5 s of 512-frame chunks).
void reach51(Feeder& f) {
    f.set(0, 0.1);
    f.set(1, 0.1);
    f.set(2, 0.1);
    f.feedFrames(512, 120 * 1024);
    REQUIRE(f.format() == InputFormat::Surround51);
}

}

constexpr std::uint64_t kSec512 = 94; // 512-frame chunks per second, rounded up (48128 frames)

TEST_CASE("detector reports none until a wired role is active, stereo for L/R only") {
    Feeder f;
    CHECK(f.format() == InputFormat::None);
    f.feedFrames(512, 5120);
    CHECK(f.format() == InputFormat::None);
    f.stereo(0.5);
    f.feed(512);
    CHECK(f.format() == InputFormat::Stereo);
    f.feedFrames(512, 48128);
    CHECK(f.format() == InputFormat::Stereo);
}

TEST_CASE("detector: a stream that starts with 5.1 is detected after 2 s of input") {
    SUBCASE("512-frame chunks: stereo at 95744, 5.1 at 96256") {
        Feeder f;
        f.stereo();
        f.set(2, 0.1);
        f.feed(512);
        CHECK(f.format() == InputFormat::Stereo);
        CHECK(f.feedUntil(512, InputFormat::Surround51, 10 * 48000) == 96256);
    }
    SUBCASE("32-frame chunks: stereo at 95520, 5.1 at 96000") {
        Feeder f;
        f.stereo();
        f.set(2, 0.1);
        f.feedChunks(32, 95520 / 32);
        CHECK(f.format() == InputFormat::Stereo);
        CHECK(f.feedUntil(32, InputFormat::Surround51, 10 * 48000) == 96000);
    }
}

TEST_CASE("detector: an onset during stereo is detected after more than 75 % of the 2 s span, 72704 frames") {
    Feeder f;
    f.stereo();
    f.feedChunks(512, 5 * kSec512);
    REQUIRE(f.format() == InputFormat::Stereo);
    const std::uint64_t onset = f.frame();
    f.set(2, 0.1);
    f.feedChunks(512, 141);
    CHECK(f.format() == InputFormat::Stereo);
    f.feed(512);
    CHECK(f.format() == InputFormat::Surround51);
    CHECK(f.frame() - onset == 72704);
}

TEST_CASE("detector: a 1.4 s C burst during stereo never switches") {
    Feeder f;
    f.stereo();
    f.feedChunks(512, 5 * kSec512);
    f.set(2, 0.1);
    CHECK(f.feedChunksExpecting(512, 131, InputFormat::Stereo) == 0);
    f.set(2, 0.0);
    CHECK(f.feedChunksExpecting(512, 10 * kSec512, InputFormat::Stereo) == 0);
}

TEST_CASE("detector: 1 s C bursts every 3 s during stereo never switch (60 s)") {
    Feeder f;
    f.stereo();
    std::uint64_t misses = 0;
    for (int period = 0; period < 20; ++period) {
        f.set(2, 0.1);
        misses += f.feedChunksExpecting(512, kSec512, InputFormat::Stereo);
        f.set(2, 0.0);
        misses += f.feedChunksExpecting(512, 2 * kSec512, InputFormat::Stereo);
    }
    CHECK(misses == 0);
}

TEST_CASE("detector: gaps in the C activity are tolerated above 75 %, not below") {
    const auto run = [](std::uint64_t onFrames) {
        Feeder f;
        f.stereo();
        while (f.frame() < 30 * 48000) {
            f.set(2, f.frame() % 24000 < onFrames ? 0.1 : 0.0);
            f.feed(512);
            if (f.format() == InputFormat::Surround51) {
                return f.frame();
            }
        }
        return std::uint64_t{0};
    };
    CHECK(run(19200) == 96256);
    CHECK(run(14400) == 0);
}

TEST_CASE("detector: the activity threshold is -60 dBFS sample peak") {
    SUBCASE("C at -59 dBFS is 5.1 at 96256") {
        Feeder f;
        f.stereo();
        f.set(2, dbfs(-59.0));
        CHECK(f.feedUntil(512, InputFormat::Surround51, 10 * 48000) == 96256);
    }
    SUBCASE("C at -61 dBFS stays stereo for 30 s") {
        Feeder f;
        f.stereo();
        f.set(2, dbfs(-61.0));
        CHECK(f.feedChunksExpecting(512, 30 * kSec512, InputFormat::Stereo) == 0);
    }
    SUBCASE("L/R at -61 dBFS report none after 5 s") {
        Feeder f;
        f.stereo(dbfs(-61.0));
        f.feedChunks(512, 5 * kSec512);
        CHECK(f.format() == InputFormat::None);
    }
    SUBCASE("L/R at -59 dBFS report stereo after the first window") {
        Feeder f;
        f.stereo(dbfs(-59.0));
        f.feed(512);
        CHECK(f.format() == InputFormat::Stereo);
    }
}

TEST_CASE("detector: inactive runs shorter than 2 s neither count nor reset the attack") {
    Feeder f;
    f.stereo();
    f.set(2, 0.1);
    f.feedChunks(512, 141);
    f.silenceAll();
    f.feedChunks(512, 179);
    f.stereo();
    f.set(2, 0.1);
    f.feedChunks(512, 46);
    CHECK(f.frame() == 187392);
    CHECK(f.format() == InputFormat::Stereo);
    f.feed(512);
    CHECK(f.format() == InputFormat::Surround51);
}

TEST_CASE("detector: 2 s of inactive windows clear the attack history") {
    const auto run = [](std::uint64_t gapChunks) {
        Feeder f;
        while (f.frame() < 60 * 48000) {
            f.stereo();
            f.set(2, 0.1);
            f.feedChunks(512, 132);
            f.silenceAll();
            f.feedChunks(512, gapChunks);
            if (f.format() == InputFormat::Surround51) {
                return true;
            }
        }
        return false;
    };
    CHECK_FALSE(run(188));
    CHECK(run(179));
}

TEST_CASE("detector: a 40 Hz LFE-only sine at -50 dBFS with 32-frame chunks is 5.1 at 96000") {
    Feeder f;
    f.set(3, dbfs(-50.0), 40.0);
    CHECK(f.feedUntil(32, InputFormat::Surround51, 10 * 48000) == 96000);
}

TEST_CASE("detector accumulates peaks across chunks until the 10 ms window is full") {
    Feeder f;
    f.stereo(0.5);
    // C is active in one 32-frame chunk of every 15-chunk (480-frame) window.
    std::uint64_t detectedAt = 0;
    for (int window = 0; window < 300 && detectedAt == 0; ++window) {
        for (int chunk = 0; chunk < 15; ++chunk) {
            f.set(2, chunk == 3 ? 0.1 : 0.0);
            f.feed(32);
        }
        if (f.frame() == 95520) {
            CHECK(f.format() == InputFormat::Stereo);
        }
        if (f.format() == InputFormat::Surround51) {
            detectedAt = f.frame();
        }
    }
    CHECK(detectedAt == 96000);
}

TEST_CASE("detector: after a release the attack starts from an empty history") {
    Feeder f(kAll, 5.0f);
    reach51(f);
    f.set(2, 0.0);
    REQUIRE(f.feedUntil(512, InputFormat::Stereo, 10 * 48000) != 0);
    f.set(2, 0.1);
    CHECK(f.feedChunksExpecting(512, 131, InputFormat::Stereo) == 0);
    f.set(2, 0.0);
    CHECK(f.feedChunksExpecting(512, 10 * kSec512, InputFormat::Stereo) == 0);
}

TEST_CASE("detector at 11025 Hz with 64-frame chunks: stereo at 22016, 5.1 at 22144") {
    Feeder f(kAll, 10.0f, 11025.0);
    f.stereo();
    f.set(2, 0.1);
    f.feedChunks(64, 22016 / 64);
    CHECK(f.format() == InputFormat::Stereo);
    CHECK(f.feedUntil(64, InputFormat::Surround51, 11025) == 22144);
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

TEST_CASE("detector reports 7.1 for Lb at -50 dBFS, with and without the 5.1 group") {
    SUBCASE("with the 5.1 group active") {
        Feeder f;
        reach51(f);
        const std::uint64_t onset = f.frame();
        f.set(6, dbfs(-50.0));
        CHECK(f.feedUntil(512, InputFormat::Surround71, 10 * 48000) == onset + 72704);
    }
    SUBCASE("with the 5.1 group silent") {
        Feeder f;
        f.stereo();
        f.set(6, dbfs(-50.0));
        f.feed(512);
        CHECK(f.format() == InputFormat::Stereo);
        CHECK(f.feedUntil(512, InputFormat::Surround71, 10 * 48000) == 96256);
        f.feedFrames(512, 60 * 48000);
        CHECK(f.format() == InputFormat::Surround71);
    }
}

TEST_CASE("detector falls from 7.1 to 5.1 when Lb/Rb stay silent for the hold while only C is active") {
    Feeder f(kAll, 5.0f);
    f.set(2, 0.1);
    f.set(6, 0.1);
    f.set(7, 0.1);
    f.feedChunks(512, 188);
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
        f.feedFrames(512, 3 * 48000);
        CHECK(f.format() == InputFormat::Stereo);
    }
    SUBCASE("only an unwired role carries signal") {
        Feeder f(0x3F);
        f.set(6, 0.5);
        f.set(7, 0.5);
        f.feedFrames(512, 3 * 48000);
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

TEST_CASE("detector process does not allocate through attack, detection and silence clear") {
    Feeder f;
    f.stereo();
    sixfold::test::AllocationScope scope;
    f.feedFrames(32, 24000);
    for (std::size_t role = 2; role < InputFormatDetector::kRoles; ++role) {
        f.set(role, 0.1);
    }
    f.feedFrames(32, 4 * 48000 - 24000);
    f.silenceAll();
    f.feedFrames(32, 2 * 48000 + 4800);
    CHECK(scope.allocations() == 0);
    CHECK(scope.deallocations() == 0);
    CHECK(f.format() == InputFormat::Surround71);
}
