#include "sixfold/resampler.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>

namespace sixfold {

namespace {

double besselI0(double x) {
    double sum = 1.0;
    double term = 1.0;
    const double halfSquared = 0.25 * x * x;
    for (int k = 1; k < 64; ++k) {
        term *= halfSquared / (static_cast<double>(k) * static_cast<double>(k));
        sum += term;
        if (term < sum * 1e-17) {
            break;
        }
    }
    return sum;
}

}

Resampler::Resampler(std::size_t channels) : channels_(channels) {
    assert(channels >= 1 && channels <= kMaxChannels);
    const std::size_t entries = static_cast<std::size_t>(kZeroCrossings) * kPhases;
    table_.assign(entries + 2, 0.0f);
    const double pi = 3.14159265358979323846;
    const double norm = 1.0 / besselI0(kKaiserBeta);
    for (std::size_t i = 0; i <= entries; ++i) {
        const double u = static_cast<double>(i) / kPhases;
        const double sinc = i == 0 ? 1.0 : std::sin(pi * u) / (pi * u);
        const double x = u / kZeroCrossings;
        const double window = besselI0(kKaiserBeta * std::sqrt(std::max(0.0, 1.0 - x * x))) * norm;
        table_[i] = static_cast<float>(sinc * window);
    }
    table_[entries] = 0.0f;
}

std::int64_t Resampler::toFixed(double ratio) {
    return static_cast<std::int64_t>(std::llround(ratio * static_cast<double>(kOne)));
}

double Resampler::cutoff(double ratio) {
    return kPassbandFraction * std::min(1.0, 1.0 / ratio);
}

std::int64_t Resampler::halfWidthFor(double ratio) const {
    return static_cast<std::int64_t>(std::ceil(kZeroCrossings / cutoff(ratio)));
}

std::size_t Resampler::tapCount(double ratio) const {
    return static_cast<std::size_t>(2 * halfWidthFor(ratio));
}

void Resampler::prepare(std::size_t maxOutputFrames, double maxRatio) {
    assert(maxRatio >= kMinRatio && maxRatio <= kMaxRatio);
    maxRatio_ = maxRatio;
    maxOutputFrames_ = maxOutputFrames;
    halfWidth_ = halfWidthFor(maxRatio);
    historyFrames_ = static_cast<std::size_t>(2 * halfWidth_ + 2);
    maxInputFrames_ = static_cast<std::size_t>(std::ceil(static_cast<double>(maxOutputFrames) * maxRatio)) + 2;
    work_.assign(channels_ * (historyFrames_ + maxInputFrames_), 0.0f);
    kernel_.assign(static_cast<std::size_t>(2 * halfWidth_), 0.0f);
    reset();
}

void Resampler::reset() {
    std::fill(work_.begin(), work_.end(), 0.0f);
    position_ = -halfWidth_ * kOne;
}

std::size_t Resampler::inputFramesRequired(std::size_t outputFrames, double ratio) const {
    if (outputFrames == 0) {
        return 0;
    }
    const std::int64_t last = position_ + static_cast<std::int64_t>(outputFrames - 1) * toFixed(ratio);
    const std::int64_t needed = (last >> kFractionBits) + halfWidth_ + 1;
    return needed > 0 ? static_cast<std::size_t>(needed) : 0;
}

std::size_t Resampler::maxOutputFrames(std::size_t availableInputFrames, double ratio) const {
    const std::size_t maxAvailable = std::size_t{1} << 30;
    const std::int64_t available = static_cast<std::int64_t>(std::min(availableInputFrames, maxAvailable));
    const std::int64_t bound = ((available - halfWidth_) << kFractionBits) - 1;
    if (position_ > bound) {
        return 0;
    }
    return static_cast<std::size_t>((bound - position_) / toFixed(ratio)) + 1;
}

void Resampler::process(const float* const* in, std::size_t inFrames, float* const* out, std::size_t outFrames,
                        double ratio) {
    assert(ratio >= kMinRatio && ratio <= maxRatio_);
    assert(outFrames <= maxOutputFrames_);
    assert(inFrames == inputFramesRequired(outFrames, ratio));
    assert(inFrames <= maxInputFrames_);

    const std::size_t stride = historyFrames_ + maxInputFrames_;
    for (std::size_t c = 0; c < channels_; ++c) {
        std::memcpy(work_.data() + c * stride + historyFrames_, in[c], inFrames * sizeof(float));
    }

    const std::int64_t step = toFixed(ratio);
    const std::int64_t width = halfWidthFor(ratio);
    const std::size_t taps = static_cast<std::size_t>(2 * width);
    const double tableScale = cutoff(ratio) * kPhases;
    const double tableLimit = static_cast<double>(kZeroCrossings) * kPhases;
    const double fractionScale = 1.0 / static_cast<double>(kOne);

    for (std::size_t n = 0; n < outFrames; ++n) {
        const std::int64_t position = position_ + static_cast<std::int64_t>(n) * step;
        const std::int64_t base = position >> kFractionBits;
        const double fraction = static_cast<double>(position & (kOne - 1)) * fractionScale;
        double sum = 0.0;
        for (std::size_t k = 0; k < taps; ++k) {
            const double distance =
                std::fabs(fraction + static_cast<double>(width - 1 - static_cast<std::int64_t>(k))) * tableScale;
            double h = 0.0;
            if (distance < tableLimit) {
                const std::size_t index = static_cast<std::size_t>(distance);
                const double weight = distance - static_cast<double>(index);
                h = table_[index] + weight * (table_[index + 1] - table_[index]);
            }
            kernel_[k] = static_cast<float>(h);
            sum += h;
        }
        const float gain = static_cast<float>(1.0 / sum);
        const std::size_t first =
            static_cast<std::size_t>(static_cast<std::int64_t>(historyFrames_) + base - width + 1);
        for (std::size_t c = 0; c < channels_; ++c) {
            const float* source = work_.data() + c * stride + first;
            float acc = 0.0f;
            for (std::size_t k = 0; k < taps; ++k) {
                acc += source[k] * kernel_[k];
            }
            out[c][n] = acc * gain;
        }
    }

    position_ += static_cast<std::int64_t>(outFrames) * step - static_cast<std::int64_t>(inFrames) * kOne;
    for (std::size_t c = 0; c < channels_; ++c) {
        float* channel = work_.data() + c * stride;
        std::memmove(channel, channel + inFrames, historyFrames_ * sizeof(float));
    }
}

}
