import Foundation
import Observation

public enum StatusMessage: Equatable, Sendable {
    case microphoneDenied
    case deviceUnavailable
    case routeStopped(RouteState)
    case engine(EngineError)
    case soakLogFailed
    case outputMap(OutputMapProblem)
    case inputMap(InputMapProblem)
}

public struct DeviceOption: Identifiable, Equatable, Sendable {
    public let id: String
    public let name: String
    public let isAvailable: Bool

    public init(id: String, name: String, isAvailable: Bool) {
        self.id = id
        self.name = name
        self.isAvailable = isAvailable
    }
}

public struct CounterRow: Identifiable, Equatable, Sendable {
    public let id: L10nKey
    public let label: String
    public let value: String
}

public struct MeterRow: Identifiable, Equatable, Sendable {
    public let id: String
    public let isInput: Bool
    public let shortLabel: String
    public let accessibilityLabel: String
    public let reading: MeterReading
    public let valueText: String
}

public struct SpeakerGroup: Identifiable, Equatable, Sendable {
    public let id: L10nKey
    public let mask: SpeakerMask
    public let label: String
}

@Observable
@MainActor
public final class MenuViewModel {
    public static let meterInterval: TimeInterval = 0.05
    public static let statsInterval: TimeInterval = 1
    public static let crossoverOptions: [Float] = [60, 80, 100, 120]

    public private(set) var inputOptions: [DeviceOption] = []
    public private(set) var outputOptions: [DeviceOption] = []
    public private(set) var selectedInputUID: String?
    public private(set) var selectedOutputUID: String?
    public private(set) var inputMap: InputChannelMap
    public private(set) var outputMap: OutputChannelMap
    public private(set) var mode: RouteMode
    public private(set) var detectHold: Float
    public private(set) var routeState: RouteState = .idle
    public private(set) var intensity: Float
    public private(set) var smallSpeakers: SpeakerMask
    public private(set) var crossoverHz: Float
    public private(set) var testTone: OutputChannel?
    public private(set) var stats = RouteStats()
    public private(set) var message: StatusMessage?
    public private(set) var soakLogURL: URL?
    public private(set) var inputMeters: [MeterReading] = Array(repeating: .silent, count: InputRole.allCases.count)
    public private(set) var outputMeters: [MeterReading] = Array(repeating: .silent, count: OutputChannel.allCases.count)

    public let l10n: L10n

    @ObservationIgnored private var devices: [AudioDevice] = []
    @ObservationIgnored private var lfeGainDb: Float
    @ObservationIgnored private var outputMaps: [String: OutputChannelMap]
    @ObservationIgnored private var inputMaps: [String: InputChannelMap]
    @ObservationIgnored private var modes: [String: RouteMode]
    @ObservationIgnored private var detectHolds: [String: Float]
    @ObservationIgnored private var inputHolds = Array(repeating: PeakHold(), count: InputRole.allCases.count)
    @ObservationIgnored private var outputHolds = Array(repeating: PeakHold(), count: OutputChannel.allCases.count)
    @ObservationIgnored private let catalog: AudioDeviceCatalog
    @ObservationIgnored private let engine: RouteEngine
    @ObservationIgnored private let permission: MicrophonePermission
    @ObservationIgnored private let settings: RouteSettingsStore
    @ObservationIgnored private let soakLogger: SoakLogger
    @ObservationIgnored private let meterScheduler: RepeatingScheduler
    @ObservationIgnored private let statsScheduler: RepeatingScheduler
    @ObservationIgnored private let clock: WallClock
    @ObservationIgnored private let activity: ActivityGuard

    public init(
        catalog: AudioDeviceCatalog,
        engine: RouteEngine,
        permission: MicrophonePermission,
        settings: RouteSettingsStore,
        soakLogger: SoakLogger,
        meterScheduler: RepeatingScheduler,
        statsScheduler: RepeatingScheduler,
        clock: WallClock,
        activity: ActivityGuard,
        l10n: L10n
    ) {
        self.catalog = catalog
        self.engine = engine
        self.permission = permission
        self.settings = settings
        self.soakLogger = soakLogger
        self.meterScheduler = meterScheduler
        self.statsScheduler = statsScheduler
        self.clock = clock
        self.activity = activity
        self.l10n = l10n
        let stored = settings.load()
        selectedInputUID = stored.inputDeviceUID
        selectedOutputUID = stored.outputDeviceUID
        intensity = stored.intensity
        smallSpeakers = stored.smallSpeakers
        crossoverHz = stored.crossoverHz
        lfeGainDb = stored.lfeGainDb
        outputMaps = stored.outputMaps
        outputMap = stored.outputMap(for: stored.outputDeviceUID)
        inputMaps = stored.inputMaps
        modes = stored.modes
        detectHolds = stored.detectHolds
        inputMap = stored.inputMap(for: stored.inputDeviceUID, inputChannels: nil)
        mode = stored.mode(for: stored.inputDeviceUID)
        detectHold = stored.detectHold(for: stored.inputDeviceUID)
        apply(devices: catalog.devices)
    }

    public var isRouteActive: Bool { routeState.isActive }

    public var canStart: Bool {
        !isRouteActive && selectedInputDevice != nil && selectedOutputDevice != nil
            && inputMapProblem == nil && outputMapProblem == nil
    }

    public var canEditInputMap: Bool {
        !isRouteActive && selectedInputDevice != nil
    }

    /// Nil while no input device is available; that case has its own hint.
    public var inputMapProblem: InputMapProblem? {
        selectedInputDevice.flatMap { inputMap.problem(inputChannels: $0.inputChannels) }
    }

    public var inputMapHint: String? {
        inputMapProblem.map { text(for: .inputMap($0)) }
    }

    public var inputFirstChannelOptions: [UInt32] {
        InputChannelMap.firstChannelOptions(inputChannels: selectedInputDevice?.inputChannels ?? 0)
    }

    /// The shortcut shows a start only when the map equals the contiguous wiring for this device.
    public var inputContiguousStart: UInt32? {
        guard let device = selectedInputDevice,
              let start = inputMap.contiguousStart(inputChannels: device.inputChannels),
              inputFirstChannelOptions.contains(start)
        else { return nil }
        return start
    }

    /// Device channels plus any mapped channel beyond the device, so every picker can show its value.
    public var inputChannelOptions: [UInt32] {
        let available = (0..<UInt32(selectedInputDevice?.inputChannels ?? 0)).map { $0 }
        return Array(Set(available).union(inputMap.channels.compactMap { $0 })).sorted()
    }

    public func inputChannelLabel(_ role: InputRole) -> String {
        l10n(.inputChannelFor, l10n(Self.longKey(role)))
    }

    public func shortName(_ role: InputRole) -> String {
        l10n(Self.shortKey(role))
    }

    public func modeLabel(_ mode: RouteMode) -> String {
        switch mode {
        case .auto: l10n(.modeAuto)
        case .upmix: l10n(.modeUpmix)
        case .passthrough: l10n(.modePassthrough)
        }
    }

    public var detectHoldText: String {
        l10n(.formatSeconds, l10n.number(Double(detectHold), fractionDigits: 0))
    }

    /// While the route runs: what arrives and what the route does with it; otherwise "Not running".
    public var statusLine: String {
        guard isRouteActive else { return l10n(.statusNotRunning) }
        let format: L10nKey = switch stats.inputFormat {
        case .none: .inputFormatNone
        case .stereo: .inputFormatStereo
        case .surround51: .inputFormat51
        case .surround71: .inputFormat71
        }
        let active: L10nKey = stats.activeMode == .passthrough ? .modePassthrough : .modeUpmix
        let setting: L10nKey = mode == .auto ? .statusSettingAuto : .statusSettingManual
        return l10n(.statusRunning, l10n(format), l10n(active), l10n(setting))
    }

    /// Bass management only acts on the upmix branch.
    public var bassManagementNote: String? {
        isRouteActive && stats.activeMode == .passthrough ? l10n(.bassUpmixOnly) : nil
    }

    public var canEditOutputMap: Bool {
        !isRouteActive && selectedOutputDevice != nil
    }

    /// Nil while no output device is available; that case has its own hint.
    public var outputMapProblem: OutputMapProblem? {
        selectedOutputDevice.flatMap { outputMap.problem(outputChannels: $0.outputChannels) }
    }

    public var outputMapHint: String? {
        outputMapProblem.map { text(for: .outputMap($0)) }
    }

    public var firstChannelOptions: [UInt32] {
        OutputChannelMap.firstChannelOptions(outputChannels: selectedOutputDevice?.outputChannels ?? 0)
    }

    /// Device channels plus any mapped channel beyond the device, so every picker can show its value.
    public var outputChannelOptions: [UInt32] {
        let available = (0..<UInt32(selectedOutputDevice?.outputChannels ?? 0)).map { $0 }
        return Array(Set(available).union(outputMap.channels)).sorted()
    }

    public func channelLabel(_ channel: UInt32) -> String {
        l10n.integer(UInt64(channel) + 1)
    }

    public func outputChannelLabel(_ role: OutputChannel) -> String {
        l10n(.outputChannelFor, l10n(Self.longKey(role)))
    }

    public var messageText: String? {
        message.map(text(for:))
    }

    public var soakLogPath: String? {
        soakLogURL.map { ($0.path as NSString).abbreviatingWithTildeInPath }
    }

    public var speakerGroups: [SpeakerGroup] {
        [
            SpeakerGroup(id: .smallMains, mask: .mains, label: l10n(.smallMains)),
            SpeakerGroup(id: .smallCenter, mask: .center, label: l10n(.smallCenter)),
            SpeakerGroup(id: .smallSurrounds, mask: .surrounds, label: l10n(.smallSurrounds)),
        ]
    }

    public func crossoverLabel(_ hz: Float) -> String {
        l10n(.formatHertz, l10n.number(Double(hz), fractionDigits: 0))
    }

    public var intensityText: String {
        l10n(.formatPercent, l10n.number(Double(intensity * 100), fractionDigits: 0))
    }

    public func shortName(_ channel: OutputChannel) -> String {
        l10n(Self.shortKey(channel))
    }

    public func testToneLabel(_ channel: OutputChannel) -> String {
        l10n(.testToneChannel, l10n(Self.longKey(channel)))
    }

    /// Input rows only for wired roles, then one row per output channel.
    public var meterRows: [MeterRow] {
        let inputs = inputMap.wiredRoles.map { role in
            meterRow(
                id: "in.\(role.rawValue)",
                isInput: true,
                shortLabel: l10n(Self.shortKey(role)),
                accessibilityLabel: l10n(.meterInput, l10n(Self.longKey(role))),
                reading: inputMeters[role.rawValue]
            )
        }
        let outputs = OutputChannel.allCases.map { channel in
            meterRow(
                id: "out.\(channel.rawValue)",
                isInput: false,
                shortLabel: l10n(Self.shortKey(channel)),
                accessibilityLabel: l10n(.meterOutput, l10n(Self.longKey(channel))),
                reading: outputMeters[channel.rawValue]
            )
        }
        return inputs + outputs
    }

    public var counters: [CounterRow] {
        let s = stats
        let unavailable = l10n(.valueUnavailable)
        let fill: String
        if s.inputRate > 0 {
            fill = l10n(
                .formatMillisecondsPair,
                l10n.number(s.fillFrames / s.inputRate * 1000, fractionDigits: 1),
                l10n.number(s.targetFillFrames / s.inputRate * 1000, fractionDigits: 1)
            )
        } else {
            fill = unavailable
        }
        return [
            CounterRow(id: .counterState, label: l10n(.counterState), value: l10n(Self.stateKey(routeState))),
            CounterRow(id: .counterFill, label: l10n(.counterFill), value: fill),
            CounterRow(id: .counterDrift, label: l10n(.counterDrift), value: l10n(.formatPpm, l10n.signedNumber(s.driftPpm, fractionDigits: 1))),
            CounterRow(id: .counterRatio, label: l10n(.counterRatio), value: l10n.number(s.ratio, fractionDigits: 6)),
            CounterRow(id: .counterUnderruns, label: l10n(.counterUnderruns), value: l10n.integer(s.underruns)),
            CounterRow(id: .counterOverruns, label: l10n(.counterOverruns), value: l10n.integer(s.overruns)),
            CounterRow(id: .counterExcessDiscards, label: l10n(.counterExcessDiscards), value: l10n.integer(s.excessDiscards)),
            CounterRow(
                id: .counterOverloads,
                label: l10n(.counterOverloads),
                value: l10n(.formatPair, l10n.integer(s.inputOverloads), l10n.integer(s.outputOverloads))
            ),
            CounterRow(id: .counterLatency, label: l10n(.counterLatency), value: l10n(.formatMilliseconds, l10n.number(s.internalLatencyMs, fractionDigits: 1))),
            CounterRow(
                id: .counterInputGaps,
                label: l10n(.counterInputGaps),
                value: gaps(s.inputDiscontinuities, frames: s.lastInputGapFrames, at: s.lastInputGapSec)
            ),
            CounterRow(
                id: .counterOutputGaps,
                label: l10n(.counterOutputGaps),
                value: gaps(s.outputDiscontinuities, frames: s.lastOutputGapFrames, at: s.lastOutputGapSec)
            ),
            CounterRow(id: .counterModeSwitches, label: l10n(.counterModeSwitches), value: l10n.integer(s.modeSwitches)),
            CounterRow(id: .counterSeamFades, label: l10n(.counterSeamFades), value: l10n.integer(s.inputSeamFades)),
            CounterRow(id: .counterSeamsSkipped, label: l10n(.counterSeamsSkipped), value: l10n.integer(s.inputSeamsSkipped)),
            CounterRow(id: .counterGapFades, label: l10n(.counterGapFades), value: l10n.integer(s.outputGapFades)),
        ]
    }

    private func gaps(_ count: UInt64, frames: Double, at seconds: Double) -> String {
        guard count > 0 else { return l10n.integer(count) }
        return l10n(
            .formatGaps,
            l10n.integer(count),
            l10n.signedNumber(frames, fractionDigits: 1),
            l10n.number(seconds, fractionDigits: 1)
        )
    }

    public func observeCatalogChanges() async {
        for await list in catalog.changes {
            apply(devices: list)
        }
    }

    public func selectInput(uid: String?) {
        selectedInputUID = uid
        if uid != nil, uid == selectedOutputUID {
            selectedOutputUID = nil
            outputMap = .identity
        }
        mode = uid.flatMap { modes[$0] } ?? RouteSettings.defaultMode
        detectHold = uid.flatMap { detectHolds[$0] } ?? RouteSettings.defaultDetectHold
        if case .inputMap = message {
            message = nil
        }
        rebuildOptions()
        persist()
    }

    public func selectOutput(uid: String?) {
        selectedOutputUID = uid
        outputMap = uid.flatMap { outputMaps[$0] } ?? .identity
        rebuildOptions()
        persist()
    }

    public func setFirstOutputChannel(_ first: UInt32) {
        updateOutputMap(.contiguous(from: first))
    }

    public func setOutputChannel(_ role: OutputChannel, to channel: UInt32) {
        var map = outputMap
        map[role] = channel
        updateOutputMap(map)
    }

    public func setFirstInputChannel(_ first: UInt32) {
        guard let device = selectedInputDevice else { return }
        updateInputMap(.contiguous(from: first, channelCount: device.inputChannels))
    }

    /// nil = not used; L and R cannot be unwired, so nil for them is ignored.
    public func setInputChannel(_ role: InputRole, to channel: UInt32?) {
        guard channel != nil || !role.isRequired else { return }
        var map = inputMap
        map[role] = channel
        updateInputMap(map)
    }

    public func setMode(_ value: RouteMode) {
        mode = value
        if let uid = selectedInputUID {
            modes[uid] = value
        }
        persist()
        perform { () throws(EngineError) in try engine.setMode(value) }
    }

    public func setDetectHold(_ seconds: Float) {
        detectHold = RouteSettings.clampedHold(seconds)
        if let uid = selectedInputUID {
            detectHolds[uid] = detectHold
        }
        persist()
        perform { () throws(EngineError) in try engine.setDetectHold(detectHold) }
    }

    public func setRouteActive(_ active: Bool) async {
        if active {
            await start()
        } else {
            stop()
        }
    }

    public func start() async {
        guard !isRouteActive else { return }
        message = nil
        switch permission.status {
        case .denied:
            message = .microphoneDenied
            return
        case .undetermined:
            guard await permission.request() else {
                message = .microphoneDenied
                return
            }
        case .granted:
            break
        }
        apply(devices: catalog.devices)
        guard let input = selectedInputDevice, let output = selectedOutputDevice else {
            message = .deviceUnavailable
            return
        }
        if let problem = inputMap.problem(inputChannels: input.inputChannels) {
            message = .inputMap(problem)
            return
        }
        if let problem = outputMap.problem(outputChannels: output.outputChannels) {
            message = .outputMap(problem)
            return
        }
        var config = RouteConfig.defaults
        config.inputDevice = input.id
        config.outputDevice = output.id
        config.inputMap = inputMap
        config.outputMap = outputMap.channels
        config.intensity = intensity
        config.smallSpeakers = smallSpeakers
        config.crossoverHz = crossoverHz
        config.lfeGainDb = lfeGainDb
        config.mode = mode
        config.detectHoldSec = detectHold
        do {
            try engine.start(config)
        } catch {
            message = .engine(error)
            return
        }
        routeState = .priming
        stats = RouteStats()
        testTone = nil
        activity.begin()
        statsScheduler.start(every: Self.statsInterval) { [weak self] in
            self?.pollStats()
        }
    }

    public func stop() {
        guard routeState != .idle else { return }
        do {
            try engine.stop()
        } catch {
            message = .engine(error)
        }
        endRoute()
    }

    public func shutdown() {
        stop()
        meterScheduler.stop()
        soakLogger.disable()
        soakLogURL = nil
    }

    public func pollStats() {
        let current: RouteStats
        do {
            current = try engine.stats()
        } catch {
            message = .engine(error)
            return
        }
        stats = current
        if current.state.isStopped {
            message = .routeStopped(current.state)
            try? engine.stop()
            endRoute()
            return
        }
        guard current.state.isActive else {
            endRoute()
            return
        }
        routeState = current.state
        if permission.status == .denied {
            message = .microphoneDenied
        }
        do {
            try soakLogger.record(current)
        } catch {
            soakLogger.disable()
            soakLogURL = nil
            message = .soakLogFailed
        }
    }

    public func setIntensity(_ value: Float) {
        intensity = min(max(value, RouteSettings.intensityRange.lowerBound), RouteSettings.intensityRange.upperBound)
        persist()
        perform { () throws(EngineError) in try engine.setIntensity(intensity) }
    }

    public func setSmall(_ group: SpeakerMask, isSmall: Bool) {
        if isSmall {
            smallSpeakers.formUnion(group)
        } else {
            smallSpeakers.subtract(group)
        }
        applyBassManagement()
    }

    public func setCrossover(_ hz: Float) {
        crossoverHz = hz
        applyBassManagement()
    }

    public func setTestTone(_ channel: OutputChannel?) {
        if perform({ () throws(EngineError) in try engine.setTestTone(channel) }) {
            testTone = channel
        }
    }

    public func setSoakLogging(_ enabled: Bool) {
        guard enabled else {
            soakLogger.disable()
            soakLogURL = nil
            return
        }
        let current = (try? engine.stats()) ?? stats
        do {
            soakLogURL = try soakLogger.enable(with: current)
        } catch {
            soakLogURL = nil
            message = .soakLogFailed
        }
    }

    public func setMenuVisible(_ visible: Bool) {
        if visible {
            meterScheduler.start(every: Self.meterInterval) { [weak self] in
                self?.pollMeters()
            }
        } else {
            meterScheduler.stop()
        }
    }

    public func pollMeters() {
        guard let meters = try? engine.meters() else { return }
        let now = clock.now
        inputMeters = (0..<inputHolds.count).map { i in
            reading(peak: meters.inputPeak[i], rms: meters.inputRms[i], hold: &inputHolds[i], now: now)
        }
        outputMeters = (0..<outputHolds.count).map { i in
            reading(peak: meters.outputPeak[i], rms: meters.outputRms[i], hold: &outputHolds[i], now: now)
        }
    }

    private var selectedInputDevice: AudioDevice? {
        devices.first { $0.uid == selectedInputUID && $0.inputChannels > 0 }
    }

    private var selectedOutputDevice: AudioDevice? {
        devices.first {
            $0.uid == selectedOutputUID && $0.uid != selectedInputUID && $0.outputChannels >= OutputChannel.allCases.count
        }
    }

    private func apply(devices list: [AudioDevice]) {
        devices = list
        rebuildOptions()
    }

    private func rebuildOptions() {
        let inputs = devices.filter { $0.inputChannels > 0 }
        let outputs = devices.filter { $0.outputChannels >= OutputChannel.allCases.count && $0.uid != selectedInputUID }
        inputOptions = options(inputs, selected: selectedInputUID)
        outputOptions = options(outputs, selected: selectedOutputUID)
        inputMap = selectedInputUID.flatMap { inputMaps[$0] }
            ?? .defaultMap(inputChannels: selectedInputDevice?.inputChannels)
    }

    private func options(_ list: [AudioDevice], selected: String?) -> [DeviceOption] {
        var result = list.map { DeviceOption(id: $0.uid, name: $0.name, isAvailable: true) }
        if let selected, !list.contains(where: { $0.uid == selected }) {
            result.append(DeviceOption(id: selected, name: l10n(.deviceMissing), isAvailable: false))
        }
        return result
    }

    private func updateOutputMap(_ map: OutputChannelMap) {
        guard canEditOutputMap, let uid = selectedOutputUID else { return }
        outputMap = map
        outputMaps[uid] = map
        if case .outputMap = message {
            message = nil
        }
        persist()
    }

    private func updateInputMap(_ map: InputChannelMap) {
        guard canEditInputMap, let uid = selectedInputUID else { return }
        inputMap = map
        inputMaps[uid] = map
        if case .inputMap = message {
            message = nil
        }
        persist()
    }

    private func endRoute() {
        routeState = .idle
        testTone = nil
        statsScheduler.stop()
        activity.end()
    }

    private func applyBassManagement() {
        persist()
        perform { () throws(EngineError) in try engine.setBassManagement(smallSpeakers: smallSpeakers, crossoverHz: crossoverHz, lfeGainDb: lfeGainDb) }
    }

    @discardableResult
    private func perform(_ call: () throws(EngineError) -> Void) -> Bool {
        do {
            try call()
            message = nil
            return true
        } catch {
            message = .engine(error)
            return false
        }
    }

    private func persist() {
        settings.save(
            RouteSettings(
                inputDeviceUID: selectedInputUID,
                outputDeviceUID: selectedOutputUID,
                intensity: intensity,
                smallSpeakers: smallSpeakers,
                crossoverHz: crossoverHz,
                lfeGainDb: lfeGainDb,
                outputMaps: outputMaps,
                inputMaps: inputMaps,
                modes: modes,
                detectHolds: detectHolds
            )
        )
    }

    private func reading(peak: Float, rms: Float, hold: inout PeakHold, now: Date) -> MeterReading {
        let peakDb = MeterReading.dbfs(peak)
        return MeterReading(rmsDb: MeterReading.dbfs(rms), peakDb: peakDb, holdDb: hold.update(peakDb: peakDb, at: now))
    }

    private func meterRow(id: String, isInput: Bool, shortLabel: String, accessibilityLabel: String, reading: MeterReading) -> MeterRow {
        MeterRow(
            id: id,
            isInput: isInput,
            shortLabel: shortLabel,
            accessibilityLabel: accessibilityLabel,
            reading: reading,
            valueText: l10n(.formatDbfs, l10n.number(Double(reading.peakDb), fractionDigits: 1))
        )
    }

    private func text(for message: StatusMessage) -> String {
        switch message {
        case .microphoneDenied: l10n(.messageMicrophoneDenied)
        case .deviceUnavailable: l10n(.messageDeviceUnavailable)
        case .routeStopped(let state): l10n(state == .stoppedFormatChanged ? .messageFormatChanged : .messageDeviceLost)
        case .soakLogFailed: l10n(.messageSoakLogFailed)
        case .outputMap(.outOfRange(let role, let channel, let available)):
            l10n(.messageOutputMapOutOfRange, channelLabel(channel), l10n(Self.shortKey(role)), l10n.integer(UInt64(available)))
        case .outputMap(.duplicate(let first, let second, let channel)):
            l10n(.messageOutputMapDuplicate, l10n(Self.shortKey(first)), l10n(Self.shortKey(second)), channelLabel(channel))
        case .inputMap(.outOfRange(let role, let channel, let available)):
            l10n(.messageInputMapOutOfRange, channelLabel(channel), l10n(Self.shortKey(role)), l10n.integer(UInt64(available)))
        case .inputMap(.duplicate(let first, let second, let channel)):
            l10n(.messageInputMapDuplicate, l10n(Self.shortKey(first)), l10n(Self.shortKey(second)), channelLabel(channel))
        case .engine(let error):
            switch error {
            case .deviceNotFound: l10n(.errorDeviceNotFound)
            case .channelOutOfRange: l10n(.errorChannelOutOfRange)
            case .formatUnsupported: l10n(.errorFormatUnsupported)
            case .deviceStartFailed: l10n(.errorDeviceStartFailed)
            case .alreadyRunning: l10n(.errorAlreadyRunning)
            case .notRunning: l10n(.errorNotRunning)
            case .invalidArgument: l10n(.errorInvalidArgument)
            case .notImplemented: l10n(.errorNotImplemented)
            case .unknown(let code): l10n(.errorUnknown, String(code))
            }
        }
    }

    private static func stateKey(_ state: RouteState) -> L10nKey {
        switch state {
        case .idle: .stateIdle
        case .priming: .statePriming
        case .running: .stateRunning
        case .stoppedDeviceLost: .stateDeviceLost
        case .stoppedFormatChanged: .stateFormatChanged
        }
    }

    private static func shortKey(_ channel: OutputChannel) -> L10nKey {
        switch channel {
        case .left: .channelShortLeft
        case .right: .channelShortRight
        case .center: .channelShortCenter
        case .lfe: .channelShortLfe
        case .leftSurround: .channelShortLeftSurround
        case .rightSurround: .channelShortRightSurround
        }
    }

    private static func shortKey(_ role: InputRole) -> L10nKey {
        switch role {
        case .left: .channelShortLeft
        case .right: .channelShortRight
        case .center: .channelShortCenter
        case .lfe: .channelShortLfe
        case .leftSurround: .channelShortLeftSurround
        case .rightSurround: .channelShortRightSurround
        case .leftBack: .channelShortLeftBack
        case .rightBack: .channelShortRightBack
        }
    }

    private static func longKey(_ role: InputRole) -> L10nKey {
        switch role {
        case .left: .channelLeft
        case .right: .channelRight
        case .center: .channelCenter
        case .lfe: .channelLfe
        case .leftSurround: .channelLeftSurround
        case .rightSurround: .channelRightSurround
        case .leftBack: .channelLeftBack
        case .rightBack: .channelRightBack
        }
    }

    private static func longKey(_ channel: OutputChannel) -> L10nKey {
        switch channel {
        case .left: .channelLeft
        case .right: .channelRight
        case .center: .channelCenter
        case .lfe: .channelLfe
        case .leftSurround: .channelLeftSurround
        case .rightSurround: .channelRightSurround
        }
    }
}
