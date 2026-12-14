#pragma once

#include "channel_map.hpp"
#include "control_timer.hpp"
#include "device_backend.hpp"
#include "sixfold_engine.h"

#include "sixfold/output_mix.hpp"
#include "sixfold/route.hpp"

#include <dispatch/dispatch.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace sixfold::engine {

// The C API behind SixfoldEngine: routes by id, one output bus per output device UID.
// Threads: every control call and all automatic work (debounce, retries, restarts, teardown) run on the
// serial control queue. Device listeners run on the serial events queue; they only stop IOProcs at once
// and post the event to the control queue. get_* read under the registry lock without the control queue.
// Lock order: engine mutex, then registry lock.
class Engine {
public:
    static constexpr double kStopWaitSec = 0.100;
    static constexpr double kLastRouteWaitSec = 0.200;
    static constexpr double kDebounceSec = 0.200;
    static constexpr double kRetrySec = 2.0;

    Engine(std::unique_ptr<DeviceBackend> backend, std::unique_ptr<ControlTimer> timer);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    int32_t addRoute(const SfRouteConfig* config, const char* inputUid, const char* outputUid, SfRouteId* route);
    int32_t removeRoute(SfRouteId route);
    int32_t setRouteIntensity(SfRouteId route, float intensity);
    int32_t setRouteMode(SfRouteId route, int32_t mode);
    int32_t setRouteDetectHold(SfRouteId route, float seconds);
    int32_t setRouteInputMap(SfRouteId route, std::uint32_t left, std::uint32_t right, const std::uint32_t* extra);
    int32_t setOutputBassManagement(const char* outputUid, std::uint32_t smallMask, float crossoverHz,
                                    float lfeGainDb);
    int32_t setOutputTestTone(const char* outputUid, int32_t channel);
    int32_t setOutputCalibration(const char* outputUid, const float* trimDb, const float* delayMs);
    int32_t getRouteStats(SfRouteId route, SfStats& stats);
    int32_t getRouteMeters(SfRouteId route, SfMeters& meters);
    int32_t getOutputStats(const char* outputUid, SfOutputStats& stats);
    int32_t getOutputMeters(const char* outputUid, SfOutputMeters& meters);

    // Test support: runs the events queue and the control queue twice each, in that order.
    void drainEvents();
    // Listener contexts not yet freed (device watches).
    std::size_t listenerContexts() const { return contexts_.load(std::memory_order_acquire); }
    static IOProcCallback outputCycleCallback();
    // Called inside every output cycle, between the epoch increments; the hook may block.
    void setOutputCycleHook(void (*hook)(void*), void* ctx);

private:
    static constexpr std::size_t kSlots = SF_MAX_ROUTES_PER_OUTPUT;

    struct Counters;
    struct LiveRoute;
    struct RouteRecord;
    struct OutputBus;
    struct WatchCtx;
    struct Watch {
        DeviceId device = 0;
        std::vector<ListenerToken> tokens;
        WatchCtx* ctx = nullptr;
    };
    struct EventItem;

    template <typename Work>
    int32_t onControl(Work&& work);

    static void onInputCycle(void* ctx, const IOCycle& cycle);
    static void onOutputCycle(void* ctx, const IOCycle& cycle);
    static void onProperty(void* ctx, PropertyKind kind);
    static void runEvent(void* raw);
    static void freeWatchCtx(void* raw);

    // Events queue.
    void stopNow(const std::string& uid);
    void stopLostNow();
    void countOverload(const std::string& uid);
    void post(WatchCtx* ctx, PropertyKind kind);

    // Control queue.
    int32_t addRouteOnControl(const SfRouteConfig& config, const std::string& inputUid, const std::string& outputUid,
                              SfRouteId& route);
    int32_t removeRouteOnControl(SfRouteId route);
    void handleEvent(WatchCtx* ctx, PropertyKind kind);
    void retryAll();
    void startBus(OutputBus& bus);
    void startRoute(RouteRecord& route);
    void detachRoute(RouteRecord& route);
    void interruptRoute(RouteRecord& route, int32_t reason);
    void rebuildRoute(RouteRecord& route);
    void interruptBus(OutputBus& bus, int32_t reason);
    void interruptUid(const std::string& uid, int32_t reason);
    void sweepLost();
    void fadeOutAndDetach(const std::vector<RouteRecord*>& routes, const std::vector<OutputBus*>& endingBuses);
    void setWaiting(RouteRecord& route, int32_t state, int32_t error);
    void scheduleDebounce(const std::string& uid);
    void updateRetryTimer();
    void syncWatches();
    bool ensureWatch(const std::string& uid, DeviceId device);
    void unregisterWatch(const std::string& uid);
    void shutdown();
    std::optional<DeviceDescription> resolve(const std::string& uid);
    bool outputRunning(OutputBus& bus);
    static void quiesce(const OutputBus& bus);
    UpmixParams params(const RouteRecord& route) const;

    std::unique_ptr<DeviceBackend> backend_;
    std::unique_ptr<ControlTimer> timer_;
    dispatch_queue_t control_ = nullptr;
    dispatch_queue_t events_ = nullptr;

    // Guards the IOProc running flags: immediate stops on the events queue against starts and stops on the
    // control queue.
    std::mutex engineMutex_;
    // Guards the route and bus maps and every field get_* reads that is not atomic.
    mutable std::mutex registry_;
    std::map<SfRouteId, std::unique_ptr<RouteRecord>> routes_;
    std::map<std::string, std::unique_ptr<OutputBus>> buses_;

    // Control queue only.
    SfRouteId nextId_ = 1;
    std::map<std::string, Watch> watches_;
    std::unique_ptr<WatchCtx> deviceListCtx_;
    std::optional<ListenerToken> deviceListToken_;
    std::map<std::string, ControlTimer::TimerId> debounce_;
    std::optional<ControlTimer::TimerId> retryTimer_;
    bool shutdown_ = false;

    std::atomic<std::size_t> contexts_{0};
    std::atomic<void (*)(void*)> hook_{nullptr};
    std::atomic<void*> hookCtx_{nullptr};
};

}
