#include "engine.hpp"

#include "validation.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <thread>

namespace sixfold::engine {

namespace {

constexpr PropertyKind kWatchedProperties[] = {PropertyKind::Alive, PropertyKind::NominalRate,
                                               PropertyKind::StreamFormat, PropertyKind::StreamConfiguration,
                                               PropertyKind::ProcessorOverload};

void copyChannel(const AudioBufferList& list, const ChannelLocation& location, std::size_t first,
                 std::size_t frames, float* destination) {
    const float* data = nullptr;
    std::size_t samples = 0;
    if (location.bufferIndex < list.mNumberBuffers) {
        const AudioBuffer& buffer = list.mBuffers[location.bufferIndex];
        data = static_cast<const float*>(buffer.mData);
        samples = buffer.mDataByteSize / sizeof(float);
    }
    for (std::size_t i = 0; i < frames; ++i) {
        const std::size_t index = location.firstSample + (first + i) * location.stride;
        destination[i] = data != nullptr && index < samples ? data[index] : 0.0f;
    }
}

void writeChannel(AudioBufferList& list, const ChannelLocation& location, std::size_t first, std::size_t frames,
                  const float* source) {
    if (location.bufferIndex >= list.mNumberBuffers) {
        return;
    }
    AudioBuffer& buffer = list.mBuffers[location.bufferIndex];
    auto* data = static_cast<float*>(buffer.mData);
    const std::size_t samples = buffer.mDataByteSize / sizeof(float);
    if (data == nullptr) {
        return;
    }
    for (std::size_t i = 0; i < frames; ++i) {
        const std::size_t index = location.firstSample + (first + i) * location.stride;
        if (index < samples) {
            data[index] = source[i];
        }
    }
}

// Fed by one IOProc thread only; the stats reader sees the atomics.
class SampleTimeTracker {
public:
    static constexpr double kThresholdFrames = 0.5;

    // Returns whether this cycle starts after a gap.
    bool observe(bool valid, double sampleTime, std::uint32_t frames, double secondsSinceStart) {
        if (!valid) {
            haveReference_ = false;
            return false;
        }
        bool gapped = false;
        if (haveReference_) {
            const double gap = sampleTime - expected_;
            if (std::fabs(gap) > kThresholdFrames) {
                lastGapFrames_.store(gap, std::memory_order_relaxed);
                lastGapSec_.store(secondsSinceStart, std::memory_order_relaxed);
                discontinuities_.fetch_add(1, std::memory_order_release);
                gapped = true;
            }
        }
        expected_ = sampleTime + static_cast<double>(frames);
        haveReference_ = true;
        return gapped;
    }

    std::uint64_t discontinuities() const { return discontinuities_.load(std::memory_order_acquire); }
    double lastGapFrames() const { return lastGapFrames_.load(std::memory_order_relaxed); }
    double lastGapSec() const { return lastGapSec_.load(std::memory_order_relaxed); }

private:
    bool haveReference_ = false;
    double expected_ = 0.0;
    std::atomic<std::uint64_t> discontinuities_{0};
    std::atomic<double> lastGapFrames_{0.0};
    std::atomic<double> lastGapSec_{0.0};
};

}

struct Engine::ActiveRoute {
    ActiveRoute(const RouteFormat& format, const UpmixParams& params, std::uint8_t wiredMask)
        : maxBlock(format.maxBlockFrames) {
        route.prepare(format, params, wiredMask);
        input.assign(SF_INPUT_ROLES * maxBlock, 0.0f);
        for (std::size_t role = 0; role < SF_INPUT_ROLES; ++role) {
            inputRoles[role] = (wiredMask >> role) & 1u ? input.data() + role * maxBlock : nullptr;
        }
        output.assign(Route::kChannelsOut * maxBlock, 0.0f);
        for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
            outputChannels[c] = output.data() + c * maxBlock;
        }
    }

    Route route;
    std::size_t maxBlock;
    std::array<ChannelLocation, SF_INPUT_ROLES> inputs{};
    std::array<ChannelLocation, SF_OUTPUT_CHANNELS> outputs{};
    std::vector<float> input;
    std::array<float*, SF_INPUT_ROLES> inputRoles{};
    std::vector<float> output;
    std::array<float*, Route::kChannelsOut> outputChannels{};
    // Audio-thread only: a cut seen in a cycle that could not hand it to the route.
    bool pendingSeam = false;
    bool pendingGap = false;

    std::optional<IOProcHandle> inputProc;
    std::optional<IOProcHandle> outputProc;
    std::vector<ListenerToken> listeners;

    std::atomic<double> inputRateScalar{0.0};
    std::atomic<double> outputRateScalar{0.0};
    std::atomic<std::uint64_t> inputCallbacks{0};
    std::atomic<std::uint64_t> outputCallbacks{0};

    static constexpr double kNotStarted = -std::numeric_limits<double>::infinity();
    std::atomic<double> startSec{kNotStarted};
    SampleTimeTracker inputClock;
    SampleTimeTracker outputClock;

    double secondsSinceStart(double nowSec) {
        double start = startSec.load(std::memory_order_relaxed);
        if (start == kNotStarted && startSec.compare_exchange_strong(start, nowSec, std::memory_order_relaxed)) {
            start = nowSec;
        }
        return nowSec - start;
    }
};

Engine::Engine(std::unique_ptr<DeviceBackend> backend)
    : backend_(std::move(backend)), queue_(dispatch_queue_create("sixfold.engine.events", DISPATCH_QUEUE_SERIAL)) {}

Engine::~Engine() {
    teardown(true);
    drainEvents();
    dispatch_release(queue_);
}

void Engine::onInputCycle(void* ctx, const IOCycle& cycle) {
    ActiveRoute& r = *static_cast<ActiveRoute*>(ctx);
    r.inputCallbacks.store(r.inputCallbacks.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    r.inputRateScalar.store(cycle.rateScalar, std::memory_order_relaxed);
    const bool gap = r.inputClock.observe(cycle.inputSampleTimeValid, cycle.inputSampleTime, cycle.frames,
                                          r.secondsSinceStart(cycle.nowSec));
    bool seam = r.pendingSeam || gap;
    if (cycle.input == nullptr || cycle.frames == 0) {
        r.pendingSeam = seam || cycle.input == nullptr;
        return;
    }
    r.pendingSeam = false;
    const double rate = r.route.format().inputRate;
    for (std::size_t first = 0; first < cycle.frames; first += r.maxBlock) {
        const std::size_t frames = std::min<std::size_t>(r.maxBlock, cycle.frames - first);
        for (std::size_t role = 0; role < SF_INPUT_ROLES; ++role) {
            if (r.inputRoles[role] != nullptr) {
                copyChannel(*cycle.input, r.inputs[role], first, frames, r.inputRoles[role]);
            }
        }
        const double remaining = static_cast<double>(cycle.frames - first - frames);
        r.route.push(r.inputRoles.data(), frames, cycle.nowSec - remaining / rate, seam);
        seam = false;
    }
}

void Engine::onOutputCycle(void* ctx, const IOCycle& cycle) {
    ActiveRoute& r = *static_cast<ActiveRoute*>(ctx);
    r.outputCallbacks.store(r.outputCallbacks.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    r.outputRateScalar.store(cycle.rateScalar, std::memory_order_relaxed);
    const bool gap = r.outputClock.observe(cycle.outputSampleTimeValid, cycle.outputSampleTime, cycle.frames,
                                           r.secondsSinceStart(cycle.nowSec));
    bool gapBefore = r.pendingGap || gap;
    if (cycle.output == nullptr) {
        r.pendingGap = gapBefore;
        return;
    }
    r.pendingGap = false;
    AudioBufferList& list = *cycle.output;
    for (UInt32 i = 0; i < list.mNumberBuffers; ++i) {
        if (list.mBuffers[i].mData != nullptr) {
            std::memset(list.mBuffers[i].mData, 0, list.mBuffers[i].mDataByteSize);
        }
    }
    const double rate = r.route.format().outputRate;
    for (std::size_t first = 0; first < cycle.frames; first += r.maxBlock) {
        const std::size_t frames = std::min<std::size_t>(r.maxBlock, cycle.frames - first);
        r.route.pull(r.outputChannels.data(), frames, cycle.nowSec + static_cast<double>(first) / rate, gapBefore);
        gapBefore = false;
        for (std::size_t c = 0; c < SF_OUTPUT_CHANNELS; ++c) {
            writeChannel(list, r.outputs[c], first, frames, r.outputChannels[c]);
        }
    }
}

void Engine::onProperty(void* ctx, PropertyKind kind) {
    const ListenerSide& side = *static_cast<const ListenerSide*>(ctx);
    RouteEvents& events = *side.events;
    Engine& engine = *events.engine;
    if (engine.generation_.load(std::memory_order_acquire) != events.generation) {
        return;
    }
    if (kind == PropertyKind::ProcessorOverload) {
        (side.input ? engine.inputOverloads_ : engine.outputOverloads_).fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const int reason = kind == PropertyKind::Alive ? SF_ROUTE_STOPPED_DEVICE_LOST : SF_ROUTE_STOPPED_FORMAT_CHANGED;
    int none = 0;
    events.reason.compare_exchange_strong(none, reason);
    dispatch_async_f(engine.queue_, &events, &Engine::runStopWork);
}

void Engine::runStopWork(void* ctx) {
    const RouteEvents& events = *static_cast<const RouteEvents*>(ctx);
    events.engine->stopWork(events);
}

// Runs on the event queue: it must not remove listeners, drain the queue or free anything.
void Engine::stopWork(const RouteEvents& events) {
    std::lock_guard lock(mutex_);
    if (generation_.load(std::memory_order_relaxed) != events.generation || phase_ != Phase::Active || !route_) {
        return;
    }
    if (route_->inputProc) {
        backend_->stop(*route_->inputProc);
    }
    if (route_->outputProc) {
        backend_->stop(*route_->outputProc);
    }
    phase_ = events.reason.load() == SF_ROUTE_STOPPED_DEVICE_LOST ? Phase::StoppedDeviceLost
                                                                   : Phase::StoppedFormatChanged;
}

void Engine::drainEvents() {
    // Twice: a listener that ran in the first pass may have queued stop work behind it.
    dispatch_sync_f(queue_, nullptr, [](void*) {});
    dispatch_sync_f(queue_, nullptr, [](void*) {});
}

void Engine::teardown(bool fade) {
    {
        std::lock_guard lock(mutex_);
        if (!route_) {
            phase_ = Phase::Idle;
            return;
        }
        fade = fade && phase_ == Phase::Active;
        generation_.fetch_add(1, std::memory_order_acq_rel);
    }
    ActiveRoute& route = *route_;
    if (fade) {
        route.route.requestStop();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(kStopWaitSec);
        while (!route.route.isSilent() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    for (ListenerToken token : route.listeners) {
        backend_->removeListener(token);
    }
    drainEvents();

    std::unique_ptr<ActiveRoute> finished;
    {
        std::lock_guard lock(mutex_);
        for (const std::optional<IOProcHandle>& proc : {route.inputProc, route.outputProc}) {
            if (proc) {
                backend_->stop(*proc);
                backend_->destroyIOProc(*proc);
            }
        }
        finished = std::move(route_);
        phase_ = Phase::Idle;
    }
}

UpmixParams Engine::params() const {
    UpmixParams p;
    p.intensity = intensity_;
    p.smallMask = smallMask_;
    p.crossoverHz = crossoverHz_;
    p.lfeGainDb = lfeGainDb_;
    return p;
}

bool Engine::registerListeners(DeviceId device, ListenerSide& side, std::vector<ListenerToken>& tokens) {
    for (PropertyKind kind : kWatchedProperties) {
        const std::optional<ListenerToken> token = backend_->addListener(device, kind, queue_, &Engine::onProperty, &side);
        if (!token) {
            return false;
        }
        tokens.push_back(*token);
    }
    return true;
}

int32_t Engine::start(const SfRouteConfig& config) {
    {
        std::lock_guard lock(mutex_);
        if (phase_ == Phase::Active) {
            return SF_ERR_ALREADY_RUNNING;
        }
    }
    testTone_ = -1;
    teardown(false);

    const std::optional<DeviceDescription> input = backend_->describe(config.input_device);
    const std::optional<DeviceDescription> output = backend_->describe(config.output_device);
    if (const int32_t result = validateRoute(&config, input, output); result != SF_OK) {
        return result;
    }
    const std::optional<BufferFrameSizeRange> inputRange = backend_->bufferFrameSizeRange(config.input_device);
    const std::optional<BufferFrameSizeRange> outputRange = backend_->bufferFrameSizeRange(config.output_device);
    if (!inputRange || !outputRange) {
        return SF_ERR_DEVICE_NOT_FOUND;
    }
    intensity_ = config.intensity;
    smallMask_ = config.small_mask;
    crossoverHz_ = config.crossover_hz;
    lfeGainDb_ = config.lfe_gain_db;
    mode_ = config.mode;
    detectHoldSec_ = config.detect_hold_sec;

    std::uint8_t wiredMask = Route::kStereoMask;
    for (std::size_t i = 0; i < SF_INPUT_EXTRA_ROLES; ++i) {
        if (config.input_extra[i] != SF_CHANNEL_NONE) {
            wiredMask = static_cast<std::uint8_t>(wiredMask | (1u << (i + 2)));
        }
    }

    const std::size_t maxBlock = std::clamp<std::size_t>(std::max(inputRange->max, outputRange->max), 1,
                                                         Route::kMaxBlockFrames);
    const RouteFormat format{input->nominalRate, output->nominalRate, maxBlock, config.safety_ms};
    auto route = std::make_unique<ActiveRoute>(format, params(), wiredMask);
    route->route.setMode(static_cast<RouteMode>(mode_));
    route->route.setDetectHold(detectHoldSec_);
    const std::vector<ChannelLocation> inputLocations = mapChannels(input->inputStreams);
    const std::vector<ChannelLocation> outputLocations = mapChannels(output->outputStreams);
    route->inputs[0] = inputLocations[config.input_left];
    route->inputs[1] = inputLocations[config.input_right];
    for (std::size_t i = 0; i < SF_INPUT_EXTRA_ROLES; ++i) {
        if (config.input_extra[i] != SF_CHANNEL_NONE) {
            route->inputs[i + 2] = inputLocations[config.input_extra[i]];
        }
    }
    for (std::size_t c = 0; c < SF_OUTPUT_CHANNELS; ++c) {
        route->outputs[c] = outputLocations[config.output_map[c]];
    }
    inputOverloads_.store(0, std::memory_order_relaxed);
    outputOverloads_.store(0, std::memory_order_relaxed);

    ActiveRoute& active = *route;
    {
        std::lock_guard lock(mutex_);
        const std::uint64_t generation = generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
        events_.push_back(std::make_unique<RouteEvents>(this, generation));
        route_ = std::move(route);
        phase_ = Phase::Active;
    }
    RouteEvents& events = *events_.back();

    bool started = false;
    try {
        active.inputProc = backend_->createIOProc(config.input_device, &Engine::onInputCycle, &active);
        if (active.inputProc) {
            active.outputProc = backend_->createIOProc(config.output_device, &Engine::onOutputCycle, &active);
        }
        const bool listening = active.outputProc &&
                               registerListeners(config.input_device, events.inputSide, active.listeners) &&
                               registerListeners(config.output_device, events.outputSide, active.listeners);
        if (listening) {
            // Under the mutex so a device event cannot stop the route between the two starts.
            std::lock_guard lock(mutex_);
            started = backend_->start(*active.outputProc) && backend_->start(*active.inputProc);
        }
    } catch (const std::bad_alloc&) {
        started = false;
    }
    if (!started) {
        teardown(false);
        return SF_ERR_DEVICE_START_FAILED;
    }
    return SF_OK;
}

int32_t Engine::stop() {
    {
        std::lock_guard lock(mutex_);
        if (phase_ == Phase::Idle) {
            return SF_ERR_NOT_RUNNING;
        }
    }
    teardown(true);
    testTone_ = -1;
    return SF_OK;
}

int32_t Engine::setIntensity(float intensity) {
    if (validateIntensity(intensity) != SF_OK) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    intensity_ = intensity;
    if (route_) {
        route_->route.setParams(params());
    }
    return SF_OK;
}

int32_t Engine::setBassManagement(std::uint32_t smallMask, float crossoverHz, float lfeGainDb) {
    if (validateBassManagement(smallMask, crossoverHz, lfeGainDb) != SF_OK) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    smallMask_ = smallMask;
    crossoverHz_ = crossoverHz;
    lfeGainDb_ = lfeGainDb;
    if (route_) {
        route_->route.setParams(params());
    }
    return SF_OK;
}

int32_t Engine::setTestTone(int32_t channel) {
    if (validateTestTone(channel) != SF_OK) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    testTone_ = channel;
    if (route_) {
        route_->route.setTestTone(channel);
    }
    return SF_OK;
}

int32_t Engine::setMode(int32_t mode) {
    if (validateMode(mode) != SF_OK) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    mode_ = mode;
    if (route_) {
        route_->route.setMode(static_cast<RouteMode>(mode));
    }
    return SF_OK;
}

int32_t Engine::setDetectHold(float seconds) {
    if (validateDetectHold(seconds) != SF_OK) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    detectHoldSec_ = seconds;
    if (route_) {
        route_->route.setDetectHold(seconds);
    }
    return SF_OK;
}

void Engine::getStats(SfStats& stats) {
    std::memset(&stats, 0, sizeof(stats));
    Phase phase;
    {
        std::lock_guard lock(mutex_);
        phase = phase_;
    }
    if (!route_) {
        stats.state = SF_ROUTE_IDLE;
        return;
    }
    const RouteStats r = route_->route.stats();
    switch (phase) {
    case Phase::Idle:
        stats.state = SF_ROUTE_IDLE;
        break;
    case Phase::Active:
        stats.state = r.priming ? SF_ROUTE_PRIMING : SF_ROUTE_RUNNING;
        break;
    case Phase::StoppedDeviceLost:
        stats.state = SF_ROUTE_STOPPED_DEVICE_LOST;
        break;
    case Phase::StoppedFormatChanged:
        stats.state = SF_ROUTE_STOPPED_FORMAT_CHANGED;
        break;
    }
    const RouteFormat& format = route_->route.format();
    stats.input_rate = format.inputRate;
    stats.output_rate = format.outputRate;
    stats.input_buffer_frames = r.inputBlockFrames;
    stats.output_buffer_frames = r.outputBlockFrames;
    stats.fill_frames = r.fillFrames;
    stats.target_fill_frames = r.targetFillFrames;
    stats.ratio = r.ratio;
    stats.drift_ppm = r.driftPpm;
    stats.underruns = r.underruns;
    stats.overruns = r.overruns;
    stats.excess_discards = r.excessDiscards;
    stats.input_overloads = inputOverloads_.load(std::memory_order_relaxed);
    stats.output_overloads = outputOverloads_.load(std::memory_order_relaxed);
    stats.input_rate_scalar = route_->inputRateScalar.load(std::memory_order_relaxed);
    stats.output_rate_scalar = route_->outputRateScalar.load(std::memory_order_relaxed);
    stats.internal_latency_ms = r.internalLatencyMs;
    stats.input_callbacks = route_->inputCallbacks.load(std::memory_order_relaxed);
    stats.output_callbacks = route_->outputCallbacks.load(std::memory_order_relaxed);
    stats.input_discontinuities = route_->inputClock.discontinuities();
    stats.output_discontinuities = route_->outputClock.discontinuities();
    stats.last_input_gap_frames = route_->inputClock.lastGapFrames();
    stats.last_output_gap_frames = route_->outputClock.lastGapFrames();
    stats.last_input_gap_sec = route_->inputClock.lastGapSec();
    stats.last_output_gap_sec = route_->outputClock.lastGapSec();
    stats.input_format = static_cast<int32_t>(r.inputFormat);
    stats.active_mode = static_cast<int32_t>(r.activeMode);
    stats.mode_switches = r.modeSwitches;
    stats.input_seam_fades = r.inputSeamFades;
    stats.output_gap_fades = r.outputGapFades;
    stats.input_seams_skipped = r.inputSeamsSkipped;
}

void Engine::getMeters(SfMeters& meters) {
    std::memset(&meters, 0, sizeof(meters));
    if (!route_) {
        return;
    }
    MeterSnapshot input;
    MeterSnapshot output;
    route_->route.readMeters(input, output);
    for (std::size_t c = 0; c < 2; ++c) {
        meters.input_peak[c] = input.peak[c];
        meters.input_rms[c] = input.rms[c];
    }
    for (std::size_t i = 0; i < SF_INPUT_EXTRA_ROLES; ++i) {
        meters.input_extra_peak[i] = input.peak[i + 2];
        meters.input_extra_rms[i] = input.rms[i + 2];
    }
    for (std::size_t c = 0; c < SF_OUTPUT_CHANNELS; ++c) {
        meters.output_peak[c] = output.peak[c];
        meters.output_rms[c] = output.rms[c];
    }
}

}
