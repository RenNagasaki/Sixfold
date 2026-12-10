#pragma once

#include "channel_map.hpp"
#include "device_backend.hpp"
#include "device_description.hpp"

#include <dispatch/dispatch.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace sixfold::engine::test {

inline std::string uidFor(DeviceId id) {
    return "uid-" + std::to_string(id);
}

// The UID defaults to uidFor(id).
inline DeviceDescription makeDevice(DeviceId id, std::vector<StreamDescription> inputStreams,
                                    std::vector<StreamDescription> outputStreams, double nominalRate = 48000.0,
                                    std::string uid = {}) {
    DeviceDescription device;
    device.id = id;
    device.uid = uid.empty() ? uidFor(id) : std::move(uid);
    device.alive = true;
    device.nominalRate = nominalRate;
    device.inputStreams = std::move(inputStreams);
    device.outputStreams = std::move(outputStreams);
    return device;
}

class FakeBufferList {
public:
    FakeBufferList(const std::vector<StreamDescription>& streams, std::uint32_t frames) {
        const std::uint32_t buffers = bufferCount(streams);
        const std::size_t bytes = offsetof(AudioBufferList, mBuffers) + sizeof(AudioBuffer) * (buffers == 0 ? 1 : buffers);
        list_.reset(static_cast<AudioBufferList*>(std::calloc(1, bytes)));
        list_->mNumberBuffers = buffers;
        std::uint32_t buffer = 0;
        for (const StreamDescription& stream : streams) {
            const std::uint32_t perBuffer = stream.interleaved() ? stream.channelsPerFrame : 1;
            const std::uint32_t count = stream.interleaved() ? 1 : stream.channelsPerFrame;
            for (std::uint32_t i = 0; i < count; ++i, ++buffer) {
                storage_.emplace_back(static_cast<std::size_t>(perBuffer) * frames, 0.0f);
                AudioBuffer& target = list_->mBuffers[buffer];
                target.mNumberChannels = perBuffer;
                target.mDataByteSize = static_cast<std::uint32_t>(storage_.back().size() * sizeof(float));
                target.mData = storage_.back().empty() ? nullptr : storage_.back().data();
            }
        }
    }

    AudioBufferList* get() { return list_.get(); }
    std::vector<float>& buffer(std::uint32_t index) { return storage_[index]; }

    float& sample(const ChannelLocation& location, std::uint32_t frame) {
        return storage_[location.bufferIndex][location.firstSample + static_cast<std::size_t>(frame) * location.stride];
    }

private:
    struct Free {
        void operator()(AudioBufferList* list) const { std::free(list); }
    };
    std::unique_ptr<AudioBufferList, Free> list_;
    std::vector<std::vector<float>> storage_;
};

enum class CallKind {
    Describe,
    BufferFrameSizeRange,
    CreateIOProc,
    DestroyIOProc,
    Start,
    Stop,
    AddListener,
    RemoveListener,
    DeviceForUID
};

struct Call {
    CallKind kind;
    DeviceId device;
    std::uint64_t handle;
    // Label of the dispatch queue the call ran on, empty outside a queue; not part of ==.
    std::string queue = {};

    bool operator==(const Call& other) const {
        return kind == other.kind && device == other.device && handle == other.handle;
    }
};

inline std::string currentQueueLabel() {
    const char* label = dispatch_queue_get_label(DISPATCH_CURRENT_QUEUE_LABEL);
    return label == nullptr ? std::string() : std::string(label);
}

class FakeBackend : public DeviceBackend {
public:
    static constexpr BufferFrameSizeRange kDefaultBufferRange{16, 4096};

    ~FakeBackend() override {
        stopCycleThreads();
        std::lock_guard lock(mutex_);
        for (auto& [token, listener] : listeners_) {
            dispatch_release(listener.queue);
        }
        for (HeldEvent& event : held_) {
            dispatch_release(event.queue);
        }
    }

    // A new id fires a device-list event; replacing an existing id does not.
    void setDevice(const DeviceDescription& device) {
        std::lock_guard lock(mutex_);
        const bool added = devices_.count(device.id) == 0;
        devices_[device.id] = device;
        if (added) {
            fireDeviceListLocked();
        }
    }

    // Fires a device-list event. IOProcs of the device stay until destroyed, as in CoreAudio.
    void removeDevice(DeviceId id) {
        std::lock_guard lock(mutex_);
        if (devices_.erase(id) != 0) {
            fireDeviceListLocked();
        }
    }

    void setInputStreams(DeviceId id, std::vector<StreamDescription> streams) {
        std::lock_guard lock(mutex_);
        devices_.at(id).inputStreams = std::move(streams);
    }

    void setOutputStreams(DeviceId id, std::vector<StreamDescription> streams) {
        std::lock_guard lock(mutex_);
        devices_.at(id).outputStreams = std::move(streams);
    }

    void setAlive(DeviceId id, bool alive) {
        std::lock_guard lock(mutex_);
        devices_.at(id).alive = alive;
    }

    void setNominalRate(DeviceId id, double rate) {
        std::lock_guard lock(mutex_);
        devices_.at(id).nominalRate = rate;
    }

    void setBufferFrameSizeRange(DeviceId id, BufferFrameSizeRange range) {
        std::lock_guard lock(mutex_);
        ranges_[id] = range;
    }

    void failCreateIOProc(DeviceId id) {
        std::lock_guard lock(mutex_);
        failCreate_.insert(id);
    }

    void failStart(DeviceId id) {
        std::lock_guard lock(mutex_);
        failStart_.insert(id);
    }

    void clearFailStart(DeviceId id) {
        std::lock_guard lock(mutex_);
        failStart_.erase(id);
    }

    void failAddListener(DeviceId id) {
        std::lock_guard lock(mutex_);
        failAddListener_.insert(id);
    }

    std::optional<DeviceDescription> describe(DeviceId id) override {
        std::lock_guard lock(mutex_);
        record(CallKind::Describe, id, 0);
        auto it = devices_.find(id);
        if (it == devices_.end()) {
            return std::nullopt;
        }
        return it->second;
    }

    std::optional<DeviceId> deviceForUID(const std::string& uid) override {
        std::lock_guard lock(mutex_);
        record(CallKind::DeviceForUID, 0, 0);
        for (const auto& [id, device] : devices_) {
            if (device.uid == uid) {
                return id;
            }
        }
        return std::nullopt;
    }

    std::optional<BufferFrameSizeRange> bufferFrameSizeRange(DeviceId id) override {
        std::lock_guard lock(mutex_);
        record(CallKind::BufferFrameSizeRange, id, 0);
        if (devices_.count(id) == 0) {
            return std::nullopt;
        }
        auto it = ranges_.find(id);
        return it == ranges_.end() ? kDefaultBufferRange : it->second;
    }

    std::optional<IOProcHandle> createIOProc(DeviceId id, IOProcCallback callback, void* ctx) override {
        std::lock_guard lock(mutex_);
        record(CallKind::CreateIOProc, id, 0);
        if (devices_.count(id) == 0 || failCreate_.count(id) != 0 || callback == nullptr) {
            return std::nullopt;
        }
        const IOProcHandle handle = nextHandle_++;
        auto proc = std::make_shared<Proc>();
        proc->device = id;
        proc->callback = callback;
        proc->ctx = ctx;
        procs_[handle] = std::move(proc);
        calls_.back().handle = handle;
        return handle;
    }

    void destroyIOProc(IOProcHandle handle) override {
        std::shared_ptr<Proc> proc = takeProc(handle, CallKind::DestroyIOProc, true);
        if (proc) {
            std::lock_guard cycle(proc->cycleMutex);
            proc->running = false;
        }
    }

    bool start(IOProcHandle handle) override {
        std::shared_ptr<Proc> proc = takeProc(handle, CallKind::Start, false);
        if (!proc) {
            return false;
        }
        {
            std::lock_guard lock(mutex_);
            auto device = devices_.find(proc->device);
            if (device == devices_.end() || !device->second.alive || failStart_.count(proc->device) != 0) {
                return false;
            }
        }
        std::lock_guard cycle(proc->cycleMutex);
        proc->running = true;
        return true;
    }

    void stop(IOProcHandle handle) override {
        std::shared_ptr<Proc> proc = takeProc(handle, CallKind::Stop, false);
        if (proc) {
            std::lock_guard cycle(proc->cycleMutex);
            proc->running = false;
        }
    }

    std::optional<ListenerToken> addListener(DeviceId id, PropertyKind kind, dispatch_queue_t queue,
                                             PropertyListener callback, void* ctx) override {
        std::lock_guard lock(mutex_);
        record(CallKind::AddListener, id, 0);
        if (devices_.count(id) == 0 || failAddListener_.count(id) != 0 || queue == nullptr || callback == nullptr ||
            kind == PropertyKind::DeviceList) {
            return std::nullopt;
        }
        const ListenerToken token = nextToken_++;
        dispatch_retain(queue);
        listeners_[token] = Listener{id, kind, queue, callback, ctx};
        calls_.back().handle = token;
        return token;
    }

    std::optional<ListenerToken> addDeviceListListener(dispatch_queue_t queue, PropertyListener callback,
                                                       void* ctx) override {
        std::lock_guard lock(mutex_);
        record(CallKind::AddListener, 0, 0);
        if (queue == nullptr || callback == nullptr) {
            return std::nullopt;
        }
        const ListenerToken token = nextToken_++;
        dispatch_retain(queue);
        listeners_[token] = Listener{0, PropertyKind::DeviceList, queue, callback, ctx};
        calls_.back().handle = token;
        return token;
    }

    void removeListener(ListenerToken token) override {
        std::function<void(ListenerToken)> hook;
        {
            std::lock_guard lock(mutex_);
            auto it = listeners_.find(token);
            record(CallKind::RemoveListener, it == listeners_.end() ? 0 : it->second.device, token);
            hook = beforeRemoveListener_;
        }
        if (hook) {
            hook(token);
        }
        std::lock_guard lock(mutex_);
        auto it = listeners_.find(token);
        if (it != listeners_.end()) {
            dispatch_release(it->second.queue);
            listeners_.erase(it);
        }
    }

    // Runs inside removeListener while the listener is still registered, e.g. to queue
    // an event that is then delivered after removeListener returned.
    void setBeforeRemoveListener(std::function<void(ListenerToken)> hook) {
        std::lock_guard lock(mutex_);
        beforeRemoveListener_ = std::move(hook);
    }

    std::size_t fire(DeviceId id, PropertyKind kind) {
        std::lock_guard lock(mutex_);
        std::size_t queued = 0;
        for (auto& [token, listener] : listeners_) {
            if (listener.device == id && listener.kind == kind && kind != PropertyKind::DeviceList) {
                queueLocked(listener);
                ++queued;
            }
        }
        return queued;
    }

    bool fireListener(ListenerToken token) {
        std::lock_guard lock(mutex_);
        auto it = listeners_.find(token);
        if (it == listeners_.end()) {
            return false;
        }
        queueLocked(it->second);
        return true;
    }

    void holdEvents(bool hold) {
        std::lock_guard lock(mutex_);
        holdEvents_ = hold;
    }

    // Held events reach their callback even after removeListener; the caller keeps ctx alive.
    std::size_t releaseHeldEvents() {
        std::vector<HeldEvent> events;
        {
            std::lock_guard lock(mutex_);
            events.swap(held_);
        }
        for (HeldEvent& event : events) {
            dispatch(event.queue, event.callback, event.ctx, event.kind);
            dispatch_release(event.queue);
        }
        return events.size();
    }

    bool runCycle(IOProcHandle handle, const IOCycle& cycle) {
        std::shared_ptr<Proc> proc;
        {
            std::lock_guard lock(mutex_);
            auto it = procs_.find(handle);
            if (it == procs_.end()) {
                return false;
            }
            proc = it->second;
        }
        std::lock_guard cycleLock(proc->cycleMutex);
        if (!proc->running) {
            return false;
        }
        proc->callback(proc->ctx, cycle);
        return true;
    }

    // next fills the cycle and returns false to end the thread; it runs outside every lock.
    void startCycleThread(IOProcHandle handle, std::function<bool(IOCycle&)> next) {
        std::lock_guard lock(threadsMutex_);
        threads_.emplace_back([this, handle, next = std::move(next)]() mutable {
            while (!stopThreads_.load(std::memory_order_acquire)) {
                IOCycle cycle{};
                if (!next(cycle)) {
                    return;
                }
                runCycle(handle, cycle);
            }
        });
    }

    void stopCycleThreads() {
        std::lock_guard lock(threadsMutex_);
        stopThreads_.store(true, std::memory_order_release);
        joinLocked();
        stopThreads_.store(false, std::memory_order_release);
    }

    void joinCycleThreads() {
        std::lock_guard lock(threadsMutex_);
        joinLocked();
    }

    std::vector<Call> calls() const {
        std::lock_guard lock(mutex_);
        return calls_;
    }

    std::size_t callCount(CallKind kind) const {
        std::lock_guard lock(mutex_);
        std::size_t count = 0;
        for (const Call& call : calls_) {
            count += call.kind == kind ? 1 : 0;
        }
        return count;
    }

    std::size_t fireDeviceList() {
        std::lock_guard lock(mutex_);
        return fireDeviceListLocked();
    }

    // The IOProcs of a device whose callback is (or, with matching = false, is not) the given one.
    std::vector<IOProcHandle> ioProcs(DeviceId id, IOProcCallback callback, bool matching = true) const {
        std::lock_guard lock(mutex_);
        std::vector<IOProcHandle> handles;
        for (const auto& [handle, proc] : procs_) {
            if (proc->device == id && (proc->callback == callback) == matching) {
                handles.push_back(handle);
            }
        }
        return handles;
    }

    std::vector<IOProcHandle> ioProcs(DeviceId id) const {
        std::lock_guard lock(mutex_);
        std::vector<IOProcHandle> handles;
        for (const auto& [handle, proc] : procs_) {
            if (proc->device == id) {
                handles.push_back(handle);
            }
        }
        return handles;
    }

    std::size_t ioProcCount() const {
        std::lock_guard lock(mutex_);
        return procs_.size();
    }

    bool isRunning(IOProcHandle handle) const {
        std::shared_ptr<Proc> proc;
        {
            std::lock_guard lock(mutex_);
            auto it = procs_.find(handle);
            if (it == procs_.end()) {
                return false;
            }
            proc = it->second;
        }
        std::lock_guard cycle(proc->cycleMutex);
        return proc->running;
    }

    std::vector<ListenerToken> listeners(DeviceId id) const {
        std::lock_guard lock(mutex_);
        std::vector<ListenerToken> tokens;
        for (const auto& [token, listener] : listeners_) {
            if (listener.device == id) {
                tokens.push_back(token);
            }
        }
        return tokens;
    }

    // Device listeners only; the engine's device-list listener is not counted.
    std::size_t listenerCount() const {
        std::lock_guard lock(mutex_);
        return listenerCountLocked();
    }

    std::size_t deviceListListenerCount() const {
        std::lock_guard lock(mutex_);
        return listeners_.size() - listenerCountLocked();
    }

private:
    struct Proc {
        DeviceId device = 0;
        IOProcCallback callback = nullptr;
        void* ctx = nullptr;
        bool running = false;
        // Recursive so stop or destroy from inside the callback behaves like CoreAudio instead of deadlocking.
        std::recursive_mutex cycleMutex;
    };

    struct Listener {
        DeviceId device;
        PropertyKind kind;
        dispatch_queue_t queue;
        PropertyListener callback;
        void* ctx;
    };

    struct HeldEvent {
        dispatch_queue_t queue;
        PropertyListener callback;
        void* ctx;
        PropertyKind kind;
    };

    struct Delivery {
        PropertyListener callback;
        void* ctx;
        PropertyKind kind;
    };

    static void deliver(void* raw) {
        std::unique_ptr<Delivery> delivery(static_cast<Delivery*>(raw));
        delivery->callback(delivery->ctx, delivery->kind);
    }

    static void dispatch(dispatch_queue_t queue, PropertyListener callback, void* ctx, PropertyKind kind) {
        dispatch_async_f(queue, new Delivery{callback, ctx, kind}, &FakeBackend::deliver);
    }

    void queueLocked(const Listener& listener) {
        if (holdEvents_) {
            dispatch_retain(listener.queue);
            held_.push_back({listener.queue, listener.callback, listener.ctx, listener.kind});
        } else {
            dispatch(listener.queue, listener.callback, listener.ctx, listener.kind);
        }
    }

    std::size_t listenerCountLocked() const {
        std::size_t count = 0;
        for (const auto& [token, listener] : listeners_) {
            count += listener.kind == PropertyKind::DeviceList ? 0 : 1;
        }
        return count;
    }

    std::size_t fireDeviceListLocked() {
        std::size_t queued = 0;
        for (auto& [token, listener] : listeners_) {
            if (listener.kind == PropertyKind::DeviceList) {
                queueLocked(listener);
                ++queued;
            }
        }
        return queued;
    }

    void record(CallKind kind, DeviceId device, std::uint64_t handle) {
        calls_.push_back({kind, device, handle, currentQueueLabel()});
    }

    void joinLocked() {
        for (std::thread& thread : threads_) {
            thread.join();
        }
        threads_.clear();
    }

    std::shared_ptr<Proc> takeProc(IOProcHandle handle, CallKind kind, bool erase) {
        std::lock_guard lock(mutex_);
        auto it = procs_.find(handle);
        record(kind, it == procs_.end() ? 0 : it->second->device, handle);
        if (it == procs_.end()) {
            return nullptr;
        }
        std::shared_ptr<Proc> proc = it->second;
        if (erase) {
            procs_.erase(it);
        }
        return proc;
    }

    mutable std::mutex mutex_;
    std::map<DeviceId, DeviceDescription> devices_;
    std::map<DeviceId, BufferFrameSizeRange> ranges_;
    std::set<DeviceId> failCreate_;
    std::set<DeviceId> failStart_;
    std::set<DeviceId> failAddListener_;
    std::map<IOProcHandle, std::shared_ptr<Proc>> procs_;
    std::map<ListenerToken, Listener> listeners_;
    std::vector<HeldEvent> held_;
    std::vector<Call> calls_;
    std::function<void(ListenerToken)> beforeRemoveListener_;
    bool holdEvents_ = false;
    IOProcHandle nextHandle_ = 1;
    ListenerToken nextToken_ = 1;

    std::mutex threadsMutex_;
    std::vector<std::thread> threads_;
    std::atomic<bool> stopThreads_{false};
};

}
