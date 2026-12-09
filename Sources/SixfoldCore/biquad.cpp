#include "sixfold/biquad.hpp"

#include <cmath>

namespace sixfold {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kButterworthQ = 0.70710678118654752440;

struct Prewarped {
    double cosw;
    double alpha;
};

Prewarped prewarp(double sampleRate, double cutoffHz) {
    const double w = 2.0 * kPi * cutoffHz / sampleRate;
    return {std::cos(w), std::sin(w) / (2.0 * kButterworthQ)};
}

}

BiquadCoefficients BiquadCoefficients::butterworthLowpass(double sampleRate, double cutoffHz) {
    const Prewarped p = prewarp(sampleRate, cutoffHz);
    const double a0 = 1.0 + p.alpha;
    BiquadCoefficients c;
    c.b0 = (1.0 - p.cosw) / 2.0 / a0;
    c.b1 = (1.0 - p.cosw) / a0;
    c.b2 = c.b0;
    c.a1 = -2.0 * p.cosw / a0;
    c.a2 = (1.0 - p.alpha) / a0;
    return c;
}

BiquadCoefficients BiquadCoefficients::butterworthHighpass(double sampleRate, double cutoffHz) {
    const Prewarped p = prewarp(sampleRate, cutoffHz);
    const double a0 = 1.0 + p.alpha;
    BiquadCoefficients c;
    c.b0 = (1.0 + p.cosw) / 2.0 / a0;
    c.b1 = -(1.0 + p.cosw) / a0;
    c.b2 = c.b0;
    c.a1 = -2.0 * p.cosw / a0;
    c.a2 = (1.0 - p.alpha) / a0;
    return c;
}

}
