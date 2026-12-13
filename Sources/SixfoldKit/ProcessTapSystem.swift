import AudioToolbox
import CoreAudio
import Foundation
import os

/// What an app route does to the app's own output while its tap runs.
public enum AppOutputBehavior: String, CaseIterable, Codable, Sendable {
    case muteWhileRouted
    case keepPlaying
}

public enum TapError: Error, Equatable, Sendable {
    /// A process of the tap exited before the tap was created (`'!obj'`).
    case processGone
    /// Process taps need macOS 14.4.
    case unavailable
    /// coreaudiod restarted while the build ran; its objects are gone and the retry builds again.
    case serviceRestarted
    case failed(OSStatus)
}

public struct ProcessTap: Hashable, Sendable {
    public let id: AudioObjectID
    public let uid: String

    public init(id: AudioObjectID, uid: String) {
        self.id = id
        self.uid = uid
    }
}

public struct TapAggregate: Hashable, Sendable {
    public let id: AudioObjectID
    public let uid: String

    public init(id: AudioObjectID, uid: String) {
        self.id = id
        self.uid = uid
    }
}

/// HAL boundary for process taps and tap aggregates. Not main-actor: tap and aggregate operations and the capture
/// probe run on one private serial queue, reads and change listeners on another, so a blocked probe never stalls them.
public protocol ProcessTapSystem: Sendable {
    /// A private non-mixdown tap of `processes` on one output stream of a device.
    func createTap(processes: [AudioObjectID], deviceUID: String, stream: Int, mute: AppOutputBehavior) async throws(TapError) -> ProcessTap
    /// Changes the process list and mute behaviour in place; IO and format continue.
    func updateTap(_ tap: ProcessTap, processes: [AudioObjectID], mute: AppOutputBehavior) async throws(TapError)
    func destroyTap(_ tap: ProcessTap) async
    /// A private aggregate around the tap only (no sub-device, drift compensation on).
    func createTapAggregate(uid: String, name: String, tap: ProcessTap) async throws(TapError) -> TapAggregate
    func destroyTapAggregate(_ aggregate: TapAggregate) async
    /// The aggregate that holds `uid`, e.g. one whose timed-out create the server completed later.
    func existingAggregate(uid: String) async -> TapAggregate?
    /// Fires when coreaudiod restarted: every tap and aggregate object is gone.
    func serviceRestarts() async -> AsyncStream<Void>
    /// Runs an IOProc on a probe tap aggregate on the default output (no default output -> `.failed`) and returns
    /// how long `AudioDeviceCreateIOProcID` blocked: the capture prompt blocks it until answered.
    func probeCapture() async throws(TapError) -> Duration
    /// Channel count of the tapped stream (the device's first output stream); nil when the device or stream is absent.
    func outputChannelCount(deviceUID: String) async -> Int?
    /// One label per device output channel from the preferred output layout, tags expanded; empty when unknown.
    func preferredOutputLayout(deviceUID: String) async -> [AudioChannelLabel]
    func defaultOutputDeviceUID() async -> String?
    /// Fires on nominal rate, stream format, stream configuration and preferred layout changes of one device.
    /// The stream finishes at once for an unknown device or a Sixfold tap aggregate.
    func deviceChanges(uid: String) async -> AsyncStream<Void>
}

/// Failed tap HAL calls, removed orphan aggregates and coreaudiod restarts; values are bundle ids, UIDs and statuses.
enum TapLog {
    static let taps = Logger(subsystem: "dev.sixfold.kit", category: "taps")
}

public enum TapAggregateUID {
    public static let prefix = "sixfold.apptap"
    public static let probe = "sixfold.apptap:probe"
}

/// Below macOS 14.4: every operation fails with `.unavailable`.
public struct UnavailableProcessTapSystem: ProcessTapSystem {
    public init() {}

    public func createTap(processes: [AudioObjectID], deviceUID: String, stream: Int, mute: AppOutputBehavior) async throws(TapError) -> ProcessTap {
        throw .unavailable
    }

    public func updateTap(_ tap: ProcessTap, processes: [AudioObjectID], mute: AppOutputBehavior) async throws(TapError) {
        throw .unavailable
    }

    public func destroyTap(_ tap: ProcessTap) async {}

    public func createTapAggregate(uid: String, name: String, tap: ProcessTap) async throws(TapError) -> TapAggregate {
        throw .unavailable
    }

    public func destroyTapAggregate(_ aggregate: TapAggregate) async {}

    public func existingAggregate(uid: String) async -> TapAggregate? { nil }

    public func serviceRestarts() async -> AsyncStream<Void> {
        AsyncStream { $0.finish() }
    }

    public func probeCapture() async throws(TapError) -> Duration {
        throw .unavailable
    }

    public func outputChannelCount(deviceUID: String) async -> Int? { nil }

    public func preferredOutputLayout(deviceUID: String) async -> [AudioChannelLabel] { [] }

    public func defaultOutputDeviceUID() async -> String? { nil }

    public func deviceChanges(uid: String) async -> AsyncStream<Void> {
        AsyncStream { $0.finish() }
    }
}

@available(macOS 14.4, *)
public actor CoreAudioProcessTapSystem: ProcessTapSystem {
    private let operationQueue = DispatchSerialQueue(label: "sixfold.taps.operations")
    private let readQueue = DispatchQueue(label: "sixfold.taps.reads")

    public init() {}

    public nonisolated var unownedExecutor: UnownedSerialExecutor {
        operationQueue.asUnownedSerialExecutor()
    }

    public func createTap(processes: [AudioObjectID], deviceUID: String, stream: Int, mute: AppOutputBehavior) throws(TapError) -> ProcessTap {
        let description = CATapDescription(processes: processes, deviceUID: deviceUID, stream: UInt(max(stream, 0)))
        description.isPrivate = true
        description.muteBehavior = Self.muteBehavior(mute)
        description.name = "Sixfold tap"
        var id = AudioObjectID(kAudioObjectUnknown)
        let status = AudioHardwareCreateProcessTap(description, &id)
        if status == OSStatus(kAudioHardwareBadObjectError) {
            throw .processGone
        }
        guard status == noErr else { throw Self.failure("AudioHardwareCreateProcessTap device=\(deviceUID)", status) }
        // Spike: after a main-queue listener on a tap aggregate the HAL returns noErr with id 0.
        guard id != kAudioObjectUnknown else { throw .failed(OSStatus(kAudioHardwareUnspecifiedError)) }
        return ProcessTap(id: id, uid: description.uuid.uuidString)
    }

    public func updateTap(_ tap: ProcessTap, processes: [AudioObjectID], mute: AppOutputBehavior) throws(TapError) {
        var address = Self.address(kAudioTapPropertyDescription)
        var current: Unmanaged<CATapDescription>?
        var size = UInt32(MemoryLayout<CATapDescription?>.size)
        let readStatus = AudioObjectGetPropertyData(tap.id, &address, 0, nil, &size, &current)
        guard readStatus == noErr else { throw Self.failure("read tap description tap=\(tap.id)", readStatus) }
        guard let current else { throw .failed(OSStatus(kAudioHardwareUnspecifiedError)) }
        let description = current.takeRetainedValue()
        description.processes = processes
        description.muteBehavior = Self.muteBehavior(mute)
        var reference = Unmanaged.passUnretained(description).toOpaque()
        let status = withExtendedLifetime(description) {
            AudioObjectSetPropertyData(tap.id, &address, 0, nil, UInt32(MemoryLayout<UnsafeMutableRawPointer>.size), &reference)
        }
        guard status == noErr else { throw Self.failure("write tap description tap=\(tap.id)", status) }
    }

    public func destroyTap(_ tap: ProcessTap) {
        Self.logFailure("AudioHardwareDestroyProcessTap tap=\(tap.id)", AudioHardwareDestroyProcessTap(tap.id))
    }

    public func createTapAggregate(uid: String, name: String, tap: ProcessTap) throws(TapError) -> TapAggregate {
        try Self.makeAggregate(uid: uid, name: name, tapUID: tap.uid)
    }

    public func destroyTapAggregate(_ aggregate: TapAggregate) {
        Self.logFailure(
            "AudioHardwareDestroyAggregateDevice uid=\(aggregate.uid) id=\(aggregate.id)",
            AudioHardwareDestroyAggregateDevice(aggregate.id)
        )
    }

    public func existingAggregate(uid: String) -> TapAggregate? {
        let id = Self.deviceID(uid: uid)
        return id == kAudioObjectUnknown ? nil : TapAggregate(id: id, uid: uid)
    }

    public nonisolated func serviceRestarts() async -> AsyncStream<Void> {
        let queue = readQueue
        return await onReadQueue {
            let (stream, continuation) = AsyncStream.makeStream(of: Void.self, bufferingPolicy: .bufferingNewest(1))
            var address = Self.address(kAudioHardwarePropertyServiceRestarted)
            let block: AudioObjectPropertyListenerBlock = { _, _ in
                TapLog.taps.notice("coreaudiod restarted")
                continuation.yield()
            }
            AudioObjectAddPropertyListenerBlock(AudioObjectID(kAudioObjectSystemObject), &address, queue, block)
            let registration = ListenerRegistration(block: block)
            continuation.onTermination = { _ in
                queue.async {
                    var address = Self.address(kAudioHardwarePropertyServiceRestarted)
                    AudioObjectRemovePropertyListenerBlock(
                        AudioObjectID(kAudioObjectSystemObject), &address, queue, registration.block
                    )
                }
            }
            return stream
        }
    }

    public func probeCapture() throws(TapError) -> Duration {
        guard let outputUID = Self.readDefaultOutputUID() else {
            throw Self.failure("probe default output read", OSStatus(kAudioHardwareBadDeviceError))
        }
        let tap = try createTap(processes: [], deviceUID: outputUID, stream: 0, mute: .keepPlaying)
        defer { destroyTap(tap) }
        if let orphan = existingAggregate(uid: TapAggregateUID.probe) {
            TapLog.taps.notice("removing orphaned aggregate uid=\(orphan.uid, privacy: .public) id=\(orphan.id, privacy: .public)")
            destroyTapAggregate(orphan)
        }
        let aggregate = try Self.makeAggregate(uid: TapAggregateUID.probe, name: "Sixfold capture probe", tapUID: tap.uid)
        defer { destroyTapAggregate(aggregate) }

        var procID: AudioDeviceIOProcID?
        let clock = ContinuousClock()
        let start = clock.now
        let status = AudioDeviceCreateIOProcIDWithBlock(&procID, aggregate.id, nil) { _, _, _, _, _ in }
        let blocked = clock.now - start
        guard status == noErr, let procID else { throw Self.failure("probe AudioDeviceCreateIOProcID", status) }
        let startStatus = AudioDeviceStart(aggregate.id, procID)
        if startStatus == noErr {
            Self.logFailure("probe AudioDeviceStop", AudioDeviceStop(aggregate.id, procID))
        }
        Self.logFailure("probe AudioDeviceDestroyIOProcID", AudioDeviceDestroyIOProcID(aggregate.id, procID))
        guard startStatus == noErr else { throw Self.failure("probe AudioDeviceStart", startStatus) }
        return blocked
    }

    public nonisolated func outputChannelCount(deviceUID: String) async -> Int? {
        await onReadQueue { Self.readOutputChannelCount(deviceUID: deviceUID) }
    }

    public nonisolated func preferredOutputLayout(deviceUID: String) async -> [AudioChannelLabel] {
        await onReadQueue { Self.readPreferredOutputLayout(deviceUID: deviceUID) }
    }

    public nonisolated func defaultOutputDeviceUID() async -> String? {
        await onReadQueue { Self.readDefaultOutputUID() }
    }

    public nonisolated func deviceChanges(uid: String) async -> AsyncStream<Void> {
        let queue = readQueue
        return await onReadQueue {
            let (stream, continuation) = AsyncStream.makeStream(of: Void.self, bufferingPolicy: .bufferingNewest(1))
            let id = Self.deviceID(uid: uid)
            guard !uid.hasPrefix(TapAggregateUID.prefix), id != kAudioObjectUnknown else {
                continuation.finish()
                return stream
            }
            let block: AudioObjectPropertyListenerBlock = { _, _ in continuation.yield() }
            for var address in Self.changeAddresses {
                AudioObjectAddPropertyListenerBlock(id, &address, queue, block)
            }
            let registration = ListenerRegistration(block: block)
            continuation.onTermination = { _ in
                queue.async {
                    for var address in Self.changeAddresses {
                        AudioObjectRemovePropertyListenerBlock(id, &address, queue, registration.block)
                    }
                }
            }
            return stream
        }
    }

    private nonisolated func onReadQueue<Value: Sendable>(_ work: @escaping @Sendable () -> Value) async -> Value {
        await withCheckedContinuation { continuation in
            readQueue.async {
                continuation.resume(returning: work())
            }
        }
    }

    private static let changeAddresses: [AudioObjectPropertyAddress] = [
        (kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal),
        (kAudioDevicePropertyStreamFormat, kAudioObjectPropertyScopeOutput),
        (kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput),
        (kAudioDevicePropertyPreferredChannelLayout, kAudioObjectPropertyScopeOutput),
    ].map { AudioObjectPropertyAddress(mSelector: $0.0, mScope: $0.1, mElement: kAudioObjectPropertyElementMain) }

    private static func muteBehavior(_ mute: AppOutputBehavior) -> CATapMuteBehavior {
        switch mute {
        case .muteWhileRouted: .mutedWhenTapped
        case .keepPlaying: .unmuted
        }
    }

    private static func makeAggregate(uid: String, name: String, tapUID: String) throws(TapError) -> TapAggregate {
        let description: [String: Any] = [
            kAudioAggregateDeviceUIDKey: uid,
            kAudioAggregateDeviceNameKey: name,
            kAudioAggregateDeviceIsPrivateKey: true,
            kAudioAggregateDeviceIsStackedKey: false,
            kAudioAggregateDeviceTapAutoStartKey: true,
            kAudioAggregateDeviceTapListKey: [[kAudioSubTapUIDKey: tapUID, kAudioSubTapDriftCompensationKey: true]],
        ]
        var id = AudioObjectID(kAudioObjectUnknown)
        let status = AudioHardwareCreateAggregateDevice(description as CFDictionary, &id)
        guard status == noErr else { throw failure("AudioHardwareCreateAggregateDevice uid=\(uid)", status) }
        return TapAggregate(id: id, uid: uid)
    }

    private static func logFailure(_ call: String, _ status: OSStatus) {
        guard status != noErr else { return }
        TapLog.taps.error("\(call, privacy: .public) failed: \(status, privacy: .public)")
    }

    private static func failure(_ call: String, _ status: OSStatus) -> TapError {
        logFailure(call, status)
        return .failed(status)
    }

    private static func address(
        _ selector: AudioObjectPropertySelector,
        scope: AudioObjectPropertyScope = kAudioObjectPropertyScopeGlobal
    ) -> AudioObjectPropertyAddress {
        AudioObjectPropertyAddress(mSelector: selector, mScope: scope, mElement: kAudioObjectPropertyElementMain)
    }

    private static func deviceID(uid: String) -> AudioObjectID {
        var address = address(kAudioHardwarePropertyTranslateUIDToDevice)
        var qualifier = uid as CFString
        var id = AudioObjectID(kAudioObjectUnknown)
        var size = UInt32(MemoryLayout<AudioObjectID>.size)
        let status = withUnsafeMutablePointer(to: &qualifier) { pointer in
            AudioObjectGetPropertyData(
                AudioObjectID(kAudioObjectSystemObject), &address,
                UInt32(MemoryLayout<CFString>.size), pointer, &size, &id
            )
        }
        return status == noErr ? id : AudioObjectID(kAudioObjectUnknown)
    }

    private static func readDefaultOutputUID() -> String? {
        var address = address(kAudioHardwarePropertyDefaultOutputDevice)
        var id = AudioObjectID(kAudioObjectUnknown)
        var size = UInt32(MemoryLayout<AudioObjectID>.size)
        guard AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &address, 0, nil, &size, &id) == noErr,
              id != kAudioObjectUnknown else { return nil }
        var uidAddress = Self.address(kAudioDevicePropertyDeviceUID)
        var value: Unmanaged<CFString>?
        var uidSize = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
        guard AudioObjectGetPropertyData(id, &uidAddress, 0, nil, &uidSize, &value) == noErr, let value else { return nil }
        return value.takeRetainedValue() as String
    }

    private static func readOutputChannelCount(deviceUID: String) -> Int? {
        let id = deviceID(uid: deviceUID)
        guard id != kAudioObjectUnknown else { return nil }
        var address = address(kAudioDevicePropertyStreamConfiguration, scope: kAudioObjectPropertyScopeOutput)
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(id, &address, 0, nil, &size) == noErr, size > 0 else { return nil }
        let raw = UnsafeMutableRawPointer.allocate(byteCount: Int(size), alignment: MemoryLayout<AudioBufferList>.alignment)
        defer { raw.deallocate() }
        guard AudioObjectGetPropertyData(id, &address, 0, nil, &size, raw) == noErr else { return nil }
        let list = UnsafeMutableAudioBufferListPointer(raw.assumingMemoryBound(to: AudioBufferList.self))
        return list.first.map { Int($0.mNumberChannels) }
    }

    private static func readPreferredOutputLayout(deviceUID: String) -> [AudioChannelLabel] {
        let id = deviceID(uid: deviceUID)
        guard id != kAudioObjectUnknown else { return [] }
        var address = address(kAudioDevicePropertyPreferredChannelLayout, scope: kAudioObjectPropertyScopeOutput)
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(id, &address, 0, nil, &size) == noErr,
              size >= UInt32(MemoryLayout<AudioChannelLayout>.size) else { return [] }
        let raw = UnsafeMutableRawPointer.allocate(byteCount: Int(size), alignment: MemoryLayout<AudioChannelLayout>.alignment)
        defer { raw.deallocate() }
        guard AudioObjectGetPropertyData(id, &address, 0, nil, &size, raw) == noErr else { return [] }
        return AppInputMap.labels(of: UnsafeRawPointer(raw))
    }
}

private final class ListenerRegistration: @unchecked Sendable {
    let block: AudioObjectPropertyListenerBlock

    init(block: @escaping AudioObjectPropertyListenerBlock) {
        self.block = block
    }
}
