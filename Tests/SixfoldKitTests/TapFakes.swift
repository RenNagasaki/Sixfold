import CoreAudio
import Foundation
import os
import SixfoldKit

/// Ordered call descriptions shared by several fakes, so tests can check the order across components.
final class CallLog: @unchecked Sendable {
    private let lock = OSAllocatedUnfairLock<[String]>(initialState: [])

    var entries: [String] {
        lock.withLock { $0 }
    }

    func append(_ entry: String) {
        lock.withLock { $0.append(entry) }
    }

    func entries(withPrefix prefix: String) -> [String] {
        entries.filter { $0.hasPrefix(prefix) }
    }

    func clear() {
        lock.withLock { $0.removeAll() }
    }
}

/// `publish` sets the app list and yields it to every open stream.
@MainActor
final class FakeAppProcessCatalog: AppProcessCatalog {
    private(set) var apps: [AudioApp]
    private var continuations: [UUID: AsyncStream<[AudioApp]>.Continuation] = [:]

    init(apps: [AudioApp] = []) {
        self.apps = apps
    }

    var changes: AsyncStream<[AudioApp]> {
        let (stream, continuation) = AsyncStream.makeStream(of: [AudioApp].self)
        let id = UUID()
        continuations[id] = continuation
        continuation.onTermination = { [weak self] _ in
            Task { @MainActor in
                self?.continuations[id] = nil
            }
        }
        return stream
    }

    func publish(_ list: [AudioApp]) {
        apps = list
        for continuation in continuations.values {
            continuation.yield(list)
        }
    }

    func finish() {
        for continuation in continuations.values {
            continuation.finish()
        }
        continuations = [:]
    }
}

/// Records every call as `<method> <arguments>` in the `CallLog` (e.g. `destroyTap tap=1000`).
/// Tap ids start at 1000 (uid `tap-<id>`), aggregate ids at 2000.
actor FakeProcessTapSystem: ProcessTapSystem {
    struct Device: Equatable, Sendable {
        var channels: Int
        var layout: [AudioChannelLabel]
    }

    struct Tap: Equatable, Sendable {
        var processes: [AudioObjectID]
        var deviceUID: String
        var stream: Int
        var mute: AppOutputBehavior
    }

    enum BuildStep: Sendable {
        case tap, aggregate
    }

    /// Calls that `hold(_:)` keeps pending after their log entry until `release(_:)`.
    enum HoldPoint: Hashable, Sendable {
        case createTap, createTapAggregate, destroyTapAggregate
    }

    let log: CallLog
    private(set) var devices: [String: Device]
    private(set) var defaultOutput: String?
    private(set) var taps: [AudioObjectID: Tap] = [:]
    private(set) var aggregates: [String: TapAggregate] = [:]
    private(set) var destroyedAggregateIDs: [AudioObjectID] = []
    private var restartContinuations: [AsyncStream<Void>.Continuation] = []
    private var nextTapID: AudioObjectID = 1000
    private var nextAggregateID: AudioObjectID = 2000
    private var failure: (error: TapError, step: BuildStep)?
    private var updateFailure: TapError?
    private var holdsProbes = false
    private var probeResult: Result<Duration, TapError> = .success(.zero)
    private var releasedProbe: Result<Duration, TapError>?
    private var probeWaiters: [CheckedContinuation<Result<Duration, TapError>, Never>] = []
    private var changeContinuations: [String: [AsyncStream<Void>.Continuation]] = [:]
    private var heldPoints: Set<HoldPoint> = []
    private var holdWaiters: [HoldPoint: [CheckedContinuation<Void, Never>]] = [:]

    init(log: CallLog, devices: [String: Device] = [:], defaultOutput: String? = nil) {
        self.log = log
        self.devices = devices
        self.defaultOutput = defaultOutput
    }

    // MARK: Test hooks

    func setDevice(_ uid: String, channels: Int, layout: [AudioChannelLabel]) {
        devices[uid] = Device(channels: channels, layout: layout)
    }

    func removeDevice(_ uid: String) {
        devices[uid] = nil
    }

    func setDefaultOutput(_ uid: String?) {
        defaultOutput = uid
    }

    /// The next build fails at `step`: `.tap` fails `createTap`, `.aggregate` fails `createTapAggregate`.
    func failNextBuild(with error: TapError, at step: BuildStep = .tap) {
        failure = (error, step)
    }

    /// The next `updateTap` fails with `error` and leaves the tap unchanged.
    func failNextUpdate(with error: TapError) {
        updateFailure = error
    }

    /// While held, `probeCapture` stays pending until `releaseProbe(result:)`.
    func holdProbes(_ hold: Bool = true) {
        holdsProbes = hold
    }

    /// Result of probes that are not held.
    func setProbeResult(_ result: Result<Duration, TapError>) {
        probeResult = result
    }

    /// Resumes the oldest pending probe; without one, the next held probe returns this result at once.
    func releaseProbe(result: Result<Duration, TapError>) {
        if probeWaiters.isEmpty {
            releasedProbe = result
        } else {
            probeWaiters.removeFirst().resume(returning: result)
        }
    }

    var pendingProbes: Int {
        probeWaiters.count
    }

    func hold(_ point: HoldPoint) {
        heldPoints.insert(point)
    }

    /// Resumes every pending call at `point` and stops holding it.
    func release(_ point: HoldPoint) {
        heldPoints.remove(point)
        for waiter in holdWaiters.removeValue(forKey: point) ?? [] {
            waiter.resume()
        }
    }

    func pendingCount(_ point: HoldPoint) -> Int {
        holdWaiters[point]?.count ?? 0
    }

    private func waitIfHeld(_ point: HoldPoint) async {
        guard heldPoints.contains(point) else { return }
        await withCheckedContinuation { holdWaiters[point, default: []].append($0) }
    }

    /// An aggregate the server created after the client's create had already failed (timeout).
    @discardableResult
    func leaveOrphanAggregate(uid: String) -> TapAggregate {
        let aggregate = TapAggregate(id: nextAggregateID, uid: uid)
        nextAggregateID += 1
        aggregates[uid] = aggregate
        return aggregate
    }

    /// coreaudiod restarted: every tap and aggregate is gone, except `keepingAggregates` (late creates).
    func emitServiceRestart(keepingAggregates: [String] = []) {
        taps = [:]
        aggregates = aggregates.filter { entry in keepingAggregates.contains(entry.0) }
        for continuation in restartContinuations {
            continuation.yield()
        }
    }

    var restartSubscribers: Int {
        restartContinuations.count
    }

    func emitDeviceChange(_ uid: String) {
        for continuation in changeContinuations[uid] ?? [] {
            continuation.yield()
        }
    }

    func observedDeviceUIDs() -> [String] {
        changeContinuations.keys.sorted()
    }

    // MARK: ProcessTapSystem

    func createTap(processes: [AudioObjectID], deviceUID: String, stream: Int, mute: AppOutputBehavior) async throws(TapError) -> ProcessTap {
        log.append("createTap processes=\(processes) device=\(deviceUID) stream=\(stream) mute=\(mute.rawValue)")
        await waitIfHeld(.createTap)
        if let failure, failure.step == .tap {
            self.failure = nil
            throw failure.error
        }
        let id = nextTapID
        nextTapID += 1
        taps[id] = Tap(processes: processes, deviceUID: deviceUID, stream: stream, mute: mute)
        return ProcessTap(id: id, uid: "tap-\(id)")
    }

    func updateTap(_ tap: ProcessTap, processes: [AudioObjectID], mute: AppOutputBehavior) throws(TapError) {
        log.append("updateTap tap=\(tap.id) processes=\(processes) mute=\(mute.rawValue)")
        if let updateFailure {
            self.updateFailure = nil
            throw updateFailure
        }
        guard taps[tap.id] != nil else { throw .failed(OSStatus(kAudioHardwareBadObjectError)) }
        taps[tap.id]?.processes = processes
        taps[tap.id]?.mute = mute
    }

    func destroyTap(_ tap: ProcessTap) {
        log.append("destroyTap tap=\(tap.id)")
        taps[tap.id] = nil
    }

    func createTapAggregate(uid: String, name: String, tap: ProcessTap) async throws(TapError) -> TapAggregate {
        log.append("createTapAggregate uid=\(uid) name=\(name) tap=\(tap.id)")
        await waitIfHeld(.createTapAggregate)
        if let failure, failure.step == .aggregate {
            self.failure = nil
            throw failure.error
        }
        guard aggregates[uid] == nil else { throw .failed(OSStatus(kAudioHardwareIllegalOperationError)) }
        let aggregate = TapAggregate(id: nextAggregateID, uid: uid)
        nextAggregateID += 1
        aggregates[uid] = aggregate
        return aggregate
    }

    func destroyTapAggregate(_ aggregate: TapAggregate) async {
        log.append("destroyTapAggregate uid=\(aggregate.uid)")
        await waitIfHeld(.destroyTapAggregate)
        destroyedAggregateIDs.append(aggregate.id)
        if aggregates[aggregate.uid]?.id == aggregate.id {
            aggregates[aggregate.uid] = nil
        }
    }

    func existingAggregate(uid: String) -> TapAggregate? {
        aggregates[uid]
    }

    func serviceRestarts() -> AsyncStream<Void> {
        let (stream, continuation) = AsyncStream.makeStream(of: Void.self)
        restartContinuations.append(continuation)
        return stream
    }

    func probeCapture() async throws(TapError) -> Duration {
        log.append("probeCapture")
        let result: Result<Duration, TapError>
        if let released = releasedProbe {
            releasedProbe = nil
            result = released
        } else if holdsProbes {
            result = await withCheckedContinuation { probeWaiters.append($0) }
        } else {
            result = probeResult
        }
        return try result.get()
    }

    func outputChannelCount(deviceUID: String) -> Int? {
        log.append("outputChannelCount device=\(deviceUID)")
        return devices[deviceUID]?.channels
    }

    func preferredOutputLayout(deviceUID: String) -> [AudioChannelLabel] {
        log.append("preferredOutputLayout device=\(deviceUID)")
        return devices[deviceUID]?.layout ?? []
    }

    func defaultOutputDeviceUID() -> String? {
        log.append("defaultOutputDeviceUID")
        return defaultOutput
    }

    func deviceChanges(uid: String) -> AsyncStream<Void> {
        log.append("deviceChanges device=\(uid)")
        let (stream, continuation) = AsyncStream.makeStream(of: Void.self)
        changeContinuations[uid, default: []].append(continuation)
        return stream
    }
}
