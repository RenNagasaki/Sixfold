#include "sixfold/passthrough.hpp"

#include "sixfold/input_format_detector.hpp"
#include "sixfold/upmix.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>

namespace sixfold {

void Passthrough::prepare(double outputRate, std::size_t maxFrames) {
    maxFrames_ = maxFrames;
    ramp_.setLength(std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(kFoldRampSec * outputRate))));
    fold_ = false;
    ramp_.setSilent();
}

void Passthrough::setFold(bool fold) {
    if (fold == fold_) {
        return;
    }
    fold_ = fold;
    if (fold) {
        ramp_.fadeIn();
    } else {
        ramp_.fadeOut();
    }
}

void Passthrough::snapFold() {
    if (fold_) {
        ramp_.setOn();
    } else {
        ramp_.setSilent();
    }
}

void Passthrough::process(const float* const* roles8, float* const* out6, std::size_t frames) {
    assert(frames <= maxFrames_);
    for (std::size_t c = 0; c < kOutputs; ++c) {
        if (roles8[c] == nullptr) {
            std::fill(out6[c], out6[c] + frames, 0.0f);
        } else {
            std::memcpy(out6[c], roles8[c], frames * sizeof(float));
        }
    }
    if (ramp_.isSilent()) {
        return;
    }
    const float* backs[2] = {roles8[kRoleLb], roles8[kRoleRb]};
    float* surrounds[2] = {out6[kChannelLs], out6[kChannelRs]};
    for (std::size_t i = 0; i < frames; ++i) {
        const double p = ramp_.nextGain();
        const double g = 1.0 + p * (kFoldGain - 1.0);
        const double f = p * kFoldGain;
        for (std::size_t s = 0; s < 2; ++s) {
            const double back = backs[s] == nullptr ? 0.0 : static_cast<double>(backs[s][i]);
            surrounds[s][i] = static_cast<float>(g * static_cast<double>(surrounds[s][i]) + f * back);
        }
    }
}

}
