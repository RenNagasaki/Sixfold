#include "doctest/doctest.h"

#include "fake_backend.hpp"
#include "validation.hpp"

#include <CoreAudio/CoreAudioTypes.h>

#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <string>

using sixfold::engine::DeviceDescription;
using sixfold::engine::float32Stream;
using sixfold::engine::StreamDescription;
using sixfold::engine::validateBassManagement;
using sixfold::engine::validateCalibration;
using sixfold::engine::validateDetectHold;
using sixfold::engine::validateIntensity;
using sixfold::engine::validateMode;
using sixfold::engine::validateRoute;
using sixfold::engine::validateRouteConfig;
using sixfold::engine::validateSafetyMs;
using sixfold::engine::validateTestTone;
using sixfold::engine::test::makeDevice;

namespace {

constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

StreamDescription int16Stream(std::uint32_t channels) {
    StreamDescription stream;
    stream.formatId = kAudioFormatLinearPCM;
    stream.formatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    stream.bitsPerChannel = 16;
    stream.channelsPerFrame = channels;
    return stream;
}

struct Fixture {
    SfRouteConfig config{};
    std::optional<DeviceDescription> input = makeDevice(1, {float32Stream(2, true)}, {}, 48000.0, "in");
    std::optional<DeviceDescription> output = makeDevice(2, {}, {float32Stream(8, true)}, 48000.0, "out");
    std::string inputUid = "in";
    std::string outputUid = "out";

    Fixture() { sf_route_config_default(&config); }

    int32_t validate() const { return validateRoute(&config, inputUid, outputUid, input, output); }
};

}

TEST_CASE("a valid route passes") {
    Fixture f;
    CHECK(f.validate() == SF_OK);
}

TEST_CASE("a NULL config is an invalid argument") {
    Fixture f;
    CHECK(validateRoute(nullptr, f.inputUid, f.outputUid, f.input, f.output) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateRouteConfig(nullptr) == SF_ERR_INVALID_ARGUMENT);
}

TEST_CASE("intensity range 0..1") {
    CHECK(validateIntensity(0.0f) == SF_OK);
    CHECK(validateIntensity(1.0f) == SF_OK);
    CHECK(validateIntensity(-0.001f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateIntensity(1.001f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateIntensity(kNaN) == SF_ERR_INVALID_ARGUMENT);

    Fixture f;
    f.config.intensity = 1.001f;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
}

TEST_CASE("bass management ranges: mask of six channels, crossover 40..200, LFE gain -20..+10") {
    CHECK(validateBassManagement(0x3F, 40.0f, -20.0f) == SF_OK);
    CHECK(validateBassManagement(0x08, 200.0f, 10.0f) == SF_OK);
    CHECK(validateBassManagement(0x40, 80.0f, 0.0f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateBassManagement(0x80000000u, 80.0f, 0.0f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateBassManagement(0, 39.9f, 0.0f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateBassManagement(0, 200.1f, 0.0f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateBassManagement(0, kNaN, 0.0f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateBassManagement(0, 80.0f, -20.1f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateBassManagement(0, 80.0f, 10.1f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateBassManagement(0, 80.0f, kNaN) == SF_ERR_INVALID_ARGUMENT);

    Fixture f;
    f.config.small_mask = 0x40;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
    f.config.small_mask = 0x3F;
    f.config.crossover_hz = 30.0f;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
    f.config.crossover_hz = 80.0f;
    f.config.lfe_gain_db = 11.0f;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
}

TEST_CASE("calibration ranges: trim -12..+12 dB, delay 0..30 ms per channel, NaN and infinity rejected") {
    const float inf = std::numeric_limits<float>::infinity();
    float trim[SF_OUTPUT_CHANNELS] = {-12.0f, 12.0f, 0.0f, -12.0f, 12.0f, 0.5f};
    float delay[SF_OUTPUT_CHANNELS] = {0.0f, 30.0f, 0.0f, 30.0f, 0.0f, 29.9f};
    CHECK(validateCalibration(trim, delay) == SF_OK);
    for (int c = 0; c < SF_OUTPUT_CHANNELS; ++c) {
        CAPTURE(c);
        for (float bad : {-12.01f, 12.01f, kNaN, inf, -inf}) {
            CAPTURE(bad);
            const float kept = trim[c];
            trim[c] = bad;
            CHECK(validateCalibration(trim, delay) == SF_ERR_INVALID_ARGUMENT);
            trim[c] = kept;
        }
        for (float bad : {-0.01f, 30.01f, kNaN, inf}) {
            CAPTURE(bad);
            const float kept = delay[c];
            delay[c] = bad;
            CHECK(validateCalibration(trim, delay) == SF_ERR_INVALID_ARGUMENT);
            delay[c] = kept;
        }
    }

    Fixture f;
    f.config.output_trim_db[0] = -12.0f;
    f.config.output_trim_db[5] = 12.0f;
    f.config.output_delay_ms[2] = 30.0f;
    CHECK(validateRouteConfig(&f.config) == SF_OK);
    f.config.output_trim_db[5] = 12.01f;
    CHECK(validateRouteConfig(&f.config) == SF_ERR_INVALID_ARGUMENT);
    f.config.output_trim_db[5] = 12.0f;
    f.config.output_trim_db[0] = -12.01f;
    CHECK(validateRouteConfig(&f.config) == SF_ERR_INVALID_ARGUMENT);
    f.config.output_trim_db[0] = -12.0f;
    f.config.output_delay_ms[2] = 30.01f;
    CHECK(validateRouteConfig(&f.config) == SF_ERR_INVALID_ARGUMENT);
    f.config.output_delay_ms[2] = -0.01f;
    CHECK(validateRouteConfig(&f.config) == SF_ERR_INVALID_ARGUMENT);
    f.config.output_delay_ms[2] = kNaN;
    CHECK(validateRouteConfig(&f.config) == SF_ERR_INVALID_ARGUMENT);
}

TEST_CASE("safety range 0..20 ms") {
    CHECK(validateSafetyMs(0.0f) == SF_OK);
    CHECK(validateSafetyMs(20.0f) == SF_OK);
    CHECK(validateSafetyMs(-0.1f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateSafetyMs(20.1f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateSafetyMs(kNaN) == SF_ERR_INVALID_ARGUMENT);

    Fixture f;
    f.config.safety_ms = 20.1f;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
}

TEST_CASE("test tone channel -1..5") {
    CHECK(validateTestTone(-1) == SF_OK);
    CHECK(validateTestTone(0) == SF_OK);
    CHECK(validateTestTone(5) == SF_OK);
    CHECK(validateTestTone(-2) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateTestTone(6) == SF_ERR_INVALID_ARGUMENT);
}

TEST_CASE("the same device for input and output is accepted") {
    Fixture f;
    f.output = makeDevice(1, {float32Stream(2, true)}, {float32Stream(8, true)}, 48000.0, "duplex");
    f.input = f.output;
    f.inputUid = "duplex";
    f.outputUid = "duplex";
    CHECK(f.validate() == SF_OK);
}

TEST_CASE("validateRouteConfig needs no device: ranges and duplicates are invalid arguments") {
    SfRouteConfig config;
    sf_route_config_default(&config);
    config.input_left = 99;
    config.output_map[5] = 99;
    CHECK(validateRouteConfig(&config) == SF_OK);
    config.output_map[4] = 99;
    CHECK(validateRouteConfig(&config) == SF_ERR_INVALID_ARGUMENT);
    config.output_map[4] = 4;
    config.input_extra[0] = 99;
    CHECK(validateRouteConfig(&config) == SF_ERR_INVALID_ARGUMENT);
    config.input_extra[0] = SF_CHANNEL_NONE;
    config.detect_hold_sec = 61.0f;
    CHECK(validateRouteConfig(&config) == SF_ERR_INVALID_ARGUMENT);
}

TEST_CASE("a missing, dead or other-UID device is not found") {
    Fixture f;
    f.input.reset();
    CHECK(f.validate() == SF_ERR_DEVICE_NOT_FOUND);

    Fixture dead;
    dead.output->alive = false;
    CHECK(dead.validate() == SF_ERR_DEVICE_NOT_FOUND);

    Fixture mismatch;
    mismatch.output->uid = "other";
    CHECK(mismatch.validate() == SF_ERR_DEVICE_NOT_FOUND);
}

TEST_CASE("input channels up to the last device channel are valid, one beyond is out of range") {
    Fixture f;
    f.config.input_left = 1;
    f.config.input_right = 1;
    CHECK(f.validate() == SF_OK);

    f.config.input_right = 2;
    CHECK(f.validate() == SF_ERR_CHANNEL_OUT_OF_RANGE);

    f.config.input_right = 1;
    f.config.input_left = 2;
    CHECK(f.validate() == SF_ERR_CHANNEL_OUT_OF_RANGE);
}

TEST_CASE("output map up to the last device channel is valid, one beyond is out of range") {
    Fixture f;
    f.config.output_map[5] = 7;
    CHECK(f.validate() == SF_OK);

    f.config.output_map[5] = 8;
    CHECK(f.validate() == SF_ERR_CHANNEL_OUT_OF_RANGE);

    f.config.output_map[5] = 5;
    f.output->outputStreams = {float32Stream(5, true)};
    CHECK(f.validate() == SF_ERR_CHANNEL_OUT_OF_RANGE);
}

TEST_CASE("channels are counted across all streams of a scope") {
    Fixture f;
    f.input->inputStreams = {float32Stream(1, true), float32Stream(1, true)};
    f.output->outputStreams = {float32Stream(2, false), float32Stream(4, true)};
    f.config.input_left = 1;
    f.config.input_right = 0;
    CHECK(f.validate() == SF_OK);

    f.input->inputStreams = {float32Stream(1, true)};
    CHECK(f.validate() == SF_ERR_CHANNEL_OUT_OF_RANGE);
}

TEST_CASE("a device without channels in the needed scope is out of range") {
    Fixture f;
    f.output->outputStreams.clear();
    CHECK(f.validate() == SF_ERR_CHANNEL_OUT_OF_RANGE);
}

TEST_CASE("a duplicate output map entry is an invalid argument") {
    Fixture f;
    f.config.output_map[0] = 4;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);

    Fixture last;
    last.config.output_map[4] = 5;
    CHECK(last.validate() == SF_ERR_INVALID_ARGUMENT);
}

TEST_CASE("an int16 stream that is used is unsupported") {
    Fixture f;
    f.input->inputStreams = {int16Stream(2)};
    CHECK(f.validate() == SF_ERR_FORMAT_UNSUPPORTED);

    Fixture out;
    out.output->outputStreams = {float32Stream(6, true), int16Stream(2)};
    CHECK(out.validate() == SF_OK);
    out.config.output_map[3] = 6;
    CHECK(out.validate() == SF_ERR_FORMAT_UNSUPPORTED);
}

TEST_CASE("an int16 stream that no used channel belongs to is accepted") {
    Fixture f;
    f.input->inputStreams = {float32Stream(2, true), int16Stream(2)};
    CHECK(f.validate() == SF_OK);
    f.config.input_right = 3;
    CHECK(f.validate() == SF_ERR_FORMAT_UNSUPPORTED);
}

TEST_CASE("float64, big-endian float32 and non-PCM streams are unsupported") {
    StreamDescription float64 = float32Stream(2, true);
    float64.bitsPerChannel = 64;
    StreamDescription bigEndian = float32Stream(2, true);
    bigEndian.formatFlags |= kAudioFormatFlagIsBigEndian;
    StreamDescription ac3 = float32Stream(2, true);
    ac3.formatId = kAudioFormatAC3;

    for (const StreamDescription& stream : {float64, bigEndian, ac3}) {
        Fixture f;
        f.input->inputStreams = {stream};
        CHECK(f.validate() == SF_ERR_FORMAT_UNSUPPORTED);
    }
}

TEST_CASE("non-interleaved float32 streams are supported") {
    Fixture f;
    f.input->inputStreams = {float32Stream(2, false)};
    f.output->outputStreams = {float32Stream(6, false)};
    CHECK(f.validate() == SF_OK);
}

TEST_CASE("the nominal rate ratio must stay within 0.25..4.0 after +-2000 ppm correction") {
    auto withRates = [](double inputRate, double outputRate) {
        Fixture f;
        f.input->nominalRate = inputRate;
        f.output->nominalRate = outputRate;
        return f.validate();
    };
    CHECK(withRates(44100.0, 48000.0) == SF_OK);
    CHECK(withRates(96000.0, 44100.0) == SF_OK);
    CHECK(withRates(191616.0, 48000.0) == SF_OK);
    CHECK(withRates(191617.0, 48000.0) == SF_ERR_FORMAT_UNSUPPORTED);
    CHECK(withRates(192000.0, 48000.0) == SF_ERR_FORMAT_UNSUPPORTED);
    CHECK(withRates(12025.0, 48000.0) == SF_OK);
    CHECK(withRates(12024.0, 48000.0) == SF_ERR_FORMAT_UNSUPPORTED);
    CHECK(withRates(48000.0, 192000.0) == SF_ERR_FORMAT_UNSUPPORTED);
    CHECK(withRates(0.0, 48000.0) == SF_ERR_FORMAT_UNSUPPORTED);
    CHECK(withRates(48000.0, 0.0) == SF_ERR_FORMAT_UNSUPPORTED);
    CHECK(withRates(48000.0, -48000.0) == SF_ERR_FORMAT_UNSUPPORTED);
    CHECK(withRates(std::nan(""), 48000.0) == SF_ERR_FORMAT_UNSUPPORTED);
    CHECK(withRates(std::numeric_limits<double>::infinity(), 48000.0) == SF_ERR_FORMAT_UNSUPPORTED);
}

TEST_CASE("precedence: a missing device wins over a channel out of range") {
    Fixture f;
    f.config.input_left = 9;
    f.output.reset();
    CHECK(f.validate() == SF_ERR_DEVICE_NOT_FOUND);
}

TEST_CASE("precedence: a duplicate map entry wins over a channel out of range and a missing device") {
    Fixture f;
    f.config.output_map[0] = 1;
    f.config.output_map[5] = 8;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
    f.output.reset();
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
}

TEST_CASE("precedence: an input range error wins over an output range error") {
    Fixture f;
    f.config.input_left = 2;
    f.config.output_map[5] = 8;
    CHECK(f.validate() == SF_ERR_CHANNEL_OUT_OF_RANGE);
    f.config.input_left = 0;
    f.input->inputStreams = {int16Stream(2)};
    CHECK(f.validate() == SF_ERR_CHANNEL_OUT_OF_RANGE);
}

TEST_CASE("precedence: a duplicate map entry wins over an unsupported format") {
    Fixture f;
    f.config.output_map[0] = 1;
    f.output->outputStreams = {int16Stream(8)};
    f.output->nominalRate = 192000.0 * 8;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
}

TEST_CASE("precedence: a channel out of range wins over an unsupported format and rate") {
    Fixture f;
    f.config.input_right = 2;
    f.input->inputStreams = {int16Stream(2)};
    f.input->nominalRate = 1000.0;
    CHECK(f.validate() == SF_ERR_CHANNEL_OUT_OF_RANGE);
}

TEST_CASE("precedence: a dead device wins over an unsupported rate ratio") {
    Fixture f;
    f.input->alive = false;
    f.input->nominalRate = 1000.0;
    CHECK(f.validate() == SF_ERR_DEVICE_NOT_FOUND);
}

TEST_CASE("precedence: a parameter range error wins over everything device related") {
    Fixture f;
    f.config.safety_ms = -1.0f;
    f.config.input_left = 9;
    f.input.reset();
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
}

TEST_CASE("sf_route_config_default leaves the extra roles unwired, mode auto, a 10 s hold and no calibration") {
    SfRouteConfig config;
    std::memset(&config, 0x5a, sizeof(config));
    sf_route_config_default(&config);
    for (std::uint32_t channel : config.input_extra) {
        CHECK(channel == SF_CHANNEL_NONE);
    }
    CHECK(config.mode == SF_MODE_AUTO);
    CHECK(config.detect_hold_sec == 10.0f);
    CHECK(config.input_left == 0);
    CHECK(config.input_right == 1);
    for (int c = 0; c < SF_OUTPUT_CHANNELS; ++c) {
        CHECK(config.output_trim_db[c] == 0.0f);
        CHECK(config.output_delay_ms[c] == 0.0f);
    }
}

TEST_CASE("mode range 0..2") {
    CHECK(validateMode(SF_MODE_AUTO) == SF_OK);
    CHECK(validateMode(SF_MODE_UPMIX) == SF_OK);
    CHECK(validateMode(SF_MODE_PASSTHROUGH) == SF_OK);
    CHECK(validateMode(-1) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateMode(3) == SF_ERR_INVALID_ARGUMENT);

    Fixture f;
    f.config.mode = 3;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
    f.config.mode = -1;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
    f.config.mode = SF_MODE_PASSTHROUGH;
    CHECK(f.validate() == SF_OK);
}

TEST_CASE("detect hold range 5..60 s, NaN and infinity rejected") {
    CHECK(validateDetectHold(5.0f) == SF_OK);
    CHECK(validateDetectHold(60.0f) == SF_OK);
    CHECK(validateDetectHold(4.9f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateDetectHold(60.1f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateDetectHold(kNaN) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateDetectHold(std::numeric_limits<float>::infinity()) == SF_ERR_INVALID_ARGUMENT);
    CHECK(validateDetectHold(-std::numeric_limits<float>::infinity()) == SF_ERR_INVALID_ARGUMENT);

    Fixture f;
    f.config.detect_hold_sec = 60.1f;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
    f.config.detect_hold_sec = kNaN;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
    f.config.detect_hold_sec = 5.0f;
    CHECK(f.validate() == SF_OK);
}

TEST_CASE("precedence: a bad mode or hold wins over a missing device") {
    Fixture mode;
    mode.config.mode = 7;
    mode.input.reset();
    CHECK(mode.validate() == SF_ERR_INVALID_ARGUMENT);

    Fixture hold;
    hold.config.detect_hold_sec = 4.0f;
    hold.output.reset();
    CHECK(hold.validate() == SF_ERR_INVALID_ARGUMENT);
}

TEST_CASE("extra input roles up to the last device channel are valid, one beyond is out of range") {
    Fixture f;
    f.input->inputStreams = {float32Stream(8, true)};
    for (std::uint32_t i = 0; i < SF_INPUT_EXTRA_ROLES; ++i) {
        f.config.input_extra[i] = i + 2;
    }
    CHECK(f.validate() == SF_OK);

    f.config.input_extra[5] = 8;
    CHECK(f.validate() == SF_ERR_CHANNEL_OUT_OF_RANGE);
    f.config.input_extra[5] = SF_CHANNEL_NONE;
    f.config.input_extra[0] = 8;
    CHECK(f.validate() == SF_ERR_CHANNEL_OUT_OF_RANGE);
}

TEST_CASE("SF_CHANNEL_NONE is never out of range, also on a one-channel device") {
    Fixture f;
    f.input->inputStreams = {float32Stream(1, true)};
    f.config.input_right = 0;
    CHECK(f.validate() == SF_OK);
}

TEST_CASE("an extra role on the channel of L, of R or of another extra is an invalid argument") {
    Fixture left;
    left.input->inputStreams = {float32Stream(8, true)};
    left.config.input_extra[0] = 0;
    CHECK(left.validate() == SF_ERR_INVALID_ARGUMENT);

    Fixture right;
    right.input->inputStreams = {float32Stream(8, true)};
    right.config.input_extra[5] = 1;
    CHECK(right.validate() == SF_ERR_INVALID_ARGUMENT);

    Fixture extras;
    extras.input->inputStreams = {float32Stream(8, true)};
    extras.config.input_extra[1] = 4;
    extras.config.input_extra[4] = 4;
    CHECK(extras.validate() == SF_ERR_INVALID_ARGUMENT);
    extras.config.input_extra[4] = 5;
    CHECK(extras.validate() == SF_OK);

    Fixture mono;
    mono.input->inputStreams = {float32Stream(8, true)};
    mono.config.input_right = 0;
    mono.config.input_extra[0] = 2;
    CHECK(mono.validate() == SF_OK);
}

TEST_CASE("an extra role in a non-float32 stream is unsupported") {
    Fixture f;
    f.input->inputStreams = {float32Stream(2, true), int16Stream(2)};
    CHECK(f.validate() == SF_OK);
    f.config.input_extra[0] = 3;
    CHECK(f.validate() == SF_ERR_FORMAT_UNSUPPORTED);
}

TEST_CASE("precedence: a missing device wins over an extra role out of range") {
    Fixture f;
    f.config.input_extra[2] = 50;
    f.input.reset();
    CHECK(f.validate() == SF_ERR_DEVICE_NOT_FOUND);
}

TEST_CASE("precedence: duplicates win over an extra role out of range, which wins over an unsupported format") {
    Fixture f;
    f.input->inputStreams = {int16Stream(4)};
    f.config.input_extra[0] = 0;
    f.config.input_extra[1] = 4;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
    f.config.input_extra[0] = SF_CHANNEL_NONE;
    CHECK(f.validate() == SF_ERR_CHANNEL_OUT_OF_RANGE);
}

TEST_CASE("precedence: a duplicate extra role wins over an unsupported format") {
    Fixture f;
    f.input->inputStreams = {int16Stream(4)};
    f.config.input_extra[0] = 1;
    CHECK(f.validate() == SF_ERR_INVALID_ARGUMENT);
}
