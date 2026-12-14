import Foundation
import SixfoldKit
import Testing

@MainActor
@Suite struct SettingsWindowRouteListTests {
    let harness = Harness()

    var controller: RoutesController { harness.controller }

    @Test func addingADraftedRouteSelectsItAndClearsTheDraft() {
        let window = harness.makeWindow()
        window.newRouteInputUID = "usb"
        window.newRouteOutputUID = "usb"
        #expect(window.canAddRoute)

        #expect(window.addRoute())

        #expect(controller.routes.map(\.key) == [Fixtures.usbToUsb])
        #expect(window.selection == .route(Fixtures.usbToUsb))
        #expect(window.selectedRouteKey == Fixtures.usbToUsb)
        #expect(window.routeTitle == "USB Interface -> USB Interface")
        #expect(window.newRouteInputUID == nil)
        #expect(window.newRouteOutputUID == nil)
        #expect(!window.canAddRoute)
    }

    @Test func aDuplicateDraftCannotBeAddedAndShowsTheMessage() {
        harness.addRoutes(Fixtures.loopbackToUsb)
        let window = harness.makeWindow()
        window.newRouteInputUID = "loopback"

        #expect(window.addRouteProblemText == nil)
        window.newRouteOutputUID = "usb"

        #expect(!window.canAddRoute)
        #expect(window.addRouteProblemText == "A route from Loopback 6ch to USB Interface already exists.")
        #expect(!window.addRoute())
        #expect(window.messageText == "A route from Loopback 6ch to USB Interface already exists.")
        #expect(controller.routes.count == 1)
    }

    @Test func deviceOptionsListInputsAndSixChannelOutputsIncludingTheSameDevice() {
        let window = harness.makeWindow()

        #expect(window.inputOptions.map(\.id) == ["loopback", "usb"])
        #expect(window.outputOptions.map(\.id) == ["hdmi", "loopback", "usb"])
    }

    @Test func aDisconnectedDeviceOfTheSelectedRouteStaysInTheOptions() {
        harness.addRoutes(Fixtures.loopbackToUsb)
        controller.refreshDevices([Fixtures.loopback, Fixtures.hdmi])
        let window = harness.makeWindow()
        window.select(.route(Fixtures.loopbackToUsb))

        #expect(window.outputOptions == [
            DeviceOption(id: "loopback", name: "Loopback 6ch", isAvailable: true),
            DeviceOption(id: "hdmi", name: "HDMI", isAvailable: true),
            DeviceOption(id: "usb", name: "Device not connected", isAvailable: false),
        ])
    }

    @Test func sidebarListsRoutesAndEveryUsedOutputOnce() async {
        harness.addRoutes(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi, Fixtures.usbToUsb)
        await controller.enable(Fixtures.usbToHdmi)
        let window = harness.makeWindow()
        let german = harness.makeWindow(l10n: Fixtures.german)

        #expect(window.routeItems.map(\.title) == ["Loopback 6ch -> HDMI", "USB Interface -> HDMI", "USB Interface -> USB Interface"])
        #expect(window.routeItems.map(\.subtitle) == ["Off", "Input: No signal - Upmix (auto)", "Off"])
        #expect(window.routeItems.map(\.isActive) == [false, true, false])
        #expect(window.outputItems.map(\.id) == [.output("hdmi"), .output("usb")])
        #expect(window.outputItems.map(\.title) == ["HDMI", "USB Interface"])
        #expect(window.outputItems.map(\.subtitle) == ["Routes: 2", "Routes: 1"])
        #expect(german.outputItems.map(\.subtitle) == ["Routen: 2", "Routen: 1"])
        #expect(window.outputItems.map(\.isActive) == [true, false])
    }

    @Test func removingTheSelectedRouteClearsTheSelection() {
        harness.addRoutes(Fixtures.loopbackToUsb, Fixtures.usbToHdmi)
        let window = harness.makeWindow()
        window.select(.route(Fixtures.loopbackToUsb))

        window.removeSelectedRoute()

        #expect(controller.routes.map(\.key) == [Fixtures.usbToHdmi])
        #expect(window.selection == nil)
        #expect(window.outputItems.map(\.title) == ["HDMI"])
    }

    @Test func removingTheLastRouteOfTheSelectedOutputClearsTheSelection() {
        harness.addRoutes(Fixtures.loopbackToUsb, Fixtures.usbToHdmi)
        let window = harness.makeWindow()
        window.select(.output("usb"))

        window.removeRoute(Fixtures.loopbackToUsb)

        #expect(window.selection == nil)
        #expect(window.selectedOutputUID == nil)
    }

    @Test func metersArePolledOnlyWhileVisibleForTheSelection() async {
        harness.addRoutes(Fixtures.loopbackToHdmi)
        await controller.enable(Fixtures.loopbackToHdmi)
        let window = harness.makeWindow()

        window.select(.route(Fixtures.loopbackToHdmi))
        #expect(!harness.meterScheduler.isRunning)

        window.setVisible(true)
        #expect(controller.meterTarget == .route(Fixtures.loopbackToHdmi))
        #expect(harness.meterScheduler.isRunning)

        window.select(.output("hdmi"))
        #expect(controller.meterTarget == .output("hdmi"))

        window.setVisible(false)
        #expect(controller.meterTarget == nil)
        #expect(!harness.meterScheduler.isRunning)
    }
}

@MainActor
@Suite struct SettingsWindowRouteDetailTests {
    let harness = Harness()

    var controller: RoutesController { harness.controller }

    func selectedWindow(_ key: RouteKey = Fixtures.loopbackToUsb, l10n: L10n = Fixtures.english) -> SettingsWindowModel {
        harness.addRoutes(key)
        let window = harness.makeWindow(l10n: l10n)
        window.select(.route(key))
        return window
    }

    @Test func sixChannelInputDefaultsToAllFiveOneRolesWithoutStoringAMap() {
        let window = selectedWindow()

        #expect(window.inputMap.channels == [0, 1, 2, 3, 4, 5, nil, nil])
        #expect(window.inputContiguousStart == 0)
        #expect(window.inputFirstChannelOptions == [0, 1, 2, 3, 4])
        #expect(window.canEditRoute)
        #expect(window.canToggleRoute)
        #expect(controller.preferences(for: Fixtures.loopbackToUsb).inputMap == nil)
    }

    @Test func perRolePickersAndTheShortcutEditAndPersistTheMap() {
        let window = selectedWindow()

        window.setInputChannel(.leftSurround, to: nil)
        window.setInputChannel(.rightSurround, to: nil)
        window.setInputChannel(.leftBack, to: 4)
        window.setInputChannel(.left, to: nil)

        #expect(window.inputMap.channels == [0, 1, 2, 3, nil, nil, 4, nil])
        #expect(window.inputContiguousStart == nil)
        #expect(window.routeMeterRows.filter(\.isInput).map(\.shortLabel) == ["L", "R", "C", "LFE", "7"])
        #expect(UserDefaultsSettingsStore(defaults: harness.environment.defaults).load().preferences(for: Fixtures.loopbackToUsb).inputMap
            == InputChannelMap(channels: [0, 1, 2, 3, nil, nil, 4, nil])!)

        window.setFirstInputChannel(4)
        #expect(window.inputMap == InputChannelMap(left: 4, right: 5))
        #expect(window.inputContiguousStart == 4)
    }

    @Test func duplicateShowsTheHintAndBlocksTheToggle() {
        let window = selectedWindow()

        window.setInputChannel(.center, to: 0)

        #expect(window.inputMapHint == "L and C both use input channel 1. Give each role its own channel or set it to Not used.")
        #expect(window.routeMessageText == window.inputMapHint)
        #expect(!window.canToggleRoute)
    }

    @Test func editsAreLockedWhileTheRouteIsOnAndTheNoteSaysWhy() async {
        let window = selectedWindow()
        await window.setRouteEnabled(true)

        window.setFirstInputChannel(2)
        window.setRouteOutput(uid: "hdmi")

        #expect(window.isRouteEnabled)
        #expect(!window.canEditRoute)
        #expect(window.routeLockNote == "Switch the route off to change its devices or input channels.")
        #expect(window.inputMap == .contiguous(from: 0, channelCount: 6))
        #expect(window.selection == .route(Fixtures.loopbackToUsb))
    }

    @Test func changingTheInputDeviceMovesTheSelectionAndUsesTheNewDevicesDefaultMap() {
        let window = selectedWindow()
        window.setMode(.upmix)
        window.setInputChannel(.lfe, to: nil)

        window.setRouteInput(uid: "usb")

        #expect(window.selection == .route(Fixtures.usbToUsb))
        #expect(window.inputMap == InputChannelMap(left: 0, right: 1))
        #expect(window.mode == .upmix)
        #expect(window.routeTitle == "USB Interface -> USB Interface")
    }

    @Test func modeHoldAndIntensityAreLiveWhileOnAndClamped() async throws {
        let window = selectedWindow()
        await window.setRouteEnabled(true)
        let id = try #require(harness.engine.id(of: Fixtures.loopbackToUsb))

        window.setMode(.passthrough)
        window.setDetectHold(2)
        window.setIntensity(1.7)

        #expect(harness.engine.setterCalls == ["mode \(id) passthrough", "hold \(id) 5.0", "intensity \(id) 1.0"])
        #expect(window.mode == .passthrough)
        #expect(window.detectHold == 5)
        #expect(window.detectHoldText == "5 s")
        #expect(window.intensityText == "100 %")
        #expect(harness.makeWindow(l10n: Fixtures.german).text.secondsText(42) == "42 s")
    }

    @Test func statusAndCountersIncludeRestartsAndTheLastInterruption() async {
        let window = selectedWindow()
        let german = harness.makeWindow(l10n: Fixtures.german)
        german.select(.route(Fixtures.loopbackToUsb))
        await window.setRouteEnabled(true)
        harness.engine.setState(.running, for: Fixtures.loopbackToUsb) {
            $0.inputRate = 48000
            $0.fillFrames = 480
            $0.targetFillFrames = 960
            $0.driftPpm = -2.54
            $0.ratio = 1.000012
            $0.underruns = 1_234_567
            $0.overruns = 2
            $0.inputOverloads = 3
            $0.outputOverloads = 4
            $0.internalLatencyMs = 12.34
            $0.inputDiscontinuities = 2
            $0.lastInputGapFrames = 512
            $0.lastInputGapSec = 3725.46
            $0.outputDiscontinuities = 1
            $0.lastOutputGapFrames = -256
            $0.lastOutputGapSec = 12.34
            $0.modeSwitches = 3
            $0.inputSeamFades = 12
            $0.inputSeamsSkipped = 1
            $0.outputGapFades = 2
            $0.restarts = 4
            $0.lastInterruption = .formatChanged
            $0.inputSignalCycles = 4321
        }

        harness.tick(seconds: 1)

        #expect(window.routeStatusText == "Input: No signal - Upmix (auto)")
        #expect(window.routeCounters.map(\.value) == [
            "Running", "10.0 / 20.0 ms", "-2.5 ppm", "1.000012", "1234567", "2", "0", "3 / 4", "12.3 ms",
            "2 (last +512.0 frames at 3725.5 s)", "1 (last -256.0 frames at 12.3 s)", "3", "12", "1", "2", "4",
            "sample rate or format changed", "-", "4321",
        ])
        #expect(window.routeCounters.suffix(4).map(\.label) == [
            "Automatic restarts", "Last interruption", "Last start error", "Input cycles with signal",
        ])
        #expect(german.routeCounters.map(\.label) == [
            "Zustand", "F\u{00FC}llstand / Ziel", "Drift", "Verh\u{00E4}ltnis", "Unterl\u{00E4}ufe", "\u{00DC}berl\u{00E4}ufe",
            "Verworfene \u{00DC}bersch\u{00FC}sse", "\u{00DC}berlastungen ein / aus", "Interne Latenz",
            "L\u{00FC}cken Eingang", "L\u{00FC}cken Ausgang", "Moduswechsel", "Gegl\u{00E4}ttete Eingangsn\u{00E4}hte",
            "\u{00DC}bersprungene Eingangsn\u{00E4}hte", "Einblendungen nach Ausgangsl\u{00FC}cken", "Automatische Neustarts",
            "Letzte Unterbrechung", "Letzter Startfehler", "Eingangszyklen mit Signal",
        ])
        #expect(german.routeCounters[1].value == "10,0 / 20,0 ms")
        #expect(german.routeCounters[16].value == "Abtastrate oder Format ge\u{00E4}ndert")
    }

    @Test func routeMetersShowWiredInputsAndThePreSumOutputOfTheSelectedRoute() async throws {
        let window = selectedWindow()
        window.setInputChannel(.lfe, to: nil)
        await window.setRouteEnabled(true)
        window.setVisible(true)
        let id = try #require(harness.engine.id(of: Fixtures.loopbackToUsb))
        harness.engine.meters[id] = RouteMeters(
            inputPeak: [0, 0, 0.5, 0, 0, 0, 0, 0], inputRms: [0, 0, 0.25, 0, 0, 0, 0, 0], outputPeak: [0, 0, 0, 0, 0, 1]
        )

        harness.meterScheduler.fire()
        let rows = window.routeMeterRows

        #expect(rows.map(\.id) == ["in.0", "in.1", "in.2", "in.4", "in.5", "out.0", "out.1", "out.2", "out.3", "out.4", "out.5"])
        #expect(rows.filter(\.isInput).map(\.accessibilityLabel) == ["Input left", "Input right", "Input center", "Input left surround", "Input right surround"])
        #expect(rows[2].valueText == "-6.0 dBFS")
        #expect(rows[10].valueText == "0.0 dBFS")
        #expect(rows[0].reading == .silent)
    }

    @Test func withoutASelectionTheRouteEditorsAreNeutral() {
        let window = harness.makeWindow()

        window.setMode(.upmix)
        window.setFirstInputChannel(2)

        #expect(window.selectedRouteKey == nil)
        #expect(!window.canEditRoute)
        #expect(!window.canToggleRoute)
        #expect(window.routeStatusText == "Off")
        #expect(window.mode == .auto)
        #expect(controller.settings == .empty)
    }
}

@MainActor
@Suite struct SettingsWindowOutputDetailTests {
    let harness = Harness()

    var controller: RoutesController { harness.controller }

    func outputWindow(l10n: L10n = Fixtures.english) -> SettingsWindowModel {
        harness.addRoutes(Fixtures.loopbackToUsb, Fixtures.usbToUsb)
        let window = harness.makeWindow(l10n: l10n)
        window.select(.output("usb"))
        return window
    }

    @Test func defaultMapIsTheFirstSixChannelsAndTheShortcutMovesIt() {
        let window = outputWindow()

        #expect(window.outputTitle == "USB Interface")
        #expect(window.outputMap.channels == [0, 1, 2, 3, 4, 5])
        #expect(window.firstChannelOptions == [0, 1, 2])
        #expect(window.firstChannelOptions.map(window.channelLabel) == ["1", "2", "3"])
        #expect(window.outputChannelOptions == [0, 1, 2, 3, 4, 5, 6, 7])

        window.setFirstOutputChannel(2)
        window.setOutputChannel(.lfe, to: 0)

        #expect(window.outputMap.channels == [2, 3, 4, 0, 6, 7])
        #expect(window.outputContiguousStart == nil)
        #expect(controller.outputPreferences(for: "usb").outputMap.channels == [2, 3, 4, 0, 6, 7])
    }

    @Test func duplicateShowsTheHintOnTheOutputAndBlocksEveryRouteOnIt() {
        let window = outputWindow()

        window.setOutputChannel(.leftSurround, to: 2)

        #expect(window.outputMapHint == "C and Ls both use output channel 3. Give each speaker its own channel.")
        #expect(!controller.canEnable(Fixtures.loopbackToUsb))
        #expect(!controller.canEnable(Fixtures.usbToUsb))
        #expect(harness.makeWindow(l10n: Fixtures.german).text.message(.outputMap(.duplicate(.left, .right, channel: 0)), name: { $0 })
            == "L und R nutzen beide Ausgangskanal 1. Gib jedem Lautsprecher einen eigenen Kanal.")
    }

    @Test func outputMapIsLockedWhileOneRouteOnItIsOn() async {
        let window = outputWindow()
        await controller.enable(Fixtures.usbToUsb)

        window.setFirstOutputChannel(2)

        #expect(!window.canEditOutputMap)
        #expect(window.outputLockNote == "Switch off every route on this output to change its output channels.")
        #expect(window.outputMap == .identity)
    }

    @Test func bassManagementIsPersistedAndAppliedToTheOutput() async {
        let window = outputWindow()
        await controller.enable(Fixtures.loopbackToUsb)

        window.setSmall(.surrounds, isSmall: true)
        window.setSmall(.center, isSmall: true)
        window.setSmall(.center, isSmall: false)
        window.setCrossover(60)

        #expect(window.smallSpeakers == .surrounds)
        #expect(window.crossoverHz == 60)
        #expect(harness.engine.bass["usb"] == FakeEngine.Bass(smallSpeakers: .surrounds, crossoverHz: 60, lfeGainDb: 0))
        #expect(window.speakerGroups.map(\.label) == ["Front L/R", "Center", "Surround Ls/Rs"])
        #expect(window.crossoverLabel(60) == "60 Hz")
    }

    @Test func bassNoteShowsWhileARouteOnTheOutputPassesThrough() async {
        let window = outputWindow()
        await controller.enable(Fixtures.loopbackToUsb)
        #expect(window.bassManagementNote == nil)

        harness.engine.setState(.running, for: Fixtures.loopbackToUsb) { $0.activeMode = .passthrough }
        harness.tick(seconds: 1)

        #expect(window.bassManagementNote == "Bass management applies to the upmix only; passthrough is not changed.")
    }

    @Test func testTonesNeedAnEnabledRouteOnTheOutput() async {
        let window = outputWindow()
        let german = harness.makeWindow(l10n: Fixtures.german)
        german.select(.output("usb"))

        window.setTestTone(.center)
        #expect(!window.canUseTestTone)
        #expect(window.testTone == nil)
        #expect(window.testToneNote == "Test tones need a route on this output that is switched on.")
        #expect(german.testToneNote == "Testt\u{00F6}ne brauchen eine eingeschaltete Route auf diesem Ausgang.")

        await controller.enable(Fixtures.usbToUsb)
        window.setTestTone(.center)

        #expect(window.canUseTestTone)
        #expect(window.testTone == .center)
        #expect(window.testToneNote == nil)
        #expect(harness.engine.testTones == ["usb": .center])
        #expect(window.testToneLabel(.leftSurround) == "Test tone left surround")
    }

    @Test func limiterCountersAndPostLimiterMeters() async {
        let window = outputWindow()
        let german = harness.makeWindow(l10n: Fixtures.german)
        german.select(.output("usb"))
        await controller.enable(Fixtures.loopbackToUsb)
        var stats = OutputStats()
        stats.routes = 1
        stats.isRunning = true
        stats.rate = 48000
        stats.bufferFrames = 512
        stats.lookaheadMs = 1.5
        stats.limiterEngagements = 3
        stats.limiterMaxReductionDb = 6.12
        stats.outputDiscontinuities = 1
        harness.engine.outputStatsByUID["usb"] = stats
        harness.engine.outputMetersByUID["usb"] = OutputMeters(peak: [0.98855, 0, 0, 0, 0, 0])

        harness.tick(seconds: 1)
        window.setVisible(true)
        harness.meterScheduler.fire()

        #expect(window.outputCounters.map(\.label) == [
            "Routes on this output", "State", "Sample rate", "Buffer", "Limiter lookahead", "Limiter engagements",
            "Largest limiter reduction", "Output gaps",
        ])
        #expect(window.outputCounters.map(\.value) == ["1", "Running", "48000 Hz", "512 frames", "1.5 ms", "3", "6.1 dB", "1"])
        #expect(german.outputCounters.map(\.value) == ["1", "L\u{00E4}uft", "48000 Hz", "512 Frames", "1,5 ms", "3", "6,1 dB", "1"])
        #expect(german.outputCounters[6].label == "Gr\u{00F6}\u{00DF}te Limiter-Absenkung")
        #expect(window.outputMeterRows.map(\.id) == ["out.0", "out.1", "out.2", "out.3", "out.4", "out.5"])
        #expect(window.outputMeterRows[0].valueText == "-0.1 dBFS")
    }
}

@MainActor
@Suite struct SettingsWindowDeviceUpdateTests {
    let harness = Harness()

    @Test func aVirtualDeviceThatGrowsAndIsRenamedAfterItAppearedShowsUpWithItsNewName() async {
        let fresh = AudioDevice(id: 60, uid: "new-virtual", name: "Loopback Audio", inputChannels: 2, outputChannels: 2, nominalRate: 48000)
        let configured = AudioDevice(id: 60, uid: "new-virtual", name: "1. Music", inputChannels: 6, outputChannels: 6, nominalRate: 48000)
        let window = harness.makeWindow()

        harness.catalog.publish(Fixtures.all + [fresh])
        await harness.controller.observeCatalogChanges()
        #expect(window.inputOptions.map(\.name) == ["Loopback 6ch", "USB Interface", "Loopback Audio"])
        #expect(window.outputOptions.map(\.id) == ["hdmi", "loopback", "usb"])

        harness.catalog.publish(Fixtures.all + [configured])
        await harness.controller.observeCatalogChanges()
        #expect(window.inputOptions.map(\.name) == ["Loopback 6ch", "USB Interface", "1. Music"])
        #expect(window.outputOptions.map(\.id) == ["hdmi", "loopback", "usb", "new-virtual"])
    }
}

@MainActor
@Suite struct SettingsWindowRouteOutputLinkTests {
    let harness = Harness()

    @Test func theRoutePageSummarizesItsOutputMapAndLinksToTheOutputPage() {
        harness.addRoutes(Fixtures.loopbackToUsb)
        let window = harness.makeWindow()
        let german = harness.makeWindow(l10n: Fixtures.german)
        window.select(.route(Fixtures.loopbackToUsb))
        german.select(.route(Fixtures.loopbackToUsb))
        #expect(window.routeOutputSummary == "USB Interface: channels 1-6")

        #expect(harness.controller.setOutputMap(.contiguous(from: 2), for: "usb"))
        #expect(window.routeOutputSummary == "USB Interface: channels 3-8")
        #expect(german.routeOutputSummary == "USB Interface: Kan\u{E4}le 3-8")

        var custom = OutputChannelMap.contiguous(from: 2)
        custom[.center] = 0
        #expect(harness.controller.setOutputMap(custom, for: "usb"))
        #expect(window.routeOutputSummary == "USB Interface: channels 3, 4, 1, 6, 7, 8")

        window.selectRouteOutput()
        #expect(window.selection == .output("usb"))
        #expect(window.selectedOutputUID == "usb")
        #expect(window.routeOutputSummary == nil)
    }
}

@MainActor
@Suite struct SettingsWindowGeneralTests {
    let harness = Harness()

    var controller: RoutesController { harness.controller }

    @Test func generalPageShowsTheAutostartToggle() {
        let window = harness.makeWindow()

        #expect(window.autostart.label == "Open at login")
        #expect(!window.autostart.isOn)
        #expect(window.autostart.canToggle)
        #expect(window.autostart.hintText == nil)
        #expect(window.autostart.errorText == nil)
    }

    @Test func requiresApprovalShowsHintAndLoginItemsButton() {
        harness.loginItem.status = .requiresApproval
        let window = harness.makeWindow()
        window.refreshAutostart()

        #expect(window.autostart.isOn)
        #expect(window.autostart.hintText == "Allow Sixfold in System Settings > General > Login Items.")
        #expect(window.autostart.opensLoginItems)

        window.openLoginItems()
        #expect(harness.loginItem.settingsOpened == 1)
    }

    @Test func enabledShowsNoHint() {
        harness.loginItem.status = .enabled
        let window = harness.makeWindow()
        window.refreshAutostart()

        #expect(window.autostart.isOn)
        #expect(window.autostart.hintText == nil)
        #expect(!window.autostart.opensLoginItems)
    }

    @Test func unavailableDisablesTheToggleWithItsText() {
        harness.loginItem.status = .unavailable
        let window = harness.makeWindow()
        window.refreshAutostart()

        #expect(!window.autostart.canToggle)
        #expect(window.autostart.hintText == "Open at login is not available for this copy of Sixfold.")
    }

    @Test func togglingOnRegistersOnceAndAFailureShowsTheError() {
        let window = harness.makeWindow()
        harness.loginItem.registerFails = true

        window.setAutostart(true)

        #expect(harness.loginItem.registerCalls == 1)
        #expect(window.autostart.errorText == "Could not add Sixfold to the login items.")
        #expect(!window.autostart.isOn)

        harness.loginItem.registerFails = false
        window.setAutostart(true)

        #expect(window.autostart.errorText == nil)
        #expect(window.autostart.isOn)
    }

    @Test func germanTexts() {
        harness.loginItem.status = .requiresApproval
        let window = harness.makeWindow(l10n: Fixtures.german)
        window.refreshAutostart()

        #expect(window.autostart.label == "Beim Anmelden starten")
        #expect(window.autostart.hintText == "Erlaube Sixfold in Systemeinstellungen > Allgemein > Anmeldeobjekte.")
        #expect(window.autostart.openLoginItemsLabel == "Anmeldeobjekte \u{00F6}ffnen")
    }

    @Test func generalSelectionSurvivesARouteRemovalAndPollsNoMeters() async {
        harness.addRoutes(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi)
        await controller.enable(Fixtures.loopbackToHdmi)
        let window = harness.makeWindow()
        window.setVisible(true)
        window.select(.route(Fixtures.loopbackToHdmi))
        #expect(controller.meterTarget == .route(Fixtures.loopbackToHdmi))

        window.select(.general)
        #expect(controller.meterTarget == nil)
        #expect(!harness.meterScheduler.isRunning)

        window.removeRoute(Fixtures.loopbackToHdmi)

        #expect(window.selection == .general)
        #expect(controller.routes.map(\.key) == [Fixtures.usbToHdmi])
        #expect(window.selectedRouteKey == nil)
        #expect(window.selectedOutputUID == nil)
    }

    @Test func removingAnUnselectedRouteKeepsTheSelectedRoute() {
        harness.addRoutes(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi)
        let window = harness.makeWindow()
        window.select(.route(Fixtures.usbToHdmi))

        window.removeRoute(Fixtures.loopbackToHdmi)

        #expect(window.selection == .route(Fixtures.usbToHdmi))
    }
}
