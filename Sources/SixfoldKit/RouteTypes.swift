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

public struct ChannelPair: Hashable, Sendable {
    public let left: UInt32
    public let right: UInt32

    public init(left: UInt32, right: UInt32) {
        self.left = left
        self.right = right
    }

    public static let first = ChannelPair(left: 0, right: 1)

    public var label: String {
        left == right ? "\(left + 1)" : "\(left + 1)/\(right + 1)"
    }

    public static func options(channelCount: Int) -> [ChannelPair] {
        guard channelCount > 0 else { return [] }
        return stride(from: 0, to: channelCount, by: 2).map { start in
            ChannelPair(left: UInt32(start), right: UInt32(min(start + 1, channelCount - 1)))
        }
    }
}

public struct RouteConfig: Equatable, Sendable {
    public var inputDevice: AudioObjectID
    public var outputDevice: AudioObjectID
    public var inputPair: ChannelPair
    public var outputMap: [UInt32]
    public var intensity: Float
    public var smallSpeakers: SpeakerMask
    public var crossoverHz: Float
    public var lfeGainDb: Float
    public var safetyMs: Float

    public init(
        inputDevice: AudioObjectID,
        outputDevice: AudioObjectID,
        inputPair: ChannelPair,
        outputMap: [UInt32],
        intensity: Float,
        smallSpeakers: SpeakerMask,
        crossoverHz: Float,
        lfeGainDb: Float,
        safetyMs: Float
    ) {
        self.inputDevice = inputDevice
        self.outputDevice = outputDevice
        self.inputPair = inputPair
        self.outputMap = outputMap
        self.intensity = intensity
        self.smallSpeakers = smallSpeakers
        self.crossoverHz = crossoverHz
        self.lfeGainDb = lfeGainDb
        self.safetyMs = safetyMs
    }

    public static var defaults: RouteConfig {
        var config = SfRouteConfig()
        sf_route_config_default(&config)
        return RouteConfig(config)
    }

    public init(_ c: SfRouteConfig) {
        let map = c.output_map
        self.init(
            inputDevice: c.input_device,
            outputDevice: c.output_device,
            inputPair: ChannelPair(left: c.input_left, right: c.input_right),
            outputMap: [map.0, map.1, map.2, map.3, map.4, map.5],
            intensity: c.intensity,
            smallSpeakers: SpeakerMask(rawValue: c.small_mask),
            crossoverHz: c.crossover_hz,
            lfeGainDb: c.lfe_gain_db,
            safetyMs: c.safety_ms
        )
    }

    public var cValue: SfRouteConfig {
        precondition(outputMap.count == Int(SF_OUTPUT_CHANNELS), "output map needs one entry per output channel")
        var c = SfRouteConfig()
        c.input_device = inputDevice
        c.output_device = outputDevice
        c.input_left = inputPair.left
        c.input_right = inputPair.right
        c.output_map = (outputMap[0], outputMap[1], outputMap[2], outputMap[3], outputMap[4], outputMap[5])
        c.intensity = intensity
        c.small_mask = smallSpeakers.rawValue
        c.crossover_hz = crossoverHz
        c.lfe_gain_db = lfeGainDb
        c.safety_ms = safetyMs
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
    }
}

public struct RouteMeters: Equatable, Sendable {
    public var inputPeak: [Float]
    public var inputRms: [Float]
    public var outputPeak: [Float]
    public var outputRms: [Float]

    public init(
        inputPeak: [Float] = [0, 0],
        inputRms: [Float] = [0, 0],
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
        self.init(
            inputPeak: [c.input_peak.0, c.input_peak.1],
            inputRms: [c.input_rms.0, c.input_rms.1],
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
