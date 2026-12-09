#include "wav.hpp"

#include "sixfold/upmix.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>

namespace {

constexpr std::size_t kBlockFrames = 512;
constexpr std::uint32_t kChannelMask51 = 0x3F;

int usage(const char* message) {
    if (message != nullptr) {
        std::fprintf(stderr, "sixfold-render: %s\n", message);
    }
    std::fprintf(stderr,
                 "usage: sixfold-render [--intensity 0..1] [--small L,R,C,Ls,Rs] [--crossover 40..200] "
                 "in.wav out.wav\n"
                 "  in.wav: stereo, 16/24-bit PCM or 32-bit float\n"
                 "  out.wav: 6 channels L R C LFE Ls Rs, 32-bit float\n");
    return 1;
}

bool parseNumber(const char* text, float min, float max, float& value) {
    char* end = nullptr;
    const float parsed = std::strtof(text, &end);
    if (end == text || *end != '\0' || !(parsed >= min && parsed <= max)) {
        return false;
    }
    value = parsed;
    return true;
}

bool parseSmallMask(const char* text, std::uint32_t& mask) {
    mask = 0;
    for (const char* p = text; *p != '\0';) {
        if (*p == ',' || *p == ' ') {
            ++p;
        } else if (std::strncmp(p, "Ls", 2) == 0) {
            mask |= 1u << sixfold::kChannelLs;
            p += 2;
        } else if (std::strncmp(p, "Rs", 2) == 0) {
            mask |= 1u << sixfold::kChannelRs;
            p += 2;
        } else if (*p == 'L') {
            mask |= 1u << sixfold::kChannelL;
            ++p;
        } else if (*p == 'R') {
            mask |= 1u << sixfold::kChannelR;
            ++p;
        } else if (*p == 'C') {
            mask |= 1u << sixfold::kChannelC;
            ++p;
        } else {
            return false;
        }
    }
    return true;
}

}

int main(int argc, char** argv) {
    sixfold::UpmixParams params;
    const char* inputPath = nullptr;
    const char* outputPath = nullptr;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const bool hasValue = i + 1 < argc;
        if (arg == "--intensity") {
            if (!hasValue || !parseNumber(argv[++i], 0.0f, 1.0f, params.intensity)) {
                return usage("--intensity needs a number from 0 to 1");
            }
        } else if (arg == "--crossover") {
            if (!hasValue || !parseNumber(argv[++i], 40.0f, 200.0f, params.crossoverHz)) {
                return usage("--crossover needs a frequency from 40 to 200 Hz");
            }
        } else if (arg == "--small") {
            if (!hasValue || !parseSmallMask(argv[++i], params.smallMask)) {
                return usage("--small takes channel names out of L R C Ls Rs, for example LR or L,R,C");
            }
        } else if (arg == "-h" || arg == "--help") {
            return usage(nullptr);
        } else if (arg.size() > 1 && arg[0] == '-') {
            return usage(("unknown option " + arg).c_str());
        } else if (inputPath == nullptr) {
            inputPath = argv[i];
        } else if (outputPath == nullptr) {
            outputPath = argv[i];
        } else {
            return usage("too many arguments");
        }
    }
    if (inputPath == nullptr || outputPath == nullptr) {
        return usage("input and output file are required");
    }

    const sixfold::wav::DecodeResult input = sixfold::wav::readFile(inputPath);
    if (!input.ok()) {
        std::fprintf(stderr, "sixfold-render: %s: %s\n", inputPath, input.error.c_str());
        return 1;
    }
    if (input.audio.channels.size() != 2) {
        std::fprintf(stderr, "sixfold-render: %s: %zu channels, only stereo input is supported\n", inputPath,
                     input.audio.channels.size());
        return 1;
    }

    const std::size_t frames = input.audio.frames();
    const std::size_t maxFrames = (std::numeric_limits<std::uint32_t>::max() - 64) / (6 * sizeof(float));
    if (frames > maxFrames) {
        std::fprintf(stderr, "sixfold-render: %s: too long for a 6-channel WAV file\n", inputPath);
        return 1;
    }

    sixfold::wav::Audio output;
    output.sampleRate = input.audio.sampleRate;
    output.channels.assign(sixfold::Upmix::kOutputs, std::vector<float>(frames));

    sixfold::Upmix upmix;
    upmix.setParams(params);
    upmix.prepare(input.audio.sampleRate, kBlockFrames);

    const float* left = input.audio.channels[0].data();
    const float* right = input.audio.channels[1].data();
    for (std::size_t start = 0; start < frames; start += kBlockFrames) {
        const std::size_t count = std::min(kBlockFrames, frames - start);
        float* out[sixfold::Upmix::kOutputs];
        for (std::size_t c = 0; c < sixfold::Upmix::kOutputs; ++c) {
            out[c] = output.channels[c].data() + start;
        }
        upmix.process(left + start, right + start, out, count);
    }

    sixfold::wav::EncodeOptions options;
    options.format = sixfold::wav::SampleFormat::Float32;
    options.extensible = true;
    options.channelMask = kChannelMask51;
    std::string error;
    if (!sixfold::wav::writeFile(outputPath, sixfold::wav::encode(output, options), error)) {
        std::fprintf(stderr, "sixfold-render: %s\n", error.c_str());
        return 1;
    }
    return 0;
}
