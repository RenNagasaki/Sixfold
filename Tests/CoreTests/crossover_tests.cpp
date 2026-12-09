#include "doctest/doctest.h"

#include "alloc_counter.hpp"
#include "sixfold/crossover.hpp"

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

struct ImpulseResponse {
    std::vector<float> low;
    std::vector<float> high;
};

ImpulseResponse impulseResponse(double sampleRate, double frequencyHz) {
    const std::size_t frames = static_cast<std::size_t>(sampleRate);
    std::vector<float> impulse(frames, 0.0f);
    impulse[0] = 1.0f;
    ImpulseResponse response{std::vector<float>(frames), std::vector<float>(frames)};
    sixfold::LinkwitzRiley4 crossover;
    crossover.prepare(sampleRate, frequencyHz);
    for (std::size_t start = 0; start < frames; start += 256) {
        const std::size_t count = std::min<std::size_t>(256, frames - start);
        crossover.process(impulse.data() + start, response.low.data() + start, response.high.data() + start, count);
    }
    return response;
}

std::complex<double> dft(const std::vector<float>& h, double sampleRate, double hz) {
    std::complex<double> sum = 0.0;
    const double w = 2.0 * kPi * hz / sampleRate;
    for (std::size_t n = 0; n < h.size(); ++n) {
        sum += static_cast<double>(h[n]) * std::polar(1.0, -w * static_cast<double>(n));
    }
    return sum;
}

double db(std::complex<double> value) {
    return 20.0 * std::log10(std::abs(value));
}

void checkCrossover(double sampleRate, double fc) {
    const ImpulseResponse response = impulseResponse(sampleRate, fc);

    const double lowAtFc = db(dft(response.low, sampleRate, fc));
    const double highAtFc = db(dft(response.high, sampleRate, fc));
    CHECK(std::fabs(lowAtFc + 6.02) <= 0.1);
    CHECK(std::fabs(highAtFc + 6.02) <= 0.1);
    CHECK(db(dft(response.low, sampleRate, 4.0 * fc)) <= -45.0);

    std::vector<float> sum(response.low.size());
    for (std::size_t n = 0; n < sum.size(); ++n) {
        sum[n] = response.low[n] + response.high[n];
    }
    double worst = 0.0;
    const int points = 200;
    for (int i = 0; i < points; ++i) {
        const double hz = 20.0 * std::pow(1000.0, static_cast<double>(i) / (points - 1));
        worst = std::max(worst, std::fabs(db(dft(sum, sampleRate, hz))));
    }
    INFO("worst deviation of LP + HP from 0 dB: " << worst);
    CHECK(worst <= 0.05);
}

}

TEST_CASE("LR4 at 80 Hz / 48 kHz: -6.02 dB at fc, flat sum, steep lowpass") {
    checkCrossover(48000.0, 80.0);
}

TEST_CASE("LR4 at 120 Hz / 44.1 kHz: -6.02 dB at fc, flat sum, steep lowpass") {
    checkCrossover(44100.0, 120.0);
}

TEST_CASE("LR4 setFrequency between blocks moves the crossover point") {
    sixfold::LinkwitzRiley4 crossover;
    crossover.prepare(48000.0, 80.0);
    crossover.setFrequency(150.0);
    CHECK(crossover.frequency() == 150.0);

    std::vector<float> impulse(48000, 0.0f);
    impulse[0] = 1.0f;
    std::vector<float> low(impulse.size());
    std::vector<float> high(impulse.size());
    crossover.process(impulse.data(), low.data(), high.data(), impulse.size());
    CHECK(std::fabs(db(dft(low, 48000.0, 150.0)) + 6.02) <= 0.1);
    CHECK(db(dft(low, 48000.0, 80.0)) > -1.0);
}

TEST_CASE("LR4 state decays to exact zero instead of denormals") {
    sixfold::LinkwitzRiley4 crossover;
    crossover.prepare(48000.0, 40.0);
    std::vector<float> block(512, 0.0f);
    std::vector<float> low(512);
    std::vector<float> high(512);
    block[0] = 1.0f;
    crossover.process(block.data(), low.data(), high.data(), block.size());
    block[0] = 0.0f;
    for (int i = 0; i < 200; ++i) {
        crossover.process(block.data(), low.data(), high.data(), block.size());
    }
    for (std::size_t i = 0; i < block.size(); ++i) {
        CHECK(low[i] == 0.0f);
        CHECK(high[i] == 0.0f);
    }
}

TEST_CASE("LR4 process does not allocate") {
    sixfold::LinkwitzRiley4 crossover;
    crossover.prepare(48000.0, 80.0);
    std::vector<float> in(512, 0.25f);
    std::vector<float> low(512);
    std::vector<float> high(512);
    sixfold::test::AllocationScope scope;
    crossover.process(in.data(), low.data(), high.data(), in.size());
    crossover.setFrequency(120.0);
    crossover.process(in.data(), low.data(), high.data(), in.size());
    CHECK(scope.allocations() == 0);
    CHECK(scope.deallocations() == 0);
}
