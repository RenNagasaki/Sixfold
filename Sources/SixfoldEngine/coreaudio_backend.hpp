#pragma once

#include "device_backend.hpp"
#include "io_proc_slot.hpp"

#include <CoreAudio/CoreAudio.h>

#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace sixfold::engine {

// DeviceBackend on the CoreAudio HAL. IOProcs run on the HAL realtime thread; listener blocks run
// on the queue the caller passes.
class CoreAudioBackend final : public DeviceBackend {
public:
    CoreAudioBackend() = default;
    ~CoreAudioBackend() override;
    CoreAudioBackend(const CoreAudioBackend&) = delete;
    CoreAudioBackend& operator=(const CoreAudioBackend&) = delete;

    std::optional<DeviceDescription> describe(DeviceId id) override;
    std::optional<DeviceId> deviceForUID(const std::string& uid) override;
    std::optional<BufferFrameSizeRange> bufferFrameSizeRange(DeviceId id) override;

    std::optional<IOProcHandle> createIOProc(DeviceId id, IOProcCallback callback, void* ctx) override;
    void destroyIOProc(IOProcHandle handle) override;
    bool start(IOProcHandle handle) override;
    void stop(IOProcHandle handle) override;

    std::optional<ListenerToken> addListener(DeviceId id, PropertyKind kind, dispatch_queue_t queue,
                                             PropertyListener callback, void* ctx) override;
    std::optional<ListenerToken> addDeviceListListener(dispatch_queue_t queue, PropertyListener callback,
                                                       void* ctx) override;
    void removeListener(ListenerToken token) override;

private:
    struct Proc {
        Proc(AudioObjectID device, IOProcCallback callback, void* ctx) : device(device), slot(callback, ctx) {}
        AudioObjectID device = kAudioObjectUnknown;
        AudioDeviceIOProcID id = nullptr;
        IOProcSlot slot;
    };

    struct Registration {
        AudioObjectID object;
        AudioObjectPropertyAddress address;
    };

    struct Listener {
        dispatch_queue_t queue = nullptr;
        AudioObjectPropertyListenerBlock block = nullptr;
        std::vector<Registration> registrations;
    };

    static OSStatus ioProc(AudioObjectID device, const AudioTimeStamp* now, const AudioBufferList* input,
                           const AudioTimeStamp* inputTime, AudioBufferList* output,
                           const AudioTimeStamp* outputTime, void* client);

    static std::vector<Registration> registrationsFor(DeviceId id, PropertyKind kind);
    static void unregister(Listener& listener, std::size_t count);
    std::optional<ListenerToken> add(std::vector<Registration> registrations, PropertyKind kind,
                                     dispatch_queue_t queue, PropertyListener callback, void* ctx);

    std::mutex mutex_;
    std::map<IOProcHandle, std::unique_ptr<Proc>> procs_;
    std::vector<std::unique_ptr<Proc>> retired_;
    std::map<ListenerToken, Listener> listeners_;
    IOProcHandle nextHandle_ = 1;
    ListenerToken nextToken_ = 1;
};

}
