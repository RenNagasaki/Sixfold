#include "sixfold/ring_buffer.hpp"

#include <algorithm>
#include <cassert>
#include <cstring>

namespace sixfold {

RingBuffer::RingBuffer(std::size_t channels, std::size_t capacityFrames)
    : channels_(channels), capacity_(capacityFrames), data_(channels * capacityFrames, 0.0f) {
    assert(channels >= 1 && channels <= kMaxChannels);
    assert(capacityFrames >= 1);
}

std::size_t RingBuffer::write(const float* const* channelData, std::size_t frames) {
    const std::uint64_t written = writeCount_.load(std::memory_order_relaxed);
    const std::uint64_t read = readCount_.load(std::memory_order_acquire);
    const std::size_t space = capacity_ - static_cast<std::size_t>(written - read);
    const std::size_t count = std::min(frames, space);
    const std::size_t start = static_cast<std::size_t>(written % capacity_);
    const std::size_t first = std::min(count, capacity_ - start);
    for (std::size_t c = 0; c < channels_; ++c) {
        float* base = data_.data() + c * capacity_;
        std::memcpy(base + start, channelData[c], first * sizeof(float));
        std::memcpy(base, channelData[c] + first, (count - first) * sizeof(float));
    }
    writeCount_.store(written + count, std::memory_order_release);
    return count;
}

std::size_t RingBuffer::read(float* const* channelData, std::size_t frames) {
    const std::uint64_t read = readCount_.load(std::memory_order_relaxed);
    const std::uint64_t written = writeCount_.load(std::memory_order_acquire);
    const std::size_t count = std::min(frames, static_cast<std::size_t>(written - read));
    const std::size_t start = static_cast<std::size_t>(read % capacity_);
    const std::size_t first = std::min(count, capacity_ - start);
    for (std::size_t c = 0; c < channels_; ++c) {
        const float* base = data_.data() + c * capacity_;
        std::memcpy(channelData[c], base + start, first * sizeof(float));
        std::memcpy(channelData[c] + first, base, (count - first) * sizeof(float));
    }
    readCount_.store(read + count, std::memory_order_release);
    return count;
}

std::size_t RingBuffer::discard(std::size_t frames) {
    const std::uint64_t read = readCount_.load(std::memory_order_relaxed);
    const std::uint64_t written = writeCount_.load(std::memory_order_acquire);
    const std::size_t count = std::min(frames, static_cast<std::size_t>(written - read));
    readCount_.store(read + count, std::memory_order_release);
    return count;
}

std::size_t RingBuffer::availableToRead() const {
    const std::uint64_t read = readCount_.load(std::memory_order_acquire);
    const std::uint64_t written = writeCount_.load(std::memory_order_acquire);
    return static_cast<std::size_t>(written - read);
}

std::size_t RingBuffer::availableToWrite() const {
    return capacity_ - availableToRead();
}

void RingBuffer::reset() {
    writeCount_.store(0, std::memory_order_relaxed);
    readCount_.store(0, std::memory_order_relaxed);
}

}
