#include "doctest/doctest.h"

#include "fake_backend.hpp"
#include "manual_timer.hpp"

#include <dispatch/dispatch.h>

#include <atomic>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using sixfold::engine::BufferFrameSizeRange;
using sixfold::engine::DeviceId;
using sixfold::engine::float32Stream;
using sixfold::engine::IOCycle;
using sixfold::engine::IOProcHandle;
using sixfold::engine::ListenerToken;
using sixfold::engine::PropertyKind;
using sixfold::engine::test::Call;
using sixfold::engine::test::CallKind;
using sixfold::engine::test::FakeBackend;
using sixfold::engine::test::makeDevice;
using sixfold::engine::test::ManualControlTimer;

namespace {

struct CycleLog {
    std::atomic<int> count{0};
    std::atomic<double> lastNow{0.0};
    std::atomic<std::uint32_t> lastFrames{0};
};

void recordCycle(void* ctx, const IOCycle& cycle) {
    auto* log = static_cast<CycleLog*>(ctx);
    log->lastNow.store(cycle.nowSec);
    log->lastFrames.store(cycle.frames);
    log->count.fetch_add(1);
}

struct EventLog {
    std::vector<PropertyKind> kinds;
};

void recordEvent(void* ctx, PropertyKind kind) {
    static_cast<EventLog*>(ctx)->kinds.push_back(kind);
}

void drain(dispatch_queue_t queue) {
    dispatch_sync_f(queue, nullptr, [](void*) {});
}

struct Queue {
    dispatch_queue_t queue = dispatch_queue_create("sixfold.test.listeners", DISPATCH_QUEUE_SERIAL);
    ~Queue() { dispatch_release(queue); }
};

}

TEST_CASE("fake describes registered devices and records the calls") {
    FakeBackend backend;
    backend.setDevice(makeDevice(7, {float32Stream(2, true)}, {}, 44100.0));

    auto device = backend.describe(7);
    REQUIRE(device.has_value());
    CHECK(device->nominalRate == 44100.0);
    CHECK(backend.bufferFrameSizeRange(7) == BufferFrameSizeRange{16, 4096});
    backend.setBufferFrameSizeRange(7, {32, 512});
    CHECK(backend.bufferFrameSizeRange(7) == BufferFrameSizeRange{32, 512});

    backend.removeDevice(7);
    CHECK_FALSE(backend.describe(7).has_value());
    CHECK_FALSE(backend.bufferFrameSizeRange(7).has_value());
    CHECK(backend.callCount(CallKind::Describe) == 2);
    CHECK(backend.callCount(CallKind::BufferFrameSizeRange) == 3);
}

TEST_CASE("fake IOProc runs cycles only between start and stop") {
    FakeBackend backend;
    backend.setDevice(makeDevice(1, {}, {float32Stream(6, true)}));
    CycleLog log;

    CHECK_FALSE(backend.createIOProc(99, &recordCycle, &log).has_value());
    auto handle = backend.createIOProc(1, &recordCycle, &log);
    REQUIRE(handle.has_value());

    IOCycle cycle{nullptr, nullptr, 256, 12.5, 12.4, 12.6, 1.0};
    CHECK_FALSE(backend.runCycle(*handle, cycle));
    CHECK(backend.start(*handle));
    CHECK(backend.isRunning(*handle));
    CHECK(backend.runCycle(*handle, cycle));
    CHECK(log.count.load() == 1);
    CHECK(log.lastNow.load() == 12.5);
    CHECK(log.lastFrames.load() == 256);

    backend.stop(*handle);
    CHECK_FALSE(backend.runCycle(*handle, cycle));
    backend.destroyIOProc(*handle);
    CHECK(backend.ioProcCount() == 0);
    CHECK(log.count.load() == 1);

    const std::vector<Call> calls = backend.calls();
    REQUIRE(calls.size() == 5);
    CHECK(calls[1] == Call{CallKind::CreateIOProc, 1, *handle});
    CHECK(calls[2] == Call{CallKind::Start, 1, *handle});
    CHECK(calls[3] == Call{CallKind::Stop, 1, *handle});
    CHECK(calls[4] == Call{CallKind::DestroyIOProc, 1, *handle});
}

TEST_CASE("fake start fails for a dead device or an injected failure") {
    FakeBackend backend;
    backend.setDevice(makeDevice(1, {}, {float32Stream(2, true)}));
    backend.setDevice(makeDevice(2, {}, {float32Stream(2, true)}));
    CycleLog log;
    auto first = backend.createIOProc(1, &recordCycle, &log);
    auto second = backend.createIOProc(2, &recordCycle, &log);
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());

    backend.setAlive(1, false);
    backend.failStart(2);
    CHECK_FALSE(backend.start(*first));
    CHECK_FALSE(backend.start(*second));
    backend.failCreateIOProc(2);
    CHECK_FALSE(backend.createIOProc(2, &recordCycle, &log).has_value());
}

TEST_CASE("fake stop waits for a running cycle thread and no cycle runs afterwards") {
    FakeBackend backend;
    backend.setDevice(makeDevice(1, {float32Stream(2, true)}, {}));
    CycleLog log;
    auto handle = backend.createIOProc(1, &recordCycle, &log);
    REQUIRE(handle.has_value());
    REQUIRE(backend.start(*handle));

    std::atomic<int> produced{0};
    backend.startCycleThread(*handle, [&](IOCycle& cycle) {
        const int n = produced.fetch_add(1);
        cycle.frames = 64;
        cycle.nowSec = n * 0.001;
        std::this_thread::yield();
        return true;
    });
    while (log.count.load() < 50) {
        std::this_thread::yield();
    }
    backend.stop(*handle);
    const int countAtStop = log.count.load();
    const int producedAtStop = produced.load();
    while (produced.load() < producedAtStop + 50) {
        std::this_thread::yield();
    }
    backend.stopCycleThreads();

    CHECK(log.count.load() == countAtStop);
    CHECK(log.lastFrames.load() == 64);
}

TEST_CASE("fake cycle thread ends when the producer returns false") {
    FakeBackend backend;
    backend.setDevice(makeDevice(1, {float32Stream(2, true)}, {}));
    CycleLog log;
    auto handle = backend.createIOProc(1, &recordCycle, &log);
    REQUIRE(handle.has_value());
    REQUIRE(backend.start(*handle));

    int n = 0;
    backend.startCycleThread(*handle, [&](IOCycle& cycle) {
        if (n == 100) {
            return false;
        }
        cycle.frames = 32;
        cycle.nowSec = ++n * 0.01;
        return true;
    });
    backend.joinCycleThreads();

    CHECK(log.count.load() == 100);
    CHECK(log.lastNow.load() == doctest::Approx(1.0).epsilon(1e-12));
}

TEST_CASE("fake listeners get events of their device and kind on the given queue") {
    Queue q;
    FakeBackend backend;
    backend.setDevice(makeDevice(1, {float32Stream(2, true)}, {}));
    backend.setDevice(makeDevice(2, {}, {float32Stream(2, true)}));
    EventLog log;

    auto alive = backend.addListener(1, PropertyKind::Alive, q.queue, &recordEvent, &log);
    auto rate = backend.addListener(1, PropertyKind::NominalRate, q.queue, &recordEvent, &log);
    REQUIRE(alive.has_value());
    REQUIRE(rate.has_value());
    CHECK_FALSE(backend.addListener(3, PropertyKind::Alive, q.queue, &recordEvent, &log).has_value());

    CHECK(backend.fire(1, PropertyKind::Alive) == 1);
    CHECK(backend.fire(2, PropertyKind::Alive) == 0);
    CHECK(backend.fire(1, PropertyKind::NominalRate) == 1);
    drain(q.queue);
    CHECK(log.kinds == std::vector<PropertyKind>{PropertyKind::Alive, PropertyKind::NominalRate});

    backend.removeListener(*alive);
    CHECK(backend.fire(1, PropertyKind::Alive) == 0);
    CHECK(backend.listenerCount() == 1);
    backend.removeListener(*rate);
    CHECK(backend.listenerCount() == 0);
}

TEST_CASE("fake delivers an event queued during removeListener after it returned") {
    Queue q;
    FakeBackend backend;
    backend.setDevice(makeDevice(1, {float32Stream(2, true)}, {}));
    EventLog log;
    auto token = backend.addListener(1, PropertyKind::Alive, q.queue, &recordEvent, &log);
    REQUIRE(token.has_value());

    dispatch_suspend(q.queue);
    backend.setBeforeRemoveListener([&](ListenerToken removed) { CHECK(backend.fireListener(removed)); });
    backend.removeListener(*token);
    CHECK(backend.listenerCount() == 0);
    CHECK(log.kinds.empty());
    dispatch_resume(q.queue);
    drain(q.queue);

    CHECK(log.kinds == std::vector<PropertyKind>{PropertyKind::Alive});
}

TEST_CASE("fake held events are delivered on release even after removeListener") {
    Queue q;
    FakeBackend backend;
    backend.setDevice(makeDevice(1, {float32Stream(2, true)}, {}));
    EventLog log;
    auto token = backend.addListener(1, PropertyKind::StreamFormat, q.queue, &recordEvent, &log);
    REQUIRE(token.has_value());

    backend.holdEvents(true);
    CHECK(backend.fire(1, PropertyKind::StreamFormat) == 1);
    drain(q.queue);
    CHECK(log.kinds.empty());

    backend.removeListener(*token);
    CHECK(backend.releaseHeldEvents() == 1);
    drain(q.queue);
    CHECK(log.kinds == std::vector<PropertyKind>{PropertyKind::StreamFormat});
}

TEST_CASE("fake resolves UIDs, also after the UID returns under a new id") {
    FakeBackend backend;
    backend.setDevice(makeDevice(1, {float32Stream(2, true)}, {}, 48000.0, "usb"));
    backend.setDevice(makeDevice(2, {}, {float32Stream(2, true)}));
    CHECK(backend.deviceForUID("usb") == std::optional<DeviceId>(1));
    CHECK(backend.deviceForUID("uid-2") == std::optional<DeviceId>(2));
    CHECK_FALSE(backend.deviceForUID("absent").has_value());
    CHECK(backend.describe(1)->uid == "usb");

    backend.removeDevice(1);
    CHECK_FALSE(backend.deviceForUID("usb").has_value());
    backend.setDevice(makeDevice(9, {float32Stream(2, true)}, {}, 48000.0, "usb"));
    CHECK(backend.deviceForUID("usb") == std::optional<DeviceId>(9));
}

TEST_CASE("fake fires a device-list event when a device is added or removed, not when it is replaced") {
    Queue q;
    FakeBackend backend;
    EventLog log;
    auto token = backend.addDeviceListListener(q.queue, &recordEvent, &log);
    REQUIRE(token.has_value());
    CHECK(backend.listenerCount() == 0);
    CHECK(backend.deviceListListenerCount() == 1);

    backend.setDevice(makeDevice(1, {float32Stream(2, true)}, {}));
    backend.setDevice(makeDevice(1, {float32Stream(4, true)}, {}));
    backend.removeDevice(1);
    backend.removeDevice(1);
    CHECK(backend.fire(0, PropertyKind::DeviceList) == 0);
    drain(q.queue);
    CHECK(log.kinds == std::vector<PropertyKind>{PropertyKind::DeviceList, PropertyKind::DeviceList});

    backend.removeListener(*token);
    CHECK(backend.deviceListListenerCount() == 0);
}

namespace {

void silentCycle(void*, const IOCycle&) {}

}

TEST_CASE("fake records the dispatch queue each call ran on and filters IOProcs by callback") {
    Queue q;
    FakeBackend backend;
    backend.setDevice(makeDevice(1, {float32Stream(2, true)}, {float32Stream(2, true)}));
    CycleLog log;
    auto first = backend.createIOProc(1, &recordCycle, &log);
    struct Job {
        FakeBackend* backend;
        CycleLog* log;
        std::optional<IOProcHandle> handle;
    } job{&backend, &log, std::nullopt};
    dispatch_sync_f(q.queue, &job, [](void* raw) {
        Job& j = *static_cast<Job*>(raw);
        j.handle = j.backend->createIOProc(1, &silentCycle, j.log);
    });
    REQUIRE(first.has_value());
    REQUIRE(job.handle.has_value());

    const std::vector<Call> calls = backend.calls();
    REQUIRE(calls.size() == 2);
    CHECK(calls[0].queue != "sixfold.test.listeners");
    CHECK(calls[1].queue == "sixfold.test.listeners");
    CHECK(backend.ioProcs(1, &recordCycle) == std::vector<IOProcHandle>{*first});
    CHECK(backend.ioProcs(1, &recordCycle, false) == std::vector<IOProcHandle>{*job.handle});
}

TEST_CASE("manual control timer runs due callbacks in time order on the queue, cancelled ones never") {
    Queue q;
    ManualControlTimer timer;
    timer.attach(q.queue);
    struct Job {
        ManualControlTimer* timer;
        std::vector<int> order;
        std::vector<std::string> queues;
    } job{&timer, {}, {}};
    dispatch_sync_f(q.queue, &job, [](void* raw) {
        Job& j = *static_cast<Job*>(raw);
        j.timer->schedule(2.0, [&j] {
            j.order.push_back(2);
            j.queues.push_back(sixfold::engine::test::currentQueueLabel());
        });
        j.timer->schedule(0.2, [&j] {
            j.order.push_back(1);
            j.timer->schedule(0.2, [&j] { j.order.push_back(3); });
        });
        const auto cancelled = j.timer->schedule(0.1, [&j] { j.order.push_back(99); });
        j.timer->cancel(cancelled);
    });
    timer.advance(0.19);
    CHECK(job.order.empty());
    timer.advance(0.01);
    CHECK(job.order == std::vector<int>{1});
    timer.advance(0.2);
    CHECK(job.order == std::vector<int>{1, 3});
    timer.advance(1.6);
    CHECK(job.order == std::vector<int>{1, 3, 2});
    CHECK(job.queues == std::vector<std::string>{"sixfold.test.listeners"});
    CHECK(timer.pending() == 0);
}
