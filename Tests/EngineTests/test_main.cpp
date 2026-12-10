#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest/doctest.h"

#include "sixfold_engine.h"

TEST_CASE("sf_route_config_default fills the documented defaults") {
    SfRouteConfig config;
    config.input_device = 42;
    config.intensity = 0.9f;
    config.output_map[3] = 17;
    sf_route_config_default(&config);

    CHECK(config.input_device == 0);
    CHECK(config.output_device == 0);
    CHECK(config.input_left == 0);
    CHECK(config.input_right == 1);
    for (uint32_t i = 0; i < SF_OUTPUT_CHANNELS; ++i) {
        CHECK(config.output_map[i] == i);
    }
    CHECK(config.intensity == 0.5f);
    CHECK(config.small_mask == 0);
    CHECK(config.crossover_hz == 80.0f);
    CHECK(config.lfe_gain_db == 0.0f);
    CHECK(config.safety_ms == 2.0f);
}

TEST_CASE("a new CoreAudio engine has no routes and no outputs") {
    SixfoldEngine* engine = sf_engine_create();
    REQUIRE(engine != nullptr);

    SfStats stats;
    stats.state = SF_ROUTE_RUNNING;
    stats.underruns = 5;
    CHECK(sf_engine_get_route_stats(engine, 1, &stats) == SF_ERR_ROUTE_NOT_FOUND);
    CHECK(stats.underruns == 0);
    SfOutputStats output;
    CHECK(sf_engine_get_output_stats(engine, "no such output", &output) == SF_ERR_ROUTE_NOT_FOUND);
    CHECK(sf_engine_remove_route(engine, 0) == SF_ERR_ROUTE_NOT_FOUND);
    CHECK(sf_engine_get_route_stats(engine, 1, nullptr) == SF_ERR_INVALID_ARGUMENT);
    sf_engine_destroy(engine);
}

TEST_CASE("functions given a NULL engine return SF_ERR_INVALID_ARGUMENT") {
    SfRouteConfig config;
    sf_route_config_default(&config);
    SfStats stats;
    SfMeters meters;
    SfOutputStats outputStats;
    SfOutputMeters outputMeters;
    SfRouteId id = 0;

    CHECK(sf_engine_add_route(nullptr, &config, "in", "out", &id) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_remove_route(nullptr, 1) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_route_intensity(nullptr, 1, 0.5f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_route_mode(nullptr, 1, SF_MODE_AUTO) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_route_detect_hold(nullptr, 1, 10.0f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_output_bass_management(nullptr, "out", 0, 80.0f, 0.0f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_output_test_tone(nullptr, "out", -1) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_get_route_stats(nullptr, 1, &stats) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_get_route_meters(nullptr, 1, &meters) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_get_output_stats(nullptr, "out", &outputStats) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_get_output_meters(nullptr, "out", &outputMeters) == SF_ERR_INVALID_ARGUMENT);
    CHECK(id == 0);
    sf_engine_destroy(nullptr);
}
