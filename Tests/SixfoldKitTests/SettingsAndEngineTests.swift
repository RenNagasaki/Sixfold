import Foundation
import SixfoldEngine
import SixfoldKit
import Testing

@MainActor
@Suite struct RouteSettingsStoreTests {
    let environment = TestEnvironment()

    @Test func emptyStoreLoadsTheEngineDefaults() {
        let store = UserDefaultsRouteSettingsStore(defaults: environment.defaults)

        #expect(store.load() == RouteSettings(
            intensity: 0.5,
            smallSpeakers: [],
            crossoverHz: 80,
            lfeGainDb: 0
        ))
    }

    @Test func savedSettingsLoadInANewStore() {
        let saved = RouteSettings(
            inputDeviceUID: "in-uid",
            outputDeviceUID: "out-uid",
            intensity: 0.75,
            smallSpeakers: [.center, .leftSurround, .rightSurround],
            crossoverHz: 100,
            lfeGainDb: -6,
            inputMaps: ["in-uid": InputChannelMap(channels: [2, 3, nil, 7, nil, nil, 0, 1])!],
            modes: ["in-uid": .passthrough, "other": .upmix],
            detectHolds: ["in-uid": 25]
        )
        UserDefaultsRouteSettingsStore(defaults: environment.defaults).save(saved)

        #expect(UserDefaultsRouteSettingsStore(defaults: environment.defaults).load() == saved)
    }

    @Test func outOfRangeValuesAreClamped() {
        environment.defaults.set(5.0, forKey: "route.intensity")
        environment.defaults.set(10.0, forKey: "route.crossoverHz")
        environment.defaults.set(30.0, forKey: "route.lfeGainDb")
        environment.defaults.set(0xFFFF, forKey: "route.smallMask")

        let loaded = UserDefaultsRouteSettingsStore(defaults: environment.defaults).load()

        #expect(loaded.intensity == 1)
        #expect(loaded.crossoverHz == 40)
        #expect(loaded.lfeGainDb == 10)
        #expect(loaded.smallSpeakers.rawValue == 0x3F)
    }
}

@MainActor
@Suite struct CoreRouteEngineBridgeTests {
    @Test func defaultConfigMatchesTheContract() {
        #expect(RouteConfig.defaults == RouteConfig(
            inputDevice: 0,
            outputDevice: 0,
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

    @Test func configSurvivesTheRoundTripThroughTheCStruct() {
        let config = RouteConfig(
            inputDevice: 71,
            outputDevice: 93,
            inputMap: InputChannelMap(channels: [4, 5, 0, nil, 2, 3, nil, 7])!,
            outputMap: [5, 4, 3, 2, 1, 0],
            intensity: 0.3,
            smallSpeakers: [.left, .right, .center],
            crossoverHz: 120,
            lfeGainDb: -3,
            safetyMs: 7,
            mode: .passthrough,
            detectHoldSec: 42
        )

        let c = config.cValue

        #expect(c.input_device == 71)
        #expect(c.output_map.0 == 5)
        #expect(c.output_map.5 == 0)
        #expect(c.small_mask == 0b111)
        #expect(c.input_left == 4)
        #expect(c.input_right == 5)
        #expect(c.input_extra == (0, SF_CHANNEL_NONE, 2, 3, SF_CHANNEL_NONE, 7))
        #expect(c.mode == Int32(SF_MODE_PASSTHROUGH.rawValue))
        #expect(c.detect_hold_sec == 42)
        #expect(RouteConfig(c) == config)
    }

    @Test func freshEngineReportsIdleZeroStatsAndMeters() throws {
        let engine = CoreRouteEngine()

        #expect(try engine.stats() == RouteStats())
        #expect(try engine.meters() == RouteMeters())
    }

    @Test(arguments: [
        (Int32(SF_ERR_DEVICE_NOT_FOUND), EngineError.deviceNotFound),
        (Int32(SF_ERR_CHANNEL_OUT_OF_RANGE), .channelOutOfRange),
        (Int32(SF_ERR_FORMAT_UNSUPPORTED), .formatUnsupported),
        (Int32(SF_ERR_DEVICE_START_FAILED), .deviceStartFailed),
        (Int32(SF_ERR_ALREADY_RUNNING), .alreadyRunning),
        (Int32(SF_ERR_NOT_RUNNING), .notRunning),
        (Int32(SF_ERR_INVALID_ARGUMENT), .invalidArgument),
        (Int32(SF_ERR_NOT_IMPLEMENTED), .notImplemented),
        (42, .unknown(42)),
    ])
    func resultCodesMapToErrors(code: Int32, expected: EngineError) {
        #expect(EngineError(code: code) == expected)
    }

    @Test func okIsNotAnError() {
        #expect(EngineError(code: Int32(SF_OK)) == nil)
    }

    @Test func routeStateMapsEveryCState() {
        #expect(RouteState(SF_ROUTE_IDLE) == .idle)
        #expect(RouteState(SF_ROUTE_PRIMING) == .priming)
        #expect(RouteState(SF_ROUTE_RUNNING) == .running)
        #expect(RouteState(SF_ROUTE_STOPPED_DEVICE_LOST) == .stoppedDeviceLost)
        #expect(RouteState(SF_ROUTE_STOPPED_FORMAT_CHANGED) == .stoppedFormatChanged)
    }

    @Test func centerAndLfeWiredGiveNoneForTheOtherExtras() {
        var config = RouteConfig.defaults
        config.inputMap = InputChannelMap(channels: [0, 1, 2, 3, nil, nil, nil, nil])!
        config.mode = .upmix
        config.detectHoldSec = 5

        let c = config.cValue

        #expect(c.input_extra == (2, 3, SF_CHANNEL_NONE, SF_CHANNEL_NONE, SF_CHANNEL_NONE, SF_CHANNEL_NONE))
        #expect(c.mode == Int32(SF_MODE_UPMIX.rawValue))
        #expect(c.detect_hold_sec == 5)
    }

    @Test func defaultsCValueEqualsTheCDefaultFieldByField() {
        var expected = SfRouteConfig()
        sf_route_config_default(&expected)

        let c = RouteConfig.defaults.cValue

        #expect(c.input_device == expected.input_device)
        #expect(c.output_device == expected.output_device)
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
        #expect(expected.input_extra == (SF_CHANNEL_NONE, SF_CHANNEL_NONE, SF_CHANNEL_NONE, SF_CHANNEL_NONE, SF_CHANNEL_NONE, SF_CHANNEL_NONE))
        #expect(expected.mode == Int32(SF_MODE_AUTO.rawValue))
        #expect(expected.detect_hold_sec == 10)
    }

    @Test func statsAndMetersCarryTheNewFields() {
        var c = SfStats()
        c.input_format = Int32(SF_FORMAT_7_1.rawValue)
        c.active_mode = Int32(SF_ACTIVE_PASSTHROUGH.rawValue)
        c.mode_switches = 3
        c.input_seam_fades = 4
        c.output_gap_fades = 5
        c.input_seams_skipped = 6
        var m = SfMeters()
        m.input_peak = (0.1, 0.2)
        m.input_extra_peak = (0.3, 0.4, 0.5, 0.6, 0.7, 0.8)
        m.input_extra_rms = (0.03, 0.04, 0.05, 0.06, 0.07, 0.08)

        let stats = RouteStats(c)
        let meters = RouteMeters(m)

        #expect(stats.inputFormat == .surround71)
        #expect(stats.activeMode == .passthrough)
        #expect([stats.modeSwitches, stats.inputSeamFades, stats.outputGapFades, stats.inputSeamsSkipped] == [3, 4, 5, 6])
        #expect(meters.inputPeak == [0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8])
        #expect(meters.inputRms == [0, 0, 0.03, 0.04, 0.05, 0.06, 0.07, 0.08])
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

    @Test func coreEngineSettersValidateInIdle() {
        let engine = CoreRouteEngine()

        #expect(throws: Never.self) { try engine.setMode(.passthrough) }
        #expect(throws: Never.self) { try engine.setDetectHold(5) }
        #expect(throws: EngineError.invalidArgument) { try engine.setDetectHold(60.5) }
        #expect(throws: EngineError.invalidArgument) { try engine.setDetectHold(.nan) }
    }
}
