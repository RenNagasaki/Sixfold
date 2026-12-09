#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "sixfold/upmix.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

namespace {

using sixfold::kChannelC;
using sixfold::kChannelL;
using sixfold::kChannelLfe;
using sixfold::kChannelLs;
using sixfold::kChannelR;
using sixfold::kChannelRs;

constexpr double kRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;
constexpr std::size_t kSettle = 24000;
constexpr std::size_t kSeconds = 48000;

using Signal = std::vector<float>;
using Outputs = std::array<Signal, 6>;

class Noise {
public:
    explicit Noise(std::uint32_t seed) : engine_(seed) {}

    float uniform() {
        return static_cast<float>(static_cast<double>(engine_() >> 8) / 8388608.0 - 1.0);
    }

    Signal white(std::size_t frames, float scale) {
        Signal s(frames);
        for (float& x : s) {
            x = scale * uniform();
        }
        return s;
    }

    // Paul Kellet's refined pink filter.
    Signal pink(std::size_t frames, float scale) {
        double b0 = 0, b1 = 0, b2 = 0, b3 = 0, b4 = 0, b5 = 0, b6 = 0;
        Signal s(frames);
        for (float& x : s) {
            const double w = uniform();
            b0 = 0.99886 * b0 + w * 0.0555179;
            b1 = 0.99332 * b1 + w * 0.0750759;
            b2 = 0.96900 * b2 + w * 0.1538520;
            b3 = 0.86650 * b3 + w * 0.3104856;
            b4 = 0.55000 * b4 + w * 0.5329522;
            b5 = -0.7616 * b5 - w * 0.0168980;
            const double pinkValue = b0 + b1 + b2 + b3 + b4 + b5 + b6 + w * 0.5362;
            b6 = w * 0.115926;
            x = static_cast<float>(scale * pinkValue * 0.11);
        }
        return s;
    }

private:
    std::mt19937 engine_;
};

Signal sine(std::size_t frames, double hz, double amplitude, double phase = 0.0) {
    Signal s(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        s[i] = static_cast<float>(amplitude * std::sin(2.0 * kPi * hz * static_cast<double>(i) / kRate + phase));
    }
    return s;
}

Signal negated(const Signal& s) {
    Signal out(s);
    for (float& x : out) {
        x = -x;
    }
    return out;
}

sixfold::Upmix makeUpmix(const sixfold::UpmixParams& params) {
    sixfold::Upmix upmix;
    upmix.setParams(params);
    upmix.prepare(kRate, 512);
    return upmix;
}

sixfold::UpmixParams intensity(float value) {
    sixfold::UpmixParams params;
    params.intensity = value;
    return params;
}

void appendRun(sixfold::Upmix& upmix, const Signal& l, const Signal& r, Outputs& out, std::size_t block = 512) {
    const std::size_t offset = out[0].size();
    for (Signal& channel : out) {
        channel.resize(offset + l.size());
    }
    for (std::size_t start = 0; start < l.size(); start += block) {
        const std::size_t count = std::min(block, l.size() - start);
        float* dest[6];
        for (std::size_t c = 0; c < 6; ++c) {
            dest[c] = out[c].data() + offset + start;
        }
        upmix.process(l.data() + start, r.data() + start, dest, count);
    }
}

Outputs run(sixfold::Upmix& upmix, const Signal& l, const Signal& r, std::size_t block = 512) {
    Outputs out;
    appendRun(upmix, l, r, out, block);
    return out;
}

double rms(const Signal& s, std::size_t from = kSettle) {
    double sum = 0.0;
    for (std::size_t i = from; i < s.size(); ++i) {
        sum += static_cast<double>(s[i]) * s[i];
    }
    return std::sqrt(sum / static_cast<double>(s.size() - from));
}

double dbRe(const Signal& s, const Signal& reference) {
    return 20.0 * std::log10(rms(s) / rms(reference));
}

float peak(const Signal& s) {
    float p = 0.0f;
    for (float x : s) {
        p = std::max(p, std::fabs(x));
    }
    return p;
}

float maxStep(const Signal& s) {
    float step = 0.0f;
    for (std::size_t i = 1; i < s.size(); ++i) {
        step = std::max(step, std::fabs(s[i] - s[i - 1]));
    }
    return step;
}

}

TEST_CASE("upmix L=R pink noise moves into the centre at its own level") {
    Noise noise(1);
    const Signal x = noise.pink(2 * kSeconds, 0.3f);
    sixfold::Upmix upmix = makeUpmix(intensity(1.0f));
    const Outputs out = run(upmix, x, x);

    const double centre = dbRe(out[kChannelC], x);
    CHECK(std::fabs(centre) <= 0.5);
    CHECK(dbRe(out[kChannelL], x) <= -40.0);
    CHECK(dbRe(out[kChannelR], x) <= -40.0);
    CHECK(dbRe(out[kChannelLs], x) <= -40.0);
    CHECK(dbRe(out[kChannelRs], x) <= -40.0);
}

TEST_CASE("upmix L=-R pink noise goes to the surrounds, not the centre") {
    Noise noise(2);
    const Signal x = noise.pink(2 * kSeconds, 0.3f);
    sixfold::Upmix upmix = makeUpmix(intensity(1.0f));
    const Outputs out = run(upmix, x, negated(x));

    CHECK(dbRe(out[kChannelC], x) <= -40.0);
    CHECK(dbRe(out[kChannelLs], x) >= -6.0);
    CHECK(dbRe(out[kChannelRs], x) >= -6.0);
}

TEST_CASE("upmix surrounds are decorrelated from each other") {
    Noise noise(3);
    const Signal x = noise.white(2 * kSeconds, 0.3f);
    sixfold::Upmix upmix = makeUpmix(intensity(1.0f));
    const Outputs out = run(upmix, x, negated(x));

    double ls2 = 0.0;
    double rs2 = 0.0;
    double cross = 0.0;
    for (std::size_t i = kSettle; i < x.size(); ++i) {
        ls2 += static_cast<double>(out[kChannelLs][i]) * out[kChannelLs][i];
        rs2 += static_cast<double>(out[kChannelRs][i]) * out[kChannelRs][i];
        cross += static_cast<double>(out[kChannelLs][i]) * out[kChannelRs][i];
    }
    const double correlation = cross / std::sqrt(ls2 * rs2);
    CHECK(std::fabs(correlation) <= 0.2);
}

TEST_CASE("upmix surround delay is 12 ms") {
    sixfold::Upmix upmix = makeUpmix(intensity(1.0f));
    Signal l(2048, 0.0f);
    l[0] = 1.0f;
    const Outputs out = run(upmix, l, negated(l));
    const std::size_t expected = 576;
    CHECK(upmix.surroundDelayFrames() == expected);
    for (int channel : {kChannelLs, kChannelRs}) {
        const auto first = std::find_if(out[channel].begin(), out[channel].end(), [](float v) { return v != 0.0f; });
        CHECK(static_cast<std::size_t>(first - out[channel].begin()) == expected);
    }
}

TEST_CASE("upmix L only stays out of R and C") {
    Noise noise(4);
    const Signal x = noise.pink(2 * kSeconds, 0.3f);
    const Signal silence(x.size(), 0.0f);
    sixfold::Upmix upmix = makeUpmix(intensity(1.0f));
    const Outputs out = run(upmix, x, silence);

    CHECK(rms(out[kChannelR]) <= rms(x) * std::pow(10.0, -30.0 / 20.0));
    CHECK(rms(out[kChannelC]) <= rms(x) * std::pow(10.0, -30.0 / 20.0));
}

TEST_CASE("upmix intensity 0 passes the mains bit-exact, also 100 ms after a change from 1") {
    Noise noise(5);
    const Signal a = noise.pink(kSeconds, 0.3f);
    const Signal b = noise.pink(kSeconds, 0.3f);
    Signal l(a.size());
    Signal r(a.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        l[i] = a[i] + 0.5f * b[i];
        r[i] = a[i] - 0.5f * b[i];
    }

    auto checkExact = [&](const Outputs& out, std::size_t from) {
        bool mainsExact = true;
        bool restZero = true;
        for (std::size_t i = from; i < l.size(); ++i) {
            mainsExact = mainsExact && out[kChannelL][i] == l[i] && out[kChannelR][i] == r[i];
            for (int channel : {kChannelC, kChannelLfe, kChannelLs, kChannelRs}) {
                restZero = restZero && out[channel][i] == 0.0f;
            }
        }
        CHECK(mainsExact);
        CHECK(restZero);
    };

    SUBCASE("from the start") {
        sixfold::Upmix upmix = makeUpmix(intensity(0.0f));
        checkExact(run(upmix, l, r), 0);
    }
    SUBCASE("100 ms after switching from 1 to 0") {
        sixfold::Upmix upmix = makeUpmix(intensity(1.0f));
        const Outputs before = run(upmix, l, r);
        CHECK(rms(before[kChannelC], 0) > 0.01);
        upmix.setParams(intensity(0.0f));
        checkExact(run(upmix, l, r), 4800);
    }
}

TEST_CASE("upmix digital silence gives exact zeros, also long after a signal") {
    sixfold::Upmix upmix = makeUpmix([] {
        sixfold::UpmixParams p;
        p.smallMask = 0x3F;
        return p;
    }());
    const Signal silence(kSeconds, 0.0f);

    auto allZero = [](const Outputs& out, std::size_t from) {
        bool zero = true;
        for (const Signal& channel : out) {
            for (std::size_t i = from; i < channel.size(); ++i) {
                zero = zero && channel[i] == 0.0f;
            }
        }
        return zero;
    };

    CHECK(allZero(run(upmix, silence, silence), 0));

    Noise noise(6);
    run(upmix, noise.white(kSeconds, 0.5f), noise.white(kSeconds, 0.5f));
    Outputs tail = run(upmix, silence, silence);
    appendRun(upmix, silence, silence, tail);
    bool finite = true;
    for (const Signal& channel : tail) {
        for (float v : channel) {
            finite = finite && std::isfinite(v);
        }
    }
    CHECK(finite);
    CHECK(allZero(tail, kSeconds));
}

TEST_CASE("upmix never raises the peak more than 1 dB for full-scale noise") {
    const double limit = std::pow(10.0, 1.0 / 20.0);
    Noise noise(7);

    SUBCASE("uncorrelated") {
        const Signal l = noise.white(5 * kSeconds, 1.0f);
        const Signal r = noise.white(5 * kSeconds, 1.0f);
        sixfold::Upmix upmix = makeUpmix(intensity(1.0f));
        const Outputs out = run(upmix, l, r);
        const float inputPeak = std::max(peak(l), peak(r));
        for (int channel = 0; channel < 6; ++channel) {
            CHECK(peak(out[channel]) <= inputPeak * limit);
        }
    }
    SUBCASE("L=R") {
        const Signal x = noise.white(5 * kSeconds, 1.0f);
        sixfold::Upmix upmix = makeUpmix(intensity(1.0f));
        const Outputs out = run(upmix, x, x);
        for (int channel = 0; channel < 6; ++channel) {
            CHECK(peak(out[channel]) <= peak(x) * limit);
        }
    }
}

TEST_CASE("upmix bass management with small L and R at 80 Hz") {
    sixfold::UpmixParams params;
    params.intensity = 0.0f;
    params.smallMask = (1u << kChannelL) | (1u << kChannelR);
    params.crossoverHz = 80.0f;

    const Signal tone = sine(2 * kSeconds, 30.0, 0.5);
    const Signal silence(tone.size(), 0.0f);

    SUBCASE("L only at 30 Hz: mains attenuated, LFE at L level plus lfe gain") {
        for (float lfeGainDb : {0.0f, -10.0f, 6.0f}) {
            params.lfeGainDb = lfeGainDb;
            sixfold::Upmix upmix = makeUpmix(params);
            const Outputs out = run(upmix, tone, silence);
            const double lfe = dbRe(out[kChannelLfe], tone);
            CHECK(dbRe(out[kChannelL], tone) <= -20.0);
            CHECK(std::fabs(lfe - lfeGainDb) <= 1.0);
        }
    }
    SUBCASE("L=R at 30 Hz: LFE +6.02 dB") {
        sixfold::Upmix upmix = makeUpmix(params);
        const Outputs out = run(upmix, tone, tone);
        const double lfe = dbRe(out[kChannelLfe], tone);
        CHECK(std::fabs(lfe - 6.02) <= 1.0);
        CHECK(dbRe(out[kChannelR], tone) <= -20.0);
    }
    SUBCASE("large speakers keep their bass and LFE stays exactly 0") {
        params.smallMask = 0;
        sixfold::Upmix upmix = makeUpmix(params);
        const Outputs out = run(upmix, tone, silence);
        CHECK(out[kChannelL] == tone);
        CHECK(peak(out[kChannelLfe]) == 0.0f);
    }
}

TEST_CASE("upmix intensity jump 0 -> 1 makes no step above the input's") {
    const Signal l = sine(kSeconds, 1000.0, 0.5);
    const Signal r = sine(kSeconds, 1000.0, 0.5, 0.6);
    const float inputStep = std::max(maxStep(l), maxStep(r));

    sixfold::Upmix upmix = makeUpmix(intensity(0.0f));
    Outputs out = run(upmix, l, r);
    upmix.setParams(intensity(1.0f));
    appendRun(upmix, l, r, out);

    CHECK(peak(out[kChannelC]) > 0.3f);
    for (int channel = 0; channel < 6; ++channel) {
        CHECK(maxStep(out[channel]) <= 1.1f * inputStep);
    }
}

TEST_CASE("upmix output does not depend on the block size") {
    Noise noise(8);
    const Signal l = noise.pink(kSeconds / 4, 0.3f);
    const Signal r = noise.pink(kSeconds / 4, 0.3f);
    sixfold::UpmixParams params;
    params.smallMask = 0x37;
    sixfold::Upmix a = makeUpmix(params);
    sixfold::Upmix b = makeUpmix(params);
    const Outputs whole = run(a, l, r, 512);
    const Outputs pieces = run(b, l, r, 7);
    for (int channel = 0; channel < 6; ++channel) {
        CHECK(whole[channel] == pieces[channel]);
    }
}

TEST_CASE("upmix process does not allocate") {
    Noise noise(9);
    const Signal l = noise.pink(4096, 0.3f);
    const Signal r = noise.pink(4096, 0.3f);
    Outputs out;
    for (Signal& channel : out) {
        channel.resize(512);
    }
    float* dest[6];
    for (int c = 0; c < 6; ++c) {
        dest[c] = out[c].data();
    }
    sixfold::Upmix upmix = makeUpmix(intensity(1.0f));
    sixfold::UpmixParams changed;
    changed.intensity = 0.3f;
    changed.smallMask = 0x37;
    changed.crossoverHz = 150.0f;
    changed.lfeGainDb = 5.0f;

    sixfold::test::AllocationScope scope;
    for (std::size_t start = 0; start < l.size(); start += 512) {
        if (start == 1024) {
            upmix.setParams(changed);
        }
        upmix.process(l.data() + start, r.data() + start, dest, 512);
    }
    CHECK(scope.allocations() == 0);
    CHECK(scope.deallocations() == 0);
}

TEST_CASE("smoothed value: 99 % after ~23 ms, exactly at the target after ~70 ms") {
    sixfold::SmoothedValue value;
    value.prepare(kRate);
    value.setImmediate(1.0);
    value.setTarget(0.0);
    std::size_t to99 = 0;
    std::size_t toTarget = 0;
    for (std::size_t n = 1; n <= 9600; ++n) {
        const double v = value.next();
        if (to99 == 0 && v <= 0.01) {
            to99 = n;
        }
        if (toTarget == 0 && v == 0.0) {
            toTarget = n;
        }
    }
    CHECK(to99 == 1106);
    CHECK(toTarget == 3316);
    CHECK_FALSE(value.isSmoothing());
}
