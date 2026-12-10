#include "sixfold/peak_limiter.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace sixfold {

void PeakLimiter::prepare(double sampleRate, std::size_t maxBlockFrames, std::size_t channels) {
    assert(sampleRate > 0.0);
    assert(channels >= 1 && channels <= kMaxChannels);
    (void)maxBlockFrames;
    channels_ = channels;
    lookahead_ = std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(kLookaheadSec * sampleRate)));
    window_ = lookahead_ + 1;
    releaseCoefficient_ = 1.0 - std::exp(-1.0 / (kReleaseSec * sampleRate));
    delay_.assign(window_ * channels_, 0.0f);
    required_.assign(window_, 1.0);
    reset();
}

void PeakLimiter::reset() {
    std::fill(delay_.begin(), delay_.end(), 0.0f);
    std::fill(required_.begin(), required_.end(), 1.0);
    position_ = 0;
    oversInWindow_ = 0;
    gain_ = 1.0;
    minGain_ = 1.0;
    engagements_ = 0;
}

double PeakLimiter::maxReductionDb() const {
    return minGain_ >= 1.0 ? 0.0 : -20.0 * std::log10(minGain_);
}

double PeakLimiter::nextGain() const {
    if (oversInWindow_ == 0) {
        if (gain_ >= 1.0) {
            return 1.0;
        }
        const double released = gain_ + (1.0 - gain_) * releaseCoefficient_;
        return 1.0 - released < kSnapThreshold ? 1.0 : released;
    }
    // Falling by (g - r) / (d + 1) reaches r exactly when a sample d frames away is output; the slope a pending
    // sample needs never grows, so no step exceeds (1 - g_min) / (L + 1).
    double slope = 0.0;
    double lowest = 1.0;
    const std::size_t oldest = position_ + 1 == window_ ? 0 : position_ + 1;
    std::size_t index = oldest;
    for (std::size_t d = 0; d < window_; ++d) {
        const double required = required_[index];
        if (required < 1.0) {
            lowest = std::min(lowest, required);
            slope = std::max(slope, (gain_ - required) / static_cast<double>(d + 1));
        }
        index = index + 1 == window_ ? 0 : index + 1;
    }
    const double next = slope > 0.0 ? gain_ - slope : std::min(gain_ + (1.0 - gain_) * releaseCoefficient_, lowest);
    return std::min(next, required_[oldest]);
}

void PeakLimiter::process(float* const* channels, std::size_t frames) {
    for (std::size_t i = 0; i < frames; ++i) {
        float peak = 0.0f;
        for (std::size_t c = 0; c < channels_; ++c) {
            peak = std::max(peak, std::fabs(channels[c][i]));
        }
        const double required = peak > kCeiling ? static_cast<double>(kCeiling) / static_cast<double>(peak) : 1.0;
        if (required_[position_] < 1.0) {
            --oversInWindow_;
        }
        if (required < 1.0) {
            ++oversInWindow_;
        }
        required_[position_] = required;
        float* const newest = delay_.data() + position_ * channels_;
        for (std::size_t c = 0; c < channels_; ++c) {
            newest[c] = channels[c][i];
        }

        const double next = nextGain();
        if (gain_ == 1.0 && next < 1.0) {
            ++engagements_;
        }
        gain_ = next;
        minGain_ = std::min(minGain_, gain_);

        position_ = position_ + 1 == window_ ? 0 : position_ + 1;
        const float* const oldest = delay_.data() + position_ * channels_;
        if (gain_ == 1.0) {
            for (std::size_t c = 0; c < channels_; ++c) {
                channels[c][i] = oldest[c];
            }
        } else {
            // The clamp only removes a rounding ulp of g * x above the ceiling.
            const float g = static_cast<float>(gain_);
            for (std::size_t c = 0; c < channels_; ++c) {
                channels[c][i] = std::clamp(g * oldest[c], -kCeiling, kCeiling);
            }
        }
    }
}

}
