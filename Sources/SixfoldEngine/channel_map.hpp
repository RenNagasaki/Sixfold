#pragma once

#include "device_description.hpp"

#include <cstdint>
#include <vector>

namespace sixfold::engine {

struct ChannelLocation {
    std::uint32_t streamIndex = 0;
    std::uint32_t bufferIndex = 0;
    std::uint32_t firstSample = 0;
    std::uint32_t stride = 0;

    bool operator==(const ChannelLocation&) const = default;
};

// Index = device channel. HAL layout: an interleaved stream is always one buffer,
// a non-interleaved stream is one mono buffer per channel, streams in order.
std::vector<ChannelLocation> mapChannels(const std::vector<StreamDescription>& streams);

std::uint32_t bufferCount(const std::vector<StreamDescription>& streams);

}
