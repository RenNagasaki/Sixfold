#pragma once

#include "device_description.hpp"
#include "sixfold_engine.h"

#include <cstdint>
#include <optional>
#include <string>

namespace sixfold::engine {

inline constexpr double kMinRateRatio = 0.25;
inline constexpr double kMaxRateRatio = 4.0;
inline constexpr double kMaxDriftCorrectionPpm = 2000.0;

int32_t validateIntensity(float intensity);
int32_t validateBassManagement(std::uint32_t smallMask, float crossoverHz, float lfeGainDb);
int32_t validateTestTone(int32_t channel);
// SF_OUTPUT_CHANNELS values each: trim -12..+12 dB, delay 0..30 ms; NaN and infinity rejected.
int32_t validateCalibration(const float* trimDb, const float* delayMs);
int32_t validateSafetyMs(float safetyMs);
int32_t validateMode(int32_t mode);
int32_t validateDetectHold(float seconds);

// Device independent: parameter ranges, then output map duplicates, then input role duplicates.
int32_t validateRouteConfig(const SfRouteConfig* config);
// Extras (SF_INPUT_EXTRA_ROLES entries) equal to L, R or another extra; L == R is allowed.
int32_t validateInputRoles(std::uint32_t left, std::uint32_t right, const std::uint32_t* extra);

// SF_ERR_DEVICE_NOT_FOUND unless the device exists, is alive and carries the UID.
int32_t validatePresence(const std::optional<DeviceDescription>& device, const std::string& uid);
// Channel range, then float32 for every wired input role.
int32_t validateInputChannels(const SfRouteConfig& config, const DeviceDescription& input);
int32_t validateInputFormat(const SfRouteConfig& config, const DeviceDescription& input);
// Channel range, then float32 for every mapped output channel.
int32_t validateOutputChannels(const std::uint32_t* outputMap, const DeviceDescription& output);
int32_t validateOutputFormat(const std::uint32_t* outputMap, const DeviceDescription& output);
int32_t validateRateRatio(double inputRate, double outputRate);

// First failure wins: config, presence of both devices, input range, output range, input format,
// output format, rate ratio. Input and output may be the same device.
int32_t validateRoute(const SfRouteConfig* config, const std::string& inputUid, const std::string& outputUid,
                      const std::optional<DeviceDescription>& input, const std::optional<DeviceDescription>& output);

}
