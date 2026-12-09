#pragma once

#include <cstddef>

namespace sixfold {

// Raised-cosine gain ramp. fadeIn(n)/fadeOut(n) reach the end gain after exactly n frames from the
// current gain, so a fade may be shortened to the frames that still exist.
class Fade {
public:
    enum class State { Silent, FadingIn, On, FadingOut };

    explicit Fade(std::size_t lengthFrames = 0) : length_(lengthFrames) {}

    void setLength(std::size_t frames) { length_ = frames; }
    std::size_t length() const { return length_; }

    void fadeIn() { fadeIn(length_); }
    void fadeOut() { fadeOut(length_); }
    void fadeIn(std::size_t frames);
    void fadeOut(std::size_t frames);
    void setOn();
    void setSilent();

    float nextGain();
    void apply(float* const* channels, std::size_t channelCount, std::size_t frames);

    State state() const { return state_; }
    bool isSilent() const { return state_ == State::Silent; }
    bool isOn() const { return state_ == State::On; }
    float gain() const;

private:
    std::size_t length_;
    State state_ = State::Silent;
    double phase_ = 0.0;
    double step_ = 0.0;
};

}
