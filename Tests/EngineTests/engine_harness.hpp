#pragma once

#include "doctest/doctest.h"

#include "engine_internal.hpp"
#include "fake_backend.hpp"
#include "manual_timer.hpp"
#include "sixfold_engine.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace sixfold::engine::test {

inline constexpr DeviceId kIn = 11;
inline constexpr DeviceId kIn2 = 12;
inline constexpr DeviceId kOut = 21;
inline constexpr DeviceId kOut2 = 22;
inline constexpr double kRate = 48000.0;
inline constexpr std::uint32_t kFrames = 512;
inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kClickLimit = 0.001;
inline const std::string kInUid = "in";
inline const std::string kIn2Uid = "in2";
inline const std::string kOutUid = "out";
inline const std::string kOut2Uid = "out2";

inline float sine(std::uint64_t frame, double hz, double amplitude) {
    return static_cast<float>(amplitude * std::sin(2.0 * kPi * hz * static_cast<double>(frame) / kRate));
}

inline StreamDescription int16Stream(std::uint32_t channels) {
    StreamDescription stream;
    stream.formatId = kAudioFormatLinearPCM;
    stream.formatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    stream.bitsPerChannel = 16;
    stream.channelsPerFrame = channels;
    return stream;
}

inline DeviceDescription inputDevice(DeviceId id, const std::string& uid, std::uint32_t channels = 2,
                                     double rate = kRate) {
    return makeDevice(id, {float32Stream(channels, true)}, {}, rate, uid);
}

inline DeviceDescription outputDevice(DeviceId id, const std::string& uid, double rate = kRate) {
    return makeDevice(id, {}, {float32Stream(8, false)}, rate, uid);
}

inline std::vector<DeviceDescription> standardDevices() {
    return {inputDevice(kIn, kInUid), inputDevice(kIn2, kIn2Uid), outputDevice(kOut, kOutUid),
            outputDevice(kOut2, kOut2Uid)};
}

inline std::size_t callsOn(const FakeBackend& fake, CallKind kind, IOProcHandle handle) {
    std::size_t count = 0;
    for (const Call& call : fake.calls()) {
        count += call.kind == kind && call.handle == handle ? 1 : 0;
    }
    return count;
}

// Lets the test keep the fake after the engine that uses it is destroyed.
class ForwardingBackend final : public DeviceBackend {
public:
    explicit ForwardingBackend(FakeBackend& fake) : fake_(fake) {}

    std::optional<DeviceDescription> describe(DeviceId id) override { return fake_.describe(id); }
    std::optional<DeviceId> deviceForUID(const std::string& uid) override { return fake_.deviceForUID(uid); }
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
    std::optional<ListenerToken> addDeviceListListener(dispatch_queue_t queue, PropertyListener callback,
                                                       void* ctx) override {
        return fake_.addDeviceListListener(queue, callback, ctx);
    }
    void removeListener(ListenerToken token) override { fake_.removeListener(token); }

private:
    FakeBackend& fake_;
};

// Drives the engine's IOProcs through the fake, one cycle of kFrames per device and step: first every input
// role IOProc of every device with input streams, then every output IOProc. A device with both scopes gets
// full-duplex cycles (input and output lists) on all its IOProcs, as the HAL does.
class Pump {
public:
    using Signal = std::function<float(DeviceId device, std::uint32_t channel, std::uint64_t frame)>;
    // Returns the device sample time of a cycle, or nullopt for an invalid time stamp.
    using SampleTime = std::function<std::optional<double>(std::uint64_t step)>;

    explicit Pump(FakeBackend& fake) : fake_(fake) {}

    void addDevice(const DeviceDescription& device) { devices_[device.id] = std::make_unique<Device>(device); }
    void removeDevice(DeviceId id) { devices_.erase(id); }
    void setSignal(Signal signal) { signal_ = std::move(signal); }

    // Drops the signal and every sink, which may refer to locals of the test.
    void detachTest() {
        signal_ = nullptr;
        for (auto& [id, device] : devices_) {
            device->sinks.clear();
        }
    }

    void setSampleTimes(DeviceId id, SampleTime input, SampleTime output) {
        devices_.at(id)->inputTime = std::move(input);
        devices_.at(id)->outputTime = std::move(output);
    }

    // Every output frame of a device channel written by a cycle that ran is appended to sink.
    void record(DeviceId id, std::uint32_t channel, std::vector<float>* sink) {
        devices_.at(id)->sinks.emplace_back(channel, sink);
    }

    void run(int steps, bool inputs = true, bool outputs = true) {
        for (int i = 0; i < steps; ++i) {
            if (inputs) {
                for (auto& [id, device] : devices_) {
                    if (!device->description.inputStreams.empty()) {
                        runInput(*device);
                    }
                }
            }
            if (outputs) {
                for (auto& [id, device] : devices_) {
                    if (!device->description.outputStreams.empty()) {
                        runOutput(*device);
                    }
                }
            }
            ++step_;
        }
    }

    // An extra input cycle without a buffer list, between two regular steps.
    void runInputWithoutData(DeviceId id) {
        const double now = static_cast<double>(step_ * kFrames) / kRate;
        const IOCycle cycle{nullptr, nullptr, kFrames, now, 0.0, 0.0, 1.0};
        for (IOProcHandle handle : fake_.ioProcs(id, outputCycleCallback(), false)) {
            fake_.runCycle(handle, cycle);
        }
    }

    float sample(DeviceId id, std::uint32_t channel, std::uint32_t frame) {
        Device& d = *devices_.at(id);
        return d.outputList.sample(d.outputLocations[channel], frame);
    }

    double peak(DeviceId id, std::uint32_t channel) {
        double p = 0.0;
        for (std::uint32_t i = 0; i < kFrames; ++i) {
            p = std::max(p, static_cast<double>(std::fabs(sample(id, channel, i))));
        }
        return p;
    }

    double rms(DeviceId id, std::uint32_t channel) {
        double sum = 0.0;
        for (std::uint32_t i = 0; i < kFrames; ++i) {
            const double x = sample(id, channel, i);
            sum += x * x;
        }
        return std::sqrt(sum / kFrames);
    }

    void prefill(DeviceId id, float value) {
        Device& d = *devices_.at(id);
        for (const ChannelLocation& location : d.outputLocations) {
            for (std::uint32_t i = 0; i < kFrames; ++i) {
                d.outputList.sample(location, i) = value;
            }
        }
    }

    bool lastOutputRan(DeviceId id) const { return devices_.at(id)->lastOutputRan; }
    std::uint64_t steps() const { return step_; }

private:
    struct Device {
        explicit Device(const DeviceDescription& d)
            : description(d),
              inputLocations(mapChannels(d.inputStreams)),
              outputLocations(mapChannels(d.outputStreams)),
              inputList(d.inputStreams, kFrames),
              outputList(d.outputStreams, kFrames),
              scratchOutput(d.outputStreams, kFrames) {}

        DeviceDescription description;
        std::vector<ChannelLocation> inputLocations;
        std::vector<ChannelLocation> outputLocations;
        FakeBufferList inputList;
        FakeBufferList outputList;
        FakeBufferList scratchOutput;
        std::uint64_t inputFrame = 0;
        SampleTime inputTime;
        SampleTime outputTime;
        bool lastOutputRan = false;
        std::vector<std::pair<std::uint32_t, std::vector<float>*>> sinks;
    };

    void runInput(Device& d) {
        for (std::uint32_t c = 0; c < d.inputLocations.size(); ++c) {
            for (std::uint32_t i = 0; i < kFrames; ++i) {
                d.inputList.sample(d.inputLocations[c], i) =
                    signal_ ? signal_(d.description.id, c, d.inputFrame + i) : 0.0f;
            }
        }
        d.inputFrame += kFrames;
        const double now = static_cast<double>((step_ + 1) * kFrames) / kRate;
        const bool duplex = !d.description.outputStreams.empty();
        IOCycle cycle{d.inputList.get(), duplex ? d.scratchOutput.get() : nullptr, kFrames, now, 0.0, 0.0, 1.0};
        if (d.inputTime) {
            const std::optional<double> time = d.inputTime(step_);
            cycle.inputSampleTimeValid = time.has_value();
            cycle.inputSampleTime = time.value_or(0.0);
        }
        for (IOProcHandle handle : fake_.ioProcs(d.description.id, outputCycleCallback(), false)) {
            fake_.runCycle(handle, cycle);
        }
    }

    void runOutput(Device& d) {
        const double now = static_cast<double>(step_ * kFrames) / kRate;
        const bool duplex = !d.description.inputStreams.empty();
        IOCycle cycle{duplex ? d.inputList.get() : nullptr, d.outputList.get(), kFrames, now, 0.0, 0.0, 1.0};
        if (d.outputTime) {
            const std::optional<double> time = d.outputTime(step_);
            cycle.outputSampleTimeValid = time.has_value();
            cycle.outputSampleTime = time.value_or(0.0);
        }
        d.lastOutputRan = false;
        for (IOProcHandle handle : fake_.ioProcs(d.description.id, outputCycleCallback(), true)) {
            d.lastOutputRan = fake_.runCycle(handle, cycle) || d.lastOutputRan;
        }
        if (d.lastOutputRan) {
            for (auto& [channel, sink] : d.sinks) {
                for (std::uint32_t i = 0; i < kFrames; ++i) {
                    sink->push_back(d.outputList.sample(d.outputLocations[channel], i));
                }
            }
        }
    }

    FakeBackend& fake_;
    std::map<DeviceId, std::unique_ptr<Device>> devices_;
    Signal signal_;
    std::uint64_t step_ = 0;
};

class Rig {
public:
    explicit Rig(const std::vector<DeviceDescription>& devices = standardDevices()) {
        for (const DeviceDescription& device : devices) {
            addDevice(device);
        }
        auto manual = std::make_unique<ManualControlTimer>();
        timer = manual.get();
        engine = createWithBackend(std::make_unique<ForwardingBackend>(fake), std::move(manual));
        REQUIRE(engine != nullptr);
    }

    // Destroys the engine while a thread keeps cycling, so the fades complete instead of timing out.
    ~Rig() {
        pump.detachTest();
        whileCycling([this] {
            sf_engine_destroy(engine);
            engine = nullptr;
        });
        fake.stopCycleThreads();
    }

    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;

    void addDevice(const DeviceDescription& device) {
        fake.setDevice(device);
        fake.setBufferFrameSizeRange(device.id, {16, 512});
        pump.addDevice(device);
    }

    void removeDevice(DeviceId id) {
        fake.removeDevice(id);
        pump.removeDevice(id);
    }

    SfRouteConfig config() const {
        SfRouteConfig c;
        sf_route_config_default(&c);
        return c;
    }

    SfRouteId add(const SfRouteConfig& c, const std::string& input = kInUid, const std::string& output = kOutUid) {
        SfRouteId id = 0;
        REQUIRE(sf_engine_add_route(engine, &c, input.c_str(), output.c_str(), &id) == SF_OK);
        REQUIRE(id != 0);
        return id;
    }

    SfStats stats(SfRouteId id) {
        SfStats s;
        REQUIRE(sf_engine_get_route_stats(engine, id, &s) == SF_OK);
        return s;
    }

    SfRouteState state(SfRouteId id) { return stats(id).state; }

    SfOutputStats output(const std::string& uid = kOutUid) {
        SfOutputStats s;
        REQUIRE(sf_engine_get_output_stats(engine, uid.c_str(), &s) == SF_OK);
        return s;
    }

    void drain() { drainEvents(engine); }

    void advance(double seconds) {
        timer->advance(seconds);
        drain();
    }

    SfRouteId addRunning(const SfRouteConfig& c, const std::string& input = kInUid,
                         const std::string& output = kOutUid) {
        const SfRouteId id = add(c, input, output);
        pump.run(20);
        REQUIRE(state(id) == SF_ROUTE_RUNNING);
        return id;
    }

    // Runs work on this thread while another thread drives the pump.
    template <typename Work>
    void whileCycling(Work&& work) {
        std::atomic<bool> quit{false};
        std::thread audio([&] {
            while (!quit.load()) {
                pump.run(1);
            }
        });
        work();
        quit.store(true);
        audio.join();
    }

    std::vector<IOProcHandle> inputProcs(DeviceId id) const { return fake.ioProcs(id, outputCycleCallback(), false); }
    std::vector<IOProcHandle> outputProcs(DeviceId id) const { return fake.ioProcs(id, outputCycleCallback(), true); }

    FakeBackend fake;
    Pump pump{fake};
    ManualControlTimer* timer = nullptr;
    SixfoldEngine* engine = nullptr;
};

}
