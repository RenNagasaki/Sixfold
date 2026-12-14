import SixfoldEngine

/// Engine handle of one enable session of a route; a new id on every `addRoute`.
public struct RouteID: Hashable, Sendable, CustomStringConvertible {
    public let rawValue: UInt32

    public init(rawValue: UInt32) {
        self.rawValue = rawValue
    }

    public var description: String { String(rawValue) }
}

@MainActor
public protocol RouteEngine: AnyObject {
    /// The engine owns the route from here on: it waits for absent devices and restarts it by itself.
    func addRoute(_ config: RouteConfig, inputUID: String, outputUID: String) throws(EngineError) -> RouteID
    func removeRoute(_ route: RouteID) throws(EngineError)
    func setIntensity(_ intensity: Float, for route: RouteID) throws(EngineError)
    func setMode(_ mode: RouteMode, for route: RouteID) throws(EngineError)
    func setDetectHold(_ seconds: Float, for route: RouteID) throws(EngineError)
    /// Blocks up to about 100 ms on a priming or running route (rebuild without counting a restart).
    func setInputMap(_ map: InputChannelMap, for route: RouteID) throws(EngineError)
    func setBassManagement(outputUID: String, smallSpeakers: SpeakerMask, crossoverHz: Float, lfeGainDb: Float) throws(EngineError)
    func setTestTone(outputUID: String, _ channel: OutputChannel?) throws(EngineError)
    /// Six values each in `OutputChannel` order; applied live without a restart.
    func setCalibration(outputUID: String, trimDb: [Float], delayMs: [Float]) throws(EngineError)
    func routeStats(_ route: RouteID) throws(EngineError) -> RouteStats
    func routeMeters(_ route: RouteID) throws(EngineError) -> RouteMeters
    func outputStats(outputUID: String) throws(EngineError) -> OutputStats
    func outputMeters(outputUID: String) throws(EngineError) -> OutputMeters
}

@MainActor
public final class CoreRouteEngine: RouteEngine {
    // The handle is only touched from the main actor; deinit needs it to free the engine.
    nonisolated(unsafe) private let handle: OpaquePointer

    public init() {
        guard let handle = sf_engine_create() else {
            fatalError("sf_engine_create failed: out of memory")
        }
        self.handle = handle
    }

    deinit {
        sf_engine_destroy(handle)
    }

    public func addRoute(_ config: RouteConfig, inputUID: String, outputUID: String) throws(EngineError) -> RouteID {
        var c = config.cValue
        var id: SfRouteId = 0
        try EngineError.check(sf_engine_add_route(handle, &c, inputUID, outputUID, &id))
        return RouteID(rawValue: id)
    }

    public func removeRoute(_ route: RouteID) throws(EngineError) {
        try EngineError.check(sf_engine_remove_route(handle, route.rawValue))
    }

    public func setIntensity(_ intensity: Float, for route: RouteID) throws(EngineError) {
        try EngineError.check(sf_engine_set_route_intensity(handle, route.rawValue, intensity))
    }

    public func setMode(_ mode: RouteMode, for route: RouteID) throws(EngineError) {
        try EngineError.check(sf_engine_set_route_mode(handle, route.rawValue, mode.rawValue))
    }

    public func setDetectHold(_ seconds: Float, for route: RouteID) throws(EngineError) {
        try EngineError.check(sf_engine_set_route_detect_hold(handle, route.rawValue, seconds))
    }

    public func setInputMap(_ map: InputChannelMap, for route: RouteID) throws(EngineError) {
        var extras = InputRole.extras.map { map[$0] ?? SF_CHANNEL_NONE }
        try EngineError.check(sf_engine_set_route_input_map(handle, route.rawValue, map.left, map.right, &extras))
    }

    public func setBassManagement(outputUID: String, smallSpeakers: SpeakerMask, crossoverHz: Float, lfeGainDb: Float) throws(EngineError) {
        try EngineError.check(sf_engine_set_output_bass_management(handle, outputUID, smallSpeakers.rawValue, crossoverHz, lfeGainDb))
    }

    public func setTestTone(outputUID: String, _ channel: OutputChannel?) throws(EngineError) {
        try EngineError.check(sf_engine_set_output_test_tone(handle, outputUID, Int32(channel?.rawValue ?? -1)))
    }

    public func setCalibration(outputUID: String, trimDb: [Float], delayMs: [Float]) throws(EngineError) {
        precondition(trimDb.count == Int(SF_OUTPUT_CHANNELS) && delayMs.count == Int(SF_OUTPUT_CHANNELS))
        var trim = trimDb
        var delay = delayMs
        try EngineError.check(sf_engine_set_output_calibration(handle, outputUID, &trim, &delay))
    }

    public func routeStats(_ route: RouteID) throws(EngineError) -> RouteStats {
        var stats = SfStats()
        try EngineError.check(sf_engine_get_route_stats(handle, route.rawValue, &stats))
        return RouteStats(stats)
    }

    public func routeMeters(_ route: RouteID) throws(EngineError) -> RouteMeters {
        var meters = SfMeters()
        try EngineError.check(sf_engine_get_route_meters(handle, route.rawValue, &meters))
        return RouteMeters(meters)
    }

    public func outputStats(outputUID: String) throws(EngineError) -> OutputStats {
        var stats = SfOutputStats()
        try EngineError.check(sf_engine_get_output_stats(handle, outputUID, &stats))
        return OutputStats(stats)
    }

    public func outputMeters(outputUID: String) throws(EngineError) -> OutputMeters {
        var meters = SfOutputMeters()
        try EngineError.check(sf_engine_get_output_meters(handle, outputUID, &meters))
        return OutputMeters(meters)
    }
}
