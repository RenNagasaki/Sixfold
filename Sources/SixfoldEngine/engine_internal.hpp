#pragma once

#include "device_backend.hpp"
#include "engine.hpp"
#include "sixfold_engine.h"

#include <memory>

struct SixfoldEngine {
    explicit SixfoldEngine(std::unique_ptr<sixfold::engine::DeviceBackend> backend) : engine(std::move(backend)) {}

    sixfold::engine::Engine engine;
};

namespace sixfold::engine {

// NULL only on allocation failure.
SixfoldEngine* createWithBackend(std::unique_ptr<DeviceBackend> backend);

// Runs every device event queued so far, including the stop work it queues.
void drainEvents(SixfoldEngine* engine);

}
