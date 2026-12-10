#pragma once

#include "sixfold/fade.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace sixfold {

// Input seam positions (written-frame counts) from the input thread to the output thread. Wait-free,
// fixed capacity; when full, a push overwrites the oldest entry and the consumer counts it as dropped.
class SeamQueue {
public:
    static constexpr std::size_t kCapacity = 16;
    static constexpr std::uint64_t kMaxPosition = (std::uint64_t{1} << 48) - 1;

    // Not concurrent with push/front/pop.
    void reset();

    // Producer.
    void push(std::uint64_t position);

    // Consumer.
    bool front(std::uint64_t& position);
    void pop() { ++readSeq_; }
    std::uint64_t dropped() const { return dropped_; }

private:
    static constexpr int kTagShift = 48;
    static constexpr std::uint64_t kTagMask = 0xFFFF;

    std::array<std::atomic<std::uint64_t>, kCapacity> slots_{};
    std::atomic<std::uint64_t> writeSeq_{0};
    std::uint64_t readSeq_ = 0;
    std::uint64_t dropped_ = 0;
};

// Seam dip on the input frames of the output thread: the gain falls to 0 over the dip length ending at a
// seam (shortened to the frames not yet processed when the seam becomes known) and rises over the dip length
// after it. Seams closer than the merge distance share one dip and stay at 0 between them.
class SeamDip {
public:
    void prepare(std::size_t dipFrames, std::size_t mergeFrames);
    // Back to unity gain; a seam that was being dipped counts as skipped.
    void reset();

    // Applies the gain to frames [position, position + frames) of the planar channels.
    void apply(SeamQueue& queue, float* const* channels, std::size_t channelCount, std::uint64_t position,
               std::size_t frames);
    // Drops queued seams behind position (frames that were discarded or never reached the output).
    void skipBehind(SeamQueue& queue, std::uint64_t position);

    // A cut right after [position, position + frames) that this call fades out (excess discard). Allowed only
    // when canCut says so; the next apply continues at the position after the discarded frames.
    bool canCut(SeamQueue& queue, std::uint64_t cutPosition);
    void cut(float* const* channels, std::size_t channelCount, std::uint64_t position, std::size_t frames);

    std::uint64_t fades() const { return fades_; }
    std::uint64_t skipped() const { return skipped_; }
    std::size_t dipFrames() const { return dipFrames_; }
    std::size_t mergeFrames() const { return mergeFrames_; }

private:
    enum class State { Idle, Falling, AtSeam, Zero, Rising };

    void beginFall(std::uint64_t seam, std::uint64_t position);
    void ramp(float* const* channels, std::size_t channelCount, std::size_t offset, std::size_t frames);

    std::size_t dipFrames_ = 1;
    std::size_t mergeFrames_ = 2;
    Fade gain_;
    State state_ = State::Idle;
    std::uint64_t target_ = 0;
    std::uint64_t fades_ = 0;
    std::uint64_t skipped_ = 0;
};

}
