import Foundation
import Observation

public enum SettingsSelection: Hashable, Sendable {
    case general
    case route(RouteKey)
    case output(String)
}

public enum RouteSourceKind: Hashable, Sendable, CaseIterable {
    case device
    case app
}

/// One app in the add-route picker; the App shows the icon of `bundleURL` (generic icon when nil).
public struct AppOption: Identifiable, Equatable, Sendable {
    public let id: String
    public let name: String
    public let bundleURL: URL?
    public let isPlaying: Bool
    public let iconAccessibilityLabel: String
}

public struct SidebarItem: Identifiable, Equatable, Sendable {
    public let id: SettingsSelection
    public let title: String
    public let subtitle: String
    public let isActive: Bool
}

/// One output channel of the speaker calibration editor, in `OutputChannel` order.
public struct CalibrationRow: Identifiable, Equatable, Sendable {
    public let id: OutputChannel
    public let label: String
    public let trimDb: Float
    public let delayMs: Float
    public let trimText: String
    public let delayText: String
    public let trimAccessibilityLabel: String
    public let delayAccessibilityLabel: String
}

/// The settings window: General page (autostart), route and output list, the selected route's or output's editors,
/// meters and counters.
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
    /// App sources only on macOS 14.4+; below, `appSourceNote` explains why.
    public var newRouteSourceKind: RouteSourceKind = .device
    public private(set) var newRouteApp: AudioApp?
    public var newRouteAppOutput: AppOutputBehavior = .muteWhileRouted
    /// Why the last app chosen with the open panel was refused.
    public private(set) var newRouteAppRefusal: String?
    /// Source kind picked on the route page before a device or app of that kind is chosen; cleared on selection.
    public private(set) var routeSourceKindDraft: RouteSourceKind?
    /// Why the last app chosen with the open panel on the route page was refused.
    public private(set) var routeAppRefusal: String?

    @ObservationIgnored private let controller: RoutesController
    @ObservationIgnored private let autostartModel: AutostartModel
    @ObservationIgnored private let appLocator: AppLocator
    @ObservationIgnored private let ownBundleID: String?

    /// `ownBundleID`: Sixfold's own id, refused as an app source.
    public init(
        controller: RoutesController,
        autostart: AutostartModel,
        l10n: L10n,
        appLocator: AppLocator = WorkspaceAppLocator(),
        ownBundleID: String? = Bundle.main.bundleIdentifier
    ) {
        self.controller = controller
        autostartModel = autostart
        self.l10n = l10n
        self.appLocator = appLocator
        self.ownBundleID = ownBundleID
        text = DisplayText(l10n: l10n)
    }

    // MARK: General page

    public var autostart: AutostartRow { text.autostartRow(autostartModel) }

    public func setAutostart(_ on: Bool) {
        autostartModel.setOn(on)
    }

    public func openLoginItems() {
        autostartModel.openSystemSettings()
    }

    public func refreshAutostart() {
        autostartModel.refresh()
    }

    // MARK: Window and selection

    /// Meters are polled only while the window is visible, for the selected route or output.
    public func setVisible(_ visible: Bool) {
        isVisible = visible
        updateMeterTarget()
    }

    public func select(_ selection: SettingsSelection?) {
        self.selection = selection
        routeSourceKindDraft = nil
        routeAppRefusal = nil
        updateMeterTarget()
    }

    public var routeItems: [SidebarItem] {
        controller.routes.map { route in
            let key = route.key
            return SidebarItem(
                id: .route(key),
                title: routeLabel(key),
                subtitle: status(key),
                isActive: controller.isRunning(key)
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
        let selectedInput = selectedRouteKey.flatMap { $0.isApp ? nil : $0.inputUID }
        return options(controller.inputDevices, including: [newRouteInputUID, selectedInput])
    }

    public var outputOptions: [DeviceOption] {
        options(controller.outputDevices, including: [newRouteOutputUID, selectedRouteKey?.outputUID])
    }

    // MARK: Add and remove

    /// The key the draft would add, nil while incomplete.
    private var draftKey: RouteKey? {
        guard let output = newRouteOutputUID else { return nil }
        switch newRouteSourceKind {
        case .device:
            return newRouteInputUID.map { RouteKey(inputUID: $0, outputUID: output) }
        case .app:
            guard canChooseAppSource else { return nil }
            return newRouteApp.map { RouteKey.app(bundleID: $0.bundleID, outputUID: output) }
        }
    }

    public var canAddRoute: Bool {
        guard let key = draftKey else { return false }
        return controller.settings.validate(key) == nil
    }

    /// Why the drafted route cannot be added (a refused app first); nil while the draft is incomplete or valid.
    public var addRouteProblemText: String? {
        if newRouteSourceKind == .app, let refusal = newRouteAppRefusal {
            return refusal
        }
        guard let key = draftKey, let problem = controller.settings.validate(key) else { return nil }
        return text.message(.settings(problem), name: controller.displayName)
    }

    /// Same-device feedback risk of a device draft with the maps it would start with; double playback of an app
    /// draft that keeps playing on the output it would route to.
    public var addRouteWarningText: String? {
        guard let key = draftKey else { return nil }
        guard let app = newRouteApp, key.isApp else {
            return text.feedbackWarning(controller.feedbackChannels(for: key))
        }
        guard newRouteAppOutput == .keepPlaying,
              TappedDeviceRule.choose(current: nil, running: app.outputDeviceUIDs, defaultOutput: nil) == key.outputUID
        else { return nil }
        return text.doublePlaybackWarning(app: app.name)
    }

    /// Adds the drafted route, selects it and clears the draft; a refused key shows a message.
    @discardableResult
    public func addRoute() -> Bool {
        guard let draft = draftKey else { return false }
        let added: RouteKey?
        if let app = newRouteApp, draft.isApp {
            added = controller.addAppRoute(bundleID: app.bundleID, name: app.name, outputUID: draft.outputUID, appOutput: newRouteAppOutput)
        } else {
            added = controller.addRoute(inputUID: draft.inputUID, outputUID: draft.outputUID)
        }
        guard let key = added else { return false }
        resetAddRouteDraft()
        select(.route(key))
        return true
    }

    /// Clears the add-route form: no devices, device source, no app, mute while routed.
    public func resetAddRouteDraft() {
        newRouteInputUID = nil
        newRouteOutputUID = nil
        newRouteSourceKind = .device
        newRouteApp = nil
        newRouteAppRefusal = nil
        newRouteAppOutput = .muteWhileRouted
    }

    // MARK: App sources

    public var canChooseAppSource: Bool { controller.appRoutesSupported }

    /// The macOS 14.4 note while app sources are unavailable.
    public var appSourceNote: String? {
        canChooseAppSource ? nil : l10n(.noteAppRoutesUnavailable)
    }

    public var sourceKinds: [RouteSourceKind] { RouteSourceKind.allCases }

    public func sourceKindLabel(_ kind: RouteSourceKind) -> String {
        switch kind {
        case .device: l10n(.sourceDevice)
        case .app: l10n(.sourceApp)
        }
    }

    /// Running audio apps, playing first, then by name; an app chosen with the open panel is appended.
    public var appOptions: [AppOption] {
        var apps = controller.pickableApps
        if let chosen = newRouteApp, !apps.contains(where: { $0.bundleID == chosen.bundleID }) {
            apps.append(chosen)
        }
        return apps.map(option)
    }

    private func option(for app: AudioApp) -> AppOption {
        AppOption(
            id: app.bundleID,
            name: app.name,
            bundleURL: app.bundleURL ?? appLocator.applicationURL(bundleID: app.bundleID),
            isPlaying: app.isRunningOutput,
            iconAccessibilityLabel: l10n(.appIconAccessibility, app.name)
        )
    }

    public var newRouteAppBundleID: String? { newRouteApp?.bundleID }

    /// Picks a running app from `appOptions`.
    public func selectApp(bundleID: String) {
        guard let app = controller.pickableApps.first(where: { $0.bundleID == bundleID })
            ?? newRouteApp.flatMap({ $0.bundleID == bundleID ? $0 : nil })
        else { return }
        newRouteApp = app
        newRouteAppRefusal = nil
    }

    /// An app chosen with the open panel; refuses Sixfold itself and bundles without an id.
    @discardableResult
    public func selectApp(url: URL) -> Bool {
        switch chosenApp(url: url) {
        case .success(let app):
            newRouteApp = app
            newRouteAppRefusal = nil
            return true
        case .failure(let refusal):
            newRouteAppRefusal = refusal.text
            return false
        }
    }

    private struct AppRefusal: Error {
        let text: String
    }

    /// The app of a bundle chosen with the open panel (its running instance when there is one), or why it is refused.
    private func chosenApp(url: URL) -> Result<AudioApp, AppRefusal> {
        guard let app = AudioApp.forBundle(url: url) else {
            return .failure(AppRefusal(text: l10n(.appRefusedNoBundleID)))
        }
        guard app.bundleID != ownBundleID else {
            return .failure(AppRefusal(text: l10n(.appRefusedSelf)))
        }
        return .success(controller.runningApp(bundleID: app.bundleID) ?? app)
    }

    public var chooseAppLabel: String { l10n(.settingsChooseApp) }
    public var openPanelMessage: String { l10n(.openPanelMessage) }
    public var openPanelPrompt: String { l10n(.openPanelPrompt) }
    public var appOutputOptions: [AppOutputBehavior] { AppOutputBehavior.allCases }

    public func appOutputLabel(_ behavior: AppOutputBehavior) -> String {
        text.appOutputLabel(behavior)
    }

    public var openPrivacySettingsLabel: String { l10n(.openPrivacySettings) }
    public var privacySettingsURL: URL { PrivacySettings.audioCaptureURL }

    public func removeRoute(_ key: RouteKey) {
        controller.removeRoute(key)
        if selectsRemovedItem {
            select(nil)
        }
    }

    /// The selected route or output no longer exists (removing a route may remove its output too).
    private var selectsRemovedItem: Bool {
        switch selection {
        case .route: selectedRouteKey == nil
        case .output: selectedOutputUID == nil
        case .general, nil: false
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

    /// On an app route this switches the source to the device.
    public func setRouteInput(uid: String) {
        guard let key = selectedRouteKey else { return }
        if key.isApp {
            setRouteSource(.device(uid: uid))
        } else {
            changeDevices(key, inputUID: uid, outputUID: key.outputUID)
        }
    }

    public func setRouteOutput(uid: String) {
        guard let key = selectedRouteKey else { return }
        changeDevices(key, inputUID: key.inputUID, outputUID: uid)
    }

    public var routeStatusText: String {
        guard let key = selectedRouteKey else { return l10n(.statusOff) }
        return status(key)
    }

    // MARK: Selected app route

    public var isAppRoute: Bool { selectedRouteKey?.isApp ?? false }

    /// App routes have no input map editor: their map follows the tapped device.
    public var showsInputMapEditor: Bool { selectedRouteKey.map { !$0.isApp } ?? false }

    public var routeAppName: String? {
        selectedRouteKey.flatMap { $0.isApp ? controller.displayName(uid: $0.inputUID) : nil }
    }

    /// The running app's bundle, else the installed app found by bundle id; nil = generic app icon.
    public var routeAppBundleURL: URL? {
        guard let bundleID = selectedRouteKey?.appBundleID else { return nil }
        return controller.runningApp(bundleID: bundleID)?.bundleURL ?? appLocator.applicationURL(bundleID: bundleID)
    }

    public var routeAppIconAccessibilityLabel: String? {
        routeAppName.map { l10n(.appIconAccessibility, $0) }
    }

    public var routeAppOutput: AppOutputBehavior {
        selectedRouteKey.map { controller.preferences(for: $0).appOutput } ?? .muteWhileRouted
    }

    /// Applies live; no need to disable the route.
    public func setRouteAppOutput(_ behavior: AppOutputBehavior) {
        guard let key = selectedRouteKey else { return }
        controller.setAppOutput(behavior, for: key)
    }

    /// "UMC 1820: 8 channels" while the app's tap exists.
    public var tappedDeviceSummary: String? {
        guard let key = selectedRouteKey, let info = controller.tapInfo(for: key) else { return nil }
        return text.tappedDeviceSummary(device: controller.displayName(uid: info.deviceUID), channels: info.channels)
    }

    public var routeDoublePlaybackWarning: String? {
        guard let key = selectedRouteKey, key.isApp else { return nil }
        return RouteNotes.warning(for: key, controller: controller, text: text)
    }

    public var routeMutedByOtherNote: String? {
        selectedRouteKey.flatMap { RouteNotes.mutedByOtherRoute(for: $0, controller: controller, text: text) }
    }

    /// The route message comes with the button that opens the audio capture privacy pane.
    public var routeOpensPrivacySettings: Bool {
        guard let key = selectedRouteKey else { return false }
        return controller.routeMessages[key]?.opensPrivacySettings ?? false
    }

    /// Switches the selected (off) route between a device and an app source.
    public func setRouteSource(_ source: RouteSource) {
        guard let key = selectedRouteKey, let newKey = controller.changeSource(of: key, to: source), newKey != key else { return }
        select(.route(newKey))
    }

    /// The kind the route page's source picker shows: a pending switch, else the selected route's source.
    public var routeSourceKind: RouteSourceKind {
        routeSourceKindDraft ?? (isAppRoute ? .app : .device)
    }

    /// Only shows the pickers of `kind`; the route changes once a device or app is chosen.
    public func setRouteSourceKind(_ kind: RouteSourceKind) {
        guard let key = selectedRouteKey, controller.canEditRoute(key), kind != .app || canChooseAppSource else { return }
        routeSourceKindDraft = kind == (key.isApp ? .app : .device) ? nil : kind
        routeAppRefusal = nil
    }

    /// Running audio apps for the route page's app picker, playing first, then by name.
    public var routeAppOptions: [AppOption] {
        controller.pickableApps.map(option)
    }

    public func setRouteApp(bundleID: String) {
        guard let app = controller.pickableApps.first(where: { $0.bundleID == bundleID }) else { return }
        setRouteSource(.app(bundleID: app.bundleID, name: app.name))
    }

    /// An app chosen with the open panel on the route page; refuses Sixfold itself and bundles without an id.
    @discardableResult
    public func setRouteApp(url: URL) -> Bool {
        switch chosenApp(url: url) {
        case .success(let app):
            routeAppRefusal = nil
            setRouteSource(.app(bundleID: app.bundleID, name: app.name))
            return true
        case .failure(let refusal):
            routeAppRefusal = refusal.text
            return false
        }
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
        guard let key = selectedRouteKey, !key.isApp else { return nil }
        return text.feedbackWarning(controller.feedbackChannels(for: key))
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

    /// Bass management only acts on the upmix branch: shown while a running route on the output passes through.
    public var bassManagementNote: String? {
        guard let uid = selectedOutputUID else { return nil }
        let passing = controller.runningKeys.contains { key in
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

    public var calibrationRows: [CalibrationRow] {
        let output = selectedOutputUID.map { controller.outputPreferences(for: $0) } ?? OutputPreferences.defaults
        return OutputChannel.allCases.map { channel in
            let trim = output.channelTrimDb[channel.rawValue]
            let delay = output.channelDelayMs[channel.rawValue]
            return CalibrationRow(
                id: channel,
                label: text.shortName(channel),
                trimDb: trim,
                delayMs: delay,
                trimText: text.trimText(trim),
                delayText: text.delayText(delay),
                trimAccessibilityLabel: text.calibrationLevelLabel(channel),
                delayAccessibilityLabel: text.calibrationDelayLabel(channel)
            )
        }
    }

    public var canResetCalibration: Bool {
        calibrationRows.contains { $0.trimDb != 0 || $0.delayMs != 0 }
    }

    public func setChannelTrim(_ db: Float, channel: OutputChannel) {
        guard let uid = selectedOutputUID else { return }
        controller.setChannelTrim(db, channel: channel, for: uid)
    }

    public func setChannelDelay(_ ms: Float, channel: OutputChannel) {
        guard let uid = selectedOutputUID else { return }
        controller.setChannelDelay(ms, channel: channel, for: uid)
    }

    public func resetCalibration() {
        guard let uid = selectedOutputUID else { return }
        controller.resetCalibration(for: uid)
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
        case .general, nil: controller.setMeterTarget(nil)
        }
    }

    private func status(_ key: RouteKey) -> String {
        text.routeStatus(
            isEnabled: controller.isEnabled(key),
            stats: controller.stats(for: key),
            mode: controller.preferences(for: key).mode,
            appWait: controller.appWait(for: key),
            startWait: controller.startWait(for: key)
        )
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
