#pragma once

#include "channel_map.hpp"
#include "device_backend.hpp"
#include "sixfold_engine.h"

#include "sixfold/route.hpp"

#include <dispatch/dispatch.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace sixfold::engine {

// The C API behind SixfoldEngine. All public calls come from one control thread. Device listeners
// run on a private serial queue and only record the event and queue the stop work there.
class Engine {
public:
    static constexpr double kStopWaitSec = 0.100;

    explicit Engine(std::unique_ptr<DeviceBackend> backend);
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    int32_t start(const SfRouteConfig& config);
    int32_t stop();
    int32_t setIntensity(float intensity);
    int32_t setBassManagement(std::uint32_t smallMask, float crossoverHz, float lfeGainDb);
    int32_t setTestTone(int32_t channel);
    int32_t setMode(int32_t mode);
    int32_t setDetectHold(float seconds);
    void getStats(SfStats& stats);
    void getMeters(SfMeters& meters);

    // Runs everything queued on the event queue so far, including stop work queued by it.
    void drainEvents();

private:
    enum class Phase { Idle, Active, StoppedDeviceLost, StoppedFormatChanged };

    struct ActiveRoute;
    struct RouteEvents;
    struct ListenerSide {
        RouteEvents* events;
        bool input;
    };
    // Lives as long as the engine: a stale event of an old route may still arrive with it.
    struct RouteEvents {
        Engine* engine;
        std::uint64_t generation;
        std::atomic<int> reason{0};
        ListenerSide inputSide{this, true};
        ListenerSide outputSide{this, false};

        RouteEvents(Engine* e, std::uint64_t g) : engine(e), generation(g) {}
    };

    static void onInputCycle(void* ctx, const IOCycle& cycle);
    static void onOutputCycle(void* ctx, const IOCycle& cycle);
    static void onProperty(void* ctx, PropertyKind kind);
    static void runStopWork(void* ctx);

    void stopWork(const RouteEvents& events);
    void teardown(bool fade);
    bool registerListeners(DeviceId device, ListenerSide& side, std::vector<ListenerToken>& tokens);
    UpmixParams params() const;

    std::unique_ptr<DeviceBackend> backend_;
    dispatch_queue_t queue_;

    std::mutex mutex_;
    Phase phase_ = Phase::Idle;
    std::atomic<std::uint64_t> generation_{0};
    std::unique_ptr<ActiveRoute> route_;
    std::vector<std::unique_ptr<RouteEvents>> events_;

    float intensity_ = 0.5f;
    std::uint32_t smallMask_ = 0;
    float crossoverHz_ = 80.0f;
    float lfeGainDb_ = 0.0f;
    int32_t testTone_ = -1;
    int32_t mode_ = SF_MODE_AUTO;
    float detectHoldSec_ = 10.0f;

    std::atomic<std::uint64_t> inputOverloads_{0};
    std::atomic<std::uint64_t> outputOverloads_{0};
};

}
