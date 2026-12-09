#include "sixfold/meter.hpp"

#include <algorithm>
#include <cmath>

namespace sixfold {

Meter::Meter(std::size_t channels) : channels_(std::clamp<std::size_t>(channels, 1, kMaxChannels)) {
    snapshots_[0].channels = channels_;
    snapshots_[1].channels = channels_;
}

void Meter::process(const float* const* channels, std::size_t frames) {
    const std::uint64_t requested = requested_.load(std::memory_order_acquire);
    if (requested != served_ && publish()) {
        served_ = requested;
    }
    for (std::size_t c = 0; c < channels_; ++c) {
        const float* samples = channels[c];
        float peak = peak_[c];
        double sum = sumOfSquares_[c];
        for (std::size_t i = 0; i < frames; ++i) {
            const float x = samples[i];
            peak = std::max(peak, std::fabs(x));
            sum += static_cast<double>(x) * static_cast<double>(x);
        }
        peak_[c] = peak;
        sumOfSquares_[c] = sum;
    }
    count_ += frames;
}

bool Meter::publish() {
    const int target = 1 - published_.load(std::memory_order_relaxed);
    if (reading_.load() == target) {
        return false;
    }
    MeterSnapshot& snapshot = snapshots_[target];
    snapshot.channels = channels_;
    snapshot.frames = count_;
    snapshot.window = ++windows_;
    for (std::size_t c = 0; c < channels_; ++c) {
        snapshot.peak[c] = peak_[c];
        const double rms = count_ == 0 ? 0.0 : std::sqrt(sumOfSquares_[c] / static_cast<double>(count_));
        snapshot.rms[c] = static_cast<float>(rms);
        peak_[c] = 0.0f;
        sumOfSquares_[c] = 0.0;
    }
    count_ = 0;
    published_.store(target);
    return true;
}

void Meter::requestWindow() {
    requested_.fetch_add(1, std::memory_order_acq_rel);
}

MeterSnapshot Meter::latest() {
    int index = published_.load();
    for (;;) {
        reading_.store(index);
        const int confirmed = published_.load();
        if (confirmed == index) {
            break;
        }
        index = confirmed;
    }
    const MeterSnapshot copy = snapshots_[index];
    reading_.store(-1, std::memory_order_release);
    return copy;
}

}
