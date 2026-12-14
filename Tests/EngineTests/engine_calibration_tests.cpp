#include "doctest/doctest.h"

#include "engine_harness.hpp"

#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace sixfold::engine;
using namespace sixfold::engine::test;

namespace {

constexpr std::uint32_t kCentre = 2;
constexpr double kMinus12Db = 0.251189;
constexpr double kMinus6Db = 0.501187;
constexpr std::size_t kDelay10MsFrames = 480;

SfRouteConfig passthrough(const Rig& rig) {
    SfRouteConfig c = rig.config();
    c.mode = SF_MODE_PASSTHROUGH;
    c.intensity = 0.0f;
    return c;
}

Pump::Signal dc(std::map<DeviceId, std::vector<float>> levels) {
    return [levels = std::move(levels)](DeviceId device, std::uint32_t channel, std::uint64_t) {
        auto it = levels.find(device);
        return it != levels.end() && channel < it->second.size() ? it->second[channel] : 0.0f;
    };
}

struct Calibration {
    float trim[SF_OUTPUT_CHANNELS] = {};
    float delay[SF_OUTPUT_CHANNELS] = {};
};

int32_t setCalibration(Rig& rig, const Calibration& c, const char* uid = kOutUid.c_str()) {
    return sf_engine_set_output_calibration(rig.engine, uid, c.trim, c.delay);
}

std::size_t lookaheadFrames(Rig& rig, const std::string& uid = kOutUid) {
    return static_cast<std::size_t>(std::lround(rig.output(uid).lookahead_ms * kRate / 1000.0));
}

void checkLastBlock(Rig& rig, DeviceId device, std::uint32_t channel, double expected) {
    CAPTURE(channel);
    for (std::uint32_t i = 0; i < kFrames; ++i) {
        REQUIRE(rig.pump.sample(device, channel, i) == doctest::Approx(expected).epsilon(1e-4));
    }
}

// The output device returns under a new id with the test tone on C; returns channel C of the new bus.
std::vector<float> restartedBusCentre(Rig& rig, const Calibration* calibration) {
    rig.addRunning(passthrough(rig));
    if (calibration != nullptr) {
        REQUIRE(setCalibration(rig, *calibration) == SF_OK);
    }
    REQUIRE(sf_engine_set_output_test_tone(rig.engine, kOutUid.c_str(), static_cast<int32_t>(kCentre)) == SF_OK);
    rig.pump.run(5);
    rig.removeDevice(kOut);
    rig.drain();
    constexpr DeviceId kReturned = 24;
    rig.addDevice(outputDevice(kReturned, kOutUid));
    rig.drain();
    std::vector<float> centre;
    rig.pump.record(kReturned, kCentre, &centre);
    rig.pump.run(4);
    return centre;
}

// Gives the remover thread time to poll between two cycles the test runs itself; ends early once it returned.
bool returnsWithinPollWindow(const std::atomic<bool>& done) {
    for (int i = 0; i < 20000 && !done.load(); ++i) {
        std::this_thread::yield();
    }
    return done.load();
}

}

TEST_CASE("engine calibration: the first route sets the output, a second route's fields are ignored, the setter "
          "changes all") {
    Rig rig;
    rig.pump.setSignal(dc({{kIn, {0.2f, 0.1f}}, {kIn2, {0.1f, 0.05f}}}));
    SfRouteConfig first = passthrough(rig);
    first.output_trim_db[0] = -6.0f;
    SfRouteConfig second = passthrough(rig);
    second.output_trim_db[0] = 6.0f;
    second.output_trim_db[1] = -12.0f;
    second.output_delay_ms[0] = 10.0f;
    second.output_delay_ms[kCentre] = 10.0f;
    rig.addRunning(first, kInUid);
    rig.addRunning(second, kIn2Uid);
    rig.pump.run(10);
    checkLastBlock(rig, kOut, 0, 0.3 * kMinus6Db);
    checkLastBlock(rig, kOut, 1, 0.15);

    Calibration c;
    c.trim[1] = -12.0f;
    REQUIRE(setCalibration(rig, c) == SF_OK);
    rig.pump.run(10);
    checkLastBlock(rig, kOut, 0, 0.3);
    checkLastBlock(rig, kOut, 1, 0.15 * kMinus12Db);

    std::vector<float> centre;
    rig.pump.record(kOut, kCentre, &centre);
    REQUIRE(sf_engine_set_output_test_tone(rig.engine, kOutUid.c_str(), static_cast<int32_t>(kCentre)) == SF_OK);
    rig.pump.run(2);
    const std::size_t onset = lookaheadFrames(rig) + 1;
    REQUIRE(centre.size() > onset);
    for (std::size_t i = 0; i < onset; ++i) {
        CAPTURE(i);
        REQUIRE(centre[i] == 0.0f);
    }
    CHECK(centre[onset] != 0.0f);
}

TEST_CASE("engine calibration survives a bus restart and applies from the first cycle without a ramp") {
    Rig rig;
    Rig reference;
    Calibration c;
    c.trim[kCentre] = -12.0f;
    c.delay[kCentre] = 10.0f;
    const std::vector<float> centre = restartedBusCentre(rig, &c);
    const std::vector<float> plain = restartedBusCentre(reference, nullptr);
    const std::size_t lookahead = lookaheadFrames(rig);
    REQUIRE(lookahead == lookaheadFrames(reference));
    REQUIRE(centre.size() == 4 * kFrames);
    REQUIRE(plain.size() == 4 * kFrames);

    for (std::size_t i = 0; i <= kDelay10MsFrames + lookahead; ++i) {
        CAPTURE(i);
        REQUIRE(centre[i] == 0.0f);
    }
    CHECK(centre[kDelay10MsFrames + lookahead + 1] != 0.0f);
    REQUIRE(plain[lookahead] == 0.0f);
    for (std::size_t k = 0; k < 64; ++k) {
        CAPTURE(k);
        const float base = plain[lookahead + 1 + k];
        REQUIRE(base != 0.0f);
        CHECK(std::fabs(centre[kDelay10MsFrames + lookahead + 1 + k] / base - kMinus12Db) <= 1e-6);
    }
}

TEST_CASE("engine calibration set while the output waits for its device applies when the device appears") {
    constexpr DeviceId kLate = 23;
    const std::string lateUid = "late";
    Rig rig;
    const SfRouteId id = rig.add(passthrough(rig), kInUid, lateUid);
    REQUIRE(rig.state(id) == SF_ROUTE_WAITING_DEVICE);
    Calibration c;
    c.trim[kCentre] = -12.0f;
    c.delay[kCentre] = 10.0f;
    REQUIRE(setCalibration(rig, c, lateUid.c_str()) == SF_OK);
    REQUIRE(sf_engine_set_output_test_tone(rig.engine, lateUid.c_str(), static_cast<int32_t>(kCentre)) == SF_OK);

    rig.addDevice(outputDevice(kLate, lateUid));
    rig.drain();
    std::vector<float> centre;
    rig.pump.record(kLate, kCentre, &centre);
    rig.pump.run(20);
    REQUIRE(rig.state(id) == SF_ROUTE_RUNNING);
    const std::size_t onset = kDelay10MsFrames + lookaheadFrames(rig, lateUid) + 1;
    REQUIRE(centre.size() > onset);
    for (std::size_t i = 0; i < onset; ++i) {
        CAPTURE(i);
        REQUIRE(centre[i] == 0.0f);
    }
    CHECK(centre[onset] != 0.0f);
    CHECK(rig.pump.rms(kLate, kCentre) == doctest::Approx(0.1 * kMinus12Db).epsilon(0.01));
}

TEST_CASE("engine set_output_calibration checks the values before the UID") {
    Rig rig;
    rig.addRunning(passthrough(rig));
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    const Calibration valid;
    for (const char* uid : {kOutUid.c_str(), "absent"}) {
        CAPTURE(uid);
        CHECK(sf_engine_set_output_calibration(rig.engine, uid, nullptr, valid.delay) == SF_ERR_INVALID_ARGUMENT);
        CHECK(sf_engine_set_output_calibration(rig.engine, uid, valid.trim, nullptr) == SF_ERR_INVALID_ARGUMENT);
        for (float trim : {12.01f, -12.01f, nan, inf, -inf}) {
            CAPTURE(trim);
            Calibration c;
            c.trim[5] = trim;
            CHECK(setCalibration(rig, c, uid) == SF_ERR_INVALID_ARGUMENT);
        }
        for (float delay : {-0.01f, 30.01f, nan, inf}) {
            CAPTURE(delay);
            Calibration c;
            c.delay[3] = delay;
            CHECK(setCalibration(rig, c, uid) == SF_ERR_INVALID_ARGUMENT);
        }
    }
    CHECK(sf_engine_set_output_calibration(rig.engine, nullptr, valid.trim, valid.delay) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_output_calibration(nullptr, kOutUid.c_str(), valid.trim, valid.delay) ==
          SF_ERR_INVALID_ARGUMENT);
    CHECK(setCalibration(rig, valid, "absent") == SF_ERR_ROUTE_NOT_FOUND);
    CHECK(setCalibration(rig, valid, "") == SF_ERR_ROUTE_NOT_FOUND);
    Calibration limits;
    for (int c = 0; c < SF_OUTPUT_CHANNELS; ++c) {
        limits.trim[c] = c % 2 == 0 ? -12.0f : 12.0f;
        limits.delay[c] = c % 2 == 0 ? 0.0f : 30.0f;
    }
    CHECK(setCalibration(rig, limits) == SF_OK);

    SfRouteConfig config = passthrough(rig);
    config.output_delay_ms[0] = 30.01f;
    SfRouteId id = 0;
    CHECK(sf_engine_add_route(rig.engine, &config, kIn2Uid.c_str(), kOut2Uid.c_str(), &id) ==
          SF_ERR_INVALID_ARGUMENT);
    CHECK(id == 0);
}

TEST_CASE("engine removing the last route keeps the output running until the delayed calibration tail is out") {
    Rig rig;
    rig.pump.setSignal([](DeviceId device, std::uint32_t channel, std::uint64_t frame) {
        return device == kIn ? sine(frame, channel == 0 ? 440.0 : 660.0, 0.3) : 0.0f;
    });
    SfRouteConfig config = passthrough(rig);
    for (float& delay : config.output_delay_ms) {
        delay = 30.0f;
    }
    const SfRouteId id = rig.addRunning(config);
    REQUIRE(sf_engine_set_output_test_tone(rig.engine, kOutUid.c_str(), static_cast<int32_t>(kCentre)) == SF_OK);
    rig.pump.run(10);
    REQUIRE(rig.pump.rms(kOut, kCentre) > 0.05);
    const std::size_t lookahead = lookaheadFrames(rig);
    const IOProcHandle output = rig.outputProcs(kOut).at(0);

    std::vector<std::vector<float>> written(8);
    for (std::uint32_t c = 0; c < 8; ++c) {
        rig.pump.record(kOut, c, &written[c]);
    }
    std::atomic<bool> done{false};
    int32_t result = -1;
    std::thread remover([&] {
        result = sf_engine_remove_route(rig.engine, id);
        done.store(true);
    });
    CHECK_FALSE(returnsWithinPollWindow(done));
    // The 20 ms fades of route and tone end in the 2nd cycle (2 x 512 frames), the flush point. The next two
    // cycles render 1024 frames past it: more than the lookahead, less than lookahead + 30 ms delay (1512).
    constexpr int kFadeCycles = 2;
    constexpr int kTailCyclesChecked = 2;
    static_assert(kTailCyclesChecked * kFrames < 1512);
    REQUIRE(kTailCyclesChecked * kFrames > lookahead);
    for (int cycle = 1; cycle <= kFadeCycles + kTailCyclesChecked; ++cycle) {
        CAPTURE(cycle);
        rig.pump.run(1);
        CHECK_FALSE(returnsWithinPollWindow(done));
        CHECK(callsOn(rig.fake, CallKind::Stop, output) == 0);
        CHECK(callsOn(rig.fake, CallKind::DestroyIOProc, output) == 0);
    }
    for (int cycle = 0; cycle < 100 && !done.load(); ++cycle) {
        rig.pump.run(1);
        returnsWithinPollWindow(done);
    }
    if (!done.load()) {
        rig.whileCycling([&] {
            while (!done.load()) {
                std::this_thread::yield();
            }
        });
    }
    remover.join();
    CHECK(result == SF_OK);

    const std::vector<float>& centre = written[kCentre];
    REQUIRE(centre.size() >= 16);
    std::size_t lastLoud = 0;
    for (std::size_t i = 0; i < centre.size(); ++i) {
        if (std::fabs(centre[i]) > 0.1f) {
            lastLoud = i;
        }
    }
    CHECK(centre.size() - lastLoud >= kDelay10MsFrames);
    for (std::uint32_t c = 0; c < 8; ++c) {
        CAPTURE(c);
        REQUIRE(written[c].size() >= 16);
        for (std::size_t i = written[c].size() - 16; i < written[c].size(); ++i) {
            CHECK(std::fabs(written[c][i]) < kClickLimit);
        }
        CHECK(written[c].back() == 0.0f);
    }
    CHECK(callsOn(rig.fake, CallKind::Stop, output) == 1);
    CHECK(rig.fake.ioProcCount() == 0);
}
