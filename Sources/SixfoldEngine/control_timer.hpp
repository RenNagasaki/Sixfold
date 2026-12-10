#pragma once

#include <dispatch/dispatch.h>

#include <cstdint>
#include <functional>
#include <memory>

namespace sixfold::engine {

// One-shot timers whose callbacks run on the engine's control queue.
class ControlTimer {
public:
    using TimerId = std::uint64_t;

    virtual ~ControlTimer() = default;

    // Called once by the engine before the first schedule.
    virtual void attach(dispatch_queue_t controlQueue) = 0;
    // Control queue only. The callback runs on the control queue after `seconds` unless cancelled first.
    virtual TimerId schedule(double seconds, std::function<void()> callback) = 0;
    virtual void cancel(TimerId id) = 0;
};

std::unique_ptr<ControlTimer> makeDispatchControlTimer();

}
