#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sixfold {

// Linked lookahead peak limiter: y[n] = g[n] * x[n - L] with one gain for all channels and |y| <= ceiling.
// Each sample above the ceiling enters the lookahead window L frames before it is output; the gain falls with
// the slope that reaches the required gain exactly when that sample is output, holds while samples above the
// ceiling remain in the window, then releases exponentially and snaps to exactly 1 once 1 - g < 1e-6. While
// the gain is 1 the output is the bitwise delayed input.
// Threads: prepare and reset on the control thread, process on the audio thread (no allocation, lock or log).
class PeakLimiter {
public:
    static constexpr std::size_t kMaxChannels = 8;
    static constexpr float kCeiling = 0.98855f;
    static constexpr double kLookaheadSec = 0.0015;
    static constexpr double kReleaseSec = 0.100;
    static constexpr double kSnapThreshold = 1e-6;

    void prepare(double sampleRate, std::size_t maxBlockFrames, std::size_t channels);
    void reset();

    void process(float* const* channels, std::size_t frames);

    std::size_t lookaheadFrames() const { return lookahead_; }
    std::size_t channels() const { return channels_; }
    // Gain applied to the last output frame.
    double gain() const { return gain_; }
    // Gain transitions from exactly 1 to below 1 since prepare or reset.
    std::uint64_t engagements() const { return engagements_; }
    // Largest reduction since prepare or reset in dB, >= 0.
    double maxReductionDb() const;

private:
    double nextGain() const;

    std::size_t channels_ = 0;
    std::size_t lookahead_ = 0;
    std::size_t window_ = 1;
    double releaseCoefficient_ = 0.0;

    std::vector<float> delay_;
    std::vector<double> required_;
    std::size_t position_ = 0;
    std::size_t oversInWindow_ = 0;

    double gain_ = 1.0;
    double minGain_ = 1.0;
    std::uint64_t engagements_ = 0;
};

}
