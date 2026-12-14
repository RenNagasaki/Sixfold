#include "engine.hpp"

#include "validation.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <set>
#include <thread>
#include <utility>

namespace sixfold::engine {

namespace {

constexpr PropertyKind kWatchedProperties[] = {PropertyKind::Alive, PropertyKind::NominalRate,
                                               PropertyKind::StreamFormat, PropertyKind::StreamConfiguration,
                                               PropertyKind::ProcessorOverload};

constexpr double kNotStarted = -std::numeric_limits<double>::infinity();

bool isFormatEvent(PropertyKind kind) {
    return kind == PropertyKind::NominalRate || kind == PropertyKind::StreamFormat ||
           kind == PropertyKind::StreamConfiguration;
}

int32_t waitStateFor(int32_t reason) {
    return reason == SF_ROUTE_STOPPED_DEVICE_LOST ? SF_ROUTE_WAITING_DEVICE : SF_ROUTE_WAITING_FORMAT;
}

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

double secondsSince(std::atomic<double>& startSec, double nowSec) {
    double start = startSec.load(std::memory_order_relaxed);
    if (start == kNotStarted && startSec.compare_exchange_strong(start, nowSec, std::memory_order_relaxed)) {
        start = nowSec;
    }
    return nowSec - start;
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

    // Only while the IOProc that feeds the tracker is stopped.
    void resetReference() { haveReference_ = false; }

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

std::chrono::steady_clock::time_point deadlineAfter(double seconds) {
    return std::chrono::steady_clock::now() +
           std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds));
}

bool before(std::chrono::steady_clock::time_point deadline) {
    return std::chrono::steady_clock::now() < deadline;
}

void pause() {
    std::this_thread::sleep_for(std::chrono::microseconds(500));
}

std::uint8_t wiredMaskFor(const SfRouteConfig& config) {
    std::uint8_t mask = Route::kStereoMask;
    for (std::size_t i = 0; i < SF_INPUT_EXTRA_ROLES; ++i) {
        if (config.input_extra[i] != SF_CHANNEL_NONE) {
            mask = static_cast<std::uint8_t>(mask | (1u << (i + 2)));
        }
    }
    return mask;
}

bool anySample(const std::array<float*, SF_INPUT_ROLES>& roles, std::size_t frames) {
    for (const float* role : roles) {
        if (role == nullptr) {
            continue;
        }
        for (std::size_t i = 0; i < frames; ++i) {
            if (role[i] != 0.0f) {
                return true;
            }
        }
    }
    return false;
}

}

struct Engine::Counters {
    std::uint64_t underruns = 0;
    std::uint64_t overruns = 0;
    std::uint64_t excessDiscards = 0;
    std::uint64_t inputOverloads = 0;
    std::uint64_t inputCallbacks = 0;
    std::uint64_t inputDiscontinuities = 0;
    std::uint64_t modeSwitches = 0;
    std::uint64_t inputSeamFades = 0;
    std::uint64_t outputGapFades = 0;
    std::uint64_t inputSeamsSkipped = 0;
    std::uint64_t inputSignalCycles = 0;

    Counters& operator+=(const Counters& o) {
        underruns += o.underruns;
        overruns += o.overruns;
        excessDiscards += o.excessDiscards;
        inputOverloads += o.inputOverloads;
        inputCallbacks += o.inputCallbacks;
        inputDiscontinuities += o.inputDiscontinuities;
        modeSwitches += o.modeSwitches;
        inputSeamFades += o.inputSeamFades;
        outputGapFades += o.outputGapFades;
        inputSeamsSkipped += o.inputSeamsSkipped;
        inputSignalCycles += o.inputSignalCycles;
        return *this;
    }
};

// One prepared run of a route: the Route, its scratch blocks and its input IOProc (ctx = this object).
struct Engine::LiveRoute {
    LiveRoute(const RouteFormat& format, const UpmixParams& params, std::uint8_t wiredMask, std::size_t busChunk,
              DeviceId device)
        : maxBlock(format.maxBlockFrames), inputDevice(device) {
        route.prepare(format, params, wiredMask);
        input.assign(SF_INPUT_ROLES * maxBlock, 0.0f);
        for (std::size_t role = 0; role < SF_INPUT_ROLES; ++role) {
            inputRoles[role] = (wiredMask >> role) & 1u ? input.data() + role * maxBlock : nullptr;
        }
        output.assign(Route::kChannelsOut * busChunk, 0.0f);
        for (std::size_t c = 0; c < Route::kChannelsOut; ++c) {
            outputChannels[c] = output.data() + c * busChunk;
        }
    }

    Counters counters() const {
        const RouteStats r = route.stats();
        Counters c;
        c.underruns = r.underruns;
        c.overruns = r.overruns;
        c.excessDiscards = r.excessDiscards;
        c.inputOverloads = inputOverloads.load(std::memory_order_relaxed);
        c.inputCallbacks = inputCallbacks.load(std::memory_order_relaxed);
        c.inputDiscontinuities = inputClock.discontinuities();
        c.modeSwitches = r.modeSwitches;
        c.inputSeamFades = r.inputSeamFades;
        c.outputGapFades = r.outputGapFades;
        c.inputSeamsSkipped = r.inputSeamsSkipped;
        c.inputSignalCycles = inputSignalCycles.load(std::memory_order_relaxed);
        return c;
    }

    Route route;
    std::size_t maxBlock;
    DeviceId inputDevice;
    std::array<ChannelLocation, SF_INPUT_ROLES> inputs{};
    std::vector<float> input;
    std::array<float*, SF_INPUT_ROLES> inputRoles{};
    std::vector<float> output;
    std::array<float*, Route::kChannelsOut> outputChannels{};
    // Input thread only: a cut seen in a cycle that could not hand it to the route.
    bool pendingSeam = false;
    std::optional<IOProcHandle> inputProc;

    std::atomic<double> inputRateScalar{0.0};
    std::atomic<std::uint64_t> inputCallbacks{0};
    std::atomic<std::uint64_t> inputOverloads{0};
    std::atomic<std::uint64_t> inputSignalCycles{0};
    std::atomic<double> startSec{kNotStarted};
    SampleTimeTracker inputClock;
};

struct Engine::RouteRecord {
    SfRouteId id = 0;
    std::string inputUid;
    std::string outputUid;
    SfRouteConfig config{};
    std::uint8_t wiredMask = Route::kStereoMask;
    OutputBus* bus = nullptr;

    // Control queue only.
    bool active = false;
    bool interrupted = false;
    std::size_t slot = 0;

    // Written under the registry lock (on the control queue), read by get_*.
    std::unique_ptr<LiveRoute> live;
    Counters base;
    bool activePublished = false;
    int32_t waitState = SF_ROUTE_WAITING_DEVICE;
    std::uint64_t restarts = 0;
    int32_t lastInterruption = 0;
    int32_t lastError = SF_OK;

    // Engine mutex: the input IOProc of `live` is started.
    bool inputRunning = false;
};

struct Engine::OutputBus {
    Engine* engine = nullptr;
    std::string uid;
    std::array<std::uint32_t, SF_OUTPUT_CHANNELS> map{};
    std::uint32_t smallMask = 0;
    float crossoverHz = 80.0f;
    float lfeGainDb = 0.0f;
    int32_t tone = -1;
    std::array<float, SF_OUTPUT_CHANNELS> trimDb{};
    std::array<float, SF_OUTPUT_CHANNELS> delayMs{};

    // Control queue; changed under the registry lock.
    std::vector<RouteRecord*> routes;
    bool active = false;
    int32_t waitState = SF_ROUTE_WAITING_DEVICE;
    int32_t lastError = SF_OK;

    std::array<std::atomic<LiveRoute*>, kSlots> slots{};
    // Odd while an output cycle runs.
    std::atomic<std::uint64_t> epoch{0};

    // Changed only while the output IOProc is stopped; mix, device, rate and chunk under the registry lock.
    std::unique_ptr<OutputMix> mix;
    DeviceId device = 0;
    double rate = 0.0;
    std::size_t chunk = 0;
    std::optional<IOProcHandle> outputProc;
    std::array<ChannelLocation, SF_OUTPUT_CHANNELS> outputs{};
    std::vector<float> scratch;
    std::array<float*, SF_OUTPUT_CHANNELS> channels{};

    // Output thread state.
    bool pendingGap = false;
    SampleTimeTracker outputClock;
    std::atomic<double> startSec{kNotStarted};
    std::atomic<std::uint64_t> callbacks{0};
    std::atomic<std::uint64_t> overloads{0};
    std::atomic<double> rateScalar{0.0};
    std::atomic<std::uint32_t> bufferFrames{0};

    // Engine mutex.
    bool outputRunning = false;
    std::atomic<bool> runningPublished{false};
};

struct Engine::WatchCtx {
    WatchCtx(Engine* e, std::string u, DeviceId d) : engine(e), uid(std::move(u)), device(d) {}

    Engine* engine;
    std::string uid;
    DeviceId device;
    std::atomic<bool> active{true};
};

struct Engine::EventItem {
    Engine* engine;
    WatchCtx* ctx;
    PropertyKind kind;
};

template <typename Work>
int32_t Engine::onControl(Work&& work) {
    struct Job {
        std::remove_reference_t<Work>* work;
        int32_t result;
    };
    Job job{&work, SF_ERR_DEVICE_START_FAILED};
    dispatch_sync_f(control_, &job, [](void* raw) {
        Job& j = *static_cast<Job*>(raw);
        try {
            j.result = (*j.work)();
        } catch (const std::bad_alloc&) {
            j.result = SF_ERR_DEVICE_START_FAILED;
        }
    });
    return job.result;
}

Engine::Engine(std::unique_ptr<DeviceBackend> backend, std::unique_ptr<ControlTimer> timer)
    : backend_(std::move(backend)),
      timer_(std::move(timer)),
      control_(dispatch_queue_create("sixfold.engine.control", DISPATCH_QUEUE_SERIAL)),
      events_(dispatch_queue_create("sixfold.engine.events", DISPATCH_QUEUE_SERIAL)),
      deviceListCtx_(std::make_unique<WatchCtx>(this, std::string(), 0)) {
    timer_->attach(control_);
    onControl([this] {
        deviceListToken_ = backend_->addDeviceListListener(events_, &Engine::onProperty, deviceListCtx_.get());
        return SF_OK;
    });
}

Engine::~Engine() {
    onControl([this] {
        shutdown();
        return SF_OK;
    });
    drainEvents();
    dispatch_release(control_);
    dispatch_release(events_);
}

IOProcCallback Engine::outputCycleCallback() {
    return &Engine::onOutputCycle;
}

void Engine::setOutputCycleHook(void (*hook)(void*), void* ctx) {
    hookCtx_.store(ctx, std::memory_order_release);
    hook_.store(hook, std::memory_order_release);
}

void Engine::drainEvents() {
    // Events may post control work, and control work may drain the events queue and post frees.
    for (int pass = 0; pass < 2; ++pass) {
        dispatch_sync_f(events_, nullptr, [](void*) {});
        dispatch_sync_f(control_, nullptr, [](void*) {});
    }
}

// Audio threads.

void Engine::onInputCycle(void* ctx, const IOCycle& cycle) {
    LiveRoute& r = *static_cast<LiveRoute*>(ctx);
    r.inputCallbacks.store(r.inputCallbacks.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    r.inputRateScalar.store(cycle.rateScalar, std::memory_order_relaxed);
    const bool gap = r.inputClock.observe(cycle.inputSampleTimeValid, cycle.inputSampleTime, cycle.frames,
                                          secondsSince(r.startSec, cycle.nowSec));
    bool seam = r.pendingSeam || gap;
    if (cycle.input == nullptr || cycle.frames == 0) {
        r.pendingSeam = seam || cycle.input == nullptr;
        return;
    }
    r.pendingSeam = false;
    const double rate = r.route.format().inputRate;
    bool signal = false;
    for (std::size_t first = 0; first < cycle.frames; first += r.maxBlock) {
        const std::size_t frames = std::min<std::size_t>(r.maxBlock, cycle.frames - first);
        for (std::size_t role = 0; role < SF_INPUT_ROLES; ++role) {
            if (r.inputRoles[role] != nullptr) {
                copyChannel(*cycle.input, r.inputs[role], first, frames, r.inputRoles[role]);
            }
        }
        signal = signal || anySample(r.inputRoles, frames);
        const double remaining = static_cast<double>(cycle.frames - first - frames);
        r.route.push(r.inputRoles.data(), frames, cycle.nowSec - remaining / rate, seam);
        seam = false;
    }
    if (signal) {
        r.inputSignalCycles.store(r.inputSignalCycles.load(std::memory_order_relaxed) + 1,
                                  std::memory_order_relaxed);
    }
}

void Engine::onOutputCycle(void* ctx, const IOCycle& cycle) {
    OutputBus& bus = *static_cast<OutputBus*>(ctx);
    bus.epoch.fetch_add(1, std::memory_order_seq_cst);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    if (void (*hook)(void*) = bus.engine->hook_.load(std::memory_order_acquire); hook != nullptr) {
        hook(bus.engine->hookCtx_.load(std::memory_order_acquire));
    }
    bus.callbacks.store(bus.callbacks.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    bus.rateScalar.store(cycle.rateScalar, std::memory_order_relaxed);
    const bool gap = bus.outputClock.observe(cycle.outputSampleTimeValid, cycle.outputSampleTime, cycle.frames,
                                             secondsSince(bus.startSec, cycle.nowSec));
    bool gapBefore = bus.pendingGap || gap;
    if (cycle.output == nullptr) {
        bus.pendingGap = gapBefore;
        bus.epoch.fetch_add(1, std::memory_order_seq_cst);
        return;
    }
    bus.pendingGap = false;
    if (cycle.frames > bus.bufferFrames.load(std::memory_order_relaxed)) {
        bus.bufferFrames.store(cycle.frames, std::memory_order_relaxed);
    }
    AudioBufferList& list = *cycle.output;
    for (UInt32 i = 0; i < list.mNumberBuffers; ++i) {
        if (list.mBuffers[i].mData != nullptr) {
            std::memset(list.mBuffers[i].mData, 0, list.mBuffers[i].mDataByteSize);
        }
    }
    OutputMix& mix = *bus.mix;
    for (std::size_t first = 0; first < cycle.frames; first += bus.chunk) {
        const std::size_t frames = std::min<std::size_t>(bus.chunk, cycle.frames - first);
        const double timeSec = cycle.nowSec + static_cast<double>(first) / bus.rate;
        mix.begin(frames);
        for (std::atomic<LiveRoute*>& slot : bus.slots) {
            LiveRoute* r = slot.load(std::memory_order_seq_cst);
            if (r != nullptr) {
                r->route.pull(r->outputChannels.data(), frames, timeSec, gapBefore);
                mix.add(r->outputChannels.data(), frames);
            }
        }
        gapBefore = false;
        mix.finish(bus.channels.data(), frames);
        for (std::size_t c = 0; c < SF_OUTPUT_CHANNELS; ++c) {
            writeChannel(list, bus.outputs[c], first, frames, bus.channels[c]);
        }
    }
    bus.epoch.fetch_add(1, std::memory_order_seq_cst);
}

// Events queue.

void Engine::onProperty(void* ctx, PropertyKind kind) {
    WatchCtx& watch = *static_cast<WatchCtx*>(ctx);
    if (!watch.active.load(std::memory_order_acquire)) {
        return;
    }
    Engine& engine = *watch.engine;
    switch (kind) {
    case PropertyKind::ProcessorOverload:
        engine.countOverload(watch.uid);
        return;
    case PropertyKind::DeviceList:
        engine.stopLostNow();
        break;
    case PropertyKind::Alive:
        if (validatePresence(engine.backend_->describe(watch.device), watch.uid) != SF_OK) {
            engine.stopNow(watch.uid);
        }
        break;
    case PropertyKind::NominalRate:
    case PropertyKind::StreamFormat:
    case PropertyKind::StreamConfiguration:
        engine.stopNow(watch.uid);
        break;
    }
    engine.post(&watch, kind);
}

// Only stops IOProcs: freeing, unlinking and starting happen on the control queue.
void Engine::stopNow(const std::string& uid) {
    std::lock_guard engineLock(engineMutex_);
    std::vector<IOProcHandle> procs;
    {
        std::lock_guard registry(registry_);
        for (auto& [id, record] : routes_) {
            RouteRecord& r = *record;
            if (r.inputRunning && r.inputUid == uid) {
                r.live->route.requestStop();
                procs.push_back(*r.live->inputProc);
                r.inputRunning = false;
            }
        }
        auto it = buses_.find(uid);
        if (it != buses_.end() && it->second->outputRunning) {
            OutputBus& bus = *it->second;
            procs.push_back(*bus.outputProc);
            bus.outputRunning = false;
            for (RouteRecord* r : bus.routes) {
                if (r->inputRunning) {
                    procs.push_back(*r->live->inputProc);
                    r->inputRunning = false;
                }
            }
        }
    }
    for (IOProcHandle proc : procs) {
        backend_->stop(proc);
    }
}

void Engine::stopLostNow() {
    std::vector<std::pair<std::string, DeviceId>> used;
    {
        std::lock_guard registry(registry_);
        for (auto& [id, record] : routes_) {
            if (record->activePublished) {
                used.emplace_back(record->inputUid, record->live->inputDevice);
            }
        }
        for (auto& [uid, bus] : buses_) {
            if (bus->runningPublished.load(std::memory_order_relaxed)) {
                used.emplace_back(uid, bus->device);
            }
        }
    }
    std::set<std::string> lost;
    for (const auto& [uid, device] : used) {
        const std::optional<DeviceId> current = backend_->deviceForUID(uid);
        if (!current || *current != device || validatePresence(backend_->describe(device), uid) != SF_OK) {
            lost.insert(uid);
        }
    }
    for (const std::string& uid : lost) {
        stopNow(uid);
    }
}

void Engine::countOverload(const std::string& uid) {
    std::lock_guard registry(registry_);
    for (auto& [id, record] : routes_) {
        if (record->live && record->inputUid == uid) {
            record->live->inputOverloads.fetch_add(1, std::memory_order_relaxed);
        }
    }
    auto it = buses_.find(uid);
    if (it != buses_.end()) {
        it->second->overloads.fetch_add(1, std::memory_order_relaxed);
    }
}

void Engine::post(WatchCtx* ctx, PropertyKind kind) {
    dispatch_async_f(control_, new EventItem{this, ctx, kind}, &Engine::runEvent);
}

// Control queue.

void Engine::runEvent(void* raw) {
    std::unique_ptr<EventItem> item(static_cast<EventItem*>(raw));
    Engine& engine = *item->engine;
    // The context is freed only after every event item queued for it has run.
    if (engine.shutdown_ || !item->ctx->active.load(std::memory_order_acquire)) {
        return;
    }
    try {
        engine.handleEvent(item->ctx, item->kind);
    } catch (const std::bad_alloc&) {
        engine.updateRetryTimer();
    }
}

void Engine::freeWatchCtx(void* raw) {
    WatchCtx* ctx = static_cast<WatchCtx*>(raw);
    Engine* engine = ctx->engine;
    delete ctx;
    engine->contexts_.fetch_sub(1, std::memory_order_acq_rel);
}

void Engine::handleEvent(WatchCtx* ctx, PropertyKind kind) {
    if (kind == PropertyKind::Alive || kind == PropertyKind::DeviceList) {
        sweepLost();
    } else if (isFormatEvent(kind)) {
        interruptUid(ctx->uid, SF_ROUTE_STOPPED_FORMAT_CHANGED);
        scheduleDebounce(ctx->uid);
    }
    retryAll();
}

std::optional<DeviceDescription> Engine::resolve(const std::string& uid) {
    const std::optional<DeviceId> id = backend_->deviceForUID(uid);
    if (!id) {
        return std::nullopt;
    }
    std::optional<DeviceDescription> device = backend_->describe(*id);
    if (validatePresence(device, uid) != SF_OK) {
        return std::nullopt;
    }
    return device;
}

bool Engine::outputRunning(OutputBus& bus) {
    std::lock_guard engineLock(engineMutex_);
    return bus.outputRunning;
}

// After it returns no output cycle that started before the call is still running.
void Engine::quiesce(const OutputBus& bus) {
    const std::uint64_t epoch = bus.epoch.load(std::memory_order_seq_cst);
    if ((epoch & 1u) == 0) {
        return;
    }
    while (bus.epoch.load(std::memory_order_seq_cst) == epoch) {
        std::this_thread::yield();
    }
}

UpmixParams Engine::params(const RouteRecord& route) const {
    UpmixParams p;
    p.intensity = route.config.intensity;
    p.smallMask = route.bus->smallMask;
    p.crossoverHz = route.bus->crossoverHz;
    p.lfeGainDb = route.bus->lfeGainDb;
    return p;
}

void Engine::setWaiting(RouteRecord& route, int32_t state, int32_t error) {
    std::lock_guard registry(registry_);
    route.waitState = state;
    route.lastError = error;
    route.activePublished = false;
}

void Engine::retryAll() {
    syncWatches();
    for (auto& [uid, bus] : buses_) {
        startBus(*bus);
    }
    for (auto& [id, record] : routes_) {
        startRoute(*record);
    }
    updateRetryTimer();
}

void Engine::startBus(OutputBus& bus) {
    if (bus.active || debounce_.count(bus.uid) != 0) {
        return;
    }
    auto fail = [&](int32_t state, int32_t error) {
        bus.waitState = state;
        bus.lastError = error;
        for (RouteRecord* r : bus.routes) {
            setWaiting(*r, state, error);
        }
    };
    const std::optional<DeviceDescription> device = resolve(bus.uid);
    if (!device) {
        fail(SF_ROUTE_WAITING_DEVICE, SF_ERR_DEVICE_NOT_FOUND);
        return;
    }
    if (int32_t r = validateOutputChannels(bus.map.data(), *device); r != SF_OK) {
        fail(SF_ROUTE_WAITING_FORMAT, r);
        return;
    }
    if (int32_t r = validateOutputFormat(bus.map.data(), *device); r != SF_OK) {
        fail(SF_ROUTE_WAITING_FORMAT, r);
        return;
    }
    const std::optional<BufferFrameSizeRange> range = backend_->bufferFrameSizeRange(device->id);
    if (!range) {
        fail(SF_ROUTE_WAITING_DEVICE, SF_ERR_DEVICE_NOT_FOUND);
        return;
    }
    if (!ensureWatch(bus.uid, device->id)) {
        fail(SF_ROUTE_WAITING_DEVICE, SF_ERR_DEVICE_START_FAILED);
        return;
    }
    const std::size_t chunk = std::clamp<std::size_t>(range->max, 1, Route::kMaxBlockFrames);
    auto mix = std::make_unique<OutputMix>();
    mix->prepare(device->nominalRate, chunk);
    mix->setTestTone(bus.tone);
    mix->setCalibration(bus.trimDb.data(), bus.delayMs.data());
    const std::optional<IOProcHandle> proc = backend_->createIOProc(device->id, &Engine::onOutputCycle, &bus);
    if (!proc) {
        fail(SF_ROUTE_WAITING_DEVICE, SF_ERR_DEVICE_START_FAILED);
        return;
    }
    const std::vector<ChannelLocation> locations = mapChannels(device->outputStreams);
    for (std::size_t c = 0; c < SF_OUTPUT_CHANNELS; ++c) {
        bus.outputs[c] = locations[bus.map[c]];
    }
    bus.scratch.assign(SF_OUTPUT_CHANNELS * chunk, 0.0f);
    for (std::size_t c = 0; c < SF_OUTPUT_CHANNELS; ++c) {
        bus.channels[c] = bus.scratch.data() + c * chunk;
    }
    bus.outputProc = proc;
    bus.pendingGap = false;
    bus.outputClock.resetReference();
    bus.startSec.store(kNotStarted, std::memory_order_relaxed);
    std::unique_ptr<OutputMix> previous;
    {
        std::lock_guard registry(registry_);
        previous = std::move(bus.mix);
        bus.mix = std::move(mix);
        bus.device = device->id;
        bus.rate = device->nominalRate;
        bus.chunk = chunk;
    }
    bool started = false;
    {
        std::lock_guard engineLock(engineMutex_);
        started = backend_->start(*proc);
        bus.outputRunning = started;
    }
    if (!started) {
        backend_->destroyIOProc(*proc);
        bus.outputProc.reset();
        fail(SF_ROUTE_WAITING_DEVICE, SF_ERR_DEVICE_START_FAILED);
        return;
    }
    bus.active = true;
    bus.lastError = SF_OK;
    bus.runningPublished.store(true, std::memory_order_relaxed);
}

void Engine::startRoute(RouteRecord& route) {
    if (route.active) {
        return;
    }
    OutputBus& bus = *route.bus;
    if (!bus.active) {
        setWaiting(route, bus.waitState, bus.lastError);
        return;
    }
    if (debounce_.count(route.inputUid) != 0) {
        return;
    }
    const std::optional<DeviceDescription> device = resolve(route.inputUid);
    if (!device) {
        setWaiting(route, SF_ROUTE_WAITING_DEVICE, SF_ERR_DEVICE_NOT_FOUND);
        return;
    }
    int32_t fit = validateInputChannels(route.config, *device);
    if (fit == SF_OK) {
        fit = validateInputFormat(route.config, *device);
    }
    if (fit == SF_OK) {
        fit = validateRateRatio(device->nominalRate, bus.rate);
    }
    if (fit != SF_OK) {
        setWaiting(route, SF_ROUTE_WAITING_FORMAT, fit);
        return;
    }
    const std::optional<BufferFrameSizeRange> range = backend_->bufferFrameSizeRange(device->id);
    if (!range) {
        setWaiting(route, SF_ROUTE_WAITING_DEVICE, SF_ERR_DEVICE_NOT_FOUND);
        return;
    }
    if (!ensureWatch(route.inputUid, device->id)) {
        setWaiting(route, SF_ROUTE_WAITING_DEVICE, SF_ERR_DEVICE_START_FAILED);
        return;
    }
    const std::size_t maxBlock =
        std::clamp<std::size_t>(std::max<std::size_t>(range->max, bus.chunk), 1, Route::kMaxBlockFrames);
    const RouteFormat format{device->nominalRate, bus.rate, maxBlock, route.config.safety_ms};
    auto live = std::make_unique<LiveRoute>(format, params(route), route.wiredMask, bus.chunk, device->id);
    live->route.setMode(static_cast<RouteMode>(route.config.mode));
    live->route.setDetectHold(route.config.detect_hold_sec);
    const std::vector<ChannelLocation> locations = mapChannels(device->inputStreams);
    live->inputs[0] = locations[route.config.input_left];
    live->inputs[1] = locations[route.config.input_right];
    for (std::size_t i = 0; i < SF_INPUT_EXTRA_ROLES; ++i) {
        if (route.config.input_extra[i] != SF_CHANNEL_NONE) {
            live->inputs[i + 2] = locations[route.config.input_extra[i]];
        }
    }
    live->inputProc = backend_->createIOProc(device->id, &Engine::onInputCycle, live.get());
    if (!live->inputProc) {
        setWaiting(route, SF_ROUTE_WAITING_DEVICE, SF_ERR_DEVICE_START_FAILED);
        return;
    }
    std::size_t slot = 0;
    while (slot < kSlots && bus.slots[slot].load(std::memory_order_relaxed) != nullptr) {
        ++slot;
    }
    bus.slots[slot].store(live.get(), std::memory_order_seq_cst);

    const IOProcHandle proc = *live->inputProc;
    std::unique_ptr<LiveRoute> previous;
    bool started = false;
    {
        std::lock_guard engineLock(engineMutex_);
        started = bus.outputRunning && backend_->start(proc);
        if (started) {
            std::lock_guard registry(registry_);
            previous = std::move(route.live);
            if (previous) {
                route.base += previous->counters();
            }
            route.live = std::move(live);
            route.inputRunning = true;
            route.activePublished = true;
            route.lastError = SF_OK;
            if (route.interrupted) {
                ++route.restarts;
            }
        }
    }
    if (!started) {
        bus.slots[slot].store(nullptr, std::memory_order_seq_cst);
        quiesce(bus);
        backend_->destroyIOProc(proc);
        setWaiting(route, SF_ROUTE_WAITING_DEVICE, SF_ERR_DEVICE_START_FAILED);
        return;
    }
    route.interrupted = false;
    route.active = true;
    route.slot = slot;
}

void Engine::detachRoute(RouteRecord& route) {
    LiveRoute& live = *route.live;
    OutputBus& bus = *route.bus;
    live.route.requestStop();
    {
        std::lock_guard engineLock(engineMutex_);
        if (route.inputRunning) {
            backend_->stop(*live.inputProc);
            route.inputRunning = false;
        }
    }
    // The input already stopped: the route fades over what is left in its ring.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    quiesce(bus);
    const auto deadline = deadlineAfter(kStopWaitSec);
    while (!live.route.priming() && !live.route.isSilent() && outputRunning(bus) && before(deadline)) {
        pause();
    }
    bus.slots[route.slot].store(nullptr, std::memory_order_seq_cst);
    quiesce(bus);
    backend_->destroyIOProc(*live.inputProc);
    live.inputProc.reset();
    route.active = false;
}

void Engine::interruptRoute(RouteRecord& route, int32_t reason) {
    if (!route.active) {
        return;
    }
    detachRoute(route);
    route.interrupted = true;
    std::lock_guard registry(registry_);
    route.activePublished = false;
    route.waitState = waitStateFor(reason);
    route.lastInterruption = reason;
}

void Engine::rebuildRoute(RouteRecord& route) {
    detachRoute(route);
    {
        std::lock_guard registry(registry_);
        route.activePublished = false;
        route.waitState = SF_ROUTE_WAITING_DEVICE;
    }
    startRoute(route);
    updateRetryTimer();
}

void Engine::interruptBus(OutputBus& bus, int32_t reason) {
    if (!bus.active) {
        return;
    }
    {
        std::lock_guard engineLock(engineMutex_);
        if (bus.outputRunning) {
            backend_->stop(*bus.outputProc);
            bus.outputRunning = false;
        }
        for (RouteRecord* r : bus.routes) {
            if (r->inputRunning) {
                backend_->stop(*r->live->inputProc);
                r->inputRunning = false;
            }
        }
    }
    for (RouteRecord* r : bus.routes) {
        if (!r->active) {
            continue;
        }
        bus.slots[r->slot].store(nullptr, std::memory_order_seq_cst);
        backend_->destroyIOProc(*r->live->inputProc);
        r->live->inputProc.reset();
        r->active = false;
        r->interrupted = true;
        std::lock_guard registry(registry_);
        r->activePublished = false;
        r->waitState = waitStateFor(reason);
        r->lastInterruption = reason;
    }
    backend_->destroyIOProc(*bus.outputProc);
    bus.outputProc.reset();
    bus.active = false;
    bus.waitState = waitStateFor(reason);
    bus.runningPublished.store(false, std::memory_order_relaxed);
}

void Engine::interruptUid(const std::string& uid, int32_t reason) {
    for (auto& [id, record] : routes_) {
        if (record->inputUid == uid) {
            interruptRoute(*record, reason);
        }
    }
    auto it = buses_.find(uid);
    if (it != buses_.end()) {
        interruptBus(*it->second, reason);
    }
}

void Engine::sweepLost() {
    for (auto& [uid, bus] : buses_) {
        if (bus->active) {
            const std::optional<DeviceDescription> device = resolve(uid);
            if (!device || device->id != bus->device) {
                interruptBus(*bus, SF_ROUTE_STOPPED_DEVICE_LOST);
            }
        }
    }
    for (auto& [id, record] : routes_) {
        if (record->active) {
            const std::optional<DeviceDescription> device = resolve(record->inputUid);
            if (!device || device->id != record->live->inputDevice) {
                interruptRoute(*record, SF_ROUTE_STOPPED_DEVICE_LOST);
            }
        }
    }
}

void Engine::scheduleDebounce(const std::string& uid) {
    auto it = debounce_.find(uid);
    if (it != debounce_.end()) {
        timer_->cancel(it->second);
    }
    debounce_[uid] = timer_->schedule(kDebounceSec, [this, uid] {
        debounce_.erase(uid);
        try {
            // Stream objects may have changed with the format: register the listeners again.
            unregisterWatch(uid);
            retryAll();
        } catch (const std::bad_alloc&) {
            updateRetryTimer();
        }
    });
}

void Engine::updateRetryTimer() {
    bool waiting = false;
    for (const auto& [id, record] : routes_) {
        waiting = waiting || !record->active;
    }
    if (waiting && !retryTimer_) {
        retryTimer_ = timer_->schedule(kRetrySec, [this] {
            retryTimer_.reset();
            try {
                retryAll();
            } catch (const std::bad_alloc&) {
                updateRetryTimer();
            }
        });
    } else if (!waiting && retryTimer_) {
        timer_->cancel(*retryTimer_);
        retryTimer_.reset();
    }
}

void Engine::syncWatches() {
    std::set<std::string> used;
    for (const auto& [id, record] : routes_) {
        used.insert(record->inputUid);
        used.insert(record->outputUid);
    }
    std::vector<std::string> unused;
    for (const auto& [uid, watch] : watches_) {
        if (used.count(uid) == 0) {
            unused.push_back(uid);
        }
    }
    for (const std::string& uid : unused) {
        unregisterWatch(uid);
    }
    for (const std::string& uid : used) {
        const std::optional<DeviceDescription> device = resolve(uid);
        if (device) {
            ensureWatch(uid, device->id);
        } else {
            unregisterWatch(uid);
        }
    }
}

bool Engine::ensureWatch(const std::string& uid, DeviceId device) {
    auto it = watches_.find(uid);
    if (it != watches_.end()) {
        if (it->second.device == device) {
            return true;
        }
        unregisterWatch(uid);
    }
    Watch watch;
    watch.device = device;
    watch.ctx = new WatchCtx(this, uid, device);
    contexts_.fetch_add(1, std::memory_order_acq_rel);
    watches_[uid] = watch;
    for (PropertyKind kind : kWatchedProperties) {
        const std::optional<ListenerToken> token =
            backend_->addListener(device, kind, events_, &Engine::onProperty, watch.ctx);
        if (!token) {
            unregisterWatch(uid);
            return false;
        }
        watches_[uid].tokens.push_back(*token);
    }
    return true;
}

void Engine::unregisterWatch(const std::string& uid) {
    auto it = watches_.find(uid);
    if (it == watches_.end()) {
        return;
    }
    Watch watch = std::move(it->second);
    watches_.erase(it);
    watch.ctx->active.store(false, std::memory_order_release);
    for (ListenerToken token : watch.tokens) {
        backend_->removeListener(token);
    }
    // An event queued before removeListener returned may still run: free after it and after its control item.
    dispatch_sync_f(events_, nullptr, [](void*) {});
    dispatch_async_f(control_, watch.ctx, &Engine::freeWatchCtx);
}

void Engine::fadeOutAndDetach(const std::vector<RouteRecord*>& routes, const std::vector<OutputBus*>& endingBuses) {
    for (RouteRecord* r : routes) {
        if (r->active) {
            r->live->route.requestStop();
        }
    }
    for (OutputBus* bus : endingBuses) {
        if (bus->active) {
            bus->mix->requestToneFadeOut();
        }
    }
    std::atomic_thread_fence(std::memory_order_seq_cst);
    // A route still priming after one cycle boundary can no longer become audible: the stop keeps it priming.
    for (RouteRecord* r : routes) {
        quiesce(*r->bus);
    }
    for (OutputBus* bus : endingBuses) {
        quiesce(*bus);
    }
    const auto deadline = deadlineAfter(endingBuses.empty() ? kStopWaitSec : kLastRouteWaitSec);
    auto silent = [&] {
        for (RouteRecord* r : routes) {
            if (r->active && !r->live->route.priming() && !r->live->route.isSilent() && outputRunning(*r->bus)) {
                return false;
            }
        }
        for (OutputBus* bus : endingBuses) {
            if (bus->active && !bus->mix->isToneSilent() && outputRunning(*bus)) {
                return false;
            }
        }
        return true;
    };
    while (!silent() && before(deadline)) {
        pause();
    }
    // The calibration delay and the limiter lookahead hold the end of the program: render that many silent frames.
    std::vector<std::uint64_t> flushedAt;
    for (OutputBus* bus : endingBuses) {
        flushedAt.push_back(bus->active ? bus->mix->renderedFrames() + bus->mix->lookaheadFrames() +
                                              bus->mix->maxCalibrationDelayFrames()
                                        : 0);
    }
    auto flushed = [&] {
        for (std::size_t i = 0; i < endingBuses.size(); ++i) {
            OutputBus& bus = *endingBuses[i];
            if (bus.active && outputRunning(bus) && bus.mix->renderedFrames() < flushedAt[i]) {
                return false;
            }
        }
        return true;
    };
    while (!flushed() && before(deadline)) {
        pause();
    }

    for (RouteRecord* r : routes) {
        if (!r->active) {
            continue;
        }
        r->bus->slots[r->slot].store(nullptr, std::memory_order_seq_cst);
        quiesce(*r->bus);
        {
            std::lock_guard engineLock(engineMutex_);
            if (r->inputRunning) {
                backend_->stop(*r->live->inputProc);
                r->inputRunning = false;
            }
        }
        backend_->destroyIOProc(*r->live->inputProc);
        r->live->inputProc.reset();
        r->active = false;
    }
    for (OutputBus* bus : endingBuses) {
        if (!bus->active) {
            continue;
        }
        {
            std::lock_guard engineLock(engineMutex_);
            if (bus->outputRunning) {
                backend_->stop(*bus->outputProc);
                bus->outputRunning = false;
            }
        }
        backend_->destroyIOProc(*bus->outputProc);
        bus->outputProc.reset();
        bus->active = false;
        bus->runningPublished.store(false, std::memory_order_relaxed);
    }
}

int32_t Engine::addRoute(const SfRouteConfig* config, const char* inputUid, const char* outputUid,
                         SfRouteId* route) {
    if (route == nullptr || inputUid == nullptr || outputUid == nullptr || *inputUid == '\0' ||
        *outputUid == '\0') {
        return SF_ERR_INVALID_ARGUMENT;
    }
    if (int32_t result = validateRouteConfig(config); result != SF_OK) {
        return result;
    }
    const std::string input(inputUid);
    const std::string output(outputUid);
    SfRouteId id = 0;
    const int32_t result = onControl([&] { return addRouteOnControl(*config, input, output, id); });
    if (result == SF_OK) {
        *route = id;
    }
    return result;
}

int32_t Engine::addRouteOnControl(const SfRouteConfig& config, const std::string& inputUid,
                                  const std::string& outputUid, SfRouteId& route) {
    for (const auto& [id, record] : routes_) {
        if (record->inputUid == inputUid && record->outputUid == outputUid) {
            return SF_ERR_DUPLICATE_ROUTE;
        }
    }
    auto busIt = buses_.find(outputUid);
    OutputBus* bus = busIt == buses_.end() ? nullptr : busIt->second.get();
    if (bus != nullptr) {
        if (bus->routes.size() >= kSlots) {
            return SF_ERR_TOO_MANY_ROUTES;
        }
        if (!std::equal(bus->map.begin(), bus->map.end(), std::begin(config.output_map))) {
            return SF_ERR_OUTPUT_MAP_CONFLICT;
        }
    }
    std::unique_ptr<OutputBus> newBus;
    if (bus == nullptr) {
        newBus = std::make_unique<OutputBus>();
        newBus->engine = this;
        newBus->uid = outputUid;
        std::copy(std::begin(config.output_map), std::end(config.output_map), newBus->map.begin());
        newBus->smallMask = config.small_mask;
        newBus->crossoverHz = config.crossover_hz;
        newBus->lfeGainDb = config.lfe_gain_db;
        std::copy(std::begin(config.output_trim_db), std::end(config.output_trim_db), newBus->trimDb.begin());
        std::copy(std::begin(config.output_delay_ms), std::end(config.output_delay_ms), newBus->delayMs.begin());
        bus = newBus.get();
    }
    auto record = std::make_unique<RouteRecord>();
    record->id = nextId_++;
    if (nextId_ == 0) {
        nextId_ = 1;
    }
    record->inputUid = inputUid;
    record->outputUid = outputUid;
    record->config = config;
    record->bus = bus;
    record->wiredMask = wiredMaskFor(config);
    RouteRecord& added = *record;
    {
        std::lock_guard registry(registry_);
        if (newBus) {
            buses_[outputUid] = std::move(newBus);
        }
        bus->routes.push_back(&added);
        routes_[added.id] = std::move(record);
    }
    route = added.id;
    syncWatches();
    startBus(*bus);
    startRoute(added);
    updateRetryTimer();
    return SF_OK;
}

int32_t Engine::removeRoute(SfRouteId route) {
    return onControl([&] { return removeRouteOnControl(route); });
}

int32_t Engine::removeRouteOnControl(SfRouteId id) {
    auto it = routes_.find(id);
    if (it == routes_.end()) {
        return SF_ERR_ROUTE_NOT_FOUND;
    }
    RouteRecord& route = *it->second;
    OutputBus& bus = *route.bus;
    const bool last = bus.routes.size() == 1;
    std::vector<OutputBus*> ending;
    if (last) {
        ending.push_back(&bus);
    }
    fadeOutAndDetach({&route}, ending);

    std::unique_ptr<RouteRecord> freedRoute;
    std::unique_ptr<OutputBus> freedBus;
    {
        std::lock_guard registry(registry_);
        freedRoute = std::move(it->second);
        routes_.erase(it);
        bus.routes.erase(std::find(bus.routes.begin(), bus.routes.end(), &route));
        if (last) {
            auto busIt = buses_.find(bus.uid);
            freedBus = std::move(busIt->second);
            buses_.erase(busIt);
        }
    }
    freedRoute.reset();
    freedBus.reset();
    syncWatches();
    updateRetryTimer();
    return SF_OK;
}

int32_t Engine::setRouteIntensity(SfRouteId id, float intensity) {
    if (validateIntensity(intensity) != SF_OK) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    return onControl([&] {
        auto it = routes_.find(id);
        if (it == routes_.end()) {
            return SF_ERR_ROUTE_NOT_FOUND;
        }
        RouteRecord& route = *it->second;
        route.config.intensity = intensity;
        if (route.active) {
            route.live->route.setParams(params(route));
        }
        return SF_OK;
    });
}

int32_t Engine::setRouteMode(SfRouteId id, int32_t mode) {
    if (validateMode(mode) != SF_OK) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    return onControl([&] {
        auto it = routes_.find(id);
        if (it == routes_.end()) {
            return SF_ERR_ROUTE_NOT_FOUND;
        }
        RouteRecord& route = *it->second;
        route.config.mode = mode;
        if (route.active) {
            route.live->route.setMode(static_cast<RouteMode>(mode));
        }
        return SF_OK;
    });
}

int32_t Engine::setRouteDetectHold(SfRouteId id, float seconds) {
    if (validateDetectHold(seconds) != SF_OK) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    return onControl([&] {
        auto it = routes_.find(id);
        if (it == routes_.end()) {
            return SF_ERR_ROUTE_NOT_FOUND;
        }
        RouteRecord& route = *it->second;
        route.config.detect_hold_sec = seconds;
        if (route.active) {
            route.live->route.setDetectHold(seconds);
        }
        return SF_OK;
    });
}

int32_t Engine::setRouteInputMap(SfRouteId id, std::uint32_t left, std::uint32_t right,
                                 const std::uint32_t* extra) {
    std::array<std::uint32_t, SF_INPUT_EXTRA_ROLES> extras;
    extras.fill(SF_CHANNEL_NONE);
    if (extra != nullptr) {
        std::copy(extra, extra + SF_INPUT_EXTRA_ROLES, extras.begin());
    }
    if (validateInputRoles(left, right, extras.data()) != SF_OK) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    return onControl([&] {
        auto it = routes_.find(id);
        if (it == routes_.end()) {
            return SF_ERR_ROUTE_NOT_FOUND;
        }
        RouteRecord& route = *it->second;
        SfRouteConfig& config = route.config;
        if (config.input_left == left && config.input_right == right &&
            std::equal(extras.begin(), extras.end(), std::begin(config.input_extra))) {
            return SF_OK;
        }
        config.input_left = left;
        config.input_right = right;
        std::copy(extras.begin(), extras.end(), std::begin(config.input_extra));
        route.wiredMask = wiredMaskFor(config);
        if (route.active) {
            rebuildRoute(route);
        }
        return SF_OK;
    });
}

int32_t Engine::setOutputBassManagement(const char* outputUid, std::uint32_t smallMask, float crossoverHz,
                                        float lfeGainDb) {
    if (outputUid == nullptr || validateBassManagement(smallMask, crossoverHz, lfeGainDb) != SF_OK) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    const std::string uid(outputUid);
    return onControl([&] {
        auto it = buses_.find(uid);
        if (it == buses_.end()) {
            return SF_ERR_ROUTE_NOT_FOUND;
        }
        OutputBus& bus = *it->second;
        bus.smallMask = smallMask;
        bus.crossoverHz = crossoverHz;
        bus.lfeGainDb = lfeGainDb;
        for (RouteRecord* r : bus.routes) {
            if (r->active) {
                r->live->route.setParams(params(*r));
            }
        }
        return SF_OK;
    });
}

int32_t Engine::setOutputTestTone(const char* outputUid, int32_t channel) {
    if (outputUid == nullptr || validateTestTone(channel) != SF_OK) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    const std::string uid(outputUid);
    return onControl([&] {
        auto it = buses_.find(uid);
        if (it == buses_.end()) {
            return SF_ERR_ROUTE_NOT_FOUND;
        }
        OutputBus& bus = *it->second;
        bus.tone = channel;
        if (bus.mix) {
            bus.mix->setTestTone(channel);
        }
        return SF_OK;
    });
}

int32_t Engine::setOutputCalibration(const char* outputUid, const float* trimDb, const float* delayMs) {
    if (outputUid == nullptr || trimDb == nullptr || delayMs == nullptr ||
        validateCalibration(trimDb, delayMs) != SF_OK) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    const std::string uid(outputUid);
    return onControl([&] {
        auto it = buses_.find(uid);
        if (it == buses_.end()) {
            return SF_ERR_ROUTE_NOT_FOUND;
        }
        OutputBus& bus = *it->second;
        std::copy(trimDb, trimDb + SF_OUTPUT_CHANNELS, bus.trimDb.begin());
        std::copy(delayMs, delayMs + SF_OUTPUT_CHANNELS, bus.delayMs.begin());
        if (bus.mix) {
            bus.mix->setCalibration(trimDb, delayMs);
        }
        return SF_OK;
    });
}

int32_t Engine::getRouteStats(SfRouteId id, SfStats& stats) {
    std::memset(&stats, 0, sizeof(stats));
    std::lock_guard registry(registry_);
    auto it = routes_.find(id);
    if (it == routes_.end()) {
        return SF_ERR_ROUTE_NOT_FOUND;
    }
    const RouteRecord& route = *it->second;
    const OutputBus& bus = *route.bus;
    const LiveRoute* live = route.live.get();
    Counters c = route.base;
    if (live != nullptr) {
        c += live->counters();
        const RouteStats r = live->route.stats();
        const RouteFormat& format = live->route.format();
        stats.input_rate = format.inputRate;
        stats.output_rate = format.outputRate;
        stats.input_buffer_frames = r.inputBlockFrames;
        stats.output_buffer_frames = r.outputBlockFrames;
        stats.fill_frames = r.fillFrames;
        stats.target_fill_frames = r.targetFillFrames;
        stats.ratio = r.ratio;
        stats.drift_ppm = r.driftPpm;
        stats.input_rate_scalar = live->inputRateScalar.load(std::memory_order_relaxed);
        stats.internal_latency_ms = r.internalLatencyMs;
        stats.last_input_gap_frames = live->inputClock.lastGapFrames();
        stats.last_input_gap_sec = live->inputClock.lastGapSec();
        stats.input_format = static_cast<int32_t>(r.inputFormat);
        stats.active_mode = static_cast<int32_t>(r.activeMode);
    }
    if (route.activePublished && live != nullptr) {
        stats.state = live->route.priming() ? SF_ROUTE_PRIMING : SF_ROUTE_RUNNING;
    } else {
        stats.state = static_cast<SfRouteState>(route.waitState);
    }
    stats.underruns = c.underruns;
    stats.overruns = c.overruns;
    stats.excess_discards = c.excessDiscards;
    stats.input_overloads = c.inputOverloads;
    stats.input_callbacks = c.inputCallbacks;
    stats.input_discontinuities = c.inputDiscontinuities;
    stats.mode_switches = c.modeSwitches;
    stats.input_seam_fades = c.inputSeamFades;
    stats.output_gap_fades = c.outputGapFades;
    stats.input_seams_skipped = c.inputSeamsSkipped;
    stats.input_signal_cycles = c.inputSignalCycles;
    stats.output_overloads = bus.overloads.load(std::memory_order_relaxed);
    stats.output_rate_scalar = bus.rateScalar.load(std::memory_order_relaxed);
    stats.output_callbacks = bus.callbacks.load(std::memory_order_relaxed);
    stats.output_discontinuities = bus.outputClock.discontinuities();
    stats.last_output_gap_frames = bus.outputClock.lastGapFrames();
    stats.last_output_gap_sec = bus.outputClock.lastGapSec();
    stats.restarts = route.restarts;
    stats.last_interruption = route.lastInterruption;
    stats.last_error = route.lastError;
    return SF_OK;
}

int32_t Engine::getRouteMeters(SfRouteId id, SfMeters& meters) {
    std::memset(&meters, 0, sizeof(meters));
    std::lock_guard registry(registry_);
    auto it = routes_.find(id);
    if (it == routes_.end()) {
        return SF_ERR_ROUTE_NOT_FOUND;
    }
    LiveRoute* live = it->second->live.get();
    if (live == nullptr) {
        return SF_OK;
    }
    MeterSnapshot input;
    MeterSnapshot output;
    live->route.readMeters(input, output);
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
    return SF_OK;
}

int32_t Engine::getOutputStats(const char* outputUid, SfOutputStats& stats) {
    std::memset(&stats, 0, sizeof(stats));
    if (outputUid == nullptr) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    std::lock_guard registry(registry_);
    auto it = buses_.find(outputUid);
    if (it == buses_.end()) {
        return SF_ERR_ROUTE_NOT_FOUND;
    }
    const OutputBus& bus = *it->second;
    stats.routes = static_cast<std::uint32_t>(bus.routes.size());
    stats.running = bus.runningPublished.load(std::memory_order_relaxed) ? 1 : 0;
    stats.rate = bus.rate;
    stats.buffer_frames = bus.bufferFrames.load(std::memory_order_relaxed);
    if (bus.mix) {
        stats.lookahead_ms = bus.mix->lookaheadMs();
        stats.limiter_engagements = bus.mix->limiterEngagements();
        stats.limiter_max_reduction_db = bus.mix->limiterMaxReductionDb();
    }
    stats.output_callbacks = bus.callbacks.load(std::memory_order_relaxed);
    stats.output_overloads = bus.overloads.load(std::memory_order_relaxed);
    stats.output_discontinuities = bus.outputClock.discontinuities();
    return SF_OK;
}

int32_t Engine::getOutputMeters(const char* outputUid, SfOutputMeters& meters) {
    std::memset(&meters, 0, sizeof(meters));
    if (outputUid == nullptr) {
        return SF_ERR_INVALID_ARGUMENT;
    }
    std::lock_guard registry(registry_);
    auto it = buses_.find(outputUid);
    if (it == buses_.end()) {
        return SF_ERR_ROUTE_NOT_FOUND;
    }
    OutputBus& bus = *it->second;
    if (!bus.mix) {
        return SF_OK;
    }
    MeterSnapshot output;
    bus.mix->readMeter(output);
    for (std::size_t c = 0; c < SF_OUTPUT_CHANNELS; ++c) {
        meters.peak[c] = output.peak[c];
        meters.rms[c] = output.rms[c];
    }
    return SF_OK;
}

void Engine::shutdown() {
    shutdown_ = true;
    for (const auto& [uid, timer] : debounce_) {
        timer_->cancel(timer);
    }
    debounce_.clear();
    if (retryTimer_) {
        timer_->cancel(*retryTimer_);
        retryTimer_.reset();
    }
    std::vector<RouteRecord*> routes;
    std::vector<OutputBus*> buses;
    for (auto& [id, record] : routes_) {
        routes.push_back(record.get());
    }
    for (auto& [uid, bus] : buses_) {
        buses.push_back(bus.get());
    }
    fadeOutAndDetach(routes, buses);
    std::map<SfRouteId, std::unique_ptr<RouteRecord>> freedRoutes;
    std::map<std::string, std::unique_ptr<OutputBus>> freedBuses;
    {
        std::lock_guard registry(registry_);
        freedRoutes.swap(routes_);
        freedBuses.swap(buses_);
    }
    freedRoutes.clear();
    freedBuses.clear();
    while (!watches_.empty()) {
        unregisterWatch(watches_.begin()->first);
    }
    deviceListCtx_->active.store(false, std::memory_order_release);
    if (deviceListToken_) {
        backend_->removeListener(*deviceListToken_);
        deviceListToken_.reset();
    }
}

}
