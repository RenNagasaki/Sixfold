#include "sixfold/test_tone.hpp"

#include <algorithm>
#include <cmath>

namespace sixfold {

namespace {

constexpr double kTwoPi = 6.28318530717958647692;
constexpr double kSqrt2 = 1.41421356237309504880;

}

void TestTone::prepare(double sampleRate) {
    sampleRate_ = sampleRate;
    fade_.setLength(static_cast<std::size_t>(std::lround(kFadeSeconds * sampleRate)));
    reset();
}

void TestTone::reset() {
    requested_ = kOff;
    active_ = kOff;
    phase_ = 0.0;
    fade_.setSilent();
}

void TestTone::setChannel(int channel) {
    requested_ = (channel >= 0 && channel < kChannels) ? channel : kOff;
}

void TestTone::startChannel(int channel) {
    active_ = channel;
    phase_ = 0.0;
    const double hz = channel == kLfeChannel ? kLfeToneHz : kToneHz;
    increment_ = kTwoPi * hz / sampleRate_;
    if (channel != kOff) {
        fade_.fadeIn();
    }
}

void TestTone::process(float* const* out6, std::size_t frames) {
    for (int c = 0; c < kChannels; ++c) {
        std::fill(out6[c], out6[c] + frames, 0.0f);
    }
    const double amplitude = kRms * kSqrt2;
    for (std::size_t i = 0; i < frames; ++i) {
        if (active_ != requested_) {
            if (fade_.isSilent()) {
                startChannel(requested_);
            } else if (fade_.state() != Fade::State::FadingOut) {
                fade_.fadeOut();
            }
        } else if (fade_.state() == Fade::State::FadingOut) {
            fade_.fadeIn();
        }
        if (active_ == kOff) {
            continue;
        }
        const float gain = fade_.nextGain();
        out6[active_][i] = gain * static_cast<float>(amplitude * std::sin(phase_));
        phase_ += increment_;
        if (phase_ >= kTwoPi) {
            phase_ -= kTwoPi;
        }
    }
}

}
