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

    case stateIdle = "state.idle"
    case statePriming = "state.priming"
    case stateRunning = "state.running"
    case stateDeviceLost = "state.deviceLost"
    case stateFormatChanged = "state.formatChanged"

    case formatHertz = "format.hertz"
    case formatMilliseconds = "format.ms"
    case formatMillisecondsPair = "format.ms.pair"
    case formatPpm = "format.ppm"
    case formatPair = "format.pair"
    case formatLabeled = "format.labeled"
    case formatDbfs = "format.dbfs"
    case formatPercent = "format.percent"
    case formatGaps = "format.gaps"
    case formatSeconds = "format.seconds"
    case valueUnavailable = "format.unavailable"

    case messageMicrophoneDenied = "message.microphoneDenied"
    case messageDeviceUnavailable = "message.deviceUnavailable"
    case messageDeviceLost = "message.routeStopped.deviceLost"
    case messageFormatChanged = "message.routeStopped.formatChanged"
    case messageSoakLogFailed = "message.soakLogFailed"
    case messageOutputMapOutOfRange = "message.outputMap.outOfRange"
    case messageOutputMapDuplicate = "message.outputMap.duplicate"
    case messageInputMapOutOfRange = "message.inputMap.outOfRange"
    case messageInputMapDuplicate = "message.inputMap.duplicate"

    case errorDeviceNotFound = "error.deviceNotFound"
    case errorChannelOutOfRange = "error.channelOutOfRange"
    case errorFormatUnsupported = "error.formatUnsupported"
    case errorDeviceStartFailed = "error.deviceStartFailed"
    case errorAlreadyRunning = "error.alreadyRunning"
    case errorNotRunning = "error.notRunning"
    case errorInvalidArgument = "error.invalidArgument"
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
