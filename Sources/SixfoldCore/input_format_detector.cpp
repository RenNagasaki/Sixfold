#include "sixfold/input_format_detector.hpp"

#include <algorithm>
#include <cmath>

namespace sixfold {

void InputFormatDetector::prepare(double inputRate) {
    rate_ = inputRate;
    windowFrames_ = std::max<std::uint64_t>(1, static_cast<std::uint64_t>(std::llround(kWindowSec * inputRate)));
    attackFrames_ = std::max<std::uint64_t>(1, static_cast<std::uint64_t>(std::llround(kAttackSec * inputRate)));
    reset();
}

void InputFormatDetector::reset() {
    windowFill_ = 0;
    windowActive_ = 0;
    anyActive_ = false;
    group51_ = Group{kGroup51};
    group71_ = Group{kGroup71};
    format_.store(static_cast<int>(InputFormat::None), std::memory_order_release);
}

void InputFormatDetector::setHoldSec(float seconds) {
    if (!std::isfinite(seconds)) {
        return;
    }
    hold_.store(std::clamp(seconds, kMinHoldSec, kMaxHoldSec), std::memory_order_relaxed);
}

void InputFormatDetector::process(const float* const* roles8, std::size_t frames) {
    if (frames == 0) {
        return;
    }
    for (std::size_t role = 0; role < kRoles; ++role) {
        const std::uint8_t bit = static_cast<std::uint8_t>(1u << role);
        if ((wired_ & bit) == 0 || roles8[role] == nullptr || (windowActive_ & bit) != 0) {
            continue;
        }
        const float* samples = roles8[role];
        for (std::size_t i = 0; i < frames; ++i) {
            if (std::fabs(samples[i]) >= kActiveThreshold) {
                windowActive_ |= bit;
                break;
            }
        }
    }
    windowFill_ += frames;
    if (windowFill_ >= windowFrames_) {
        closeWindow();
    }
}

void InputFormatDetector::closeWindow() {
    const std::uint8_t active = windowActive_ & wired_;
    if (active != 0) {
        anyActive_ = true;
    }
    updateGroup(group51_, active);
    updateGroup(group71_, active);
    windowFill_ = 0;
    windowActive_ = 0;

    InputFormat format = InputFormat::None;
    if (group71_.detected) {
        format = InputFormat::Surround71;
    } else if (group51_.detected) {
        format = InputFormat::Surround51;
    } else if (anyActive_) {
        format = InputFormat::Stereo;
    }
    format_.store(static_cast<int>(format), std::memory_order_release);
}

void InputFormatDetector::updateGroup(Group& group, std::uint8_t active) {
    if ((active & group.mask) != 0) {
        group.release = 0;
        if (!group.detected) {
            group.attack += windowFill_;
            if (group.attack >= attackFrames_) {
                group.detected = true;
                group.attack = 0;
            }
        }
        return;
    }
    group.attack = 0;
    if (!group.detected || (active & ~group.mask) == 0) {
        return;
    }
    group.release += windowFill_;
    const double holdFrames = static_cast<double>(hold_.load(std::memory_order_relaxed)) * rate_;
    if (static_cast<double>(group.release) >= holdFrames) {
        group.detected = false;
        group.release = 0;
    }
}

}
