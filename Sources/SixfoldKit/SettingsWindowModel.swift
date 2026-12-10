import Foundation
import Observation

public enum SettingsSelection: Hashable, Sendable {
    case route(RouteKey)
    case output(String)
}

public struct SidebarItem: Identifiable, Equatable, Sendable {
    public let id: SettingsSelection
    public let title: String
    public let subtitle: String
    public let isActive: Bool
}

/// The settings window: route and output list, the selected route's or output's editors, meters and counters.
/// Route properties describe the selected route, output properties the selected output (neutral values without).
@Observable
@MainActor
public final class SettingsWindowModel {
    public static let crossoverOptions: [Float] = [60, 80, 100, 120]

    public let l10n: L10n
    public let text: DisplayText
    public private(set) var selection: SettingsSelection?
    public private(set) var isVisible = false
    /// Draft of the add-route form; the same device may be input and output.
    public var newRouteInputUID: String?
    public var newRouteOutputUID: String?

    @ObservationIgnored private let controller: RoutesController

    public init(controller: RoutesController, l10n: L10n) {
        self.controller = controller
        self.l10n = l10n
        text = DisplayText(l10n: l10n)
    }

    // MARK: Window and selection

    /// Meters are polled only while the window is visible, for the selected route or output.
    public func setVisible(_ visible: Bool) {
        isVisible = visible
        updateMeterTarget()
    }

    public func select(_ selection: SettingsSelection?) {
        self.selection = selection
        updateMeterTarget()
    }

    public var routeItems: [SidebarItem] {
        controller.routes.map { route in
            let key = route.key
            return SidebarItem(
                id: .route(key),
                title: routeLabel(key),
                subtitle: text.routeStatus(isEnabled: controller.isEnabled(key), stats: controller.stats(for: key), mode: controller.preferences(for: key).mode),
                isActive: controller.isEnabled(key)
            )
        }
    }

    public var outputItems: [SidebarItem] {
        controller.outputUIDs.map { uid in
            SidebarItem(
                id: .output(uid),
                title: controller.displayName(uid: uid),
                subtitle: l10n(.settingsOutputRoutes, l10n.integer(UInt64(controller.settings.routes(onOutput: uid).count))),
                isActive: controller.isOutputActive(uid)
            )
        }
    }

    public var hasRoutes: Bool { !controller.routes.isEmpty }

    public var messageText: String? {
        controller.message.map(describe)
    }

    // MARK: Device options

    public var inputOptions: [DeviceOption] {
        options(controller.inputDevices, including: [newRouteInputUID, selectedRouteKey?.inputUID])
    }

    public var outputOptions: [DeviceOption] {
        options(controller.outputDevices, including: [newRouteOutputUID, selectedRouteKey?.outputUID])
    }

    // MARK: Add and remove

    public var canAddRoute: Bool {
        guard let input = newRouteInputUID, let output = newRouteOutputUID else { return false }
        return controller.settings.validate(RouteKey(inputUID: input, outputUID: output)) == nil
    }

    /// Why the drafted route cannot be added; nil while the draft is incomplete or valid.
    public var addRouteProblemText: String? {
        guard let input = newRouteInputUID, let output = newRouteOutputUID,
              let problem = controller.settings.validate(RouteKey(inputUID: input, outputUID: output))
        else { return nil }
        return text.message(.settings(problem), name: controller.displayName)
    }

    /// Same-device feedback risk of the draft with the maps it would start with.
    public var addRouteWarningText: String? {
        guard let input = newRouteInputUID, let output = newRouteOutputUID else { return nil }
        return text.feedbackWarning(controller.feedbackChannels(for: RouteKey(inputUID: input, outputUID: output)))
    }

    /// Adds the drafted route, selects it and clears the draft; a refused key shows a message.
    @discardableResult
    public func addRoute() -> Bool {
        guard let input = newRouteInputUID, let output = newRouteOutputUID,
              let key = controller.addRoute(inputUID: input, outputUID: output)
        else { return false }
        newRouteInputUID = nil
        newRouteOutputUID = nil
        select(.route(key))
        return true
    }

    public func removeRoute(_ key: RouteKey) {
        controller.removeRoute(key)
        if selection != nil, selectedRouteKey == nil, selectedOutputUID == nil {
            select(nil)
        }
    }

    public func removeSelectedRoute() {
        if let key = selectedRouteKey {
            removeRoute(key)
        }
    }

    // MARK: Selected route

    public var selectedRouteKey: RouteKey? {
        guard case .route(let key) = selection, controller.settings.route(key) != nil else { return nil }
        return key
    }

    public var routeTitle: String? {
        selectedRouteKey.map(routeLabel)
    }

    public var isRouteEnabled: Bool {
        selectedRouteKey.map(controller.isEnabled) ?? false
    }

    public var canToggleRoute: Bool {
        guard let key = selectedRouteKey else { return false }
        return controller.isEnabled(key) || controller.canEnable(key)
    }

    public func setRouteEnabled(_ enabled: Bool) async {
        guard let key = selectedRouteKey else { return }
        await controller.setEnabled(enabled, for: key)
    }

    public var canEditRoute: Bool {
        selectedRouteKey.map(controller.canEditRoute) ?? false
    }

    public var routeLockNote: String? {
        isRouteEnabled ? l10n(.settingsLockedRoute) : nil
    }

    public func setRouteInput(uid: String) {
        guard let key = selectedRouteKey else { return }
        changeDevices(key, inputUID: uid, outputUID: key.outputUID)
    }

    public func setRouteOutput(uid: String) {
        guard let key = selectedRouteKey else { return }
        changeDevices(key, inputUID: key.inputUID, outputUID: uid)
    }

    public var routeStatusText: String {
        guard let key = selectedRouteKey else { return l10n(.statusOff) }
        return text.routeStatus(isEnabled: controller.isEnabled(key), stats: controller.stats(for: key), mode: controller.preferences(for: key).mode)
    }

    /// The last route message, else why the route cannot be switched on.
    public var routeMessageText: String? {
        guard let key = selectedRouteKey else { return nil }
        let message = controller.routeMessages[key] ?? (controller.isEnabled(key) ? nil : controller.enableBlocker(for: key))
        return message.map(describe)
    }

    /// The output settings live on the output page; the route page names them and links there.
    public var routeOutputSummary: String? {
        guard let key = selectedRouteKey else { return nil }
        let map = controller.outputPreferences(for: key.outputUID).outputMap
        return l10n(.settingsRouteOutputChannels, controller.displayName(uid: key.outputUID), text.outputChannels(map))
    }

    public func selectRouteOutput() {
        guard let key = selectedRouteKey else { return }
        select(.output(key.outputUID))
    }

    public var routeFeedbackWarning: String? {
        selectedRouteKey.flatMap { text.feedbackWarning(controller.feedbackChannels(for: $0)) }
    }

    public var inputMap: InputChannelMap {
        selectedRouteKey.map(controller.inputMap) ?? .defaultMap(inputChannels: nil)
    }

    public var inputMapHint: String? {
        selectedRouteKey.flatMap(controller.inputMapProblem).map { describe(.inputMap($0)) }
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

    public func setFirstInputChannel(_ first: UInt32) {
        guard let key = selectedRouteKey, let device = selectedInputDevice else { return }
        controller.setInputMap(.contiguous(from: first, channelCount: device.inputChannels), for: key)
    }

    /// nil = not used; L and R cannot be unwired, so nil for them is ignored.
    public func setInputChannel(_ role: InputRole, to channel: UInt32?) {
        guard let key = selectedRouteKey, channel != nil || !role.isRequired else { return }
        var map = inputMap
        map[role] = channel
        controller.setInputMap(map, for: key)
    }

    public var mode: RouteMode {
        selectedRouteKey.map { controller.preferences(for: $0).mode } ?? RoutePreferences.defaults.mode
    }

    public func setMode(_ mode: RouteMode) {
        guard let key = selectedRouteKey else { return }
        controller.setMode(mode, for: key)
    }

    public var detectHold: Float {
        selectedRouteKey.map { controller.preferences(for: $0).detectHold } ?? RoutePreferences.defaults.detectHold
    }

    public var detectHoldText: String { text.secondsText(detectHold) }

    public func setDetectHold(_ seconds: Float) {
        guard let key = selectedRouteKey else { return }
        controller.setDetectHold(seconds, for: key)
    }

    public var intensity: Float {
        selectedRouteKey.map { controller.preferences(for: $0).intensity } ?? RoutePreferences.defaults.intensity
    }

    public var intensityText: String { text.percentText(intensity) }

    public func setIntensity(_ value: Float) {
        guard let key = selectedRouteKey else { return }
        controller.setIntensity(value, for: key)
    }

    /// Input rows for the wired roles, then the route's own output before the output mix.
    public var routeMeterRows: [MeterRow] {
        let shown = selectedRouteKey.map { controller.meterTarget == .route($0) } ?? false
        let silentInput = Array(repeating: MeterReading.silent, count: InputRole.allCases.count)
        let silentOutput = Array(repeating: MeterReading.silent, count: OutputChannel.allCases.count)
        return text.meterRows(
            input: shown ? controller.inputMeters : silentInput,
            wiredRoles: inputMap.wiredRoles,
            output: shown ? controller.routeOutputMeters : silentOutput
        )
    }

    public var routeCounters: [CounterRow] {
        text.routeCounters(selectedRouteKey.map(controller.stats) ?? RouteStats())
    }

    // MARK: Selected output

    public var selectedOutputUID: String? {
        guard case .output(let uid) = selection, controller.outputUIDs.contains(uid) else { return nil }
        return uid
    }

    public var outputTitle: String? {
        selectedOutputUID.map(controller.displayName)
    }

    public var outputMap: OutputChannelMap {
        selectedOutputUID.map { controller.outputPreferences(for: $0).outputMap } ?? .identity
    }

    public var canEditOutputMap: Bool {
        selectedOutputUID.map(controller.canEditOutputMap) ?? false
    }

    /// The output's own same-device route, if it has one, may feed back through this map.
    public var outputFeedbackWarning: String? {
        guard let uid = selectedOutputUID else { return nil }
        let key = RouteKey(inputUID: uid, outputUID: uid)
        guard controller.settings.route(key) != nil else { return nil }
        return text.feedbackWarning(controller.feedbackChannels(for: key))
    }

    public var outputLockNote: String? {
        selectedOutputUID.map(controller.isOutputActive) == true ? l10n(.settingsLockedOutput) : nil
    }

    public var outputMapHint: String? {
        selectedOutputUID.flatMap(controller.outputMapProblem).map { describe(.outputMap($0)) }
    }

    public var firstChannelOptions: [UInt32] {
        OutputChannelMap.firstChannelOptions(outputChannels: selectedOutputDevice?.outputChannels ?? 0)
    }

    /// The shortcut shows a start only when the map is contiguous and the start fits the device.
    public var outputContiguousStart: UInt32? {
        outputMap.contiguousStart.flatMap { firstChannelOptions.contains($0) ? $0 : nil }
    }

    /// Device channels plus any mapped channel beyond the device, so every picker can show its value.
    public var outputChannelOptions: [UInt32] {
        let available = (0..<UInt32(selectedOutputDevice?.outputChannels ?? 0)).map { $0 }
        return Array(Set(available).union(outputMap.channels)).sorted()
    }

    public func setFirstOutputChannel(_ first: UInt32) {
        guard let uid = selectedOutputUID else { return }
        controller.setOutputMap(.contiguous(from: first), for: uid)
    }

    public func setOutputChannel(_ channel: OutputChannel, to deviceChannel: UInt32) {
        guard let uid = selectedOutputUID else { return }
        var map = outputMap
        map[channel] = deviceChannel
        controller.setOutputMap(map, for: uid)
    }

    public var smallSpeakers: SpeakerMask {
        selectedOutputUID.map { controller.outputPreferences(for: $0).smallSpeakers } ?? []
    }

    public var speakerGroups: [SpeakerGroup] { text.speakerGroups }

    public func setSmall(_ group: SpeakerMask, isSmall: Bool) {
        guard let uid = selectedOutputUID else { return }
        var mask = smallSpeakers
        if isSmall {
            mask.formUnion(group)
        } else {
            mask.subtract(group)
        }
        controller.setSmallSpeakers(mask, for: uid)
    }

    public var crossoverHz: Float {
        selectedOutputUID.map { controller.outputPreferences(for: $0).crossoverHz } ?? OutputPreferences.defaults.crossoverHz
    }

    public func setCrossover(_ hz: Float) {
        guard let uid = selectedOutputUID else { return }
        controller.setCrossover(hz, for: uid)
    }

    /// Bass management only acts on the upmix branch: shown while an enabled route on the output passes through.
    public var bassManagementNote: String? {
        guard let uid = selectedOutputUID else { return nil }
        let passing = controller.enabledKeys.contains { key in
            let stats = controller.stats(for: key)
            return key.outputUID == uid && stats.state.isActive && stats.activeMode == .passthrough
        }
        return passing ? l10n(.bassUpmixOnly) : nil
    }

    public var testTone: OutputChannel? {
        selectedOutputUID.flatMap { controller.testTones[$0] }
    }

    public var canUseTestTone: Bool {
        selectedOutputUID.map(controller.isOutputActive) ?? false
    }

    public var testToneNote: String? {
        selectedOutputUID != nil && !canUseTestTone ? l10n(.settingsTestToneHint) : nil
    }

    public func setTestTone(_ channel: OutputChannel?) {
        guard let uid = selectedOutputUID else { return }
        controller.setTestTone(channel, for: uid)
    }

    /// Post-limiter levels of the selected output.
    public var outputMeterRows: [MeterRow] {
        let shown = selectedOutputUID.map { controller.meterTarget == .output($0) } ?? false
        return text.meterRows(
            input: nil,
            wiredRoles: [],
            output: shown ? controller.outputMeters : Array(repeating: .silent, count: OutputChannel.allCases.count)
        )
    }

    public var outputCounters: [CounterRow] {
        text.outputCounters(selectedOutputUID.map(controller.outputStats) ?? OutputStats())
    }

    // MARK: Labels

    public func channelLabel(_ channel: UInt32) -> String { text.channelLabel(channel) }
    public func shortName(_ role: InputRole) -> String { text.shortName(role) }
    public func shortName(_ channel: OutputChannel) -> String { text.shortName(channel) }
    public func inputChannelLabel(_ role: InputRole) -> String { text.inputChannelLabel(role) }
    public func outputChannelLabel(_ channel: OutputChannel) -> String { text.outputChannelLabel(channel) }
    public func modeLabel(_ mode: RouteMode) -> String { text.modeLabel(mode) }
    public func crossoverLabel(_ hz: Float) -> String { text.crossoverLabel(hz) }
    public func testToneLabel(_ channel: OutputChannel) -> String { text.testToneLabel(channel) }

    // MARK: Helpers

    private var selectedInputDevice: AudioDevice? {
        selectedRouteKey.flatMap { controller.inputDevice(uid: $0.inputUID) }
    }

    private var selectedOutputDevice: AudioDevice? {
        selectedOutputUID.flatMap(controller.outputDevice)
    }

    private func changeDevices(_ key: RouteKey, inputUID: String, outputUID: String) {
        if let newKey = controller.changeDevices(of: key, inputUID: inputUID, outputUID: outputUID), newKey != key {
            select(.route(newKey))
        }
    }

    private func updateMeterTarget() {
        guard isVisible else {
            controller.setMeterTarget(nil)
            return
        }
        switch selection {
        case .route(let key): controller.setMeterTarget(.route(key))
        case .output(let uid): controller.setMeterTarget(.output(uid))
        case nil: controller.setMeterTarget(nil)
        }
    }

    private func routeLabel(_ key: RouteKey) -> String {
        text.routeLabel(input: controller.displayName(uid: key.inputUID), output: controller.displayName(uid: key.outputUID))
    }

    /// Present devices, then any referenced UID that is not connected.
    private func options(_ list: [AudioDevice], including uids: [String?]) -> [DeviceOption] {
        var result = list.map { DeviceOption(id: $0.uid, name: $0.name, isAvailable: true) }
        for uid in uids.compactMap({ $0 }) where !result.contains(where: { $0.id == uid }) {
            result.append(DeviceOption(id: uid, name: l10n(.deviceMissing), isAvailable: false))
        }
        return result
    }

    private func describe(_ message: StatusMessage) -> String {
        text.message(message, name: controller.displayName)
    }
}
