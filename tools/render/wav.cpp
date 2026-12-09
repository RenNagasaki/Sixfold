#include "wav.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>

namespace sixfold::wav {

namespace {

constexpr std::uint16_t kFormatPcm = 1;
constexpr std::uint16_t kFormatFloat = 3;
constexpr std::uint16_t kFormatExtensible = 0xFFFE;
constexpr std::uint8_t kSubformatTail[14] = {0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80,
                                             0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};

std::uint16_t readU16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0] | (p[1] << 8));
}

std::uint32_t readU32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

void putU16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>(v >> 8));
}

void putU32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int shift = 0; shift < 32; shift += 8) {
        out.push_back(static_cast<std::uint8_t>((v >> shift) & 0xFF));
    }
}

void putTag(std::vector<std::uint8_t>& out, const char* tag) {
    out.insert(out.end(), tag, tag + 4);
}

DecodeResult failure(std::string message) {
    DecodeResult result;
    result.error = std::move(message);
    return result;
}

std::string describe(std::uint16_t tag, std::uint16_t bits) {
    const char* kind = tag == kFormatPcm ? "PCM" : tag == kFormatFloat ? "float" : nullptr;
    if (kind == nullptr) {
        return "format tag " + std::to_string(tag);
    }
    return std::to_string(bits) + "-bit " + kind;
}

std::size_t bytesPerSample(SampleFormat format) {
    return format == SampleFormat::Pcm16 ? 2 : format == SampleFormat::Pcm24 ? 3 : 4;
}

std::int32_t quantize(float x, double scale, std::int32_t max) {
    const double clamped = std::clamp(static_cast<double>(x), -1.0, 1.0);
    const double rounded = std::nearbyint(clamped * scale);
    return static_cast<std::int32_t>(std::clamp(rounded, -scale, static_cast<double>(max)));
}

}

DecodeResult decode(const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
        return failure("not a RIFF/WAVE file");
    }

    bool haveFormat = false;
    std::uint16_t tag = 0;
    std::uint16_t channels = 0;
    std::uint32_t sampleRate = 0;
    std::uint16_t blockAlign = 0;
    std::uint16_t bits = 0;
    const std::uint8_t* data = nullptr;
    std::size_t dataSize = 0;

    std::size_t pos = 12;
    while (pos + 8 <= bytes.size()) {
        const std::uint8_t* chunk = bytes.data() + pos;
        const std::size_t size = readU32(chunk + 4);
        const std::size_t available = bytes.size() - pos - 8;
        if (std::memcmp(chunk, "fmt ", 4) == 0) {
            if (size < 16 || size > available) {
                return failure("malformed fmt chunk");
            }
            tag = readU16(chunk + 8);
            channels = readU16(chunk + 10);
            sampleRate = readU32(chunk + 12);
            blockAlign = readU16(chunk + 20);
            bits = readU16(chunk + 22);
            if (tag == kFormatExtensible) {
                if (size < 40 || std::memcmp(chunk + 34, kSubformatTail, sizeof(kSubformatTail)) != 0) {
                    return failure("unsupported WAVE_FORMAT_EXTENSIBLE subformat");
                }
                if (readU16(chunk + 26) != bits) {
                    return failure("unsupported: valid bits differ from the container size");
                }
                tag = readU16(chunk + 32);
            }
            haveFormat = true;
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            if (size > available) {
                return failure("truncated data chunk");
            }
            data = chunk + 8;
            dataSize = size;
        }
        pos += 8 + size + (size & 1);
    }

    if (!haveFormat) {
        return failure("missing fmt chunk");
    }
    if (data == nullptr) {
        return failure("missing data chunk");
    }

    DecodeResult result;
    if (tag == kFormatPcm && bits == 16) {
        result.format = SampleFormat::Pcm16;
    } else if (tag == kFormatPcm && bits == 24) {
        result.format = SampleFormat::Pcm24;
    } else if (tag == kFormatFloat && bits == 32) {
        result.format = SampleFormat::Float32;
    } else {
        return failure("unsupported sample format " + describe(tag, bits) +
                       " (supported: 16-bit PCM, 24-bit PCM, 32-bit float)");
    }
    const std::size_t sampleBytes = bytesPerSample(result.format);
    if (channels == 0 || sampleRate == 0 || blockAlign != channels * sampleBytes) {
        return failure("inconsistent fmt chunk (channels, sample rate or block align)");
    }

    const std::size_t frames = dataSize / blockAlign;
    result.audio.sampleRate = sampleRate;
    result.audio.channels.assign(channels, std::vector<float>(frames));
    for (std::size_t f = 0; f < frames; ++f) {
        for (std::size_t c = 0; c < channels; ++c) {
            const std::uint8_t* p = data + f * blockAlign + c * sampleBytes;
            float value = 0.0f;
            switch (result.format) {
            case SampleFormat::Pcm16:
                value = static_cast<float>(static_cast<std::int16_t>(readU16(p))) / 32768.0f;
                break;
            case SampleFormat::Pcm24: {
                std::uint32_t raw = static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
                                    (static_cast<std::uint32_t>(p[2]) << 16);
                const std::int32_t signedValue =
                    static_cast<std::int32_t>(raw & 0x800000u ? raw | 0xFF000000u : raw);
                value = static_cast<float>(signedValue) / 8388608.0f;
                break;
            }
            case SampleFormat::Float32: {
                const std::uint32_t raw = readU32(p);
                std::memcpy(&value, &raw, sizeof(value));
                break;
            }
            }
            result.audio.channels[c][f] = value;
        }
    }
    return result;
}

DecodeResult readFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return failure("cannot open " + path);
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return decode(bytes);
}

std::vector<std::uint8_t> encode(const Audio& audio, const EncodeOptions& options) {
    const std::uint16_t channels = static_cast<std::uint16_t>(audio.channels.size());
    const std::size_t frames = audio.frames();
    const std::uint16_t sampleBytes = static_cast<std::uint16_t>(bytesPerSample(options.format));
    const std::uint16_t bits = static_cast<std::uint16_t>(sampleBytes * 8);
    const std::uint16_t blockAlign = static_cast<std::uint16_t>(channels * sampleBytes);
    const std::uint32_t dataSize = static_cast<std::uint32_t>(frames * blockAlign);
    const std::uint16_t baseTag = options.format == SampleFormat::Float32 ? kFormatFloat : kFormatPcm;
    const std::uint32_t formatSize = options.extensible ? 40 : 16;
    const std::uint32_t padding = dataSize & 1u;

    std::vector<std::uint8_t> out;
    out.reserve(44 + 24 + dataSize + padding);
    putTag(out, "RIFF");
    putU32(out, 4 + 8 + formatSize + 8 + dataSize + padding);
    putTag(out, "WAVE");
    putTag(out, "fmt ");
    putU32(out, formatSize);
    putU16(out, options.extensible ? kFormatExtensible : baseTag);
    putU16(out, channels);
    putU32(out, audio.sampleRate);
    putU32(out, audio.sampleRate * blockAlign);
    putU16(out, blockAlign);
    putU16(out, bits);
    if (options.extensible) {
        putU16(out, 22);
        putU16(out, bits);
        putU32(out, options.channelMask);
        putU16(out, baseTag);
        out.insert(out.end(), std::begin(kSubformatTail), std::end(kSubformatTail));
    }
    putTag(out, "data");
    putU32(out, dataSize);
    for (std::size_t f = 0; f < frames; ++f) {
        for (std::size_t c = 0; c < channels; ++c) {
            const float x = audio.channels[c][f];
            switch (options.format) {
            case SampleFormat::Pcm16:
                putU16(out, static_cast<std::uint16_t>(quantize(x, 32768.0, 32767)));
                break;
            case SampleFormat::Pcm24: {
                const std::uint32_t v = static_cast<std::uint32_t>(quantize(x, 8388608.0, 8388607));
                out.push_back(static_cast<std::uint8_t>(v & 0xFF));
                out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
                out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
                break;
            }
            case SampleFormat::Float32: {
                std::uint32_t raw = 0;
                std::memcpy(&raw, &x, sizeof(raw));
                putU32(out, raw);
                break;
            }
            }
        }
    }
    if (padding != 0) {
        out.push_back(0);
    }
    return out;
}

bool writeFile(const std::string& path, const std::vector<std::uint8_t>& bytes, std::string& error) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        error = "cannot create " + path;
        return false;
    }
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file) {
        error = "cannot write " + path;
        return false;
    }
    return true;
}

}
