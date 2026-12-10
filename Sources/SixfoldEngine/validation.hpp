#pragma once

#include "device_description.hpp"
#include "sixfold_engine.h"

#include <cstdint>
#include <optional>

namespace sixfold::engine {

inline constexpr double kMinRateRatio = 0.25;
inline constexpr double kMaxRateRatio = 4.0;
inline constexpr double kMaxDriftCorrectionPpm = 2000.0;

int32_t validateIntensity(float intensity);
int32_t validateBassManagement(std::uint32_t smallMask, float crossoverHz, float lfeGainDb);
int32_t validateTestTone(int32_t channel);
int32_t validateSafetyMs(float safetyMs);
int32_t validateMode(int32_t mode);
int32_t validateDetectHold(float seconds);

int32_t validateRoute(const SfRouteConfig* config, const std::optional<DeviceDescription>& input,
                      const std::optional<DeviceDescription>& output);

}
