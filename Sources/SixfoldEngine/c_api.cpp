#include "coreaudio_backend.hpp"
#include "engine_internal.hpp"
#include "sixfold_engine.h"

#include <cstring>
#include <new>

namespace sixfold::engine {

SixfoldEngine* createWithBackend(std::unique_ptr<DeviceBackend> backend, std::unique_ptr<ControlTimer> timer) {
    if (!backend) {
        return nullptr;
    }
    if (!timer) {
        timer = makeDispatchControlTimer();
        if (!timer) {
            return nullptr;
        }
    }
    try {
        return new SixfoldEngine(std::move(backend), std::move(timer));
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}

void drainEvents(SixfoldEngine* engine) {
    if (engine != nullptr) {
        engine->engine.drainEvents();
    }
}

std::size_t listenerContextCount(SixfoldEngine* engine) {
    return engine == nullptr ? 0 : engine->engine.listenerContexts();
}

IOProcCallback outputCycleCallback() {
    return Engine::outputCycleCallback();
}

void setOutputCycleHook(SixfoldEngine* engine, void (*hook)(void*), void* ctx) {
    if (engine != nullptr) {
        engine->engine.setOutputCycleHook(hook, ctx);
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
    return sixfold::engine::createWithBackend(std::move(backend), sixfold::engine::makeDispatchControlTimer());
}

void sf_engine_destroy(SixfoldEngine* engine) {
    delete engine;
}

int32_t sf_engine_add_route(SixfoldEngine* engine, const SfRouteConfig* config, const char* input_uid,
                            const char* output_uid, SfRouteId* route) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT : engine->engine.addRoute(config, input_uid, output_uid, route);
}

int32_t sf_engine_remove_route(SixfoldEngine* engine, SfRouteId route) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT : engine->engine.removeRoute(route);
}

int32_t sf_engine_set_route_intensity(SixfoldEngine* engine, SfRouteId route, float intensity) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT : engine->engine.setRouteIntensity(route, intensity);
}

int32_t sf_engine_set_route_mode(SixfoldEngine* engine, SfRouteId route, int32_t mode) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT : engine->engine.setRouteMode(route, mode);
}

int32_t sf_engine_set_route_detect_hold(SixfoldEngine* engine, SfRouteId route, float seconds) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT : engine->engine.setRouteDetectHold(route, seconds);
}

int32_t sf_engine_set_route_input_map(SixfoldEngine* engine, SfRouteId route, uint32_t left, uint32_t right,
                                      const uint32_t extra[SF_INPUT_EXTRA_ROLES]) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT : engine->engine.setRouteInputMap(route, left, right, extra);
}

int32_t sf_engine_set_output_bass_management(SixfoldEngine* engine, const char* output_uid, uint32_t small_mask,
                                             float crossover_hz, float lfe_gain_db) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT
                             : engine->engine.setOutputBassManagement(output_uid, small_mask, crossover_hz, lfe_gain_db);
}

int32_t sf_engine_set_output_test_tone(SixfoldEngine* engine, const char* output_uid, int32_t channel) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT : engine->engine.setOutputTestTone(output_uid, channel);
}

int32_t sf_engine_set_output_calibration(SixfoldEngine* engine, const char* output_uid,
                                         const float trim_db[SF_OUTPUT_CHANNELS],
                                         const float delay_ms[SF_OUTPUT_CHANNELS]) {
    return engine == nullptr ? SF_ERR_INVALID_ARGUMENT : engine->engine.setOutputCalibration(output_uid, trim_db, delay_ms);
}

int32_t sf_engine_get_route_stats(SixfoldEngine* engine, SfRouteId route, SfStats* stats) {
    if (engine == nullptr || stats == nullptr) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    return engine->engine.getRouteStats(route, *stats);
}

int32_t sf_engine_get_route_meters(SixfoldEngine* engine, SfRouteId route, SfMeters* meters) {
    if (engine == nullptr || meters == nullptr) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    return engine->engine.getRouteMeters(route, *meters);
}

int32_t sf_engine_get_output_stats(SixfoldEngine* engine, const char* output_uid, SfOutputStats* stats) {
    if (engine == nullptr || stats == nullptr) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    return engine->engine.getOutputStats(output_uid, *stats);
}

int32_t sf_engine_get_output_meters(SixfoldEngine* engine, const char* output_uid, SfOutputMeters* meters) {
    if (engine == nullptr || meters == nullptr) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    return engine->engine.getOutputMeters(output_uid, *meters);
}

}
