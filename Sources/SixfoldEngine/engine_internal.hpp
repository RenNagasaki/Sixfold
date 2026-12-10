#pragma once

#include "control_timer.hpp"
#include "device_backend.hpp"
#include "engine.hpp"
#include "sixfold_engine.h"

#include <cstddef>
#include <memory>

struct SixfoldEngine {
    SixfoldEngine(std::unique_ptr<sixfold::engine::DeviceBackend> backend,
                  std::unique_ptr<sixfold::engine::ControlTimer> timer)
        : engine(std::move(backend), std::move(timer)) {}

    sixfold::engine::Engine engine;
};

namespace sixfold::engine {

// NULL only on allocation failure. Without a timer the engine uses dispatch timers on its control queue.
SixfoldEngine* createWithBackend(std::unique_ptr<DeviceBackend> backend, std::unique_ptr<ControlTimer> timer = nullptr);

// Runs every device event queued so far and the control work it queues (events, control, events, control).
void drainEvents(SixfoldEngine* engine);

// Device listener contexts not yet freed.
std::size_t listenerContextCount(SixfoldEngine* engine);

// The callback the engine registers for output IOProcs (input IOProcs use a different one).
IOProcCallback outputCycleCallback();

// Called inside every output cycle while it holds the route pointers; the hook may block.
void setOutputCycleHook(SixfoldEngine* engine, void (*hook)(void*), void* ctx);

}
