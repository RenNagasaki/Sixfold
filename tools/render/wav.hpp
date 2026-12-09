#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sixfold::wav {

enum class SampleFormat { Pcm16, Pcm24, Float32 };

struct Audio {
    std::uint32_t sampleRate = 48000;
    std::vector<std::vector<float>> channels;

    std::size_t frames() const { return channels.empty() ? 0 : channels.front().size(); }
};

struct DecodeResult {
    Audio audio;
    SampleFormat format = SampleFormat::Float32;
    std::string error;

    bool ok() const { return error.empty(); }
};

struct EncodeOptions {
    SampleFormat format = SampleFormat::Float32;
    bool extensible = false;
    std::uint32_t channelMask = 0;
};

// Reads 16/24-bit PCM and 32-bit float, plain or WAVE_FORMAT_EXTENSIBLE; anything else is an error.
DecodeResult decode(const std::vector<std::uint8_t>& bytes);
DecodeResult readFile(const std::string& path);

// PCM samples are clamped to [-1, 1] and rounded to the nearest step.
std::vector<std::uint8_t> encode(const Audio& audio, const EncodeOptions& options);
bool writeFile(const std::string& path, const std::vector<std::uint8_t>& bytes, std::string& error);

}
