import Foundation
import Observation

/// What the meter poll reads: one route (input and pre-sum output) or one output (post-limiter).
public enum MeterTarget: Hashable, Sendable {
    case route(RouteKey)
    case output(String)
}

/// A route's input: an audio device or one app (captured through a process tap).
public enum RouteSource: Equatable, Sendable {
    case device(uid: String)
    case app(bundleID: String, name: String)
}

/// Owns the route list and the engine routes of every running route. A route is on (persisted user toggle) and
/// runs once it has an engine route; an on route that cannot start yet waits and is retried on every trigger. The
/// engine restarts running routes by itself; the controller only adds, removes, configures and polls them. App routes
/// additionally own a process tap: every tap change runs on the route's operation chain (one operation at a time per
/// route, other routes independent).
@Observable
@MainActor
public final class RoutesController {
    public static let statsInterval: TimeInterval = 1
    public static let meterInterval: TimeInterval = 0.05
    /// Retry of a missing tap aggregate while the app has processes; no back-off.
    public static let tapRetryInterval: TimeInterval = 2
    /// Running output without any signal for this long shows the audio capture hint (first data after 21-44 ms).
    public static let captureHintDelay: TimeInterval = 3
    /// While the capture hint shows, the tap is rebuilt this often: a tap built while denied stays silent.
    public static let captureRebuildInterval: TimeInterval = 5
    public static var systemSupportsAppRoutes: Bool {
        if #available(macOS 14.4, *) { return true }
        return false
    }
    // Absorbs the binary rounding of clock arithmetic at the 3 s and 5 s boundaries.
    private static let timeTolerance: TimeInterval = 1e-6

    public private(set) var settings: SixfoldSettings
    public private(set) var devices: [AudioDevice] = []
    /// Engine id per running route; a route runs exactly while it has an id.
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
    /// Running apps with audio processes, as the process catalog last reported them.
    public private(set) var audioApps: [AudioApp] = []
    /// False below macOS 14.4: app routes cannot start there.
    public let appRoutesSupported: Bool
    /// Running app routes whose app runs no output while the engine gets no callbacks.
    public private(set) var pausedAppRoutes: Set<RouteKey> = []
    /// Running app routes showing the audio capture hint; their taps keep the app playing meanwhile.
    public private(set) var captureMissingRoutes: Set<RouteKey> = []
    // The catalog can still list an app whose last build found its process gone.
    private var processGoneRoutes: Set<RouteKey> = []
    // Tap manager state is not observable; reading this makes views follow tap changes and the probe.
    private var tapRevision = 0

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
    @ObservationIgnored private let appCatalog: AppProcessCatalog
    @ObservationIgnored private let tapManager: ProcessTapManager
    @ObservationIgnored private let retryScheduler: RepeatingScheduler
    @ObservationIgnored private var chainTails: [RouteKey: Task<Void, Never>] = [:]
    @ObservationIgnored private var chainDepths: [RouteKey: Int] = [:]
    @ObservationIgnored private var observers: [Task<Void, Never>] = []
    @ObservationIgnored private var started = false
    @ObservationIgnored private var seenProbeState: CaptureProbeState?
    @ObservationIgnored private var probeObserver: Task<Void, Never>?
    @ObservationIgnored private var isShutDown = false
    /// On device routes that get one microphone request when undetermined: switched on by the user or restored.
    @ObservationIgnored private var requestOwed: Set<RouteKey> = []
    /// The one microphone request in flight, shared by every owed route.
    @ObservationIgnored private var permissionRequest: Task<Void, Never>?
    /// Owed routes that waited for the request in flight, also those switched on while it ran.
    @ObservationIgnored private var requestJoined: Set<RouteKey> = []
    /// The input map the engine route of each running app route has, so a build only sets a changed map.
    @ObservationIgnored private var engineInputMaps: [RouteKey: InputChannelMap] = [:]
    @ObservationIgnored private var captureTracks: [RouteKey: CaptureTrack] = [:]
    @ObservationIgnored private var outputSince: [RouteKey: Date] = [:]

    /// Audio capture heuristic of one running app route with a built tap.
    private struct CaptureTrack {
        var builtAt: Date
        var signalCycles: UInt64
        var signalSeen = false
        var hintAt: Date?
        var lastCaptureRebuild: Date?
    }

    public init(
        engine: RouteEngine,
        catalog: AudioDeviceCatalog,
        permission: MicrophonePermission,
        store: SettingsStore,
        soakLogger: SoakLogger,
        statsScheduler: RepeatingScheduler,
        meterScheduler: RepeatingScheduler,
        clock: WallClock,
        activity: ActivityGuard,
        appCatalog: AppProcessCatalog,
        tapManager: ProcessTapManager,
        retryScheduler: RepeatingScheduler,
        appRoutesSupported: Bool = RoutesController.systemSupportsAppRoutes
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
        self.appCatalog = appCatalog
        self.tapManager = tapManager
        self.retryScheduler = retryScheduler
        self.appRoutesSupported = appRoutesSupported
        settings = store.load()
        audioApps = appCatalog.apps
        resetHolds()
        refreshDevices(catalog.devices)
        for route in settings.routes {
            register(route.key)
            if route.enabled, !route.key.isApp {
                requestOwed.insert(route.key)
            }
        }
    }

    /// Starts the launch capture probe, the observation of tap events and the app list, and the routes that are
    /// on. Call once.
    public func start() {
        guard !started else { return }
        started = true
        if let probe = tapManager.startCaptureProbe() {
            let observer = Task { [weak self] in
                await probe.value
                self?.noteProbeState()
                self?.updateRetryTimer()
            }
            probeObserver = observer
            observers.append(observer)
        }
        let events = tapManager.events
        let changes = appCatalog.changes
        observers.append(Task { [weak self] in
            for await event in events {
                self?.handle(event)
            }
        })
        observers.append(Task { [weak self] in
            for await list in changes {
                self?.appsChanged(list)
            }
        })
        noteProbeState()
        updateRetryTimer()
        startWaitingRoutes()
        updateActivity()
    }

    // MARK: Queries

    public var routes: [RouteDefinition] { settings.routes }
    public var outputUIDs: [String] { settings.outputUIDs }
    public var hasRunningRoutes: Bool { !routeIDs.isEmpty }

    /// Running routes in route list order.
    public var runningKeys: [RouteKey] {
        settings.routes.map(\.key).filter { routeIDs[$0] != nil }
    }

    /// The user's toggle: on, whether the route runs or waits.
    public func isEnabled(_ key: RouteKey) -> Bool {
        settings.route(key)?.enabled == true
    }

    public func isRunning(_ key: RouteKey) -> Bool {
        routeIDs[key] != nil
    }

    /// Why an on route has no engine route yet; nil while off or running. Follows the order of the start attempt.
    public func startWait(for key: RouteKey) -> RouteStartWait? {
        guard isEnabled(key), !isRunning(key) else { return nil }
        if captureProbe == .pending { return .capturePermission }
        if key.isApp, !appRoutesSupported { return .blocked }
        if !key.isApp, inputDevice(uid: key.inputUID) == nil { return .device(displayName(uid: key.inputUID)) }
        if outputDevice(uid: key.outputUID) == nil { return .device(displayName(uid: key.outputUID)) }
        return .blocked
    }

    /// True while any route on the output runs.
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

    /// The device name to show, falling back to the UID; an app input falls back to its bundle id.
    public func displayName(uid: String) -> String {
        deviceName(uid: uid) ?? RouteKey.appBundleID(inputUID: uid) ?? uid
    }

    /// Device routes: the stored map, or the default map of the input device as it is now. App routes: the map the
    /// next tap build uses, L/R while the app is absent.
    public func inputMap(for key: RouteKey) -> InputChannelMap {
        if key.isApp {
            _ = tapRevision
            return tapManager.plannedInputMap(for: key) ?? .defaultMap(inputChannels: 2)
        }
        return preferences(for: key).resolvedInputMap(inputChannels: inputDevice(uid: key.inputUID)?.inputChannels)
    }

    /// Nil while the input device is absent; that case has its own hint. Nil for app routes.
    public func inputMapProblem(for key: RouteKey) -> InputMapProblem? {
        guard !key.isApp else { return nil }
        return inputDevice(uid: key.inputUID).flatMap { inputMap(for: key).problem(inputChannels: $0.inputChannels) }
    }

    // MARK: App routes

    /// Running audio apps for the picker: playing ones first, then by name.
    public var pickableApps: [AudioApp] {
        audioApps.sorted { first, second in
            if first.isRunningOutput != second.isRunningOutput {
                return first.isRunningOutput
            }
            return first.name.localizedStandardCompare(second.name) == .orderedAscending
        }
    }

    public func runningApp(bundleID: String) -> AudioApp? {
        audioApps.first { $0.bundleID == bundleID && !$0.processObjectIDs.isEmpty }
    }

    public var captureProbe: CaptureProbeState {
        _ = tapRevision
        return tapManager.captureProbe
    }

    /// The tap of an app route while one exists.
    public func tapInfo(for key: RouteKey) -> TapInfo? {
        _ = tapRevision
        guard case .tapping(let info) = tapManager.state(for: key) else { return nil }
        return info
    }

    /// The device the app is (or would be) captured on: the tap's device, else the app's output devices by the
    /// tapped device rule; nil while unknown.
    public func tappedDeviceUID(for key: RouteKey) -> String? {
        if let info = tapInfo(for: key) {
            return info.deviceUID
        }
        guard let bundleID = key.appBundleID, let app = runningApp(bundleID: bundleID) else { return nil }
        return TappedDeviceRule.choose(current: nil, running: app.outputDeviceUIDs, defaultOutput: nil)
    }

    /// `.keepPlaying` while the tapped device is the route's output: the app is heard twice. Only a warning.
    public func hasDoublePlayback(_ key: RouteKey) -> Bool {
        guard key.isApp, preferences(for: key).appOutput == .keepPlaying else { return false }
        return tappedDeviceUID(for: key) == key.outputUID
    }

    /// A `.keepPlaying` route whose app another running route taps with `.muteWhileRouted` (any muting tap mutes it).
    public func isMutedByOtherRoute(_ key: RouteKey) -> Bool {
        guard let bundleID = key.appBundleID, preferences(for: key).appOutput == .keepPlaying else { return false }
        return runningKeys.contains { other in
            other != key && other.appBundleID == bundleID && preferences(for: other).appOutput == .muteWhileRouted
        }
    }

    /// Why a running app route does not play yet: audio capture permission > app absent > (engine waits for a
    /// device or format) > app paused. Nil for device routes and routes that do not run.
    public func appWait(for key: RouteKey) -> AppRouteWait? {
        _ = tapRevision
        guard let bundleID = key.appBundleID, isRunning(key) else { return nil }
        let tapping = tapInfo(for: key) != nil
        if !tapping, tapManager.captureProbe == .pending || tapManager.captureProbe == .needsProbe {
            return .capturePermission
        }
        let name = displayName(uid: key.inputUID)
        if !tapping,
           runningApp(bundleID: bundleID) == nil || tapManager.state(for: key) == .appAbsent || processGoneRoutes.contains(key) {
            return .app(name)
        }
        let state = stats(for: key).state
        if state == .waitingDevice || state == .waitingFormat {
            return nil
        }
        return pausedAppRoutes.contains(key) ? .appToPlay(name) : nil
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

    /// Why an off route could not start right now, nil when it could; the hint of an off row. While a capture probe
    /// runs, its prompt may be open, and the HAL then blocks starting any device of this process, device routes included.
    public func enableBlocker(for key: RouteKey) -> StatusMessage? {
        if key.isApp {
            guard appRoutesSupported else { return .appRoutesUnavailable }
            guard outputDevice(uid: key.outputUID) != nil else { return .deviceUnavailable }
            if let problem = outputMapProblem(for: key.outputUID) { return .outputMap(problem) }
            if captureProbe == .pending { return .capturePermissionPending }
            return nil
        }
        if captureProbe == .pending { return .capturePermissionPending }
        guard inputDevice(uid: key.inputUID) != nil, outputDevice(uid: key.outputUID) != nil else { return .deviceUnavailable }
        if let problem = inputMapProblem(for: key) { return .inputMap(problem) }
        if let problem = outputMapProblem(for: key.outputUID) { return .outputMap(problem) }
        return nil
    }

    /// An off route can be switched on unless its map does not fit its present devices; an absent device or a
    /// pending probe only makes it wait.
    public func canEnable(_ key: RouteKey) -> Bool {
        settings.route(key) != nil && !isEnabled(key) && mapProblem(for: key) == nil
    }

    /// Input or output map problem, checked only while every device of the route is present.
    private func mapProblem(for key: RouteKey) -> StatusMessage? {
        guard key.isApp || inputDevice(uid: key.inputUID) != nil, outputDevice(uid: key.outputUID) != nil else { return nil }
        if let problem = inputMapProblem(for: key) { return .inputMap(problem) }
        if let problem = outputMapProblem(for: key.outputUID) { return .outputMap(problem) }
        return nil
    }

    /// Devices and input map change only while the route is off.
    public func canEditRoute(_ key: RouteKey) -> Bool {
        settings.route(key) != nil && !isEnabled(key)
    }

    /// The output map changes only while no route on the output runs.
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

    /// Switches the route on (persisted) and tries to start it; it waits while a transient cause blocks it. Refused
    /// with the message while its map does not fit its present devices. Returns after a microphone request it joined.
    public func enable(_ key: RouteKey) async {
        guard settings.route(key) != nil, !isEnabled(key) else { return }
        refreshDevices(catalog.devices)
        if let problem = mapProblem(for: key) {
            routeMessages[key] = problem
            return
        }
        routeMessages[key] = nil
        settings.setEnabled(true, for: key)
        persist()
        if !key.isApp {
            requestOwed.insert(key)
        }
        attemptStart(key)
        updateActivity()
        await awaitPermissionRequest()
    }

    /// Switches the route off (persisted) and removes its engine route.
    public func disable(_ key: RouteKey) {
        if isEnabled(key) {
            settings.setEnabled(false, for: key)
            persist()
        }
        if let message = routeMessages[key], Self.isStartWait(message) {
            routeMessages[key] = nil
        }
        requestOwed.remove(key)
        stopEngineRoute(key)
        updateActivity()
    }

    /// Removes every engine route, each with its own fade: the engine may never be destroyed before exit. The
    /// toggles stay on for the next launch. Does not wait for tap teardowns: taps and tap aggregates are private
    /// and die with the process.
    public func shutdown() {
        isShutDown = true
        for key in Array(routeIDs.keys) {
            stopEngineRoute(key)
        }
        for observer in observers {
            observer.cancel()
        }
        observers = []
        retryScheduler.stop()
        setMeterTarget(nil)
        soakLogger.disable()
        soakLogURL = nil
        updateActivity()
    }

    /// Waits for the shared microphone request and the launch probe, each with its follow-up start pass (tests).
    func awaitPendingStarts() async {
        await probeObserver?.value
        await awaitPermissionRequest()
    }

    private func awaitPermissionRequest() async {
        while let request = permissionRequest {
            await request.value
        }
    }

    /// Removes the engine route at once (fade); an app route's teardown follows on its chain.
    private func stopEngineRoute(_ key: RouteKey) {
        guard let id = routeIDs.removeValue(forKey: key) else { return }
        do {
            try engine.removeRoute(id)
        } catch {
            if error != .routeNotFound {
                routeMessages[key] = .engine(error)
            }
        }
        if key.isApp {
            forgetAppRouteRun(key)
            enqueue(key) { await $0.tapManager.teardown(key) }
            updateRetryTimer()
        }
        routeStats[key] = nil
        if !isOutputActive(key.outputUID) {
            testTones[key.outputUID] = nil
            outputStats[key.outputUID] = nil
        }
        if routeIDs.isEmpty {
            statsScheduler.stop()
        }
    }

    /// Messages of a route that waits to start; a user disable drops them.
    private static func isStartWait(_ message: StatusMessage) -> Bool {
        switch message {
        case .deviceUnavailable, .capturePermissionPending, .appRoutesUnavailable, .microphoneDenied, .engine: true
        default: false
        }
    }

    /// Holds App Nap off while any route is on: a route waiting at login must see device events promptly.
    private func updateActivity() {
        if !isShutDown, settings.routes.contains(where: \.enabled) {
            activity.begin()
        } else {
            activity.end()
        }
    }

    // MARK: Starting routes

    /// Every on route in route list order; each attempt re-checks shut down, on and running.
    private func startWaitingRoutes() {
        for route in settings.routes where route.enabled {
            attemptStart(route.key)
        }
    }

    /// One start attempt of an on route that does not run. Each early return replaces an older waiting message with
    /// the current cause; a map problem switches the route off.
    private func attemptStart(_ key: RouteKey) {
        guard !isShutDown, isEnabled(key), !isRunning(key) else { return }
        refreshDevices(catalog.devices)
        if tapManager.captureProbe == .pending {
            routeMessages[key] = .capturePermissionPending
            return
        }
        if key.isApp, !appRoutesSupported {
            routeMessages[key] = .appRoutesUnavailable
            return
        }
        guard key.isApp || inputDevice(uid: key.inputUID) != nil, outputDevice(uid: key.outputUID) != nil else {
            routeMessages[key] = .deviceUnavailable
            return
        }
        if let problem = mapProblem(for: key) {
            settings.setEnabled(false, for: key)
            persist()
            routeMessages[key] = problem
            requestOwed.remove(key)
            updateActivity()
            return
        }
        if !key.isApp {
            switch permission.status {
            case .granted:
                requestOwed.remove(key)
            case .denied:
                routeMessages[key] = .microphoneDenied
                requestOwed.remove(key)
                return
            case .undetermined:
                guard requestOwed.contains(key) else {
                    // A request was answered, yet the status stayed undetermined.
                    routeMessages[key] = .microphoneDenied
                    return
                }
                if let message = routeMessages[key], Self.isStartWait(message) {
                    routeMessages[key] = nil
                }
                requestJoined.insert(key)
                requestPermission()
                return
            }
        }
        addEngineRoute(key)
    }

    /// One request for every owed route; every route that joined it is settled by its answer.
    private func requestPermission() {
        guard permissionRequest == nil else { return }
        permissionRequest = Task { [weak self] in
            guard let self else { return }
            _ = await self.permission.request()
            self.permissionRequest = nil
            self.requestOwed.subtract(self.requestJoined)
            self.requestJoined = []
            self.startWaitingRoutes()
        }
    }

    private func addEngineRoute(_ key: RouteKey) {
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
        config.channelTrimDb = output.channelTrimDb
        config.channelDelayMs = output.channelDelayMs
        let inputUID = key.appBundleID.map { TapAggregateUID.route(bundleID: $0, outputUID: key.outputUID) } ?? key.inputUID
        let id: RouteID
        do {
            id = try engine.addRoute(config, inputUID: inputUID, outputUID: key.outputUID)
        } catch {
            routeMessages[key] = .engine(error)
            return
        }
        routeMessages[key] = nil
        if !isOutputActive(key.outputUID) {
            testTones[key.outputUID] = nil
        }
        routeIDs[key] = id
        var stats = RouteStats()
        stats.state = .priming
        routeStats[key] = stats
        if !statsScheduler.isRunning {
            statsScheduler.start(every: Self.statsInterval) { [weak self] in
                self?.pollStats()
            }
        }
        if key.isApp {
            engineInputMaps[key] = config.inputMap
            updateOutputTracking(key, now: clock.now)
            if let bundleID = key.appBundleID, runningApp(bundleID: bundleID) != nil {
                enqueue(key) { await $0.runBuild(key) }
            }
            updateRetryTimer()
        }
    }

    // MARK: Route list

    @discardableResult
    public func addRoute(inputUID: String, outputUID: String) -> RouteKey? {
        add(definition(for: RouteKey(inputUID: inputUID, outputUID: outputUID)))
    }

    /// Adds a route whose source is one app; `name` is shown while the app is not running. `appOutput` nil keeps
    /// a stored preference of the key.
    @discardableResult
    public func addAppRoute(bundleID: String, name: String, outputUID: String, appOutput: AppOutputBehavior? = nil) -> RouteKey? {
        let key = RouteKey.app(bundleID: bundleID, outputUID: outputUID)
        if let appOutput, settings.validate(key) == nil {
            updatePreferences(key) { $0.appOutput = appOutput }
        }
        return add(RouteDefinition(key: key, inputName: name, outputName: deviceName(uid: outputUID)))
    }

    public func removeRoute(_ key: RouteKey) {
        stopEngineRoute(key)
        settings.removeRoute(key)
        routeMessages[key] = nil
        requestOwed.remove(key)
        if meterTarget == .route(key) {
            setMeterTarget(nil)
        }
        persist()
        updateActivity()
        unregisterAfterPendingOperations(key)
    }

    /// Changes the devices of an off route; returns the new key, or nil when refused.
    @discardableResult
    public func changeDevices(of key: RouteKey, inputUID: String, outputUID: String) -> RouteKey? {
        replace(key, with: definition(for: RouteKey(inputUID: inputUID, outputUID: outputUID)))
    }

    /// Switches an off route between a device and an app source, keeping its output; nil when refused.
    @discardableResult
    public func changeSource(of key: RouteKey, to source: RouteSource) -> RouteKey? {
        switch source {
        case .device(let uid):
            return replace(key, with: definition(for: RouteKey(inputUID: uid, outputUID: key.outputUID)))
        case .app(let bundleID, let name):
            let newKey = RouteKey.app(bundleID: bundleID, outputUID: key.outputUID)
            return replace(key, with: RouteDefinition(key: newKey, inputName: name, outputName: deviceName(uid: key.outputUID)))
        }
    }

    private func add(_ route: RouteDefinition) -> RouteKey? {
        do {
            try settings.addRoute(route)
        } catch {
            message = .settings(error)
            return nil
        }
        clearSettingsMessage()
        persist()
        register(route.key)
        return route.key
    }

    private func replace(_ key: RouteKey, with route: RouteDefinition) -> RouteKey? {
        guard canEditRoute(key) else { return nil }
        guard route.key != key else { return key }
        do {
            try settings.replaceRoute(key, with: route)
        } catch {
            message = .settings(error)
            return nil
        }
        clearSettingsMessage()
        routeMessages[key] = nil
        persist()
        unregisterAfterPendingOperations(key)
        register(route.key)
        return route.key
    }

    // MARK: Route settings

    /// Device routes only: an app route's map follows its tapped device.
    @discardableResult
    public func setInputMap(_ map: InputChannelMap, for key: RouteKey) -> Bool {
        guard !key.isApp, canEditRoute(key) else { return false }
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

    /// Persists the mute choice; a running route changes its tap in place on its chain (the capture hint keeps the
    /// app playing until signal arrives), one that does not run only the registration.
    public func setAppOutput(_ behavior: AppOutputBehavior, for key: RouteKey) {
        guard let bundleID = key.appBundleID, settings.route(key) != nil else { return }
        updatePreferences(key) { $0.appOutput = behavior }
        if isRunning(key) {
            enqueueMuteUpdate(key)
        } else {
            tapManager.register(key: key, bundleID: bundleID, mute: behavior)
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

    /// Only while a route on the output runs: the test tone lives in the engine's output and ends with it.
    public func setTestTone(_ channel: OutputChannel?, for uid: String) {
        guard isOutputActive(uid) else { return }
        if performGeneral({ () throws(EngineError) in try engine.setTestTone(outputUID: uid, channel) }) {
            testTones[uid] = channel
        }
    }

    /// Editable at any time like bass management; applied live while a route on the output runs.
    public func setChannelTrim(_ db: Float, channel: OutputChannel, for uid: String) {
        updateCalibration(uid) { trim, _ in trim[channel.rawValue] = db }
    }

    public func setChannelDelay(_ ms: Float, channel: OutputChannel, for uid: String) {
        updateCalibration(uid) { _, delay in delay[channel.rawValue] = ms }
    }

    public func resetCalibration(for uid: String) {
        updateCalibration(uid) { trim, delay in
            trim = OutputPreferences.zeroCalibration
            delay = OutputPreferences.zeroCalibration
        }
    }

    private func updateCalibration(_ uid: String, _ change: (inout [Float], inout [Float]) -> Void) {
        updateOutputPreferences(uid) { preferences in
            var trim = preferences.channelTrimDb
            var delay = preferences.channelDelayMs
            change(&trim, &delay)
            preferences = OutputPreferences(
                outputMap: preferences.outputMap,
                smallSpeakers: preferences.smallSpeakers,
                crossoverHz: preferences.crossoverHz,
                lfeGainDb: preferences.lfeGainDb,
                channelTrimDb: trim,
                channelDelayMs: delay
            )
        }
        guard isOutputActive(uid) else { return }
        let output = outputPreferences(for: uid)
        performGeneral { () throws(EngineError) in
            try engine.setCalibration(outputUID: uid, trimDb: output.channelTrimDb, delayMs: output.channelDelayMs)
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
        let now = clock.now
        for key in runningKeys {
            guard let id = routeIDs[key] else { continue }
            let previous = routeStats[key]
            do {
                let stats = try engine.routeStats(id)
                routeStats[key] = stats
                if key.isApp {
                    evaluateAppRoute(key, stats: stats, previous: previous, now: now)
                }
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
        if permission.status == .denied, runningKeys.contains(where: { !$0.isApp }) {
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

    /// Every device list starts the routes waiting for it; one pass right after subscribing catches a change
    /// between `init` and the subscription.
    public func observeCatalogChanges() async {
        let changes = catalog.changes
        startWaitingRoutes()
        for await list in changes {
            refreshDevices(list)
            startWaitingRoutes()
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
        runningKeys.map { SoakRow(key: $0, stats: stats(for: $0), output: outputStats(for: $0.outputUID)) }
    }

    // MARK: Tap operations

    /// Waits until the route's operation chain is idle (tests).
    func awaitTapOperations(for key: RouteKey) async {
        while let tail = chainTails[key] {
            await tail.value
        }
    }

    func isChainIdle(_ key: RouteKey) -> Bool {
        chainDepths[key] == nil
    }

    /// Only enqueues: the event loop never awaits an operation.
    func handle(_ event: TapEvent) {
        tapRevision += 1
        switch event {
        case .needsRebuild(let key):
            guard isActive(key) else { return }
            enqueue(key) { await $0.runRebuild(key) }
        case .processesChanged(let key):
            guard isActive(key) else { return }
            enqueue(key) { await $0.runProcessUpdate(key) }
        case .appGone(let key):
            guard isActive(key) else { return }
            enqueue(key) { controller in
                await controller.tapManager.teardown(key)
                controller.clearTapFailure(key)
            }
        case .appAppeared(let key):
            guard isActive(key) else { return }
            enqueue(key) { await $0.runBuild(key) }
        }
    }

    /// A new app list: output tracking, then a build for every running app route that lacks its tap.
    func appsChanged(_ list: [AudioApp]) {
        audioApps = list
        let now = clock.now
        for key in runningKeys where key.isApp {
            updateOutputTracking(key, now: now)
        }
        retryMissingTaps()
    }

    /// The 2 s tick: notices a finished launch probe and retries missing taps.
    func retryTick() {
        noteProbeState()
        retryMissingTaps()
        updateRetryTimer()
    }

    private func isActive(_ key: RouteKey) -> Bool {
        settings.route(key) != nil && routeIDs[key] != nil
    }

    private func enqueue(_ key: RouteKey, _ operation: @escaping @MainActor (RoutesController) async -> Void) {
        let previous = chainTails[key]
        chainDepths[key, default: 0] += 1
        chainTails[key] = Task { [weak self] in
            await previous?.value
            guard let self else { return }
            await operation(self)
            self.operationFinished(key)
        }
    }

    private func operationFinished(_ key: RouteKey) {
        let depth = (chainDepths[key] ?? 1) - 1
        if depth > 0 {
            chainDepths[key] = depth
        } else {
            chainDepths[key] = nil
            chainTails[key] = nil
        }
        tapRevision += 1
    }

    private func register(_ key: RouteKey) {
        guard let bundleID = key.appBundleID else { return }
        tapManager.register(key: key, bundleID: bundleID, mute: preferences(for: key).appOutput)
    }

    /// Runs after any teardown already on the chain; skipped when the key was added again meanwhile.
    private func unregisterAfterPendingOperations(_ key: RouteKey) {
        guard key.isApp else { return }
        enqueue(key) { controller in
            if controller.settings.route(key) == nil {
                controller.tapManager.unregister(key: key)
            }
        }
    }

    private func effectiveMute(_ key: RouteKey) -> AppOutputBehavior {
        captureMissingRoutes.contains(key) ? .keepPlaying : preferences(for: key).appOutput
    }

    private func isTapping(_ key: RouteKey) -> Bool {
        if case .tapping = tapManager.state(for: key) { return true }
        return false
    }

    /// Sets the planned map on the engine route before the tap aggregate exists, then builds. Re-validates after
    /// every await; a route disabled meanwhile gets its teardown from the chain.
    private func runBuild(_ key: RouteKey) async {
        guard isActive(key), !isTapping(key) else { return }
        await tapManager.refresh()
        guard isActive(key), !isTapping(key) else { return }
        applyInputMap(inputMap(for: key), to: key)
        do throws(TapError) {
            try await tapManager.build(key: key, mute: effectiveMute(key))
        } catch {
            guard isActive(key) else { return }
            buildFailed(key, error)
            return
        }
        guard isActive(key) else { return }
        if let info = tapInfo(for: key) {
            applyInputMap(info.inputMap, to: key)
        }
        buildSucceeded(key)
    }

    private func runRebuild(_ key: RouteKey) async {
        guard isActive(key) else { return }
        await tapManager.teardown(key)
        await runBuild(key)
    }

    private func runProcessUpdate(_ key: RouteKey) async {
        guard isActive(key), isTapping(key) else { return }
        do throws(TapError) {
            try await tapManager.updateProcesses(key)
        } catch {
            guard isActive(key) else { return }
            // A tap with a stale process list is replaced: the retry builds it again.
            if error != .processGone, !captureMissingRoutes.contains(key) {
                routeMessages[key] = .tapFailed(error)
            }
            await tapManager.teardown(key)
        }
    }

    private func enqueueMuteUpdate(_ key: RouteKey) {
        enqueue(key) { controller in
            guard controller.isActive(key) else { return }
            do throws(TapError) {
                try await controller.tapManager.setMute(controller.effectiveMute(key), for: key)
            } catch {
                guard controller.isActive(key), !controller.captureMissingRoutes.contains(key) else { return }
                controller.routeMessages[key] = .tapFailed(error)
            }
        }
    }

    private func applyInputMap(_ map: InputChannelMap, to key: RouteKey) {
        guard let id = routeIDs[key], engineInputMaps[key] != map else { return }
        do {
            try engine.setInputMap(map, for: id)
            engineInputMaps[key] = map
        } catch {
            if error != .routeNotFound {
                routeMessages[key] = .engine(error)
            }
        }
    }

    private func buildSucceeded(_ key: RouteKey) {
        clearTapFailure(key)
        processGoneRoutes.remove(key)
        let now = clock.now
        if !captureMissingRoutes.contains(key) {
            captureTracks[key] = CaptureTrack(builtAt: now, signalCycles: stats(for: key).inputSignalCycles)
        }
        updateOutputTracking(key, now: now)
    }

    /// A failed re-run of the capture probe shows as the permission wait, an app that quit as waiting for it.
    private func buildFailed(_ key: RouteKey, _ error: TapError) {
        guard tapManager.captureProbe == .done, error != .serviceRestarted else { return }
        if error == .processGone {
            clearTapFailure(key)
            processGoneRoutes.insert(key)
            return
        }
        processGoneRoutes.remove(key)
        if !captureMissingRoutes.contains(key) {
            routeMessages[key] = .tapFailed(error)
        }
    }

    private func clearTapFailure(_ key: RouteKey) {
        if case .tapFailed = routeMessages[key] {
            routeMessages[key] = nil
        }
    }

    /// Only when the chain is idle, so a held build never gets a second one queued behind it.
    private func retryMissingTaps() {
        for key in runningKeys {
            guard let bundleID = key.appBundleID, isChainIdle(key), !isTapping(key), runningApp(bundleID: bundleID) != nil
            else { continue }
            enqueue(key) { await $0.runBuild(key) }
        }
    }

    private func updateRetryTimer() {
        let needed = started && (runningKeys.contains { $0.isApp } || tapManager.captureProbe == .pending)
        if needed, !retryScheduler.isRunning {
            retryScheduler.start(every: Self.tapRetryInterval) { [weak self] in
                self?.retryTick()
            }
        } else if !needed, retryScheduler.isRunning {
            retryScheduler.stop()
        }
    }

    /// The end of a pending probe (launch probe or a re-probe inside a build) starts the routes waiting for it.
    private func noteProbeState() {
        let state = tapManager.captureProbe
        guard state != seenProbeState else { return }
        let wasPending = seenProbeState == .pending
        seenProbeState = state
        tapRevision += 1
        if wasPending {
            startWaitingRoutes()
        }
    }

    private func updateOutputTracking(_ key: RouteKey, now: Date) {
        guard let bundleID = key.appBundleID else { return }
        if runningApp(bundleID: bundleID)?.isRunningOutput == true {
            if outputSince[key] == nil {
                outputSince[key] = now
            }
        } else {
            outputSince[key] = nil
        }
    }

    private func forgetAppRouteRun(_ key: RouteKey) {
        engineInputMaps[key] = nil
        captureTracks[key] = nil
        outputSince[key] = nil
        pausedAppRoutes.remove(key)
        processGoneRoutes.remove(key)
        if captureMissingRoutes.remove(key) != nil, case .captureMissing = routeMessages[key] {
            routeMessages[key] = nil
        }
    }

    /// Paused-app status and the audio capture heuristic of one running app route at one poll.
    private func evaluateAppRoute(_ key: RouteKey, stats: RouteStats, previous: RouteStats?, now: Date) {
        guard let bundleID = key.appBundleID else { return }
        updateOutputTracking(key, now: now)
        let app = runningApp(bundleID: bundleID)
        let runsOutput = app?.isRunningOutput == true
        let callbacksGrew = stats.inputCallbacks > (previous?.inputCallbacks ?? 0)
        if stats.state.isActive, !callbacksGrew, !runsOutput {
            pausedAppRoutes.insert(key)
        } else {
            pausedAppRoutes.remove(key)
        }

        guard var track = captureTracks[key] else { return }
        defer { captureTracks[key] = track }
        if stats.inputSignalCycles > track.signalCycles {
            track.signalCycles = stats.inputSignalCycles
            track.signalSeen = true
            track.hintAt = nil
            if captureMissingRoutes.remove(key) != nil {
                if case .captureMissing = routeMessages[key] {
                    routeMessages[key] = nil
                }
                enqueueMuteUpdate(key)
            }
            return
        }
        if captureMissingRoutes.contains(key) {
            let since = track.lastCaptureRebuild ?? track.hintAt ?? now
            if now.timeIntervalSince(since) >= Self.captureRebuildInterval - Self.timeTolerance, isChainIdle(key), app != nil {
                track.lastCaptureRebuild = now
                enqueue(key) { await $0.runRebuild(key) }
            }
            return
        }
        guard !track.signalSeen, stats.state == .running, callbacksGrew, isTapping(key), let outputStart = outputSince[key]
        else { return }
        let windowStart = max(track.builtAt, outputStart)
        guard now.timeIntervalSince(windowStart) >= Self.captureHintDelay - Self.timeTolerance else { return }
        track.hintAt = now
        track.lastCaptureRebuild = nil
        captureMissingRoutes.insert(key)
        routeMessages[key] = .captureMissing(app: displayName(uid: key.inputUID))
        enqueueMuteUpdate(key)
    }

    // MARK: Helpers

    private func definition(for key: RouteKey) -> RouteDefinition {
        RouteDefinition(key: key, inputName: deviceName(uid: key.inputUID), outputName: deviceName(uid: key.outputUID))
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
