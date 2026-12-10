import CoreAudio
import SixfoldEngine

public enum OutputChannel: Int, CaseIterable, Sendable, Identifiable {
    case left = 0, right, center, lfe, leftSurround, rightSurround

    public var id: Int { rawValue }
}

public enum OutputMapProblem: Equatable, Sendable {
    case outOfRange(OutputChannel, channel: UInt32, available: Int)
    case duplicate(OutputChannel, OutputChannel, channel: UInt32)
}

/// 0-based device output channel per role L R C LFE Ls Rs.
public struct OutputChannelMap: Hashable, Sendable {
    public private(set) var channels: [UInt32]

    public init?(channels: [UInt32]) {
        guard channels.count == OutputChannel.allCases.count else { return nil }
        self.channels = channels
    }

    public static let identity = OutputChannelMap.contiguous(from: 0)

    public static func contiguous(from first: UInt32) -> OutputChannelMap {
        OutputChannelMap(channels: OutputChannel.allCases.map { first + UInt32($0.rawValue) })!
    }

    public subscript(role: OutputChannel) -> UInt32 {
        get { channels[role.rawValue] }
        set { channels[role.rawValue] = newValue }
    }

    /// The first channel when the map is contiguous, otherwise nil.
    public var contiguousStart: UInt32? {
        self == .contiguous(from: channels[0]) ? channels[0] : nil
    }

    /// Checked in the order of the C API: channel range before duplicates.
    public func problem(outputChannels: Int) -> OutputMapProblem? {
        for role in OutputChannel.allCases where Int(self[role]) >= outputChannels {
            return .outOfRange(role, channel: self[role], available: outputChannels)
        }
        for role in OutputChannel.allCases {
            if let other = OutputChannel.allCases.first(where: { $0.rawValue > role.rawValue && self[$0] == self[role] }) {
                return .duplicate(role, other, channel: self[role])
            }
        }
        return nil
    }

    public static func firstChannelOptions(outputChannels: Int) -> [UInt32] {
        let count = outputChannels - OutputChannel.allCases.count + 1
        return count > 0 ? (0..<UInt32(count)).map { $0 } : []
    }
}

public struct SpeakerMask: OptionSet, Hashable, Sendable {
    public let rawValue: UInt32

    public init(rawValue: UInt32) {
        self.rawValue = rawValue
    }

    public static let left = SpeakerMask(rawValue: 1 << 0)
    public static let right = SpeakerMask(rawValue: 1 << 1)
    public static let center = SpeakerMask(rawValue: 1 << 2)
    public static let lfe = SpeakerMask(rawValue: 1 << 3)
    public static let leftSurround = SpeakerMask(rawValue: 1 << 4)
    public static let rightSurround = SpeakerMask(rawValue: 1 << 5)

    public static let mains: SpeakerMask = [.left, .right]
    public static let surrounds: SpeakerMask = [.leftSurround, .rightSurround]
    public static let all: SpeakerMask = [.left, .right, .center, .lfe, .leftSurround, .rightSurround]
}

public enum InputRole: Int, CaseIterable, Sendable, Identifiable {
    case left = 0, right, center, lfe, leftSurround, rightSurround, leftBack, rightBack

    public var id: Int { rawValue }

    public static let extras: [InputRole] = Array(allCases.dropFirst(2))

    public var isRequired: Bool { self == .left || self == .right }
}

public enum InputMapProblem: Equatable, Sendable {
    case outOfRange(InputRole, channel: UInt32, available: Int)
    case duplicate(InputRole, InputRole, channel: UInt32)
}

/// 0-based device input channel per role L R C LFE Ls Rs Lb Rb; L and R always wired, extras optional.
public struct InputChannelMap: Hashable, Sendable {
    public private(set) var channels: [UInt32?]

    public init?(channels: [UInt32?]) {
        guard channels.count == InputRole.allCases.count, channels[0] != nil, channels[1] != nil else { return nil }
        self.channels = channels
    }

    public init(left: UInt32, right: UInt32) {
        channels = [left, right] + Array(repeating: nil, count: InputRole.extras.count)
    }

    /// Wires each role while `first + role` exists; R falls back to L on a 1-channel device.
    public static func contiguous(from first: UInt32, channelCount: Int) -> InputChannelMap {
        let count = UInt64(max(channelCount, 0))
        let right = UInt64(first) + 1 < count ? first + 1 : first
        var map = InputChannelMap(left: first, right: right)
        for role in InputRole.extras where UInt64(first) + UInt64(role.rawValue) < count {
            map.channels[role.rawValue] = first + UInt32(role.rawValue)
        }
        return map
    }

    /// L/R on the first channels; extras only on 6- or 8-channel devices, so open inputs elsewhere never look like 5.1.
    public static func defaultMap(inputChannels: Int?) -> InputChannelMap {
        switch inputChannels {
        case 1: InputChannelMap(left: 0, right: 0)
        case let count? where count == 6 || count == 8: contiguous(from: 0, channelCount: count)
        default: InputChannelMap(left: 0, right: 1)
        }
    }

    public static func firstChannelOptions(inputChannels: Int) -> [UInt32] {
        guard inputChannels > 0 else { return [] }
        return (0...UInt32(max(inputChannels - 2, 0))).map { $0 }
    }

    public subscript(role: InputRole) -> UInt32? {
        get { channels[role.rawValue] }
        set {
            precondition(newValue != nil || !role.isRequired, "L and R must stay wired")
            channels[role.rawValue] = newValue
        }
    }

    public var left: UInt32 { channels[0]! }
    public var right: UInt32 { channels[1]! }

    public var wiredRoles: [InputRole] {
        InputRole.allCases.filter { self[$0] != nil }
    }

    /// The first channel when the map equals the contiguous map for this device, otherwise nil.
    public func contiguousStart(inputChannels: Int) -> UInt32? {
        self == .contiguous(from: left, channelCount: inputChannels) ? left : nil
    }

    /// Checked in the order of the C API: channel range before duplicates; L == R is allowed.
    public func problem(inputChannels: Int) -> InputMapProblem? {
        for role in wiredRoles where Int(self[role]!) >= inputChannels {
            return .outOfRange(role, channel: self[role]!, available: inputChannels)
        }
        for extra in InputRole.extras {
            guard let channel = self[extra] else { continue }
            if let other = InputRole.allCases.first(where: { $0.rawValue < extra.rawValue && self[$0] == channel }) {
                return .duplicate(other, extra, channel: channel)
            }
        }
        return nil
    }
}

public enum RouteMode: Int32, CaseIterable, Sendable, Identifiable {
    case auto = 0, upmix = 1, passthrough = 2

    public var id: Int32 { rawValue }
}

public enum InputFormat: Int32, CaseIterable, Sendable {
    case none = 0, stereo = 2, surround51 = 6, surround71 = 8

    public init(raw: Int32) {
        self = InputFormat(rawValue: raw) ?? .none
    }

    public var csvName: String {
        switch self {
        case .none: "none"
        case .stereo: "stereo"
        case .surround51: "5.1"
        case .surround71: "7.1"
        }
    }
}

public enum ActiveMode: Int32, CaseIterable, Sendable {
    case upmix = 0, passthrough = 1

    public init(raw: Int32) {
        self = ActiveMode(rawValue: raw) ?? .upmix
    }

    public var csvName: String {
        switch self {
        case .upmix: "upmix"
        case .passthrough: "passthrough"
        }
    }
}

public struct RouteConfig: Equatable, Sendable {
    public var inputDevice: AudioObjectID
    public var outputDevice: AudioObjectID
    public var inputMap: InputChannelMap
    public var outputMap: [UInt32]
    public var intensity: Float
    public var smallSpeakers: SpeakerMask
    public var crossoverHz: Float
    public var lfeGainDb: Float
    public var safetyMs: Float
    public var mode: RouteMode
    public var detectHoldSec: Float

    public init(
        inputDevice: AudioObjectID,
        outputDevice: AudioObjectID,
        inputMap: InputChannelMap,
        outputMap: [UInt32],
        intensity: Float,
        smallSpeakers: SpeakerMask,
        crossoverHz: Float,
        lfeGainDb: Float,
        safetyMs: Float,
        mode: RouteMode,
        detectHoldSec: Float
    ) {
        self.inputDevice = inputDevice
        self.outputDevice = outputDevice
        self.inputMap = inputMap
        self.outputMap = outputMap
        self.intensity = intensity
        self.smallSpeakers = smallSpeakers
        self.crossoverHz = crossoverHz
        self.lfeGainDb = lfeGainDb
        self.safetyMs = safetyMs
        self.mode = mode
        self.detectHoldSec = detectHoldSec
    }

    public static var defaults: RouteConfig {
        var config = SfRouteConfig()
        sf_route_config_default(&config)
        return RouteConfig(config)
    }

    /// Unknown mode values map to auto, as the engine would reject them anyway.
    public init(_ c: SfRouteConfig) {
        let map = c.output_map
        let e = c.input_extra
        let extras = [e.0, e.1, e.2, e.3, e.4, e.5].map { $0 == SF_CHANNEL_NONE ? nil : $0 }
        self.init(
            inputDevice: c.input_device,
            outputDevice: c.output_device,
            inputMap: InputChannelMap(channels: [c.input_left, c.input_right] + extras)!,
            outputMap: [map.0, map.1, map.2, map.3, map.4, map.5],
            intensity: c.intensity,
            smallSpeakers: SpeakerMask(rawValue: c.small_mask),
            crossoverHz: c.crossover_hz,
            lfeGainDb: c.lfe_gain_db,
            safetyMs: c.safety_ms,
            mode: RouteMode(rawValue: c.mode) ?? .auto,
            detectHoldSec: c.detect_hold_sec
        )
    }

    public var cValue: SfRouteConfig {
        precondition(outputMap.count == Int(SF_OUTPUT_CHANNELS), "output map needs one entry per output channel")
        let extras = InputRole.extras.map { inputMap[$0] ?? SF_CHANNEL_NONE }
        var c = SfRouteConfig()
        c.input_device = inputDevice
        c.output_device = outputDevice
        c.input_left = inputMap.left
        c.input_right = inputMap.right
        c.output_map = (outputMap[0], outputMap[1], outputMap[2], outputMap[3], outputMap[4], outputMap[5])
        c.intensity = intensity
        c.small_mask = smallSpeakers.rawValue
        c.crossover_hz = crossoverHz
        c.lfe_gain_db = lfeGainDb
        c.safety_ms = safetyMs
        c.input_extra = (extras[0], extras[1], extras[2], extras[3], extras[4], extras[5])
        c.mode = mode.rawValue
        c.detect_hold_sec = detectHoldSec
        return c
    }
}

public enum RouteState: Equatable, Sendable, CaseIterable {
    case idle, priming, running, stoppedDeviceLost, stoppedFormatChanged

    public init(_ c: SfRouteState) {
        switch c {
        case SF_ROUTE_PRIMING: self = .priming
        case SF_ROUTE_RUNNING: self = .running
        case SF_ROUTE_STOPPED_DEVICE_LOST: self = .stoppedDeviceLost
        case SF_ROUTE_STOPPED_FORMAT_CHANGED: self = .stoppedFormatChanged
        default: self = .idle
        }
    }

    public var isActive: Bool {
        self == .priming || self == .running
    }

    public var isStopped: Bool {
        self == .stoppedDeviceLost || self == .stoppedFormatChanged
    }

    public var csvName: String {
        switch self {
        case .idle: "idle"
        case .priming: "priming"
        case .running: "running"
        case .stoppedDeviceLost: "stopped_device_lost"
        case .stoppedFormatChanged: "stopped_format_changed"
        }
    }
}

public struct RouteStats: Equatable, Sendable {
    public var state: RouteState = .idle
    public var inputRate: Double = 0
    public var outputRate: Double = 0
    public var inputBufferFrames: UInt32 = 0
    public var outputBufferFrames: UInt32 = 0
    public var fillFrames: Double = 0
    public var targetFillFrames: Double = 0
    public var ratio: Double = 0
    public var driftPpm: Double = 0
    public var underruns: UInt64 = 0
    public var overruns: UInt64 = 0
    public var excessDiscards: UInt64 = 0
    public var inputOverloads: UInt64 = 0
    public var outputOverloads: UInt64 = 0
    public var inputRateScalar: Double = 0
    public var outputRateScalar: Double = 0
    public var internalLatencyMs: Double = 0
    public var inputCallbacks: UInt64 = 0
    public var outputCallbacks: UInt64 = 0
    public var inputDiscontinuities: UInt64 = 0
    public var outputDiscontinuities: UInt64 = 0
    public var lastInputGapFrames: Double = 0
    public var lastOutputGapFrames: Double = 0
    public var lastInputGapSec: Double = 0
    public var lastOutputGapSec: Double = 0
    public var inputFormat: InputFormat = .none
    public var activeMode: ActiveMode = .upmix
    public var modeSwitches: UInt64 = 0
    public var inputSeamFades: UInt64 = 0
    public var outputGapFades: UInt64 = 0
    public var inputSeamsSkipped: UInt64 = 0

    public init() {}

    public init(_ c: SfStats) {
        state = RouteState(c.state)
        inputRate = c.input_rate
        outputRate = c.output_rate
        inputBufferFrames = c.input_buffer_frames
        outputBufferFrames = c.output_buffer_frames
        fillFrames = c.fill_frames
        targetFillFrames = c.target_fill_frames
        ratio = c.ratio
        driftPpm = c.drift_ppm
        underruns = c.underruns
        overruns = c.overruns
        excessDiscards = c.excess_discards
        inputOverloads = c.input_overloads
        outputOverloads = c.output_overloads
        inputRateScalar = c.input_rate_scalar
        outputRateScalar = c.output_rate_scalar
        internalLatencyMs = c.internal_latency_ms
        inputCallbacks = c.input_callbacks
        outputCallbacks = c.output_callbacks
        inputDiscontinuities = c.input_discontinuities
        outputDiscontinuities = c.output_discontinuities
        lastInputGapFrames = c.last_input_gap_frames
        lastOutputGapFrames = c.last_output_gap_frames
        lastInputGapSec = c.last_input_gap_sec
        lastOutputGapSec = c.last_output_gap_sec
        inputFormat = InputFormat(raw: c.input_format)
        activeMode = ActiveMode(raw: c.active_mode)
        modeSwitches = c.mode_switches
        inputSeamFades = c.input_seam_fades
        outputGapFades = c.output_gap_fades
        inputSeamsSkipped = c.input_seams_skipped
    }
}

/// Input arrays have one entry per `InputRole` (0 for unwired roles), output arrays one per `OutputChannel`.
public struct RouteMeters: Equatable, Sendable {
    public var inputPeak: [Float]
    public var inputRms: [Float]
    public var outputPeak: [Float]
    public var outputRms: [Float]

    public init(
        inputPeak: [Float] = Array(repeating: 0, count: InputRole.allCases.count),
        inputRms: [Float] = Array(repeating: 0, count: InputRole.allCases.count),
        outputPeak: [Float] = Array(repeating: 0, count: OutputChannel.allCases.count),
        outputRms: [Float] = Array(repeating: 0, count: OutputChannel.allCases.count)
    ) {
        self.inputPeak = inputPeak
        self.inputRms = inputRms
        self.outputPeak = outputPeak
        self.outputRms = outputRms
    }

    public init(_ c: SfMeters) {
        let peak = c.output_peak
        let rms = c.output_rms
        let ep = c.input_extra_peak
        let er = c.input_extra_rms
        self.init(
            inputPeak: [c.input_peak.0, c.input_peak.1, ep.0, ep.1, ep.2, ep.3, ep.4, ep.5],
            inputRms: [c.input_rms.0, c.input_rms.1, er.0, er.1, er.2, er.3, er.4, er.5],
            outputPeak: [peak.0, peak.1, peak.2, peak.3, peak.4, peak.5],
            outputRms: [rms.0, rms.1, rms.2, rms.3, rms.4, rms.5]
        )
    }
}

public enum EngineError: Error, Hashable, Sendable {
    case deviceNotFound
    case channelOutOfRange
    case formatUnsupported
    case deviceStartFailed
    case alreadyRunning
    case notRunning
    case invalidArgument
    case notImplemented
    case unknown(Int32)

    public init?(code: Int32) {
        switch Int(code) {
        case SF_OK: return nil
        case SF_ERR_DEVICE_NOT_FOUND: self = .deviceNotFound
        case SF_ERR_CHANNEL_OUT_OF_RANGE: self = .channelOutOfRange
        case SF_ERR_FORMAT_UNSUPPORTED: self = .formatUnsupported
        case SF_ERR_DEVICE_START_FAILED: self = .deviceStartFailed
        case SF_ERR_ALREADY_RUNNING: self = .alreadyRunning
        case SF_ERR_NOT_RUNNING: self = .notRunning
        case SF_ERR_INVALID_ARGUMENT: self = .invalidArgument
        case SF_ERR_NOT_IMPLEMENTED: self = .notImplemented
        default: self = .unknown(code)
        }
    }

    public static func check(_ code: Int32) throws(EngineError) {
        if let error = EngineError(code: code) {
            throw error
        }
    }
}
