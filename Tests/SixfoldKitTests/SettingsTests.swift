import Foundation
import SixfoldKit
import Testing

@MainActor
@Suite struct SettingsStoreTests {
    let environment = TestEnvironment()

    var store: UserDefaultsSettingsStore { UserDefaultsSettingsStore(defaults: environment.defaults) }

    @Test func emptyStoreLoadsEmptySettingsAndWritesNothing() {
        #expect(store.load() == .empty)
        #expect(environment.defaults.object(forKey: "settings.v3") == nil)
    }

    @Test func threeRoutesWithPreferencesAndNamesSurviveTheRoundTripInOrder() throws {
        var settings = SixfoldSettings()
        try settings.addRoute(RouteDefinition(key: RouteKey(inputUID: "c", outputUID: "x"), inputName: "Mic C", outputName: "Out X"))
        try settings.addRoute(RouteDefinition(key: RouteKey(inputUID: "a", outputUID: "x"), inputName: "Loop A", outputName: "Out X"))
        try settings.addRoute(RouteDefinition(key: RouteKey(inputUID: "a", outputUID: "a")))
        settings.routePreferences[RouteKey(inputUID: "a", outputUID: "x")] = RoutePreferences(
            inputMap: InputChannelMap(channels: [2, 3, nil, 7, nil, nil, 0, 1])!, mode: .passthrough, detectHold: 25, intensity: 0.75
        )
        settings.routePreferences[RouteKey(inputUID: "c", outputUID: "x")] = RoutePreferences(mode: .upmix, detectHold: 5, intensity: 0)
        settings.outputPreferences["x"] = OutputPreferences(
            outputMap: .contiguous(from: 2), smallSpeakers: [.center, .leftSurround, .rightSurround], crossoverHz: 100, lfeGainDb: -6
        )
        settings.outputPreferences["a"] = OutputPreferences(
            outputMap: OutputChannelMap(channels: [5, 4, 3, 2, 1, 0])!, smallSpeakers: [], crossoverHz: 60, lfeGainDb: 10
        )
        store.save(settings)

        let loaded = store.load()

        #expect(loaded == settings)
        #expect(loaded.routes.map(\.key.inputUID) == ["c", "a", "a"])
        #expect(loaded.routes.map(\.inputName) == ["Mic C", "Loop A", nil])
        #expect(loaded.preferences(for: RouteKey(inputUID: "a", outputUID: "x")).inputMap?.channels == [2, 3, nil, 7, nil, nil, 0, 1])
        #expect(loaded.preferences(for: RouteKey(inputUID: "a", outputUID: "a")) == RoutePreferences(mode: .auto, detectHold: 10, intensity: 0.5))
        #expect(loaded.outputPreferences(for: "x").outputMap.channels == [2, 3, 4, 5, 6, 7])
        #expect(loaded.outputPreferences(for: "unknown") == OutputPreferences(outputMap: .identity, smallSpeakers: [], crossoverHz: 80, lfeGainDb: 0))
        #expect(loaded.outputUIDs == ["x", "a"])
    }

    @Test func duplicateKeyIsRejected() throws {
        var settings = SixfoldSettings()
        try settings.addRoute(RouteDefinition(key: Fixtures.loopbackToUsb))

        #expect(throws: SettingsError.duplicateRoute(Fixtures.loopbackToUsb)) {
            try settings.addRoute(RouteDefinition(key: Fixtures.loopbackToUsb, inputName: "other name"))
        }
        #expect(settings.routes.count == 1)
    }

    @Test func ninthRouteOnOneOutputIsRejectedButAnotherOutputAccepts() throws {
        var settings = SixfoldSettings()
        for index in 0..<8 {
            try settings.addRoute(RouteDefinition(key: RouteKey(inputUID: "in\(index)", outputUID: "out")))
        }

        #expect(throws: SettingsError.tooManyRoutes(outputUID: "out")) {
            try settings.addRoute(RouteDefinition(key: RouteKey(inputUID: "in8", outputUID: "out")))
        }
        try settings.addRoute(RouteDefinition(key: RouteKey(inputUID: "in8", outputUID: "other")))
        #expect(settings.routes(onOutput: "out").count == 8)
        #expect(settings.routes.count == 9)
    }

    @Test func storedDuplicatesAndANinthRouteAreDroppedOnLoad() {
        let routes = (0..<9).map { RouteDefinition(key: RouteKey(inputUID: "in\($0)", outputUID: "out")) }
            + [RouteDefinition(key: RouteKey(inputUID: "in0", outputUID: "out"))]

        let settings = SixfoldSettings(routes: routes)

        #expect(settings.routes.map(\.key.inputUID) == (0..<8).map { "in\($0)" })
    }

    @Test func replacingDevicesCarriesPreferencesAndDropsTheInputMapWhenTheInputChanges() throws {
        var settings = SixfoldSettings()
        try settings.addRoute(RouteDefinition(key: Fixtures.loopbackToUsb))
        try settings.addRoute(RouteDefinition(key: Fixtures.usbToHdmi))
        settings.routePreferences[Fixtures.loopbackToUsb] = RoutePreferences(
            inputMap: InputChannelMap(left: 2, right: 3), mode: .upmix, detectHold: 20, intensity: 0.9
        )

        try settings.replaceRoute(Fixtures.loopbackToUsb, with: RouteDefinition(key: Fixtures.loopbackToHdmi))
        try settings.replaceRoute(Fixtures.loopbackToHdmi, with: RouteDefinition(key: RouteKey(inputUID: "mic", outputUID: "hdmi")))

        #expect(settings.routes.map(\.key) == [RouteKey(inputUID: "mic", outputUID: "hdmi"), Fixtures.usbToHdmi])
        #expect(settings.preferences(for: Fixtures.loopbackToHdmi).inputMap == InputChannelMap(left: 2, right: 3))
        #expect(settings.preferences(for: RouteKey(inputUID: "mic", outputUID: "hdmi"))
            == RoutePreferences(inputMap: nil, mode: .upmix, detectHold: 20, intensity: 0.9))
        #expect(throws: SettingsError.duplicateRoute(Fixtures.usbToHdmi)) {
            try settings.replaceRoute(RouteKey(inputUID: "mic", outputUID: "hdmi"), with: RouteDefinition(key: Fixtures.usbToHdmi))
        }
    }

    @Test(arguments: [Data("{\"routes\": [".utf8), Data("[]".utf8), Data()])
    func corruptJSONLoadsEmptySettings(data: Data) {
        environment.defaults.set(data, forKey: "settings.v3")

        #expect(store.load() == .empty)
    }

    @Test func aStringInsteadOfDataLoadsEmptySettings() {
        environment.defaults.set("not data", forKey: "settings.v3")

        #expect(store.load() == .empty)
    }

    @Test func storedValuesOutsideTheirRangesAreClamped() {
        let json = """
            {"outputPreferences":{"x":{"crossoverHz":10,"lfeGainDb":30,"outputMap":[0,1,2,3,4,5],"smallSpeakers":65535}},
             "routePreferences":[{"key":{"inputUID":"a","outputUID":"x"},
               "preferences":{"detectHold":600,"intensity":3,"mode":2}}],
             "routes":[{"key":{"inputUID":"a","outputUID":"x"}}]}
            """
        environment.defaults.set(Data(json.utf8), forKey: "settings.v3")

        let loaded = store.load()

        #expect(loaded.preferences(for: RouteKey(inputUID: "a", outputUID: "x")) == RoutePreferences(mode: .passthrough, detectHold: 60, intensity: 1))
        #expect(loaded.outputPreferences(for: "x") == OutputPreferences(outputMap: .identity, smallSpeakers: .all, crossoverHz: 40, lfeGainDb: 10))
        #expect(loaded.outputPreferences(for: "x").smallSpeakers.rawValue == 0x3F)
    }
}

@MainActor
@Suite struct LegacyMigrationTests {
    let environment = TestEnvironment()

    static let legacyKeys = [
        "route.inputDeviceUID", "route.outputDeviceUID", "route.inputLeft", "route.inputRight", "route.intensity",
        "route.smallMask", "route.crossoverHz", "route.lfeGainDb", "route.outputMaps", "route.inputMaps", "route.modes",
        "route.detectHolds",
    ]

    var defaults: UserDefaults { environment.defaults }

    @Test func storedPairWithMapsForTwoInputsBecomesOneRouteWithEveryPreference() {
        defaults.set("loopback", forKey: "route.inputDeviceUID")
        defaults.set("usb", forKey: "route.outputDeviceUID")
        defaults.set(["loopback": [2, 3, -1, -1, -1, -1, -1, -1], "mic": [0, 0, -1, 2, -1, -1, -1, -1]], forKey: "route.inputMaps")
        defaults.set(["loopback": 2], forKey: "route.modes")
        defaults.set(["mic": 30.0], forKey: "route.detectHolds")
        defaults.set(0.3, forKey: "route.intensity")
        defaults.set(52, forKey: "route.smallMask")
        defaults.set(100.0, forKey: "route.crossoverHz")
        defaults.set(-6.0, forKey: "route.lfeGainDb")
        defaults.set(["usb": [2, 3, 4, 5, 6, 7], "hdmi": [5, 4, 3, 2, 1, 0]], forKey: "route.outputMaps")

        let loaded = UserDefaultsSettingsStore(defaults: defaults).load()

        #expect(loaded.routes == [RouteDefinition(key: Fixtures.loopbackToUsb)])
        #expect(loaded.routePreferences == [
            Fixtures.loopbackToUsb: RoutePreferences(inputMap: InputChannelMap(left: 2, right: 3), mode: .passthrough, detectHold: 10, intensity: 0.3),
            RouteKey(inputUID: "mic", outputUID: "usb"): RoutePreferences(
                inputMap: InputChannelMap(channels: [0, 0, nil, 2, nil, nil, nil, nil])!, mode: .auto, detectHold: 30, intensity: 0.3
            ),
        ])
        #expect(loaded.outputPreferences == [
            "usb": OutputPreferences(outputMap: .contiguous(from: 2), smallSpeakers: [.center, .leftSurround, .rightSurround], crossoverHz: 100, lfeGainDb: -6),
            "hdmi": OutputPreferences(outputMap: OutputChannelMap(channels: [5, 4, 3, 2, 1, 0])!, smallSpeakers: [], crossoverHz: 80, lfeGainDb: 0),
        ])
        for key in Self.legacyKeys {
            #expect(defaults.object(forKey: key) == nil, "\(key)")
        }
        #expect(defaults.data(forKey: "settings.v3") != nil)
    }

    @Test func migrationRunsOnceAndASecondInitLeavesEverythingAlone() {
        defaults.set("loopback", forKey: "route.inputDeviceUID")
        defaults.set("usb", forKey: "route.outputDeviceUID")
        defaults.set(0.3, forKey: "route.intensity")
        let first = UserDefaultsSettingsStore(defaults: defaults).load()
        defaults.set("hdmi", forKey: "route.outputDeviceUID")
        defaults.set(0.9, forKey: "route.intensity")

        let second = UserDefaultsSettingsStore(defaults: defaults).load()

        #expect(second == first)
        #expect(second.routes.map(\.key) == [Fixtures.loopbackToUsb])
        #expect(second.preferences(for: Fixtures.loopbackToUsb).intensity == 0.3)
        #expect(defaults.string(forKey: "route.outputDeviceUID") == "hdmi")
        #expect(defaults.double(forKey: "route.intensity") == 0.9)
    }

    @Test func noStoredOutputGivesNoRouteAndDropsThePerInputEntries() {
        defaults.set("loopback", forKey: "route.inputDeviceUID")
        defaults.set(["loopback": [2, 3, -1, -1, -1, -1, -1, -1]], forKey: "route.inputMaps")
        defaults.set(["loopback": 1], forKey: "route.modes")
        defaults.set(["loopback": 20.0], forKey: "route.detectHolds")
        defaults.set(0.3, forKey: "route.intensity")
        defaults.set(4, forKey: "route.smallMask")
        defaults.set(["usb": [2, 3, 4, 5, 6, 7]], forKey: "route.outputMaps")

        let loaded = UserDefaultsSettingsStore(defaults: defaults).load()

        #expect(loaded.routes.isEmpty)
        #expect(loaded.routePreferences.isEmpty)
        #expect(loaded.outputPreferences == ["usb": OutputPreferences(outputMap: .contiguous(from: 2), smallSpeakers: [], crossoverHz: 80, lfeGainDb: 0)])
        for key in Self.legacyKeys {
            #expect(defaults.object(forKey: key) == nil, "\(key)")
        }
    }

    @Test func nothingStoredGivesEmptySettingsAndNoWrite() {
        let loaded = UserDefaultsSettingsStore(defaults: defaults).load()

        #expect(loaded == .empty)
        #expect(defaults.object(forKey: "settings.v3") == nil)
    }

    @Test(arguments: [(UInt32(2), UInt32(3)), (0, 3)])
    func m1PairBecomesTheInputMapOfTheMigratedRoute(left: UInt32, right: UInt32) {
        defaults.set("loopback", forKey: "route.inputDeviceUID")
        defaults.set("usb", forKey: "route.outputDeviceUID")
        defaults.set(Int(left), forKey: "route.inputLeft")
        defaults.set(Int(right), forKey: "route.inputRight")

        let loaded = UserDefaultsSettingsStore(defaults: defaults).load()

        #expect(loaded.routePreferences == [
            Fixtures.loopbackToUsb: RoutePreferences(inputMap: InputChannelMap(left: left, right: right), mode: .auto, detectHold: 10, intensity: 0.5),
        ])
        #expect(defaults.object(forKey: "route.inputLeft") == nil)
        #expect(defaults.object(forKey: "route.inputRight") == nil)
    }

    @Test func m1PairZeroOneStoresNoMapAndAnM2MapWinsOverTheM1Pair() {
        defaults.set("loopback", forKey: "route.inputDeviceUID")
        defaults.set("usb", forKey: "route.outputDeviceUID")
        defaults.set(0, forKey: "route.inputLeft")
        defaults.set(1, forKey: "route.inputRight")
        defaults.set(["usb": [0, 1, -1, -1, -1, -1, -1, -1]], forKey: "route.inputMaps")

        let loaded = UserDefaultsSettingsStore(defaults: defaults).load()

        #expect(loaded.preferences(for: Fixtures.loopbackToUsb).inputMap == nil)
        #expect(loaded.preferences(for: Fixtures.usbToUsb).inputMap == InputChannelMap(left: 0, right: 1))
    }

    @Test func malformedLegacyEntriesAreDroppedAndHoldsClamped() {
        defaults.set("loopback", forKey: "route.inputDeviceUID")
        defaults.set("usb", forKey: "route.outputDeviceUID")
        defaults.set(["loopback": 600.0, "mic": "x"], forKey: "route.detectHolds")
        defaults.set(["loopback": 9], forKey: "route.modes")
        defaults.set(["short": [0, 1], "loopback": [-1, 1, -1, -1, -1, -1, -1, -1]], forKey: "route.inputMaps")
        defaults.set(["bad": [0, 1, 2, 3, 4, -1]], forKey: "route.outputMaps")

        let loaded = UserDefaultsSettingsStore(defaults: defaults).load()

        #expect(loaded.routePreferences == [
            Fixtures.loopbackToUsb: RoutePreferences(inputMap: nil, mode: .auto, detectHold: 60, intensity: 0.5),
        ])
        #expect(loaded.outputPreferences == [
            "usb": OutputPreferences(outputMap: .identity, smallSpeakers: [], crossoverHz: 80, lfeGainDb: 0),
        ])
    }
}
