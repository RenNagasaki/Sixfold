#include "doctest/doctest.h"

#include "engine_harness.hpp"

#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <vector>

using namespace sixfold::engine;
using namespace sixfold::engine::test;

namespace {

Pump::Signal dc(std::map<DeviceId, std::vector<float>> levels) {
    return [levels = std::move(levels)](DeviceId device, std::uint32_t channel, std::uint64_t) {
        auto it = levels.find(device);
        return it != levels.end() && channel < it->second.size() ? it->second[channel] : 0.0f;
    };
}

SfRouteConfig passthrough(const Rig& rig) {
    SfRouteConfig c = rig.config();
    c.mode = SF_MODE_PASSTHROUGH;
    c.intensity = 0.0f;
    return c;
}

// Every frame of the last output block of the device equals expected[c] on channel c (within 1e-4 relative).
void checkLastBlock(Rig& rig, DeviceId device, const std::vector<double>& expected) {
    for (std::uint32_t c = 0; c < expected.size(); ++c) {
        CAPTURE(c);
        for (std::uint32_t i = 0; i < kFrames; ++i) {
            if (expected[c] == 0.0) {
                REQUIRE(rig.pump.sample(device, c, i) == 0.0f);
            } else {
                REQUIRE(rig.pump.sample(device, c, i) == doctest::Approx(expected[c]).epsilon(1e-4));
            }
        }
    }
}

}

TEST_CASE("engine add_route primes, runs and remove_route stops and destroys every IOProc and listener") {
    Rig rig;
    const SfRouteId id = rig.add(rig.config());
    CHECK(id == 1);
    CHECK(rig.state(id) == SF_ROUTE_PRIMING);
    REQUIRE(rig.inputProcs(kIn).size() == 1);
    REQUIRE(rig.outputProcs(kOut).size() == 1);
    CHECK(rig.fake.isRunning(rig.inputProcs(kIn)[0]));
    CHECK(rig.fake.isRunning(rig.outputProcs(kOut)[0]));
    CHECK(rig.fake.listeners(kIn).size() == 5);
    CHECK(rig.fake.listeners(kOut).size() == 5);
    CHECK(rig.fake.deviceListListenerCount() == 1);
    SfStats s = rig.stats(id);
    CHECK(s.input_rate == kRate);
    CHECK(s.output_rate == kRate);
    CHECK(s.input_callbacks == 0);
    CHECK(s.last_error == SF_OK);
    CHECK(s.restarts == 0);
    CHECK(s.last_interruption == 0);

    rig.pump.run(20);
    s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.input_callbacks == 20);
    CHECK(s.output_callbacks == 20);
    CHECK(s.input_buffer_frames == kFrames);
    CHECK(s.output_buffer_frames == kFrames);
    CHECK(s.target_fill_frames == 512.0 + 512.0 + 96.0);
    CHECK(s.underruns == 0);
    CHECK(s.ratio == doctest::Approx(1.0).epsilon(1e-3));
    CHECK(s.input_rate_scalar == 1.0);
    const SfOutputStats out = rig.output();
    CHECK(out.routes == 1);
    CHECK(out.running == 1);
    CHECK(out.rate == kRate);
    CHECK(out.buffer_frames == kFrames);
    CHECK(out.lookahead_ms == doctest::Approx(1.5));
    CHECK(out.output_callbacks == 20);

    CHECK(sf_engine_remove_route(rig.engine, id) == SF_OK);
    rig.drain();
    SfStats gone;
    CHECK(sf_engine_get_route_stats(rig.engine, id, &gone) == SF_ERR_ROUTE_NOT_FOUND);
    SfOutputStats noOutput;
    CHECK(sf_engine_get_output_stats(rig.engine, kOutUid.c_str(), &noOutput) == SF_ERR_ROUTE_NOT_FOUND);
    CHECK(rig.fake.ioProcCount() == 0);
    CHECK(rig.fake.listenerCount() == 0);
    CHECK(listenerContextCount(rig.engine) == 0);
    CHECK(sf_engine_remove_route(rig.engine, id) == SF_ERR_ROUTE_NOT_FOUND);
    CHECK(rig.add(rig.config()) == 2);
}

TEST_CASE("engine add_route rejects bad parameters before it looks at devices") {
    Rig rig;
    struct Case {
        const char* name;
        std::function<void(SfRouteConfig&)> change;
    };
    const std::vector<Case> cases = {
        {"intensity above 1", [](SfRouteConfig& c) { c.intensity = 1.5f; }},
        {"crossover below 40", [](SfRouteConfig& c) { c.crossover_hz = 30.0f; }},
        {"lfe gain above 10", [](SfRouteConfig& c) { c.lfe_gain_db = 11.0f; }},
        {"safety above 20", [](SfRouteConfig& c) { c.safety_ms = 25.0f; }},
        {"mode 3", [](SfRouteConfig& c) { c.mode = 3; }},
        {"hold NaN", [](SfRouteConfig& c) { c.detect_hold_sec = std::numeric_limits<float>::quiet_NaN(); }},
        {"duplicate map entry", [](SfRouteConfig& c) { c.output_map[5] = 0; }},
        {"extra on the channel of L", [](SfRouteConfig& c) { c.input_extra[0] = 0; }},
    };
    for (const Case& c : cases) {
        CAPTURE(c.name);
        SfRouteConfig config = rig.config();
        c.change(config);
        SfRouteId id = 77;
        CHECK(sf_engine_add_route(rig.engine, &config, kInUid.c_str(), kOutUid.c_str(), &id) ==
              SF_ERR_INVALID_ARGUMENT);
        CHECK(id == 77);
    }
    const SfRouteConfig config = rig.config();
    SfRouteId id = 0;
    CHECK(sf_engine_add_route(rig.engine, nullptr, kInUid.c_str(), kOutUid.c_str(), &id) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_add_route(rig.engine, &config, nullptr, kOutUid.c_str(), &id) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_add_route(rig.engine, &config, kInUid.c_str(), nullptr, &id) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_add_route(rig.engine, &config, "", kOutUid.c_str(), &id) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_add_route(rig.engine, &config, kInUid.c_str(), "", &id) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_add_route(rig.engine, &config, kInUid.c_str(), kOutUid.c_str(), nullptr) ==
          SF_ERR_INVALID_ARGUMENT);
    SfRouteConfig bad = rig.config();
    bad.intensity = -1.0f;
    CHECK(sf_engine_add_route(rig.engine, &bad, "", "", &id) == SF_ERR_INVALID_ARGUMENT);
    CHECK(rig.fake.callCount(CallKind::CreateIOProc) == 0);
    CHECK(rig.fake.listenerCount() == 0);
}

TEST_CASE("engine add_route accepts routes whose devices are absent or do not fit and reports why they wait") {
    std::vector<DeviceDescription> devices = standardDevices();
    devices.push_back(makeDevice(44, {}, {int16Stream(8)}, kRate, "int16-out"));
    devices.push_back(inputDevice(55, "fast-in", 2, 192000.0));
    devices.push_back(inputDevice(66, "dead-in"));
    devices.push_back(makeDevice(67, {}, {float32Stream(4, true)}, kRate, "quad-out"));
    Rig rig(devices);
    rig.fake.setAlive(66, false);

    struct Case {
        const char* name;
        std::string input;
        std::string output;
        std::function<void(SfRouteConfig&)> change;
        SfRouteState state;
        int32_t error;
    };
    const auto none = [](SfRouteConfig&) {};
    const std::vector<Case> cases = {
        {"unknown input", "absent", kOutUid, none, SF_ROUTE_WAITING_DEVICE, SF_ERR_DEVICE_NOT_FOUND},
        {"unknown output", kInUid, "absent", none, SF_ROUTE_WAITING_DEVICE, SF_ERR_DEVICE_NOT_FOUND},
        {"dead input", "dead-in", kOutUid, none, SF_ROUTE_WAITING_DEVICE, SF_ERR_DEVICE_NOT_FOUND},
        {"input channel beyond the device", kIn2Uid, kOutUid, [](SfRouteConfig& c) { c.input_right = 2; },
         SF_ROUTE_WAITING_FORMAT, SF_ERR_CHANNEL_OUT_OF_RANGE},
        {"output map beyond the device", kInUid, "quad-out", none, SF_ROUTE_WAITING_FORMAT,
         SF_ERR_CHANNEL_OUT_OF_RANGE},
        {"int16 output stream", kInUid, "int16-out", none, SF_ROUTE_WAITING_FORMAT, SF_ERR_FORMAT_UNSUPPORTED},
        {"rate ratio 192k to 48k", "fast-in", kOut2Uid, none, SF_ROUTE_WAITING_FORMAT, SF_ERR_FORMAT_UNSUPPORTED},
    };
    for (const Case& c : cases) {
        CAPTURE(c.name);
        SfRouteConfig config = rig.config();
        c.change(config);
        const SfRouteId id = rig.add(config, c.input, c.output);
        const SfStats s = rig.stats(id);
        CHECK(s.state == c.state);
        CHECK(s.last_error == c.error);
        CHECK(s.input_rate == 0.0);
        CHECK(s.restarts == 0);
        CHECK(s.last_interruption == 0);
    }
    CHECK(rig.inputProcs(kIn2).empty());
    CHECK(rig.inputProcs(55).empty());
}

TEST_CASE("engine rejects a duplicate route key, a ninth route on an output and a different output map") {
    Rig rig;
    const SfRouteConfig config = rig.config();
    rig.add(config, kInUid, kOutUid);
    SfRouteId id = 0;
    CHECK(sf_engine_add_route(rig.engine, &config, kInUid.c_str(), kOutUid.c_str(), &id) == SF_ERR_DUPLICATE_ROUTE);
    rig.add(config, kInUid, kOut2Uid);
    rig.add(config, kOutUid, kInUid);

    SfRouteConfig remapped = rig.config();
    remapped.output_map[0] = 6;
    CHECK(sf_engine_add_route(rig.engine, &remapped, kIn2Uid.c_str(), kOutUid.c_str(), &id) ==
          SF_ERR_OUTPUT_MAP_CONFLICT);

    for (int i = 2; i <= 8; ++i) {
        rig.add(config, "absent-" + std::to_string(i), kOutUid);
    }
    CHECK(rig.output().routes == 8);
    CHECK(sf_engine_add_route(rig.engine, &config, "absent-9", kOutUid.c_str(), &id) == SF_ERR_TOO_MANY_ROUTES);
    CHECK(rig.output().routes == 8);
    CHECK(rig.output(kOut2Uid).routes == 1);
}

TEST_CASE("engine start failures leave the route waiting with SF_ERR_DEVICE_START_FAILED until a retry succeeds") {
    const std::vector<std::pair<const char*, std::function<void(FakeBackend&, bool)>>> failures = {
        {"create input", [](FakeBackend& f, bool on) { on ? f.failCreateIOProc(kIn) : void(); }},
        {"start input", [](FakeBackend& f, bool on) { on ? f.failStart(kIn) : f.clearFailStart(kIn); }},
        {"start output", [](FakeBackend& f, bool on) { on ? f.failStart(kOut) : f.clearFailStart(kOut); }},
        {"listener output", [](FakeBackend& f, bool on) { on ? f.failAddListener(kOut) : void(); }},
    };
    for (const auto& [name, fail] : failures) {
        CAPTURE(name);
        Rig rig;
        fail(rig.fake, true);
        const SfRouteId id = rig.add(rig.config());
        SfStats s = rig.stats(id);
        CHECK(s.state == SF_ROUTE_WAITING_DEVICE);
        CHECK(s.last_error == SF_ERR_DEVICE_START_FAILED);
        CHECK(rig.inputProcs(kIn).empty());
        rig.advance(2.0);
        CHECK(rig.stats(id).state == SF_ROUTE_WAITING_DEVICE);
        CHECK(rig.inputProcs(kIn).empty());
        if (std::string(name).rfind("start", 0) == 0) {
            fail(rig.fake, false);
            rig.advance(1.99);
            CHECK(rig.stats(id).state == SF_ROUTE_WAITING_DEVICE);
            rig.advance(0.01);
            s = rig.stats(id);
            CHECK(s.state == SF_ROUTE_PRIMING);
            CHECK(s.last_error == SF_OK);
            CHECK(s.restarts == 0);
            rig.pump.run(20);
            CHECK(rig.state(id) == SF_ROUTE_RUNNING);
        }
    }
}

TEST_CASE("engine sums two routes on one output at unity, transparent within 1e-4") {
    Rig rig;
    rig.pump.setSignal(dc({{kIn, {0.1f, 0.2f}}, {kIn2, {0.3f, 0.05f}}}));
    const SfRouteId first = rig.add(passthrough(rig), kInUid);
    const SfRouteId second = rig.add(passthrough(rig), kIn2Uid);
    rig.pump.run(30);
    CHECK(rig.state(first) == SF_ROUTE_RUNNING);
    CHECK(rig.state(second) == SF_ROUTE_RUNNING);
    REQUIRE(rig.outputProcs(kOut).size() == 1);
    checkLastBlock(rig, kOut, {0.4, 0.25, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0});
    const SfOutputStats out = rig.output();
    CHECK(out.routes == 2);
    CHECK(out.limiter_engagements == 0);
    CHECK(out.limiter_max_reduction_db == 0.0);
    CHECK(rig.stats(first).output_callbacks == 30);
}

TEST_CASE("engine bus limiter keeps the sum of two loud routes at the ceiling and counts one engagement") {
    Rig rig;
    rig.pump.setSignal(dc({{kIn, {0.7f, 0.1f}}, {kIn2, {0.7f, 0.1f}}}));
    rig.add(passthrough(rig), kInUid);
    rig.add(passthrough(rig), kIn2Uid);
    rig.pump.run(40);
    double peak = 0.0;
    for (std::uint32_t i = 0; i < kFrames; ++i) {
        peak = std::max(peak, static_cast<double>(std::fabs(rig.pump.sample(kOut, 0, i))));
    }
    CHECK(peak <= 0.98855 + 1e-6);
    CHECK(peak == doctest::Approx(0.98855).epsilon(1e-4));
    const SfOutputStats out = rig.output();
    CHECK(out.limiter_engagements == 1);
    CHECK(out.limiter_max_reduction_db == doctest::Approx(20.0 * std::log10(1.4 / 0.98855)).epsilon(0.01));
    MESSAGE("limiter max reduction through the engine: " << out.limiter_max_reduction_db << " dB");
}

TEST_CASE("engine output IOProc writes the six channels to the mapped positions and zeros elsewhere") {
    const DeviceDescription input =
        makeDevice(kIn, {float32Stream(4, true), float32Stream(2, false)}, {float32Stream(2, true)}, kRate, kInUid);
    const DeviceDescription output = makeDevice(
        kOut, {float32Stream(1, true)}, {float32Stream(3, true), float32Stream(3, false), float32Stream(2, true)},
        kRate, kOutUid);
    Rig rig({input, output});
    SfRouteConfig config = rig.config();
    const std::uint32_t map[SF_OUTPUT_CHANNELS] = {7, 0, 4, 2, 5, 1};
    std::copy(std::begin(map), std::end(map), std::begin(config.output_map));
    config.input_left = 5;
    config.input_right = 2;
    config.intensity = 0.0f;
    rig.pump.setSignal([](DeviceId device, std::uint32_t channel, std::uint64_t) {
        return device == kIn ? 0.1f * static_cast<float>(channel + 1) : 0.9f;
    });
    rig.addRunning(config);

    rig.pump.prefill(kOut, 9.0f);
    rig.pump.run(1);
    for (std::uint32_t i = 0; i < kFrames; ++i) {
        REQUIRE(rig.pump.sample(kOut, 7, i) == doctest::Approx(0.6).epsilon(1e-5));
        REQUIRE(rig.pump.sample(kOut, 0, i) == doctest::Approx(0.3).epsilon(1e-5));
        for (std::uint32_t channel : {4u, 2u, 5u, 1u, 3u, 6u}) {
            REQUIRE(rig.pump.sample(kOut, channel, i) == 0.0f);
        }
    }
}

TEST_CASE("engine test tone per output: replaces the whole program and sounds on exactly the mapped channel") {
    const DeviceDescription output = makeDevice(
        kOut, {}, {float32Stream(3, true), float32Stream(3, false), float32Stream(2, true)}, kRate, kOutUid);
    Rig rig({inputDevice(kIn, kInUid), inputDevice(kIn2, kIn2Uid), output});
    SfRouteConfig config = passthrough(rig);
    const std::uint32_t map[SF_OUTPUT_CHANNELS] = {7, 0, 4, 2, 5, 1};
    std::copy(std::begin(map), std::end(map), std::begin(config.output_map));
    rig.pump.setSignal([](DeviceId, std::uint32_t, std::uint64_t frame) { return sine(frame, 300.0, 0.3); });
    rig.addRunning(config, kInUid);
    rig.addRunning(config, kIn2Uid);

    CHECK(sf_engine_set_output_test_tone(rig.engine, kOutUid.c_str(), 6) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_output_test_tone(rig.engine, kOutUid.c_str(), -2) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_output_test_tone(rig.engine, nullptr, 0) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_output_test_tone(rig.engine, "absent", 0) == SF_ERR_ROUTE_NOT_FOUND);
    for (std::int32_t tone = 0; tone < SF_OUTPUT_CHANNELS; ++tone) {
        CAPTURE(tone);
        REQUIRE(sf_engine_set_output_test_tone(rig.engine, kOutUid.c_str(), tone) == SF_OK);
        rig.pump.run(10);
        for (std::uint32_t channel = 0; channel < 8; ++channel) {
            CAPTURE(channel);
            if (channel == map[tone]) {
                CHECK(rig.pump.rms(kOut, channel) == doctest::Approx(0.1).epsilon(0.05));
            } else {
                CHECK(rig.pump.peak(kOut, channel) == 0.0);
            }
        }
    }
    REQUIRE(sf_engine_set_output_test_tone(rig.engine, kOutUid.c_str(), -1) == SF_OK);
    rig.pump.run(10);
    CHECK(rig.pump.peak(kOut, 7) == doctest::Approx(0.6).epsilon(0.02));
    CHECK(rig.pump.peak(kOut, 3) == 0.0);
}

TEST_CASE("engine route setters validate, apply live and report an unknown id") {
    Rig rig;
    rig.pump.setSignal([](DeviceId, std::uint32_t, std::uint64_t frame) { return sine(frame, 1000.0, 0.5); });
    const std::uint32_t centre = 2;
    SfRouteConfig config = rig.config();
    config.intensity = 0.0f;
    const SfRouteId id = rig.addRunning(config);
    rig.pump.run(10);
    CHECK(rig.pump.peak(kOut, centre) == 0.0);
    CHECK(rig.pump.peak(kOut, 0) == doctest::Approx(0.5).epsilon(0.01));

    CHECK(sf_engine_set_route_intensity(rig.engine, id, -0.1f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_route_intensity(rig.engine, id, std::numeric_limits<float>::quiet_NaN()) ==
          SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_route_intensity(rig.engine, 99, 0.5f) == SF_ERR_ROUTE_NOT_FOUND);
    CHECK(sf_engine_set_route_intensity(rig.engine, 99, 2.0f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_route_mode(rig.engine, id, 3) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_route_mode(rig.engine, 99, SF_MODE_UPMIX) == SF_ERR_ROUTE_NOT_FOUND);
    CHECK(sf_engine_set_route_detect_hold(rig.engine, id, 4.9f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_route_detect_hold(rig.engine, 99, 10.0f) == SF_ERR_ROUTE_NOT_FOUND);
    CHECK(sf_engine_set_output_bass_management(rig.engine, kOutUid.c_str(), 0x40, 80.0f, 0.0f) ==
          SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_output_bass_management(rig.engine, "absent", 0, 80.0f, 0.0f) == SF_ERR_ROUTE_NOT_FOUND);
    rig.pump.run(10);
    CHECK(rig.pump.peak(kOut, centre) == 0.0);

    const std::vector<Call> before = rig.fake.calls();
    CHECK(sf_engine_set_route_intensity(rig.engine, id, 1.0f) == SF_OK);
    rig.pump.run(10);
    CHECK(rig.pump.peak(kOut, centre) == doctest::Approx(0.5).epsilon(0.01));
    CHECK(rig.fake.calls() == before);
    CHECK(rig.stats(id).underruns == 0);
}

TEST_CASE("engine bass rule: the first route sets the output's bass, set_output_bass_management changes all") {
    Rig rig;
    rig.pump.setSignal([](DeviceId, std::uint32_t, std::uint64_t frame) { return sine(frame, 30.0, 0.2); });
    const std::uint32_t left = 0;
    const std::uint32_t lfe = 3;
    auto settle = [&rig] {
        rig.pump.run(40);
        return rig.pump.peak(kOut, lfe);
    };
    SfRouteConfig first = passthrough(rig);
    first.mode = SF_MODE_AUTO;
    SfRouteConfig second = first;
    second.small_mask = 0x3;
    rig.addRunning(first, kInUid);
    rig.addRunning(second, kIn2Uid);
    CHECK(settle() == 0.0);
    CHECK(rig.pump.peak(kOut, left) == doctest::Approx(0.4).epsilon(0.02));

    // L = R at 30 Hz, both small, crossover 80 Hz: each route puts L + R on the LFE, the mains lose >= 20 dB.
    REQUIRE(sf_engine_set_output_bass_management(rig.engine, kOutUid.c_str(), 0x3, 80.0f, 0.0f) == SF_OK);
    CHECK(settle() == doctest::Approx(0.8).epsilon(0.12));
    CHECK(rig.pump.peak(kOut, left) < 0.04);
    REQUIRE(sf_engine_set_output_bass_management(rig.engine, kOutUid.c_str(), 0x3, 80.0f, -6.0f) == SF_OK);
    CHECK(settle() == doctest::Approx(0.4).epsilon(0.12));
}

TEST_CASE("engine one input device in two routes to two outputs runs two input IOProcs") {
    Rig rig;
    rig.pump.setSignal(dc({{kIn, {0.25f, 0.125f}}}));
    rig.add(passthrough(rig), kInUid, kOutUid);
    rig.add(passthrough(rig), kInUid, kOut2Uid);
    rig.pump.run(30);
    CHECK(rig.inputProcs(kIn).size() == 2);
    checkLastBlock(rig, kOut, {0.25, 0.125, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0});
    checkLastBlock(rig, kOut2, {0.25, 0.125, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0});
}

TEST_CASE("engine runs a route whose input and output are the same device with two IOProcs on it") {
    const DeviceId duplex = 31;
    Rig rig({makeDevice(duplex, {float32Stream(2, true)}, {float32Stream(8, false)}, kRate, "duplex")});
    rig.pump.setSignal(dc({{duplex, {0.3f, 0.15f}}}));
    const SfRouteId id = rig.add(passthrough(rig), "duplex", "duplex");
    rig.pump.run(30);
    CHECK(rig.state(id) == SF_ROUTE_RUNNING);
    CHECK(rig.inputProcs(duplex).size() == 1);
    CHECK(rig.outputProcs(duplex).size() == 1);
    CHECK(rig.fake.listeners(duplex).size() == 5);
    checkLastBlock(rig, duplex, {0.3, 0.15, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0});
}

TEST_CASE("engine passthrough reads an interleaved 8-channel input and folds 7.1 through a permuted map") {
    bool backs = false;
    Rig rig({makeDevice(kIn, {float32Stream(8, false)}, {}, kRate, kInUid), outputDevice(kOut, kOutUid)});
    rig.pump.setSignal([&backs](DeviceId, std::uint32_t channel, std::uint64_t) {
        return channel < 2 && !backs ? 0.0f : 0.1f * static_cast<float>(channel + 1);
    });
    SfRouteConfig config = rig.config();
    config.input_left = 7;
    config.input_right = 6;
    for (std::uint32_t i = 0; i < SF_INPUT_EXTRA_ROLES; ++i) {
        config.input_extra[i] = 5 - i;
    }
    const SfRouteId id = rig.addRunning(config);
    // The detector needs 2 s of input (188 blocks from the start) plus the 100 ms crossfade.
    rig.pump.run(200);
    checkLastBlock(rig, kOut, {0.8, 0.7, 0.6, 0.5, 0.4, 0.3, 0.0, 0.0});
    SfStats s = rig.stats(id);
    CHECK(s.input_format == SF_FORMAT_5_1);
    CHECK(s.active_mode == SF_ACTIVE_PASSTHROUGH);

    const std::vector<Call> before = rig.fake.calls();
    backs = true;
    // 142 group-active windows of the full attack history, then the 50 ms fold ramp.
    rig.pump.run(160);
    s = rig.stats(id);
    CHECK(s.input_format == SF_FORMAT_7_1);
    // The one switch is the auto crossfade to passthrough after the 2 s attack; the fold adds none.
    CHECK(s.mode_switches == 1);
    const double fold = 0.70710678;
    checkLastBlock(rig, kOut, {0.8, 0.7, 0.6, 0.5, fold * (0.4 + 0.2), fold * (0.3 + 0.1), 0.0, 0.0});
    CHECK(rig.fake.calls() == before);
}

TEST_CASE("engine set_route_mode and set_route_detect_hold apply live without a device stop or start") {
    bool centre = true;
    Rig rig({inputDevice(kIn, kInUid, 6), outputDevice(kOut, kOutUid)});
    rig.pump.setSignal([&centre](DeviceId, std::uint32_t channel, std::uint64_t frame) {
        return channel < 2 ? sine(frame, 1000.0, 0.5) : channel == 2 && centre ? 0.3f : 0.0f;
    });
    SfRouteConfig config = rig.config();
    for (std::uint32_t i = 0; i < 4; ++i) {
        config.input_extra[i] = i + 2;
    }
    config.intensity = 0.0f;
    config.mode = SF_MODE_UPMIX;
    config.detect_hold_sec = 60.0f;
    const SfRouteId id = rig.addRunning(config);
    rig.pump.run(180);
    CHECK(rig.stats(id).input_format == SF_FORMAT_5_1);
    CHECK(rig.stats(id).active_mode == SF_ACTIVE_UPMIX);
    CHECK(rig.pump.peak(kOut, 2) == 0.0);

    const std::vector<Call> before = rig.fake.calls();
    CHECK(sf_engine_set_route_mode(rig.engine, id, SF_MODE_PASSTHROUGH) == SF_OK);
    rig.pump.run(15);
    SfStats s = rig.stats(id);
    CHECK(s.active_mode == SF_ACTIVE_PASSTHROUGH);
    CHECK(s.mode_switches == 1);
    for (std::uint32_t i = 0; i < kFrames; ++i) {
        REQUIRE(rig.pump.sample(kOut, 2, i) == doctest::Approx(0.3).epsilon(1e-4));
    }

    CHECK(sf_engine_set_route_mode(rig.engine, id, SF_MODE_AUTO) == SF_OK);
    CHECK(sf_engine_set_route_detect_hold(rig.engine, id, 5.0f) == SF_OK);
    // 5 s = 468.75 blocks of 512 frames: 450 blocks of release keep 5.1, 470 drop it.
    centre = false;
    rig.pump.run(450);
    CHECK(rig.stats(id).input_format == SF_FORMAT_5_1);
    rig.pump.run(20);
    s = rig.stats(id);
    CHECK(s.input_format == SF_FORMAT_STEREO);
    CHECK(s.active_mode == SF_ACTIVE_UPMIX);
    CHECK(s.mode_switches == 2);
    CHECK(s.underruns == 0);
    CHECK(rig.fake.calls() == before);
}

TEST_CASE("engine route and output meters: pre-sum per route, post-limiter per output, one read behind") {
    Rig rig({makeDevice(kIn, {float32Stream(8, true)}, {}, kRate, kInUid), inputDevice(kIn2, kIn2Uid),
             outputDevice(kOut, kOutUid)});
    rig.pump.setSignal([](DeviceId device, std::uint32_t channel, std::uint64_t) {
        return device == kIn ? 0.1f * static_cast<float>(channel + 1) : (channel == 0 ? 0.25f : 0.0f);
    });
    SfRouteConfig config = passthrough(rig);
    config.input_extra[0] = 6;
    config.input_extra[1] = 2;
    config.input_extra[3] = 7;
    const SfRouteId first = rig.add(config, kInUid);
    const SfRouteId second = rig.add(passthrough(rig), kIn2Uid);
    SfMeters meters;
    std::memset(&meters, 0x7f, sizeof(meters));
    CHECK(sf_engine_get_route_meters(rig.engine, first, &meters) == SF_OK);
    CHECK(meters.input_peak[0] == 0.0f);
    CHECK(sf_engine_get_route_meters(rig.engine, 99, &meters) == SF_ERR_ROUTE_NOT_FOUND);
    CHECK(sf_engine_get_route_meters(rig.engine, first, nullptr) == SF_ERR_INVALID_ARGUMENT);
    SfOutputMeters out;
    CHECK(sf_engine_get_output_meters(rig.engine, kOutUid.c_str(), &out) == SF_OK);
    CHECK(sf_engine_get_output_meters(rig.engine, "absent", &out) == SF_ERR_ROUTE_NOT_FOUND);
    for (int steps : {30, 2}) {
        rig.pump.run(steps);
        CHECK(sf_engine_get_route_meters(rig.engine, first, &meters) == SF_OK);
        CHECK(sf_engine_get_route_meters(rig.engine, second, &meters) == SF_OK);
        CHECK(sf_engine_get_output_meters(rig.engine, kOutUid.c_str(), &out) == SF_OK);
    }
    rig.pump.run(2);
    CHECK(sf_engine_get_route_meters(rig.engine, first, &meters) == SF_OK);
    CHECK(meters.input_peak[0] == doctest::Approx(0.1).epsilon(1e-6));
    CHECK(meters.input_peak[1] == doctest::Approx(0.2).epsilon(1e-6));
    const float expected[SF_INPUT_EXTRA_ROLES] = {0.7f, 0.3f, 0.0f, 0.8f, 0.0f, 0.0f};
    for (std::size_t i = 0; i < SF_INPUT_EXTRA_ROLES; ++i) {
        CAPTURE(i);
        CHECK(meters.input_extra_peak[i] == doctest::Approx(expected[i]).epsilon(1e-6));
    }
    CHECK(meters.output_peak[0] == doctest::Approx(0.1).epsilon(1e-4));
    CHECK(meters.output_peak[2] == doctest::Approx(0.7).epsilon(1e-4));
    CHECK(sf_engine_get_route_meters(rig.engine, second, &meters) == SF_OK);
    CHECK(meters.output_peak[0] == doctest::Approx(0.25).epsilon(1e-4));
    CHECK(meters.output_peak[2] == 0.0f);
    CHECK(sf_engine_get_output_meters(rig.engine, kOutUid.c_str(), &out) == SF_OK);
    CHECK(out.peak[0] == doctest::Approx(0.35).epsilon(1e-4));
    CHECK(out.rms[0] == doctest::Approx(0.35).epsilon(1e-4));
    CHECK(out.peak[2] == doctest::Approx(0.7).epsilon(1e-4));
    CHECK(out.peak[1] == doctest::Approx(0.2).epsilon(1e-4));
}

TEST_CASE("engine input stall is not a stop: one underrun, PRIMING until the input returns") {
    Rig rig;
    rig.pump.setSignal([](DeviceId, std::uint32_t, std::uint64_t frame) { return sine(frame, 1000.0, 0.5); });
    const SfRouteId id = rig.addRunning(rig.config());
    rig.pump.run(10, false, true);
    SfStats s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_PRIMING);
    CHECK(s.underruns == 1);
    CHECK(rig.fake.isRunning(rig.inputProcs(kIn)[0]));
    rig.pump.run(10);
    s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.underruns == 1);
    CHECK(rig.pump.peak(kOut, 0) > 0.1);
}

TEST_CASE("engine output stall is not a stop: the ring fills and overruns grow") {
    Rig rig;
    const SfRouteId id = rig.add(rig.config());
    // Ring capacity 8965 frames: 17 blocks of 512 fit, the 18th is cut short.
    rig.pump.run(17, true, false);
    CHECK(rig.stats(id).overruns == 0);
    rig.pump.run(3, true, false);
    CHECK(rig.stats(id).overruns == 3);
    CHECK(rig.stats(id).state == SF_ROUTE_PRIMING);
}

TEST_CASE("engine counts processor overloads per input device and per output without stopping") {
    Rig rig;
    const SfRouteId first = rig.addRunning(rig.config(), kInUid);
    const SfRouteId second = rig.addRunning(rig.config(), kIn2Uid);
    rig.fake.fire(kIn, PropertyKind::ProcessorOverload);
    rig.fake.fire(kOut, PropertyKind::ProcessorOverload);
    rig.fake.fire(kOut, PropertyKind::ProcessorOverload);
    rig.drain();
    const SfStats a = rig.stats(first);
    const SfStats b = rig.stats(second);
    CHECK(a.state == SF_ROUTE_RUNNING);
    CHECK(a.input_overloads == 1);
    CHECK(b.input_overloads == 0);
    CHECK(a.output_overloads == 2);
    CHECK(b.output_overloads == 2);
    CHECK(rig.output().output_overloads == 2);
}

TEST_CASE("engine counts sample time gaps per side with size and time since the first cycle") {
    Rig rig;
    rig.pump.setSampleTimes(
        kIn, [](std::uint64_t step) -> std::optional<double> {
            return static_cast<double>(step * kFrames) + (step >= 10 ? 512.0 : 0.0);
        },
        nullptr);
    rig.pump.setSampleTimes(
        kOut, nullptr, [](std::uint64_t step) -> std::optional<double> {
            return static_cast<double>(step * kFrames) - (step >= 5 ? 256.0 : 0.0) + (step >= 30 ? 0.5 : 0.0);
        });
    const SfRouteId id = rig.add(rig.config());
    rig.pump.run(40);
    const SfStats s = rig.stats(id);
    CHECK(s.input_discontinuities == 1);
    CHECK(s.last_input_gap_frames == 512.0);
    CHECK(s.last_input_gap_sec == doctest::Approx(10.0 * kFrames / kRate));
    CHECK(s.output_discontinuities == 1);
    CHECK(s.last_output_gap_frames == -256.0);
    CHECK(s.last_output_gap_sec == doctest::Approx(5.0 * kFrames / kRate));
    CHECK(rig.output().output_discontinuities == 1);
}

TEST_CASE("engine smooths an input gap and a cycle without data as seams and fades in after an output gap") {
    Rig rig;
    rig.pump.setSignal([](DeviceId, std::uint32_t, std::uint64_t frame) { return sine(frame, 1000.0, 0.5); });
    rig.pump.setSampleTimes(
        kIn, [](std::uint64_t step) -> std::optional<double> {
            return static_cast<double>(step * kFrames) + (step >= 25 ? 512.0 : 0.0);
        },
        nullptr);
    rig.pump.setSampleTimes(
        kOut, nullptr, [](std::uint64_t step) -> std::optional<double> {
            return static_cast<double>(step * kFrames) + (step >= 35 ? 256.0 : 0.0);
        });
    const SfRouteId id = rig.addRunning(rig.config());
    rig.pump.run(10);
    SfStats s = rig.stats(id);
    CHECK(s.input_seam_fades == 1);
    CHECK(s.output_gap_fades == 0);
    rig.pump.run(10);
    s = rig.stats(id);
    CHECK(s.output_gap_fades == 1);
    rig.pump.runInputWithoutData(kIn);
    rig.pump.run(10);
    s = rig.stats(id);
    CHECK(s.input_seam_fades == 2);
    CHECK(s.input_seams_skipped == 0);
    CHECK(s.underruns == 0);
}
