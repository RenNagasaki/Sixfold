import Foundation
import SixfoldKit

enum Fixtures {
    static let loopback = AudioDevice(id: 10, uid: "loopback", name: "Loopback 6ch", inputChannels: 6, outputChannels: 6, nominalRate: 48000)
    static let usb = AudioDevice(id: 20, uid: "usb", name: "USB Interface", inputChannels: 2, outputChannels: 8, nominalRate: 48000)
    static let builtin = AudioDevice(id: 30, uid: "builtin", name: "Built-in Speakers", inputChannels: 0, outputChannels: 2, nominalRate: 48000)
    static let hdmi = AudioDevice(id: 40, uid: "hdmi", name: "HDMI", inputChannels: 0, outputChannels: 8, nominalRate: 48000)
    static let all = [builtin, hdmi, loopback, usb]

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

/// Implements the C API semantics table of the M1 plan.
@MainActor
final class FakeEngine: RouteEngine {
    private(set) var state: RouteState = .idle
    private(set) var startCalls: [RouteConfig] = []
    private(set) var stopCalls = 0
    private(set) var intensity: Float = 0.5
    private(set) var smallSpeakers: SpeakerMask = []
    private(set) var crossoverHz: Float = 80
    private(set) var lfeGainDb: Float = 0
    private(set) var testTone: OutputChannel?
    private(set) var mode: RouteMode = .auto
    private(set) var detectHold: Float = 10
    private(set) var modeCalls: [RouteMode] = []
    private(set) var detectHoldCalls: [Float] = []
    var startError: EngineError?
    var routeStats = RouteStats()
    var routeMeters = RouteMeters()

    func start(_ config: RouteConfig) throws(EngineError) {
        startCalls.append(config)
        if state.isActive {
            throw .alreadyRunning
        }
        state = .idle
        guard (0...1).contains(config.intensity), (40...200).contains(config.crossoverHz),
              (-20...10).contains(config.lfeGainDb), (0...20).contains(config.safetyMs),
              (5...60).contains(config.detectHoldSec), config.inputDevice != config.outputDevice
        else {
            throw .invalidArgument
        }
        if let startError {
            throw startError
        }
        state = .priming
        intensity = config.intensity
        smallSpeakers = config.smallSpeakers
        crossoverHz = config.crossoverHz
        lfeGainDb = config.lfeGainDb
        mode = config.mode
        detectHold = config.detectHoldSec
        testTone = nil
    }

    func stop() throws(EngineError) {
        stopCalls += 1
        guard state != .idle else { throw .notRunning }
        state = .idle
        testTone = nil
    }

    func setIntensity(_ intensity: Float) throws(EngineError) {
        guard (0...1).contains(intensity) else { throw .invalidArgument }
        self.intensity = intensity
    }

    func setBassManagement(smallSpeakers: SpeakerMask, crossoverHz: Float, lfeGainDb: Float) throws(EngineError) {
        guard (40...200).contains(crossoverHz), (-20...10).contains(lfeGainDb) else { throw .invalidArgument }
        self.smallSpeakers = smallSpeakers
        self.crossoverHz = crossoverHz
        self.lfeGainDb = lfeGainDb
    }

    func setTestTone(_ channel: OutputChannel?) throws(EngineError) {
        testTone = channel
    }

    func setMode(_ mode: RouteMode) throws(EngineError) {
        modeCalls.append(mode)
        self.mode = mode
    }

    func setDetectHold(_ seconds: Float) throws(EngineError) {
        detectHoldCalls.append(seconds)
        guard (5...60).contains(seconds) else { throw .invalidArgument }
        detectHold = seconds
    }

    func stats() throws(EngineError) -> RouteStats {
        guard state != .idle else { return RouteStats() }
        var stats = routeStats
        stats.state = state
        return stats
    }

    func meters() throws(EngineError) -> RouteMeters {
        state == .idle ? RouteMeters() : routeMeters
    }

    func simulate(_ state: RouteState) {
        self.state = state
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
    let store: UserDefaultsRouteSettingsStore
    let soakLogger: CsvSoakLogger

    init() {
        store = UserDefaultsRouteSettingsStore(defaults: environment.defaults)
        soakLogger = CsvSoakLogger(directory: environment.directory, clock: clock)
    }

    func makeModel(l10n: L10n = Fixtures.english) -> MenuViewModel {
        MenuViewModel(
            catalog: catalog,
            engine: engine,
            permission: permission,
            settings: store,
            soakLogger: soakLogger,
            meterScheduler: meterScheduler,
            statsScheduler: statsScheduler,
            clock: clock,
            activity: activity,
            l10n: l10n
        )
    }

    func makeSelectedModel() -> MenuViewModel {
        let model = makeModel()
        model.selectInput(uid: Fixtures.loopback.uid)
        model.selectOutput(uid: Fixtures.usb.uid)
        return model
    }

    func tick(seconds: Int) {
        for _ in 0..<seconds {
            clock.advance(1)
            statsScheduler.fire()
        }
    }
}
