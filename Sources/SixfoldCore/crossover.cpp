#include "sixfold/crossover.hpp"

namespace sixfold {

void LinkwitzRiley4::prepare(double sampleRate, double frequencyHz) {
    sampleRate_ = sampleRate;
    reset();
    setFrequency(frequencyHz);
}

void LinkwitzRiley4::setFrequency(double frequencyHz) {
    frequency_ = frequencyHz;
    const BiquadCoefficients low = BiquadCoefficients::butterworthLowpass(sampleRate_, frequencyHz);
    const BiquadCoefficients high = BiquadCoefficients::butterworthHighpass(sampleRate_, frequencyHz);
    lp1_.setCoefficients(low);
    lp2_.setCoefficients(low);
    hp1_.setCoefficients(high);
    hp2_.setCoefficients(high);
}

void LinkwitzRiley4::process(const float* in, float* low, float* high, std::size_t frames) {
    for (std::size_t i = 0; i < frames; ++i) {
        double l = 0.0;
        double h = 0.0;
        tick(in[i], l, h);
        low[i] = static_cast<float>(l);
        high[i] = static_cast<float>(h);
    }
    flushDenormals();
}

void LinkwitzRiley4::flushDenormals() {
    lp1_.flushDenormals();
    lp2_.flushDenormals();
    hp1_.flushDenormals();
    hp2_.flushDenormals();
}

void LinkwitzRiley4::reset() {
    lp1_.reset();
    lp2_.reset();
    hp1_.reset();
    hp2_.reset();
}

}
