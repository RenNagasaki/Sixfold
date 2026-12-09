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

TEST_CASE("a new engine reports IDLE with zero stats") {
    SixfoldEngine* engine = sf_engine_create();
    REQUIRE(engine != nullptr);

    SfStats stats;
    stats.state = SF_ROUTE_RUNNING;
    stats.underruns = 5;
    stats.ratio = 1.5;
    CHECK(sf_engine_get_stats(engine, &stats) == SF_OK);
    CHECK(stats.state == SF_ROUTE_IDLE);
    CHECK(stats.underruns == 0);
    CHECK(stats.ratio == 0.0);

    CHECK(sf_engine_get_stats(engine, nullptr) == SF_ERR_INVALID_ARGUMENT);
    sf_engine_destroy(engine);
}

TEST_CASE("functions given a NULL engine return SF_ERR_INVALID_ARGUMENT") {
    SfRouteConfig config;
    sf_route_config_default(&config);
    SfStats stats;
    SfMeters meters;

    CHECK(sf_engine_start(nullptr, &config) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_stop(nullptr) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_intensity(nullptr, 0.5f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_bass_management(nullptr, 0, 80.0f, 0.0f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_test_tone(nullptr, -1) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_get_stats(nullptr, &stats) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_get_meters(nullptr, &meters) == SF_ERR_INVALID_ARGUMENT);
    sf_engine_destroy(nullptr);
}
