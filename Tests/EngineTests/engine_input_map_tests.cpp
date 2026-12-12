#include "doctest/doctest.h"

#include "engine_harness.hpp"

#include <array>
#include <cstring>
#include <vector>

using namespace sixfold::engine;
using namespace sixfold::engine::test;

namespace {

constexpr std::uint32_t kNone = SF_CHANNEL_NONE;
constexpr DeviceId kReturned = 14;
using Extras = std::array<std::uint32_t, SF_INPUT_EXTRA_ROLES>;

constexpr Extras kNoExtras = {kNone, kNone, kNone, kNone, kNone, kNone};

// Channel c of the input carries 0.1 * (c + 1) as DC.
float level(std::uint32_t channel) {
    return 0.1f * static_cast<float>(channel + 1);
}

Pump::Signal channelLevels() {
    return [](DeviceId device, std::uint32_t channel, std::uint64_t) {
        return device == kIn || device == kReturned ? level(channel) : 0.0f;
    };
}

std::vector<DeviceDescription> sixChannelInput() {
    return {inputDevice(kIn, kInUid, 6), outputDevice(kOut, kOutUid)};
}

SfRouteConfig passthrough(const Rig& rig) {
    SfRouteConfig c = rig.config();
    c.mode = SF_MODE_PASSTHROUGH;
    c.intensity = 0.0f;
    return c;
}

int32_t setMap(Rig& rig, SfRouteId id, std::uint32_t left, std::uint32_t right, const Extras& extras) {
    return sf_engine_set_route_input_map(rig.engine, id, left, right, extras.data());
}

// Meters are one read behind: the first read closes the window that the second read returns.
SfMeters freshMeters(Rig& rig, SfRouteId id) {
    SfMeters meters;
    REQUIRE(sf_engine_get_route_meters(rig.engine, id, &meters) == SF_OK);
    rig.pump.run(2);
    REQUIRE(sf_engine_get_route_meters(rig.engine, id, &meters) == SF_OK);
    rig.pump.run(2);
    REQUIRE(sf_engine_get_route_meters(rig.engine, id, &meters) == SF_OK);
    return meters;
}

void checkLeftRight(Rig& rig, double left, double right) {
    for (std::uint32_t i = 0; i < kFrames; ++i) {
        REQUIRE(rig.pump.sample(kOut, 0, i) == doctest::Approx(left).epsilon(1e-4));
        REQUIRE(rig.pump.sample(kOut, 1, i) == doctest::Approx(right).epsilon(1e-4));
    }
}

}

TEST_CASE("engine set_route_input_map: role errors first, then an unknown id") {
    Rig rig(sixChannelInput());
    const SfRouteId id = rig.addRunning(passthrough(rig));

    CHECK(sf_engine_set_route_input_map(nullptr, id, 0, 1, nullptr) == SF_ERR_INVALID_ARGUMENT);
    CHECK(setMap(rig, 99, 0, 1, {0, kNone, kNone, kNone, kNone, kNone}) == SF_ERR_INVALID_ARGUMENT);
    CHECK(setMap(rig, 99, 0, 1, {kNone, 1, kNone, kNone, kNone, kNone}) == SF_ERR_INVALID_ARGUMENT);
    CHECK(setMap(rig, 99, 0, 1, {2, kNone, kNone, kNone, kNone, 2}) == SF_ERR_INVALID_ARGUMENT);
    CHECK(setMap(rig, id, 3, 3, {3, kNone, kNone, kNone, kNone, kNone}) == SF_ERR_INVALID_ARGUMENT);
    CHECK(setMap(rig, 99, 0, 1, {2, 3, 4, 5, kNone, kNone}) == SF_ERR_ROUTE_NOT_FOUND);
    CHECK(sf_engine_set_route_input_map(rig.engine, 99, 0, 1, nullptr) == SF_ERR_ROUTE_NOT_FOUND);
    CHECK(setMap(rig, 0, 0, 0, kNoExtras) == SF_ERR_ROUTE_NOT_FOUND);

    SfStats s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.restarts == 0);
}

TEST_CASE("engine set_route_input_map with the stored roles changes nothing on the devices") {
    Rig rig(sixChannelInput());
    SfRouteConfig config = passthrough(rig);
    config.input_extra[0] = 2;
    const SfRouteId id = rig.addRunning(config);
    const SfRouteId plain = rig.add(passthrough(rig), kInUid, "absent");
    const std::vector<Call> before = rig.fake.calls();

    CHECK(setMap(rig, id, 0, 1, {2, kNone, kNone, kNone, kNone, kNone}) == SF_OK);
    CHECK(sf_engine_set_route_input_map(rig.engine, plain, 0, 1, nullptr) == SF_OK);
    CHECK(rig.fake.calls() == before);
    CHECK(rig.state(id) == SF_ROUTE_RUNNING);
}

TEST_CASE("engine set_route_input_map rebuilds a running route: new extras metered, no restart counted") {
    Rig rig(sixChannelInput());
    rig.pump.setSignal(channelLevels());
    const SfRouteId id = rig.addRunning(passthrough(rig));
    const IOProcHandle old = rig.inputProcs(kIn).at(0);
    SfMeters meters = freshMeters(rig, id);
    REQUIRE(meters.input_extra_peak[0] == 0.0f);
    REQUIRE(rig.pump.peak(kOut, 2) == 0.0);
    const std::uint64_t callbacks = rig.stats(id).input_callbacks;

    rig.whileCycling([&] { REQUIRE(setMap(rig, id, 0, 1, {2, 3, kNone, kNone, kNone, kNone}) == SF_OK); });
    const std::vector<IOProcHandle> procs = rig.inputProcs(kIn);
    REQUIRE(procs.size() == 1);
    CHECK(procs[0] != old);
    CHECK(callsOn(rig.fake, CallKind::DestroyIOProc, old) == 1);
    rig.pump.run(20);

    const SfStats s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.restarts == 0);
    CHECK(s.last_interruption == 0);
    CHECK(s.last_error == SF_OK);
    CHECK(s.input_callbacks >= callbacks + 20);
    meters = freshMeters(rig, id);
    CHECK(meters.input_peak[0] == doctest::Approx(level(0)).epsilon(1e-6));
    CHECK(meters.input_peak[1] == doctest::Approx(level(1)).epsilon(1e-6));
    const float expected[SF_INPUT_EXTRA_ROLES] = {level(2), level(3), 0.0f, 0.0f, 0.0f, 0.0f};
    for (std::size_t i = 0; i < SF_INPUT_EXTRA_ROLES; ++i) {
        CAPTURE(i);
        CHECK(meters.input_extra_peak[i] == doctest::Approx(expected[i]).epsilon(1e-6));
    }
    CHECK(rig.pump.peak(kOut, 2) == doctest::Approx(level(2)).epsilon(1e-4));
    CHECK(rig.pump.peak(kOut, 3) == doctest::Approx(level(3)).epsilon(1e-4));
}

TEST_CASE("engine set_route_input_map on a running route whose input is gone but not yet processed waits") {
    Rig rig(sixChannelInput());
    rig.pump.setSignal(channelLevels());
    const SfRouteId id = rig.addRunning(passthrough(rig));
    rig.fake.holdEvents(true);
    rig.removeDevice(kIn);

    rig.whileCycling([&] { REQUIRE(setMap(rig, id, 4, 5, kNoExtras) == SF_OK); });
    SfStats s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_WAITING_DEVICE);
    CHECK(s.last_error == SF_ERR_DEVICE_NOT_FOUND);
    CHECK(s.restarts == 0);
    CHECK(s.last_interruption == 0);
    CHECK(rig.fake.ioProcs(kIn).empty());

    rig.fake.holdEvents(false);
    REQUIRE(rig.fake.releaseHeldEvents() == 1);
    rig.drain();
    s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_WAITING_DEVICE);
    CHECK(s.restarts == 0);
    CHECK(s.last_interruption == 0);

    rig.addDevice(inputDevice(kReturned, kInUid, 6));
    rig.drain();
    rig.pump.run(20);
    s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.restarts == 0);
    CHECK(s.last_interruption == 0);
    CHECK(s.last_error == SF_OK);
    checkLeftRight(rig, level(4), level(5));
}

TEST_CASE("engine set_route_input_map with a role beyond the running device waits for the format") {
    Rig rig(sixChannelInput());
    rig.pump.setSignal(channelLevels());
    const SfRouteId id = rig.addRunning(passthrough(rig));

    rig.whileCycling([&] { REQUIRE(setMap(rig, id, 0, 6, kNoExtras) == SF_OK); });
    SfStats s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_WAITING_FORMAT);
    CHECK(s.last_error == SF_ERR_CHANNEL_OUT_OF_RANGE);
    CHECK(s.last_interruption == 0);
    CHECK(rig.inputProcs(kIn).empty());

    REQUIRE(setMap(rig, id, 0, 5, kNoExtras) == SF_OK);
    CHECK(rig.state(id) == SF_ROUTE_WAITING_FORMAT);
    rig.advance(2.0);
    rig.pump.run(20);
    s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.restarts == 0);
    checkLeftRight(rig, level(0), level(5));
}

TEST_CASE("engine set_route_input_map on a waiting route only stores the roles for its start") {
    Rig rig({outputDevice(kOut, kOutUid)});
    rig.pump.setSignal(channelLevels());
    const SfRouteId id = rig.add(passthrough(rig));
    REQUIRE(rig.state(id) == SF_ROUTE_WAITING_DEVICE);
    const std::vector<Call> before = rig.fake.calls();

    REQUIRE(setMap(rig, id, 3, 2, {kNone, kNone, 4, 5, kNone, kNone}) == SF_OK);
    CHECK(rig.fake.calls() == before);
    CHECK(rig.state(id) == SF_ROUTE_WAITING_DEVICE);

    rig.addDevice(inputDevice(kIn, kInUid, 6));
    rig.drain();
    rig.pump.run(20);
    const SfStats s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.restarts == 0);
    checkLeftRight(rig, level(3), level(2));
    CHECK(rig.pump.peak(kOut, 4) == doctest::Approx(level(4)).epsilon(1e-4));
    CHECK(rig.pump.peak(kOut, 5) == doctest::Approx(level(5)).epsilon(1e-4));
}

TEST_CASE("engine the input map set live survives a later format-event restart") {
    Rig rig(sixChannelInput());
    rig.pump.setSignal(channelLevels());
    const SfRouteId id = rig.addRunning(passthrough(rig));
    rig.whileCycling([&] { REQUIRE(setMap(rig, id, 2, 3, kNoExtras) == SF_OK); });
    rig.pump.run(20);
    checkLeftRight(rig, level(2), level(3));

    REQUIRE(rig.fake.fire(kIn, PropertyKind::NominalRate) == 1);
    rig.drain();
    rig.advance(0.2);
    rig.pump.run(20);
    const SfStats s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.restarts == 1);
    CHECK(s.last_interruption == SF_ROUTE_STOPPED_FORMAT_CHANGED);
    checkLeftRight(rig, level(2), level(3));
}

TEST_CASE("engine input_signal_cycles counts cycles with a non-zero sample on a wired role") {
    SUBCASE("all-zero input counts nothing") {
        Rig rig(sixChannelInput());
        const SfRouteId id = rig.addRunning(passthrough(rig));
        rig.pump.run(10);
        const SfStats s = rig.stats(id);
        CHECK(s.input_callbacks == 30);
        CHECK(s.input_signal_cycles == 0);
    }
    SUBCASE("signal only on an unwired channel counts nothing") {
        Rig rig(sixChannelInput());
        rig.pump.setSignal([](DeviceId, std::uint32_t channel, std::uint64_t) { return channel == 4 ? 0.5f : 0.0f; });
        SfRouteConfig config = passthrough(rig);
        config.input_extra[0] = 2;
        const SfRouteId id = rig.addRunning(config);
        rig.pump.run(10);
        const SfStats s = rig.stats(id);
        CHECK(s.input_callbacks == 30);
        CHECK(s.input_signal_cycles == 0);
    }
    SUBCASE("signal on L counts every cycle, also across a restart") {
        Rig rig(sixChannelInput());
        rig.pump.setSignal([](DeviceId, std::uint32_t channel, std::uint64_t frame) {
            return channel == 0 && frame % kFrames == kFrames - 1 ? 1e-6f : 0.0f;
        });
        const SfRouteId id = rig.addRunning(passthrough(rig));
        rig.pump.run(10);
        SfStats s = rig.stats(id);
        CHECK(s.input_callbacks == 30);
        CHECK(s.input_signal_cycles == 30);

        REQUIRE(rig.fake.fire(kIn, PropertyKind::StreamFormat) == 1);
        rig.drain();
        rig.pump.run(3);
        CHECK(rig.stats(id).input_signal_cycles == 30);
        rig.advance(0.2);
        rig.pump.run(20);
        s = rig.stats(id);
        REQUIRE(s.restarts == 1);
        CHECK(s.input_callbacks == 50);
        CHECK(s.input_signal_cycles == 50);
    }
}
