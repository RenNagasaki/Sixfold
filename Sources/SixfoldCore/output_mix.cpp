#include "sixfold/output_mix.hpp"

#include <algorithm>
#include <cassert>
#include <cstring>

namespace sixfold {

static_assert(ChannelCalibration::kChannels == OutputMix::kChannels);

void OutputMix::prepare(double outputRate, std::size_t maxBlockFrames) {
    assert(outputRate > 0.0 && maxBlockFrames > 0);
    rate_ = outputRate;
    maxBlock_ = maxBlockFrames;
    sum_.assign(kChannels * maxBlock_, 0.0f);
    for (std::size_t c = 0; c < kChannels; ++c) {
        channels_[c] = sum_.data() + c * maxBlock_;
    }
    tone_.prepare(outputRate);
    calibration_.prepare(outputRate, maxBlock_);
    limiter_.prepare(outputRate, maxBlock_, kChannels);
    lookahead_ = limiter_.lookaheadFrames();
    toneChannel_.store(TestTone::kOff, std::memory_order_relaxed);
    toneFadeOut_.store(false, std::memory_order_relaxed);
    toneVersion_.store(0, std::memory_order_relaxed);
    silentVersion_.store(0, std::memory_order_relaxed);
    engagements_.store(0, std::memory_order_relaxed);
    maxReductionDb_.store(0.0, std::memory_order_relaxed);
    rendered_.store(0, std::memory_order_release);
}

void OutputMix::begin(std::size_t frames) {
    assert(frames <= maxBlock_);
    for (std::size_t c = 0; c < kChannels; ++c) {
        std::fill(channels_[c], channels_[c] + frames, 0.0f);
    }
}

void OutputMix::add(const float* const* out6, std::size_t frames) {
    assert(frames <= maxBlock_);
    for (std::size_t c = 0; c < kChannels; ++c) {
        float* const sum = channels_[c];
        const float* const in = out6[c];
        for (std::size_t i = 0; i < frames; ++i) {
            sum[i] += in[i];
        }
    }
}

void OutputMix::finish(float* const* out6, std::size_t frames) {
    assert(frames <= maxBlock_);
    const std::uint64_t version = toneVersion_.load(std::memory_order_acquire);
    const bool fadeOut = toneFadeOut_.load(std::memory_order_relaxed);
    tone_.setChannel(fadeOut ? TestTone::kOff : toneChannel_.load(std::memory_order_relaxed));
    if (tone_.channel() != TestTone::kOff || tone_.soundingChannel() != TestTone::kOff) {
        tone_.process(channels_, frames);
    }
    if (tone_.channel() == TestTone::kOff && tone_.soundingChannel() == TestTone::kOff) {
        silentVersion_.store(version, std::memory_order_release);
    }

    calibration_.process(channels_, frames);
    limiter_.process(channels_, frames);
    meter_.process(channels_, frames);
    for (std::size_t c = 0; c < kChannels; ++c) {
        std::memcpy(out6[c], channels_[c], frames * sizeof(float));
    }

    engagements_.store(limiter_.engagements(), std::memory_order_relaxed);
    maxReductionDb_.store(limiter_.maxReductionDb(), std::memory_order_relaxed);
    rendered_.fetch_add(frames, std::memory_order_release);
}

void OutputMix::setTestTone(int channel) {
    toneChannel_.store(channel, std::memory_order_relaxed);
    toneFadeOut_.store(false, std::memory_order_relaxed);
    toneVersion_.fetch_add(1, std::memory_order_release);
}

void OutputMix::requestToneFadeOut() {
    toneFadeOut_.store(true, std::memory_order_relaxed);
    toneVersion_.fetch_add(1, std::memory_order_release);
}

void OutputMix::setCalibration(const float trimDb[kChannels], const float delayMs[kChannels]) {
    calibration_.set(trimDb, delayMs);
}

bool OutputMix::isToneSilent() const {
    return silentVersion_.load(std::memory_order_acquire) == toneVersion_.load(std::memory_order_acquire);
}

void OutputMix::readMeter(MeterSnapshot& output) {
    output = meter_.latest();
    meter_.requestWindow();
}

double OutputMix::lookaheadMs() const {
    return 1000.0 * static_cast<double>(lookahead_) / rate_;
}

}
