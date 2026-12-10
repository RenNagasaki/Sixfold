import Foundation
import Observation

/// What the meter poll reads: one route (input and pre-sum output) or one output (post-limiter).
public enum MeterTarget: Hashable, Sendable {
    case route(RouteKey)
    case output(String)
}

/// Owns the route list and the engine routes of every enabled route. The engine restarts routes by itself;
/// the controller only adds, removes, configures and polls them.
@Observable
@MainActor
public final class RoutesController {
    public static let statsInterval: TimeInterval = 1
    public static let meterInterval: TimeInterval = 0.05

    public private(set) var settings: SixfoldSettings
    public private(set) var devices: [AudioDevice] = []
    /// Engine id per enabled route; a route is enabled exactly while it has an id.
    public private(set) var routeIDs: [RouteKey: RouteID] = [:]
    public private(set) var routeStats: [RouteKey: RouteStats] = [:]
    public private(set) var outputStats: [String: OutputStats] = [:]
    public private(set) var testTones: [String: OutputChannel] = [:]
    public private(set) var routeMessages: [RouteKey: StatusMessage] = [:]
    /// Messages that belong to no single route: settings edits, output setters, soak log, permission.
    public private(set) var message: StatusMessage?
    public private(set) var soakLogURL: URL?
    public private(set) var meterTarget: MeterTarget?
    public private(set) var inputMeters = RoutesController.silent(InputRole.allCases.count)
    public private(set) var routeOutputMeters = RoutesController.silent(OutputChannel.allCases.count)
    public private(set) var outputMeters = RoutesController.silent(OutputChannel.allCases.count)

    @ObservationIgnored private var inputHolds: [PeakHold] = []
    @ObservationIgnored private var routeOutputHolds: [PeakHold] = []
    @ObservationIgnored private var outputHolds: [PeakHold] = []
    @ObservationIgnored private let engine: RouteEngine
    @ObservationIgnored private let catalog: AudioDeviceCatalog
    @ObservationIgnored private let permission: MicrophonePermission
    @ObservationIgnored private let store: SettingsStore
    @ObservationIgnored private let soakLogger: SoakLogger
    @ObservationIgnored private let statsScheduler: RepeatingScheduler
    @ObservationIgnored private let meterScheduler: RepeatingScheduler
    @ObservationIgnored private let clock: WallClock
    @ObservationIgnored private let activity: ActivityGuard

    public init(
        engine: RouteEngine,
        catalog: AudioDeviceCatalog,
        permission: MicrophonePermission,
        store: SettingsStore,
        soakLogger: SoakLogger,
        statsScheduler: RepeatingScheduler,
        meterScheduler: RepeatingScheduler,
        clock: WallClock,
        activity: ActivityGuard
    ) {
        self.engine = engine
        self.catalog = catalog
        self.permission = permission
        self.store = store
        self.soakLogger = soakLogger
        self.statsScheduler = statsScheduler
        self.meterScheduler = meterScheduler
        self.clock = clock
        self.activity = activity
        settings = store.load()
        resetHolds()
        refreshDevices(catalog.devices)
    }

    // MARK: Queries

    public var routes: [RouteDefinition] { settings.routes }
    public var outputUIDs: [String] { settings.outputUIDs }
    public var hasEnabledRoutes: Bool { !routeIDs.isEmpty }

    /// Enabled routes in route list order.
    public var enabledKeys: [RouteKey] {
        settings.routes.map(\.key).filter { routeIDs[$0] != nil }
    }

    public func isEnabled(_ key: RouteKey) -> Bool {
        routeIDs[key] != nil
    }

    /// True while any route on the output is enabled.
    public func isOutputActive(_ uid: String) -> Bool {
        routeIDs.keys.contains { $0.outputUID == uid }
    }

    public func stats(for key: RouteKey) -> RouteStats {
        routeStats[key] ?? RouteStats()
    }

    public func outputStats(for uid: String) -> OutputStats {
        outputStats[uid] ?? OutputStats()
    }

    public func preferences(for key: RouteKey) -> RoutePreferences {
        settings.preferences(for: key)
    }

    public func outputPreferences(for uid: String) -> OutputPreferences {
        settings.outputPreferences(for: uid)
    }

    public var inputDevices: [AudioDevice] {
        devices.filter { $0.inputChannels > 0 }
    }

    public var outputDevices: [AudioDevice] {
        devices.filter { $0.outputChannels >= OutputChannel.allCases.count }
    }

    public func inputDevice(uid: String) -> AudioDevice? {
        inputDevices.first { $0.uid == uid }
    }

    public func outputDevice(uid: String) -> AudioDevice? {
        outputDevices.first { $0.uid == uid }
    }

    /// The catalog name, else the last name a route saw, else nil.
    public func deviceName(uid: String) -> String? {
        if let device = devices.first(where: { $0.uid == uid }) {
            return device.name
        }
        for route in settings.routes {
            if route.key.inputUID == uid, let name = route.inputName { return name }
            if route.key.outputUID == uid, let name = route.outputName { return name }
        }
        return nil
    }

    /// The device name to show, falling back to the UID.
    public func displayName(uid: String) -> String {
        deviceName(uid: uid) ?? uid
    }

    /// The stored map, or the default map of the input device as it is now.
    public func inputMap(for key: RouteKey) -> InputChannelMap {
        preferences(for: key).resolvedInputMap(inputChannels: inputDevice(uid: key.inputUID)?.inputChannels)
    }

    /// Nil while the input device is absent; that case has its own hint.
    public func inputMapProblem(for key: RouteKey) -> InputMapProblem? {
        inputDevice(uid: key.inputUID).flatMap { inputMap(for: key).problem(inputChannels: $0.inputChannels) }
    }

    /// Device channels a same-device route both reads and writes, sorted; empty for two devices.
    /// Only a warning: whether the device feeds its output back to its input is not knowable.
    public func feedbackChannels(for key: RouteKey) -> [UInt32] {
        guard key.inputUID == key.outputUID else { return [] }
        let read = Set(inputMap(for: key).channels.compactMap { $0 })
        return outputPreferences(for: key.outputUID).outputMap.channels.filter(read.contains).sorted()
    }

    /// Nil while the output device is absent; that case has its own hint.
    public func outputMapProblem(for uid: String) -> OutputMapProblem? {
        outputDevice(uid: uid).flatMap { outputPreferences(for: uid).outputMap.problem(outputChannels: $0.outputChannels) }
    }

    /// Why a disabled route cannot be enabled right now, nil when it can.
    public func enableBlocker(for key: RouteKey) -> StatusMessage? {
        guard inputDevice(uid: key.inputUID) != nil, outputDevice(uid: key.outputUID) != nil else { return .deviceUnavailable }
        if let problem = inputMapProblem(for: key) { return .inputMap(problem) }
        if let problem = outputMapProblem(for: key.outputUID) { return .outputMap(problem) }
        return nil
    }

    public func canEnable(_ key: RouteKey) -> Bool {
        settings.route(key) != nil && !isEnabled(key) && enableBlocker(for: key) == nil
    }

    /// Devices and input map change only while the route is off.
    public func canEditRoute(_ key: RouteKey) -> Bool {
        settings.route(key) != nil && !isEnabled(key)
    }

    /// The output map changes only while every route on the output is off.
    public func canEditOutputMap(_ uid: String) -> Bool {
        !isOutputActive(uid)
    }

    // MARK: Enable and disable

    public func setEnabled(_ enabled: Bool, for key: RouteKey) async {
        if enabled {
            await enable(key)
        } else {
            disable(key)
        }
    }

    public func enable(_ key: RouteKey) async {
        guard settings.route(key) != nil, !isEnabled(key) else { return }
        routeMessages[key] = nil
        guard await permissionGranted(for: key) else { return }
        guard settings.route(key) != nil, !isEnabled(key) else { return }
        refreshDevices(catalog.devices)
        if let blocker = enableBlocker(for: key) {
            routeMessages[key] = blocker
            return
        }
        let routePreferences = preferences(for: key)
        let output = outputPreferences(for: key.outputUID)
        var config = RouteConfig.defaults
        config.inputMap = inputMap(for: key)
        config.outputMap = output.outputMap.channels
        config.intensity = routePreferences.intensity
        config.mode = routePreferences.mode
        config.detectHoldSec = routePreferences.detectHold
        config.smallSpeakers = output.smallSpeakers
        config.crossoverHz = output.crossoverHz
        config.lfeGainDb = output.lfeGainDb
        let id: RouteID
        do {
            id = try engine.addRoute(config, inputUID: key.inputUID, outputUID: key.outputUID)
        } catch {
            routeMessages[key] = .engine(error)
            return
        }
        if !isOutputActive(key.outputUID) {
            testTones[key.outputUID] = nil
        }
        routeIDs[key] = id
        var stats = RouteStats()
        stats.state = .priming
        routeStats[key] = stats
        activity.begin()
        if !statsScheduler.isRunning {
            statsScheduler.start(every: Self.statsInterval) { [weak self] in
                self?.pollStats()
            }
        }
    }

    public func disable(_ key: RouteKey) {
        guard let id = routeIDs.removeValue(forKey: key) else { return }
        do {
            try engine.removeRoute(id)
        } catch {
            if error != .routeNotFound {
                routeMessages[key] = .engine(error)
            }
        }
        routeStats[key] = nil
        if !isOutputActive(key.outputUID) {
            testTones[key.outputUID] = nil
            outputStats[key.outputUID] = nil
        }
        if routeIDs.isEmpty {
            statsScheduler.stop()
            activity.end()
        }
    }

    /// Removes every engine route, each with its own fade: the engine may never be destroyed before exit.
    public func shutdown() {
        for key in Array(routeIDs.keys) {
            disable(key)
        }
        setMeterTarget(nil)
        soakLogger.disable()
        soakLogURL = nil
    }

    // MARK: Route list

    @discardableResult
    public func addRoute(inputUID: String, outputUID: String) -> RouteKey? {
        let key = RouteKey(inputUID: inputUID, outputUID: outputUID)
        do {
            try settings.addRoute(definition(for: key))
        } catch {
            message = .settings(error)
            return nil
        }
        clearSettingsMessage()
        persist()
        return key
    }

    public func removeRoute(_ key: RouteKey) {
        disable(key)
        settings.removeRoute(key)
        routeMessages[key] = nil
        if meterTarget == .route(key) {
            setMeterTarget(nil)
        }
        persist()
    }

    /// Changes the devices of a disabled route; returns the new key, or nil when refused.
    @discardableResult
    public func changeDevices(of key: RouteKey, inputUID: String, outputUID: String) -> RouteKey? {
        guard canEditRoute(key) else { return nil }
        let newKey = RouteKey(inputUID: inputUID, outputUID: outputUID)
        guard newKey != key else { return key }
        do {
            try settings.replaceRoute(key, with: definition(for: newKey))
        } catch {
            message = .settings(error)
            return nil
        }
        clearSettingsMessage()
        routeMessages[key] = nil
        persist()
        return newKey
    }

    // MARK: Route settings

    @discardableResult
    public func setInputMap(_ map: InputChannelMap, for key: RouteKey) -> Bool {
        guard canEditRoute(key) else { return false }
        updatePreferences(key) { $0.inputMap = map }
        if case .inputMap = routeMessages[key] {
            routeMessages[key] = nil
        }
        return true
    }

    public func setMode(_ mode: RouteMode, for key: RouteKey) {
        updatePreferences(key) { $0.mode = mode }
        if let id = routeIDs[key] {
            performRoute(key) { () throws(EngineError) in try engine.setMode(mode, for: id) }
        }
    }

    public func setDetectHold(_ seconds: Float, for key: RouteKey) {
        let hold = RoutePreferences.clampedHold(seconds)
        updatePreferences(key) { $0.detectHold = hold }
        if let id = routeIDs[key] {
            performRoute(key) { () throws(EngineError) in try engine.setDetectHold(hold, for: id) }
        }
    }

    public func setIntensity(_ intensity: Float, for key: RouteKey) {
        let value = RoutePreferences.clampedIntensity(intensity)
        updatePreferences(key) { $0.intensity = value }
        if let id = routeIDs[key] {
            performRoute(key) { () throws(EngineError) in try engine.setIntensity(value, for: id) }
        }
    }

    // MARK: Output settings

    @discardableResult
    public func setOutputMap(_ map: OutputChannelMap, for uid: String) -> Bool {
        guard canEditOutputMap(uid) else { return false }
        updateOutputPreferences(uid) { $0.outputMap = map }
        for key in routeMessages.keys where key.outputUID == uid {
            if case .outputMap = routeMessages[key] {
                routeMessages[key] = nil
            }
        }
        return true
    }

    public func setSmallSpeakers(_ mask: SpeakerMask, for uid: String) {
        updateOutputPreferences(uid) { $0.smallSpeakers = mask.intersection(.all) }
        applyBassManagement(uid)
    }

    public func setCrossover(_ hz: Float, for uid: String) {
        updateOutputPreferences(uid) { $0.crossoverHz = hz.clamped(to: OutputPreferences.crossoverRange) }
        applyBassManagement(uid)
    }

    /// Only while a route on the output is enabled: the test tone lives in the engine's output and ends with it.
    public func setTestTone(_ channel: OutputChannel?, for uid: String) {
        guard isOutputActive(uid) else { return }
        if performGeneral({ () throws(EngineError) in try engine.setTestTone(outputUID: uid, channel) }) {
            testTones[uid] = channel
        }
    }

    private func applyBassManagement(_ uid: String) {
        guard isOutputActive(uid) else { return }
        let output = outputPreferences(for: uid)
        performGeneral { () throws(EngineError) in
            try engine.setBassManagement(
                outputUID: uid, smallSpeakers: output.smallSpeakers, crossoverHz: output.crossoverHz, lfeGainDb: output.lfeGainDb
            )
        }
    }

    // MARK: Polling

    public func pollStats() {
        for key in enabledKeys {
            guard let id = routeIDs[key] else { continue }
            do {
                routeStats[key] = try engine.routeStats(id)
            } catch {
                routeMessages[key] = .engine(error)
            }
        }
        for uid in Set(routeIDs.keys.map(\.outputUID)) {
            do {
                outputStats[uid] = try engine.outputStats(outputUID: uid)
            } catch {
                message = .engine(error)
            }
        }
        if permission.status == .denied {
            message = .microphoneDenied
        }
        do {
            try soakLogger.record(soakRows)
        } catch {
            soakLogger.disable()
            soakLogURL = nil
            message = .soakLogFailed
        }
    }

    /// nil stops the meter poll; a target polls every 50 ms and starts with fresh readings and holds.
    public func setMeterTarget(_ target: MeterTarget?) {
        guard target != meterTarget || (target != nil) != meterScheduler.isRunning else { return }
        meterTarget = target
        clearMeters()
        if target == nil {
            meterScheduler.stop()
        } else {
            meterScheduler.start(every: Self.meterInterval) { [weak self] in
                self?.pollMeters()
            }
        }
    }

    public func pollMeters() {
        let now = clock.now
        switch meterTarget {
        case .route(let key):
            guard let id = routeIDs[key], let meters = try? engine.routeMeters(id) else {
                clearMeters()
                return
            }
            inputMeters = readings(peak: meters.inputPeak, rms: meters.inputRms, holds: &inputHolds, now: now)
            routeOutputMeters = readings(peak: meters.outputPeak, rms: meters.outputRms, holds: &routeOutputHolds, now: now)
        case .output(let uid):
            guard isOutputActive(uid), let meters = try? engine.outputMeters(outputUID: uid) else {
                clearMeters()
                return
            }
            outputMeters = readings(peak: meters.peak, rms: meters.rms, holds: &outputHolds, now: now)
        case nil:
            break
        }
    }

    // MARK: Devices

    public func observeCatalogChanges() async {
        for await list in catalog.changes {
            refreshDevices(list)
        }
    }

    /// Takes the new device list and records the current names of the route devices.
    public func refreshDevices(_ list: [AudioDevice]) {
        devices = list
        let before = settings
        settings.updateNames { route in
            var route = route
            route.inputName = list.first { $0.uid == route.key.inputUID }?.name ?? route.inputName
            route.outputName = list.first { $0.uid == route.key.outputUID }?.name ?? route.outputName
            return route
        }
        if settings != before {
            persist()
        }
    }

    // MARK: Soak log

    public func setSoakLogging(_ enabled: Bool) {
        guard enabled else {
            soakLogger.disable()
            soakLogURL = nil
            return
        }
        do {
            soakLogURL = try soakLogger.enable(with: soakRows)
        } catch {
            soakLogURL = nil
            message = .soakLogFailed
        }
    }

    private var soakRows: [SoakRow] {
        enabledKeys.map { SoakRow(key: $0, stats: stats(for: $0), output: outputStats(for: $0.outputUID)) }
    }

    // MARK: Helpers

    private func definition(for key: RouteKey) -> RouteDefinition {
        RouteDefinition(key: key, inputName: deviceName(uid: key.inputUID), outputName: deviceName(uid: key.outputUID))
    }

    private func permissionGranted(for key: RouteKey) async -> Bool {
        switch permission.status {
        case .granted:
            return true
        case .denied:
            routeMessages[key] = .microphoneDenied
            return false
        case .undetermined:
            guard await permission.request() else {
                routeMessages[key] = .microphoneDenied
                return false
            }
            return true
        }
    }

    private func updatePreferences(_ key: RouteKey, _ change: (inout RoutePreferences) -> Void) {
        var preferences = settings.preferences(for: key)
        change(&preferences)
        settings.routePreferences[key] = preferences
        persist()
    }

    private func updateOutputPreferences(_ uid: String, _ change: (inout OutputPreferences) -> Void) {
        var preferences = settings.outputPreferences(for: uid)
        change(&preferences)
        settings.outputPreferences[uid] = preferences
        persist()
    }

    private func performRoute(_ key: RouteKey, _ call: () throws(EngineError) -> Void) {
        do {
            try call()
            if case .engine = routeMessages[key] {
                routeMessages[key] = nil
            }
        } catch {
            routeMessages[key] = .engine(error)
        }
    }

    @discardableResult
    private func performGeneral(_ call: () throws(EngineError) -> Void) -> Bool {
        do {
            try call()
            if case .engine = message {
                message = nil
            }
            return true
        } catch {
            message = .engine(error)
            return false
        }
    }

    private func clearSettingsMessage() {
        if case .settings = message {
            message = nil
        }
    }

    private func persist() {
        store.save(settings)
    }

    private func clearMeters() {
        inputMeters = Self.silent(InputRole.allCases.count)
        routeOutputMeters = Self.silent(OutputChannel.allCases.count)
        outputMeters = Self.silent(OutputChannel.allCases.count)
        resetHolds()
    }

    private func resetHolds() {
        inputHolds = Array(repeating: PeakHold(), count: InputRole.allCases.count)
        routeOutputHolds = Array(repeating: PeakHold(), count: OutputChannel.allCases.count)
        outputHolds = Array(repeating: PeakHold(), count: OutputChannel.allCases.count)
    }

    private func readings(peak: [Float], rms: [Float], holds: inout [PeakHold], now: Date) -> [MeterReading] {
        (0..<holds.count).map { i in
            let peakDb = MeterReading.dbfs(peak[i])
            return MeterReading(rmsDb: MeterReading.dbfs(rms[i]), peakDb: peakDb, holdDb: holds[i].update(peakDb: peakDb, at: now))
        }
    }

    private static func silent(_ count: Int) -> [MeterReading] {
        Array(repeating: .silent, count: count)
    }
}
