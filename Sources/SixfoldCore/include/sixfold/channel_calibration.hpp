#pragma once

#include "sixfold/smoothed_value.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sixfold {

// Speaker calibration of an output bus: per channel a level trim (smoothed gain) and a delay. A delay change
// crossfades from the source tap to the new target tap over 20 ms (raised cosine); a change arriving during a
// crossfade becomes the pending tap and starts the next crossfade when the running one ends (latest wins).
// Threads: prepare on the control thread before the object is linked; process on the audio thread (no allocation,
// lock, log or OS call); set/setChannel and the readers on one control thread.
class ChannelCalibration {
public:
    static constexpr std::size_t kChannels = 6;
    static constexpr float kMinTrimDb = -12.0f;
    static constexpr float kMaxTrimDb = 12.0f;
    static constexpr float kMaxDelayMs = 30.0f;
    static constexpr double kDelayCrossfadeMs = 20.0;

    ChannelCalibration() = default;
    ChannelCalibration(const ChannelCalibration&) = delete;
    ChannelCalibration& operator=(const ChannelCalibration&) = delete;

    // Allocates and zeroes the delay lines. The stored values are kept; the next process applies them without
    // gain ramp or crossfade.
    void prepare(double rate, std::size_t maxBlockFrames);

    // Control thread. Values are clamped to the ranges above; a non-finite value counts as 0.
    void setChannel(std::size_t channel, float trimDb, float delayMs);
    void set(const float trimDb[kChannels], const float delayMs[kChannels]);

    // Audio thread, in place, frames <= maxBlockFrames.
    void process(float* const* channels, std::size_t frames);

    // As of the last process (0 after prepare). Target tap of the channel in frames.
    std::size_t delayFrames(std::size_t channel) const;
    // Largest tap still read or about to be read: target, source of a running crossfade, pending tap.
    std::size_t maxDelayFrames() const { return reportedMax_.load(std::memory_order_relaxed); }

    std::size_t crossfadeFrames() const { return crossfadeFrames_; }
    std::size_t capacityFrames() const { return capacity_; }

private:
    struct Channel {
        SmoothedValue gain;
        std::size_t target = 0;
        std::size_t source = 0;
        std::size_t pending = 0;
        std::size_t position = 0;
        bool crossfading = false;
        bool hasPending = false;
    };

    void applyControl();
    void startCrossfade(Channel& channel, std::size_t tap);
    void processChannel(Channel& channel, float* line, float* data, std::size_t frames);
    std::size_t toFrames(float delayMs) const;
    std::size_t tapIndex(std::size_t write, std::size_t tap) const {
        return write >= tap ? write - tap : write + capacity_ - tap;
    }

    double rate_ = 48000.0;
    std::size_t maxBlock_ = 0;
    std::size_t maxDelay_ = 0;
    std::size_t capacity_ = 0;
    std::size_t crossfadeFrames_ = 0;
    std::size_t writePos_ = 0;
    std::vector<float> lines_;
    Channel channels_[kChannels];
    bool applyImmediately_ = true;
    std::uint64_t seenVersion_ = 0;

    // Control -> audio thread; the version is incremented after the values are stored.
    std::atomic<float> trimDb_[kChannels] = {};
    std::atomic<float> delayMs_[kChannels] = {};
    std::atomic<std::uint64_t> version_{0};

    // Audio -> control thread.
    std::atomic<std::size_t> reportedDelay_[kChannels] = {};
    std::atomic<std::size_t> reportedMax_{0};
};

}
