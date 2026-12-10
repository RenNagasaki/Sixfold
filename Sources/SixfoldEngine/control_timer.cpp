#include "control_timer.hpp"

#include <map>
#include <new>
#include <utility>

namespace sixfold::engine {

namespace {

class DispatchControlTimer final : public ControlTimer {
public:
    ~DispatchControlTimer() override {
        if (queue_ != nullptr) {
            dispatch_release(queue_);
        }
    }

    void attach(dispatch_queue_t controlQueue) override {
        dispatch_retain(controlQueue);
        queue_ = controlQueue;
    }

    TimerId schedule(double seconds, std::function<void()> callback) override {
        const TimerId id = next_++;
        state_->pending[id] = std::move(callback);
        auto* fire = new Fire{state_, id};
        const auto delay = static_cast<std::int64_t>(seconds * static_cast<double>(NSEC_PER_SEC));
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, delay), queue_, fire, &DispatchControlTimer::run);
        return id;
    }

    void cancel(TimerId id) override { state_->pending.erase(id); }

private:
    // Shared with every pending dispatch_after, which may fire after the timer is gone.
    struct State {
        std::map<TimerId, std::function<void()>> pending;
    };

    struct Fire {
        std::shared_ptr<State> state;
        TimerId id;
    };

    static void run(void* raw) {
        std::unique_ptr<Fire> fire(static_cast<Fire*>(raw));
        auto it = fire->state->pending.find(fire->id);
        if (it == fire->state->pending.end()) {
            return;
        }
        std::function<void()> callback = std::move(it->second);
        fire->state->pending.erase(it);
        callback();
    }

    std::shared_ptr<State> state_ = std::make_shared<State>();
    dispatch_queue_t queue_ = nullptr;
    TimerId next_ = 1;
};

}

std::unique_ptr<ControlTimer> makeDispatchControlTimer() {
    return std::unique_ptr<ControlTimer>(new (std::nothrow) DispatchControlTimer());
}

}
