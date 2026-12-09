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
            inputPair: ChannelPair(left: 0, right: 1),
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
            inputPair: ChannelPair(left: 2, right: 3),
            intensity: 0.75,
            smallSpeakers: [.center, .leftSurround, .rightSurround],
            crossoverHz: 100,
            lfeGainDb: -6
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
            inputPair: ChannelPair(left: 0, right: 1),
            outputMap: [0, 1, 2, 3, 4, 5],
            intensity: 0.5,
            smallSpeakers: [],
            crossoverHz: 80,
            lfeGainDb: 0,
            safetyMs: 2
        ))
    }

    @Test func configSurvivesTheRoundTripThroughTheCStruct() {
        let config = RouteConfig(
            inputDevice: 71,
            outputDevice: 93,
            inputPair: ChannelPair(left: 4, right: 5),
            outputMap: [5, 4, 3, 2, 1, 0],
            intensity: 0.3,
            smallSpeakers: [.left, .right, .center],
            crossoverHz: 120,
            lfeGainDb: -3,
            safetyMs: 7
        )

        let c = config.cValue

        #expect(c.input_device == 71)
        #expect(c.output_map.0 == 5)
        #expect(c.output_map.5 == 0)
        #expect(c.small_mask == 0b111)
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

    @Test func channelPairOptionsCoverOddAndEmptyDevices() {
        #expect(ChannelPair.options(channelCount: 6).map(\.label) == ["1/2", "3/4", "5/6"])
        #expect(ChannelPair.options(channelCount: 3).map(\.label) == ["1/2", "3"])
        #expect(ChannelPair.options(channelCount: 1) == [ChannelPair(left: 0, right: 0)])
        #expect(ChannelPair.options(channelCount: 0).isEmpty)
    }
}
