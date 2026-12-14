#include "doctest/doctest.h"

#include "../CoreTests/alloc_counter.hpp"
#include "engine_harness.hpp"

#include <atomic>
#include <chrono>
#include <cmath>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace sixfold::engine;
using namespace sixfold::engine::test;

namespace {

constexpr DeviceId kIn3 = 13;
const std::string kIn3Uid = "in3";

SfRouteConfig passthroughConfig() {
    SfRouteConfig c;
    sf_route_config_default(&c);
    c.mode = SF_MODE_PASSTHROUGH;
    c.intensity = 0.0f;
    return c;
}

std::vector<DeviceDescription> threeInputs() {
    std::vector<DeviceDescription> devices = standardDevices();
    devices.push_back(inputDevice(kIn3, kIn3Uid));
    return devices;
}

Pump::Signal twoSines() {
    return [](DeviceId device, std::uint32_t channel, std::uint64_t frame) {
        if (device == kIn) {
            return sine(frame, channel == 0 ? 440.0 : 660.0, 0.3);
        }
        if (device == kIn2) {
            return sine(frame, channel == 0 ? 550.0 : 770.0, 0.3);
        }
        return 0.0f;
    };
}

void formatEvent(Rig& rig, DeviceId device, PropertyKind kind = PropertyKind::NominalRate) {
    REQUIRE(rig.fake.fire(device, kind) == 1);
    rig.drain();
}

std::size_t createdOn(const FakeBackend& fake, DeviceId device) {
    std::size_t count = 0;
    for (const Call& call : fake.calls()) {
        count += call.kind == CallKind::CreateIOProc && call.device == device ? 1 : 0;
    }
    return count;
}

double maxDifference(const std::vector<float>& a, const std::vector<float>& b) {
    REQUIRE(a.size() == b.size());
    double d = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        d = std::max(d, static_cast<double>(std::fabs(a[i] - b[i])));
    }
    return d;
}

}

TEST_CASE("engine adding and removing a third route leaves two running routes click-free on the shared output") {
    Rig rig(threeInputs());
    Rig reference(threeInputs());
    for (Rig* r : {&rig, &reference}) {
        r->pump.setSignal(twoSines());
        r->add(passthroughConfig(), kInUid);
        r->add(passthroughConfig(), kIn2Uid);
    }
    std::vector<float> left;
    std::vector<float> right;
    std::vector<float> refLeft;
    std::vector<float> refRight;
    rig.pump.record(kOut, 0, &left);
    rig.pump.record(kOut, 1, &right);
    reference.pump.record(kOut, 0, &refLeft);
    reference.pump.record(kOut, 1, &refRight);
    rig.pump.run(30);
    const IOProcHandle output = rig.outputProcs(kOut).at(0);

    const SfRouteId third = rig.add(passthroughConfig(), kIn3Uid);
    rig.pump.run(30);
    CHECK(rig.state(third) == SF_ROUTE_RUNNING);
    CHECK(rig.output().routes == 3);
    rig.whileCycling([&] { REQUIRE(sf_engine_remove_route(rig.engine, third) == SF_OK); });
    rig.pump.run(10);
    reference.pump.run(static_cast<int>(rig.pump.steps()));

    const double clickLeft = maxDifference(left, refLeft);
    const double clickRight = maxDifference(right, refRight);
    MESSAGE("click metric, add and remove of a third route: L " << clickLeft << ", R " << clickRight);
    CHECK(clickLeft <= kClickLimit);
    CHECK(clickRight <= kClickLimit);
    CHECK(rig.output().routes == 2);
    CHECK(rig.outputProcs(kOut) == std::vector<IOProcHandle>{output});
    CHECK(callsOn(rig.fake, CallKind::Stop, output) == 0);
    CHECK(callsOn(rig.fake, CallKind::DestroyIOProc, output) == 0);
    CHECK(rig.inputProcs(kIn3).empty());
}

TEST_CASE("engine removing the last route fades program, limiter tail and tone out, then ends the output IOProc") {
    Rig rig;
    rig.pump.setSignal(twoSines());
    const SfRouteId id = rig.addRunning(passthroughConfig());
    REQUIRE(sf_engine_set_output_test_tone(rig.engine, kOutUid.c_str(), 2) == SF_OK);
    REQUIRE(sf_engine_set_output_test_tone(rig.engine, kOutUid.c_str(), -1) == SF_OK);
    rig.pump.run(5);
    REQUIRE(rig.pump.peak(kOut, 0) > 0.25);
    REQUIRE(sf_engine_set_output_test_tone(rig.engine, kOutUid.c_str(), 2) == SF_OK);
    rig.pump.run(5);
    REQUIRE(rig.pump.rms(kOut, 2) > 0.05);
    const IOProcHandle output = rig.outputProcs(kOut).at(0);

    std::vector<std::vector<float>> written(8);
    for (std::uint32_t c = 0; c < 8; ++c) {
        rig.pump.record(kOut, c, &written[c]);
    }
    rig.whileCycling([&] { REQUIRE(sf_engine_remove_route(rig.engine, id) == SF_OK); });

    for (std::uint32_t c = 0; c < 8; ++c) {
        CAPTURE(c);
        REQUIRE(written[c].size() >= 16);
        for (std::size_t i = written[c].size() - 16; i < written[c].size(); ++i) {
            CHECK(std::fabs(written[c][i]) < kClickLimit);
        }
        CHECK(written[c].back() == 0.0f);
    }
    CHECK(callsOn(rig.fake, CallKind::Stop, output) == 1);
    CHECK(callsOn(rig.fake, CallKind::DestroyIOProc, output) == 1);
    CHECK(rig.fake.ioProcCount() == 0);
    SfOutputStats gone;
    CHECK(sf_engine_get_output_stats(rig.engine, kOutUid.c_str(), &gone) == SF_ERR_ROUTE_NOT_FOUND);
}

TEST_CASE("engine hot-plug of an input: that route waits, the other keeps playing, a new id with the UID restarts it") {
    Rig rig;
    rig.pump.setSignal([](DeviceId device, std::uint32_t channel, std::uint64_t) {
        return channel == 0 ? (device == kIn2 ? 0.25f : 0.1f) : 0.0f;
    });
    const SfRouteId lost = rig.addRunning(passthroughConfig(), kInUid);
    const SfRouteId other = rig.addRunning(passthroughConfig(), kIn2Uid);
    rig.pump.run(5);
    REQUIRE(rig.pump.sample(kOut, 0, 0) == doctest::Approx(0.35).epsilon(1e-4));

    rig.removeDevice(kIn);
    rig.drain();
    SfStats s = rig.stats(lost);
    CHECK(s.state == SF_ROUTE_WAITING_DEVICE);
    CHECK(s.last_interruption == SF_ROUTE_STOPPED_DEVICE_LOST);
    CHECK(s.last_error == SF_ERR_DEVICE_NOT_FOUND);
    CHECK(s.restarts == 0);
    CHECK(rig.inputProcs(kIn).empty());
    rig.pump.run(20);
    CHECK(rig.state(other) == SF_ROUTE_RUNNING);
    CHECK(rig.pump.sample(kOut, 0, 0) == doctest::Approx(0.25).epsilon(1e-4));
    CHECK(rig.pump.sample(kOut, 0, kFrames - 1) == doctest::Approx(0.25).epsilon(1e-4));

    const DeviceId returned = 14;
    rig.addDevice(inputDevice(returned, kInUid));
    rig.drain();
    CHECK(rig.state(lost) == SF_ROUTE_PRIMING);
    REQUIRE(rig.inputProcs(returned).size() == 1);
    rig.pump.run(20);
    s = rig.stats(lost);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.restarts == 1);
    CHECK(s.last_interruption == SF_ROUTE_STOPPED_DEVICE_LOST);
    CHECK(s.last_error == SF_OK);
    CHECK(rig.stats(other).restarts == 0);
    CHECK(rig.pump.sample(kOut, 0, 0) == doctest::Approx(0.35).epsilon(1e-4));
}

TEST_CASE("engine hot-plug of the output: every route waits, the output IOProc ends, both restart when it returns") {
    Rig rig;
    const SfRouteId first = rig.addRunning(passthroughConfig(), kInUid);
    const SfRouteId second = rig.addRunning(passthroughConfig(), kIn2Uid);
    rig.removeDevice(kOut);
    rig.drain();
    for (SfRouteId id : {first, second}) {
        const SfStats s = rig.stats(id);
        CHECK(s.state == SF_ROUTE_WAITING_DEVICE);
        CHECK(s.last_interruption == SF_ROUTE_STOPPED_DEVICE_LOST);
    }
    CHECK(rig.fake.ioProcCount() == 0);
    CHECK(rig.output().running == 0);
    CHECK(rig.output().routes == 2);

    const DeviceId returned = 24;
    rig.addDevice(outputDevice(returned, kOutUid));
    rig.drain();
    rig.pump.run(20);
    for (SfRouteId id : {first, second}) {
        const SfStats s = rig.stats(id);
        CHECK(s.state == SF_ROUTE_RUNNING);
        CHECK(s.restarts == 1);
    }
    CHECK(rig.outputProcs(returned).size() == 1);
    CHECK(rig.output().running == 1);
}

TEST_CASE("engine alive false is a loss, alive true again restarts the route") {
    Rig rig;
    const SfRouteId id = rig.addRunning(passthroughConfig());
    rig.fake.setAlive(kIn, false);
    formatEvent(rig, kIn, PropertyKind::Alive);
    SfStats s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_WAITING_DEVICE);
    CHECK(s.last_interruption == SF_ROUTE_STOPPED_DEVICE_LOST);
    CHECK(rig.inputProcs(kIn).empty());
    rig.fake.setAlive(kIn, true);
    rig.advance(2.0);
    rig.pump.run(20);
    s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.restarts == 1);
}

TEST_CASE("engine a failed restart waits with SF_ERR_DEVICE_START_FAILED and the 2 s retry starts it once cleared") {
    Rig rig;
    const SfRouteId id = rig.addRunning(passthroughConfig());
    rig.removeDevice(kIn);
    rig.drain();
    const DeviceId returned = 14;
    rig.fake.failStart(returned);
    rig.addDevice(inputDevice(returned, kInUid));
    rig.drain();
    SfStats s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_WAITING_DEVICE);
    CHECK(s.last_error == SF_ERR_DEVICE_START_FAILED);
    rig.advance(2.0);
    CHECK(rig.stats(id).last_error == SF_ERR_DEVICE_START_FAILED);
    rig.fake.clearFailStart(returned);
    rig.advance(1.9);
    CHECK(rig.state(id) == SF_ROUTE_WAITING_DEVICE);
    rig.advance(0.1);
    rig.pump.run(20);
    s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.restarts == 1);
    CHECK(s.last_error == SF_OK);
    CHECK(rig.timer->pending() == 0);
}

TEST_CASE("engine output rate change: IOProc stops at once, one restart after the 200 ms debounce at the new rate") {
    Rig rig;
    const SfRouteId first = rig.addRunning(passthroughConfig(), kInUid);
    const SfRouteId second = rig.addRunning(passthroughConfig(), kIn2Uid);
    const IOProcHandle output = rig.outputProcs(kOut).at(0);
    const std::size_t outputCreates = createdOn(rig.fake, kOut);

    rig.fake.setNominalRate(kOut, 44100.0);
    formatEvent(rig, kOut);
    CHECK_FALSE(rig.fake.isRunning(output));
    CHECK(rig.stats(first).state == SF_ROUTE_WAITING_FORMAT);
    CHECK(rig.stats(first).last_interruption == SF_ROUTE_STOPPED_FORMAT_CHANGED);
    rig.pump.run(3);
    CHECK_FALSE(rig.pump.lastOutputRan(kOut));
    rig.advance(0.19);
    CHECK(createdOn(rig.fake, kOut) == outputCreates);
    CHECK(rig.stats(second).state == SF_ROUTE_WAITING_FORMAT);
    rig.advance(0.01);
    CHECK(createdOn(rig.fake, kOut) == outputCreates + 1);
    rig.pump.run(20);
    for (SfRouteId id : {first, second}) {
        const SfStats s = rig.stats(id);
        CHECK(s.state == SF_ROUTE_RUNNING);
        CHECK(s.output_rate == 44100.0);
        CHECK(s.restarts == 1);
        CHECK(s.last_interruption == SF_ROUTE_STOPPED_FORMAT_CHANGED);
    }
    CHECK(rig.output().rate == 44100.0);
}

TEST_CASE("engine three rate events within 200 ms give one restart") {
    Rig rig;
    const SfRouteId id = rig.addRunning(passthroughConfig());
    const std::size_t creates = createdOn(rig.fake, kOut);
    formatEvent(rig, kOut);
    rig.advance(0.1);
    formatEvent(rig, kOut, PropertyKind::StreamFormat);
    rig.advance(0.1);
    formatEvent(rig, kOut, PropertyKind::StreamConfiguration);
    rig.advance(0.19);
    CHECK(createdOn(rig.fake, kOut) == creates);
    rig.advance(0.01);
    rig.advance(5.0);
    CHECK(createdOn(rig.fake, kOut) == creates + 1);
    rig.pump.run(20);
    CHECK(rig.stats(id).restarts == 1);
    CHECK(rig.state(id) == SF_ROUTE_RUNNING);
}

TEST_CASE("engine a rate change on one input device restarts only that route") {
    Rig rig;
    const SfRouteId first = rig.addRunning(passthroughConfig(), kInUid);
    const SfRouteId second = rig.addRunning(passthroughConfig(), kIn2Uid);
    const IOProcHandle output = rig.outputProcs(kOut).at(0);
    const IOProcHandle firstInput = rig.inputProcs(kIn).at(0);
    rig.fake.setNominalRate(kIn2, 44100.0);
    formatEvent(rig, kIn2);
    CHECK(rig.state(second) == SF_ROUTE_WAITING_FORMAT);
    CHECK(rig.state(first) == SF_ROUTE_RUNNING);
    rig.advance(0.2);
    const SfStats s = rig.stats(second);
    CHECK(s.state == SF_ROUTE_PRIMING);
    CHECK(s.input_rate == 44100.0);
    CHECK(s.restarts == 1);
    CHECK(rig.stats(first).restarts == 0);
    CHECK(rig.outputProcs(kOut) == std::vector<IOProcHandle>{output});
    CHECK(rig.inputProcs(kIn) == std::vector<IOProcHandle>{firstInput});
    CHECK(callsOn(rig.fake, CallKind::Stop, output) == 0);
}

TEST_CASE("engine int16 output stream waits with SF_ERR_FORMAT_UNSUPPORTED, float32 again runs") {
    Rig rig;
    const SfRouteId id = rig.addRunning(passthroughConfig());
    rig.fake.setOutputStreams(kOut, {int16Stream(8)});
    formatEvent(rig, kOut, PropertyKind::StreamFormat);
    rig.advance(0.2);
    SfStats s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_WAITING_FORMAT);
    CHECK(s.last_error == SF_ERR_FORMAT_UNSUPPORTED);
    CHECK(rig.fake.ioProcCount() == 0);
    rig.advance(2.0);
    CHECK(rig.state(id) == SF_ROUTE_WAITING_FORMAT);

    rig.fake.setOutputStreams(kOut, {float32Stream(8, false)});
    formatEvent(rig, kOut, PropertyKind::StreamFormat);
    rig.advance(0.2);
    rig.pump.run(20);
    s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.last_error == SF_OK);
    CHECK(s.restarts == 1);
}

TEST_CASE("engine an input at 192 kHz into a 48 kHz output waits with SF_ERR_FORMAT_UNSUPPORTED") {
    Rig rig;
    const SfRouteId id = rig.addRunning(passthroughConfig());
    rig.fake.setNominalRate(kIn, 192000.0);
    formatEvent(rig, kIn);
    rig.advance(0.2);
    const SfStats s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_WAITING_FORMAT);
    CHECK(s.last_error == SF_ERR_FORMAT_UNSUPPORTED);
    CHECK(rig.inputProcs(kIn).empty());
    CHECK(rig.output().running == 1);
}

TEST_CASE("engine mode and detect hold survive a restart: passthrough stays, the detector releases after 42 s") {
    bool centre = true;
    Rig rig({inputDevice(kIn, kInUid, 6), outputDevice(kOut, kOutUid)});
    rig.pump.setSignal([&centre](DeviceId, std::uint32_t channel, std::uint64_t frame) {
        return channel < 2 ? sine(frame, 1000.0, 0.4) : channel == 2 && centre ? 0.3f : 0.0f;
    });
    SfRouteConfig config = rig.config();
    for (std::uint32_t i = 0; i < 4; ++i) {
        config.input_extra[i] = i + 2;
    }
    const SfRouteId id = rig.addRunning(config);
    REQUIRE(sf_engine_set_route_mode(rig.engine, id, SF_MODE_PASSTHROUGH) == SF_OK);
    REQUIRE(sf_engine_set_route_detect_hold(rig.engine, id, 42.0f) == SF_OK);
    formatEvent(rig, kIn);
    rig.advance(0.2);
    // A restart starts a new detector: 2 s of input (188 blocks) before it reports 5.1 again.
    rig.pump.run(200);
    SfStats s = rig.stats(id);
    REQUIRE(s.restarts == 1);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.active_mode == SF_ACTIVE_PASSTHROUGH);
    CHECK(s.input_format == SF_FORMAT_5_1);

    // 42 s = 3937.5 blocks of 512 frames; the 10 s default would release after 938.
    centre = false;
    rig.pump.run(3900);
    CHECK(rig.stats(id).input_format == SF_FORMAT_5_1);
    rig.pump.run(60);
    s = rig.stats(id);
    CHECK(s.input_format == SF_FORMAT_STEREO);
    CHECK(s.active_mode == SF_ACTIVE_PASSTHROUGH);
}

TEST_CASE("engine bass management of an output survives the output device returning under a new id") {
    Rig rig;
    rig.pump.setSignal([](DeviceId, std::uint32_t, std::uint64_t frame) { return sine(frame, 30.0, 0.2); });
    SfRouteConfig config = passthroughConfig();
    config.mode = SF_MODE_AUTO;
    const SfRouteId id = rig.addRunning(config);
    REQUIRE(sf_engine_set_output_bass_management(rig.engine, kOutUid.c_str(), 0x3, 80.0f, 0.0f) == SF_OK);
    rig.removeDevice(kOut);
    rig.drain();
    rig.addDevice(outputDevice(24, kOutUid));
    rig.drain();
    rig.pump.run(40);
    REQUIRE(rig.stats(id).restarts == 1);
    CHECK(rig.pump.peak(24, 3) == doctest::Approx(0.4).epsilon(0.12));
    CHECK(rig.pump.peak(24, 0) < 0.02);
}

TEST_CASE("engine test tone survives a bus restart and is off once the bus ended and a new route starts it") {
    Rig rig;
    const SfRouteId id = rig.addRunning(passthroughConfig());
    REQUIRE(sf_engine_set_output_test_tone(rig.engine, kOutUid.c_str(), 2) == SF_OK);
    formatEvent(rig, kOut);
    rig.advance(0.2);
    rig.pump.run(20);
    REQUIRE(rig.stats(id).restarts == 1);
    CHECK(rig.pump.rms(kOut, 2) == doctest::Approx(0.1).epsilon(0.05));
    CHECK(rig.pump.peak(kOut, 0) == 0.0);

    rig.whileCycling([&] { REQUIRE(sf_engine_remove_route(rig.engine, id) == SF_OK); });
    rig.addRunning(passthroughConfig());
    rig.pump.run(10);
    CHECK(rig.pump.peak(kOut, 2) == 0.0);
}

TEST_CASE("engine counters add up across a restart: 3 underruns, a restart, 2 more give 5") {
    Rig rig;
    const SfRouteId id = rig.addRunning(passthroughConfig());
    auto stall = [&rig] {
        rig.pump.run(5, false, true);
        rig.pump.run(20);
    };
    for (int i = 0; i < 3; ++i) {
        stall();
    }
    SfStats s = rig.stats(id);
    REQUIRE(s.underruns == 3);
    const std::uint64_t callbacks = s.input_callbacks;
    formatEvent(rig, kIn);
    rig.advance(0.2);
    rig.pump.run(20);
    s = rig.stats(id);
    REQUIRE(s.restarts == 1);
    CHECK(s.underruns == 3);
    CHECK(s.input_callbacks == callbacks + 20);
    stall();
    stall();
    s = rig.stats(id);
    CHECK(s.underruns == 5);
    CHECK(s.input_callbacks == callbacks + 60);
}

TEST_CASE("engine device calls run on the control queue, immediate stops on the events queue") {
    Rig rig;
    const SfRouteId first = rig.addRunning(passthroughConfig(), kInUid);
    const SfRouteId second = rig.add(passthroughConfig(), kIn2Uid);
    REQUIRE(sf_engine_set_route_intensity(rig.engine, first, 0.7f) == SF_OK);
    REQUIRE(sf_engine_set_output_test_tone(rig.engine, kOutUid.c_str(), 1) == SF_OK);
    rig.removeDevice(kIn);
    rig.drain();
    rig.addDevice(inputDevice(14, kInUid));
    rig.drain();
    formatEvent(rig, kOut);
    rig.advance(0.2);
    rig.whileCycling([&] { REQUIRE(sf_engine_remove_route(rig.engine, second) == SF_OK); });
    REQUIRE(rig.stats(first).restarts == 2);

    std::size_t immediate = 0;
    std::size_t checked = 0;
    for (const Call& call : rig.fake.calls()) {
        switch (call.kind) {
        case CallKind::CreateIOProc:
        case CallKind::DestroyIOProc:
        case CallKind::Start:
        case CallKind::AddListener:
        case CallKind::RemoveListener:
            CHECK(call.queue == "sixfold.engine.control");
            ++checked;
            break;
        case CallKind::Stop:
            CHECK((call.queue == "sixfold.engine.control" || call.queue == "sixfold.engine.events"));
            immediate += call.queue == "sixfold.engine.events" ? 1 : 0;
            ++checked;
            break;
        default:
            break;
        }
    }
    CHECK(checked > 30);
    // The input loss stops one IOProc; the output format event stops the output and both route inputs.
    CHECK(immediate == 4);
}

TEST_CASE("engine re-resolves UIDs: an old id reused by another device does not start the waiting route") {
    Rig rig;
    const SfRouteId id = rig.addRunning(passthroughConfig());
    rig.removeDevice(kIn);
    rig.drain();
    rig.addDevice(inputDevice(kIn, "someone else"));
    rig.drain();
    rig.advance(2.0);
    const SfStats s = rig.stats(id);
    CHECK(s.state == SF_ROUTE_WAITING_DEVICE);
    CHECK(s.last_error == SF_ERR_DEVICE_NOT_FOUND);
    CHECK(rig.inputProcs(kIn).empty());
}

TEST_CASE("engine a concurrent reader survives 50 add, remove and restart cycles") {
    Rig rig;
    const SfRouteId stay = rig.addRunning(passthroughConfig(), kInUid);
    std::atomic<bool> quit{false};
    std::atomic<std::uint64_t> bad{0};
    std::atomic<std::uint64_t> reads{0};
    std::thread reader([&] {
        while (!quit.load()) {
            for (SfRouteId id = 1; id <= 60; ++id) {
                SfStats s;
                SfMeters m;
                const int32_t a = sf_engine_get_route_stats(rig.engine, id, &s);
                const int32_t b = sf_engine_get_route_meters(rig.engine, id, &m);
                bad += (a != SF_OK && a != SF_ERR_ROUTE_NOT_FOUND) || (b != SF_OK && b != SF_ERR_ROUTE_NOT_FOUND);
            }
            SfOutputStats os;
            SfOutputMeters om;
            const int32_t c = sf_engine_get_output_stats(rig.engine, kOutUid.c_str(), &os);
            const int32_t d = sf_engine_get_output_meters(rig.engine, kOutUid.c_str(), &om);
            bad += (c != SF_OK && c != SF_ERR_ROUTE_NOT_FOUND) || (d != SF_OK && d != SF_ERR_ROUTE_NOT_FOUND);
            ++reads;
        }
    });
    rig.whileCycling([&] {
        for (int i = 0; i < 50; ++i) {
            const SfRouteId id = rig.add(passthroughConfig(), kIn2Uid);
            REQUIRE(rig.fake.fire(kIn2, PropertyKind::NominalRate) == 1);
            rig.drain();
            rig.advance(0.2);
            REQUIRE(sf_engine_remove_route(rig.engine, id) == SF_OK);
        }
        for (int i = 0; i < 50; ++i) {
            REQUIRE(rig.fake.fire(kOut, PropertyKind::NominalRate) == 1);
            rig.drain();
            rig.advance(0.2);
        }
    });
    quit.store(true);
    reader.join();
    CHECK(bad.load() == 0);
    CHECK(reads.load() > 0);
    CHECK(rig.stats(stay).restarts == 50);
    CHECK(rig.output().routes == 1);
    CHECK(listenerContextCount(rig.engine) == 2);
}

TEST_CASE("engine remove_route of a route that never played returns without the silence wait") {
    Rig rig;
    rig.addRunning(passthroughConfig(), kInUid);
    const SfRouteId fresh = rig.add(passthroughConfig(), kIn2Uid);
    const auto start = std::chrono::steady_clock::now();
    REQUIRE(sf_engine_remove_route(rig.engine, fresh) == SF_OK);
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    CHECK(elapsed < 0.5 * Engine::kStopWaitSec);
    CHECK(rig.inputProcs(kIn2).empty());
}

namespace {

struct Gate {
    std::atomic<bool> armed{false};
    std::atomic<bool> entered{false};
    std::atomic<bool> release{false};

    static void hook(void* raw) {
        Gate& gate = *static_cast<Gate*>(raw);
        if (gate.armed.exchange(false)) {
            gate.entered.store(true);
            while (!gate.release.load()) {
                std::this_thread::yield();
            }
        }
    }
};

}

TEST_CASE("engine remove_route waits while an output cycle holds the route in a blocked callback") {
    Rig rig;
    rig.addRunning(passthroughConfig(), kInUid);
    const SfRouteId removed = rig.addRunning(passthroughConfig(), kIn2Uid);
    const IOProcHandle input = rig.inputProcs(kIn2).at(0);
    Gate gate;
    setOutputCycleHook(rig.engine, &Gate::hook, &gate);
    std::atomic<bool> done{false};
    int32_t result = -1;
    rig.whileCycling([&] {
        gate.armed.store(true);
        while (!gate.entered.load()) {
            std::this_thread::yield();
        }
        std::thread remover([&] {
            result = sf_engine_remove_route(rig.engine, removed);
            done.store(true);
        });
        for (int i = 0; i < 20000 && !done.load(); ++i) {
            std::this_thread::yield();
        }
        CHECK_FALSE(done.load());
        CHECK(callsOn(rig.fake, CallKind::DestroyIOProc, input) == 0);
        gate.release.store(true);
        remover.join();
    });
    setOutputCycleHook(rig.engine, nullptr, nullptr);
    CHECK(result == SF_OK);
    CHECK(callsOn(rig.fake, CallKind::DestroyIOProc, input) == 1);
}

TEST_CASE("engine 1000 failing retries keep the listener context count constant") {
    Rig rig;
    const SfRouteId id = rig.addRunning(passthroughConfig());
    rig.removeDevice(kIn);
    rig.drain();
    rig.fake.failStart(14);
    rig.addDevice(inputDevice(14, kInUid));
    rig.drain();
    rig.advance(2.0);
    const std::size_t contexts = listenerContextCount(rig.engine);
    const std::size_t listeners = rig.fake.listenerCount();
    for (int i = 0; i < 1000; ++i) {
        rig.advance(2.0);
    }
    CHECK(listenerContextCount(rig.engine) == contexts);
    CHECK(rig.fake.listenerCount() == listeners);
    CHECK(rig.stats(id).last_error == SF_ERR_DEVICE_START_FAILED);
    CHECK(rig.fake.callCount(CallKind::Start) >= 1000);
}

TEST_CASE("engine events arriving during remove_route and during a restart never touch freed records") {
    Rig rig;
    const SfRouteId first = rig.addRunning(passthroughConfig(), kInUid);
    const SfRouteId second = rig.addRunning(passthroughConfig(), kIn2Uid);

    // An event in flight while its listener is removed reaches the events queue before the context is freed.
    rig.fake.setBeforeRemoveListener([&rig](ListenerToken token) { rig.fake.fireListener(token); });
    rig.whileCycling([&] { REQUIRE(sf_engine_remove_route(rig.engine, second) == SF_OK); });
    rig.drain();
    CHECK(rig.state(first) == SF_ROUTE_RUNNING);
    CHECK(rig.stats(first).restarts == 0);

    // Events held during the debounce of a restart arrive late and do not restart again.
    rig.fake.setBeforeRemoveListener(nullptr);
    formatEvent(rig, kOut);
    rig.fake.holdEvents(true);
    rig.fake.fire(kIn, PropertyKind::Alive);
    rig.fake.fire(kOut, PropertyKind::ProcessorOverload);
    rig.fake.holdEvents(false);
    CHECK(rig.fake.releaseHeldEvents() == 2);
    rig.drain();
    rig.fake.setBeforeRemoveListener([&rig](ListenerToken token) { rig.fake.fireListener(token); });
    rig.advance(0.2);
    rig.advance(1.0);
    rig.fake.setBeforeRemoveListener(nullptr);
    rig.pump.run(20);
    const SfStats s = rig.stats(first);
    CHECK(s.state == SF_ROUTE_RUNNING);
    CHECK(s.restarts == 1);
    CHECK(rig.output().output_overloads == 1);

    rig.whileCycling([&] { REQUIRE(sf_engine_remove_route(rig.engine, first) == SF_OK); });
    rig.drain();
    CHECK(listenerContextCount(rig.engine) == 0);
    CHECK(rig.fake.listenerCount() == 0);
}

TEST_CASE("engine input and output cycles with three routes on a bus and calibration changes do not allocate") {
    Rig rig(threeInputs());
    rig.pump.setSignal(twoSines());
    for (const std::string& uid : {kInUid, kIn2Uid, kIn3Uid}) {
        rig.addRunning(rig.config(), uid);
    }
    REQUIRE(sf_engine_set_output_test_tone(rig.engine, kOutUid.c_str(), 3) == SF_OK);
    float trim[SF_OUTPUT_CHANNELS] = {-3.0f, 2.0f, 0.0f, -12.0f, 6.0f, 12.0f};
    float delay[SF_OUTPUT_CHANNELS] = {30.0f, 0.0f, 12.5f, 4.0f, 0.1f, 20.0f};
    REQUIRE(sf_engine_set_output_calibration(rig.engine, kOutUid.c_str(), trim, delay) == SF_OK);
    rig.pump.run(5);
    // A second change right before the measured cycles runs trim ramps and delay crossfades inside them.
    std::swap(delay[0], delay[1]);
    trim[3] = 0.0f;
    REQUIRE(sf_engine_set_output_calibration(rig.engine, kOutUid.c_str(), trim, delay) == SF_OK);
    std::vector<IOProcHandle> inputs;
    for (DeviceId id : {kIn, kIn2, kIn3}) {
        inputs.push_back(rig.inputProcs(id).at(0));
    }
    const IOProcHandle output = rig.outputProcs(kOut).at(0);
    const std::vector<StreamDescription> inputStreams{float32Stream(2, true)};
    FakeBufferList in(inputStreams, kFrames);
    for (const ChannelLocation& location : mapChannels(inputStreams)) {
        for (std::uint32_t i = 0; i < kFrames; ++i) {
            in.sample(location, i) = sine(i, 440.0, 0.3);
        }
    }
    const std::uint64_t signalBefore = rig.stats(1).input_signal_cycles;
    FakeBufferList out(std::vector<StreamDescription>{float32Stream(8, false)}, kFrames);
    const IOCycle inputCycle{in.get(), nullptr, kFrames, 1.0, 0.0, 0.0, 1.0};
    const IOCycle outputCycle{nullptr, out.get(), kFrames, 1.0, 0.0, 0.0, 1.0};
    bool ran = true;
    {
        sixfold::test::AllocationScope scope;
        for (int i = 0; i < 50; ++i) {
            for (IOProcHandle handle : inputs) {
                ran = rig.fake.runCycle(handle, inputCycle) && ran;
            }
            ran = rig.fake.runCycle(output, outputCycle) && ran;
        }
        CHECK(scope.allocations() == 0);
        CHECK(scope.deallocations() == 0);
    }
    CHECK(ran);
    CHECK(rig.stats(1).input_signal_cycles == signalBefore + 50);
}

TEST_CASE("engine bus cycle time with 8 routes (reported)") {
    std::vector<DeviceDescription> devices = {outputDevice(kOut, kOutUid)};
    for (DeviceId id = 100; id < 108; ++id) {
        devices.push_back(inputDevice(id, "in-" + std::to_string(id)));
    }
    Rig rig(devices);
    rig.pump.setSignal([](DeviceId device, std::uint32_t channel, std::uint64_t frame) {
        return sine(frame, 200.0 + 50.0 * static_cast<double>(device - 100) + 20.0 * channel, 0.05);
    });
    for (DeviceId id = 100; id < 108; ++id) {
        rig.add(rig.config(), "in-" + std::to_string(id));
    }
    rig.pump.run(40);
    REQUIRE(rig.output().routes == 8);
    for (SfRouteId id = 1; id <= 8; ++id) {
        REQUIRE(rig.state(id) == SF_ROUTE_RUNNING);
    }
    const IOProcHandle output = rig.outputProcs(kOut).at(0);
    FakeBufferList out(std::vector<StreamDescription>{float32Stream(8, false)}, kFrames);
    double best = 1e9;
    for (int round = 0; round < 20; ++round) {
        rig.pump.run(1, true, false);
        const IOCycle cycle{nullptr, out.get(), kFrames, 1.0, 0.0, 0.0, 1.0};
        const auto start = std::chrono::steady_clock::now();
        REQUIRE(rig.fake.runCycle(output, cycle));
        best = std::min(best, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    }
    const double budget = static_cast<double>(kFrames) / kRate;
    MESSAGE("bus cycle with 8 routes (upmix, 512 frames, this build): " << best * 1e6 << " us, "
                                                                        << 100.0 * best / budget << " % of the "
                                                                        << budget * 1e3 << " ms budget");
    CHECK(best < budget);
}
