#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace sixfold {

// Input roles L R C LFE Ls Rs Lb Rb, index 0..7.
enum InputRole : int { kRoleL = 0, kRoleR, kRoleC, kRoleLfe, kRoleLs, kRoleRs, kRoleLb, kRoleRb };

// Values match SfInputFormat.
enum class InputFormat : int { None = 0, Stereo = 2, Surround51 = 6, Surround71 = 8 };

// Detects real multichannel content per window of max(pushed chunk, 10 ms) input frames. A role is active in a
// window when a sample peak reaches -60 dBFS. A group (5.1 = C LFE Ls Rs, 7.1 = Lb Rb) is detected when its
// attack history (the last >= 2 s of windows with any wired role active) is more than 75 % group-active, and
// dropped after the hold time of windows in which it is inactive while a wired role outside it is active.
// Inactive windows are skipped; 2 s of them in a row clear the attack histories. Counts input frames.
// Threads: prepare/setWiredMask on the control thread before processing, setHoldSec from any thread,
// process on the input audio thread, format from any thread.
class InputFormatDetector {
public:
    static constexpr std::size_t kRoles = 8;
    static constexpr std::uint8_t kGroup51 = 0x3C;
    static constexpr std::uint8_t kGroup71 = 0xC0;
    static constexpr float kActiveThreshold = 1e-3f;
    static constexpr double kWindowSec = 0.010;
    static constexpr double kAttackSpanSec = 2.0;
    static constexpr double kAttackActiveFraction = 0.75;
    static constexpr double kSilenceClearSec = 2.0;
    static constexpr std::size_t kHistoryCapacity = 256;
    static constexpr float kMinHoldSec = 5.0f;
    static constexpr float kMaxHoldSec = 60.0f;
    static constexpr float kDefaultHoldSec = 10.0f;

    void prepare(double inputRate);
    void reset();
    void setWiredMask(std::uint8_t mask) { wired_ = mask; }
    std::uint8_t wiredMask() const { return wired_; }
    // Non-finite values are ignored, finite ones clamped to 5..60 s.
    void setHoldSec(float seconds);
    float holdSec() const { return hold_.load(std::memory_order_relaxed); }

    void process(const float* const* roles8, std::size_t frames);
    InputFormat format() const { return static_cast<InputFormat>(format_.load(std::memory_order_acquire)); }

private:
    struct Entry {
        std::uint32_t frames = 0;
        bool active = false;
    };

    struct Group {
        std::uint8_t mask = 0;
        bool detected = false;
        std::uint64_t release = 0;
        std::array<Entry, kHistoryCapacity> history{};
        std::size_t head = 0;
        std::size_t count = 0;
        std::uint64_t spanFrames = 0;
        std::uint64_t activeFrames = 0;

        void clearHistory();
        void popOldest();
    };

    void closeWindow();
    void updateGroup(Group& group, std::uint8_t active);
    void appendToHistory(Group& group, bool active) const;

    double rate_ = 48000.0;
    std::uint64_t windowFrames_ = 480;
    std::uint64_t attackSpanFrames_ = 96000;
    std::uint64_t silenceClearFrames_ = 96000;
    std::uint8_t wired_ = 0x03;

    std::uint64_t windowFill_ = 0;
    std::uint8_t windowActive_ = 0;
    bool anyActive_ = false;
    std::uint64_t inactiveRun_ = 0;
    Group group51_{kGroup51};
    Group group71_{kGroup71};

    std::atomic<float> hold_{kDefaultHoldSec};
    std::atomic<int> format_{static_cast<int>(InputFormat::None)};
};

}
