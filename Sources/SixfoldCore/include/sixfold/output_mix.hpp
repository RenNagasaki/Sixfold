#pragma once

#include "sixfold/channel_calibration.hpp"
#include "sixfold/meter.hpp"
#include "sixfold/peak_limiter.hpp"
#include "sixfold/test_tone.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sixfold {

// The bus of one output device: unity sum of the routes' 6-channel blocks, test tone (replaces the summed
// program), speaker calibration (trim and delay per channel), linked peak limiter, post-limiter output meter.
// Threads: prepare on the control thread before the object is linked; begin/add/finish on the output audio
// thread (no allocation, lock, log or OS call); the control setters and readers on one control thread.
class OutputMix {
public:
    static constexpr std::size_t kChannels = TestTone::kChannels;

    OutputMix() = default;
    OutputMix(const OutputMix&) = delete;
    OutputMix& operator=(const OutputMix&) = delete;

    // Resets tone, limiter and counters; the meter keeps its window and the calibration its values, applied without
    // ramp by the first finish (a restart builds a new object).
    void prepare(double outputRate, std::size_t maxBlockFrames);
    double outputRate() const { return rate_; }
    std::size_t maxBlockFrames() const { return maxBlock_; }

    // Output audio thread, frames <= maxBlockFrames. One cycle: begin, add per route, finish.
    void begin(std::size_t frames);
    void add(const float* const* out6, std::size_t frames);
    void finish(float* const* out6, std::size_t frames);

    // Control thread. setTestTone also cancels a tone fade-out request.
    void setTestTone(int channel);
    int testTone() const { return toneChannel_.load(std::memory_order_relaxed); }
    void requestToneFadeOut();
    // Clamped to the ChannelCalibration ranges; applies live (gain smoothing, delay crossfade).
    void setCalibration(const float trimDb[kChannels], const float delayMs[kChannels]);
    // Largest calibration delay still in use in frames, as of the last finish.
    std::size_t maxCalibrationDelayFrames() const { return calibration_.maxDelayFrames(); }
    // True once a finish after the last tone change rendered no tone and none is requested.
    bool isToneSilent() const;
    // Exactly one reader thread. Returns the window that ended at the previous call (one read behind).
    void readMeter(MeterSnapshot& output);
    std::uint64_t limiterEngagements() const { return engagements_.load(std::memory_order_relaxed); }
    double limiterMaxReductionDb() const { return maxReductionDb_.load(std::memory_order_relaxed); }
    std::size_t lookaheadFrames() const { return lookahead_; }
    double lookaheadMs() const;
    // Frames finished since prepare.
    std::uint64_t renderedFrames() const { return rendered_.load(std::memory_order_acquire); }

private:
    double rate_ = 48000.0;
    std::size_t maxBlock_ = 0;
    std::size_t lookahead_ = 0;
    std::vector<float> sum_;
    float* channels_[kChannels] = {};

    TestTone tone_;
    ChannelCalibration calibration_;
    PeakLimiter limiter_;
    Meter meter_{kChannels};

    // Control -> output thread; the version is incremented after the channel and fade-out are stored.
    std::atomic<int> toneChannel_{TestTone::kOff};
    std::atomic<bool> toneFadeOut_{false};
    std::atomic<std::uint64_t> toneVersion_{0};

    // Output thread -> control thread.
    std::atomic<std::uint64_t> silentVersion_{0};
    std::atomic<std::uint64_t> engagements_{0};
    std::atomic<double> maxReductionDb_{0.0};
    std::atomic<std::uint64_t> rendered_{0};
};

}
