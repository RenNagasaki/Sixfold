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

    private(set) var addCalls: [Added] = []
    private(set) var removeCalls: [RouteID] = []
    private(set) var routes: [RouteID: Added] = [:]
    private(set) var setterCalls: [String] = []
    private(set) var statsReads: [RouteID] = []
    private(set) var outputStatsReads: [String] = []
    private(set) var bass: [String: Bass] = [:]
    private(set) var testTones: [String: OutputChannel] = [:]
    var addError: EngineError?
    var stats: [RouteID: RouteStats] = [:]
    var outputStatsByUID: [String: OutputStats] = [:]
    var meters: [RouteID: RouteMeters] = [:]
    var outputMetersByUID: [String: OutputMeters] = [:]
    private var nextID: UInt32 = 1

    func addRoute(_ config: RouteConfig, inputUID: String, outputUID: String) throws(EngineError) -> RouteID {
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
        }
        return id
    }

    func removeRoute(_ route: RouteID) throws(EngineError) {
        removeCalls.append(route)
        guard let removed = routes.removeValue(forKey: route) else { throw .routeNotFound }
        if !routes.values.contains(where: { $0.outputUID == removed.outputUID }) {
            bass[removed.outputUID] = nil
            testTones[removed.outputUID] = nil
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

    func id(of key: RouteKey) -> RouteID? {
        routes.first { $0.value.inputUID == key.inputUID && $0.value.outputUID == key.outputUID }?.key
    }

    func setState(_ state: RouteState, for key: RouteKey, change: (inout RouteStats) -> Void = { _ in }) {
        guard let id = id(of: key) else { return }
        var stats = stats[id] ?? RouteStats()
        stats.state = state
        change(&stats)
        self.stats[id] = stats
    }
}

@MainActor
final class FakePermission: MicrophonePermission {
    var status: MicrophonePermissionStatus
    var grantsRequest = true
    private(set) var requestCount = 0

    init(_ status: MicrophonePermissionStatus) {
        self.status = status
    }

    func request() async -> Bool {
        requestCount += 1
        status = grantsRequest ? .granted : .denied
        return grantsRequest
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

@MainActor
final class Harness {
    let environment = TestEnvironment()
    let catalog = FakeCatalog(devices: Fixtures.all)
    let engine = FakeEngine()
    let permission = FakePermission(.granted)
    let meterScheduler = FakeScheduler()
    let statsScheduler = FakeScheduler()
    let clock = FakeClock(Fixtures.utc("2026-12-09T10:00:00Z"))
    let activity = FakeActivity()
    let soakLogger: CsvSoakLogger
    private(set) lazy var controller = makeController()

    init() {
        soakLogger = CsvSoakLogger(directory: environment.directory, clock: clock)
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
            activity: activity
        )
    }

    func makeMenu(l10n: L10n = Fixtures.english) -> MenuModel {
        MenuModel(controller: controller, l10n: l10n)
    }

    func makeWindow(l10n: L10n = Fixtures.english) -> SettingsWindowModel {
        SettingsWindowModel(controller: controller, l10n: l10n)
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
