#pragma once

#include "control_timer.hpp"

#include <dispatch/dispatch.h>

#include <functional>
#include <map>
#include <mutex>
#include <utility>

namespace sixfold::engine::test {

// Simulated time: callbacks run only inside advance, on the engine's control queue.
class ManualControlTimer final : public ControlTimer {
public:
    ~ManualControlTimer() override {
        if (queue_ != nullptr) {
            dispatch_release(queue_);
        }
    }

    void attach(dispatch_queue_t controlQueue) override {
        dispatch_retain(controlQueue);
        queue_ = controlQueue;
    }

    TimerId schedule(double seconds, std::function<void()> callback) override {
        std::lock_guard lock(mutex_);
        const TimerId id = next_++;
        pending_[id] = Entry{now_ + seconds, std::move(callback)};
        return id;
    }

    void cancel(TimerId id) override {
        std::lock_guard lock(mutex_);
        pending_.erase(id);
    }

    // Runs every callback due within the next `seconds` in time order (also ones they schedule) and returns
    // after the last one ran. Never call it from the control queue.
    void advance(double seconds) {
        double target = 0.0;
        {
            std::lock_guard lock(mutex_);
            target = now_ + seconds;
        }
        for (;;) {
            std::function<void()> callback;
            {
                std::lock_guard lock(mutex_);
                auto due = pending_.end();
                for (auto it = pending_.begin(); it != pending_.end(); ++it) {
                    if (it->second.due <= target + 1e-12 && (due == pending_.end() || it->second.due < due->second.due)) {
                        due = it;
                    }
                }
                if (due == pending_.end()) {
                    now_ = target;
                    break;
                }
                now_ = due->second.due;
                callback = std::move(due->second.callback);
                pending_.erase(due);
            }
            dispatch_sync_f(queue_, &callback, [](void* raw) { (*static_cast<std::function<void()>*>(raw))(); });
        }
        dispatch_sync_f(queue_, nullptr, [](void*) {});
    }

    std::size_t pending() const {
        std::lock_guard lock(mutex_);
        return pending_.size();
    }

    double now() const {
        std::lock_guard lock(mutex_);
        return now_;
    }

private:
    struct Entry {
        double due = 0.0;
        std::function<void()> callback;
    };

    mutable std::mutex mutex_;
    std::map<TimerId, Entry> pending_;
    dispatch_queue_t queue_ = nullptr;
    double now_ = 0.0;
    TimerId next_ = 1;
};

}
