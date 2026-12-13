import CoreAudio
import Foundation

/// A cancellable action scheduled once.
@MainActor
public protocol OneShotTimer: AnyObject {
    func cancel()
}

/// Runs an action once after a delay; used for the per-route debounces of `ProcessTapManager`.
@MainActor
public protocol OneShotScheduler: AnyObject {
    func schedule(after delay: Duration, _ action: @escaping @MainActor @Sendable () -> Void) -> any OneShotTimer
}

@MainActor
public final class DispatchOneShotScheduler: OneShotScheduler {
    public init() {}

    public func schedule(after delay: Duration, _ action: @escaping @MainActor @Sendable () -> Void) -> any OneShotTimer {
        let item = DispatchWorkItem {
            MainActor.assumeIsolated {
                action()
            }
        }
        let components = delay.components
        let seconds = Double(components.seconds) + Double(components.attoseconds) / 1e18
        DispatchQueue.main.asyncAfter(deadline: .now() + seconds, execute: item)
        return DispatchOneShotTimer(item: item)
    }
}

@MainActor
private final class DispatchOneShotTimer: OneShotTimer {
    private let item: DispatchWorkItem

    init(item: DispatchWorkItem) {
        self.item = item
    }

    func cancel() {
        item.cancel()
    }
}

public extension TapAggregateUID {
    /// Stable per route key, identical across rebuilds.
    static func route(bundleID: String, outputUID: String) -> String {
        "\(prefix):\(bundleID)|\(outputUID)"
    }
}

public enum TappedDeviceRule {
    /// `running`: devices the app runs output on. Keeps `current` if among them, else the default output if among
    /// them, else the first by UID; none running -> `current` ?? default output. Never a Sixfold tap aggregate.
    public static func choose(current: String?, running: [String], defaultOutput: String?) -> String? {
        let candidates = running.filter { !isTapAggregate($0) }
        let current = current.flatMap { isTapAggregate($0) ? nil : $0 }
        let defaultOutput = defaultOutput.flatMap { isTapAggregate($0) ? nil : $0 }
        guard !candidates.isEmpty else { return current ?? defaultOutput }
        if let current, candidates.contains(current) {
            return current
        }
        if let defaultOutput, candidates.contains(defaultOutput) {
            return defaultOutput
        }
        return candidates.min()
    }

    static func isTapAggregate(_ uid: String) -> Bool {
        uid.hasPrefix(TapAggregateUID.prefix)
    }
}

public enum CaptureProbeState: Equatable, Sendable {
    case notStarted
    case pending
    case done
    /// The last probe failed or the prompt timed out; the next `build` probes again before it creates the tap.
    case needsProbe
}

public enum TapEvent: Equatable, Sendable {
    /// Tapped device, its channel count or its layout changed (200 ms debounce).
    case needsRebuild(RouteKey)
    /// The app's process set changed on the same tapped device (500 ms debounce).
    case processesChanged(RouteKey)
    case appGone(RouteKey)
    case appAppeared(RouteKey)
}

public struct TapInfo: Equatable, Sendable {
    public let deviceUID: String
    public let channels: Int
    public let inputMap: InputChannelMap
    public let processObjectIDs: [AudioObjectID]
    public let builtAt: Date

    public init(deviceUID: String, channels: Int, inputMap: InputChannelMap, processObjectIDs: [AudioObjectID], builtAt: Date) {
        self.deviceUID = deviceUID
        self.channels = channels
        self.inputMap = inputMap
        self.processObjectIDs = processObjectIDs
        self.builtAt = builtAt
    }
}

public enum TapState: Equatable, Sendable {
    case appAbsent
    /// The app has processes but no tap exists.
    case notBuilt
    case tapping(TapInfo)
}

/// Computes tapped device, process set and input map per app route, builds and tears down taps on command and reports
/// changes as events. Never builds or tears down on its own.
@MainActor
public protocol ProcessTapManager: AnyObject {
    var captureProbe: CaptureProbeState { get }
    /// Every access returns a new stream; finished by `stopObserving()`.
    var events: AsyncStream<TapEvent> { get }
    func register(key: RouteKey, bundleID: String, mute: AppOutputBehavior)
    func unregister(key: RouteKey)
    /// `mute` nil uses the registered mute. Throws `.processGone` while the app has no process.
    func build(key: RouteKey, mute: AppOutputBehavior?) async throws(TapError)
    func teardown(_ key: RouteKey) async
    func updateProcesses(_ key: RouteKey) async throws(TapError)
    func setMute(_ mute: AppOutputBehavior, for key: RouteKey) async throws(TapError)
    /// The probe task when this call started one, nil otherwise.
    @discardableResult
    func startCaptureProbe() -> Task<Void, Never>?
    func tapAggregateUID(for key: RouteKey) -> String?
    func state(for key: RouteKey) -> TapState?
    func plannedInputMap(for key: RouteKey) -> InputChannelMap?
    /// Re-evaluates every registration from the current app list and device reads; the observers call it.
    func refresh() async
    func stopObserving()
}

public extension ProcessTapManager {
    func build(key: RouteKey) async throws(TapError) {
        try await build(key: key, mute: nil)
    }
}

@MainActor
public final class CoreProcessTapManager: ProcessTapManager {
    public static let rebuildDelay: Duration = .milliseconds(200)
    public static let processesDelay: Duration = .milliseconds(500)
    /// `AudioDeviceCreateIOProcID` blocked this long: the prompt timed out without an answer (spike Q13).
    public static let probeTimeout: Duration = .seconds(50)

    private struct Plan: Equatable {
        let deviceUID: String
        let channels: Int
        let layout: [AudioChannelLabel]

        var inputMap: InputChannelMap {
            AppInputMap.map(layout: layout, channels: channels)
        }
    }

    private struct Registration {
        var bundleID: String
        var mute: AppOutputBehavior
        var appPresent: Bool?
        var processes: [AudioObjectID] = []
        var plan: Plan?
    }

    private struct BuiltTap {
        let tap: ProcessTap
        let aggregate: TapAggregate
        let plan: Plan
        var processes: [AudioObjectID]
        var mute: AppOutputBehavior
        let builtAt: Date
    }

    public private(set) var captureProbe: CaptureProbeState = .notStarted

    private let catalog: AppProcessCatalog
    private let tapSystem: ProcessTapSystem
    private let scheduler: OneShotScheduler
    private let clock: WallClock
    private var registrations: [RouteKey: Registration] = [:]
    private var taps: [RouteKey: BuiltTap] = [:]
    private var building: Set<RouteKey> = []
    private var serviceGeneration = 0
    private var rebuildTimers: [RouteKey: any OneShotTimer] = [:]
    private var processTimers: [RouteKey: any OneShotTimer] = [:]
    private var continuations: [UUID: AsyncStream<TapEvent>.Continuation] = [:]
    private var refreshTail: Task<Void, Never>?
    private var probeTask: Task<Void, Never>?
    private var lastProbeError: TapError?
    private var stopped = false
    // Cancelled in deinit; written only on the main actor.
    nonisolated(unsafe) private var catalogTask: Task<Void, Never>?
    nonisolated(unsafe) private var restartTask: Task<Void, Never>?
    nonisolated(unsafe) private var deviceTasks: [String: Task<Void, Never>] = [:]

    public init(catalog: AppProcessCatalog, tapSystem: ProcessTapSystem, scheduler: OneShotScheduler, clock: WallClock) {
        self.catalog = catalog
        self.tapSystem = tapSystem
        self.scheduler = scheduler
        self.clock = clock
        let changes = catalog.changes
        catalogTask = Task { [weak self] in
            for await _ in changes {
                guard let self else { return }
                await self.refresh()
            }
        }
        restartTask = Task { [weak self, tapSystem] in
            let restarts = await tapSystem.serviceRestarts()
            for await _ in restarts {
                guard let self else { return }
                await self.serviceRestarted()
            }
        }
    }

    deinit {
        catalogTask?.cancel()
        restartTask?.cancel()
        for task in deviceTasks.values {
            task.cancel()
        }
    }

    public var events: AsyncStream<TapEvent> {
        let (stream, continuation) = AsyncStream.makeStream(of: TapEvent.self)
        guard !stopped else {
            continuation.finish()
            return stream
        }
        let id = UUID()
        continuations[id] = continuation
        continuation.onTermination = { [weak self] _ in
            Task { @MainActor in
                self?.continuations[id] = nil
            }
        }
        return stream
    }

    // MARK: Registration

    public func register(key: RouteKey, bundleID: String, mute: AppOutputBehavior) {
        if var registration = registrations[key], registration.bundleID == bundleID {
            registration.mute = mute
            registrations[key] = registration
            return
        }
        cancelTimers(key)
        registrations[key] = Registration(bundleID: bundleID, mute: mute)
        Task { [weak self] in
            await self?.refresh()
        }
    }

    /// The tap of the key, if any, stays until `teardown`.
    public func unregister(key: RouteKey) {
        cancelTimers(key)
        registrations[key] = nil
    }

    public func tapAggregateUID(for key: RouteKey) -> String? {
        registrations[key].map { TapAggregateUID.route(bundleID: $0.bundleID, outputUID: key.outputUID) }
    }

    public func state(for key: RouteKey) -> TapState? {
        if let built = taps[key] {
            return .tapping(TapInfo(
                deviceUID: built.plan.deviceUID,
                channels: built.plan.channels,
                inputMap: built.plan.inputMap,
                processObjectIDs: built.processes,
                builtAt: built.builtAt
            ))
        }
        guard let registration = registrations[key] else { return nil }
        return registration.appPresent == true ? .notBuilt : .appAbsent
    }

    public func plannedInputMap(for key: RouteKey) -> InputChannelMap? {
        registrations[key]?.plan?.inputMap
    }

    // MARK: Tap operations

    public func build(key: RouteKey, mute: AppOutputBehavior?) async throws(TapError) {
        guard registrations[key] != nil, taps[key] == nil, !building.contains(key) else {
            throw .failed(OSStatus(kAudioHardwareIllegalOperationError))
        }
        building.insert(key)
        defer { building.remove(key) }
        let generation = serviceGeneration
        try await ensureCaptureProbe()
        await refresh()
        guard serviceGeneration == generation else { throw .serviceRestarted }
        guard let registration = registrations[key], registration.appPresent == true,
              let app = catalog.apps.first(where: { $0.bundleID == registration.bundleID && !$0.processObjectIDs.isEmpty })
        else { throw .processGone }
        guard let plan = registration.plan else { throw .failed(OSStatus(kAudioHardwareBadDeviceError)) }

        let effectiveMute = mute ?? registration.mute
        let processes = app.processObjectIDs
        let tap = try await tapSystem.createTap(processes: processes, deviceUID: plan.deviceUID, stream: 0, mute: effectiveMute)
        guard serviceGeneration == generation else { throw .serviceRestarted }
        // The UID is a function of the key, so an aggregate holding it that no recorded tap owns is an orphan.
        let uid = TapAggregateUID.route(bundleID: registration.bundleID, outputUID: key.outputUID)
        if let orphan = await tapSystem.existingAggregate(uid: uid), !taps.values.contains(where: { $0.aggregate.id == orphan.id }) {
            guard serviceGeneration == generation else { throw .serviceRestarted }
            TapLog.taps.notice("removing orphaned aggregate uid=\(uid, privacy: .public) id=\(orphan.id, privacy: .public)")
            await tapSystem.destroyTapAggregate(orphan)
        }
        guard serviceGeneration == generation else { throw .serviceRestarted }
        let aggregate: TapAggregate
        do throws(TapError) {
            aggregate = try await tapSystem.createTapAggregate(uid: uid, name: "Sixfold tap \(app.name)", tap: tap)
        } catch {
            if serviceGeneration == generation {
                await tapSystem.destroyTap(tap)
            }
            throw error
        }
        guard serviceGeneration == generation else { throw .serviceRestarted }
        taps[key] = BuiltTap(tap: tap, aggregate: aggregate, plan: plan, processes: processes, mute: effectiveMute, builtAt: clock.now)
    }

    /// Destroys the tap aggregate before the tap.
    public func teardown(_ key: RouteKey) async {
        guard let built = taps.removeValue(forKey: key) else { return }
        await tapSystem.destroyTapAggregate(built.aggregate)
        await tapSystem.destroyTap(built.tap)
    }

    /// In place with the app's current processes; no-op without a tap or when the set is unchanged.
    public func updateProcesses(_ key: RouteKey) async throws(TapError) {
        guard let built = taps[key], let registration = registrations[key] else { return }
        let processes = catalog.apps.first { $0.bundleID == registration.bundleID }?.processObjectIDs ?? []
        guard Set(processes) != Set(built.processes) else { return }
        try await tapSystem.updateTap(built.tap, processes: processes, mute: built.mute)
        taps[key]?.processes = processes
    }

    /// Updates the registration, and the tap in place when one exists.
    public func setMute(_ mute: AppOutputBehavior, for key: RouteKey) async throws(TapError) {
        registrations[key]?.mute = mute
        guard let built = taps[key], built.mute != mute else { return }
        try await tapSystem.updateTap(built.tap, processes: built.processes, mute: mute)
        taps[key]?.mute = mute
    }

    // MARK: Capture probe

    @discardableResult
    public func startCaptureProbe() -> Task<Void, Never>? {
        guard #available(macOS 14.4, *), captureProbe == .notStarted else { return nil }
        return runProbe()
    }

    private func runProbe() -> Task<Void, Never> {
        if let probeTask {
            return probeTask
        }
        captureProbe = .pending
        let system = tapSystem
        let task = Task { [weak self] in
            let result: Result<Duration, TapError>
            do throws(TapError) {
                result = .success(try await system.probeCapture())
            } catch {
                result = .failure(error)
            }
            self?.finishProbe(result)
        }
        probeTask = task
        return task
    }

    private func finishProbe(_ result: Result<Duration, TapError>) {
        probeTask = nil
        switch result {
        case .success(let blocked) where blocked < Self.probeTimeout:
            lastProbeError = nil
            captureProbe = .done
        case .success:
            lastProbeError = nil
            captureProbe = .needsProbe
        case .failure(let error):
            lastProbeError = error
            captureProbe = .needsProbe
        }
    }

    /// A pending probe is awaited; a probe that is not done runs (again) before the tap exists.
    private func ensureCaptureProbe() async throws(TapError) {
        if captureProbe == .pending, let probeTask {
            await probeTask.value
        }
        guard captureProbe != .done else { return }
        await runProbe().value
        guard captureProbe == .done else {
            throw lastProbeError ?? .failed(OSStatus(kAudioHardwareUnspecifiedError))
        }
    }

    // MARK: Observation

    public func refresh() async {
        let previous = refreshTail
        let task = Task { [weak self] in
            await previous?.value
            await self?.evaluate()
        }
        refreshTail = task
        await task.value
    }

    /// Ends observation: cancels the observers and debounces and finishes every events stream.
    public func stopObserving() {
        stopped = true
        catalogTask?.cancel()
        catalogTask = nil
        restartTask?.cancel()
        restartTask = nil
        for task in deviceTasks.values {
            task.cancel()
        }
        deviceTasks = [:]
        for key in Array(rebuildTimers.keys) + Array(processTimers.keys) {
            cancelTimers(key)
        }
        for continuation in continuations.values {
            continuation.finish()
        }
        continuations = [:]
    }

    private func evaluate() async {
        guard !stopped else { return }
        let apps = catalog.apps
        let defaultOutput = await tapSystem.defaultOutputDeviceUID()
        var deviceReads: [String: (channels: Int?, layout: [AudioChannelLabel])] = [:]

        for key in registrations.keys.sorted(by: { $0.description < $1.description }) {
            guard let registration = registrations[key] else { continue }
            let bundleID = registration.bundleID
            let app = apps.first { $0.bundleID == bundleID && !$0.processObjectIDs.isEmpty }
            let deviceUID = TappedDeviceRule.choose(
                current: taps[key]?.plan.deviceUID ?? registration.plan?.deviceUID,
                running: app?.outputDeviceUIDs ?? [],
                defaultOutput: defaultOutput
            )
            var plan: Plan?
            if let deviceUID {
                if deviceReads[deviceUID] == nil {
                    let channels = await tapSystem.outputChannelCount(deviceUID: deviceUID)
                    let layout = await tapSystem.preferredOutputLayout(deviceUID: deviceUID)
                    deviceReads[deviceUID] = (channels, layout)
                }
                if let read = deviceReads[deviceUID], let channels = read.channels {
                    plan = Plan(deviceUID: deviceUID, channels: channels, layout: read.layout)
                }
            }
            guard !stopped, registrations[key]?.bundleID == bundleID else { continue }
            apply(key: key, app: app, plan: plan)
        }
        await observeTappedDevices()
    }

    private func apply(key: RouteKey, app: AudioApp?, plan: Plan?) {
        guard var registration = registrations[key] else { return }
        let wasPresent = registration.appPresent
        let present = app != nil
        let oldPlan = registration.plan
        let oldProcesses = registration.processes
        registration.appPresent = present
        registration.processes = app?.processObjectIDs ?? []
        registration.plan = plan
        registrations[key] = registration

        guard let wasPresent else { return }
        if wasPresent != present {
            cancelTimers(key)
            emit(present ? .appAppeared(key) : .appGone(key))
            return
        }
        guard present else { return }
        if plan != oldPlan {
            processTimers.removeValue(forKey: key)?.cancel()
            rebuildTimers.removeValue(forKey: key)?.cancel()
            rebuildTimers[key] = scheduler.schedule(after: Self.rebuildDelay) { [weak self] in
                self?.fireRebuild(key)
            }
        } else if Set(registration.processes) != Set(oldProcesses), rebuildTimers[key] == nil {
            processTimers.removeValue(forKey: key)?.cancel()
            processTimers[key] = scheduler.schedule(after: Self.processesDelay) { [weak self] in
                self?.fireProcessesChanged(key)
            }
        }
    }

    private func fireRebuild(_ key: RouteKey) {
        rebuildTimers[key] = nil
        guard let registration = registrations[key], registration.appPresent == true else { return }
        if let built = taps[key], built.plan == registration.plan { return }
        emit(.needsRebuild(key))
    }

    private func fireProcessesChanged(_ key: RouteKey) {
        processTimers[key] = nil
        guard let registration = registrations[key], registration.appPresent == true else { return }
        if let built = taps[key], Set(built.processes) == Set(registration.processes) { return }
        emit(.processesChanged(key))
    }

    /// Listens to the planned and the tapped device of every registration, never to a tap aggregate.
    private func observeTappedDevices() async {
        let wanted = Set(registrations.values.compactMap { $0.plan?.deviceUID } + taps.values.map(\.plan.deviceUID))
            .filter { !TappedDeviceRule.isTapAggregate($0) }
        for (uid, task) in deviceTasks where !wanted.contains(uid) {
            task.cancel()
            deviceTasks[uid] = nil
        }
        for uid in wanted.sorted() where deviceTasks[uid] == nil {
            let changes = await tapSystem.deviceChanges(uid: uid)
            guard !stopped, deviceTasks[uid] == nil else { continue }
            deviceTasks[uid] = Task { [weak self] in
                for await _ in changes {
                    guard let self else { return }
                    await self.refresh()
                }
                // A finished stream (device absent) is subscribed again by the next refresh.
                if !Task.isCancelled {
                    self?.deviceTasks[uid] = nil
                }
            }
        }
    }

    /// Every recorded tap and device listener died with the server: drop them without HAL calls and ask for rebuilds.
    private func serviceRestarted() async {
        guard !stopped else { return }
        serviceGeneration += 1
        let dropped = taps.keys.sorted { $0.description < $1.description }
        taps = [:]
        for key in dropped {
            cancelTimers(key)
            if registrations[key] != nil {
                emit(.needsRebuild(key))
            }
        }
        for task in deviceTasks.values {
            task.cancel()
        }
        deviceTasks = [:]
        await refresh()
    }

    private func cancelTimers(_ key: RouteKey) {
        rebuildTimers.removeValue(forKey: key)?.cancel()
        processTimers.removeValue(forKey: key)?.cancel()
    }

    private func emit(_ event: TapEvent) {
        for continuation in continuations.values {
            continuation.yield(event)
        }
    }
}
