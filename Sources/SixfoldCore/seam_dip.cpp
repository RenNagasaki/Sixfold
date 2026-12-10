#include "sixfold/seam_dip.hpp"

#include <algorithm>
#include <cassert>

namespace sixfold {

void SeamQueue::reset() {
    for (std::atomic<std::uint64_t>& slot : slots_) {
        slot.store(0, std::memory_order_relaxed);
    }
    writeSeq_.store(0, std::memory_order_relaxed);
    readSeq_ = 0;
    dropped_ = 0;
}

void SeamQueue::push(std::uint64_t position) {
    assert(position <= kMaxPosition);
    const std::uint64_t seq = writeSeq_.load(std::memory_order_relaxed);
    const std::uint64_t packed = ((seq & kTagMask) << kTagShift) | (position & kMaxPosition);
    slots_[seq % kCapacity].store(packed, std::memory_order_release);
    writeSeq_.store(seq + 1, std::memory_order_release);
}

bool SeamQueue::front(std::uint64_t& position) {
    for (;;) {
        const std::uint64_t written = writeSeq_.load(std::memory_order_acquire);
        if (written <= readSeq_) {
            return false;
        }
        if (written - readSeq_ > kCapacity) {
            dropped_ += written - kCapacity - readSeq_;
            readSeq_ = written - kCapacity;
        }
        const std::uint64_t packed = slots_[readSeq_ % kCapacity].load(std::memory_order_acquire);
        if ((packed >> kTagShift) == (readSeq_ & kTagMask)) {
            position = packed & kMaxPosition;
            return true;
        }
        // Overwritten by a newer push while we looked: that entry is gone.
        ++dropped_;
        ++readSeq_;
    }
}

void SeamDip::prepare(std::size_t dipFrames, std::size_t mergeFrames) {
    dipFrames_ = std::max<std::size_t>(1, dipFrames);
    mergeFrames_ = std::max<std::size_t>(1, mergeFrames);
    gain_.setLength(dipFrames_);
    fades_ = 0;
    skipped_ = 0;
    state_ = State::Idle;
    gain_.setOn();
}

void SeamDip::reset() {
    if (state_ == State::Falling || state_ == State::Zero) {
        ++skipped_;
    }
    state_ = State::Idle;
    gain_.setOn();
}

void SeamDip::ramp(float* const* channels, std::size_t channelCount, std::size_t offset, std::size_t frames) {
    for (std::size_t i = offset; i < offset + frames; ++i) {
        const float g = gain_.nextGain();
        if (g == 1.0f) {
            continue;
        }
        for (std::size_t c = 0; c < channelCount; ++c) {
            channels[c][i] = g == 0.0f ? 0.0f : channels[c][i] * g;
        }
    }
}

void SeamDip::beginFall(std::uint64_t seam, std::uint64_t position) {
    target_ = seam;
    if (seam == position) {
        gain_.setSilent();
        ++fades_;
        state_ = State::AtSeam;
        return;
    }
    gain_.fadeOut(static_cast<std::size_t>(seam - position));
    state_ = State::Falling;
}

void SeamDip::apply(SeamQueue& queue, float* const* channels, std::size_t channelCount, std::uint64_t position,
                    std::size_t frames) {
    std::uint64_t q = position;
    const std::uint64_t end = position + frames;
    auto offset = [&] { return static_cast<std::size_t>(q - position); };
    std::uint64_t seam = 0;
    while (q < end) {
        switch (state_) {
        case State::Idle: {
            if (!queue.front(seam)) {
                return;
            }
            if (seam < q) {
                queue.pop();
                ++skipped_;
                continue;
            }
            const std::uint64_t fallStart = std::max(q, seam >= dipFrames_ ? seam - dipFrames_ : 0);
            if (fallStart >= end) {
                return;
            }
            q = fallStart;
            queue.pop();
            beginFall(seam, q);
            break;
        }
        case State::Falling: {
            const std::uint64_t stop = std::min(target_, end);
            ramp(channels, channelCount, offset(), static_cast<std::size_t>(stop - q));
            q = stop;
            if (q == target_) {
                ++fades_;
                state_ = State::AtSeam;
            }
            break;
        }
        case State::Zero: {
            const std::uint64_t stop = std::min(target_, end);
            for (std::size_t c = 0; c < channelCount; ++c) {
                std::fill(channels[c] + offset(), channels[c] + offset() + (stop - q), 0.0f);
            }
            q = stop;
            if (q == target_) {
                ++fades_;
                state_ = State::AtSeam;
            }
            break;
        }
        case State::AtSeam: {
            // Seams up to q were cut away with the dip at target_ (q > target_ after an excess discard).
            while (queue.front(seam) && seam <= q) {
                queue.pop();
                if (seam == target_ || seam == q) {
                    ++fades_;
                } else {
                    ++skipped_;
                }
            }
            if (queue.front(seam) && seam - q < mergeFrames_) {
                queue.pop();
                target_ = seam;
                state_ = State::Zero;
                break;
            }
            gain_.fadeIn();
            state_ = State::Rising;
            break;
        }
        case State::Rising: {
            std::uint64_t stop = end;
            bool fall = false;
            if (queue.front(seam)) {
                if (seam < q) {
                    queue.pop();
                    ++skipped_;
                    break;
                }
                const std::uint64_t fallStart = std::max(q, seam >= dipFrames_ ? seam - dipFrames_ : 0);
                if (fallStart < end) {
                    stop = fallStart;
                    fall = true;
                }
            }
            ramp(channels, channelCount, offset(), static_cast<std::size_t>(stop - q));
            q = stop;
            if (fall) {
                queue.pop();
                beginFall(seam, q);
            } else if (gain_.isOn()) {
                state_ = State::Idle;
            }
            break;
        }
        }
    }
}

void SeamDip::skipBehind(SeamQueue& queue, std::uint64_t position) {
    std::uint64_t seam = 0;
    while (queue.front(seam) && seam < position) {
        queue.pop();
        ++skipped_;
    }
}

bool SeamDip::canCut(SeamQueue& queue, std::uint64_t cutPosition) {
    if (state_ != State::Idle) {
        return false;
    }
    std::uint64_t seam = 0;
    return !queue.front(seam) || seam >= cutPosition;
}

void SeamDip::cut(float* const* channels, std::size_t channelCount, std::uint64_t position, std::size_t frames) {
    assert(state_ == State::Idle && frames >= 1);
    gain_.fadeOut(frames);
    ramp(channels, channelCount, 0, frames);
    target_ = position + frames;
    ++fades_;
    state_ = State::AtSeam;
}

}
