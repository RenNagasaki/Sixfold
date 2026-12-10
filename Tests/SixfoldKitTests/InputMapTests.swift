import Foundation
import SixfoldKit
import Testing

@Suite struct InputChannelMapTests {
    @Test(arguments: [
        (UInt32(0), 1, [UInt32(0), 0, nil, nil, nil, nil, nil, nil] as [UInt32?]),
        (0, 2, [0, 1, nil, nil, nil, nil, nil, nil]),
        (0, 6, [0, 1, 2, 3, 4, 5, nil, nil]),
        (0, 8, [0, 1, 2, 3, 4, 5, 6, 7]),
        (0, 10, [0, 1, 2, 3, 4, 5, 6, 7]),
        (2, 2, [2, 2, nil, nil, nil, nil, nil, nil]),
        (2, 6, [2, 3, 4, 5, nil, nil, nil, nil]),
        (2, 8, [2, 3, 4, 5, 6, 7, nil, nil]),
        (2, 10, [2, 3, 4, 5, 6, 7, 8, 9]),
    ])
    func contiguousWiresRolesWhileTheChannelExists(first: UInt32, channels: Int, expected: [UInt32?]) {
        #expect(InputChannelMap.contiguous(from: first, channelCount: channels).channels == expected)
    }

    @Test func firstChannelOptionsKeepRoomForLAndR() {
        #expect(InputChannelMap.firstChannelOptions(inputChannels: 8) == [0, 1, 2, 3, 4, 5, 6])
        #expect(InputChannelMap.firstChannelOptions(inputChannels: 2) == [0])
        #expect(InputChannelMap.firstChannelOptions(inputChannels: 1) == [0])
        #expect(InputChannelMap.firstChannelOptions(inputChannels: 0) == [])
    }

    @Test func oneChannelDeviceGivesMonoWithoutExtras() {
        let map = InputChannelMap.contiguous(from: 0, channelCount: 1)

        #expect(map.left == 0)
        #expect(map.right == 0)
        #expect(map.wiredRoles == [.left, .right])
        #expect(map.problem(inputChannels: 1) == nil)
        #expect(map.contiguousStart(inputChannels: 1) == 0)
    }

    @Test func mapNeedsEightEntriesWithLAndR() {
        #expect(InputChannelMap(channels: [0, 1, nil, nil, nil, nil, nil]) == nil)
        #expect(InputChannelMap(channels: [nil, 1, nil, nil, nil, nil, nil, nil]) == nil)
        #expect(InputChannelMap(channels: [0, nil, nil, nil, nil, nil, nil, nil]) == nil)
        #expect(InputChannelMap(channels: [0, 1, nil, nil, nil, nil, nil, nil]) == InputChannelMap(left: 0, right: 1))
    }

    @Test func contiguousStartDependsOnTheDevice() {
        let six = InputChannelMap.contiguous(from: 0, channelCount: 6)

        #expect(six.contiguousStart(inputChannels: 6) == 0)
        #expect(six.contiguousStart(inputChannels: 8) == nil)
        #expect(InputChannelMap(left: 2, right: 3).contiguousStart(inputChannels: 6) == nil)
        #expect(InputChannelMap(left: 2, right: 3).contiguousStart(inputChannels: 4) == 2)
    }

    @Test func problemsAreReportedRangeFirstThenDuplicates() {
        let both = InputChannelMap(channels: [0, 1, 0, nil, nil, nil, nil, 9])!

        #expect(both.problem(inputChannels: 8) == .outOfRange(.rightBack, channel: 9, available: 8))
        #expect(both.problem(inputChannels: 10) == .duplicate(.left, .center, channel: 0))
    }

    @Test func extraEqualToROrAnotherExtraIsADuplicate() {
        #expect(InputChannelMap(channels: [0, 1, 1, nil, nil, nil, nil, nil])!.problem(inputChannels: 8)
            == .duplicate(.right, .center, channel: 1))
        #expect(InputChannelMap(channels: [0, 1, 2, nil, 5, 5, nil, nil])!.problem(inputChannels: 8)
            == .duplicate(.leftSurround, .rightSurround, channel: 5))
    }

    @Test func lEqualToRWithExtrasIsAllowed() {
        let mono = InputChannelMap(channels: [0, 0, 2, 3, 4, 5, nil, nil])!

        #expect(mono.problem(inputChannels: 6) == nil)
    }

    @Test func unwiredRolesNeverCountAsOutOfRange() {
        #expect(InputChannelMap(left: 0, right: 1).problem(inputChannels: 2) == nil)
        #expect(InputChannelMap(left: 0, right: 2).problem(inputChannels: 2) == .outOfRange(.right, channel: 2, available: 2))
    }

    @Test(arguments: [
        (1, [UInt32(0), 0, nil, nil, nil, nil, nil, nil] as [UInt32?]),
        (2, [0, 1, nil, nil, nil, nil, nil, nil]),
        (4, [0, 1, nil, nil, nil, nil, nil, nil]),
        (6, [0, 1, 2, 3, 4, 5, nil, nil]),
        (8, [0, 1, 2, 3, 4, 5, 6, 7]),
        (10, [0, 1, nil, nil, nil, nil, nil, nil]),
        (18, [0, 1, nil, nil, nil, nil, nil, nil]),
    ])
    func defaultExtrasOnlyOnSixOrEightChannelDevices(channels: Int, expected: [UInt32?]) {
        #expect(InputChannelMap.defaultMap(inputChannels: channels).channels == expected)
    }

    @Test func unknownDeviceDefaultsToLAndROnly() {
        #expect(InputChannelMap.defaultMap(inputChannels: nil) == InputChannelMap(left: 0, right: 1))
    }
}

@MainActor
@Suite struct InputSettingsStoreTests {
    let environment = TestEnvironment()

    @Test func mapsModesAndHoldsArePersistedPerInputUID() {
        var settings = RouteSettings.defaults
        settings.inputMaps = [
            "a": InputChannelMap(channels: [2, 3, 4, nil, nil, nil, 0, 1])!,
            "b": InputChannelMap(left: 0, right: 0),
        ]
        settings.modes = ["a": .passthrough, "b": .upmix]
        settings.detectHolds = ["a": 5, "b": 60]
        UserDefaultsRouteSettingsStore(defaults: environment.defaults).save(settings)

        let loaded = UserDefaultsRouteSettingsStore(defaults: environment.defaults).load()

        #expect(loaded.inputMap(for: "a", inputChannels: 8).channels == [2, 3, 4, nil, nil, nil, 0, 1])
        #expect(loaded.inputMap(for: "b", inputChannels: 8) == InputChannelMap(left: 0, right: 0))
        #expect(loaded.inputMap(for: "c", inputChannels: 8) == .contiguous(from: 0, channelCount: 8))
        #expect(loaded.mode(for: "a") == .passthrough)
        #expect(loaded.mode(for: "b") == .upmix)
        #expect(loaded.mode(for: "c") == .auto)
        #expect(loaded.detectHold(for: "a") == 5)
        #expect(loaded.detectHold(for: "b") == 60)
        #expect(loaded.detectHold(for: "c") == 10)
    }

    @Test func storedHoldsAreClampedAndMalformedEntriesDropped() {
        environment.defaults.set(["low": 1.0, "high": 600.0, "text": "x"], forKey: "route.detectHolds")
        environment.defaults.set(["bad": 9, "ok": 2], forKey: "route.modes")
        environment.defaults.set(
            ["short": [0, 1], "noLeft": [-1, 1, -1, -1, -1, -1, -1, -1], "negative": [0, 1, -5, -1, -1, -1, -1, -1],
             "good": [0, 1, -1, 2, -1, -1, -1, -1]],
            forKey: "route.inputMaps"
        )

        let loaded = UserDefaultsRouteSettingsStore(defaults: environment.defaults).load()

        #expect(loaded.detectHolds == ["low": 5, "high": 60])
        #expect(loaded.modes == ["ok": .passthrough])
        #expect(loaded.inputMaps == ["good": InputChannelMap(channels: [0, 1, nil, 2, nil, nil, nil, nil])!])
    }

    @Test func legacyPairZeroOneStoresNothingAndTheDefaultApplies() {
        environment.defaults.set("loopback", forKey: "route.inputDeviceUID")
        environment.defaults.set(0, forKey: "route.inputLeft")
        environment.defaults.set(1, forKey: "route.inputRight")

        let loaded = UserDefaultsRouteSettingsStore(defaults: environment.defaults).load()

        #expect(loaded.inputMaps.isEmpty)
        #expect(loaded.inputMap(for: "loopback", inputChannels: 6) == .contiguous(from: 0, channelCount: 6))
        #expect(environment.defaults.object(forKey: "route.inputLeft") == nil)
        #expect(environment.defaults.object(forKey: "route.inputRight") == nil)
    }

    @Test(arguments: [(UInt32(2), UInt32(3)), (0, 3)])
    func otherLegacyPairsAreStoredForTheInputDeviceAsLAndROnly(left: UInt32, right: UInt32) {
        environment.defaults.set("loopback", forKey: "route.inputDeviceUID")
        environment.defaults.set(Int(left), forKey: "route.inputLeft")
        environment.defaults.set(Int(right), forKey: "route.inputRight")

        let loaded = UserDefaultsRouteSettingsStore(defaults: environment.defaults).load()

        #expect(loaded.inputMaps == ["loopback": InputChannelMap(left: left, right: right)])
        #expect(loaded.inputMap(for: "other", inputChannels: 6) == .contiguous(from: 0, channelCount: 6))
    }

    @Test func migrationRunsOnceAndTheKeysAreGoneAfterTheFirstSave() {
        environment.defaults.set("loopback", forKey: "route.inputDeviceUID")
        environment.defaults.set(2, forKey: "route.inputLeft")
        environment.defaults.set(3, forKey: "route.inputRight")
        let store = UserDefaultsRouteSettingsStore(defaults: environment.defaults)
        var settings = store.load()
        settings.inputMaps["loopback"] = InputChannelMap(left: 4, right: 5)
        store.save(settings)

        let reloaded = UserDefaultsRouteSettingsStore(defaults: environment.defaults).load()

        #expect(environment.defaults.object(forKey: "route.inputLeft") == nil)
        #expect(environment.defaults.object(forKey: "route.inputRight") == nil)
        #expect(reloaded.inputMaps == ["loopback": InputChannelMap(left: 4, right: 5)])
    }

    @Test func absentLegacyKeysLeaveTheStoreUntouched() {
        environment.defaults.set("loopback", forKey: "route.inputDeviceUID")

        let loaded = UserDefaultsRouteSettingsStore(defaults: environment.defaults).load()

        #expect(loaded.inputMaps.isEmpty)
        #expect(environment.defaults.object(forKey: "route.inputMaps") == nil)
    }

    @Test func legacyPairWithoutAStoredInputDeviceIsDropped() {
        environment.defaults.set(2, forKey: "route.inputLeft")
        environment.defaults.set(3, forKey: "route.inputRight")

        let loaded = UserDefaultsRouteSettingsStore(defaults: environment.defaults).load()

        #expect(loaded.inputMaps.isEmpty)
        #expect(environment.defaults.object(forKey: "route.inputLeft") == nil)
    }
}

@MainActor
@Suite struct MenuViewModelInputMapTests {
    let harness = Harness()

    @Test func sixChannelInputDefaultsToAllFiveOneRoles() async {
        let model = harness.makeSelectedModel()

        #expect(model.inputMap.channels == [0, 1, 2, 3, 4, 5, nil, nil])
        #expect(model.inputContiguousStart == 0)
        #expect(model.inputFirstChannelOptions == [0, 1, 2, 3, 4])
        #expect(model.canStart)
        await model.start()
        #expect(harness.engine.startCalls.map(\.inputMap) == [.contiguous(from: 0, channelCount: 6)])
        #expect(harness.store.load().inputMaps.isEmpty)
    }

    @Test func tenChannelInputDefaultsToLAndROnly() {
        let big = Fixtures.inputDevice(uid: "big", channels: 10)
        harness.catalog.devices = Fixtures.all + [big]
        let model = harness.makeModel()
        model.selectInput(uid: "big")

        #expect(model.inputMap == InputChannelMap(left: 0, right: 1))
        #expect(model.meterRows.filter(\.isInput).map(\.id) == ["in.0", "in.1"])
    }

    @Test func perRolePickersEditAndPersistPerInputUID() {
        let model = harness.makeSelectedModel()

        model.setInputChannel(.leftSurround, to: nil)
        model.setInputChannel(.rightSurround, to: nil)
        model.setInputChannel(.leftBack, to: 4)
        model.setInputChannel(.left, to: nil)

        #expect(model.inputMap.channels == [0, 1, 2, 3, nil, nil, 4, nil])
        #expect(model.inputContiguousStart == nil)
        #expect(harness.store.load().inputMaps == ["loopback": InputChannelMap(channels: [0, 1, 2, 3, nil, nil, 4, nil])!])
        #expect(model.meterRows.filter(\.isInput).map(\.shortLabel) == ["L", "R", "C", "LFE", "7"])
    }

    @Test func shortcutRewiresContiguously() {
        let model = harness.makeSelectedModel()

        model.setFirstInputChannel(4)

        #expect(model.inputMap == InputChannelMap(left: 4, right: 5))
        #expect(model.inputContiguousStart == 4)
    }

    @Test func duplicateBlocksStartWithTheHint() async {
        let model = harness.makeSelectedModel()
        model.setInputChannel(.center, to: 0)

        #expect(!model.canStart)
        #expect(model.inputMapProblem == .duplicate(.left, .center, channel: 0))
        #expect(model.inputMapHint == "L and C both use input channel 1. Give each role its own channel or set it to Not used.")

        await model.start()

        #expect(harness.engine.startCalls.isEmpty)
        #expect(model.messageText == model.inputMapHint)

        model.setInputChannel(.center, to: nil)
        #expect(model.message == nil)
        #expect(model.canStart)
    }

    @Test func storedMapBeyondASmallerDeviceBlocksStartWithoutRewrite() async {
        let model = harness.makeSelectedModel()
        model.setInputChannel(.rightSurround, to: 5)
        harness.catalog.devices = [
            Fixtures.builtin, Fixtures.hdmi, Fixtures.usb,
            AudioDevice(id: 10, uid: "loopback", name: "Loopback 2ch", inputChannels: 2, outputChannels: 2, nominalRate: 48000),
        ]

        await model.start()

        #expect(harness.engine.startCalls.isEmpty)
        #expect(model.inputMapProblem == .outOfRange(.center, channel: 2, available: 2))
        #expect(model.messageText == "Input channel 3 for C does not exist on this device; it has 2 input channels.")
        #expect(model.inputMap.channels == [0, 1, 2, 3, 4, 5, nil, nil])
        #expect(model.inputChannelOptions == [0, 1, 2, 3, 4, 5])
    }

    @Test func germanInputHint() {
        let model = harness.makeSelectedModel()
        model.setInputChannel(.lfe, to: 7)
        let german = harness.makeModel(l10n: Fixtures.german)

        #expect(german.inputMapHint == "Eingangskanal 8 f\u{00FC}r LFE gibt es auf diesem Ger\u{00E4}t nicht; es hat 6 Eingangskan\u{00E4}le.")
        #expect(german.inputChannelLabel(.leftBack) == "Eingangskanal f\u{00FC}r 7 links (hinten oder seitlich)")
        #expect(model.inputChannelLabel(.rightBack) == "Input channel for 8 right (back or side)")
    }

    @Test func mapIsLockedWhileTheRouteRuns() async {
        let model = harness.makeSelectedModel()
        await model.start()

        model.setFirstInputChannel(2)
        model.setInputChannel(.center, to: nil)

        #expect(!model.canEditInputMap)
        #expect(model.inputMap == .contiguous(from: 0, channelCount: 6))
        #expect(harness.store.load().inputMaps.isEmpty)
    }

    @Test func legacyPairMigratedForADeviceUnknownAtLoadThenAppearingWithTwoChannels() async {
        harness.environment.defaults.set("later", forKey: "route.inputDeviceUID")
        harness.environment.defaults.set("usb", forKey: "route.outputDeviceUID")
        harness.environment.defaults.set(0, forKey: "route.inputLeft")
        harness.environment.defaults.set(1, forKey: "route.inputRight")
        let store = UserDefaultsRouteSettingsStore(defaults: harness.environment.defaults)
        let model = MenuViewModel(
            catalog: harness.catalog, engine: harness.engine, permission: harness.permission, settings: store,
            soakLogger: harness.soakLogger, meterScheduler: harness.meterScheduler, statsScheduler: harness.statsScheduler,
            clock: harness.clock, activity: harness.activity, l10n: Fixtures.english
        )
        #expect(!model.canStart)

        harness.catalog.publish(Fixtures.all + [Fixtures.inputDevice(uid: "later", channels: 2)])
        await model.observeCatalogChanges()

        #expect(model.inputMap == InputChannelMap(left: 0, right: 1))
        #expect(model.inputMapProblem == nil)
        #expect(model.canStart)
    }
}

@MainActor
@Suite struct MenuViewModelModeTests {
    let harness = Harness()

    @Test func modeAndHoldArePersistedPerInputUIDAndRestoredOnSwitch() {
        let model = harness.makeSelectedModel()
        model.setMode(.passthrough)
        model.setDetectHold(20)
        model.selectInput(uid: Fixtures.usb.uid)

        #expect(model.mode == .auto)
        #expect(model.detectHold == 10)
        model.setMode(.upmix)

        model.selectInput(uid: Fixtures.loopback.uid)
        #expect(model.mode == .passthrough)
        #expect(model.detectHold == 20)
        let stored = harness.store.load()
        #expect(stored.modes == ["loopback": .passthrough, "usb": .upmix])
        #expect(stored.detectHolds == ["loopback": 20])

        let second = harness.makeModel()
        #expect(second.mode == .passthrough)
        #expect(second.detectHold == 20)
    }

    @Test func holdIsClampedToFiveToSixty() {
        let model = harness.makeSelectedModel()

        model.setDetectHold(2)
        #expect(model.detectHold == 5)
        model.setDetectHold(75)
        #expect(model.detectHold == 60)
        #expect(harness.engine.detectHoldCalls == [5, 60])
        #expect(model.message == nil)
        #expect(model.detectHoldText == "60 s")
    }

    @Test func startPassesModeAndHoldInTheConfig() async {
        let model = harness.makeSelectedModel()
        model.setMode(.passthrough)
        model.setDetectHold(45)

        await model.start()

        #expect(harness.engine.startCalls.map(\.mode) == [.passthrough])
        #expect(harness.engine.startCalls.map(\.detectHoldSec) == [45])
    }

    @Test func changesWhileRunningGoLiveWithoutRestart() async {
        let model = harness.makeSelectedModel()
        await model.start()
        harness.engine.simulate(.running)
        model.pollStats()

        model.setMode(.upmix)
        model.setMode(.auto)
        model.setDetectHold(7)

        #expect(harness.engine.modeCalls == [.upmix, .auto])
        #expect(harness.engine.detectHoldCalls == [7])
        #expect(harness.engine.startCalls.count == 1)
        #expect(harness.engine.stopCalls == 0)
        #expect(model.routeState == .running)
    }
}

@MainActor
@Suite struct MenuViewModelStatusTests {
    let harness = Harness()

    static let formats: [(InputFormat, String, String)] = [
        (.none, "No signal", "Kein Signal"), (.stereo, "Stereo", "Stereo"), (.surround51, "5.1", "5.1"), (.surround71, "7.1", "7.1"),
    ]
    static let actives: [(ActiveMode, String, String)] = [
        (.upmix, "Upmix", "Upmix"), (.passthrough, "Passthrough", "Durchleitung"),
    ]
    static let settings: [(RouteMode, String, String)] = [
        (.auto, "auto", "automatisch"), (.upmix, "manual", "manuell"), (.passthrough, "manual", "manuell"),
    ]

    private func runningModel(l10n: L10n, format: InputFormat, active: ActiveMode, mode: RouteMode) async -> MenuViewModel {
        harness.engine.routeStats.inputFormat = format
        harness.engine.routeStats.activeMode = active
        let model = harness.makeModel(l10n: l10n)
        model.selectInput(uid: Fixtures.loopback.uid)
        model.selectOutput(uid: Fixtures.usb.uid)
        model.setMode(mode)
        await model.start()
        harness.engine.simulate(.running)
        model.pollStats()
        return model
    }

    @Test func statusLineCoversEveryCombinationInEnglishAndGerman() async {
        for (format, formatEn, formatDe) in Self.formats {
            for (active, activeEn, activeDe) in Self.actives {
                for (mode, settingEn, settingDe) in Self.settings {
                    let english = await runningModel(l10n: Fixtures.english, format: format, active: active, mode: mode)
                    #expect(english.statusLine == "Input: \(formatEn) - \(activeEn) (\(settingEn))")
                    english.stop()
                    let german = await runningModel(l10n: Fixtures.german, format: format, active: active, mode: mode)
                    #expect(german.statusLine == "Eingang: \(formatDe) - \(activeDe) (\(settingDe))")
                    german.stop()
                }
            }
        }
    }

    @Test func stoppedRouteShowsNotRunningAndIgnoresOldStats() async {
        harness.engine.routeStats.inputFormat = .surround51
        harness.engine.routeStats.activeMode = .passthrough
        let model = harness.makeSelectedModel()
        let german = harness.makeModel(l10n: Fixtures.german)

        #expect(model.statusLine == "Not running")
        #expect(german.statusLine == "Nicht aktiv")

        await model.start()
        #expect(model.statusLine == "Input: No signal - Upmix (auto)")
        harness.engine.simulate(.running)
        model.pollStats()
        #expect(model.statusLine == "Input: 5.1 - Passthrough (auto)")
        model.stop()
        #expect(model.statusLine == "Not running")
    }

    @Test func bassManagementNoteOnlyWhilePassthroughIsActive() async {
        let model = harness.makeSelectedModel()
        #expect(model.bassManagementNote == nil)
        await model.start()
        harness.engine.simulate(.running)
        model.pollStats()
        #expect(model.bassManagementNote == nil)

        harness.engine.routeStats.activeMode = .passthrough
        model.pollStats()
        #expect(model.bassManagementNote == "Bass management applies to the upmix only; passthrough is not changed.")

        model.stop()
        #expect(model.bassManagementNote == nil)
    }

    @Test func germanBassManagementNote() async {
        harness.engine.routeStats.activeMode = .passthrough
        let model = harness.makeModel(l10n: Fixtures.german)
        model.selectInput(uid: Fixtures.loopback.uid)
        model.selectOutput(uid: Fixtures.usb.uid)
        await model.start()
        harness.engine.simulate(.running)
        model.pollStats()

        #expect(model.bassManagementNote == "Das Bassmanagement gilt nur f\u{00FC}r den Upmix; die Durchleitung bleibt unver\u{00E4}ndert.")
    }

    @Test func newCountersAreShown() async {
        harness.engine.routeStats.modeSwitches = 3
        harness.engine.routeStats.inputSeamFades = 12
        harness.engine.routeStats.inputSeamsSkipped = 1
        harness.engine.routeStats.outputGapFades = 2
        let model = harness.makeSelectedModel()
        await model.start()
        harness.engine.simulate(.running)
        model.pollStats()

        let rows = model.counters.suffix(4)
        #expect(rows.map(\.label) == ["Mode switches", "Input seams smoothed", "Input seams skipped", "Output gap fade-ins"])
        #expect(rows.map(\.value) == ["3", "12", "1", "2"])
    }

    @Test func inputMetersShowOnlyWiredRolesWithTheirReading() async {
        let model = harness.makeSelectedModel()
        model.setInputChannel(.lfe, to: nil)
        await model.start()
        harness.engine.routeMeters = RouteMeters(inputPeak: [0, 0, 0.5, 0, 0, 0, 0, 0], inputRms: [0, 0, 0.25, 0, 0, 0, 0, 0])

        model.pollMeters()
        let inputs = model.meterRows.filter(\.isInput)

        #expect(inputs.map(\.id) == ["in.0", "in.1", "in.2", "in.4", "in.5"])
        #expect(inputs.map(\.accessibilityLabel) == ["Input left", "Input right", "Input center", "Input left surround", "Input right surround"])
        #expect(inputs[2].valueText == "-6.0 dBFS")
        #expect(inputs[0].reading == .silent)
        #expect(model.meterRows.count == 11)
    }
}
