#include "doctest/doctest.h"

#include "wav.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace {

using sixfold::wav::Audio;
using sixfold::wav::EncodeOptions;
using sixfold::wav::SampleFormat;

Audio stereo(std::vector<float> left, std::vector<float> right, std::uint32_t rate = 44100) {
    Audio audio;
    audio.sampleRate = rate;
    audio.channels = {std::move(left), std::move(right)};
    return audio;
}

EncodeOptions plain(SampleFormat format) {
    EncodeOptions options;
    options.format = format;
    return options;
}

std::uint16_t u16At(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    return static_cast<std::uint16_t>(bytes[offset] | (bytes[offset + 1] << 8));
}

std::uint32_t u32At(const std::vector<std::uint8_t>& bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(u16At(bytes, offset)) | (static_cast<std::uint32_t>(u16At(bytes, offset + 2)) << 16);
}

void setU16(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xFF);
    bytes[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}

}

TEST_CASE("wav 16-bit PCM round trip is exact") {
    const std::vector<float> left = {0.0f, -1.0f, 32767.0f / 32768.0f, 1.0f / 32768.0f, -12345.0f / 32768.0f};
    const std::vector<float> right = {0.5f, -0.5f, -1.0f / 32768.0f, 0.25f, 30000.0f / 32768.0f};
    const std::vector<std::uint8_t> bytes = sixfold::wav::encode(stereo(left, right), plain(SampleFormat::Pcm16));
    CHECK(bytes.size() == 44 + 5 * 4);
    CHECK(u16At(bytes, 20) == 1);
    CHECK(u16At(bytes, 34) == 16);

    const sixfold::wav::DecodeResult decoded = sixfold::wav::decode(bytes);
    REQUIRE(decoded.ok());
    CHECK(decoded.format == SampleFormat::Pcm16);
    CHECK(decoded.audio.sampleRate == 44100);
    REQUIRE(decoded.audio.channels.size() == 2);
    CHECK(decoded.audio.channels[0] == left);
    CHECK(decoded.audio.channels[1] == right);
}

TEST_CASE("wav 16-bit PCM clamps and rounds") {
    const std::vector<float> in = {1.5f, -1.5f, 0.3f / 32768.0f, 0.7f / 32768.0f};
    const sixfold::wav::DecodeResult decoded =
        sixfold::wav::decode(sixfold::wav::encode(stereo(in, in), plain(SampleFormat::Pcm16)));
    REQUIRE(decoded.ok());
    const std::vector<float> expected = {32767.0f / 32768.0f, -1.0f, 0.0f, 1.0f / 32768.0f};
    CHECK(decoded.audio.channels[0] == expected);
}

TEST_CASE("wav 24-bit PCM round trip is exact, including odd data size padding") {
    const std::vector<float> left = {0.0f, -1.0f, 8388607.0f / 8388608.0f, 1.0f / 8388608.0f, -4321987.0f / 8388608.0f};
    Audio mono;
    mono.sampleRate = 48000;
    mono.channels = {left};
    const std::vector<std::uint8_t> bytes = sixfold::wav::encode(mono, plain(SampleFormat::Pcm24));
    CHECK(u32At(bytes, 40) == 15);
    CHECK(bytes.size() == 44 + 16);
    CHECK(u32At(bytes, 4) == bytes.size() - 8);

    const sixfold::wav::DecodeResult decoded = sixfold::wav::decode(bytes);
    REQUIRE(decoded.ok());
    CHECK(decoded.format == SampleFormat::Pcm24);
    CHECK(decoded.audio.channels[0] == left);
}

TEST_CASE("wav 32-bit float round trip is exact, values beyond full scale included") {
    const std::vector<float> left = {0.0f, 1.0e-20f, -3.25f, 0.123456789f, 1.0f};
    const std::vector<float> right = {-1.0f, 2.5f, 1.0e-3f, -0.987654321f, 0.0f};
    const sixfold::wav::DecodeResult decoded =
        sixfold::wav::decode(sixfold::wav::encode(stereo(left, right, 96000), plain(SampleFormat::Float32)));
    REQUIRE(decoded.ok());
    CHECK(decoded.format == SampleFormat::Float32);
    CHECK(decoded.audio.sampleRate == 96000);
    CHECK(decoded.audio.channels[0] == left);
    CHECK(decoded.audio.channels[1] == right);
}

TEST_CASE("wav 6-channel float with WAVE_FORMAT_EXTENSIBLE and mask 0x3F") {
    Audio audio;
    audio.sampleRate = 48000;
    for (int c = 0; c < 6; ++c) {
        audio.channels.push_back({static_cast<float>(c) * 0.1f, -static_cast<float>(c)});
    }
    EncodeOptions options;
    options.format = SampleFormat::Float32;
    options.extensible = true;
    options.channelMask = 0x3F;
    const std::vector<std::uint8_t> bytes = sixfold::wav::encode(audio, options);
    CHECK(u32At(bytes, 16) == 40);
    CHECK(u16At(bytes, 20) == 0xFFFE);
    CHECK(u16At(bytes, 22) == 6);
    CHECK(u16At(bytes, 32) == 24);
    CHECK(u16At(bytes, 34) == 32);
    CHECK(u16At(bytes, 36) == 22);
    CHECK(u32At(bytes, 40) == 0x3F);
    CHECK(u16At(bytes, 44) == 3);
    CHECK(bytes.size() == 68 + 2 * 24);

    const sixfold::wav::DecodeResult decoded = sixfold::wav::decode(bytes);
    REQUIRE(decoded.ok());
    CHECK(decoded.audio.channels == audio.channels);
}

TEST_CASE("wav decoder skips unknown chunks with odd sizes") {
    std::vector<std::uint8_t> bytes =
        sixfold::wav::encode(stereo({0.25f}, {-0.25f}), plain(SampleFormat::Pcm16));
    const std::vector<std::uint8_t> list = {'L', 'I', 'S', 'T', 3, 0, 0, 0, 'a', 'b', 'c', 0};
    bytes.insert(bytes.begin() + 36, list.begin(), list.end());
    const sixfold::wav::DecodeResult decoded = sixfold::wav::decode(bytes);
    REQUIRE(decoded.ok());
    CHECK(decoded.audio.channels[0] == std::vector<float>{0.25f});
    CHECK(decoded.audio.channels[1] == std::vector<float>{-0.25f});
}

TEST_CASE("wav decoder rejects unsupported formats with a clear message") {
    const std::vector<std::uint8_t> valid =
        sixfold::wav::encode(stereo({0.0f, 0.5f}, {0.0f, -0.5f}), plain(SampleFormat::Pcm16));

    auto rejected = [](const std::vector<std::uint8_t>& bytes, const char* expected) {
        const sixfold::wav::DecodeResult result = sixfold::wav::decode(bytes);
        CHECK_FALSE(result.ok());
        INFO(result.error);
        CHECK(result.error.find(expected) != std::string::npos);
    };

    SUBCASE("8-bit PCM") {
        std::vector<std::uint8_t> bytes = valid;
        setU16(bytes, 34, 8);
        setU16(bytes, 32, 2);
        rejected(bytes, "unsupported sample format 8-bit PCM");
    }
    SUBCASE("32-bit PCM") {
        std::vector<std::uint8_t> bytes = valid;
        setU16(bytes, 34, 32);
        setU16(bytes, 32, 8);
        rejected(bytes, "unsupported sample format 32-bit PCM");
    }
    SUBCASE("64-bit float") {
        std::vector<std::uint8_t> bytes = valid;
        setU16(bytes, 20, 3);
        setU16(bytes, 34, 64);
        setU16(bytes, 32, 16);
        rejected(bytes, "unsupported sample format 64-bit float");
    }
    SUBCASE("ADPCM") {
        std::vector<std::uint8_t> bytes = valid;
        setU16(bytes, 20, 2);
        rejected(bytes, "unsupported sample format format tag 2");
    }
    SUBCASE("inconsistent block align") {
        std::vector<std::uint8_t> bytes = valid;
        setU16(bytes, 32, 6);
        rejected(bytes, "inconsistent fmt chunk");
    }
    SUBCASE("not RIFF") {
        std::vector<std::uint8_t> bytes = valid;
        bytes[0] = 'X';
        rejected(bytes, "not a RIFF/WAVE file");
    }
    SUBCASE("truncated data") {
        std::vector<std::uint8_t> bytes = valid;
        bytes.resize(bytes.size() - 3);
        rejected(bytes, "truncated data chunk");
    }
    SUBCASE("missing data chunk") {
        std::vector<std::uint8_t> bytes(valid.begin(), valid.begin() + 36);
        rejected(bytes, "missing data chunk");
    }
    SUBCASE("empty input") {
        rejected({}, "not a RIFF/WAVE file");
    }
}

TEST_CASE("wav readFile reports a missing file") {
    const sixfold::wav::DecodeResult result = sixfold::wav::readFile("/nonexistent/sixfold-test.wav");
    CHECK_FALSE(result.ok());
    CHECK(result.error == "cannot open /nonexistent/sixfold-test.wav");
}
