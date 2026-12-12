import CoreAudio
import Darwin
import Foundation

/// One audio process object of the HAL. `outputDeviceUIDs` are the devices it uses in the output scope.
public struct AudioProcess: Equatable, Sendable {
    public let objectID: AudioObjectID
    public let pid: pid_t
    public let bundleID: String?
    public let isRunningOutput: Bool
    public let outputDeviceUIDs: [String]

    public init(objectID: AudioObjectID, pid: pid_t, bundleID: String?, isRunningOutput: Bool, outputDeviceUIDs: [String]) {
        self.objectID = objectID
        self.pid = pid
        self.bundleID = bundleID
        self.isRunningOutput = isRunningOutput
        self.outputDeviceUIDs = outputDeviceUIDs
    }
}

public struct AppProcessGroup: Equatable, Sendable {
    public let bundleID: String
    public let processes: [AudioProcess]

    public init(bundleID: String, processes: [AudioProcess]) {
        self.bundleID = bundleID
        self.processes = processes
    }
}

/// An app with its audio processes (helpers included).
public struct AudioApp: Equatable, Sendable, Identifiable {
    public let bundleID: String
    public let name: String
    public let bundleURL: URL?
    public let processObjectIDs: [AudioObjectID]
    public let isRunningOutput: Bool
    /// Sorted UIDs of the output devices the app's processes currently run output on.
    public let outputDeviceUIDs: [String]

    public var id: String { bundleID }

    public init(
        bundleID: String,
        name: String,
        bundleURL: URL?,
        processObjectIDs: [AudioObjectID],
        isRunningOutput: Bool,
        outputDeviceUIDs: [String]
    ) {
        self.bundleID = bundleID
        self.name = name
        self.bundleURL = bundleURL
        self.processObjectIDs = processObjectIDs
        self.isRunningOutput = isRunningOutput
        self.outputDeviceUIDs = outputDeviceUIDs
    }

    /// Output devices count only for processes that run output.
    public init(group: AppProcessGroup, name: String, bundleURL: URL?) {
        let running = group.processes.filter(\.isRunningOutput)
        self.init(
            bundleID: group.bundleID,
            name: name,
            bundleURL: bundleURL,
            processObjectIDs: group.processes.map(\.objectID),
            isRunningOutput: !running.isEmpty,
            outputDeviceUIDs: Set(running.flatMap(\.outputDeviceUIDs)).sorted()
        )
    }

    /// An app that is not running: id and name from the bundle, no processes. Nil without `CFBundleIdentifier`.
    public static func forBundle(url: URL) -> AudioApp? {
        guard let info = NSDictionary(contentsOf: url.appendingPathComponent("Contents/Info.plist")),
              let bundleID = nonEmpty(info["CFBundleIdentifier"] as? String) else { return nil }
        let name = nonEmpty(info["CFBundleDisplayName"] as? String)
            ?? nonEmpty(info["CFBundleName"] as? String)
            ?? url.deletingPathExtension().lastPathComponent
        return AudioApp(bundleID: bundleID, name: name, bundleURL: url, processObjectIDs: [], isRunningOutput: false, outputDeviceUIDs: [])
    }

    private static func nonEmpty(_ text: String?) -> String? {
        guard let text, !text.isEmpty else { return nil }
        return text
    }
}

public enum AppGrouping {
    /// Owner: the responsible PID's app, else an app whose bundle id is a dot-prefix, else its own bundle id; no
    /// bundle id and `ownPID` dropped. Sorted by bundle id, processes keep their input order.
    public static func group(
        processes: [AudioProcess],
        ownPID: pid_t,
        responsible: (pid_t) -> pid_t?,
        bundleIDForPID: (pid_t) -> String?
    ) -> [AppProcessGroup] {
        let candidates = processes.filter { $0.pid != ownPID }
        let byResponsible = candidates.map { process in
            responsible(process.pid).flatMap(bundleIDForPID).flatMap(nonEmpty)
        }
        let own = candidates.map { process in
            nonEmpty(process.bundleID) ?? bundleIDForPID(process.pid).flatMap(nonEmpty)
        }
        let anchors = Set(zip(byResponsible, own).compactMap { $0 ?? $1 })

        var groups: [String: [AudioProcess]] = [:]
        for (index, process) in candidates.enumerated() {
            let appID: String
            if let id = byResponsible[index] {
                appID = id
            } else if let id = own[index] {
                appID = anchors.filter { id.hasPrefix($0 + ".") }.max { $0.count < $1.count } ?? id
            } else {
                continue
            }
            groups[appID, default: []].append(process)
        }
        return groups.keys.sorted().map { AppProcessGroup(bundleID: $0, processes: groups[$0]!) }
    }

    /// The outermost `.app` bundle on an executable path, so a helper app nested inside an app maps to that app.
    public static func outermostAppBundle(path: String) -> URL? {
        let components = URL(fileURLWithPath: path).standardizedFileURL.pathComponents
        guard let index = components.firstIndex(where: { $0.lowercased().hasSuffix(".app") && $0.count > 4 }) else { return nil }
        return URL(fileURLWithPath: NSString.path(withComponents: Array(components[...index])), isDirectory: true)
    }

    private static func nonEmpty(_ text: String) -> String? {
        text.isEmpty ? nil : text
    }

    private static func nonEmpty(_ text: String?) -> String? {
        text.flatMap(nonEmpty)
    }
}

@MainActor
public protocol AppProcessCatalog: AnyObject {
    /// Running apps with audio processes, sorted by bundle id; Sixfold's own process is excluded.
    var apps: [AudioApp] { get }
    /// Every access returns a new stream that receives each later app list.
    var changes: AsyncStream<[AudioApp]> { get }
}

/// Below macOS 14.4: no apps; the stream finishes at once.
@MainActor
public final class UnavailableAppProcessCatalog: AppProcessCatalog {
    public init() {}

    public var apps: [AudioApp] { [] }

    public var changes: AsyncStream<[AudioApp]> {
        AsyncStream { $0.finish() }
    }
}

@available(macOS 14.4, *)
@MainActor
public final class CoreAudioAppProcessCatalog: AppProcessCatalog {
    public private(set) var apps: [AudioApp] = []
    private var continuations: [UUID: AsyncStream<[AudioApp]>.Continuation] = [:]
    private var reloadPending = false
    private let ownPID = getpid()
    // Read again in deinit to remove the listeners; written only on the main actor.
    nonisolated(unsafe) private var listener: AudioObjectPropertyListenerBlock?
    nonisolated(unsafe) private var watchedProcesses: [AudioObjectID: AudioObjectPropertyListenerBlock] = [:]

    private typealias ResponsibleFunction = @convention(c) (pid_t) -> pid_t

    // Private SPI; without it grouping falls back to bundle id prefixes.
    private static let responsibleFunction: ResponsibleFunction? =
        dlsym(UnsafeMutableRawPointer(bitPattern: -2), "responsibility_get_pid_responsible_for_pid")
            .map { unsafeBitCast($0, to: ResponsibleFunction.self) }

    nonisolated private static var processListAddress: AudioObjectPropertyAddress {
        AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyProcessObjectList,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
    }

    nonisolated private static var processAddresses: [AudioObjectPropertyAddress] {
        [
            (kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal),
            (kAudioProcessPropertyDevices, kAudioObjectPropertyScopeOutput),
        ].map { AudioObjectPropertyAddress(mSelector: $0.0, mScope: $0.1, mElement: kAudioObjectPropertyElementMain) }
    }

    public init() {
        let block = reloadListener()
        var address = Self.processListAddress
        let status = AudioObjectAddPropertyListenerBlock(AudioObjectID(kAudioObjectSystemObject), &address, .main, block)
        if status == noErr {
            listener = block
        }
        reload()
    }

    deinit {
        if let listener {
            var address = Self.processListAddress
            AudioObjectRemovePropertyListenerBlock(AudioObjectID(kAudioObjectSystemObject), &address, .main, listener)
        }
        for (id, block) in watchedProcesses {
            Self.unwatch(id, block)
        }
    }

    public var changes: AsyncStream<[AudioApp]> {
        let (stream, continuation) = AsyncStream.makeStream(of: [AudioApp].self, bufferingPolicy: .bufferingNewest(1))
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
        let ids = Self.readObjectIDs(AudioObjectID(kAudioObjectSystemObject), Self.processListAddress)
        watch(ids)
        let processes = ids.compactMap(Self.readProcess)
        var bundleURLs: [String: URL] = [:]
        let groups = AppGrouping.group(
            processes: processes,
            ownPID: ownPID,
            responsible: { pid in
                guard let function = Self.responsibleFunction else { return nil }
                let result = function(pid)
                return result > 0 ? result : nil
            },
            bundleIDForPID: { pid in
                guard let path = Self.executablePath(pid),
                      let url = AppGrouping.outermostAppBundle(path: path),
                      let bundleID = AudioApp.forBundle(url: url)?.bundleID else { return nil }
                if bundleURLs[bundleID] == nil {
                    bundleURLs[bundleID] = url
                }
                return bundleID
            }
        )
        let list = groups.map { group in
            let url = bundleURLs[group.bundleID]
            let name = url.flatMap(AudioApp.forBundle(url:))?.name ?? group.bundleID
            return AudioApp(group: group, name: name, bundleURL: url)
        }
        guard list != apps else { return }
        apps = list
        for continuation in continuations.values {
            continuation.yield(apps)
        }
    }

    private func watch(_ ids: [AudioObjectID]) {
        let current = Set(ids)
        for (id, block) in watchedProcesses where !current.contains(id) {
            Self.unwatch(id, block)
            watchedProcesses[id] = nil
        }
        for id in ids where watchedProcesses[id] == nil {
            let block = reloadListener()
            for var address in Self.processAddresses {
                AudioObjectAddPropertyListenerBlock(id, &address, .main, block)
            }
            watchedProcesses[id] = block
        }
    }

    nonisolated private static func unwatch(_ id: AudioObjectID, _ block: @escaping AudioObjectPropertyListenerBlock) {
        for var address in processAddresses {
            AudioObjectRemovePropertyListenerBlock(id, &address, .main, block)
        }
    }

    private static func readProcess(_ id: AudioObjectID) -> AudioProcess? {
        var pid: pid_t = -1
        guard read(id, kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal, &pid), pid > 0 else { return nil }
        var running: UInt32 = 0
        _ = read(id, kAudioProcessPropertyIsRunningOutput, kAudioObjectPropertyScopeGlobal, &running)
        let devicesAddress = AudioObjectPropertyAddress(
            mSelector: kAudioProcessPropertyDevices,
            mScope: kAudioObjectPropertyScopeOutput,
            mElement: kAudioObjectPropertyElementMain
        )
        return AudioProcess(
            objectID: id,
            pid: pid,
            bundleID: stringProperty(id, kAudioProcessPropertyBundleID),
            isRunningOutput: running != 0,
            outputDeviceUIDs: readObjectIDs(id, devicesAddress).compactMap { stringProperty($0, kAudioDevicePropertyDeviceUID) }
        )
    }

    private static func executablePath(_ pid: pid_t) -> String? {
        var buffer = [UInt8](repeating: 0, count: 4 * Int(MAXPATHLEN))
        let length = proc_pidpath(pid, &buffer, UInt32(buffer.count))
        guard length > 0 else { return nil }
        return String(decoding: buffer.prefix(Int(length)), as: UTF8.self)
    }

    private static func read<Value: BitwiseCopyable>(
        _ id: AudioObjectID,
        _ selector: AudioObjectPropertySelector,
        _ scope: AudioObjectPropertyScope,
        _ value: inout Value
    ) -> Bool {
        var address = AudioObjectPropertyAddress(mSelector: selector, mScope: scope, mElement: kAudioObjectPropertyElementMain)
        var size = UInt32(MemoryLayout<Value>.size)
        return AudioObjectGetPropertyData(id, &address, 0, nil, &size, &value) == noErr
    }

    private static func readObjectIDs(_ id: AudioObjectID, _ address: AudioObjectPropertyAddress) -> [AudioObjectID] {
        var address = address
        var size: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(id, &address, 0, nil, &size) == noErr, size > 0 else { return [] }
        var ids = [AudioObjectID](repeating: 0, count: Int(size) / MemoryLayout<AudioObjectID>.stride)
        guard AudioObjectGetPropertyData(id, &address, 0, nil, &size, &ids) == noErr else { return [] }
        return Array(ids.prefix(Int(size) / MemoryLayout<AudioObjectID>.stride))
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
        let text = value.takeRetainedValue() as String
        return text.isEmpty ? nil : text
    }
}
