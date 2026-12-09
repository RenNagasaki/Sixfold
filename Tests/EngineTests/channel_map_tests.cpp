#include "doctest/doctest.h"

#include "channel_map.hpp"
#include "fake_backend.hpp"

#include <CoreAudio/CoreAudioTypes.h>

#include <vector>

using sixfold::engine::bufferCount;
using sixfold::engine::ChannelLocation;
using sixfold::engine::float32Stream;
using sixfold::engine::mapChannels;
using sixfold::engine::StreamDescription;
using sixfold::engine::test::FakeBufferList;

TEST_CASE("one interleaved 8-channel stream maps every channel into buffer 0 with stride 8") {
    const std::vector<StreamDescription> streams{float32Stream(8, true)};
    const std::vector<ChannelLocation> map = mapChannels(streams);

    REQUIRE(map.size() == 8);
    for (std::uint32_t n = 0; n < 8; ++n) {
        CHECK(map[n] == ChannelLocation{0, 0, n, 8});
    }
    CHECK(bufferCount(streams) == 1);
}

TEST_CASE("two non-interleaved stereo streams give one mono buffer per channel") {
    const std::vector<StreamDescription> streams{float32Stream(2, false), float32Stream(2, false)};
    const std::vector<ChannelLocation> map = mapChannels(streams);

    REQUIRE(map.size() == 4);
    CHECK(map[0] == ChannelLocation{0, 0, 0, 1});
    CHECK(map[1] == ChannelLocation{0, 1, 0, 1});
    CHECK(map[2] == ChannelLocation{1, 2, 0, 1});
    CHECK(map[3] == ChannelLocation{1, 3, 0, 1});
    CHECK(bufferCount(streams) == 4);
}

TEST_CASE("a mixed device with a 2-channel and a 6-channel interleaved stream continues the channel count") {
    const std::vector<StreamDescription> streams{float32Stream(2, true), float32Stream(6, true)};
    const std::vector<ChannelLocation> map = mapChannels(streams);

    REQUIRE(map.size() == 8);
    CHECK(map[0] == ChannelLocation{0, 0, 0, 2});
    CHECK(map[1] == ChannelLocation{0, 0, 1, 2});
    for (std::uint32_t n = 2; n < 8; ++n) {
        CHECK(map[n] == ChannelLocation{1, 1, n - 2, 6});
    }
    CHECK(bufferCount(streams) == 2);
}

TEST_CASE("an interleaved stream without channels still occupies its buffer") {
    const std::vector<StreamDescription> streams{float32Stream(0, true), float32Stream(2, true)};
    const std::vector<ChannelLocation> map = mapChannels(streams);

    REQUIRE(map.size() == 2);
    CHECK(map[0] == ChannelLocation{1, 1, 0, 2});
    CHECK(map[1] == ChannelLocation{1, 1, 1, 2});
    CHECK(bufferCount(streams) == 2);
}

TEST_CASE("no streams give an empty map") {
    CHECK(mapChannels({}).empty());
    CHECK(bufferCount({}) == 0);
}

TEST_CASE("samples written through the map land at the HAL buffer positions") {
    const std::vector<StreamDescription> streams{float32Stream(2, true), float32Stream(2, false),
                                                 float32Stream(3, true)};
    const std::uint32_t frames = 4;
    FakeBufferList buffers(streams, frames);
    const std::vector<ChannelLocation> map = mapChannels(streams);
    REQUIRE(map.size() == 7);

    for (std::uint32_t channel = 0; channel < map.size(); ++channel) {
        for (std::uint32_t frame = 0; frame < frames; ++frame) {
            const ChannelLocation& location = map[channel];
            AudioBuffer& buffer = buffers.get()->mBuffers[location.bufferIndex];
            static_cast<float*>(buffer.mData)[location.firstSample + frame * location.stride] =
                static_cast<float>(100 * channel + frame);
        }
    }

    const AudioBufferList* list = buffers.get();
    REQUIRE(list->mNumberBuffers == 4);
    CHECK(list->mBuffers[0].mNumberChannels == 2);
    CHECK(list->mBuffers[1].mNumberChannels == 1);
    CHECK(list->mBuffers[2].mNumberChannels == 1);
    CHECK(list->mBuffers[3].mNumberChannels == 3);
    CHECK(list->mBuffers[3].mDataByteSize == 3 * frames * sizeof(float));

    CHECK(buffers.buffer(0) == std::vector<float>{0, 100, 1, 101, 2, 102, 3, 103});
    CHECK(buffers.buffer(1) == std::vector<float>{200, 201, 202, 203});
    CHECK(buffers.buffer(2) == std::vector<float>{300, 301, 302, 303});
    CHECK(buffers.buffer(3) == std::vector<float>{400, 500, 600, 401, 501, 601, 402, 502, 602, 403, 503, 603});
}
