#pragma once

#include "sixfold/fade.hpp"

#include <cstddef>

namespace sixfold {

// Multichannel passthrough L R C LFE Ls Rs Lb Rb -> L R C LFE Ls Rs. Ls' = g*Ls + f*Lb, Rs' = g*Rs + f*Rb;
// (g, f) ramps between (1, 0) and (0.70710678, 0.70710678) over 50 ms raised cosine when the fold toggles.
// Settled at (1, 0) every output is a bitwise copy of its role. Null role pointers read as 0.
class Passthrough {
public:
    static constexpr std::size_t kInputs = 8;
    static constexpr std::size_t kOutputs = 6;
    static constexpr double kFoldGain = 0.70710678118654752440;
    static constexpr double kFoldRampSec = 0.050;

    void prepare(double outputRate, std::size_t maxFrames);
    // Ramps towards the new fold state and reaches it after exactly 50 ms from the current gain.
    void setFold(bool fold);
    void snapFold();
    bool fold() const { return fold_; }
    bool settled() const { return ramp_.isOn() || ramp_.isSilent(); }
    std::size_t rampFrames() const { return ramp_.length(); }

    void process(const float* const* roles8, float* const* out6, std::size_t frames);

private:
    Fade ramp_;
    bool fold_ = false;
    std::size_t maxFrames_ = 0;
};

}
