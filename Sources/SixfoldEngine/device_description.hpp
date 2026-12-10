#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sixfold::engine {

using DeviceId = std::uint32_t;

enum class Scope { Input, Output };

struct StreamDescription {
    std::uint32_t formatId = 0;
    std::uint32_t formatFlags = 0;
    std::uint32_t bitsPerChannel = 0;
    std::uint32_t channelsPerFrame = 0;

    bool interleaved() const;
    bool isLinearFloat32() const;
};

struct DeviceDescription {
    DeviceId id = 0;
    std::string uid;
    bool alive = false;
    double nominalRate = 0.0;
    std::vector<StreamDescription> inputStreams;
    std::vector<StreamDescription> outputStreams;

    const std::vector<StreamDescription>& streams(Scope scope) const;
    std::uint32_t channelCount(Scope scope) const;
};

StreamDescription float32Stream(std::uint32_t channels, bool interleaved);
std::uint32_t channelCount(const std::vector<StreamDescription>& streams);

}
