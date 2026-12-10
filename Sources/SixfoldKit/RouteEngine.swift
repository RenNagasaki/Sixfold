import SixfoldEngine

@MainActor
public protocol RouteEngine: AnyObject {
    func start(_ config: RouteConfig) throws(EngineError)
    func stop() throws(EngineError)
    func setIntensity(_ intensity: Float) throws(EngineError)
    func setBassManagement(smallSpeakers: SpeakerMask, crossoverHz: Float, lfeGainDb: Float) throws(EngineError)
    func setTestTone(_ channel: OutputChannel?) throws(EngineError)
    func setMode(_ mode: RouteMode) throws(EngineError)
    func setDetectHold(_ seconds: Float) throws(EngineError)
    func stats() throws(EngineError) -> RouteStats
    func meters() throws(EngineError) -> RouteMeters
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

    public func start(_ config: RouteConfig) throws(EngineError) {
        var c = config.cValue
        try EngineError.check(sf_engine_start(handle, &c))
    }

    public func stop() throws(EngineError) {
        try EngineError.check(sf_engine_stop(handle))
    }

    public func setIntensity(_ intensity: Float) throws(EngineError) {
        try EngineError.check(sf_engine_set_intensity(handle, intensity))
    }

    public func setBassManagement(smallSpeakers: SpeakerMask, crossoverHz: Float, lfeGainDb: Float) throws(EngineError) {
        try EngineError.check(sf_engine_set_bass_management(handle, smallSpeakers.rawValue, crossoverHz, lfeGainDb))
    }

    public func setTestTone(_ channel: OutputChannel?) throws(EngineError) {
        try EngineError.check(sf_engine_set_test_tone(handle, Int32(channel?.rawValue ?? -1)))
    }

    public func setMode(_ mode: RouteMode) throws(EngineError) {
        try EngineError.check(sf_engine_set_mode(handle, mode.rawValue))
    }

    public func setDetectHold(_ seconds: Float) throws(EngineError) {
        try EngineError.check(sf_engine_set_detect_hold(handle, seconds))
    }

    public func stats() throws(EngineError) -> RouteStats {
        var stats = SfStats()
        try EngineError.check(sf_engine_get_stats(handle, &stats))
        return RouteStats(stats)
    }

    public func meters() throws(EngineError) -> RouteMeters {
        var meters = SfMeters()
        try EngineError.check(sf_engine_get_meters(handle, &meters))
        return RouteMeters(meters)
    }
}
