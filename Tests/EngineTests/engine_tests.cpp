#include "doctest/doctest.h"

#include "engine_internal.hpp"
#include "fake_backend.hpp"
#include "sixfold_engine.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <future>
#include <limits>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

namespace {

using sixfold::engine::BufferFrameSizeRange;
using sixfold::engine::test::Call;
using sixfold::engine::test::CallKind;
using sixfold::engine::ChannelLocation;
using sixfold::engine::DeviceBackend;
using sixfold::engine::DeviceDescription;
using sixfold::engine::DeviceId;
using sixfold::engine::float32Stream;
using sixfold::engine::IOCycle;
using sixfold::engine::IOProcCallback;
using sixfold::engine::IOProcHandle;
using sixfold::engine::ListenerToken;
using sixfold::engine::mapChannels;
using sixfold::engine::PropertyKind;
using sixfold::engine::PropertyListener;
using sixfold::engine::StreamDescription;
using sixfold::engine::test::FakeBackend;
using sixfold::engine::test::FakeBufferList;
using sixfold::engine::test::makeDevice;

constexpr DeviceId kInput = 11;
constexpr DeviceId kOutput = 22;
constexpr DeviceId kOther = 33;
constexpr double kRate = 48000.0;
constexpr std::uint32_t kFrames = 512;
constexpr double kPi = 3.14159265358979323846;

// Lets the test keep the fake after the engine that uses it is destroyed.
class ForwardingBackend final : public DeviceBackend {
public:
    explicit ForwardingBackend(FakeBackend& fake) : fake_(fake) {}

    std::optional<DeviceDescription> describe(DeviceId id) override { return fake_.describe(id); }
    std::optional<BufferFrameSizeRange> bufferFrameSizeRange(DeviceId id) override {
        return fake_.bufferFrameSizeRange(id);
    }
    std::optional<IOProcHandle> createIOProc(DeviceId id, IOProcCallback callback, void* ctx) override {
        return fake_.createIOProc(id, callback, ctx);
    }
    void destroyIOProc(IOProcHandle handle) override { fake_.destroyIOProc(handle); }
    bool start(IOProcHandle handle) override { return fake_.start(handle); }
    void stop(IOProcHandle handle) override { fake_.stop(handle); }
    std::optional<ListenerToken> addListener(DeviceId id, PropertyKind kind, dispatch_queue_t queue,
                                             PropertyListener callback, void* ctx) override {
        return fake_.addListener(id, kind, queue, callback, ctx);
    }
    void removeListener(ListenerToken token) override { fake_.removeListener(token); }

private:
    FakeBackend& fake_;
};

StreamDescription int16Stream(std::uint32_t channels) {
    StreamDescription stream;
    stream.formatId = kAudioFormatLinearPCM;
    stream.formatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    stream.bitsPerChannel = 16;
    stream.channelsPerFrame = channels;
    return stream;
}

// Drives the engine's IOProcs through the fake on the test thread: one input and one output
// cycle of kFrames per step, both clocks at kRate and running on when a side is skipped.
class Pump {
public:
    using Signal = std::function<float(std::uint32_t channel, std::uint64_t frame)>;
    // Returns the device sample time of a cycle, or nullopt for an invalid time stamp.
    using SampleTime = std::function<std::optional<double>(std::uint64_t step)>;

    Pump(FakeBackend& fake, const DeviceDescription& input, const DeviceDescription& output)
        : fake_(fake),
          inputLocations_(mapChannels(input.inputStreams)),
          outputLocations_(mapChannels(output.outputStreams)),
          inputList_(input.inputStreams, kFrames),
          outputList_(output.outputStreams, kFrames) {}

    void setSignal(Signal signal) { signal_ = std::move(signal); }

    void setSampleTimes(SampleTime input, SampleTime output) {
        inputSampleTime_ = std::move(input);
        outputSampleTime_ = std::move(output);
    }

    void run(int steps, bool input = true, bool output = true) {
        for (int i = 0; i < steps; ++i) {
            if (input) {
                runInput();
            }
            if (output) {
                runOutput();
            }
            ++step_;
        }
    }

    float sample(std::uint32_t deviceChannel, std::uint32_t frame) {
        return outputList_.sample(outputLocations_[deviceChannel], frame);
    }

    double peak(std::uint32_t deviceChannel) {
        double p = 0.0;
        for (std::uint32_t i = 0; i < kFrames; ++i) {
            p = std::max(p, static_cast<double>(std::fabs(sample(deviceChannel, i))));
        }
        return p;
    }

    double rms(std::uint32_t deviceChannel) {
        double sum = 0.0;
        for (std::uint32_t i = 0; i < kFrames; ++i) {
            const double x = sample(deviceChannel, i);
            sum += x * x;
        }
        return std::sqrt(sum / kFrames);
    }

    std::size_t outputChannels() const { return outputLocations_.size(); }

    void prefillOutput(float value) {
        for (std::uint32_t c = 0; c < outputLocations_.size(); ++c) {
            for (std::uint32_t i = 0; i < kFrames; ++i) {
                outputList_.sample(outputLocations_[c], i) = value;
            }
        }
    }

    // An extra input cycle without a buffer list, between two regular steps.
    void runInputWithoutData() {
        const double now = static_cast<double>(step_ * kFrames) / kRate;
        const IOCycle cycle{nullptr, nullptr, kFrames, now, 0.0, 0.0, 1.0};
        for (IOProcHandle handle : fake_.ioProcs(kInput)) {
            fake_.runCycle(handle, cycle);
        }
    }

    bool lastOutputRan() const { return lastOutputRan_; }

    void resetPeaks() { peaks_.assign(outputLocations_.size(), 0.0); }
    double runningPeak(std::uint32_t deviceChannel) const { return peaks_[deviceChannel]; }

private:
    void runInput() {
        for (std::uint32_t c = 0; c < inputLocations_.size(); ++c) {
            for (std::uint32_t i = 0; i < kFrames; ++i) {
                inputList_.sample(inputLocations_[c], i) = signal_ ? signal_(c, inputFrame_ + i) : 0.0f;
            }
        }
        inputFrame_ += kFrames;
        const double now = static_cast<double>((step_ + 1) * kFrames) / kRate;
        IOCycle cycle{inputList_.get(), nullptr, kFrames, now, 0.0, 0.0, 1.0};
        if (inputSampleTime_) {
            const std::optional<double> time = inputSampleTime_(step_);
            cycle.inputSampleTimeValid = time.has_value();
            cycle.inputSampleTime = time.value_or(0.0);
        }
        for (IOProcHandle handle : fake_.ioProcs(kInput)) {
            fake_.runCycle(handle, cycle);
        }
    }

    void runOutput() {
        const double now = static_cast<double>(step_ * kFrames) / kRate;
        IOCycle cycle{nullptr, outputList_.get(), kFrames, now, 0.0, 0.0, 1.0};
        if (outputSampleTime_) {
            const std::optional<double> time = outputSampleTime_(step_);
            cycle.outputSampleTimeValid = time.has_value();
            cycle.outputSampleTime = time.value_or(0.0);
        }
        lastOutputRan_ = false;
        for (IOProcHandle handle : fake_.ioProcs(kOutput)) {
            lastOutputRan_ = fake_.runCycle(handle, cycle) || lastOutputRan_;
        }
        peaks_.resize(outputLocations_.size(), 0.0);
        for (std::uint32_t c = 0; c < outputLocations_.size(); ++c) {
            peaks_[c] = std::max(peaks_[c], peak(c));
        }
    }

    FakeBackend& fake_;
    std::vector<ChannelLocation> inputLocations_;
    std::vector<ChannelLocation> outputLocations_;
    FakeBufferList inputList_;
    FakeBufferList outputList_;
    Signal signal_;
    SampleTime inputSampleTime_;
    SampleTime outputSampleTime_;
    std::uint64_t inputFrame_ = 0;
    std::uint64_t step_ = 0;
    bool lastOutputRan_ = false;
    std::vector<double> peaks_;
};

class Rig {
public:
    Rig() : Rig(makeDevice(kInput, {float32Stream(2, true)}, {}), makeDevice(kOutput, {}, {float32Stream(8, false)})) {}

    Rig(const DeviceDescription& input, const DeviceDescription& output) : input_(input), output_(output) {
        fake.setDevice(input);
        fake.setDevice(output);
        fake.setDevice(makeDevice(kOther, {float32Stream(2, true)}, {float32Stream(2, true)}));
        fake.setBufferFrameSizeRange(kInput, {16, 512});
        fake.setBufferFrameSizeRange(kOutput, {16, 512});
        engine = sixfold::engine::createWithBackend(std::make_unique<ForwardingBackend>(fake));
        pump = std::make_unique<Pump>(fake, input, output);
    }

    ~Rig() {
        sf_engine_destroy(engine);
        fake.stopCycleThreads();
    }

    SfRouteConfig config() const {
        SfRouteConfig c;
        sf_route_config_default(&c);
        c.input_device = kInput;
        c.output_device = kOutput;
        return c;
    }

    SfStats stats() {
        SfStats s;
        REQUIRE(sf_engine_get_stats(engine, &s) == SF_OK);
        return s;
    }

    SfRouteState state() { return stats().state; }

    void drain() { sixfold::engine::drainEvents(engine); }

    void startRunning(const SfRouteConfig& c) {
        REQUIRE(sf_engine_start(engine, &c) == SF_OK);
        pump->run(20);
        REQUIRE(state() == SF_ROUTE_RUNNING);
    }

    bool allProcsRunning() {
        for (DeviceId id : {kInput, kOutput}) {
            const std::vector<IOProcHandle> procs = fake.ioProcs(id);
            if (procs.size() != 1 || !fake.isRunning(procs[0])) {
                return false;
            }
        }
        return true;
    }

    FakeBackend fake;
    SixfoldEngine* engine = nullptr;
    std::unique_ptr<Pump> pump;

private:
    DeviceDescription input_;
    DeviceDescription output_;
};

float sine(std::uint64_t frame, double hz, double amplitude) {
    return static_cast<float>(amplitude * std::sin(2.0 * kPi * hz * static_cast<double>(frame) / kRate));
}

Pump::Signal correlatedSine() {
    return [](std::uint32_t, std::uint64_t frame) { return sine(frame, 1000.0, 0.5); };
}

bool statsAreZero(const SfStats& s) {
    return s.state == SF_ROUTE_IDLE && s.input_rate == 0.0 && s.output_rate == 0.0 && s.input_buffer_frames == 0 &&
           s.output_buffer_frames == 0 && s.fill_frames == 0.0 && s.target_fill_frames == 0.0 && s.ratio == 0.0 &&
           s.drift_ppm == 0.0 && s.underruns == 0 && s.overruns == 0 && s.excess_discards == 0 &&
           s.input_overloads == 0 && s.output_overloads == 0 && s.input_rate_scalar == 0.0 &&
           s.output_rate_scalar == 0.0 && s.internal_latency_ms == 0.0 && s.input_callbacks == 0 &&
           s.output_callbacks == 0 && s.input_discontinuities == 0 && s.output_discontinuities == 0 &&
           s.last_input_gap_frames == 0.0 && s.last_output_gap_frames == 0.0 && s.last_input_gap_sec == 0.0 &&
           s.last_output_gap_sec == 0.0 && s.input_format == SF_FORMAT_NONE && s.active_mode == SF_ACTIVE_UPMIX &&
           s.mode_switches == 0 && s.input_seam_fades == 0 && s.output_gap_fades == 0 &&
           s.input_seams_skipped == 0;
}

Pump::SampleTime steadyClock(double offset = 0.0) {
    return [offset](std::uint64_t step) -> std::optional<double> {
        return offset + static_cast<double>(step * kFrames);
    };
}

}

TEST_CASE("engine start in IDLE primes and starts both devices; stop returns to IDLE; stop in IDLE fails") {
    Rig rig;
    CHECK(sf_engine_stop(rig.engine) == SF_ERR_NOT_RUNNING);

    const SfRouteConfig config = rig.config();
    REQUIRE(sf_engine_start(rig.engine, &config) == SF_OK);
    CHECK(rig.state() == SF_ROUTE_PRIMING);
    CHECK(rig.allProcsRunning());
    CHECK(rig.fake.listeners(kInput).size() == 5);
    CHECK(rig.fake.listeners(kOutput).size() == 5);
    const SfStats priming = rig.stats();
    CHECK(priming.input_rate == kRate);
    CHECK(priming.output_rate == kRate);
    CHECK(priming.input_callbacks == 0);

    rig.pump->run(20);
    const SfStats running = rig.stats();
    CHECK(running.state == SF_ROUTE_RUNNING);
    CHECK(running.input_callbacks == 20);
    CHECK(running.output_callbacks == 20);
    CHECK(running.input_buffer_frames == kFrames);
    CHECK(running.output_buffer_frames == kFrames);
    CHECK(running.target_fill_frames == 512.0 + 512.0 + 96.0);
    CHECK(running.underruns == 0);
    CHECK(running.ratio == doctest::Approx(1.0).epsilon(1e-3));
    CHECK(running.input_rate_scalar == 1.0);

    CHECK(sf_engine_stop(rig.engine) == SF_OK);
    CHECK(statsAreZero(rig.stats()));
    CHECK(rig.fake.ioProcCount() == 0);
    CHECK(rig.fake.listenerCount() == 0);
    CHECK(sf_engine_stop(rig.engine) == SF_ERR_NOT_RUNNING);
}

TEST_CASE("engine start while PRIMING or RUNNING returns SF_ERR_ALREADY_RUNNING and changes nothing") {
    Rig rig;
    SfRouteConfig config = rig.config();
    REQUIRE(sf_engine_start(rig.engine, &config) == SF_OK);
    const std::size_t calls = rig.fake.calls().size();
    SfRouteConfig other = config;
    other.output_map[0] = 7;
    CHECK(sf_engine_start(rig.engine, &other) == SF_ERR_ALREADY_RUNNING);
    CHECK(rig.fake.calls().size() == calls);
    CHECK(rig.state() == SF_ROUTE_PRIMING);

    rig.pump->run(20);
    REQUIRE(rig.state() == SF_ROUTE_RUNNING);
    CHECK(sf_engine_start(rig.engine, &config) == SF_ERR_ALREADY_RUNNING);
    CHECK(rig.fake.calls().size() == calls);
    CHECK(rig.state() == SF_ROUTE_RUNNING);
    CHECK(rig.allProcsRunning());
}

TEST_CASE("engine start returns validation errors unchanged and stays IDLE without leftovers") {
    Rig rig;
    rig.fake.setDevice(makeDevice(44, {float32Stream(2, true)}, {int16Stream(8)}));
    rig.fake.setDevice(makeDevice(55, {float32Stream(2, true)}, {}, 192000.0));
    rig.fake.setDevice(makeDevice(66, {float32Stream(2, true)}, {}));
    rig.fake.setAlive(66, false);

    struct Case {
        const char* name;
        std::function<void(SfRouteConfig&)> change;
        int32_t expected;
    };
    const std::vector<Case> cases = {
        {"intensity above 1", [](SfRouteConfig& c) { c.intensity = 1.5f; }, SF_ERR_INVALID_ARGUMENT},
        {"crossover below 40", [](SfRouteConfig& c) { c.crossover_hz = 30.0f; }, SF_ERR_INVALID_ARGUMENT},
        {"lfe gain above 10", [](SfRouteConfig& c) { c.lfe_gain_db = 11.0f; }, SF_ERR_INVALID_ARGUMENT},
        {"safety above 20", [](SfRouteConfig& c) { c.safety_ms = 25.0f; }, SF_ERR_INVALID_ARGUMENT},
        {"same device", [](SfRouteConfig& c) { c.input_device = kOutput; }, SF_ERR_INVALID_ARGUMENT},
        {"unknown device", [](SfRouteConfig& c) { c.output_device = 99; }, SF_ERR_DEVICE_NOT_FOUND},
        {"dead device", [](SfRouteConfig& c) { c.input_device = 66; }, SF_ERR_DEVICE_NOT_FOUND},
        {"unknown device before channel range",
         [](SfRouteConfig& c) {
             c.output_device = 99;
             c.input_right = 9;
         },
         SF_ERR_DEVICE_NOT_FOUND},
        {"input channel beyond device", [](SfRouteConfig& c) { c.input_right = 2; }, SF_ERR_CHANNEL_OUT_OF_RANGE},
        {"output channel beyond device", [](SfRouteConfig& c) { c.output_map[5] = 8; }, SF_ERR_CHANNEL_OUT_OF_RANGE},
        {"duplicate map entry", [](SfRouteConfig& c) { c.output_map[5] = 0; }, SF_ERR_INVALID_ARGUMENT},
        {"int16 output stream", [](SfRouteConfig& c) { c.output_device = 44; }, SF_ERR_FORMAT_UNSUPPORTED},
        {"rate ratio 192k to 48k", [](SfRouteConfig& c) { c.input_device = 55; }, SF_ERR_FORMAT_UNSUPPORTED},
    };
    for (const Case& c : cases) {
        CAPTURE(c.name);
        SfRouteConfig config = rig.config();
        c.change(config);
        CHECK(sf_engine_start(rig.engine, &config) == c.expected);
        CHECK(statsAreZero(rig.stats()));
        CHECK(rig.fake.ioProcCount() == 0);
        CHECK(rig.fake.listenerCount() == 0);
    }
    CHECK(rig.fake.callCount(CallKind::CreateIOProc) == 0);

    const SfRouteConfig mono = [&] {
        SfRouteConfig c = rig.config();
        c.input_right = 0;
        return c;
    }();
    CHECK(sf_engine_start(rig.engine, &mono) == SF_OK);
    CHECK(rig.state() == SF_ROUTE_PRIMING);
    CHECK(sf_engine_start(rig.engine, nullptr) == SF_ERR_INVALID_ARGUMENT);
    CHECK(rig.state() == SF_ROUTE_PRIMING);
}

TEST_CASE("engine start maps IOProc, start and listener failures to SF_ERR_DEVICE_START_FAILED") {
    const std::vector<std::function<void(FakeBackend&)>> failures = {
        [](FakeBackend& f) { f.failCreateIOProc(kInput); },  [](FakeBackend& f) { f.failCreateIOProc(kOutput); },
        [](FakeBackend& f) { f.failStart(kInput); },         [](FakeBackend& f) { f.failStart(kOutput); },
        [](FakeBackend& f) { f.failAddListener(kInput); },   [](FakeBackend& f) { f.failAddListener(kOutput); },
    };
    for (std::size_t i = 0; i < failures.size(); ++i) {
        CAPTURE(i);
        Rig rig;
        failures[i](rig.fake);
        const SfRouteConfig config = rig.config();
        CHECK(sf_engine_start(rig.engine, &config) == SF_ERR_DEVICE_START_FAILED);
        CHECK(statsAreZero(rig.stats()));
        CHECK(rig.fake.ioProcCount() == 0);
        CHECK(rig.fake.listenerCount() == 0);
        CHECK(sf_engine_stop(rig.engine) == SF_ERR_NOT_RUNNING);
    }
}

TEST_CASE("engine stops the route itself on device loss and format changes; stop then returns to IDLE") {
    struct Case {
        DeviceId device;
        PropertyKind kind;
        SfRouteState expected;
    };
    for (const Case c : {Case{kInput, PropertyKind::Alive, SF_ROUTE_STOPPED_DEVICE_LOST},
                         Case{kOutput, PropertyKind::Alive, SF_ROUTE_STOPPED_DEVICE_LOST},
                         Case{kInput, PropertyKind::NominalRate, SF_ROUTE_STOPPED_FORMAT_CHANGED},
                         Case{kOutput, PropertyKind::StreamFormat, SF_ROUTE_STOPPED_FORMAT_CHANGED},
                         Case{kOutput, PropertyKind::StreamConfiguration, SF_ROUTE_STOPPED_FORMAT_CHANGED}}) {
        CAPTURE(c.device);
        CAPTURE(static_cast<int>(c.kind));
        Rig rig;
        rig.startRunning(rig.config());
        REQUIRE(rig.fake.fire(c.device, c.kind) == 1);
        rig.drain();

        const SfStats stopped = rig.stats();
        CHECK(stopped.state == c.expected);
        CHECK(stopped.input_callbacks == 20);
        CHECK(stopped.output_callbacks == 20);
        CHECK(stopped.input_rate == kRate);
        CHECK(stopped.target_fill_frames == 1120.0);
        CHECK(rig.fake.ioProcCount() == 2);
        for (DeviceId id : {kInput, kOutput}) {
            CHECK_FALSE(rig.fake.isRunning(rig.fake.ioProcs(id)[0]));
        }
        rig.pump->run(3);
        CHECK(rig.stats().output_callbacks == 20);

        SfMeters meters;
        CHECK(sf_engine_get_meters(rig.engine, &meters) == SF_OK);
        CHECK(sf_engine_set_intensity(rig.engine, 0.3f) == SF_OK);
        CHECK(sf_engine_set_test_tone(rig.engine, 2) == SF_OK);

        CHECK(sf_engine_stop(rig.engine) == SF_OK);
        CHECK(statsAreZero(rig.stats()));
        CHECK(rig.fake.ioProcCount() == 0);
        CHECK(rig.fake.listenerCount() == 0);
    }
}

TEST_CASE("engine counts processor overloads per side without stopping") {
    Rig rig;
    rig.startRunning(rig.config());
    rig.fake.fire(kInput, PropertyKind::ProcessorOverload);
    rig.fake.fire(kOutput, PropertyKind::ProcessorOverload);
    rig.fake.fire(kOutput, PropertyKind::ProcessorOverload);
    rig.drain();
    const SfStats stats = rig.stats();
    CHECK(stats.state == SF_ROUTE_RUNNING);
    CHECK(stats.input_overloads == 1);
    CHECK(stats.output_overloads == 2);
}

TEST_CASE("engine start after STOPPED_DEVICE_LOST tears the old route down and starts a new one") {
    Rig rig;
    rig.startRunning(rig.config());
    rig.fake.setAlive(kOutput, false);
    rig.fake.fire(kOutput, PropertyKind::Alive);
    rig.drain();
    REQUIRE(rig.state() == SF_ROUTE_STOPPED_DEVICE_LOST);

    const SfRouteConfig config = rig.config();
    CHECK(sf_engine_start(rig.engine, &config) == SF_ERR_DEVICE_NOT_FOUND);
    CHECK(statsAreZero(rig.stats()));
    CHECK(rig.fake.ioProcCount() == 0);
    CHECK(rig.fake.listenerCount() == 0);

    rig.fake.setAlive(kOutput, true);
    rig.startRunning(config);
    rig.fake.fire(kInput, PropertyKind::NominalRate);
    rig.drain();
    REQUIRE(rig.state() == SF_ROUTE_STOPPED_FORMAT_CHANGED);

    REQUIRE(sf_engine_start(rig.engine, &config) == SF_OK);
    const SfStats fresh = rig.stats();
    CHECK(fresh.state == SF_ROUTE_PRIMING);
    CHECK(fresh.input_callbacks == 0);
    CHECK(rig.fake.ioProcCount() == 2);
    CHECK(rig.fake.listenerCount() == 10);
    CHECK(rig.allProcsRunning());
}

TEST_CASE("engine setters validate in every state and apply live; start overrides values set in IDLE") {
    Rig rig;
    rig.pump->setSignal(correlatedSine());
    const std::uint32_t centre = 2;
    const std::uint32_t lfe = 3;

    CHECK(sf_engine_set_intensity(rig.engine, -0.1f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_intensity(rig.engine, std::numeric_limits<float>::quiet_NaN()) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_bass_management(rig.engine, 0x40, 80.0f, 0.0f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_bass_management(rig.engine, 0x3, 201.0f, 0.0f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_bass_management(rig.engine, 0x3, 80.0f, -21.0f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_test_tone(rig.engine, 6) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_test_tone(rig.engine, -2) == SF_ERR_INVALID_ARGUMENT);

    CHECK(sf_engine_set_intensity(rig.engine, 1.0f) == SF_OK);
    CHECK(sf_engine_set_bass_management(rig.engine, 0x3, 80.0f, 0.0f) == SF_OK);
    SfRouteConfig config = rig.config();
    config.intensity = 0.0f;
    config.small_mask = 0;
    rig.startRunning(config);
    rig.pump->run(10);
    CHECK(rig.pump->peak(centre) == 0.0);
    CHECK(rig.pump->peak(lfe) == 0.0);
    CHECK(rig.pump->peak(0) == doctest::Approx(0.5).epsilon(0.01));

    CHECK(sf_engine_set_intensity(rig.engine, 1.0f) == SF_OK);
    rig.pump->run(10);
    CHECK(rig.pump->peak(centre) == doctest::Approx(0.5).epsilon(0.01));
    CHECK(sf_engine_set_intensity(rig.engine, 2.0f) == SF_ERR_INVALID_ARGUMENT);
    rig.pump->run(10);
    CHECK(rig.pump->peak(centre) == doctest::Approx(0.5).epsilon(0.01));

    CHECK(sf_engine_stop(rig.engine) == SF_OK);
    CHECK(sf_engine_set_intensity(rig.engine, 0.0f) == SF_OK);
    config.intensity = 1.0f;
    rig.startRunning(config);
    rig.pump->run(10);
    CHECK(rig.pump->peak(centre) == doctest::Approx(0.5).epsilon(0.01));

}

TEST_CASE("engine bass management applies live; start overrides the value set in IDLE") {
    Rig rig;
    rig.pump->setSignal([](std::uint32_t, std::uint64_t frame) { return sine(frame, 30.0, 0.5); });
    const std::uint32_t left = 0;
    const std::uint32_t lfe = 3;
    auto settle = [&rig] {
        rig.pump->run(30);
        rig.pump->resetPeaks();
        rig.pump->run(10);
    };

    CHECK(sf_engine_set_bass_management(rig.engine, 0x3, 80.0f, 0.0f) == SF_OK);
    SfRouteConfig config = rig.config();
    config.intensity = 0.0f;
    config.small_mask = 0;
    rig.startRunning(config);
    settle();
    CHECK(rig.pump->runningPeak(lfe) == 0.0);
    CHECK(rig.pump->runningPeak(left) == doctest::Approx(0.5).epsilon(0.01));

    // L = R at 30 Hz, both small, crossover 80 Hz: LFE = L + 6.02 dB, the mains lose >= 20 dB.
    CHECK(sf_engine_set_bass_management(rig.engine, 0x3, 80.0f, 0.0f) == SF_OK);
    settle();
    CHECK(rig.pump->runningPeak(lfe) == doctest::Approx(1.0).epsilon(0.12));
    CHECK(rig.pump->runningPeak(left) < 0.05);
    CHECK(sf_engine_set_bass_management(rig.engine, 0x3, 300.0f, 0.0f) == SF_ERR_INVALID_ARGUMENT);
    settle();
    CHECK(rig.pump->runningPeak(lfe) == doctest::Approx(1.0).epsilon(0.12));

    CHECK(sf_engine_stop(rig.engine) == SF_OK);
    CHECK(sf_engine_set_bass_management(rig.engine, 0, 80.0f, 0.0f) == SF_OK);
    config.small_mask = 0x3;
    config.lfe_gain_db = -6.0f;
    rig.startRunning(config);
    settle();
    CHECK(rig.pump->runningPeak(lfe) == doctest::Approx(0.5).epsilon(0.12));
}

TEST_CASE("engine test tone is reset to -1 by start and stop") {
    Rig rig;
    const std::uint32_t centre = 2;
    CHECK(sf_engine_set_test_tone(rig.engine, centre) == SF_OK);
    rig.startRunning(rig.config());
    rig.pump->run(10);
    for (std::uint32_t c = 0; c < rig.pump->outputChannels(); ++c) {
        CAPTURE(c);
        CHECK(rig.pump->peak(c) == 0.0);
    }

    CHECK(sf_engine_set_test_tone(rig.engine, centre) == SF_OK);
    rig.pump->run(10);
    CHECK(rig.pump->rms(centre) == doctest::Approx(0.1).epsilon(0.02));

    CHECK(sf_engine_stop(rig.engine) == SF_OK);
    rig.startRunning(rig.config());
    rig.pump->run(10);
    for (std::uint32_t c = 0; c < rig.pump->outputChannels(); ++c) {
        CAPTURE(c);
        CHECK(rig.pump->peak(c) == 0.0);
    }
}

TEST_CASE("engine output IOProc writes the six channels to the mapped positions and zeros elsewhere") {
    const DeviceDescription input =
        makeDevice(kInput, {float32Stream(4, true), float32Stream(2, false)}, {float32Stream(2, true)});
    const DeviceDescription output = makeDevice(
        kOutput, {float32Stream(1, true)}, {float32Stream(3, true), float32Stream(3, false), float32Stream(2, true)});
    Rig rig(input, output);
    SfRouteConfig config = rig.config();
    const std::uint32_t map[SF_OUTPUT_CHANNELS] = {7, 0, 4, 2, 5, 1};
    std::copy(std::begin(map), std::end(map), std::begin(config.output_map));
    config.input_left = 5;
    config.input_right = 2;
    config.intensity = 0.0f;
    rig.pump->setSignal([](std::uint32_t channel, std::uint64_t) { return 0.1f * static_cast<float>(channel + 1); });
    rig.startRunning(config);

    rig.pump->prefillOutput(9.0f);
    rig.pump->run(1);
    for (std::uint32_t i = 0; i < kFrames; ++i) {
        REQUIRE(rig.pump->sample(7, i) == doctest::Approx(0.6).epsilon(1e-5));
        REQUIRE(rig.pump->sample(0, i) == doctest::Approx(0.3).epsilon(1e-5));
        for (std::uint32_t channel : {4u, 2u, 5u, 1u, 3u, 6u}) {
            REQUIRE(rig.pump->sample(channel, i) == 0.0f);
        }
    }

    rig.pump->setSignal(nullptr);
    rig.pump->run(10);
    for (std::int32_t tone = 0; tone < SF_OUTPUT_CHANNELS; ++tone) {
        CAPTURE(tone);
        REQUIRE(sf_engine_set_test_tone(rig.engine, tone) == SF_OK);
        rig.pump->run(10);
        rig.pump->prefillOutput(9.0f);
        rig.pump->run(1);
        for (std::uint32_t channel = 0; channel < 8; ++channel) {
            CAPTURE(channel);
            if (channel == map[tone]) {
                CHECK(rig.pump->rms(channel) == doctest::Approx(0.1).epsilon(0.05));
            } else {
                CHECK(rig.pump->peak(channel) == 0.0);
            }
        }
    }
}

TEST_CASE("engine input stall is not a stop: one underrun, PRIMING until the input returns") {
    Rig rig;
    rig.pump->setSignal(correlatedSine());
    rig.startRunning(rig.config());
    rig.pump->run(10, false, true);
    SfStats stalled = rig.stats();
    CHECK(stalled.state == SF_ROUTE_PRIMING);
    CHECK(stalled.underruns == 1);
    CHECK(rig.allProcsRunning());

    rig.pump->run(10);
    const SfStats resumed = rig.stats();
    CHECK(resumed.state == SF_ROUTE_RUNNING);
    CHECK(resumed.underruns == 1);
    CHECK(rig.pump->peak(0) > 0.1);
}

TEST_CASE("engine output stall is not a stop: the ring fills and overruns grow") {
    Rig rig;
    const SfRouteConfig config = rig.config();
    REQUIRE(sf_engine_start(rig.engine, &config) == SF_OK);
    // Ring capacity 8965 frames: 17 blocks of 512 fit, the 18th is cut short.
    rig.pump->run(17, true, false);
    CHECK(rig.stats().overruns == 0);
    rig.pump->run(3, true, false);
    const SfStats stats = rig.stats();
    CHECK(stats.overruns == 3);
    CHECK(stats.state == SF_ROUTE_PRIMING);
    CHECK(rig.allProcsRunning());
}

TEST_CASE("engine stats and meters: zeros in IDLE, NULL arguments rejected, meters follow the signal") {
    Rig rig;
    SfMeters meters;
    std::memset(&meters, 0x7f, sizeof(meters));
    CHECK(sf_engine_get_meters(rig.engine, &meters) == SF_OK);
    CHECK(meters.input_peak[0] == 0.0f);
    CHECK(meters.output_rms[5] == 0.0f);
    CHECK(sf_engine_get_meters(rig.engine, nullptr) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_get_stats(rig.engine, nullptr) == SF_ERR_INVALID_ARGUMENT);

    rig.pump->setSignal([](std::uint32_t channel, std::uint64_t frame) {
        return channel == 0 ? sine(frame, 1000.0, 0.5) : 0.0f;
    });
    SfRouteConfig config = rig.config();
    config.intensity = 0.0f;
    rig.startRunning(config);
    CHECK(sf_engine_get_meters(rig.engine, &meters) == SF_OK);
    rig.pump->run(10);
    CHECK(sf_engine_get_meters(rig.engine, &meters) == SF_OK);
    rig.pump->run(1);
    CHECK(sf_engine_get_meters(rig.engine, &meters) == SF_OK);
    CHECK(meters.input_peak[0] == doctest::Approx(0.5).epsilon(1e-4));
    CHECK(meters.input_rms[0] == doctest::Approx(0.5 / std::sqrt(2.0)).epsilon(1e-3));
    CHECK(meters.input_peak[1] == 0.0f);
    CHECK(meters.output_peak[0] == doctest::Approx(0.5).epsilon(1e-3));
    CHECK(meters.output_peak[1] == 0.0f);
    CHECK(meters.output_peak[2] == 0.0f);

    CHECK(sf_engine_stop(rig.engine) == SF_OK);
    CHECK(sf_engine_get_meters(rig.engine, &meters) == SF_OK);
    CHECK(meters.input_peak[0] == 0.0f);
}

TEST_CASE("engine destroy stops a running route and releases devices and listeners") {
    FakeBackend fake;
    fake.setDevice(makeDevice(kInput, {float32Stream(2, true)}, {}));
    fake.setDevice(makeDevice(kOutput, {}, {float32Stream(6, true)}));
    SixfoldEngine* engine = sixfold::engine::createWithBackend(std::make_unique<ForwardingBackend>(fake));
    REQUIRE(engine != nullptr);
    SfRouteConfig config;
    sf_route_config_default(&config);
    config.input_device = kInput;
    config.output_device = kOutput;
    REQUIRE(sf_engine_start(engine, &config) == SF_OK);
    REQUIRE(fake.ioProcCount() == 2);

    sf_engine_destroy(engine);
    CHECK(fake.ioProcCount() == 0);
    CHECK(fake.listenerCount() == 0);
    CHECK(fake.callCount(CallKind::Stop) >= 2);
    CHECK(fake.callCount(CallKind::DestroyIOProc) == 2);
    sf_engine_destroy(nullptr);
}

TEST_CASE("engine device-lost event delivered during destroy does not touch freed state") {
    for (const bool running : {false, true}) {
        CAPTURE(running);
        FakeBackend fake;
        fake.setDevice(makeDevice(kInput, {float32Stream(2, true)}, {}));
        fake.setDevice(makeDevice(kOutput, {}, {float32Stream(6, true)}));
        SixfoldEngine* engine = sixfold::engine::createWithBackend(std::make_unique<ForwardingBackend>(fake));
        SfRouteConfig config;
        sf_route_config_default(&config);
        config.input_device = kInput;
        config.output_device = kOutput;
        REQUIRE(sf_engine_start(engine, &config) == SF_OK);
        Pump pump(fake, *fake.describe(kInput), *fake.describe(kOutput));
        if (running) {
            pump.run(20);
        }
        std::atomic<int> fired{0};
        fake.setBeforeRemoveListener([&fake, &fired](ListenerToken token) {
            if (fake.fireListener(token)) {
                fired.fetch_add(1);
            }
        });
        sf_engine_destroy(engine);
        CHECK(fired.load() == 10);
        CHECK(fake.listenerCount() == 0);
        CHECK(fake.ioProcCount() == 0);
    }
}

TEST_CASE("engine device-lost event during stop's drain completes without deadlock") {
    Rig rig;
    rig.startRunning(rig.config());
    rig.fake.setBeforeRemoveListener([&rig](ListenerToken token) {
        rig.fake.setAlive(kOutput, false);
        rig.fake.fireListener(token);
    });

    std::promise<int32_t> result;
    std::future<int32_t> done = result.get_future();
    std::thread control([&rig, &result] { result.set_value(sf_engine_stop(rig.engine)); });
    const bool finished = done.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    if (!finished) {
        std::fprintf(stderr, "sf_engine_stop deadlocked with a device-lost event during its drain\n");
        std::_Exit(EXIT_FAILURE);
    }
    control.join();
    CHECK(done.get() == SF_OK);
    CHECK(statsAreZero(rig.stats()));
    CHECK(rig.fake.listenerCount() == 0);
    CHECK(rig.fake.ioProcCount() == 0);
}

TEST_CASE("engine stop with audio threads running fades out before it stops the devices") {
    Rig rig;
    const SfRouteConfig config = rig.config();
    REQUIRE(sf_engine_start(rig.engine, &config) == SF_OK);
    REQUIRE(sf_engine_set_test_tone(rig.engine, 0) == SF_OK);

    const DeviceDescription input = *rig.fake.describe(kInput);
    const DeviceDescription output = *rig.fake.describe(kOutput);
    std::atomic<bool> quit{false};
    std::atomic<std::uint64_t> cycles{0};
    std::vector<float> lastWritten(kFrames, 1.0f);
    std::thread audio([&] {
        Pump pump(rig.fake, input, output);
        while (!quit.load()) {
            pump.run(1);
            if (pump.lastOutputRan()) {
                for (std::uint32_t i = 0; i < kFrames; ++i) {
                    lastWritten[i] = pump.sample(0, i);
                }
                cycles.fetch_add(1);
            }
        }
    });
    while (cycles.load() < 40) {
        std::this_thread::yield();
    }
    CHECK(rig.state() == SF_ROUTE_RUNNING);
    CHECK(sf_engine_stop(rig.engine) == SF_OK);
    quit.store(true);
    audio.join();

    CHECK(cycles.load() > 40);
    // The fade ends inside the last block the output proc wrote; it may share the block with the fade tail.
    CHECK(lastWritten.back() == 0.0f);
    for (std::uint32_t i = kFrames - 16; i < kFrames; ++i) {
        CHECK(std::fabs(lastWritten[i]) < 0.001f);
    }
    CHECK(statsAreZero(rig.stats()));
}

TEST_CASE("engine ignores a stale stop work item of route 1 delivered after route 2 started") {
    Rig rig;
    rig.startRunning(rig.config());
    rig.fake.holdEvents(true);
    REQUIRE(rig.fake.fire(kOutput, PropertyKind::Alive) == 1);
    REQUIRE(rig.fake.fire(kInput, PropertyKind::StreamFormat) == 1);
    rig.fake.holdEvents(false);

    CHECK(sf_engine_stop(rig.engine) == SF_OK);
    const SfRouteConfig config = rig.config();
    REQUIRE(sf_engine_start(rig.engine, &config) == SF_OK);
    CHECK(rig.fake.releaseHeldEvents() == 2);
    rig.drain();
    CHECK(rig.state() == SF_ROUTE_PRIMING);
    CHECK(rig.allProcsRunning());
    rig.pump->run(20);
    CHECK(rig.state() == SF_ROUTE_RUNNING);

    rig.fake.fire(kOutput, PropertyKind::Alive);
    rig.drain();
    CHECK(rig.state() == SF_ROUTE_STOPPED_DEVICE_LOST);
}

TEST_CASE("engine counts no sample time discontinuity over 1000 contiguous cycles") {
    Rig rig;
    rig.pump->setSampleTimes(steadyClock(1000.25), steadyClock(-77.0));
    const SfRouteConfig config = rig.config();
    REQUIRE(sf_engine_start(rig.engine, &config) == SF_OK);

    rig.pump->run(1000);
    const SfStats s = rig.stats();
    CHECK(s.input_callbacks == 1000);
    CHECK(s.output_callbacks == 1000);
    CHECK(s.input_discontinuities == 0);
    CHECK(s.output_discontinuities == 0);
    CHECK(s.last_input_gap_frames == 0.0);
    CHECK(s.last_output_gap_frames == 0.0);
}

TEST_CASE("engine counts a +512 input sample time gap once with its size and time since route start") {
    Rig rig;
    rig.pump->setSampleTimes(
        [](std::uint64_t step) -> std::optional<double> {
            return static_cast<double>(step * kFrames) + (step >= 10 ? 512.0 : 0.0);
        },
        steadyClock());
    const SfRouteConfig config = rig.config();
    REQUIRE(sf_engine_start(rig.engine, &config) == SF_OK);

    rig.pump->run(30);
    const SfStats s = rig.stats();
    CHECK(s.input_discontinuities == 1);
    CHECK(s.last_input_gap_frames == 512.0);
    // The route starts at the first input cycle (step 0); the gap arrives at step 10.
    CHECK(s.last_input_gap_sec == doctest::Approx(10.0 * kFrames / kRate));
    CHECK(s.output_discontinuities == 0);
    CHECK(s.last_output_gap_frames == 0.0);
}

TEST_CASE("engine counts a -256 output sample time gap with a negative size") {
    Rig rig;
    rig.pump->setSampleTimes(steadyClock(), [](std::uint64_t step) -> std::optional<double> {
        return static_cast<double>(step * kFrames) - (step >= 5 ? 256.0 : 0.0);
    });
    const SfRouteConfig config = rig.config();
    REQUIRE(sf_engine_start(rig.engine, &config) == SF_OK);

    rig.pump->run(20);
    const SfStats s = rig.stats();
    CHECK(s.output_discontinuities == 1);
    CHECK(s.last_output_gap_frames == -256.0);
    CHECK(s.last_output_gap_sec == doctest::Approx(4.0 * kFrames / kRate));
    CHECK(s.input_discontinuities == 0);
}

TEST_CASE("engine counts sample time gaps above half a frame only") {
    Rig rig;
    rig.pump->setSampleTimes(
        [](std::uint64_t step) -> std::optional<double> {
            const double base = static_cast<double>(step * kFrames);
            return base + (step >= 4 ? 0.5 : 0.0) + (step >= 8 ? 0.625 : 0.0);
        },
        steadyClock());
    const SfRouteConfig config = rig.config();
    REQUIRE(sf_engine_start(rig.engine, &config) == SF_OK);

    rig.pump->run(12);
    const SfStats s = rig.stats();
    CHECK(s.input_discontinuities == 1);
    CHECK(s.last_input_gap_frames == 0.625);
}

TEST_CASE("engine does not count an invalid sample time and takes a new reference after it") {
    Rig rig;
    rig.pump->setSampleTimes(
        [](std::uint64_t step) -> std::optional<double> {
            if (step == 10) {
                return std::nullopt;
            }
            const double base = static_cast<double>(step * kFrames);
            return base + (step >= 11 ? 1000.0 : 0.0) + (step >= 20 ? 512.0 : 0.0);
        },
        steadyClock());
    const SfRouteConfig config = rig.config();
    REQUIRE(sf_engine_start(rig.engine, &config) == SF_OK);

    rig.pump->run(15);
    CHECK(rig.stats().input_discontinuities == 0);
    CHECK(rig.stats().last_input_gap_frames == 0.0);

    rig.pump->run(15);
    const SfStats s = rig.stats();
    CHECK(s.input_discontinuities == 1);
    CHECK(s.last_input_gap_frames == 512.0);
}

TEST_CASE("engine never counts the first cycle and resets the gap counters on a new start") {
    Rig rig;
    rig.pump->setSampleTimes(
        [](std::uint64_t step) -> std::optional<double> {
            return static_cast<double>(step * kFrames) + (step == 3 ? 100.0 : 0.0) + (step >= 20 ? 9000.0 : 0.0);
        },
        steadyClock());
    const SfRouteConfig config = rig.config();
    REQUIRE(sf_engine_start(rig.engine, &config) == SF_OK);
    rig.pump->run(20);
    REQUIRE(rig.stats().input_discontinuities == 2);

    REQUIRE(sf_engine_stop(rig.engine) == SF_OK);
    REQUIRE(sf_engine_start(rig.engine, &config) == SF_OK);
    CHECK(rig.stats().input_discontinuities == 0);
    rig.pump->run(10);
    const SfStats s = rig.stats();
    CHECK(s.input_discontinuities == 0);
    CHECK(s.last_input_gap_frames == 0.0);
}

namespace {

float channelLevel(std::uint32_t channel) {
    return 0.1f * static_cast<float>(channel + 1);
}

// Every frame of the last output block equals expected[c] on device channel c (within 1e-4 relative).
void checkLastBlock(Pump& pump, const std::vector<double>& expected) {
    for (std::uint32_t c = 0; c < expected.size(); ++c) {
        CAPTURE(c);
        for (std::uint32_t i = 0; i < kFrames; ++i) {
            if (expected[c] == 0.0) {
                REQUIRE(pump.sample(c, i) == 0.0f);
            } else {
                REQUIRE(pump.sample(c, i) == doctest::Approx(expected[c]).epsilon(1e-4));
            }
        }
    }
}

std::size_t startStopCalls(FakeBackend& fake) {
    return fake.callCount(CallKind::Start) + fake.callCount(CallKind::Stop);
}

// Six-channel input: L/R carry a 1 kHz sine, C carries DC while centreOn is set.
Pump::Signal surroundSignal(const bool& centreOn, float centre = 0.3f) {
    return [&centreOn, centre](std::uint32_t channel, std::uint64_t frame) {
        if (channel < 2) {
            return sine(frame, 1000.0, 0.5);
        }
        return channel == 2 && centreOn ? centre : 0.0f;
    };
}

SfRouteConfig sixRoleConfig(const Rig& rig) {
    SfRouteConfig c = rig.config();
    for (std::uint32_t i = 0; i < 4; ++i) {
        c.input_extra[i] = i + 2;
    }
    c.intensity = 0.0f;
    return c;
}

DeviceDescription sixChannelInput() {
    return makeDevice(kInput, {float32Stream(6, true)}, {});
}

DeviceDescription eightChannelOutput() {
    return makeDevice(kOutput, {}, {float32Stream(8, false)});
}

}

TEST_CASE("engine passthrough reads an interleaved 8-channel input and writes each 5.1 role to its output") {
    Rig rig(makeDevice(kInput, {float32Stream(8, true)}, {}), eightChannelOutput());
    rig.pump->setSignal([](std::uint32_t channel, std::uint64_t) { return channelLevel(channel); });
    SfRouteConfig config = rig.config();
    for (std::uint32_t i = 0; i < 4; ++i) {
        config.input_extra[i] = i + 2;
    }
    config.mode = SF_MODE_PASSTHROUGH;
    rig.startRunning(config);
    rig.pump->run(5);

    // Lb/Rb are unwired: device channels 6 and 7 carry 0.7/0.8 but must not reach Ls/Rs.
    checkLastBlock(*rig.pump, {0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.0, 0.0});
    const SfStats s = rig.stats();
    CHECK(s.input_format == SF_FORMAT_5_1);
    CHECK(s.active_mode == SF_ACTIVE_PASSTHROUGH);
    CHECK(s.mode_switches == 0);
}

TEST_CASE("engine passthrough reads 8 mono non-interleaved buffers through a permuted input map and folds 7.1") {
    Rig rig(makeDevice(kInput, {float32Stream(8, false)}, {}), eightChannelOutput());
    bool backs = false;
    rig.pump->setSignal([&backs](std::uint32_t channel, std::uint64_t) {
        return channel < 2 && !backs ? 0.0f : channelLevel(channel);
    });
    SfRouteConfig config = rig.config();
    config.input_left = 7;
    config.input_right = 6;
    for (std::uint32_t i = 0; i < SF_INPUT_EXTRA_ROLES; ++i) {
        config.input_extra[i] = 5 - i;
    }
    rig.startRunning(config);
    rig.pump->run(10);

    checkLastBlock(*rig.pump, {0.8, 0.7, 0.6, 0.5, 0.4, 0.3, 0.0, 0.0});
    SfStats s = rig.stats();
    CHECK(s.input_format == SF_FORMAT_5_1);
    CHECK(s.active_mode == SF_ACTIVE_PASSTHROUGH);
    CHECK(s.mode_switches == 0);

    const std::size_t calls = startStopCalls(rig.fake);
    backs = true;
    rig.pump->run(10);
    s = rig.stats();
    CHECK(s.input_format == SF_FORMAT_7_1);
    CHECK(s.active_mode == SF_ACTIVE_PASSTHROUGH);
    CHECK(s.mode_switches == 0);
    const double fold = 0.70710678;
    checkLastBlock(*rig.pump, {0.8, 0.7, 0.6, 0.5, fold * (0.4 + 0.2), fold * (0.3 + 0.1), 0.0, 0.0});
    CHECK(startStopCalls(rig.fake) == calls);
    CHECK(rig.allProcsRunning());
}

TEST_CASE("engine auto mode switches to passthrough when C content arrives, without a device stop or start") {
    Rig rig(sixChannelInput(), eightChannelOutput());
    bool centre = false;
    rig.pump->setSignal(surroundSignal(centre));
    SfStats s = rig.stats();
    CHECK(s.input_format == SF_FORMAT_NONE);

    const SfRouteConfig config = sixRoleConfig(rig);
    rig.startRunning(config);
    s = rig.stats();
    CHECK(s.input_format == SF_FORMAT_STEREO);
    CHECK(s.active_mode == SF_ACTIVE_UPMIX);
    CHECK(rig.pump->peak(2) == 0.0);

    const std::vector<Call> before = rig.fake.calls();
    centre = true;
    rig.pump->run(20);
    s = rig.stats();
    CHECK(s.input_format == SF_FORMAT_5_1);
    CHECK(s.active_mode == SF_ACTIVE_PASSTHROUGH);
    CHECK(s.mode_switches == 1);
    CHECK(s.underruns == 0);
    for (std::uint32_t i = 0; i < kFrames; ++i) {
        REQUIRE(rig.pump->sample(2, i) == doctest::Approx(0.3).epsilon(1e-4));
        REQUIRE(rig.pump->sample(3, i) == 0.0f);
    }
    CHECK(rig.fake.calls() == before);
}

TEST_CASE("engine set_mode and set_detect_hold validate and apply live without a device stop or start") {
    Rig rig(sixChannelInput(), eightChannelOutput());
    bool centre = true;
    rig.pump->setSignal(surroundSignal(centre));
    SfRouteConfig config = sixRoleConfig(rig);
    config.mode = SF_MODE_UPMIX;
    config.detect_hold_sec = 60.0f;
    rig.startRunning(config);
    rig.pump->run(5);
    SfStats s = rig.stats();
    CHECK(s.input_format == SF_FORMAT_5_1);
    CHECK(s.active_mode == SF_ACTIVE_UPMIX);
    CHECK(rig.pump->peak(2) == 0.0);

    const std::vector<Call> before = rig.fake.calls();
    CHECK(sf_engine_set_mode(rig.engine, 3) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_mode(rig.engine, -1) == SF_ERR_INVALID_ARGUMENT);
    rig.pump->run(15);
    CHECK(rig.stats().active_mode == SF_ACTIVE_UPMIX);
    CHECK(rig.pump->peak(2) == 0.0);

    CHECK(sf_engine_set_mode(rig.engine, SF_MODE_PASSTHROUGH) == SF_OK);
    rig.pump->run(15);
    s = rig.stats();
    CHECK(s.active_mode == SF_ACTIVE_PASSTHROUGH);
    CHECK(s.mode_switches == 1);
    for (std::uint32_t i = 0; i < kFrames; ++i) {
        REQUIRE(rig.pump->sample(2, i) == doctest::Approx(0.3).epsilon(1e-4));
    }

    CHECK(sf_engine_set_mode(rig.engine, SF_MODE_AUTO) == SF_OK);
    CHECK(sf_engine_set_detect_hold(rig.engine, 4.9f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_detect_hold(rig.engine, std::numeric_limits<float>::quiet_NaN()) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_detect_hold(rig.engine, std::numeric_limits<float>::infinity()) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_detect_hold(rig.engine, 60.1f) == SF_ERR_INVALID_ARGUMENT);
    CHECK(sf_engine_set_detect_hold(rig.engine, 5.0f) == SF_OK);

    // 5 s = 468.75 blocks of 512 frames: 450 blocks of release keep 5.1, 470 drop it.
    centre = false;
    rig.pump->run(450);
    s = rig.stats();
    CHECK(s.input_format == SF_FORMAT_5_1);
    CHECK(s.active_mode == SF_ACTIVE_PASSTHROUGH);
    rig.pump->run(20);
    s = rig.stats();
    CHECK(s.input_format == SF_FORMAT_STEREO);
    CHECK(s.active_mode == SF_ACTIVE_UPMIX);
    CHECK(s.mode_switches == 2);
    CHECK(s.underruns == 0);
    CHECK(rig.fake.calls() == before);
    CHECK(rig.allProcsRunning());
}

TEST_CASE("engine start config overrides mode and hold set in IDLE") {
    Rig rig(sixChannelInput(), eightChannelOutput());
    bool centre = true;
    rig.pump->setSignal(surroundSignal(centre));
    CHECK(sf_engine_set_mode(rig.engine, SF_MODE_PASSTHROUGH) == SF_OK);
    CHECK(sf_engine_set_detect_hold(rig.engine, 60.0f) == SF_OK);
    CHECK(statsAreZero(rig.stats()));

    // Hold 5 s in the config differs from both the IDLE value and the route's 10 s default.
    SfRouteConfig config = sixRoleConfig(rig);
    config.mode = SF_MODE_UPMIX;
    config.detect_hold_sec = 5.0f;
    rig.startRunning(config);
    rig.pump->run(5);
    SfStats s = rig.stats();
    CHECK(s.input_format == SF_FORMAT_5_1);
    CHECK(s.active_mode == SF_ACTIVE_UPMIX);
    CHECK(rig.pump->peak(2) == 0.0);

    centre = false;
    rig.pump->run(450);
    CHECK(rig.stats().input_format == SF_FORMAT_5_1);
    rig.pump->run(20);
    s = rig.stats();
    CHECK(s.input_format == SF_FORMAT_STEREO);
    CHECK(s.active_mode == SF_ACTIVE_UPMIX);
    CHECK(s.mode_switches == 0);
}

TEST_CASE("engine stats: SF_FORMAT_NONE in IDLE and before any signal, STOPPED_* keeps the last format") {
    Rig rig(sixChannelInput(), eightChannelOutput());
    bool centre = true;
    rig.pump->setSignal(nullptr);
    rig.startRunning(sixRoleConfig(rig));
    CHECK(rig.stats().input_format == SF_FORMAT_NONE);

    rig.pump->setSignal(surroundSignal(centre));
    rig.pump->run(20);
    REQUIRE(rig.stats().input_format == SF_FORMAT_5_1);
    rig.fake.fire(kOutput, PropertyKind::Alive);
    rig.drain();
    const SfStats stopped = rig.stats();
    CHECK(stopped.state == SF_ROUTE_STOPPED_DEVICE_LOST);
    CHECK(stopped.input_format == SF_FORMAT_5_1);
    CHECK(stopped.active_mode == SF_ACTIVE_PASSTHROUGH);
    CHECK(stopped.mode_switches == 1);

    CHECK(sf_engine_stop(rig.engine) == SF_OK);
    CHECK(statsAreZero(rig.stats()));
}

TEST_CASE("engine meters report the wired extra roles and 0 for unwired ones") {
    Rig rig(makeDevice(kInput, {float32Stream(8, true)}, {}), eightChannelOutput());
    rig.pump->setSignal([](std::uint32_t channel, std::uint64_t) { return channelLevel(channel); });
    SfRouteConfig config = rig.config();
    config.input_extra[0] = 6;
    config.input_extra[1] = 2;
    config.input_extra[3] = 7;
    rig.startRunning(config);
    SfMeters meters;
    CHECK(sf_engine_get_meters(rig.engine, &meters) == SF_OK);
    rig.pump->run(5);
    CHECK(sf_engine_get_meters(rig.engine, &meters) == SF_OK);
    rig.pump->run(1);
    CHECK(sf_engine_get_meters(rig.engine, &meters) == SF_OK);

    CHECK(meters.input_peak[0] == doctest::Approx(0.1).epsilon(1e-6));
    CHECK(meters.input_peak[1] == doctest::Approx(0.2).epsilon(1e-6));
    const float expected[SF_INPUT_EXTRA_ROLES] = {0.7f, 0.3f, 0.0f, 0.8f, 0.0f, 0.0f};
    for (std::size_t i = 0; i < SF_INPUT_EXTRA_ROLES; ++i) {
        CAPTURE(i);
        CHECK(meters.input_extra_peak[i] == doctest::Approx(expected[i]).epsilon(1e-6));
        CHECK(meters.input_extra_rms[i] == doctest::Approx(expected[i]).epsilon(1e-6));
    }

    CHECK(sf_engine_stop(rig.engine) == SF_OK);
    CHECK(sf_engine_get_meters(rig.engine, &meters) == SF_OK);
    CHECK(meters.input_extra_peak[0] == 0.0f);
    CHECK(meters.input_extra_rms[3] == 0.0f);
}

TEST_CASE("engine smooths an input sample time gap as a seam and fades in after an output gap") {
    Rig rig;
    rig.pump->setSignal(correlatedSine());
    rig.pump->setSampleTimes(
        [](std::uint64_t step) -> std::optional<double> {
            return static_cast<double>(step * kFrames) + (step >= 25 ? 512.0 : 0.0);
        },
        [](std::uint64_t step) -> std::optional<double> {
            return static_cast<double>(step * kFrames) + (step >= 35 ? 256.0 : 0.0);
        });
    rig.startRunning(rig.config());
    REQUIRE(rig.stats().input_seam_fades == 0);
    REQUIRE(rig.stats().output_gap_fades == 0);

    rig.pump->run(10);
    SfStats s = rig.stats();
    CHECK(s.input_discontinuities == 1);
    CHECK(s.input_seam_fades == 1);
    CHECK(s.input_seams_skipped == 0);
    CHECK(s.output_gap_fades == 0);

    rig.pump->run(10);
    s = rig.stats();
    CHECK(s.output_discontinuities == 1);
    CHECK(s.output_gap_fades == 1);
    CHECK(s.input_seam_fades == 1);
    CHECK(s.underruns == 0);
}

TEST_CASE("engine smooths an input cycle without data followed by data as a seam") {
    Rig rig;
    rig.pump->setSignal(correlatedSine());
    rig.startRunning(rig.config());
    rig.pump->runInputWithoutData();
    rig.pump->run(10);
    const SfStats s = rig.stats();
    CHECK(s.input_seam_fades == 1);
    CHECK(s.input_seams_skipped == 0);
    CHECK(s.input_discontinuities == 0);
    CHECK(s.underruns == 0);
    CHECK(rig.pump->peak(0) > 0.1);
}
