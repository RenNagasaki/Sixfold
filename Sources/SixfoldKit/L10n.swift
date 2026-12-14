import Foundation

public enum L10nKey: String, CaseIterable, Sendable {
    case appName = "app.name"

    case inputDevice = "menu.input.device"
    case inputChannels = "menu.input.channels"
    case inputFirstChannel = "menu.input.firstChannel"
    case inputChannelFor = "menu.input.channelFor"
    case inputNotUsed = "menu.input.notUsed"
    case outputDevice = "menu.output.device"
    case outputChannels = "menu.output.channels"
    case outputStartingAt = "menu.output.startingAt"
    case outputFirstChannel = "menu.output.firstChannel"
    case outputMapCustom = "menu.output.custom"
    case outputAssign = "menu.output.assign"
    case outputChannelFor = "menu.output.channelFor"
    case deviceNone = "menu.device.none"
    case deviceMissing = "menu.device.missing"
    case routeToggle = "menu.route.toggle"
    case routeToggleFor = "menu.route.toggleFor"
    case routeLabel = "route.label"
    case menuSettings = "menu.settings"
    case menuEmpty = "menu.empty"
    case intensity = "menu.intensity"
    case intensitySubtle = "menu.intensity.subtle"
    case intensityEnveloping = "menu.intensity.enveloping"
    case smallSpeakers = "menu.bass.small"
    case smallMains = "menu.bass.mains"
    case smallCenter = "menu.bass.center"
    case smallSurrounds = "menu.bass.surrounds"
    case crossover = "menu.bass.crossover"
    case bassUpmixOnly = "menu.bass.upmixOnly"
    case mode = "menu.mode"
    case modeAuto = "menu.mode.auto"
    case modeUpmix = "menu.mode.upmix"
    case modePassthrough = "menu.mode.passthrough"
    case detectHold = "menu.mode.hold"
    case statusRunning = "status.running"
    case statusNotRunning = "status.notRunning"
    case statusSettingAuto = "status.setting.auto"
    case statusSettingManual = "status.setting.manual"
    case statusOff = "status.off"
    case statusWaitingDevice = "status.waitingDevice"
    case statusWaitingFormat = "status.waitingFormat"
    case statusWithReason = "status.withReason"
    case statusWaitingFor = "status.waitingFor"
    case statusWaitingBlocked = "status.waitingBlocked"
    case statusWaitingAppToPlay = "status.waitingAppToPlay"
    case statusWaitingCapture = "status.waitingCapture"
    case reasonDeviceLost = "reason.deviceLost"
    case reasonFormatChanged = "reason.formatChanged"
    case reasonDeviceNotFound = "reason.deviceNotFound"
    case reasonChannelOutOfRange = "reason.channelOutOfRange"
    case reasonFormatUnsupported = "reason.formatUnsupported"
    case reasonDeviceStartFailed = "reason.deviceStartFailed"
    case reasonErrorCode = "reason.errorCode"
    case inputFormatNone = "inputFormat.none"
    case inputFormatStereo = "inputFormat.stereo"
    case inputFormat51 = "inputFormat.5_1"
    case inputFormat71 = "inputFormat.7_1"
    case testTone = "menu.testtone"
    case testToneOff = "menu.testtone.off"
    case testToneChannel = "menu.testtone.channel"
    case levels = "menu.levels"
    case meterInput = "menu.levels.input"
    case meterOutput = "menu.levels.output"
    case diagnostics = "menu.diagnostics"
    case soakLog = "menu.soak.toggle"
    case soakLogFile = "menu.soak.file"
    case quit = "menu.quit"
    case autostart = "autostart.toggle"
    case autostartRequiresApproval = "autostart.requiresApproval"
    case autostartOpenLoginItems = "autostart.openLoginItems"
    case autostartUnavailable = "autostart.unavailable"
    case autostartRegisterFailed = "autostart.registerFailed"
    case autostartUnregisterFailed = "autostart.unregisterFailed"

    case settingsTitle = "settings.title"
    case settingsGeneral = "settings.general"
    case settingsRoutes = "settings.routes"
    case settingsOutputs = "settings.outputs"
    case settingsAddRoute = "settings.addRoute"
    case settingsAdd = "settings.add"
    case settingsCancel = "settings.cancel"
    case settingsRemoveRoute = "settings.removeRoute"
    case settingsNoSelection = "settings.noSelection"
    case settingsNoRoutes = "settings.noRoutes"
    case settingsDevices = "settings.devices"
    case settingsLockedRoute = "settings.locked.route"
    case settingsLockedOutput = "settings.locked.output"
    case warningFeedback = "warning.feedback"
    case settingsTestToneHint = "settings.testtone.hint"
    case settingsLimiter = "settings.limiter"
    case settingsBassManagement = "settings.bassManagement"
    case settingsCalibration = "settings.calibration"
    case calibrationLevel = "settings.calibration.level"
    case calibrationDelay = "settings.calibration.delay"
    case calibrationReset = "settings.calibration.reset"
    case settingsRouteOutput = "settings.routeOutput"
    case settingsRouteOutputChannels = "settings.routeOutput.channels"
    case settingsRouteOutputEdit = "settings.routeOutput.edit"
    case settingsRouteLevels = "settings.levels.route"
    case settingsOutputLevels = "settings.levels.output"
    case settingsOutputRoutes = "settings.output.routes"
    case settingsSource = "settings.source"
    case sourceDevice = "settings.source.device"
    case sourceApp = "settings.source.app"
    case settingsApp = "settings.app"
    case settingsChooseApp = "settings.app.choose"
    case appPlaying = "settings.app.playing"
    case openPanelMessage = "settings.app.panel.message"
    case openPanelPrompt = "settings.app.panel.prompt"
    case appIconAccessibility = "settings.app.icon"
    case appRefusedSelf = "settings.app.refused.self"
    case appRefusedNoBundleID = "settings.app.refused.noBundleID"
    case appOutput = "settings.app.output"
    case appOutputMute = "settings.app.output.mute"
    case appOutputKeep = "settings.app.output.keep"
    case settingsTappedDevice = "settings.app.tappedDevice"
    case noteAppRoutesUnavailable = "settings.app.unavailable"
    case noteMutedByOtherRoute = "note.mutedByOtherRoute"
    case warningDoublePlayback = "warning.doublePlayback"
    case openPrivacySettings = "action.openPrivacySettings"

    case channelLeft = "channel.left"
    case channelRight = "channel.right"
    case channelCenter = "channel.center"
    case channelLfe = "channel.lfe"
    case channelLeftSurround = "channel.leftSurround"
    case channelRightSurround = "channel.rightSurround"
    case channelLeftBack = "channel.leftBack"
    case channelRightBack = "channel.rightBack"
    case channelShortLeft = "channel.short.left"
    case channelShortRight = "channel.short.right"
    case channelShortCenter = "channel.short.center"
    case channelShortLfe = "channel.short.lfe"
    case channelShortLeftSurround = "channel.short.leftSurround"
    case channelShortRightSurround = "channel.short.rightSurround"
    case channelShortLeftBack = "channel.short.leftBack"
    case channelShortRightBack = "channel.short.rightBack"

    case counterState = "counter.state"
    case counterFill = "counter.fill"
    case counterDrift = "counter.drift"
    case counterRatio = "counter.ratio"
    case counterUnderruns = "counter.underruns"
    case counterOverruns = "counter.overruns"
    case counterExcessDiscards = "counter.excessDiscards"
    case counterOverloads = "counter.overloads"
    case counterLatency = "counter.latency"
    case counterInputGaps = "counter.inputGaps"
    case counterOutputGaps = "counter.outputGaps"
    case counterModeSwitches = "counter.modeSwitches"
    case counterSeamFades = "counter.seamFades"
    case counterSeamsSkipped = "counter.seamsSkipped"
    case counterGapFades = "counter.gapFades"
    case counterRestarts = "counter.restarts"
    case counterLastInterruption = "counter.lastInterruption"
    case counterLastError = "counter.lastError"
    case counterInputSignal = "counter.inputSignal"
    case counterOutputRoutes = "counter.outputRoutes"
    case counterRate = "counter.rate"
    case counterBuffer = "counter.buffer"
    case counterLimiterEngagements = "counter.limiterEngagements"
    case counterLimiterMaxReduction = "counter.limiterMaxReduction"
    case counterLookahead = "counter.lookahead"

    case stateIdle = "state.idle"
    case statePriming = "state.priming"
    case stateRunning = "state.running"
    case stateWaitingDevice = "state.waitingDevice"
    case stateWaitingFormat = "state.waitingFormat"

    case formatHertz = "format.hertz"
    case formatMilliseconds = "format.ms"
    case unitMilliseconds = "format.unit.ms"
    case formatMillisecondsPair = "format.ms.pair"
    case formatPpm = "format.ppm"
    case formatPair = "format.pair"
    case formatLabeled = "format.labeled"
    case formatDbfs = "format.dbfs"
    case formatPercent = "format.percent"
    case formatGaps = "format.gaps"
    case formatSeconds = "format.seconds"
    case formatDb = "format.db"
    case formatFrames = "format.frames"
    case valueUnavailable = "format.unavailable"

    case messageMicrophoneDenied = "message.microphoneDenied"
    case messageDeviceUnavailable = "message.deviceUnavailable"
    case messageDuplicateRoute = "message.duplicateRoute"
    case messageTooManyRoutes = "message.tooManyRoutes"
    case messageSoakLogFailed = "message.soakLogFailed"
    case messageOutputMapOutOfRange = "message.outputMap.outOfRange"
    case messageOutputMapDuplicate = "message.outputMap.duplicate"
    case messageInputMapOutOfRange = "message.inputMap.outOfRange"
    case messageInputMapDuplicate = "message.inputMap.duplicate"
    case messageCaptureMissing = "message.captureMissing"
    case messageTapFailed = "message.tapFailed"
    case messageTapProcessGone = "message.tapProcessGone"

    case errorDeviceNotFound = "error.deviceNotFound"
    case errorChannelOutOfRange = "error.channelOutOfRange"
    case errorFormatUnsupported = "error.formatUnsupported"
    case errorDeviceStartFailed = "error.deviceStartFailed"
    case errorAlreadyRunning = "error.alreadyRunning"
    case errorNotRunning = "error.notRunning"
    case errorInvalidArgument = "error.invalidArgument"
    case errorTooManyRoutes = "error.tooManyRoutes"
    case errorRouteNotFound = "error.routeNotFound"
    case errorDuplicateRoute = "error.duplicateRoute"
    case errorOutputMapConflict = "error.outputMapConflict"
    case errorNotImplemented = "error.notImplemented"
    case errorUnknown = "error.unknown"
}

public struct L10n: @unchecked Sendable {
    public static let bundleName = "Sixfold_SixfoldKit.bundle"

    /// The assembled app carries the kit bundle in Contents/Resources; tests and `swift run` use `Bundle.module`.
    public static var resourceBundle: Bundle {
        if let url = Bundle.main.resourceURL?.appendingPathComponent(bundleName),
           let bundle = Bundle(url: url) {
            return bundle
        }
        return Bundle.module
    }

    public let locale: Locale
    private let table: Bundle

    public init(bundle: Bundle = L10n.resourceBundle, language: String? = nil, locale: Locale = .autoupdatingCurrent) {
        let chosen = language ?? Bundle.preferredLocalizations(from: bundle.localizations).first ?? "en"
        if let path = bundle.path(forResource: chosen, ofType: "lproj"), let table = Bundle(path: path) {
            self.table = table
        } else {
            self.table = bundle
        }
        self.locale = locale
    }

    public func callAsFunction(_ key: L10nKey) -> String {
        table.localizedString(forKey: key.rawValue, value: key.rawValue, table: nil)
    }

    public func callAsFunction(_ key: L10nKey, _ arguments: String...) -> String {
        String(format: self(key), locale: locale, arguments: arguments.map { $0 as CVarArg })
    }

    public func number(_ value: Double, fractionDigits: Int) -> String {
        value.formatted(.number.precision(.fractionLength(fractionDigits)).grouping(.never).locale(locale))
    }

    public func signedNumber(_ value: Double, fractionDigits: Int) -> String {
        value.formatted(
            .number.precision(.fractionLength(fractionDigits)).grouping(.never).sign(strategy: .always()).locale(locale)
        )
    }

    public func integer(_ value: UInt64) -> String {
        value.formatted(.number.grouping(.never).locale(locale))
    }
}
