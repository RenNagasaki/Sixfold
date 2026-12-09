#include "device_description.hpp"

#include <CoreAudio/CoreAudioTypes.h>

namespace sixfold::engine {

bool StreamDescription::interleaved() const {
    return (formatFlags & kAudioFormatFlagIsNonInterleaved) == 0;
}

bool StreamDescription::isLinearFloat32() const {
    return formatId == kAudioFormatLinearPCM && (formatFlags & kAudioFormatFlagIsFloat) != 0 &&
           (formatFlags & kAudioFormatFlagIsBigEndian) == 0 && bitsPerChannel == 32;
}

const std::vector<StreamDescription>& DeviceDescription::streams(Scope scope) const {
    return scope == Scope::Input ? inputStreams : outputStreams;
}

std::uint32_t DeviceDescription::channelCount(Scope scope) const {
    return engine::channelCount(streams(scope));
}

StreamDescription float32Stream(std::uint32_t channels, bool interleaved) {
    StreamDescription stream;
    stream.formatId = kAudioFormatLinearPCM;
    stream.formatFlags = kAudioFormatFlagsNativeFloatPacked | (interleaved ? 0u : kAudioFormatFlagIsNonInterleaved);
    stream.bitsPerChannel = 32;
    stream.channelsPerFrame = channels;
    return stream;
}

std::uint32_t channelCount(const std::vector<StreamDescription>& streams) {
    std::uint32_t total = 0;
    for (const StreamDescription& stream : streams) {
        total += stream.channelsPerFrame;
    }
    return total;
}

}
