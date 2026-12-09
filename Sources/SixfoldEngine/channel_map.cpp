#include "channel_map.hpp"

namespace sixfold::engine {

std::vector<ChannelLocation> mapChannels(const std::vector<StreamDescription>& streams) {
    std::vector<ChannelLocation> locations;
    locations.reserve(channelCount(streams));
    std::uint32_t buffer = 0;
    for (std::uint32_t s = 0; s < streams.size(); ++s) {
        const StreamDescription& stream = streams[s];
        if (stream.interleaved()) {
            for (std::uint32_t c = 0; c < stream.channelsPerFrame; ++c) {
                locations.push_back({s, buffer, c, stream.channelsPerFrame});
            }
            ++buffer;
        } else {
            for (std::uint32_t c = 0; c < stream.channelsPerFrame; ++c) {
                locations.push_back({s, buffer, 0, 1});
                ++buffer;
            }
        }
    }
    return locations;
}

std::uint32_t bufferCount(const std::vector<StreamDescription>& streams) {
    std::uint32_t count = 0;
    for (const StreamDescription& stream : streams) {
        count += stream.interleaved() ? 1 : stream.channelsPerFrame;
    }
    return count;
}

}
