#include "sixfold/channel_calibration.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>

namespace sixfold {

namespace {

constexpr double kPi = 3.14159265358979323846;

float clampFinite(float value, float low, float high) {
    if (!std::isfinite(value)) {
        return 0.0f;
    }
    return std::clamp(value, low, high);
}

double gainOf(float trimDb) {
    return std::pow(10.0, static_cast<double>(trimDb) / 20.0);
}

}

void ChannelCalibration::prepare(double rate, std::size_t maxBlockFrames) {
    assert(rate > 0.0 && maxBlockFrames > 0);
    rate_ = rate;
    maxBlock_ = maxBlockFrames;
    maxDelay_ = static_cast<std::size_t>(std::ceil(static_cast<double>(kMaxDelayMs) * rate / 1000.0));
    capacity_ = maxDelay_ + maxBlock_;
    crossfadeFrames_ = static_cast<std::size_t>(std::lround(kDelayCrossfadeMs * rate / 1000.0));
    lines_.assign(kChannels * capacity_, 0.0f);
    writePos_ = 0;
    for (Channel& channel : channels_) {
        channel = Channel{};
        channel.gain.prepare(rate);
        channel.gain.setImmediate(1.0);
    }
    applyImmediately_ = true;
    for (std::atomic<std::size_t>& reported : reportedDelay_) {
        reported.store(0, std::memory_order_relaxed);
    }
    reportedMax_.store(0, std::memory_order_relaxed);
}

void ChannelCalibration::setChannel(std::size_t channel, float trimDb, float delayMs) {
    assert(channel < kChannels);
    trimDb_[channel].store(clampFinite(trimDb, kMinTrimDb, kMaxTrimDb), std::memory_order_relaxed);
    delayMs_[channel].store(clampFinite(delayMs, 0.0f, kMaxDelayMs), std::memory_order_relaxed);
    version_.fetch_add(1, std::memory_order_release);
}

void ChannelCalibration::set(const float trimDb[kChannels], const float delayMs[kChannels]) {
    for (std::size_t c = 0; c < kChannels; ++c) {
        trimDb_[c].store(clampFinite(trimDb[c], kMinTrimDb, kMaxTrimDb), std::memory_order_relaxed);
        delayMs_[c].store(clampFinite(delayMs[c], 0.0f, kMaxDelayMs), std::memory_order_relaxed);
    }
    version_.fetch_add(1, std::memory_order_release);
}

std::size_t ChannelCalibration::delayFrames(std::size_t channel) const {
    assert(channel < kChannels);
    return reportedDelay_[channel].load(std::memory_order_relaxed);
}

std::size_t ChannelCalibration::toFrames(float delayMs) const {
    const long frames = std::lround(static_cast<double>(delayMs) * rate_ / 1000.0);
    return std::min(static_cast<std::size_t>(std::max(frames, 0L)), maxDelay_);
}

void ChannelCalibration::startCrossfade(Channel& channel, std::size_t tap) {
    if (crossfadeFrames_ == 0) {
        channel.target = tap;
        return;
    }
    channel.source = channel.target;
    channel.target = tap;
    channel.position = 0;
    channel.crossfading = true;
}

void ChannelCalibration::applyControl() {
    const std::uint64_t version = version_.load(std::memory_order_acquire);
    if (!applyImmediately_ && version == seenVersion_) {
        return;
    }
    seenVersion_ = version;
    for (std::size_t c = 0; c < kChannels; ++c) {
        Channel& channel = channels_[c];
        const double gain = gainOf(trimDb_[c].load(std::memory_order_relaxed));
        const std::size_t tap = toFrames(delayMs_[c].load(std::memory_order_relaxed));
        if (applyImmediately_) {
            channel.gain.setImmediate(gain);
            channel.target = tap;
            channel.crossfading = false;
            channel.hasPending = false;
            continue;
        }
        channel.gain.setTarget(gain);
        if (channel.crossfading) {
            channel.hasPending = tap != channel.target;
            channel.pending = tap;
        } else if (tap != channel.target) {
            startCrossfade(channel, tap);
        }
    }
    applyImmediately_ = false;
}

void ChannelCalibration::processChannel(Channel& channel, float* line, float* data, std::size_t frames) {
    std::size_t write = writePos_;
    const bool identity = !channel.crossfading && channel.target == 0 && !channel.gain.isSmoothing() &&
                          channel.gain.current() == 1.0;
    if (identity) {
        const std::size_t first = std::min(frames, capacity_ - write);
        std::memcpy(line + write, data, first * sizeof(float));
        std::memcpy(line, data + first, (frames - first) * sizeof(float));
        return;
    }
    for (std::size_t i = 0; i < frames; ++i) {
        line[write] = data[i];
        double value;
        if (channel.crossfading) {
            const double f =
                0.5 - 0.5 * std::cos(kPi * static_cast<double>(channel.position) /
                                     static_cast<double>(crossfadeFrames_));
            value = static_cast<double>(line[tapIndex(write, channel.source)]) * (1.0 - f) +
                    static_cast<double>(line[tapIndex(write, channel.target)]) * f;
            if (++channel.position == crossfadeFrames_) {
                channel.crossfading = false;
                if (channel.hasPending) {
                    channel.hasPending = false;
                    startCrossfade(channel, channel.pending);
                }
            }
        } else {
            value = line[tapIndex(write, channel.target)];
        }
        data[i] = static_cast<float>(value * channel.gain.next());
        write = write + 1 == capacity_ ? 0 : write + 1;
    }
}

void ChannelCalibration::process(float* const* channels, std::size_t frames) {
    assert(frames <= maxBlock_);
    applyControl();
    std::size_t largest = 0;
    for (std::size_t c = 0; c < kChannels; ++c) {
        Channel& channel = channels_[c];
        processChannel(channel, lines_.data() + c * capacity_, channels[c], frames);
        std::size_t reach = channel.target;
        if (channel.crossfading) {
            reach = std::max(reach, channel.source);
        }
        if (channel.hasPending) {
            reach = std::max(reach, channel.pending);
        }
        largest = std::max(largest, reach);
        reportedDelay_[c].store(channel.target, std::memory_order_relaxed);
    }
    reportedMax_.store(largest, std::memory_order_relaxed);
    writePos_ = (writePos_ + frames) % capacity_;
}

}
