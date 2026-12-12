#pragma once

#include "device_backend.hpp"

#include <atomic>

namespace sixfold::engine {

// Client block of one HAL IOProc. The HAL may still call an IOProc after it was destroyed (seen with a
// process tap aggregate destroyed under a running IOProc), so a retired slot ignores calls and is never freed.
class IOProcSlot {
public:
    IOProcSlot(IOProcCallback callback, void* ctx) : callback_(callback), ctx_(ctx) {}
    IOProcSlot(const IOProcSlot&) = delete;
    IOProcSlot& operator=(const IOProcSlot&) = delete;

    void invoke(const IOCycle& cycle) const {
        if (active_.load(std::memory_order_acquire)) {
            callback_(ctx_, cycle);
        }
    }

    void retire() { active_.store(false, std::memory_order_release); }

    bool active() const { return active_.load(std::memory_order_acquire); }

private:
    IOProcCallback callback_;
    void* ctx_;
    std::atomic<bool> active_{true};
};

}
