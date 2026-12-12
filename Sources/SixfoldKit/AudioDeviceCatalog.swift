import CoreAudio
import Foundation

public struct AudioDevice: Equatable, Sendable, Identifiable {
    public let id: AudioObjectID
    public let uid: String
    public let name: String
    public let inputChannels: Int
    public let outputChannels: Int
    public let nominalRate: Double

    public init(id: AudioObjectID, uid: String, name: String, inputChannels: Int, outputChannels: Int, nominalRate: Double) {
        self.id = id
        self.uid = uid
        self.name = name
        self.inputChannels = inputChannels
        self.outputChannels = outputChannels
        self.nominalRate = nominalRate
    }
}

public enum DeviceListFilter {
    /// Drops Sixfold's private tap aggregates (route and probe UIDs) and devices without a UID. Applied before any
    /// listener is attached: a main-queue listener on a tap aggregate breaks the next tap creation (spike).
    public static func excludingOwnAggregates<Item>(_ items: [Item], uid: (Item) -> String?) -> [Item] {
        items.filter { item in
            guard let uid = uid(item) else { return false }
            return !uid.hasPrefix(TapAggregateUID.prefix)
        }
    }
}

@MainActor
public protocol AudioDeviceCatalog: AnyObject {
    var devices: [AudioDevice] { get }
    /// Every access returns a new stream that receives each later device list.
    var changes: AsyncStream<[AudioDevice]> { get }
}

@MainActor
public final class CoreAudioDeviceCatalog: AudioDeviceCatalog {
    public private(set) var devices: [AudioDevice] = []
    private var continuations: [UUID: AsyncStream<[AudioDevice]>.Continuation] = [:]
    private var reloadPending = false
    // Read again in deinit to remove the listeners; written only on the main actor.
    nonisolated(unsafe) private var listener: AudioObjectPropertyListenerBlock?
    nonisolated(unsafe) private var watchedDevices: [AudioObjectID: AudioObjectPropertyListenerBlock] = [:]

    nonisolated private static var devicesAddress: AudioObjectPropertyAddress {
        AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDevices,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
    }

    // A virtual device (Loopback) is often renamed or given channels after it appears in the list.
    nonisolated private static var deviceAddresses: [AudioObjectPropertyAddress] {
        [
            (kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal),
            (kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeInput),
            (kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput),
            (kAudioDevicePropertyStreams, kAudioObjectPropertyScopeGlobal),
            (kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal),
        ].map { AudioObjectPropertyAddress(mSelector: $0.0, mScope: $0.1, mElement: kAudioObjectPropertyElementMain) }
    }

    public init() {
        let block = reloadListener()
        var address = Self.devicesAddress
        let status = AudioObjectAddPropertyListenerBlock(AudioObjectID(kAudioObjectSystemObject), &address, .main, block)
        if status == noErr {
            listener = block
        }
        reload()
    }

    deinit {
        if let listener {
            var address = Self.devicesAddress
            AudioObjectRemovePropertyListenerBlock(AudioObjectID(kAudioObjectSystemObject), &address, .main, listener)
        }
        for (id, block) in watchedDevices {
            Self.unwatch(id, block)
        }
    }

    public var changes: AsyncStream<[AudioDevice]> {
        let (stream, continuation) = AsyncStream.makeStream(of: [AudioDevice].self, bufferingPolicy: .bufferingNewest(1))
        let id = UUID()
        continuations[id] = continuation
        continuation.onTermination = { [weak self] _ in
            Task { @MainActor in
                self?.continuations[id] = nil
            }
        }
        return stream
    }

    private func reloadListener() -> AudioObjectPropertyListenerBlock {
        { [weak self] _, _ in
            MainActor.assumeIsolated {
                self?.scheduleReload()
            }
        }
    }

    /// A burst of property changes (a new device configuring itself) gives one reload.
    private func scheduleReload() {
        guard !reloadPending else { return }
        reloadPending = true
        DispatchQueue.main.async { [weak self] in
            MainActor.assumeIsolated {
                guard let self else { return }
                self.reloadPending = false
                self.reload()
            }
        }
    }

    private func reload() {
        let ids = DeviceListFilter.excludingOwnAggregates(Self.readDeviceIDs()) { Self.stringProperty($0, kAudioDevicePropertyDeviceUID) }
        watch(ids)
        let list = ids.compactMap(Self.readDevice).sorted { $0.name.localizedStandardCompare($1.name) == .orderedAscending }
        guard list != devices else { return }
        devices = list
        for continuation in continuations.values {
            continuation.yield(devices)
        }
    }

    private func watch(_ ids: [AudioObjectID]) {
        let current = Set(ids)
        for (id, block) in watchedDevices where !current.contains(id) {
            Self.unwatch(id, block)
            watchedDevices[id] = nil
        }
        for id in ids where watchedDevices[id] == nil {
            let block = reloadListener()
            for var address in Self.deviceAddresses {
                AudioObjectAddPropertyListenerBlock(id, &address, .main, block)
            }
            watchedDevices[id] = block
        }
    }

    nonisolated private static func unwatch(_ id: AudioObjectID, _ block: @escaping AudioObjectPropertyListenerBlock) {
        for var address in deviceAddresses {
            AudioObjectRemovePropertyListenerBlock(id, &address, .main, block)
        }
    }

    private static func readDeviceIDs() -> [AudioObjectID] {
        var address = devicesAddress
        let system = AudioObjectID(kAudioObjectSystemObject)
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(system, &address, 0, nil, &size) == noErr, size > 0 else { return [] }
        var ids = [AudioObjectID](repeating: 0, count: Int(size) / MemoryLayout<AudioObjectID>.stride)
        guard AudioObjectGetPropertyData(system, &address, 0, nil, &size, &ids) == noErr else { return [] }
        return Array(ids.prefix(Int(size) / MemoryLayout<AudioObjectID>.stride))
    }

    private static func readDevice(_ id: AudioObjectID) -> AudioDevice? {
        guard let uid = stringProperty(id, kAudioDevicePropertyDeviceUID) else { return nil }
        return AudioDevice(
            id: id,
            uid: uid,
            name: stringProperty(id, kAudioObjectPropertyName) ?? uid,
            inputChannels: channelCount(id, scope: kAudioObjectPropertyScopeInput),
            outputChannels: channelCount(id, scope: kAudioObjectPropertyScopeOutput),
            nominalRate: nominalRate(id)
        )
    }

    private static func stringProperty(_ id: AudioObjectID, _ selector: AudioObjectPropertySelector) -> String? {
        var address = AudioObjectPropertyAddress(
            mSelector: selector,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var value: Unmanaged<CFString>?
        var size = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
        guard AudioObjectGetPropertyData(id, &address, 0, nil, &size, &value) == noErr, let value else { return nil }
        return value.takeRetainedValue() as String
    }

    private static func channelCount(_ id: AudioObjectID, scope: AudioObjectPropertyScope) -> Int {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyStreamConfiguration,
            mScope: scope,
            mElement: kAudioObjectPropertyElementMain
        )
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(id, &address, 0, nil, &size) == noErr, size > 0 else { return 0 }
        let raw = UnsafeMutableRawPointer.allocate(byteCount: Int(size), alignment: MemoryLayout<AudioBufferList>.alignment)
        defer { raw.deallocate() }
        guard AudioObjectGetPropertyData(id, &address, 0, nil, &size, raw) == noErr else { return 0 }
        let list = UnsafeMutableAudioBufferListPointer(raw.assumingMemoryBound(to: AudioBufferList.self))
        return list.reduce(0) { $0 + Int($1.mNumberChannels) }
    }

    private static func nominalRate(_ id: AudioObjectID) -> Double {
        var address = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyNominalSampleRate,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var rate: Float64 = 0
        var size = UInt32(MemoryLayout<Float64>.size)
        guard AudioObjectGetPropertyData(id, &address, 0, nil, &size, &rate) == noErr else { return 0 }
        return rate
    }
}
