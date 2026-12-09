#include "sixfold/fade.hpp"

#include <algorithm>
#include <cmath>

namespace sixfold {

namespace {

constexpr double kPi = 3.14159265358979323846;

float curve(double phase) {
    return static_cast<float>(0.5 - 0.5 * std::cos(kPi * phase));
}

}

void Fade::fadeIn(std::size_t frames) {
    if (state_ == State::On) {
        return;
    }
    if (frames == 0) {
        setOn();
        return;
    }
    step_ = (1.0 - phase_) / static_cast<double>(frames);
    state_ = State::FadingIn;
}

void Fade::fadeOut(std::size_t frames) {
    if (state_ == State::Silent) {
        return;
    }
    if (frames == 0) {
        setSilent();
        return;
    }
    step_ = phase_ / static_cast<double>(frames);
    state_ = State::FadingOut;
}

void Fade::setOn() {
    state_ = State::On;
    phase_ = 1.0;
}

void Fade::setSilent() {
    state_ = State::Silent;
    phase_ = 0.0;
}

float Fade::gain() const {
    switch (state_) {
    case State::Silent:
        return 0.0f;
    case State::On:
        return 1.0f;
    default:
        return curve(phase_);
    }
}

float Fade::nextGain() {
    switch (state_) {
    case State::Silent:
        return 0.0f;
    case State::On:
        return 1.0f;
    case State::FadingIn:
        phase_ += step_;
        if (phase_ >= 1.0 - 1e-12) {
            setOn();
            return 1.0f;
        }
        return curve(phase_);
    case State::FadingOut:
        phase_ -= step_;
        if (phase_ <= 1e-12) {
            setSilent();
            return 0.0f;
        }
        return curve(phase_);
    }
    return 0.0f;
}

void Fade::apply(float* const* channels, std::size_t channelCount, std::size_t frames) {
    if (state_ == State::On) {
        return;
    }
    if (state_ == State::Silent) {
        for (std::size_t c = 0; c < channelCount; ++c) {
            std::fill(channels[c], channels[c] + frames, 0.0f);
        }
        return;
    }
    for (std::size_t i = 0; i < frames; ++i) {
        const float g = nextGain();
        for (std::size_t c = 0; c < channelCount; ++c) {
            channels[c][i] = g == 0.0f ? 0.0f : channels[c][i] * g;
        }
    }
}

}
