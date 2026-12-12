#include "coreaudio_backend.hpp"

#include <Block.h>
#include <CoreAudio/HostTime.h>

#include <CoreFoundation/CoreFoundation.h>
#include <os/log.h>

#include <cmath>
#include <string>

namespace sixfold::engine {

namespace {

constexpr AudioObjectPropertyAddress address(AudioObjectPropertySelector selector,
                                             AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    return AudioObjectPropertyAddress{selector, scope, kAudioObjectPropertyElementMain};
}

template <typename T>
bool readProperty(AudioObjectID object, const AudioObjectPropertyAddress& where, T& value) {
    UInt32 size = sizeof(T);
    return AudioObjectGetPropertyData(object, &where, 0, nullptr, &size, &value) == noErr && size == sizeof(T);
}

std::vector<AudioObjectID> streamIds(AudioObjectID device, AudioObjectPropertyScope scope) {
    const AudioObjectPropertyAddress where = address(kAudioDevicePropertyStreams, scope);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &where, 0, nullptr, &size) != noErr) {
        return {};
    }
    std::vector<AudioObjectID> ids(size / sizeof(AudioObjectID));
    if (ids.empty() || AudioObjectGetPropertyData(device, &where, 0, nullptr, &size, ids.data()) != noErr) {
        return {};
    }
    ids.resize(size / sizeof(AudioObjectID));
    return ids;
}

std::optional<std::vector<StreamDescription>> streams(AudioObjectID device, AudioObjectPropertyScope scope) {
    std::vector<StreamDescription> result;
    for (AudioObjectID stream : streamIds(device, scope)) {
        AudioStreamBasicDescription format{};
        if (!readProperty(stream, address(kAudioStreamPropertyVirtualFormat), format)) {
            return std::nullopt;
        }
        StreamDescription description;
        description.formatId = format.mFormatID;
        description.formatFlags = format.mFormatFlags;
        description.bitsPerChannel = format.mBitsPerChannel;
        description.channelsPerFrame = format.mChannelsPerFrame;
        result.push_back(description);
    }
    return result;
}

std::optional<std::string> deviceUID(AudioObjectID device) {
    CFStringRef uid = nullptr;
    const AudioObjectPropertyAddress where = address(kAudioDevicePropertyDeviceUID);
    UInt32 size = sizeof(uid);
    if (AudioObjectGetPropertyData(device, &where, 0, nullptr, &size, &uid) != noErr || uid == nullptr) {
        return std::nullopt;
    }
    const CFIndex length = CFStringGetMaximumSizeForEncoding(CFStringGetLength(uid), kCFStringEncodingUTF8) + 1;
    std::string result(static_cast<std::size_t>(length), '\0');
    const bool converted = CFStringGetCString(uid, result.data(), length, kCFStringEncodingUTF8);
    CFRelease(uid);
    if (!converted) {
        return std::nullopt;
    }
    result.resize(std::char_traits<char>::length(result.c_str()));
    return result;
}

double seconds(const AudioTimeStamp* stamp) {
    if (stamp == nullptr || (stamp->mFlags & kAudioTimeStampHostTimeValid) == 0) {
        return 0.0;
    }
    return static_cast<double>(AudioConvertHostTimeToNanos(stamp->mHostTime)) * 1e-9;
}

std::uint32_t framesIn(const AudioBufferList* list) {
    if (list == nullptr) {
        return 0;
    }
    for (UInt32 i = 0; i < list->mNumberBuffers; ++i) {
        const AudioBuffer& buffer = list->mBuffers[i];
        if (buffer.mNumberChannels > 0) {
            return buffer.mDataByteSize / (buffer.mNumberChannels * static_cast<UInt32>(sizeof(float)));
        }
    }
    return 0;
}

bool sampleTimeValid(const AudioTimeStamp* stamp) {
    return stamp != nullptr && (stamp->mFlags & kAudioTimeStampSampleTimeValid) != 0;
}

bool hasBuffers(const AudioBufferList* list) {
    return list != nullptr && list->mNumberBuffers > 0;
}

}

static os_log_t engineLog() {
    static os_log_t log = os_log_create("dev.sixfold.engine", "backend");
    return log;
}

CoreAudioBackend::~CoreAudioBackend() {
    std::lock_guard lock(mutex_);
    for (auto& [token, listener] : listeners_) {
        unregister(listener, listener.registrations.size());
    }
    for (auto& [handle, proc] : procs_) {
        AudioDeviceStop(proc->device, proc->id);
        AudioDeviceDestroyIOProcID(proc->device, proc->id);
    }
}

std::optional<DeviceDescription> CoreAudioBackend::describe(DeviceId id) {
    UInt32 alive = 0;
    Float64 rate = 0.0;
    if (!readProperty(id, address(kAudioDevicePropertyDeviceIsAlive), alive) ||
        !readProperty(id, address(kAudioDevicePropertyNominalSampleRate), rate)) {
        return std::nullopt;
    }
    std::optional<std::string> uid = deviceUID(id);
    if (!uid) {
        return std::nullopt;
    }
    auto inputs = streams(id, kAudioObjectPropertyScopeInput);
    auto outputs = streams(id, kAudioObjectPropertyScopeOutput);
    if (!inputs || !outputs) {
        return std::nullopt;
    }
    DeviceDescription device;
    device.id = id;
    device.uid = std::move(*uid);
    device.alive = alive != 0;
    device.nominalRate = rate;
    device.inputStreams = std::move(*inputs);
    device.outputStreams = std::move(*outputs);
    return device;
}

std::optional<DeviceId> CoreAudioBackend::deviceForUID(const std::string& uid) {
    CFStringRef string = CFStringCreateWithCString(kCFAllocatorDefault, uid.c_str(), kCFStringEncodingUTF8);
    if (string == nullptr) {
        return std::nullopt;
    }
    const AudioObjectPropertyAddress where = address(kAudioHardwarePropertyTranslateUIDToDevice);
    AudioObjectID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    const OSStatus status =
        AudioObjectGetPropertyData(kAudioObjectSystemObject, &where, sizeof(string), &string, &size, &device);
    CFRelease(string);
    if (status != noErr || device == kAudioObjectUnknown) {
        return std::nullopt;
    }
    return device;
}

std::optional<BufferFrameSizeRange> CoreAudioBackend::bufferFrameSizeRange(DeviceId id) {
    AudioValueRange range{};
    if (!readProperty(id, address(kAudioDevicePropertyBufferFrameSizeRange), range) || range.mMaximum < 1.0) {
        return std::nullopt;
    }
    return BufferFrameSizeRange{static_cast<std::uint32_t>(std::max(0.0, range.mMinimum)),
                                static_cast<std::uint32_t>(range.mMaximum)};
}

OSStatus CoreAudioBackend::ioProc(AudioObjectID, const AudioTimeStamp* now, const AudioBufferList* input,
                                  const AudioTimeStamp* inputTime, AudioBufferList* output,
                                  const AudioTimeStamp* outputTime, void* client) {
    const Proc& proc = *static_cast<const Proc*>(client);
    IOCycle cycle{};
    cycle.input = hasBuffers(input) ? input : nullptr;
    cycle.output = hasBuffers(output) ? output : nullptr;
    cycle.frames = cycle.input != nullptr ? framesIn(cycle.input) : framesIn(cycle.output);
    cycle.nowSec = seconds(now);
    cycle.inputTimeSec = seconds(inputTime);
    cycle.outputTimeSec = seconds(outputTime);
    cycle.inputSampleTimeValid = sampleTimeValid(inputTime);
    cycle.inputSampleTime = cycle.inputSampleTimeValid ? inputTime->mSampleTime : 0.0;
    cycle.outputSampleTimeValid = sampleTimeValid(outputTime);
    cycle.outputSampleTime = cycle.outputSampleTimeValid ? outputTime->mSampleTime : 0.0;
    const AudioTimeStamp* stamp = cycle.input != nullptr ? inputTime : outputTime;
    cycle.rateScalar =
        stamp != nullptr && (stamp->mFlags & kAudioTimeStampRateScalarValid) != 0 ? stamp->mRateScalar : 0.0;
    proc.slot.invoke(cycle);
    return noErr;
}

std::optional<IOProcHandle> CoreAudioBackend::createIOProc(DeviceId id, IOProcCallback callback, void* ctx) {
    if (callback == nullptr) {
        return std::nullopt;
    }
    auto proc = std::make_unique<Proc>(id, callback, ctx);
    if (AudioDeviceCreateIOProcID(id, &CoreAudioBackend::ioProc, proc.get(), &proc->id) != noErr ||
        proc->id == nullptr) {
        return std::nullopt;
    }
    std::lock_guard lock(mutex_);
    const IOProcHandle handle = nextHandle_++;
    procs_[handle] = std::move(proc);
    return handle;
}

void CoreAudioBackend::destroyIOProc(IOProcHandle handle) {
    std::unique_ptr<Proc> proc;
    {
        std::lock_guard lock(mutex_);
        auto it = procs_.find(handle);
        if (it == procs_.end()) {
            return;
        }
        proc = std::move(it->second);
        procs_.erase(it);
    }
    proc->slot.retire();
    const OSStatus status = AudioDeviceDestroyIOProcID(proc->device, proc->id);
    if (status != noErr) {
        os_log_error(engineLog(), "AudioDeviceDestroyIOProcID device %u failed: %d", proc->device, status);
    }
    std::lock_guard lock(mutex_);
    retired_.push_back(std::move(proc));
}

bool CoreAudioBackend::start(IOProcHandle handle) {
    std::lock_guard lock(mutex_);
    auto it = procs_.find(handle);
    return it != procs_.end() && AudioDeviceStart(it->second->device, it->second->id) == noErr;
}

void CoreAudioBackend::stop(IOProcHandle handle) {
    std::lock_guard lock(mutex_);
    auto it = procs_.find(handle);
    if (it != procs_.end()) {
        const OSStatus status = AudioDeviceStop(it->second->device, it->second->id);
        if (status != noErr) {
            os_log_error(engineLog(), "AudioDeviceStop device %u failed: %d", it->second->device, status);
        }
    }
}

std::vector<CoreAudioBackend::Registration> CoreAudioBackend::registrationsFor(DeviceId id, PropertyKind kind) {
    switch (kind) {
    case PropertyKind::Alive:
        return {{id, address(kAudioDevicePropertyDeviceIsAlive)}};
    case PropertyKind::NominalRate:
        return {{id, address(kAudioDevicePropertyNominalSampleRate)}};
    case PropertyKind::ProcessorOverload:
        return {{id, address(kAudioDeviceProcessorOverload)}};
    case PropertyKind::StreamConfiguration:
        return {{id, address(kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput)},
                {id, address(kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput)},
                {id, address(kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeInput)},
                {id, address(kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput)}};
    case PropertyKind::DeviceList:
        return {{kAudioObjectSystemObject, address(kAudioHardwarePropertyDevices)}};
    case PropertyKind::StreamFormat: {
        std::vector<Registration> result;
        for (AudioObjectPropertyScope scope : {kAudioObjectPropertyScopeInput, kAudioObjectPropertyScopeOutput}) {
            for (AudioObjectID stream : streamIds(id, scope)) {
                result.push_back({stream, address(kAudioStreamPropertyVirtualFormat)});
            }
        }
        return result;
    }
    }
    return {};
}

void CoreAudioBackend::unregister(Listener& listener, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        const Registration& r = listener.registrations[i];
        AudioObjectRemovePropertyListenerBlock(r.object, &r.address, listener.queue, listener.block);
    }
    Block_release(listener.block);
    dispatch_release(listener.queue);
    listener.block = nullptr;
    listener.queue = nullptr;
}

std::optional<ListenerToken> CoreAudioBackend::addListener(DeviceId id, PropertyKind kind, dispatch_queue_t queue,
                                                           PropertyListener callback, void* ctx) {
    if (kind == PropertyKind::DeviceList) {
        return std::nullopt;
    }
    return add(registrationsFor(id, kind), kind, queue, callback, ctx);
}

std::optional<ListenerToken> CoreAudioBackend::addDeviceListListener(dispatch_queue_t queue, PropertyListener callback,
                                                                     void* ctx) {
    return add(registrationsFor(kAudioObjectSystemObject, PropertyKind::DeviceList), PropertyKind::DeviceList, queue,
               callback, ctx);
}

std::optional<ListenerToken> CoreAudioBackend::add(std::vector<Registration> registrations, PropertyKind kind,
                                                   dispatch_queue_t queue, PropertyListener callback, void* ctx) {
    if (queue == nullptr || callback == nullptr || registrations.empty()) {
        return std::nullopt;
    }
    Listener listener;
    listener.registrations = std::move(registrations);
    listener.queue = queue;
    dispatch_retain(queue);
    listener.block = Block_copy(^(UInt32, const AudioObjectPropertyAddress*) {
      callback(ctx, kind);
    });
    for (std::size_t i = 0; i < listener.registrations.size(); ++i) {
        const Registration& r = listener.registrations[i];
        if (AudioObjectAddPropertyListenerBlock(r.object, &r.address, queue, listener.block) != noErr) {
            unregister(listener, i);
            return std::nullopt;
        }
    }
    std::lock_guard lock(mutex_);
    const ListenerToken token = nextToken_++;
    listeners_[token] = std::move(listener);
    return token;
}

void CoreAudioBackend::removeListener(ListenerToken token) {
    Listener listener;
    {
        std::lock_guard lock(mutex_);
        auto it = listeners_.find(token);
        if (it == listeners_.end()) {
            return;
        }
        listener = std::move(it->second);
        listeners_.erase(it);
    }
    unregister(listener, listener.registrations.size());
}

}
