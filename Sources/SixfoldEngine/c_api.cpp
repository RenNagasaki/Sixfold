#include "coreaudio_backend.hpp"
#include "engine_internal.hpp"
#include "sixfold_engine.h"

#include <cstring>
#include <new>

namespace sixfold::engine {

SixfoldEngine* createWithBackend(std::unique_ptr<DeviceBackend> backend) {
    if (!backend) {
        return nullptr;
    }
    return new (std::nothrow) SixfoldEngine(std::move(backend));
}

void drainEvents(SixfoldEngine* engine) {
    if (engine != nullptr) {
        engine->engine.drainEvents();
    }
}

}

extern "C" {

void sf_route_config_default(SfRouteConfig* config) {
    if (config == nullptr) {
        return;
    }
    std::memset(config, 0, sizeof(*config));
    config->input_left = 0;
    config->input_right = 1;
    for (uint32_t i = 0; i < SF_OUTPUT_CHANNELS; ++i) {
        config->output_map[i] = i;
    }
    config->intensity = 0.5f;
    config->small_mask = 0;
    config->crossover_hz = 80.0f;
    config->lfe_gain_db = 0.0f;
    config->safety_ms = 2.0f;
    for (uint32_t i = 0; i < SF_INPUT_EXTRA_ROLES; ++i) {
        config->input_extra[i] = SF_CHANNEL_NONE;
    }
    config->mode = SF_MODE_AUTO;
    config->detect_hold_sec = 10.0f;
}

SixfoldEngine* sf_engine_create(void) {
    std::unique_ptr<sixfold::engine::DeviceBackend> backend(new (std::nothrow) sixfold::engine::CoreAudioBackend());
    return sixfold::engine::createWithBackend(std::move(backend));
}

void sf_engine_destroy(SixfoldEngine* engine) {
    delete engine;
}

int32_t sf_engine_start(SixfoldEngine* engine, const SfRouteConfig* config) {
    if (engine == nullptr || config == nullptr) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    try {
        return engine->engine.start(*config);
    } catch (const std::bad_alloc&) {
        return SF_ERR_DEVICE_START_FAILED;
    }
}

int32_t sf_engine_stop(SixfoldEngine* engine) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT : engine->engine.stop();
}

int32_t sf_engine_set_intensity(SixfoldEngine* engine, float intensity) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT : engine->engine.setIntensity(intensity);
}

int32_t sf_engine_set_bass_management(SixfoldEngine* engine, uint32_t small_mask, float crossover_hz,
                                      float lfe_gain_db) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT
                             : engine->engine.setBassManagement(small_mask, crossover_hz, lfe_gain_db);
}

int32_t sf_engine_set_test_tone(SixfoldEngine* engine, int32_t channel) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT : engine->engine.setTestTone(channel);
}

int32_t sf_engine_set_mode(SixfoldEngine* engine, int32_t mode) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT : engine->engine.setMode(mode);
}

int32_t sf_engine_set_detect_hold(SixfoldEngine* engine, float seconds) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT : engine->engine.setDetectHold(seconds);
}

int32_t sf_engine_get_stats(SixfoldEngine* engine, SfStats* stats) {
    if (engine == nullptr || stats == nullptr) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    engine->engine.getStats(*stats);
    return SF_OK;
}

int32_t sf_engine_get_meters(SixfoldEngine* engine, SfMeters* meters) {
    if (engine == nullptr || meters == nullptr) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    engine->engine.getMeters(*meters);
    return SF_OK;
}

}
