#include "sixfold/upmix.hpp"

#include <algorithm>
#include <cmath>

namespace sixfold {

namespace {

double dbToGain(double db) {
    return std::pow(10.0, db / 20.0);
}

std::size_t framesFor(double seconds, double sampleRate) {
    return static_cast<std::size_t>(std::lround(seconds * sampleRate));
}

}

void SchroederAllpass::prepare(std::size_t delayFrames, float coefficient) {
    buffer_.assign(std::max<std::size_t>(delayFrames, 1), 0.0f);
    position_ = 0;
    coefficient_ = coefficient;
}

void SchroederAllpass::reset() {
    std::fill(buffer_.begin(), buffer_.end(), 0.0f);
    position_ = 0;
}

UpmixParams Upmix::clamped(const UpmixParams& params) {
    UpmixParams p = params;
    p.intensity = std::isfinite(p.intensity) ? std::clamp(p.intensity, 0.0f, 1.0f) : 0.0f;
    p.crossoverHz = std::isfinite(p.crossoverHz) ? std::clamp(p.crossoverHz, 40.0f, 200.0f) : 80.0f;
    p.lfeGainDb = std::isfinite(p.lfeGainDb) ? std::clamp(p.lfeGainDb, -20.0f, 10.0f) : 0.0f;
    p.smallMask &= 0x3Fu & ~(1u << kChannelLfe);
    return p;
}

void Upmix::prepare(double sampleRate, std::size_t maxFrames) {
    sampleRate_ = sampleRate;
    maxFrames_ = maxFrames;

    intensity_.prepare(sampleRate);
    crossoverHz_.prepare(sampleRate);
    lfeGain_.prepare(sampleRate);
    for (SmoothedValue& weight : smallWeight_) {
        weight.prepare(sampleRate);
    }

    energyCoefficient_ = 1.0 - std::exp(-1.0 / (kCorrelationSeconds * sampleRate));
    surroundDelay_.assign(framesFor(kSurroundDelaySeconds, sampleRate), 0.0f);
    surroundLowpass_.setCoefficients(
        BiquadCoefficients::butterworthLowpass(sampleRate, std::min(kSurroundLowpassHz, 0.45 * sampleRate)));
    for (std::size_t i = 0; i < kAllpassStages; ++i) {
        allpassLeft_[i].prepare(framesFor(kAllpassDelaysLeftMs[i] / 1000.0, sampleRate), kAllpassCoefficient);
        allpassRight_[i].prepare(framesFor(kAllpassDelaysRightMs[i] / 1000.0, sampleRate), kAllpassCoefficient);
    }
    for (LinkwitzRiley4& crossover : crossover_) {
        crossover.prepare(sampleRate, params_.crossoverHz);
    }
    reset();
}

void Upmix::setParams(const UpmixParams& params) {
    params_ = clamped(params);
    intensity_.setTarget(params_.intensity);
    crossoverHz_.setTarget(params_.crossoverHz);
    lfeGain_.setTarget(dbToGain(params_.lfeGainDb));
    for (int channel : kMains) {
        smallWeight_[channel].setTarget((params_.smallMask >> channel) & 1u ? 1.0 : 0.0);
    }
}

void Upmix::jumpToTargets() {
    setParams(params_);
    intensity_.setImmediate(intensity_.target());
    crossoverHz_.setImmediate(crossoverHz_.target());
    lfeGain_.setImmediate(lfeGain_.target());
    for (SmoothedValue& weight : smallWeight_) {
        weight.setImmediate(weight.target());
    }
}

void Upmix::reset() {
    jumpToTargets();
    energyL_ = 0.0;
    energyR_ = 0.0;
    energyLR_ = 0.0;
    std::fill(surroundDelay_.begin(), surroundDelay_.end(), 0.0f);
    surroundDelayPosition_ = 0;
    surroundLowpass_.reset();
    for (std::size_t i = 0; i < kAllpassStages; ++i) {
        allpassLeft_[i].reset();
        allpassRight_[i].reset();
    }
    for (LinkwitzRiley4& crossover : crossover_) {
        crossover.reset();
        crossover.setFrequency(crossoverHz_.current());
    }
}

float Upmix::delaySurround(float s) {
    if (surroundDelay_.empty()) {
        return s;
    }
    const float delayed = surroundDelay_[surroundDelayPosition_];
    surroundDelay_[surroundDelayPosition_] = s;
    if (++surroundDelayPosition_ == surroundDelay_.size()) {
        surroundDelayPosition_ = 0;
    }
    return delayed;
}

void Upmix::process(const float* l, const float* r, float* const* out6, std::size_t frames) {
    if (crossoverHz_.isSmoothing()) {
        crossoverHz_.skip(frames);
        for (LinkwitzRiley4& crossover : crossover_) {
            crossover.setFrequency(crossoverHz_.current());
        }
    }

    for (std::size_t i = 0; i < frames; ++i) {
        const double inL = l[i];
        const double inR = r[i];

        energyL_ += energyCoefficient_ * (inL * inL - energyL_);
        energyR_ += energyCoefficient_ * (inR * inR - energyR_);
        energyLR_ += energyCoefficient_ * (inL * inR - energyLR_);
        double rho = 0.0;
        if (energyL_ >= kEnergyFloor && energyR_ >= kEnergyFloor) {
            rho = std::clamp(energyLR_ / std::sqrt(energyL_ * energyR_), 0.0, 1.0);
        }

        const double intensity = intensity_.next();
        const double g = intensity * rho;
        const double mid = 0.5 * (inL + inR);
        const double side = 0.5 * (inL - inR);

        double mains[kOutputs];
        mains[kChannelL] = g == 0.0 ? inL : inL - g * mid;
        mains[kChannelR] = g == 0.0 ? inR : inR - g * mid;
        mains[kChannelC] = g * mid;

        const double filtered = surroundLowpass_.tick(delaySurround(static_cast<float>(side)));
        float left = static_cast<float>(filtered);
        float right = left;
        for (std::size_t stage = 0; stage < kAllpassStages; ++stage) {
            left = allpassLeft_[stage].tick(left);
            right = allpassRight_[stage].tick(right);
        }
        const double surroundGain = intensity * kSurroundGain;
        mains[kChannelLs] = surroundGain * left;
        mains[kChannelRs] = -surroundGain * right;

        double lfe = 0.0;
        for (int channel : kMains) {
            double low = 0.0;
            double high = 0.0;
            crossover_[channel].tick(mains[channel], low, high);
            const double weight = smallWeight_[channel].next();
            if (weight == 0.0) {
                continue;
            }
            mains[channel] = weight == 1.0 ? high : mains[channel] + weight * (high - mains[channel]);
            lfe += weight * low;
        }
        mains[kChannelLfe] = lfeGain_.next() * lfe;

        for (std::size_t channel = 0; channel < kOutputs; ++channel) {
            out6[channel][i] = static_cast<float>(mains[channel]);
        }
    }

    energyL_ = flushDenormal(energyL_);
    energyR_ = flushDenormal(energyR_);
    energyLR_ = flushDenormal(energyLR_);
    surroundLowpass_.flushDenormals();
    for (LinkwitzRiley4& crossover : crossover_) {
        crossover.flushDenormals();
    }
}

}
