#include "validation.hpp"

#include "channel_map.hpp"

#include "sixfold/channel_calibration.hpp"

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
    if (int32_t result = validateCalibration(config.output_trim_db, config.output_delay_ms); result != SF_OK) {
        return result;
    }
    if (int32_t result = validateSafetyMs(config.safety_ms); result != SF_OK) {
        return result;
    }
    if (int32_t result = validateMode(config.mode); result != SF_OK) {
        return result;
    }
    return validateDetectHold(config.detect_hold_sec);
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

std::vector<std::uint32_t> wiredInputChannels(const SfRouteConfig& config) {
    std::vector<std::uint32_t> channels{config.input_left, config.input_right};
    for (std::uint32_t channel : config.input_extra) {
        if (channel != SF_CHANNEL_NONE) {
            channels.push_back(channel);
        }
    }
    return channels;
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

int32_t validateCalibration(const float* trimDb, const float* delayMs) {
    using Calibration = sixfold::ChannelCalibration;
    for (int c = 0; c < SF_OUTPUT_CHANNELS; ++c) {
        if (!inRange(trimDb[c], Calibration::kMinTrimDb, Calibration::kMaxTrimDb) ||
            !inRange(delayMs[c], 0.0f, Calibration::kMaxDelayMs)) {
            return SF_ERR_INVALID_ARGUMENT;
        }
    }
    return SF_OK;
}

int32_t validateSafetyMs(float safetyMs) {
    return inRange(safetyMs, 0.0f, 20.0f) ? SF_OK : SF_ERR_INVALID_ARGUMENT;
}

int32_t validateMode(int32_t mode) {
    return mode >= SF_MODE_AUTO && mode <= SF_MODE_PASSTHROUGH ? SF_OK : SF_ERR_INVALID_ARGUMENT;
}

int32_t validateDetectHold(float seconds) {
    return inRange(seconds, 5.0f, 60.0f) ? SF_OK : SF_ERR_INVALID_ARGUMENT;
}

int32_t validateRouteConfig(const SfRouteConfig* config) {
    if (config == nullptr) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    if (int32_t result = validateParameters(*config); result != SF_OK) {
        return result;
    }
    if (hasDuplicateMapEntry(*config)) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    return validateInputRoles(config->input_left, config->input_right, config->input_extra);
}

int32_t validateInputRoles(std::uint32_t left, std::uint32_t right, const std::uint32_t* extra) {
    for (int i = 0; i < SF_INPUT_EXTRA_ROLES; ++i) {
        const std::uint32_t channel = extra[i];
        if (channel == SF_CHANNEL_NONE) {
            continue;
        }
        if (channel == left || channel == right) {
            return SF_ERR_INVALID_ARGUMENT;
        }
        for (int j = i + 1; j < SF_INPUT_EXTRA_ROLES; ++j) {
            if (extra[j] == channel) {
                return SF_ERR_INVALID_ARGUMENT;
            }
        }
    }
    return SF_OK;
}

int32_t validatePresence(const std::optional<DeviceDescription>& device, const std::string& uid) {
    return device.has_value() && device->alive && device->uid == uid ? SF_OK : SF_ERR_DEVICE_NOT_FOUND;
}

int32_t validateInputChannels(const SfRouteConfig& config, const DeviceDescription& input) {
    const std::uint32_t channels = input.channelCount(Scope::Input);
    if (config.input_left >= channels || config.input_right >= channels) {
        return SF_ERR_CHANNEL_OUT_OF_RANGE;
    }
    for (std::uint32_t channel : config.input_extra) {
        if (channel != SF_CHANNEL_NONE && channel >= channels) {
            return SF_ERR_CHANNEL_OUT_OF_RANGE;
        }
    }
    return SF_OK;
}

int32_t validateInputFormat(const SfRouteConfig& config, const DeviceDescription& input) {
    const std::vector<std::uint32_t> used = wiredInputChannels(config);
    return usedStreamIsFloat32(input, Scope::Input, used.data(), used.size()) ? SF_OK : SF_ERR_FORMAT_UNSUPPORTED;
}

int32_t validateOutputChannels(const std::uint32_t* outputMap, const DeviceDescription& output) {
    const std::uint32_t channels = output.channelCount(Scope::Output);
    for (int c = 0; c < SF_OUTPUT_CHANNELS; ++c) {
        if (outputMap[c] >= channels) {
            return SF_ERR_CHANNEL_OUT_OF_RANGE;
        }
    }
    return SF_OK;
}

int32_t validateOutputFormat(const std::uint32_t* outputMap, const DeviceDescription& output) {
    return usedStreamIsFloat32(output, Scope::Output, outputMap, SF_OUTPUT_CHANNELS) ? SF_OK
                                                                                      : SF_ERR_FORMAT_UNSUPPORTED;
}

int32_t validateRateRatio(double inputRate, double outputRate) {
    return rateRatioSupported(inputRate, outputRate) ? SF_OK : SF_ERR_FORMAT_UNSUPPORTED;
}

int32_t validateRoute(const SfRouteConfig* config, const std::string& inputUid, const std::string& outputUid,
                      const std::optional<DeviceDescription>& input, const std::optional<DeviceDescription>& output) {
    if (int32_t result = validateRouteConfig(config); result != SF_OK) {
        return result;
    }
    if (validatePresence(input, inputUid) != SF_OK || validatePresence(output, outputUid) != SF_OK) {
        return SF_ERR_DEVICE_NOT_FOUND;
    }
    if (int32_t result = validateInputChannels(*config, *input); result != SF_OK) {
        return result;
    }
    if (int32_t result = validateOutputChannels(config->output_map, *output); result != SF_OK) {
        return result;
    }
    if (int32_t result = validateInputFormat(*config, *input); result != SF_OK) {
        return result;
    }
    if (int32_t result = validateOutputFormat(config->output_map, *output); result != SF_OK) {
        return result;
    }
    return validateRateRatio(input->nominalRate, output->nominalRate);
}

}
