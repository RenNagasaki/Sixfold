#pragma once

#include "sixfold/fade.hpp"

#include <cstddef>

namespace sixfold {

// Identification tone on one of the outputs L R C LFE Ls Rs: 1 kHz (50 Hz on LFE) at -20 dBFS RMS.
// A channel change fades the old channel out completely before the new one fades in.
class TestTone {
public:
    static constexpr int kChannels = 6;
    static constexpr int kOff = -1;
    static constexpr int kLfeChannel = 3;
    static constexpr double kRms = 0.1;
    static constexpr double kToneHz = 1000.0;
    static constexpr double kLfeToneHz = 50.0;
    static constexpr double kFadeSeconds = 0.020;

    void prepare(double sampleRate);
    void reset();
    void setChannel(int channel);
    int channel() const { return requested_; }
    int soundingChannel() const { return active_; }
    void process(float* const* out6, std::size_t frames);

private:
    void startChannel(int channel);

    double sampleRate_ = 48000.0;
    double phase_ = 0.0;
    double increment_ = 0.0;
    int requested_ = kOff;
    int active_ = kOff;
    Fade fade_;
};

}
