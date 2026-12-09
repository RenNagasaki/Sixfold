#pragma once

#include <cstddef>

namespace sixfold {

inline constexpr double kDenormalThreshold = 1e-30;

inline double flushDenormal(double value) {
    return (value < kDenormalThreshold && value > -kDenormalThreshold) ? 0.0 : value;
}

inline float flushDenormal(float value) {
    return (value < 1e-30f && value > -1e-30f) ? 0.0f : value;
}

struct BiquadCoefficients {
    double b0 = 1.0;
    double b1 = 0.0;
    double b2 = 0.0;
    double a1 = 0.0;
    double a2 = 0.0;

    static BiquadCoefficients butterworthLowpass(double sampleRate, double cutoffHz);
    static BiquadCoefficients butterworthHighpass(double sampleRate, double cutoffHz);
};

class Biquad {
public:
    void setCoefficients(const BiquadCoefficients& coefficients) { c_ = coefficients; }
    const BiquadCoefficients& coefficients() const { return c_; }

    double tick(double x) {
        const double y = c_.b0 * x + z1_;
        z1_ = c_.b1 * x - c_.a1 * y + z2_;
        z2_ = c_.b2 * x - c_.a2 * y;
        return y;
    }

    void process(const float* in, float* out, std::size_t frames) {
        for (std::size_t i = 0; i < frames; ++i) {
            out[i] = static_cast<float>(tick(in[i]));
        }
        flushDenormals();
    }

    void flushDenormals() {
        z1_ = flushDenormal(z1_);
        z2_ = flushDenormal(z2_);
    }

    void reset() {
        z1_ = 0.0;
        z2_ = 0.0;
    }

private:
    BiquadCoefficients c_;
    double z1_ = 0.0;
    double z2_ = 0.0;
};

}
