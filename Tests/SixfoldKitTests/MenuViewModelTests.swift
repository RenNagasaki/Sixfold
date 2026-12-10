import Foundation
import SixfoldKit
import Testing

@MainActor
@Suite struct MenuViewModelRouteTests {
    let harness = Harness()

    @Test func startCallsEngineWithConfigBuiltFromSelection() async {
        let model = harness.makeSelectedModel()
        model.setFirstInputChannel(2)
        model.setMode(.upmix)
        model.setDetectHold(30)
        model.setIntensity(0.8)
        model.setSmall(.mains, isSmall: true)
        model.setCrossover(100)

        await model.start()

        #expect(harness.engine.startCalls == [
            RouteConfig(
                inputDevice: 10,
                outputDevice: 20,
                inputMap: InputChannelMap(channels: [2, 3, 4, 5, nil, nil, nil, nil])!,
                outputMap: [0, 1, 2, 3, 4, 5],
                intensity: 0.8,
                smallSpeakers: .mains,
                crossoverHz: 100,
                lfeGainDb: 0,
                safetyMs: 2,
                mode: .upmix,
                detectHoldSec: 30
            ),
        ])
        #expect(model.routeState == .priming)
        #expect(model.isRouteActive)
        #expect(model.messageText == nil)
        #expect(harness.activity.isHeld)
        #expect(harness.statsScheduler.interval == 1)
        #expect(harness.statsScheduler.isRunning)
    }

    @Test func stopCallsEngineStopAndReleasesTheRoute() async {
        let model = harness.makeSelectedModel()
        await model.start()

        model.stop()

        #expect(harness.engine.stopCalls == 1)
        #expect(harness.engine.state == .idle)
        #expect(model.routeState == .idle)
        #expect(!model.isRouteActive)
        #expect(!harness.statsScheduler.isRunning)
        #expect(!harness.activity.isHeld)
    }

    @Test func statsPollFollowsTheEngineState() async {
        let model = harness.makeSelectedModel()
        await model.start()
        harness.engine.simulate(.running)

        harness.tick(seconds: 1)

        #expect(model.routeState == .running)
        #expect(model.isRouteActive)
    }

    @Test(arguments: [
        (EngineError.deviceNotFound, "The device was not found or is no longer available."),
        (.channelOutOfRange, "The selected channels do not exist on the device."),
        (.formatUnsupported, "The device format is not supported. Set the device to 32-bit float in Audio MIDI Setup."),
        (.deviceStartFailed, "The audio device could not be started. Check that no other app uses it exclusively, then try again."),
        (.alreadyRunning, "Upmix is already running."),
        (.notRunning, "Upmix is not running."),
        (.invalidArgument, "A setting is out of range, or input and output are the same device."),
        (.notImplemented, "This function is not available in this build."),
        (.unknown(42), "The engine reported an unexpected error (code 42)."),
    ])
    func engineStartErrorShowsLocalizedMessage(error: EngineError, expected: String) async {
        let model = harness.makeSelectedModel()
        harness.engine.startError = error

        await model.start()

        #expect(model.messageText == expected)
        #expect(model.routeState == .idle)
        #expect(!harness.activity.isHeld)
        #expect(!harness.statsScheduler.isRunning)
    }

    @Test func undeterminedPermissionThatIsGrantedStarts() async {
        harness.permission.status = .undetermined
        harness.permission.grantsRequest = true
        let model = harness.makeSelectedModel()

        await model.start()

        #expect(harness.permission.requestCount == 1)
        #expect(harness.engine.startCalls.count == 1)
        #expect(model.routeState == .priming)
    }

    @Test func undeterminedPermissionThatIsDeniedShowsHintWithoutEngineCall() async {
        harness.permission.status = .undetermined
        harness.permission.grantsRequest = false
        let model = harness.makeSelectedModel()

        await model.start()

        #expect(harness.permission.requestCount == 1)
        #expect(harness.engine.startCalls.isEmpty)
        #expect(model.messageText == "Microphone access is denied, so Sixfold only receives silence. Allow Sixfold in System Settings > Privacy & Security > Microphone.")
        #expect(model.routeState == .idle)
    }

    @Test func deniedPermissionShowsHintWithoutRequestOrEngineCall() async {
        harness.permission.status = .denied
        let model = harness.makeSelectedModel()

        await model.start()

        #expect(harness.permission.requestCount == 0)
        #expect(harness.engine.startCalls.isEmpty)
        #expect(model.message == .microphoneDenied)
    }

    @Test func permissionTurningDeniedWhileRunningShowsHintAndKeepsTheRoute() async {
        let model = harness.makeSelectedModel()
        await model.start()
        harness.engine.simulate(.running)

        harness.permission.status = .denied
        harness.tick(seconds: 1)

        #expect(model.message == .microphoneDenied)
        #expect(model.routeState == .running)
        #expect(harness.engine.stopCalls == 0)
    }

    @Test(arguments: [
        (RouteState.stoppedDeviceLost, "Upmix stopped: a device was disconnected."),
        (.stoppedFormatChanged, "Upmix stopped: the sample rate or format of a device changed."),
    ])
    func stoppedStateShowsReasonResetsToggleAndCallsStop(state: RouteState, expected: String) async {
        let model = harness.makeSelectedModel()
        await model.start()

        harness.engine.simulate(state)
        harness.tick(seconds: 1)

        #expect(model.messageText == expected)
        #expect(!model.isRouteActive)
        #expect(model.routeState == .idle)
        #expect(harness.engine.stopCalls == 1)
        #expect(harness.engine.state == .idle)
        #expect(!harness.statsScheduler.isRunning)
        #expect(!harness.activity.isHeld)
    }

    @Test func toggleBindingStartsAndStops() async {
        let model = harness.makeSelectedModel()

        await model.setRouteActive(true)
        #expect(harness.engine.state == .priming)

        await model.setRouteActive(false)
        #expect(harness.engine.state == .idle)
        #expect(harness.engine.stopCalls == 1)
    }

    @Test func parameterChangesGoToTheEngineWhileIdleAndArePersisted() {
        let model = harness.makeSelectedModel()

        model.setIntensity(0.9)
        model.setSmall(.surrounds, isSmall: true)
        model.setSmall(.center, isSmall: true)
        model.setSmall(.center, isSmall: false)
        model.setCrossover(60)

        #expect(harness.engine.intensity == 0.9)
        #expect(harness.engine.smallSpeakers == .surrounds)
        #expect(harness.engine.crossoverHz == 60)
        let stored = harness.store.load()
        #expect(stored.intensity == 0.9)
        #expect(stored.smallSpeakers == .surrounds)
        #expect(stored.crossoverHz == 60)
    }

    @Test func intensityOutsideTheRangeIsClamped() {
        let model = harness.makeSelectedModel()

        model.setIntensity(1.7)

        #expect(model.intensity == 1)
        #expect(harness.engine.intensity == 1)
        #expect(model.message == nil)
    }

    @Test func testToneGoesToTheEngineAndIsClearedByStop() async {
        let model = harness.makeSelectedModel()
        await model.start()

        model.setTestTone(.lfe)
        #expect(harness.engine.testTone == .lfe)
        #expect(model.testTone == .lfe)

        model.stop()
        #expect(harness.engine.testTone == nil)
        #expect(model.testTone == nil)
    }
}

@MainActor
@Suite struct MenuViewModelDeviceTests {
    let harness = Harness()

    @Test func optionsListInputsWithChannelsAndOutputsWithSixChannelsExceptTheInput() {
        let model = harness.makeModel()
        model.selectInput(uid: Fixtures.loopback.uid)

        #expect(model.inputOptions.map(\.id) == ["loopback", "usb"])
        #expect(model.outputOptions.map(\.id) == ["hdmi", "usb"])
        #expect(model.inputFirstChannelOptions == [0, 1, 2, 3, 4])
    }

    @Test func choosingTheOutputDeviceAsInputClearsTheOutput() {
        let model = harness.makeSelectedModel()

        model.selectInput(uid: Fixtures.usb.uid)

        #expect(model.selectedOutputUID == nil)
        #expect(model.outputOptions.map(\.id) == ["hdmi", "loopback"])
        #expect(model.inputMap == InputChannelMap(left: 0, right: 1))
        #expect(model.inputFirstChannelOptions == [0])
        #expect(!model.canStart)
    }

    @Test func selectedDeviceVanishingBeforeStartShowsHintAndRefreshes() async {
        let model = harness.makeSelectedModel()
        #expect(model.canStart)
        harness.catalog.devices = [Fixtures.loopback, Fixtures.hdmi]

        await model.start()

        #expect(harness.engine.startCalls.isEmpty)
        #expect(model.messageText == "The selected device is not available. Connect it or choose another device.")
        #expect(model.outputOptions == [
            DeviceOption(id: "hdmi", name: "HDMI", isAvailable: true),
            DeviceOption(id: "usb", name: "Device not connected", isAvailable: false),
        ])
        #expect(!model.canStart)
    }

    @Test func catalogChangeRemovingTheSelectedOutputUpdatesListAndDisablesStart() async {
        let model = harness.makeSelectedModel()
        harness.catalog.publish([Fixtures.builtin, Fixtures.hdmi, Fixtures.loopback])

        await model.observeCatalogChanges()

        #expect(model.outputOptions == [
            DeviceOption(id: "hdmi", name: "HDMI", isAvailable: true),
            DeviceOption(id: "usb", name: "Device not connected", isAvailable: false),
        ])
        #expect(model.selectedOutputUID == "usb")
        #expect(!model.canStart)

        harness.catalog.publish(Fixtures.all)
        await model.observeCatalogChanges()
        #expect(model.canStart)
    }

    @Test func selectionSurvivesANewModelInstanceAndResolvesByUID() async {
        let first = harness.makeSelectedModel()
        first.setFirstInputChannel(4)
        first.setInputChannel(.lfe, to: 2)
        first.setIntensity(0.25)
        first.setSmall(.center, isSmall: true)
        first.setCrossover(120)
        harness.catalog.devices = [
            AudioDevice(id: 77, uid: "loopback", name: "Loopback 6ch", inputChannels: 6, outputChannels: 6, nominalRate: 48000),
            AudioDevice(id: 88, uid: "usb", name: "USB Interface", inputChannels: 2, outputChannels: 8, nominalRate: 48000),
        ]

        let second = harness.makeModel()

        #expect(second.selectedInputUID == "loopback")
        #expect(second.selectedOutputUID == "usb")
        #expect(second.inputMap == InputChannelMap(channels: [4, 5, nil, 2, nil, nil, nil, nil])!)
        #expect(second.intensity == 0.25)
        #expect(second.smallSpeakers == .center)
        #expect(second.crossoverHz == 120)
        #expect(second.canStart)
        await second.start()
        #expect(harness.engine.startCalls.map(\.inputDevice) == [77])
        #expect(harness.engine.startCalls.map(\.outputDevice) == [88])
    }
}

@MainActor
@Suite struct MenuViewModelDisplayTests {
    let harness = Harness()

    @Test func meterPollRunsOnlyWhileTheMenuIsVisible() {
        let model = harness.makeModel()

        model.setMenuVisible(true)
        #expect(harness.meterScheduler.isRunning)
        #expect(harness.meterScheduler.interval == 0.05)

        model.setMenuVisible(false)
        #expect(!harness.meterScheduler.isRunning)
    }

    @Test func peakHoldDecaysAfterOnePointFiveSeconds() async {
        let model = harness.makeSelectedModel()
        await model.start()
        model.setMenuVisible(true)
        harness.engine.routeMeters = RouteMeters(inputPeak: [0.5, 0, 0, 0, 0, 0, 0, 0], inputRms: [0.25, 0, 0, 0, 0, 0, 0, 0])
        harness.meterScheduler.fire()
        harness.engine.routeMeters = RouteMeters(inputPeak: [0.1, 0, 0, 0, 0, 0, 0, 0], inputRms: [0.05, 0, 0, 0, 0, 0, 0, 0])

        harness.clock.advance(1.4)
        harness.meterScheduler.fire()
        let held = model.inputMeters[0]
        harness.clock.advance(0.1)
        harness.meterScheduler.fire()
        let decayed = model.inputMeters[0]

        #expect(abs(held.holdDb - -6.0206) < 0.001)
        #expect(abs(held.peakDb - -20) < 0.001)
        #expect(abs(held.rmsDb - -26.0206) < 0.001)
        #expect(abs(decayed.holdDb - -20) < 0.001)
        #expect(model.inputMeters[1] == .silent)
    }

    @Test func countersAreFormattedForTheLocale() async {
        harness.engine.routeStats.inputRate = 48000
        harness.engine.routeStats.fillFrames = 480
        harness.engine.routeStats.targetFillFrames = 960
        harness.engine.routeStats.driftPpm = -2.54
        harness.engine.routeStats.ratio = 1.000012
        harness.engine.routeStats.underruns = 1_234_567
        harness.engine.routeStats.overruns = 2
        harness.engine.routeStats.excessDiscards = 0
        harness.engine.routeStats.inputOverloads = 3
        harness.engine.routeStats.outputOverloads = 4
        harness.engine.routeStats.internalLatencyMs = 12.34
        harness.engine.routeStats.inputDiscontinuities = 2
        harness.engine.routeStats.lastInputGapFrames = 512
        harness.engine.routeStats.lastInputGapSec = 3725.46
        harness.engine.routeStats.outputDiscontinuities = 0
        let english = harness.makeSelectedModel()
        await english.start()
        harness.engine.simulate(.running)
        harness.tick(seconds: 1)
        let german = harness.makeModel(l10n: Fixtures.german)
        german.pollStats()

        #expect(english.counters.map(\.value) == [
            "Running", "10.0 / 20.0 ms", "-2.5 ppm", "1.000012", "1234567", "2", "0", "3 / 4", "12.3 ms",
            "2 (last +512.0 frames at 3725.5 s)", "0", "0", "0", "0", "0",
        ])
        #expect(german.counters.map(\.label) == [
            "Zustand", "F\u{00FC}llstand / Ziel", "Drift", "Verh\u{00E4}ltnis", "Unterl\u{00E4}ufe", "\u{00DC}berl\u{00E4}ufe",
            "Verworfene \u{00DC}bersch\u{00FC}sse", "\u{00DC}berlastungen ein / aus", "Interne Latenz",
            "L\u{00FC}cken Eingang", "L\u{00FC}cken Ausgang", "Moduswechsel", "Gegl\u{00E4}ttete Eingangsn\u{00E4}hte",
            "\u{00DC}bersprungene Eingangsn\u{00E4}hte", "Einblendungen nach Ausgangsl\u{00FC}cken",
        ])
        #expect(german.counters[1].value == "10,0 / 20,0 ms")
        #expect(german.counters[9].value == "2 (zuletzt +512,0 Frames bei 3725,5 s)")
    }

    @Test func outputGapRowShowsANegativeGap() async {
        harness.engine.routeStats.outputDiscontinuities = 1
        harness.engine.routeStats.lastOutputGapFrames = -256
        harness.engine.routeStats.lastOutputGapSec = 12.34
        let model = harness.makeSelectedModel()
        await model.start()
        harness.engine.simulate(.running)
        harness.tick(seconds: 1)

        let row = model.counters.first { $0.id == .counterOutputGaps }
        #expect(row?.label == "Output gaps")
        #expect(row?.value == "1 (last -256.0 frames at 12.3 s)")
    }

    @Test func idleCountersShowUnavailableFill() {
        let model = harness.makeModel()

        #expect(model.counters[0].value == "Stopped")
        #expect(model.counters[1].value == "-")
    }

    @Test func soakLogThroughTheModelWritesOneLinePerInterval() async throws {
        let model = harness.makeSelectedModel()
        await model.start()
        harness.engine.simulate(.running)

        model.setSoakLogging(true)
        harness.tick(seconds: 25)
        let url = try #require(model.soakLogURL)
        let lines = try String(contentsOf: url, encoding: .utf8).split(separator: "\n")

        #expect(url.lastPathComponent == "soak-20261209-100000Z.csv")
        #expect(lines.count == 4)
        #expect(lines.dropFirst().map { $0.prefix(29) } == [
            "2026-12-09T10:00:00Z,running,",
            "2026-12-09T10:00:10Z,running,",
            "2026-12-09T10:00:20Z,running,",
        ])

        model.setSoakLogging(false)
        #expect(model.soakLogURL == nil)
    }

    @Test func soakLogFailureShowsMessage() throws {
        let blocker = harness.environment.directory
        try FileManager.default.createDirectory(at: blocker.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data().write(to: blocker)
        let model = harness.makeModel()

        model.setSoakLogging(true)

        #expect(model.soakLogURL == nil)
        #expect(model.messageText == "The soak log could not be written.")
    }
}
