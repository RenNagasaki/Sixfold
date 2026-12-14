import Foundation
import SixfoldEngine
import SixfoldKit
import Testing

@Suite struct EngineMappingTests {
    @Test func defaultConfigMatchesTheContract() {
        #expect(RouteConfig.defaults == RouteConfig(
            inputMap: InputChannelMap(left: 0, right: 1),
            outputMap: [0, 1, 2, 3, 4, 5],
            intensity: 0.5,
            smallSpeakers: [],
            crossoverHz: 80,
            lfeGainDb: 0,
            safetyMs: 2,
            mode: .auto,
            detectHoldSec: 10
        ))
    }

    @Test func configSurvivesTheRoundTripThroughTheCStructWithoutDeviceIds() {
        let config = RouteConfig(
            inputMap: InputChannelMap(channels: [4, 5, 0, nil, 2, 3, nil, 7])!,
            outputMap: [5, 4, 3, 2, 1, 0],
            intensity: 0.3,
            smallSpeakers: [.left, .right, .center],
            crossoverHz: 120,
            lfeGainDb: -3,
            safetyMs: 7,
            mode: .passthrough,
            detectHoldSec: 42,
            channelTrimDb: [1.5, -3, 0, 12, -12, 0.5],
            channelDelayMs: [0.1, 2.5, 30, 0, 12.3, 7]
        )

        let c = config.cValue

        #expect(c.input_device == 0)
        #expect(c.output_device == 0)
        #expect(c.output_map.0 == 5)
        #expect(c.output_map.5 == 0)
        #expect(c.small_mask == 0b111)
        #expect(c.input_left == 4)
        #expect(c.input_right == 5)
        #expect(c.input_extra == (0, SF_CHANNEL_NONE, 2, 3, SF_CHANNEL_NONE, 7))
        #expect(c.mode == Int32(SF_MODE_PASSTHROUGH.rawValue))
        #expect(c.detect_hold_sec == 42)
        #expect(c.output_trim_db == (1.5, -3, 0, 12, -12, 0.5))
        #expect(c.output_delay_ms == (0.1, 2.5, 30, 0, 12.3, 7))
        #expect(RouteConfig(c) == config)
    }

    @Test func defaultsCValueEqualsTheCDefaultFieldByField() {
        var expected = SfRouteConfig()
        sf_route_config_default(&expected)

        let c = RouteConfig.defaults.cValue

        #expect(c.input_left == expected.input_left)
        #expect(c.input_right == expected.input_right)
        #expect(c.output_map == expected.output_map)
        #expect(c.intensity == expected.intensity)
        #expect(c.small_mask == expected.small_mask)
        #expect(c.crossover_hz == expected.crossover_hz)
        #expect(c.lfe_gain_db == expected.lfe_gain_db)
        #expect(c.safety_ms == expected.safety_ms)
        #expect(c.input_extra == expected.input_extra)
        #expect(c.mode == expected.mode)
        #expect(c.detect_hold_sec == expected.detect_hold_sec)
        #expect(c.output_trim_db == expected.output_trim_db)
        #expect(c.output_delay_ms == expected.output_delay_ms)
        #expect(RouteConfig.defaults.channelTrimDb == [0, 0, 0, 0, 0, 0])
        #expect(RouteConfig.defaults.channelDelayMs == [0, 0, 0, 0, 0, 0])
    }

    @Test(arguments: [
        (UInt32(0), RouteState.idle), (1, .priming), (2, .running), (3, .idle), (4, .idle), (5, .waitingDevice),
        (6, .waitingFormat), (42, .idle),
    ])
    func routeStateMapsEveryCValueAndUnknownToIdle(raw: UInt32, expected: RouteState) {
        #expect(RouteState(SfRouteState(rawValue: raw)) == expected)
    }

    @Test func waitingStatesAreNotActive() {
        #expect(RouteState.allCases.filter(\.isActive) == [.priming, .running])
        #expect(RouteState.allCases.filter(\.isWaiting) == [.waitingDevice, .waitingFormat])
        #expect(RouteState.allCases.map(\.csvName) == ["idle", "priming", "running", "waiting_device", "waiting_format"])
    }

    @Test func statsCarryRestartsInterruptionAndLastError() {
        var c = SfStats()
        c.state = SF_ROUTE_WAITING_DEVICE
        c.restarts = 3
        c.last_interruption = Int32(SF_ROUTE_STOPPED_DEVICE_LOST.rawValue)
        c.last_error = Int32(SF_ERR_DEVICE_START_FAILED)
        c.input_format = Int32(SF_FORMAT_7_1.rawValue)
        c.active_mode = Int32(SF_ACTIVE_PASSTHROUGH.rawValue)
        c.input_seams_skipped = 6

        let stats = RouteStats(c)

        #expect(stats.state == .waitingDevice)
        #expect(stats.restarts == 3)
        #expect(stats.lastInterruption == .deviceLost)
        #expect(stats.lastError == .deviceStartFailed)
        #expect(stats.inputFormat == .surround71)
        #expect(stats.activeMode == .passthrough)
        #expect(stats.inputSeamsSkipped == 6)
    }

    @Test(arguments: [(Int32(0), RouteInterruption?.none), (3, .deviceLost), (4, .formatChanged), (5, nil), (-1, nil)])
    func interruptionMapsOnlyTheTwoReasons(raw: Int32, expected: RouteInterruption?) {
        #expect(RouteInterruption(raw: raw) == expected)
    }

    @Test func okLastErrorIsNil() {
        var c = SfStats()
        c.last_error = Int32(SF_OK)

        #expect(RouteStats(c).lastError == nil)
        #expect(RouteStats(c).lastInterruption == nil)
    }

    @Test func outputStatsAndMetersMapEveryField() {
        var c = SfOutputStats()
        c.routes = 3
        c.running = 1
        c.rate = 96000
        c.buffer_frames = 256
        c.lookahead_ms = 1.5
        c.limiter_engagements = 7
        c.limiter_max_reduction_db = 6.1
        c.output_callbacks = 100
        c.output_overloads = 2
        c.output_discontinuities = 4
        var m = SfOutputMeters()
        m.peak = (0.1, 0.2, 0.3, 0.4, 0.5, 0.6)
        m.rms = (0.01, 0.02, 0.03, 0.04, 0.05, 0.06)

        let stats = OutputStats(c)
        let meters = OutputMeters(m)

        var expected = OutputStats()
        expected.routes = 3
        expected.isRunning = true
        expected.rate = 96000
        expected.bufferFrames = 256
        expected.lookaheadMs = 1.5
        expected.limiterEngagements = 7
        expected.limiterMaxReductionDb = 6.1
        expected.outputCallbacks = 100
        expected.outputOverloads = 2
        expected.outputDiscontinuities = 4
        #expect(stats == expected)
        #expect(meters == OutputMeters(peak: [0.1, 0.2, 0.3, 0.4, 0.5, 0.6], rms: [0.01, 0.02, 0.03, 0.04, 0.05, 0.06]))
    }

    @Test func routeMetersMapTheExtraRoles() {
        var m = SfMeters()
        m.input_peak = (0.1, 0.2)
        m.input_extra_peak = (0.3, 0.4, 0.5, 0.6, 0.7, 0.8)
        m.input_extra_rms = (0.03, 0.04, 0.05, 0.06, 0.07, 0.08)

        let meters = RouteMeters(m)

        #expect(meters.inputPeak == [0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8])
        #expect(meters.inputRms == [0, 0, 0.03, 0.04, 0.05, 0.06, 0.07, 0.08])
    }

    @Test(arguments: [
        (Int32(SF_ERR_DEVICE_NOT_FOUND), EngineError.deviceNotFound),
        (Int32(SF_ERR_CHANNEL_OUT_OF_RANGE), .channelOutOfRange),
        (Int32(SF_ERR_FORMAT_UNSUPPORTED), .formatUnsupported),
        (Int32(SF_ERR_DEVICE_START_FAILED), .deviceStartFailed),
        (Int32(SF_ERR_ALREADY_RUNNING), .alreadyRunning),
        (Int32(SF_ERR_NOT_RUNNING), .notRunning),
        (Int32(SF_ERR_INVALID_ARGUMENT), .invalidArgument),
        (Int32(SF_ERR_TOO_MANY_ROUTES), .tooManyRoutes),
        (Int32(SF_ERR_ROUTE_NOT_FOUND), .routeNotFound),
        (Int32(SF_ERR_DUPLICATE_ROUTE), .duplicateRoute),
        (Int32(SF_ERR_OUTPUT_MAP_CONFLICT), .outputMapConflict),
        (Int32(SF_ERR_NOT_IMPLEMENTED), .notImplemented),
        (42, .unknown(42)),
    ])
    func resultCodesMapToErrorsAndBack(code: Int32, expected: EngineError) {
        #expect(EngineError(code: code) == expected)
        #expect(expected.code == code)
    }

    @Test func okIsNotAnError() {
        #expect(EngineError(code: Int32(SF_OK)) == nil)
    }

    @Test(arguments: [
        (Int32(0), InputFormat.none), (2, .stereo), (6, .surround51), (8, .surround71), (4, .none), (-1, .none),
    ])
    func inputFormatMapsUnknownRawValuesToNone(raw: Int32, expected: InputFormat) {
        #expect(InputFormat(raw: raw) == expected)
    }

    @Test func activeModeMapsUnknownRawValuesToUpmix() {
        #expect(ActiveMode(raw: 1) == .passthrough)
        #expect(ActiveMode(raw: 0) == .upmix)
        #expect(ActiveMode(raw: 7) == .upmix)
    }

    @Test func centerAndLfeWiredGiveNoneForTheOtherExtras() {
        var config = RouteConfig.defaults
        config.inputMap = InputChannelMap(channels: [0, 1, 2, 3, nil, nil, nil, nil])!

        let c = config.cValue

        #expect(c.input_extra == (2, 3, SF_CHANNEL_NONE, SF_CHANNEL_NONE, SF_CHANNEL_NONE, SF_CHANNEL_NONE))
    }
}
