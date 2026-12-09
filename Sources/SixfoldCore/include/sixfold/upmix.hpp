#pragma once

#include "sixfold/biquad.hpp"
#include "sixfold/crossover.hpp"
#include "sixfold/smoothed_value.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sixfold {

enum UpmixChannel : int { kChannelL = 0, kChannelR, kChannelC, kChannelLfe, kChannelLs, kChannelRs };

struct UpmixParams {
    float intensity = 1.0f;
    std::uint32_t smallMask = 0;
    float crossoverHz = 80.0f;
    float lfeGainDb = 0.0f;
};

class SchroederAllpass {
public:
    void prepare(std::size_t delayFrames, float coefficient);
    void reset();

    float tick(float x) {
        const float delayed = buffer_[position_];
        const float v = flushDenormal(x + coefficient_ * delayed);
        buffer_[position_] = v;
        if (++position_ == buffer_.size()) {
            position_ = 0;
        }
        return delayed - coefficient_ * v;
    }

private:
    std::vector<float> buffer_ = std::vector<float>(1, 0.0f);
    std::size_t position_ = 0;
    float coefficient_ = 0.0f;
};

// Video-mode upmix stereo -> L R C LFE Ls Rs. Mains have no latency; surrounds are delayed by 12 ms.
// process() may run in place with l == out6[0] and r == out6[1].
class Upmix {
public:
    static constexpr std::size_t kOutputs = 6;
    static constexpr std::size_t kAllpassStages = 3;
    static constexpr double kSurroundDelaySeconds = 0.012;
    static constexpr double kSurroundLowpassHz = 7000.0;
    static constexpr double kCorrelationSeconds = 0.030;
    static constexpr double kEnergyFloor = 1e-12;
    static constexpr double kSurroundGain = 0.70710678118654752440;
    static constexpr float kAllpassCoefficient = 0.5f;
    static constexpr std::array<double, kAllpassStages> kAllpassDelaysLeftMs = {1.3, 2.9, 4.7};
    static constexpr std::array<double, kAllpassStages> kAllpassDelaysRightMs = {1.9, 3.7, 5.3};

    static UpmixParams clamped(const UpmixParams& params);

    void prepare(double sampleRate, std::size_t maxFrames);
    void setParams(const UpmixParams& params);
    const UpmixParams& params() const { return params_; }
    std::size_t maxFrames() const { return maxFrames_; }
    std::size_t surroundDelayFrames() const { return surroundDelay_.size(); }
    void reset();
    void process(const float* l, const float* r, float* const* out6, std::size_t frames);

private:
    static constexpr std::array<int, 5> kMains = {kChannelL, kChannelR, kChannelC, kChannelLs, kChannelRs};

    void jumpToTargets();
    float delaySurround(float s);

    double sampleRate_ = 48000.0;
    std::size_t maxFrames_ = 0;
    UpmixParams params_;

    SmoothedValue intensity_;
    SmoothedValue crossoverHz_;
    SmoothedValue lfeGain_;
    std::array<SmoothedValue, kOutputs> smallWeight_;

    double energyCoefficient_ = 1.0;
    double energyL_ = 0.0;
    double energyR_ = 0.0;
    double energyLR_ = 0.0;

    std::vector<float> surroundDelay_;
    std::size_t surroundDelayPosition_ = 0;
    Biquad surroundLowpass_;
    std::array<SchroederAllpass, kAllpassStages> allpassLeft_;
    std::array<SchroederAllpass, kAllpassStages> allpassRight_;
    std::array<LinkwitzRiley4, kOutputs> crossover_;
};

}
