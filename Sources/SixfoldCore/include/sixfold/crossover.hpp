#pragma once

#include "sixfold/biquad.hpp"

#include <cstddef>

namespace sixfold {

// Lowpass and highpass outputs sum to an allpass with flat magnitude.
class LinkwitzRiley4 {
public:
    void prepare(double sampleRate, double frequencyHz);
    void setFrequency(double frequencyHz);
    double frequency() const { return frequency_; }

    void tick(double x, double& low, double& high) {
        low = lp2_.tick(lp1_.tick(x));
        high = hp2_.tick(hp1_.tick(x));
    }

    void process(const float* in, float* low, float* high, std::size_t frames);
    void flushDenormals();
    void reset();

private:
    double sampleRate_ = 48000.0;
    double frequency_ = 80.0;
    Biquad lp1_;
    Biquad lp2_;
    Biquad hp1_;
    Biquad hp2_;
};

}
