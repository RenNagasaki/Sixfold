#pragma once

#include "device_description.hpp"

#include <CoreAudio/CoreAudioTypes.h>
#include <dispatch/dispatch.h>

#include <cstdint>
#include <optional>
#include <string>

namespace sixfold::engine {

struct IOCycle {
    const AudioBufferList* input;
    AudioBufferList* output;
    std::uint32_t frames;
    double nowSec;
    double inputTimeSec;
    double outputTimeSec;
    double rateScalar;
    double inputSampleTime = 0.0;
    double outputSampleTime = 0.0;
    bool inputSampleTimeValid = false;
    bool outputSampleTimeValid = false;
};

using IOProcCallback = void (*)(void* ctx, const IOCycle& cycle);

enum class PropertyKind { Alive, NominalRate, StreamFormat, StreamConfiguration, ProcessorOverload, DeviceList };

using PropertyListener = void (*)(void* ctx, PropertyKind kind);

using IOProcHandle = std::uint64_t;
using ListenerToken = std::uint64_t;

struct BufferFrameSizeRange {
    std::uint32_t min = 0;
    std::uint32_t max = 0;

    bool operator==(const BufferFrameSizeRange&) const = default;
};

class DeviceBackend {
public:
    virtual ~DeviceBackend() = default;

    virtual std::optional<DeviceDescription> describe(DeviceId id) = 0;
    // The device that currently has this UID, if any (a returning device may get a new id).
    virtual std::optional<DeviceId> deviceForUID(const std::string& uid) = 0;
    virtual std::optional<BufferFrameSizeRange> bufferFrameSizeRange(DeviceId id) = 0;

    virtual std::optional<IOProcHandle> createIOProc(DeviceId id, IOProcCallback callback, void* ctx) = 0;
    virtual void destroyIOProc(IOProcHandle handle) = 0;
    virtual bool start(IOProcHandle handle) = 0;
    // Like AudioDeviceStop from a non-IO thread: on return the callback is not running
    // and is not called again until the next start.
    virtual void stop(IOProcHandle handle) = 0;

    virtual std::optional<ListenerToken> addListener(DeviceId id, PropertyKind kind, dispatch_queue_t queue,
                                                     PropertyListener callback, void* ctx) = 0;
    // Fires with PropertyKind::DeviceList when devices appear or disappear; removed with removeListener.
    virtual std::optional<ListenerToken> addDeviceListListener(dispatch_queue_t queue, PropertyListener callback,
                                                               void* ctx) = 0;
    // An event queued before removeListener returned can still run on the queue afterwards;
    // drain the queue before freeing ctx.
    virtual void removeListener(ListenerToken token) = 0;
};

}
