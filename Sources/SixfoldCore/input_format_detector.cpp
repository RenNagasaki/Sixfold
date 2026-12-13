#include "sixfold/input_format_detector.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace sixfold {

void InputFormatDetector::prepare(double inputRate) {
    rate_ = inputRate;
    windowFrames_ = std::max<std::uint64_t>(1, static_cast<std::uint64_t>(std::llround(kWindowSec * inputRate)));
    attackSpanFrames_ =
        std::max<std::uint64_t>(1, static_cast<std::uint64_t>(std::llround(kAttackSpanSec * inputRate)));
    silenceClearFrames_ =
        std::max<std::uint64_t>(1, static_cast<std::uint64_t>(std::llround(kSilenceClearSec * inputRate)));
    assert((kHistoryCapacity - 1) * windowFrames_ >= attackSpanFrames_ + windowFrames_);
    reset();
}

void InputFormatDetector::reset() {
    windowFill_ = 0;
    windowActive_ = 0;
    anyActive_ = false;
    inactiveRun_ = 0;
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
        inactiveRun_ = 0;
        updateGroup(group51_, active);
        updateGroup(group71_, active);
    } else {
        inactiveRun_ += windowFill_;
        if (inactiveRun_ >= silenceClearFrames_) {
            group51_.clearHistory();
            group71_.clearHistory();
        }
    }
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

void InputFormatDetector::Group::clearHistory() {
    head = 0;
    count = 0;
    spanFrames = 0;
    activeFrames = 0;
}

void InputFormatDetector::Group::popOldest() {
    const Entry& oldest = history[head];
    spanFrames -= oldest.frames;
    if (oldest.active) {
        activeFrames -= oldest.frames;
    }
    head = (head + 1) % kHistoryCapacity;
    --count;
}

void InputFormatDetector::appendToHistory(Group& group, bool active) const {
    if (group.count == kHistoryCapacity) {
        group.popOldest();
    }
    const auto frames = static_cast<std::uint32_t>(windowFill_);
    group.history[(group.head + group.count) % kHistoryCapacity] = Entry{frames, active};
    ++group.count;
    group.spanFrames += frames;
    if (active) {
        group.activeFrames += frames;
    }
    while (group.count > 1 && group.spanFrames - group.history[group.head].frames >= attackSpanFrames_) {
        group.popOldest();
    }
}

void InputFormatDetector::updateGroup(Group& group, std::uint8_t active) {
    const bool groupActive = (active & group.mask) != 0;
    if (!group.detected) {
        appendToHistory(group, groupActive);
        // 0.75 is a binary fraction, so the product is exact for every frame count below 2^53.
        if (group.spanFrames >= attackSpanFrames_ &&
            static_cast<double>(group.activeFrames) > kAttackActiveFraction * static_cast<double>(group.spanFrames)) {
            group.detected = true;
            group.clearHistory();
        }
        return;
    }
    if (groupActive) {
        group.release = 0;
        return;
    }
    if ((active & ~group.mask) == 0) {
        return;
    }
    group.release += windowFill_;
    const double holdFrames = static_cast<double>(hold_.load(std::memory_order_relaxed)) * rate_;
    if (static_cast<double>(group.release) >= holdFrames) {
        group.detected = false;
        group.release = 0;
        group.clearHistory();
    }
}

}
