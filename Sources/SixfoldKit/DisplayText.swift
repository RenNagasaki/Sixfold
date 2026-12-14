import CoreAudio
import Foundation

public enum StatusMessage: Equatable, Sendable {
    case microphoneDenied
    case deviceUnavailable
    case engine(EngineError)
    case soakLogFailed
    case outputMap(OutputMapProblem)
    case inputMap(InputMapProblem)
    case settings(SettingsError)
    /// Building the app's tap failed; retried automatically.
    case tapFailed(TapError)
    /// The tap delivers only zeros while the app plays: the audio capture permission is probably missing.
    case captureMissing(app: String)
    /// The audio capture prompt is open or not answered yet; every route waits for it.
    case capturePermissionPending
    /// App routes need macOS 14.4.
    case appRoutesUnavailable

    /// Messages that come with the button that opens the audio capture privacy pane.
    public var opensPrivacySettings: Bool {
        if case .captureMissing = self { return true }
        return false
    }
}

/// Why a running app route does not play yet, in precedence order; device and format waits come from the engine.
public enum AppRouteWait: Equatable, Sendable {
    case capturePermission
    case app(String)
    case appToPlay(String)
}

/// Why a route that is on has no engine route yet; the row message carries the cause of `.blocked`.
public enum RouteStartWait: Equatable, Sendable {
    case capturePermission
    case device(String)
    case blocked
}

public enum PrivacySettings {
    /// Opens "Screen & System Audio Recording" (spike Q16); the App opens it with `NSWorkspace`.
    public static let audioCaptureURL = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_AudioCapture")!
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

/// Route warnings and notes shared by the menu and the settings window.
@MainActor
enum RouteNotes {
    /// Feedback channels of a same-device route, or double playback of an app route.
    static func warning(for key: RouteKey, controller: RoutesController, text: DisplayText) -> String? {
        if key.isApp {
            return controller.hasDoublePlayback(key) ? text.doublePlaybackWarning(app: controller.displayName(uid: key.inputUID)) : nil
        }
        return text.feedbackWarning(controller.feedbackChannels(for: key))
    }

    static func mutedByOtherRoute(for key: RouteKey, controller: RoutesController, text: DisplayText) -> String? {
        controller.isMutedByOtherRoute(key) ? text.mutedByOtherRouteNote(app: controller.displayName(uid: key.inputUID)) : nil
    }
}

/// The autostart toggle as the menu and the General page show it.
public struct AutostartRow: Equatable, Sendable {
    public let label: String
    public let isOn: Bool
    public let canToggle: Bool
    /// Why the toggle is disabled, or what the user still has to do for an on login item.
    public let hintText: String?
    /// The hint comes with a button that calls `openLoginItems()` on the model.
    public let opensLoginItems: Bool
    public let openLoginItemsLabel: String
    public let errorText: String?
}

/// Localized texts shared by the menu and the settings window.
public struct DisplayText: Sendable {
    public let l10n: L10n

    public init(l10n: L10n) {
        self.l10n = l10n
    }

    public func routeLabel(input: String, output: String) -> String {
        l10n(.routeLabel, input, output)
    }

    /// Off while off; the start wait while on without an engine route; format and mode while active; the waiting
    /// state with its reason. An app route's wait for the permission or the app wins over the engine state; waiting
    /// to play only shows while priming or running.
    public func routeStatus(
        isEnabled: Bool, stats: RouteStats, mode: RouteMode, appWait: AppRouteWait? = nil, startWait: RouteStartWait? = nil
    ) -> String {
        guard isEnabled else { return l10n(.statusOff) }
        switch startWait {
        case .capturePermission: return l10n(.statusWaitingCapture)
        case .device(let name): return l10n(.statusWaitingFor, name)
        case .blocked: return l10n(.statusWaitingBlocked)
        case nil: break
        }
        switch appWait {
        case .capturePermission: return l10n(.statusWaitingCapture)
        case .app(let name): return l10n(.statusWaitingFor, name)
        case .appToPlay(let name) where stats.state.isActive: return l10n(.statusWaitingAppToPlay, name)
        default: break
        }
        switch stats.state {
        case .priming, .running:
            let active: L10nKey = stats.activeMode == .passthrough ? .modePassthrough : .modeUpmix
            let setting: L10nKey = mode == .auto ? .statusSettingAuto : .statusSettingManual
            return l10n(.statusRunning, l10n(Self.formatKey(stats.inputFormat)), l10n(active), l10n(setting))
        case .waitingDevice:
            return withReason(l10n(.statusWaitingDevice), stats: stats)
        case .waitingFormat:
            return withReason(l10n(.statusWaitingFormat), stats: stats)
        case .idle:
            return l10n(.statusNotRunning)
        }
    }

    /// The last failed start wins over the interruption that made the route wait.
    public func waitingReason(_ stats: RouteStats) -> String? {
        if let error = stats.lastError {
            return reason(error)
        }
        return stats.lastInterruption.map(interruption)
    }

    public func interruption(_ interruption: RouteInterruption) -> String {
        switch interruption {
        case .deviceLost: l10n(.reasonDeviceLost)
        case .formatChanged: l10n(.reasonFormatChanged)
        }
    }

    public func reason(_ error: EngineError) -> String {
        switch error {
        case .deviceNotFound: l10n(.reasonDeviceNotFound)
        case .channelOutOfRange: l10n(.reasonChannelOutOfRange)
        case .formatUnsupported: l10n(.reasonFormatUnsupported)
        case .deviceStartFailed: l10n(.reasonDeviceStartFailed)
        default: l10n(.reasonErrorCode, String(error.code))
        }
    }

    private func withReason(_ base: String, stats: RouteStats) -> String {
        waitingReason(stats).map { l10n(.statusWithReason, base, $0) } ?? base
    }

    /// `name` turns a device UID into the name shown to the user.
    public func message(_ message: StatusMessage, name: (String) -> String) -> String {
        switch message {
        case .microphoneDenied: l10n(.messageMicrophoneDenied)
        case .deviceUnavailable: l10n(.messageDeviceUnavailable)
        case .soakLogFailed: l10n(.messageSoakLogFailed)
        case .outputMap(.outOfRange(let role, let channel, let available)):
            l10n(.messageOutputMapOutOfRange, channelLabel(channel), shortName(role), l10n.integer(UInt64(available)))
        case .outputMap(.duplicate(let first, let second, let channel)):
            l10n(.messageOutputMapDuplicate, shortName(first), shortName(second), channelLabel(channel))
        case .inputMap(.outOfRange(let role, let channel, let available)):
            l10n(.messageInputMapOutOfRange, channelLabel(channel), shortName(role), l10n.integer(UInt64(available)))
        case .inputMap(.duplicate(let first, let second, let channel)):
            l10n(.messageInputMapDuplicate, shortName(first), shortName(second), channelLabel(channel))
        case .settings(.duplicateRoute(let key)):
            l10n(.messageDuplicateRoute, name(key.inputUID), name(key.outputUID))
        case .settings(.tooManyRoutes(let outputUID)):
            l10n(.messageTooManyRoutes, name(outputUID), l10n.integer(UInt64(SixfoldSettings.maxRoutesPerOutput)))
        case .engine(let error): self.error(error)
        case .tapFailed(let error): tapError(error)
        case .captureMissing(let app): l10n(.messageCaptureMissing, app)
        case .capturePermissionPending: l10n(.statusWaitingCapture)
        case .appRoutesUnavailable: l10n(.noteAppRoutesUnavailable)
        }
    }

    @MainActor
    public func autostartRow(_ model: AutostartModel) -> AutostartRow {
        AutostartRow(
            label: l10n(.autostart),
            isOn: model.isOn,
            canToggle: model.isAvailable,
            hintText: autostartHint(model.status),
            opensLoginItems: model.needsApproval,
            openLoginItemsLabel: l10n(.autostartOpenLoginItems),
            errorText: model.error.map(autostartError)
        )
    }

    public func autostartHint(_ status: LoginItemStatus) -> String? {
        switch status {
        case .requiresApproval: l10n(.autostartRequiresApproval)
        case .unavailable: l10n(.autostartUnavailable)
        case .enabled, .disabled: nil
        }
    }

    public func autostartError(_ error: AutostartError) -> String {
        switch error {
        case .registerFailed: l10n(.autostartRegisterFailed)
        case .unregisterFailed: l10n(.autostartUnregisterFailed)
        }
    }

    public func tapError(_ error: TapError) -> String {
        switch error {
        case .unavailable: l10n(.noteAppRoutesUnavailable)
        case .processGone: l10n(.messageTapProcessGone)
        case .failed(let status): l10n(.messageTapFailed, String(status))
        case .serviceRestarted: l10n(.messageTapFailed, String(kAudioHardwareUnspecifiedError))
        }
    }

    public func appOutputLabel(_ behavior: AppOutputBehavior) -> String {
        switch behavior {
        case .muteWhileRouted: l10n(.appOutputMute)
        case .keepPlaying: l10n(.appOutputKeep)
        }
    }

    public func doublePlaybackWarning(app: String) -> String {
        l10n(.warningDoublePlayback, app)
    }

    public func mutedByOtherRouteNote(app: String) -> String {
        l10n(.noteMutedByOtherRoute, app)
    }

    /// "UMC 1820: 8 channels"
    public func tappedDeviceSummary(device: String, channels: Int) -> String {
        l10n(.settingsTappedDevice, device, l10n.integer(UInt64(max(channels, 0))))
    }

    public func error(_ error: EngineError) -> String {
        switch error {
        case .deviceNotFound: l10n(.errorDeviceNotFound)
        case .channelOutOfRange: l10n(.errorChannelOutOfRange)
        case .formatUnsupported: l10n(.errorFormatUnsupported)
        case .deviceStartFailed: l10n(.errorDeviceStartFailed)
        case .alreadyRunning: l10n(.errorAlreadyRunning)
        case .notRunning: l10n(.errorNotRunning)
        case .invalidArgument: l10n(.errorInvalidArgument)
        case .tooManyRoutes: l10n(.errorTooManyRoutes)
        case .routeNotFound: l10n(.errorRouteNotFound)
        case .duplicateRoute: l10n(.errorDuplicateRoute)
        case .outputMapConflict: l10n(.errorOutputMapConflict)
        case .notImplemented: l10n(.errorNotImplemented)
        case .unknown(let code): l10n(.errorUnknown, String(code))
        }
    }

    public func state(_ state: RouteState) -> String {
        switch state {
        case .idle: l10n(.stateIdle)
        case .priming: l10n(.statePriming)
        case .running: l10n(.stateRunning)
        case .waitingDevice: l10n(.stateWaitingDevice)
        case .waitingFormat: l10n(.stateWaitingFormat)
        }
    }

    public func channelLabel(_ channel: UInt32) -> String {
        l10n.integer(UInt64(channel) + 1)
    }

    /// "3-8" for a contiguous map, otherwise the device channels in L R C LFE Ls Rs order.
    public func outputChannels(_ map: OutputChannelMap) -> String {
        if let first = map.contiguousStart {
            return "\(channelLabel(first))-\(channelLabel(first + UInt32(map.channels.count) - 1))"
        }
        return map.channels.map(channelLabel).joined(separator: ", ")
    }

    public func feedbackWarning(_ channels: [UInt32]) -> String? {
        guard !channels.isEmpty else { return nil }
        return l10n(.warningFeedback, channels.map(channelLabel).joined(separator: ", "))
    }

    public func shortName(_ channel: OutputChannel) -> String {
        l10n(Self.shortKey(InputRole(rawValue: channel.rawValue)!))
    }

    public func shortName(_ role: InputRole) -> String {
        l10n(Self.shortKey(role))
    }

    public func longName(_ channel: OutputChannel) -> String {
        l10n(Self.longKey(InputRole(rawValue: channel.rawValue)!))
    }

    public func longName(_ role: InputRole) -> String {
        l10n(Self.longKey(role))
    }

    public func inputChannelLabel(_ role: InputRole) -> String {
        l10n(.inputChannelFor, longName(role))
    }

    public func outputChannelLabel(_ channel: OutputChannel) -> String {
        l10n(.outputChannelFor, longName(channel))
    }

    public func testToneLabel(_ channel: OutputChannel) -> String {
        l10n(.testToneChannel, longName(channel))
    }

    public func modeLabel(_ mode: RouteMode) -> String {
        switch mode {
        case .auto: l10n(.modeAuto)
        case .upmix: l10n(.modeUpmix)
        case .passthrough: l10n(.modePassthrough)
        }
    }

    public func crossoverLabel(_ hz: Float) -> String {
        l10n(.formatHertz, l10n.number(Double(hz), fractionDigits: 0))
    }

    /// Zero without a sign, every other trim with one: "+1.5 dB", "-12.0 dB".
    public func trimText(_ db: Float) -> String {
        let value = Double(db)
        let number = value == 0 ? l10n.number(0, fractionDigits: 1) : l10n.signedNumber(value, fractionDigits: 1)
        return l10n(.formatDb, number)
    }

    public func delayText(_ ms: Float) -> String {
        l10n(.formatMilliseconds, l10n.number(Double(ms), fractionDigits: 1))
    }

    public func calibrationLevelLabel(_ channel: OutputChannel) -> String {
        l10n(.formatLabeled, l10n(.calibrationLevel), longName(channel))
    }

    public func calibrationDelayLabel(_ channel: OutputChannel) -> String {
        l10n(.formatLabeled, l10n(.calibrationDelay), longName(channel))
    }

    public func secondsText(_ seconds: Float) -> String {
        l10n(.formatSeconds, l10n.number(Double(seconds), fractionDigits: 0))
    }

    public func percentText(_ fraction: Float) -> String {
        l10n(.formatPercent, l10n.number(Double(fraction * 100), fractionDigits: 0))
    }

    public var speakerGroups: [SpeakerGroup] {
        [
            SpeakerGroup(id: .smallMains, mask: .mains, label: l10n(.smallMains)),
            SpeakerGroup(id: .smallCenter, mask: .center, label: l10n(.smallCenter)),
            SpeakerGroup(id: .smallSurrounds, mask: .surrounds, label: l10n(.smallSurrounds)),
        ]
    }

    /// Input rows only for the wired roles, then one row per output channel.
    public func meterRows(input: [MeterReading]?, wiredRoles: [InputRole], output: [MeterReading]) -> [MeterRow] {
        let inputs = input.map { readings in
            wiredRoles.map { role in
                meterRow(
                    id: "in.\(role.rawValue)", isInput: true, shortLabel: shortName(role),
                    accessibilityLabel: l10n(.meterInput, longName(role)), reading: readings[role.rawValue]
                )
            }
        } ?? []
        let outputs = OutputChannel.allCases.map { channel in
            meterRow(
                id: "out.\(channel.rawValue)", isInput: false, shortLabel: shortName(channel),
                accessibilityLabel: l10n(.meterOutput, longName(channel)), reading: output[channel.rawValue]
            )
        }
        return inputs + outputs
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

    public func routeCounters(_ s: RouteStats) -> [CounterRow] {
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
            row(.counterState, state(s.state)),
            row(.counterFill, fill),
            row(.counterDrift, l10n(.formatPpm, l10n.signedNumber(s.driftPpm, fractionDigits: 1))),
            row(.counterRatio, l10n.number(s.ratio, fractionDigits: 6)),
            row(.counterUnderruns, l10n.integer(s.underruns)),
            row(.counterOverruns, l10n.integer(s.overruns)),
            row(.counterExcessDiscards, l10n.integer(s.excessDiscards)),
            row(.counterOverloads, l10n(.formatPair, l10n.integer(s.inputOverloads), l10n.integer(s.outputOverloads))),
            row(.counterLatency, l10n(.formatMilliseconds, l10n.number(s.internalLatencyMs, fractionDigits: 1))),
            row(.counterInputGaps, gaps(s.inputDiscontinuities, frames: s.lastInputGapFrames, at: s.lastInputGapSec)),
            row(.counterOutputGaps, gaps(s.outputDiscontinuities, frames: s.lastOutputGapFrames, at: s.lastOutputGapSec)),
            row(.counterModeSwitches, l10n.integer(s.modeSwitches)),
            row(.counterSeamFades, l10n.integer(s.inputSeamFades)),
            row(.counterSeamsSkipped, l10n.integer(s.inputSeamsSkipped)),
            row(.counterGapFades, l10n.integer(s.outputGapFades)),
            row(.counterRestarts, l10n.integer(s.restarts)),
            row(.counterLastInterruption, s.lastInterruption.map(interruption) ?? unavailable),
            row(.counterLastError, s.lastError.map(reason) ?? unavailable),
            row(.counterInputSignal, l10n.integer(s.inputSignalCycles)),
        ]
    }

    public func outputCounters(_ s: OutputStats) -> [CounterRow] {
        [
            row(.counterOutputRoutes, l10n.integer(UInt64(s.routes))),
            row(.counterState, l10n(s.isRunning ? .stateRunning : .stateIdle)),
            row(.counterRate, s.rate > 0 ? l10n(.formatHertz, l10n.number(s.rate, fractionDigits: 0)) : l10n(.valueUnavailable)),
            row(.counterBuffer, l10n(.formatFrames, l10n.integer(UInt64(s.bufferFrames)))),
            row(.counterLookahead, l10n(.formatMilliseconds, l10n.number(s.lookaheadMs, fractionDigits: 1))),
            row(.counterLimiterEngagements, l10n.integer(s.limiterEngagements)),
            row(.counterLimiterMaxReduction, l10n(.formatDb, l10n.number(s.limiterMaxReductionDb, fractionDigits: 1))),
            row(.counterOutputGaps, l10n.integer(s.outputDiscontinuities)),
        ]
    }

    private func row(_ key: L10nKey, _ value: String) -> CounterRow {
        CounterRow(id: key, label: l10n(key), value: value)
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

    private static func formatKey(_ format: InputFormat) -> L10nKey {
        switch format {
        case .none: .inputFormatNone
        case .stereo: .inputFormatStereo
        case .surround51: .inputFormat51
        case .surround71: .inputFormat71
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
}
