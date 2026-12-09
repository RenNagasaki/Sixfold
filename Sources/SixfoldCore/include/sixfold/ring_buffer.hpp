#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sixfold {

// Single producer / single consumer, wait-free. Storage is planar: channel c occupies
// samples [c * capacityFrames, (c + 1) * capacityFrames) of one contiguous block.
class RingBuffer {
public:
    static constexpr std::size_t kMaxChannels = 8;

    RingBuffer(std::size_t channels, std::size_t capacityFrames);
    RingBuffer(const RingBuffer&) = delete;
    RingBuffer& operator=(const RingBuffer&) = delete;

    std::size_t channels() const { return channels_; }
    std::size_t capacityFrames() const { return capacity_; }

    std::size_t write(const float* const* channelData, std::size_t frames);
    std::size_t read(float* const* channelData, std::size_t frames);
    std::size_t discard(std::size_t frames);

    std::size_t availableToRead() const;
    std::size_t availableToWrite() const;

    void reset();

private:
    // 128 bytes: the cache line size of Apple silicon.
    static constexpr std::size_t kCacheLine = 128;

    std::size_t channels_;
    std::size_t capacity_;
    std::vector<float> data_;
    alignas(kCacheLine) std::atomic<std::uint64_t> writeCount_{0};
    alignas(kCacheLine) std::atomic<std::uint64_t> readCount_{0};
};

}
