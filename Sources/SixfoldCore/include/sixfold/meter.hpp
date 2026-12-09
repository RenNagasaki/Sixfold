#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace sixfold {

struct MeterSnapshot {
    static constexpr std::size_t kMaxChannels = 8;

    std::size_t channels = 0;
    std::uint64_t frames = 0;
    std::uint64_t window = 0;
    float peak[kMaxChannels] = {};
    float rms[kMaxChannels] = {};
};

// Peak/RMS meter, 1..8 channels. Audio thread: process(); exactly one UI thread: requestWindow()/latest().
// The UI marks the snapshot it copies; a publish that would overwrite it waits for the next block.
class Meter {
public:
    static constexpr std::size_t kMaxChannels = MeterSnapshot::kMaxChannels;

    explicit Meter(std::size_t channels = 2);

    std::size_t channels() const { return channels_; }

    // Audio thread.
    void process(const float* const* channels, std::size_t frames);

    // UI thread.
    void requestWindow();
    MeterSnapshot latest();

private:
    bool publish();

    std::size_t channels_;
    float peak_[kMaxChannels] = {};
    double sumOfSquares_[kMaxChannels] = {};
    std::uint64_t count_ = 0;

    MeterSnapshot snapshots_[2];
    std::atomic<int> published_{0};
    std::atomic<int> reading_{-1};
    std::atomic<std::uint64_t> requested_{0};
    std::uint64_t served_ = 0;
    std::uint64_t windows_ = 0;
};

}
