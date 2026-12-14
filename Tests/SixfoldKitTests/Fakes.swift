import CoreAudio
import Foundation
import SixfoldKit

enum Fixtures {
    static let loopback = AudioDevice(id: 10, uid: "loopback", name: "Loopback 6ch", inputChannels: 6, outputChannels: 6, nominalRate: 48000)
    static let usb = AudioDevice(id: 20, uid: "usb", name: "USB Interface", inputChannels: 2, outputChannels: 8, nominalRate: 48000)
    static let builtin = AudioDevice(id: 30, uid: "builtin", name: "Built-in Speakers", inputChannels: 0, outputChannels: 2, nominalRate: 48000)
    static let hdmi = AudioDevice(id: 40, uid: "hdmi", name: "HDMI", inputChannels: 0, outputChannels: 8, nominalRate: 48000)
    static let all = [builtin, hdmi, loopback, usb]

    static let loopbackToUsb = RouteKey(inputUID: "loopback", outputUID: "usb")
    static let loopbackToHdmi = RouteKey(inputUID: "loopback", outputUID: "hdmi")
    static let usbToHdmi = RouteKey(inputUID: "usb", outputUID: "hdmi")
    static let usbToUsb = RouteKey(inputUID: "usb", outputUID: "usb")

    static func inputDevice(uid: String, channels: Int, id: UInt32 = 50) -> AudioDevice {
        AudioDevice(id: id, uid: uid, name: uid, inputChannels: channels, outputChannels: 0, nominalRate: 48000)
    }

    static let english = L10n(language: "en", locale: Locale(identifier: "en_US_POSIX"))
    static let german = L10n(language: "de", locale: Locale(identifier: "de_DE"))

    static func utc(_ text: String) -> Date {
        let formatter = ISO8601DateFormatter()
        return formatter.date(from: text)!
    }
}

@MainActor
final class FakeCatalog: AudioDeviceCatalog {
    var devices: [AudioDevice]
    private var pending: [[AudioDevice]] = []

    init(devices: [AudioDevice]) {
        self.devices = devices
    }

    func publish(_ list: [AudioDevice]) {
        devices = list
        pending.append(list)
    }

    /// Yields every published list once and then finishes, so a consumer loop returns.
    var changes: AsyncStream<[AudioDevice]> {
        let lists = pending
        pending = []
        return AsyncStream { continuation in
            for list in lists {
                continuation.yield(list)
            }
            continuation.finish()
        }
    }
}

/// Implements the route contract of `sixfold_engine.h` (validation, duplicate key, 8 per output, map conflict,
/// unknown ids and outputs) without devices; new routes report PRIMING until a test sets their stats.
/// With a `CallLog` it appends `addRoute input=<uid> output=<uid>`, `removeRoute id=<id>` and
/// `setInputMap id=<id> map=[0, 1, -, ...]` (unwired roles as `-`).
@MainActor
final class FakeEngine: RouteEngine {
    struct Added: Equatable {
        var config: RouteConfig
        var inputUID: String
        var outputUID: String
    }

    struct Bass: Equatable {
        var smallSpeakers: SpeakerMask
        var crossoverHz: Float
        var lfeGainDb: Float
    }

    struct Calibration: Equatable {
        var trimDb: [Float]
        var delayMs: [Float]
    }

    private(set) var addCalls: [Added] = []
    private(set) var removeCalls: [RouteID] = []
    private(set) var routes: [RouteID: Added] = [:]
    private(set) var setterCalls: [String] = []
    private(set) var statsReads: [RouteID] = []
    private(set) var outputStatsReads: [String] = []
    private(set) var bass: [String: Bass] = [:]
    private(set) var testTones: [String: OutputChannel] = [:]
    private(set) var calibration: [String: Calibration] = [:]
    private(set) var inputMapCalls: [String] = []
    let log: CallLog?
    var addError: EngineError?
    var stats: [RouteID: RouteStats] = [:]
    var outputStatsByUID: [String: OutputStats] = [:]
    var meters: [RouteID: RouteMeters] = [:]
    var outputMetersByUID: [String: OutputMeters] = [:]
    private var nextID: UInt32 = 1

    init(log: CallLog? = nil) {
        self.log = log
    }

    static func describe(_ map: InputChannelMap) -> String {
        "[" + map.channels.map { $0.map(String.init) ?? "-" }.joined(separator: ", ") + "]"
    }

    func addRoute(_ config: RouteConfig, inputUID: String, outputUID: String) throws(EngineError) -> RouteID {
        log?.append("addRoute input=\(inputUID) output=\(outputUID)")
        let added = Added(config: config, inputUID: inputUID, outputUID: outputUID)
        addCalls.append(added)
        guard !inputUID.isEmpty, !outputUID.isEmpty, (0...1).contains(config.intensity),
              (40...200).contains(config.crossoverHz), (-20...10).contains(config.lfeGainDb),
              (0...20).contains(config.safetyMs), (5...60).contains(config.detectHoldSec)
        else { throw .invalidArgument }
        let onOutput = routes.values.filter { $0.outputUID == outputUID }
        if onOutput.contains(where: { $0.inputUID == inputUID }) { throw .duplicateRoute }
        if onOutput.count >= 8 { throw .tooManyRoutes }
        if let other = onOutput.first, other.config.outputMap != config.outputMap { throw .outputMapConflict }
        if let addError { throw addError }
        let id = RouteID(rawValue: nextID)
        nextID += 1
        routes[id] = added
        if onOutput.isEmpty {
            bass[outputUID] = Bass(smallSpeakers: config.smallSpeakers, crossoverHz: config.crossoverHz, lfeGainDb: config.lfeGainDb)
            testTones[outputUID] = nil
            calibration[outputUID] = Calibration(trimDb: config.channelTrimDb, delayMs: config.channelDelayMs)
        }
        return id
    }

    func removeRoute(_ route: RouteID) throws(EngineError) {
        log?.append("removeRoute id=\(route)")
        removeCalls.append(route)
        guard let removed = routes.removeValue(forKey: route) else { throw .routeNotFound }
        if !routes.values.contains(where: { $0.outputUID == removed.outputUID }) {
            bass[removed.outputUID] = nil
            testTones[removed.outputUID] = nil
            calibration[removed.outputUID] = nil
        }
    }

    func setIntensity(_ intensity: Float, for route: RouteID) throws(EngineError) {
        setterCalls.append("intensity \(route) \(intensity)")
        guard routes[route] != nil else { throw .routeNotFound }
        guard (0...1).contains(intensity) else { throw .invalidArgument }
    }

    func setMode(_ mode: RouteMode, for route: RouteID) throws(EngineError) {
        setterCalls.append("mode \(route) \(mode)")
        guard routes[route] != nil else { throw .routeNotFound }
    }

    func setDetectHold(_ seconds: Float, for route: RouteID) throws(EngineError) {
        setterCalls.append("hold \(route) \(seconds)")
        guard routes[route] != nil else { throw .routeNotFound }
        guard (5...60).contains(seconds) else { throw .invalidArgument }
    }

    func setInputMap(_ map: InputChannelMap, for route: RouteID) throws(EngineError) {
        let call = "setInputMap id=\(route) map=\(Self.describe(map))"
        log?.append(call)
        inputMapCalls.append(call)
        guard routes[route] != nil else { throw .routeNotFound }
        routes[route]?.config.inputMap = map
    }

    func setBassManagement(outputUID: String, smallSpeakers: SpeakerMask, crossoverHz: Float, lfeGainDb: Float) throws(EngineError) {
        setterCalls.append("bass \(outputUID) \(smallSpeakers.rawValue) \(crossoverHz) \(lfeGainDb)")
        guard routes.values.contains(where: { $0.outputUID == outputUID }) else { throw .routeNotFound }
        guard (40...200).contains(crossoverHz), (-20...10).contains(lfeGainDb) else { throw .invalidArgument }
        bass[outputUID] = Bass(smallSpeakers: smallSpeakers, crossoverHz: crossoverHz, lfeGainDb: lfeGainDb)
    }

    func setTestTone(outputUID: String, _ channel: OutputChannel?) throws(EngineError) {
        setterCalls.append("tone \(outputUID) \(channel.map { String($0.rawValue) } ?? "off")")
        guard routes.values.contains(where: { $0.outputUID == outputUID }) else { throw .routeNotFound }
        testTones[outputUID] = channel
    }

    func setCalibration(outputUID: String, trimDb: [Float], delayMs: [Float]) throws(EngineError) {
        setterCalls.append("calibration \(outputUID) \(trimDb) \(delayMs)")
        guard trimDb.count == 6, delayMs.count == 6,
              trimDb.allSatisfy({ (-12...12).contains($0) }), delayMs.allSatisfy({ (0...30).contains($0) })
        else { throw .invalidArgument }
        guard routes.values.contains(where: { $0.outputUID == outputUID }) else { throw .routeNotFound }
        calibration[outputUID] = Calibration(trimDb: trimDb, delayMs: delayMs)
    }

    func routeStats(_ route: RouteID) throws(EngineError) -> RouteStats {
        statsReads.append(route)
        guard routes[route] != nil else { throw .routeNotFound }
        if let stats = stats[route] {
            return stats
        }
        var priming = RouteStats()
        priming.state = .priming
        return priming
    }

    func routeMeters(_ route: RouteID) throws(EngineError) -> RouteMeters {
        guard routes[route] != nil else { throw .routeNotFound }
        return meters[route] ?? RouteMeters()
    }

    func outputStats(outputUID: String) throws(EngineError) -> OutputStats {
        outputStatsReads.append(outputUID)
        guard routes.values.contains(where: { $0.outputUID == outputUID }) else { throw .routeNotFound }
        return outputStatsByUID[outputUID] ?? OutputStats()
    }

    func outputMeters(outputUID: String) throws(EngineError) -> OutputMeters {
        guard routes.values.contains(where: { $0.outputUID == outputUID }) else { throw .routeNotFound }
        return outputMetersByUID[outputUID] ?? OutputMeters()
    }

    /// App routes are found by their tap aggregate UID.
    func id(of key: RouteKey) -> RouteID? {
        let inputUID = key.appBundleID.map { TapAggregateUID.route(bundleID: $0, outputUID: key.outputUID) } ?? key.inputUID
        return routes.first { $0.value.inputUID == inputUID && $0.value.outputUID == key.outputUID }?.key
    }

    func setState(_ state: RouteState, for key: RouteKey, change: (inout RouteStats) -> Void = { _ in }) {
        guard let id = id(of: key) else { return }
        var stats = stats[id] ?? RouteStats()
        stats.state = state
        change(&stats)
        self.stats[id] = stats
    }
}

/// With `holdsRequests` a request stays in flight until `releaseRequests()`.
@MainActor
final class FakePermission: MicrophonePermission {
    var status: MicrophonePermissionStatus
    var grantsRequest = true
    var holdsRequests = false
    /// The prompt was dismissed: the request returns without a grant and the status stays undetermined.
    var leavesUndetermined = false
    private(set) var requestCount = 0
    private var held: [CheckedContinuation<Void, Never>] = []

    init(_ status: MicrophonePermissionStatus) {
        self.status = status
    }

    func request() async -> Bool {
        requestCount += 1
        if holdsRequests {
            await withCheckedContinuation { held.append($0) }
        }
        if leavesUndetermined {
            return false
        }
        status = grantsRequest ? .granted : .denied
        return grantsRequest
    }

    var pendingRequests: Int { held.count }

    func releaseRequests() {
        let continuations = held
        held = []
        for continuation in continuations {
            continuation.resume()
        }
    }
}

@MainActor
final class FakeScheduler: RepeatingScheduler {
    private(set) var interval: TimeInterval?
    private var action: (@MainActor @Sendable () -> Void)?

    var isRunning: Bool { action != nil }

    func start(every interval: TimeInterval, _ action: @escaping @MainActor @Sendable () -> Void) {
        self.interval = interval
        self.action = action
    }

    func stop() {
        action = nil
    }

    func fire() {
        action?()
    }
}

@MainActor
final class FakeClock: WallClock {
    var now: Date

    init(_ now: Date) {
        self.now = now
    }

    func advance(_ seconds: TimeInterval) {
        now = now.addingTimeInterval(seconds)
    }
}

@MainActor
final class FakeActivity: ActivityGuard {
    private(set) var isHeld = false

    func begin() {
        isHeld = true
    }

    func end() {
        isHeld = false
    }
}

/// Real UserDefaults suite and temp directory, removed when the test releases it.
final class TestEnvironment {
    let suiteName = "sixfold-test-\(UUID().uuidString)"
    let directory = FileManager.default.temporaryDirectory.appendingPathComponent("sixfold-test-\(UUID().uuidString)")
    let defaults: UserDefaults

    init() {
        defaults = UserDefaults(suiteName: suiteName)!
    }

    deinit {
        defaults.removePersistentDomain(forName: suiteName)
        try? FileManager.default.removeItem(at: directory)
    }
}

/// Forwards to a real manager and appends `manager.<call> <key>` to the `CallLog`, so tests see the controller's
/// manager calls (register, unregister, build with its mute, teardown, setMute, updateProcesses) in order.
@MainActor
final class LoggingTapManager: ProcessTapManager {
    let inner: ProcessTapManager
    let log: CallLog

    init(_ inner: ProcessTapManager, log: CallLog) {
        self.inner = inner
        self.log = log
    }

    var captureProbe: CaptureProbeState { inner.captureProbe }
    var events: AsyncStream<TapEvent> { inner.events }

    func register(key: RouteKey, bundleID: String, mute: AppOutputBehavior) {
        log.append("manager.register \(key) mute=\(mute.rawValue)")
        inner.register(key: key, bundleID: bundleID, mute: mute)
    }

    func unregister(key: RouteKey) {
        log.append("manager.unregister \(key)")
        inner.unregister(key: key)
    }

    func build(key: RouteKey, mute: AppOutputBehavior?) async throws(TapError) {
        log.append("manager.build \(key) mute=\(mute?.rawValue ?? "registered")")
        try await inner.build(key: key, mute: mute)
    }

    func teardown(_ key: RouteKey) async {
        log.append("manager.teardown \(key)")
        await inner.teardown(key)
    }

    func updateProcesses(_ key: RouteKey) async throws(TapError) {
        log.append("manager.updateProcesses \(key)")
        try await inner.updateProcesses(key)
    }

    func setMute(_ mute: AppOutputBehavior, for key: RouteKey) async throws(TapError) {
        log.append("manager.setMute \(key) mute=\(mute.rawValue)")
        try await inner.setMute(mute, for: key)
    }

    func startCaptureProbe() -> Task<Void, Never>? { inner.startCaptureProbe() }
    func tapAggregateUID(for key: RouteKey) -> String? { inner.tapAggregateUID(for: key) }
    func state(for key: RouteKey) -> TapState? { inner.state(for: key) }
    func plannedInputMap(for key: RouteKey) -> InputChannelMap? { inner.plannedInputMap(for: key) }
    func refresh() async { await inner.refresh() }
    func stopObserving() { inner.stopObserving() }
}

enum AppFixtures {
    static let stereoLabels: [AudioChannelLabel] = [kAudioChannelLabel_Left, kAudioChannelLabel_Right]
    static let surroundLabels: [AudioChannelLabel] = [
        kAudioChannelLabel_Left, kAudioChannelLabel_Right, kAudioChannelLabel_Center,
        kAudioChannelLabel_LFEScreen, kAudioChannelLabel_LeftSurround, kAudioChannelLabel_RightSurround,
    ]
    /// Output streams the tap system reads: built-in stereo, the USB interface as labelled 5.1, HDMI unlabelled.
    static let tapDevices: [String: FakeProcessTapSystem.Device] = [
        "builtin": .init(channels: 2, layout: stereoLabels),
        "usb": .init(channels: 6, layout: surroundLabels),
        "hdmi": .init(channels: 8, layout: []),
    ]

    static let spotifyID = "com.spotify.client"
    static let safariID = "com.apple.Safari"
    static let spotifyToUsb = RouteKey.app(bundleID: spotifyID, outputUID: "usb")
    static let spotifyToHdmi = RouteKey.app(bundleID: spotifyID, outputUID: "hdmi")
    static let safariToHdmi = RouteKey.app(bundleID: safariID, outputUID: "hdmi")
    static let spotifyAggregate = "sixfold.apptap:com.spotify.client|usb"
    static let safariAggregate = "sixfold.apptap:com.apple.Safari|hdmi"
    static let stereoMap = InputChannelMap(left: 0, right: 1)
    static let surroundMap = InputChannelMap.contiguous(from: 0, channelCount: 6)

    static func spotify(processes: [AudioObjectID] = [21, 22], playingOn devices: [String] = ["builtin"]) -> AudioApp {
        AudioApp(
            bundleID: spotifyID,
            name: "Spotify",
            bundleURL: URL(fileURLWithPath: "/Applications/Spotify.app"),
            processObjectIDs: processes,
            isRunningOutput: !devices.isEmpty,
            outputDeviceUIDs: devices
        )
    }

    static func safari(processes: [AudioObjectID] = [31, 32], playingOn devices: [String] = ["hdmi"]) -> AudioApp {
        AudioApp(
            bundleID: safariID,
            name: "Safari",
            bundleURL: URL(fileURLWithPath: "/Applications/Safari.app"),
            processObjectIDs: processes,
            isRunningOutput: !devices.isEmpty,
            outputDeviceUIDs: devices
        )
    }
}

@MainActor
final class FakeAppLocator: AppLocator {
    var urls: [String: URL] = [:]

    func applicationURL(bundleID: String) -> URL? {
        urls[bundleID]
    }
}

struct FakeLoginItemFailure: Error {}

@MainActor
final class FakeLoginItem: LoginItem {
    var status: LoginItemStatus
    var registerFails = false
    var unregisterFails = false
    private(set) var registerCalls = 0
    private(set) var unregisterCalls = 0
    private(set) var settingsOpened = 0

    init(status: LoginItemStatus) {
        self.status = status
    }

    func register() throws {
        registerCalls += 1
        if registerFails { throw FakeLoginItemFailure() }
        status = .enabled
    }

    func unregister() throws {
        unregisterCalls += 1
        if unregisterFails { throw FakeLoginItemFailure() }
        status = .disabled
    }

    func openSystemSettings() {
        settingsOpened += 1
    }
}

@MainActor
final class Harness {
    let environment = TestEnvironment()
    let log = CallLog()
    let catalog = FakeCatalog(devices: Fixtures.all)
    let engine: FakeEngine
    let appCatalog: FakeAppProcessCatalog
    let tapSystem: FakeProcessTapSystem
    let tapScheduler = FakeOneShotScheduler()
    let retryScheduler = FakeScheduler()
    let appLocator = FakeAppLocator()
    let permission = FakePermission(.granted)
    let meterScheduler = FakeScheduler()
    let statsScheduler = FakeScheduler()
    let clock = FakeClock(Fixtures.utc("2026-12-09T10:00:00Z"))
    let activity = FakeActivity()
    let loginItem = FakeLoginItem(status: .disabled)
    let autostart: AutostartModel
    let soakLogger: CsvSoakLogger
    let tapManager: LoggingTapManager
    var appRoutesSupported = true
    private(set) lazy var controller = makeController()

    init(apps: [AudioApp] = []) {
        soakLogger = CsvSoakLogger(directory: environment.directory, clock: clock)
        autostart = AutostartModel(loginItem: loginItem)
        engine = FakeEngine(log: log)
        appCatalog = FakeAppProcessCatalog(apps: apps)
        tapSystem = FakeProcessTapSystem(log: log, devices: AppFixtures.tapDevices, defaultOutput: "builtin")
        tapManager = LoggingTapManager(
            CoreProcessTapManager(catalog: appCatalog, tapSystem: tapSystem, scheduler: tapScheduler, clock: clock),
            log: log
        )
    }

    /// A new controller over the same defaults, as after an app restart.
    func makeController() -> RoutesController {
        RoutesController(
            engine: engine,
            catalog: catalog,
            permission: permission,
            store: UserDefaultsSettingsStore(defaults: environment.defaults),
            soakLogger: soakLogger,
            statsScheduler: statsScheduler,
            meterScheduler: meterScheduler,
            clock: clock,
            activity: activity,
            appCatalog: appCatalog,
            tapManager: tapManager,
            retryScheduler: retryScheduler,
            appRoutesSupported: appRoutesSupported
        )
    }

    func makeMenu(l10n: L10n = Fixtures.english) -> MenuModel {
        MenuModel(controller: controller, autostart: autostart, l10n: l10n)
    }

    func makeWindow(l10n: L10n = Fixtures.english) -> SettingsWindowModel {
        SettingsWindowModel(controller: controller, autostart: autostart, l10n: l10n, appLocator: appLocator, ownBundleID: "dev.sixfold.Sixfold")
    }

    func addRoutes(_ keys: RouteKey...) {
        for key in keys {
            controller.addRoute(inputUID: key.inputUID, outputUID: key.outputUID)
        }
    }

    func enable(_ keys: RouteKey...) async {
        for key in keys {
            await controller.enable(key)
        }
    }

    func tick(seconds: Int) {
        for _ in 0..<seconds {
            clock.advance(1)
            statsScheduler.fire()
        }
    }
}
