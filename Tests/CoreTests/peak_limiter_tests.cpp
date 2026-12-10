#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "sixfold/peak_limiter.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace {

using sixfold::PeakLimiter;

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;
constexpr std::size_t kChannels = 6;
constexpr float kCeiling = PeakLimiter::kCeiling;
constexpr double kMinusOneDb = 0.891;

using Signal = std::array<std::vector<float>, kChannels>;

std::size_t frames(double seconds) {
    return static_cast<std::size_t>(std::lround(seconds * kRate));
}

Signal silence(std::size_t length) {
    Signal s;
    for (std::vector<float>& channel : s) {
        channel.assign(length, 0.0f);
    }
    return s;
}

void writeSine(Signal& s, std::size_t channel, std::size_t from, std::size_t count, double amplitude, double hz,
               double phase = 0.0) {
    for (std::size_t n = from; n < from + count; ++n) {
        s[channel][n] = static_cast<float>(
            amplitude * std::sin(2.0 * kPi * hz * static_cast<double>(n - from) / kRate + phase));
    }
}

void writeSquare(Signal& s, std::size_t channel, std::size_t from, std::size_t count, float amplitude) {
    for (std::size_t n = from; n < from + count; ++n) {
        s[channel][n] = ((n - from) % 48) < 24 ? amplitude : -amplitude;
    }
}

struct Result {
    Signal out;
    std::vector<double> gain;
    std::uint64_t allocations = 0;
};

// block 1 records the gain of every output frame.
Result run(PeakLimiter& limiter, const Signal& in, std::size_t block) {
    Result r;
    r.out = in;
    const std::size_t length = in[0].size();
    r.gain.assign(length, 1.0);
    sixfold::test::AllocationScope scope;
    for (std::size_t start = 0; start < length; start += block) {
        const std::size_t count = std::min(block, length - start);
        float* channels[kChannels];
        for (std::size_t c = 0; c < kChannels; ++c) {
            channels[c] = r.out[c].data() + start;
        }
        limiter.process(channels, count);
        r.gain[start] = limiter.gain();
    }
    r.allocations = scope.allocations() + scope.deallocations();
    return r;
}

float maxAbs(const Signal& s) {
    float peak = 0.0f;
    for (const std::vector<float>& channel : s) {
        for (const float v : channel) {
            peak = std::max(peak, std::fabs(v));
        }
    }
    return peak;
}

std::size_t firstOver(const Signal& s) {
    for (std::size_t n = 0; n < s[0].size(); ++n) {
        for (const std::vector<float>& channel : s) {
            if (std::fabs(channel[n]) > kCeiling) {
                return n;
            }
        }
    }
    return s[0].size();
}

std::size_t lastOver(const Signal& s) {
    std::size_t last = s[0].size();
    for (std::size_t n = 0; n < s[0].size(); ++n) {
        for (const std::vector<float>& channel : s) {
            if (std::fabs(channel[n]) > kCeiling) {
                last = n;
            }
        }
    }
    return last;
}

double minGain(const std::vector<double>& gain) {
    return *std::min_element(gain.begin(), gain.end());
}

double maxFallStep(const std::vector<double>& gain) {
    double step = 0.0;
    for (std::size_t n = 1; n < gain.size(); ++n) {
        step = std::max(step, gain[n - 1] - gain[n]);
    }
    return step;
}

bool delayedBitwise(const Signal& in, const Signal& out, std::size_t lookahead, std::size_t from, std::size_t to) {
    for (std::size_t c = 0; c < kChannels; ++c) {
        for (std::size_t n = from; n < to; ++n) {
            const float expected = n < lookahead ? 0.0f : in[c][n - lookahead];
            if (out[c][n] != expected) {
                return false;
            }
        }
    }
    return true;
}

// Ramp start, the frame where the gain first reaches its minimum, and the step bound of property (c).
void checkRamp(const Result& r, const Signal& in, std::size_t lookahead) {
    const double target = minGain(r.gain);
    const auto ramp = static_cast<std::size_t>(
        std::find_if(r.gain.begin(), r.gain.end(), [](double g) { return g < 1.0; }) - r.gain.begin());
    const auto reached = static_cast<std::size_t>(
        std::find_if(r.gain.begin(), r.gain.end(), [&](double g) { return g <= target + 1e-12; }) -
        r.gain.begin());
    CAPTURE(ramp);
    CAPTURE(reached);
    CHECK(ramp <= firstOver(in));
    CHECK(reached - ramp >= lookahead);
    CHECK(maxFallStep(r.gain) <= (1.0 - target) / static_cast<double>(lookahead) + 1e-6);
}

}

TEST_CASE("limiter lookahead is 1.5 ms rounded to frames") {
    PeakLimiter limiter;
    limiter.prepare(48000.0, 512, kChannels);
    CHECK(limiter.lookaheadFrames() == 72);
    limiter.prepare(96000.0, 512, kChannels);
    CHECK(limiter.lookaheadFrames() == 144);
    limiter.prepare(44100.0, 512, kChannels);
    CHECK(limiter.lookaheadFrames() == 66);
}

TEST_CASE("limiter keeps a +6 dBFS sine burst under the ceiling with a ramped, released gain") {
    PeakLimiter limiter;
    limiter.prepare(kRate, 512, kChannels);
    const std::size_t lookahead = limiter.lookaheadFrames();
    const std::size_t burstStart = frames(0.05);
    Signal in = silence(frames(0.05 + 0.1 + 0.7));
    writeSine(in, 0, burstStart, frames(0.1), 2.0, 1000.0);
    writeSine(in, 4, burstStart, frames(0.1), 1.5, 1000.0, 0.3);

    const Result r = run(limiter, in, 1);
    CHECK(maxAbs(r.out) <= kCeiling);
    checkRamp(r, in, lookahead);
    CHECK(limiter.engagements() == 1);
    const double expectedDb = 20.0 * std::log10(2.0 / static_cast<double>(kCeiling));
    MESSAGE("+6 dBFS burst: reduction " << limiter.maxReductionDb() << " dB (expected " << expectedDb
                                        << "), lookahead " << lookahead << " frames");
    CHECK(std::fabs(limiter.maxReductionDb() - expectedDb) <= 0.05);
    CHECK(std::fabs(minGain(r.gain) - static_cast<double>(kCeiling) / 2.0) <= 1e-6);

    const std::size_t releaseFrame = lastOver(in) + frames(0.5);
    CHECK(r.gain[releaseFrame] >= 0.99);
    CHECK(r.gain[releaseFrame] < 1.0);
    CHECK(r.allocations == 0);
}

TEST_CASE("limiter keeps a full-scale square wave under the ceiling") {
    PeakLimiter limiter;
    limiter.prepare(kRate, 512, kChannels);
    Signal in = silence(frames(0.3));
    writeSquare(in, 1, frames(0.02), frames(0.2), 1.0f);
    writeSquare(in, 5, frames(0.02), frames(0.2), -1.0f);

    const Result r = run(limiter, in, 1);
    CHECK(maxAbs(r.out) <= kCeiling);
    checkRamp(r, in, limiter.lookaheadFrames());
    CHECK(limiter.engagements() == 1);
    CHECK(std::fabs(limiter.maxReductionDb() - 20.0 * std::log10(1.0 / static_cast<double>(kCeiling))) <= 1e-4);
}

TEST_CASE("limiter brings a single 4.0 impulse exactly to the ceiling at n0 + L") {
    PeakLimiter limiter;
    limiter.prepare(kRate, 512, kChannels);
    const std::size_t lookahead = limiter.lookaheadFrames();
    const std::size_t n0 = 1000;
    Signal in = silence(frames(0.7));
    writeSine(in, 2, 0, in[2].size(), 0.5, 440.0);
    in[2][n0] = 4.0f;

    const Result r = run(limiter, in, 1);
    CHECK(std::fabs(r.out[2][n0 + lookahead] - kCeiling) <= 1e-6);
    float earlier = 0.0f;
    for (std::size_t n = 0; n < n0 + lookahead; ++n) {
        earlier = std::max(earlier, std::fabs(r.out[2][n]));
    }
    CHECK(earlier <= kCeiling);
    CHECK(delayedBitwise(in, r.out, lookahead, 0, n0));
    CHECK(maxAbs(r.out) <= kCeiling);
    checkRamp(r, in, lookahead);
    CHECK(r.gain[n0 + frames(0.5)] >= 0.99);
    CHECK(limiter.engagements() == 1);
}

TEST_CASE("limiter is a bitwise delay of L for a -1 dBFS sine over 10 s") {
    PeakLimiter limiter;
    limiter.prepare(kRate, 512, kChannels);
    Signal in = silence(frames(10.0));
    for (std::size_t c = 0; c < kChannels; ++c) {
        writeSine(in, c, 0, in[c].size(), kMinusOneDb, 997.0 + 101.0 * static_cast<double>(c),
                  0.7 * static_cast<double>(c));
    }

    const Result r = run(limiter, in, 32);
    CHECK(delayedBitwise(in, r.out, limiter.lookaheadFrames(), 0, in[0].size()));
    CHECK(limiter.engagements() == 0);
    CHECK(limiter.maxReductionDb() == 0.0);
    CHECK(limiter.gain() == 1.0);
    CHECK(r.allocations == 0);
}

TEST_CASE("limiter gain is linked: a burst on C reduces L by the same gain") {
    PeakLimiter limiter;
    limiter.prepare(kRate, 512, kChannels);
    const std::size_t lookahead = limiter.lookaheadFrames();
    Signal in = silence(frames(0.4));
    writeSine(in, 0, 0, in[0].size(), kMinusOneDb, 500.0);
    writeSine(in, 2, frames(0.05), frames(0.1), 2.0, 1000.0);

    const Result r = run(limiter, in, 1);
    double worst = 0.0;
    double lowest = 1.0;
    for (std::size_t n = lookahead; n < in[0].size(); ++n) {
        const double expected = static_cast<double>(static_cast<float>(r.gain[n]) * in[0][n - lookahead]);
        worst = std::max(worst, std::fabs(static_cast<double>(r.out[0][n]) - expected));
        lowest = std::min(lowest, r.gain[n]);
    }
    CHECK(worst <= 1e-7);
    CHECK(std::fabs(lowest - static_cast<double>(kCeiling) / 2.0) <= 1e-6);
    CHECK(r.out[0][frames(0.1)] != in[0][frames(0.1) - lookahead]);
}

TEST_CASE("limiter release snaps to exactly 1: bitwise again after a burst, the next burst is a new engagement") {
    // A 0 dBFS burst snaps 0.94 s after it ends (1 - g from 0.0115 to 1e-6 at tau 100 ms).
    PeakLimiter limiter;
    limiter.prepare(kRate, 512, kChannels);
    const std::size_t lookahead = limiter.lookaheadFrames();
    const std::size_t burst = frames(0.1);
    const std::size_t quietStart = frames(0.05) + burst;
    const std::size_t quiet = frames(2.0);
    const std::size_t length = quietStart + quiet + burst + frames(0.1);
    Signal in = silence(length);
    for (std::size_t c = 0; c < kChannels; ++c) {
        writeSine(in, c, 0, length, kMinusOneDb, 1000.0 + 50.0 * static_cast<double>(c));
    }
    writeSine(in, 1, frames(0.05), burst, 1.0, 1000.0, kPi / 2.0);
    writeSine(in, 1, quietStart + quiet, burst, 1.0, 1000.0, kPi / 2.0);

    const Result r = run(limiter, in, 1);
    CHECK(maxAbs(r.out) <= kCeiling);
    CHECK(delayedBitwise(in, r.out, lookahead, quietStart + frames(1.0) + lookahead, quietStart + quiet));
    CHECK(r.gain[quietStart + quiet - 1] == 1.0);
    CHECK(limiter.engagements() == 2);
}

TEST_CASE("limiter release of a +6 dBFS burst snaps to exactly 1 after about 1.31 s") {
    PeakLimiter limiter;
    limiter.prepare(kRate, 512, kChannels);
    Signal in = silence(frames(2.0));
    writeSine(in, 0, frames(0.05), frames(0.1), 2.0, 1000.0);

    const Result r = run(limiter, in, 1);
    const std::size_t last = lastOver(in);
    const auto snap = static_cast<std::size_t>(
        std::find_if(r.gain.begin() + static_cast<std::ptrdiff_t>(last), r.gain.end(),
                     [](double g) { return g == 1.0; }) -
        r.gain.begin());
    const double snapSec = static_cast<double>(snap - last) / kRate;
    MESSAGE("+6 dBFS burst: gain exactly 1 " << snapSec << " s after the last over-ceiling sample");
    const double expectedSec = 0.0015 + 0.1 * std::log((1.0 - static_cast<double>(kCeiling) / 2.0) / 1e-6);
    CHECK(std::fabs(snapSec - expectedSec) <= 0.002);
    CHECK(delayedBitwise(in, r.out, limiter.lookaheadFrames(), snap + 1, in[0].size()));
}

TEST_CASE("limiter counts two bursts 50 ms apart as one engagement while the gain stays below 1") {
    PeakLimiter limiter;
    limiter.prepare(kRate, 512, kChannels);
    const std::size_t first = frames(0.05);
    const std::size_t burst = frames(0.02);
    const std::size_t second = first + burst + frames(0.05);
    Signal in = silence(second + burst + frames(0.1));
    writeSine(in, 3, first, burst, 2.0, 1000.0);
    writeSine(in, 3, second, burst, 2.0, 1000.0);

    const Result r = run(limiter, in, 1);
    CHECK(limiter.engagements() == 1);
    const double gapMax = *std::max_element(r.gain.begin() + static_cast<std::ptrdiff_t>(first + burst),
                                            r.gain.begin() + static_cast<std::ptrdiff_t>(second));
    CHECK(gapMax < 1.0);
    CHECK(maxAbs(r.out) <= kCeiling);
}

TEST_CASE("limiter reset clears delay line, gain and counters") {
    PeakLimiter limiter;
    limiter.prepare(kRate, 512, kChannels);
    Signal in = silence(frames(0.1));
    writeSine(in, 0, 0, in[0].size(), 2.0, 1000.0);
    run(limiter, in, 32);
    CHECK(limiter.engagements() == 1);
    limiter.reset();
    CHECK(limiter.engagements() == 0);
    CHECK(limiter.maxReductionDb() == 0.0);
    CHECK(limiter.gain() == 1.0);
    Signal quiet = silence(frames(0.1));
    writeSine(quiet, 0, 0, quiet[0].size(), 0.5, 1000.0);
    const Result r = run(limiter, quiet, 32);
    CHECK(delayedBitwise(quiet, r.out, limiter.lookaheadFrames(), 0, quiet[0].size()));
}
