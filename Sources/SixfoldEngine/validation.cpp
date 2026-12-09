#include "validation.hpp"

#include "channel_map.hpp"

#include <cmath>
#include <vector>

namespace sixfold::engine {

namespace {

constexpr std::uint32_t kAllChannelsMask = (1u << SF_OUTPUT_CHANNELS) - 1u;

bool inRange(float value, float low, float high) {
    return value >= low && value <= high;
}

int32_t validateParameters(const SfRouteConfig& config) {
    if (int32_t result = validateIntensity(config.intensity); result != SF_OK) {
        return result;
    }
    if (int32_t result = validateBassManagement(config.small_mask, config.crossover_hz, config.lfe_gain_db);
        result != SF_OK) {
        return result;
    }
    return validateSafetyMs(config.safety_ms);
}

bool isPresent(const std::optional<DeviceDescription>& device, DeviceId id) {
    return device.has_value() && device->alive && device->id == id;
}

bool hasDuplicateMapEntry(const SfRouteConfig& config) {
    for (int i = 0; i < SF_OUTPUT_CHANNELS; ++i) {
        for (int j = i + 1; j < SF_OUTPUT_CHANNELS; ++j) {
            if (config.output_map[i] == config.output_map[j]) {
                return true;
            }
        }
    }
    return false;
}

bool usedStreamIsFloat32(const DeviceDescription& device, Scope scope, const std::uint32_t* channels,
                         std::size_t count) {
    const std::vector<StreamDescription>& streams = device.streams(scope);
    const std::vector<ChannelLocation> locations = mapChannels(streams);
    for (std::size_t i = 0; i < count; ++i) {
        if (!streams[locations[channels[i]].streamIndex].isLinearFloat32()) {
            return false;
        }
    }
    return true;
}

bool rateRatioSupported(double inputRate, double outputRate) {
    if (!std::isfinite(inputRate) || !std::isfinite(outputRate) || inputRate <= 0.0 || outputRate <= 0.0) {
        return false;
    }
    const double ratio = inputRate / outputRate;
    const double correction = kMaxDriftCorrectionPpm * 1e-6;
    return ratio * (1.0 - correction) >= kMinRateRatio && ratio * (1.0 + correction) <= kMaxRateRatio;
}

}

int32_t validateIntensity(float intensity) {
    return inRange(intensity, 0.0f, 1.0f) ? SF_OK : SF_ERR_INVALID_ARGUMENT;
}

int32_t validateBassManagement(std::uint32_t smallMask, float crossoverHz, float lfeGainDb) {
    if ((smallMask & ~kAllChannelsMask) != 0 || !inRange(crossoverHz, 40.0f, 200.0f) ||
        !inRange(lfeGainDb, -20.0f, 10.0f)) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    return SF_OK;
}

int32_t validateTestTone(int32_t channel) {
    return channel >= -1 && channel < SF_OUTPUT_CHANNELS ? SF_OK : SF_ERR_INVALID_ARGUMENT;
}

int32_t validateSafetyMs(float safetyMs) {
    return inRange(safetyMs, 0.0f, 20.0f) ? SF_OK : SF_ERR_INVALID_ARGUMENT;
}

int32_t validateRoute(const SfRouteConfig* config, const std::optional<DeviceDescription>& input,
                      const std::optional<DeviceDescription>& output) {
    if (config == nullptr) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    if (int32_t result = validateParameters(*config); result != SF_OK) {
        return result;
    }
    if (config->input_device == config->output_device) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    if (!isPresent(input, config->input_device) || !isPresent(output, config->output_device)) {
        return SF_ERR_DEVICE_NOT_FOUND;
    }

    const std::uint32_t inputChannels = input->channelCount(Scope::Input);
    const std::uint32_t outputChannels = output->channelCount(Scope::Output);
    if (config->input_left >= inputChannels || config->input_right >= inputChannels) {
        return SF_ERR_CHANNEL_OUT_OF_RANGE;
    }
    for (std::uint32_t channel : config->output_map) {
        if (channel >= outputChannels) {
            return SF_ERR_CHANNEL_OUT_OF_RANGE;
        }
    }
    if (hasDuplicateMapEntry(*config)) {
        return SF_ERR_INVALID_ARGUMENT;
    }

    const std::uint32_t inputPair[] = {config->input_left, config->input_right};
    if (!usedStreamIsFloat32(*input, Scope::Input, inputPair, 2) ||
        !usedStreamIsFloat32(*output, Scope::Output, config->output_map, SF_OUTPUT_CHANNELS) ||
        !rateRatioSupported(input->nominalRate, output->nominalRate)) {
        return SF_ERR_FORMAT_UNSUPPORTED;
    }
    return SF_OK;
}

}
