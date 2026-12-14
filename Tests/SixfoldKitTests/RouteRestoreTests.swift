import Foundation
@testable import SixfoldKit
import Testing

/// Yields until the condition holds; no wall-clock time is involved, only the bound on yields.
@MainActor
private func eventually(_ condition: @MainActor () -> Bool) async -> Bool {
    for _ in 0..<100_000 {
        if condition() {
            return true
        }
        await Task.yield()
    }
    return false
}

private let absentMic = RouteKey(inputUID: "gone", outputUID: "hdmi")

private func on(_ key: RouteKey, input: String?, output: String?) -> RouteDefinition {
    RouteDefinition(key: key, inputName: input, outputName: output, enabled: true)
}

private let loopbackToUsbOn = on(Fixtures.loopbackToUsb, input: "Loopback 6ch", output: "USB Interface")
private let usbToHdmiOn = on(Fixtures.usbToHdmi, input: "USB Interface", output: "HDMI")
private let absentMicOn = on(absentMic, input: "Gone Mic", output: "HDMI")

extension Harness {
    /// Settings as a previous run left them; call before the controller is first used.
    func storeRoutes(
        _ routes: [RouteDefinition],
        preferences: [RouteKey: RoutePreferences] = [:],
        outputs: [String: OutputPreferences] = [:]
    ) {
        UserDefaultsSettingsStore(defaults: environment.defaults)
            .save(SixfoldSettings(routes: routes, routePreferences: preferences, outputPreferences: outputs))
    }

    func storedEnabled() -> [Bool] {
        UserDefaultsSettingsStore(defaults: environment.defaults).load().routes.map(\.enabled)
    }

    /// `start()` plus the launch probe and any microphone request with their follow-up passes.
    func launch() async {
        controller.start()
        await controller.awaitPendingStarts()
    }

    func publishDevices(_ list: [AudioDevice]) async {
        catalog.publish(list)
        await controller.observeCatalogChanges()
        await controller.awaitPendingStarts()
    }
}

@MainActor
@Suite struct PersistedToggleTests {
    @Test func jsonWithoutTheToggleLoadsEveryRouteOff() {
        let environment = TestEnvironment()
        let json = """
            {"outputPreferences":{},"routePreferences":[],"routes":[{"key":{"inputUID":"loopback","outputUID":"usb"},\
            "inputName":"Loopback 6ch"},{"key":{"inputUID":"usb","outputUID":"hdmi"}}]}
            """
        environment.defaults.set(Data(json.utf8), forKey: UserDefaultsSettingsStore.key)

        let settings = UserDefaultsSettingsStore(defaults: environment.defaults).load()

        #expect(settings.routes.map(\.id) == [Fixtures.loopbackToUsb, Fixtures.usbToHdmi])
        #expect(settings.routes.map(\.enabled) == [false, false])
    }

    @Test func enableWritesTrueDisableWritesFalseAndShutdownKeepsTrue() async {
        let harness = Harness()
        harness.addRoutes(Fixtures.loopbackToUsb, Fixtures.usbToHdmi)

        await harness.enable(Fixtures.loopbackToUsb, Fixtures.usbToHdmi)
        let json = String(data: harness.environment.defaults.data(forKey: UserDefaultsSettingsStore.key) ?? Data(), encoding: .utf8) ?? ""
        #expect(harness.storedEnabled() == [true, true])
        #expect(json.contains("\"enabled\":true"))

        harness.controller.disable(Fixtures.usbToHdmi)
        #expect(harness.storedEnabled() == [true, false])

        harness.controller.shutdown()
        #expect(harness.storedEnabled() == [true, false])
        #expect(harness.engine.routes.isEmpty)
    }

    @Test func replacingARouteYieldsAnOffRoute() throws {
        var settings = SixfoldSettings(routes: [loopbackToUsbOn])

        try settings.replaceRoute(Fixtures.loopbackToUsb, with: on(Fixtures.loopbackToHdmi, input: "Loopback 6ch", output: "HDMI"))

        #expect(settings.routes == [RouteDefinition(key: Fixtures.loopbackToHdmi, inputName: "Loopback 6ch", outputName: "HDMI")])
    }
}

@MainActor
@Suite struct RouteRestoreTests {
    let harness = Harness()

    var controller: RoutesController { harness.controller }
    var engine: FakeEngine { harness.engine }

    @Test func launchRestoresEveryOnRouteWithTheSameConfigAsAManualEnable() async {
        harness.storeRoutes(
            [loopbackToUsbOn, usbToHdmiOn],
            preferences: [Fixtures.usbToHdmi: RoutePreferences(mode: .upmix, detectHold: 20, intensity: 0.4)],
            outputs: ["hdmi": OutputPreferences(outputMap: .identity, smallSpeakers: .mains, crossoverHz: 100, lfeGainDb: 0)]
        )

        await harness.launch()

        #expect(engine.addCalls.map(\.inputUID) == ["loopback", "usb"])
        #expect(engine.addCalls.map(\.outputUID) == ["usb", "hdmi"])
        #expect(engine.addCalls.first?.config.inputMap == .contiguous(from: 0, channelCount: 6))
        #expect(engine.addCalls.last?.config == RouteConfig(
            inputMap: InputChannelMap(left: 0, right: 1),
            outputMap: [0, 1, 2, 3, 4, 5],
            intensity: 0.4,
            smallSpeakers: .mains,
            crossoverHz: 100,
            lfeGainDb: 0,
            safetyMs: 2,
            mode: .upmix,
            detectHoldSec: 20
        ))
        #expect(controller.runningKeys == [Fixtures.loopbackToUsb, Fixtures.usbToHdmi])
        #expect(controller.routeMessages.isEmpty)
    }

    @Test func anAbsentInputWaitsWithItsNameAndStartsWithTheDefaultMapOfTheArrivingDevice() async {
        harness.storeRoutes([loopbackToUsbOn])
        harness.catalog.devices = [Fixtures.usb, Fixtures.hdmi]

        await harness.launch()

        #expect(engine.addCalls.isEmpty)
        #expect(controller.isEnabled(Fixtures.loopbackToUsb))
        #expect(!controller.isRunning(Fixtures.loopbackToUsb))
        #expect(harness.makeMenu().rows.first?.status == "Waiting for Loopback 6ch")
        #expect(harness.makeMenu(l10n: Fixtures.german).rows.first?.status == "Wartet auf Loopback 6ch")
        #expect(harness.makeMenu().rows.first?.isEnabled == true)

        let eightChannels = AudioDevice(id: 10, uid: "loopback", name: "Loopback 6ch", inputChannels: 8, outputChannels: 8, nominalRate: 48000)
        await harness.publishDevices([eightChannels, Fixtures.usb, Fixtures.hdmi])

        #expect(engine.addCalls.count == 1)
        #expect(engine.addCalls.first?.config.inputMap == .contiguous(from: 0, channelCount: 8))
        #expect(controller.isRunning(Fixtures.loopbackToUsb))
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == nil)
    }

    @Test func aPendingProbeHoldsEveryStartAndEveryRequestUntilItEnds() async {
        harness.permission.status = .undetermined
        harness.storeRoutes([loopbackToUsbOn, usbToHdmiOn, absentMicOn])
        await harness.tapSystem.holdProbes()

        controller.start()

        #expect(engine.addCalls.isEmpty)
        #expect(harness.permission.requestCount == 0)
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == .capturePermissionPending)
        #expect(controller.routeMessages[absentMic] == .capturePermissionPending)
        #expect(harness.makeMenu().rows.map(\.status) == Array(repeating: "Waiting for audio capture permission", count: 3))

        await harness.tapSystem.releaseProbe(result: .success(.seconds(1)))
        await controller.awaitPendingStarts()

        #expect(harness.permission.requestCount == 1)
        #expect(engine.addCalls.map(\.inputUID) == ["loopback", "usb"])
        #expect(controller.routeMessages[absentMic] == .deviceUnavailable)
        #expect(harness.makeMenu().rows.last?.status == "Waiting for Gone Mic")
    }

    @Test func aMapProblemAtRestoreSwitchesTheRouteOffAndAManualEnableIsRefused() async {
        harness.storeRoutes([loopbackToUsbOn], outputs: [
            "usb": OutputPreferences(outputMap: .contiguous(from: 2), smallSpeakers: [], crossoverHz: 80, lfeGainDb: 0),
        ])
        let smaller = AudioDevice(id: 20, uid: "usb", name: "USB Interface", inputChannels: 2, outputChannels: 6, nominalRate: 48000)
        harness.catalog.devices = [Fixtures.loopback, smaller]
        let problem = StatusMessage.outputMap(.outOfRange(.leftSurround, channel: 6, available: 6))

        await harness.launch()

        #expect(engine.addCalls.isEmpty)
        #expect(!controller.isEnabled(Fixtures.loopbackToUsb))
        #expect(harness.storedEnabled() == [false])
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == problem)
        #expect(!harness.activity.isHeld)
        #expect(!controller.canEnable(Fixtures.loopbackToUsb))

        await controller.enable(Fixtures.loopbackToUsb)

        #expect(engine.addCalls.isEmpty)
        #expect(!controller.isEnabled(Fixtures.loopbackToUsb))
        #expect(harness.storedEnabled() == [false])
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == problem)
    }

    @Test func aManualEnableWithAnAbsentOutputPersistsOnWaitsAndRunsWhenItAppears() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        harness.catalog.devices = [Fixtures.loopback, Fixtures.hdmi]
        #expect(controller.canEnable(Fixtures.loopbackToUsb))

        await controller.enable(Fixtures.loopbackToUsb)

        #expect(harness.storedEnabled() == [true])
        #expect(engine.addCalls.isEmpty)
        #expect(harness.makeMenu().rows.first?.status == "Waiting for USB Interface")

        await harness.publishDevices(Fixtures.all)

        #expect(controller.isRunning(Fixtures.loopbackToUsb))
        #expect(engine.addCalls.map(\.outputUID) == ["usb"])
    }

    @Test func aDeniedLaunchRequestIsMadeOnceAndAGrantInSystemSettingsStartsTheRoutesLater() async {
        harness.permission.status = .undetermined
        harness.permission.grantsRequest = false
        harness.storeRoutes([loopbackToUsbOn, usbToHdmiOn])

        await harness.launch()
        await harness.publishDevices(Fixtures.all)
        await harness.publishDevices(Fixtures.all)

        #expect(harness.permission.requestCount == 1)
        #expect(engine.addCalls.isEmpty)
        #expect(controller.routes.map(\.enabled) == [true, true])
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == .microphoneDenied)
        #expect(controller.routeMessages[Fixtures.usbToHdmi] == .microphoneDenied)

        harness.permission.status = .granted
        await harness.publishDevices(Fixtures.all)

        #expect(harness.permission.requestCount == 1)
        #expect(controller.runningKeys == [Fixtures.loopbackToUsb, Fixtures.usbToHdmi])
        #expect(controller.routeMessages.isEmpty)
    }

    @Test func aRouteWhoseDeviceArrivesAfterTheProbeIsStillAskedOnce() async {
        harness.permission.status = .undetermined
        harness.storeRoutes([loopbackToUsbOn])
        harness.catalog.devices = [Fixtures.usb, Fixtures.hdmi]
        await harness.tapSystem.holdProbes()
        controller.start()

        await harness.tapSystem.releaseProbe(result: .success(.seconds(1)))
        await controller.awaitPendingStarts()

        #expect(harness.permission.requestCount == 0)
        #expect(harness.makeMenu().rows.first?.status == "Waiting for Loopback 6ch")

        await harness.publishDevices(Fixtures.all)

        #expect(harness.permission.requestCount == 1)
        #expect(controller.isRunning(Fixtures.loopbackToUsb))
    }

    @Test func aUserEnableDuringTheLaunchRequestJoinsIt() async {
        harness.permission.status = .undetermined
        harness.permission.holdsRequests = true
        harness.storeRoutes([loopbackToUsbOn, RouteDefinition(key: Fixtures.usbToHdmi, inputName: "USB Interface", outputName: "HDMI")])
        controller.start()
        #expect(await eventually { harness.permission.pendingRequests == 1 })
        #expect(harness.makeMenu().rows.first?.status == "Waiting")
        #expect(harness.makeMenu().rows.first?.messageText == nil)

        let enabling = Task { await controller.enable(Fixtures.usbToHdmi) }
        #expect(await eventually { controller.isEnabled(Fixtures.usbToHdmi) })
        harness.permission.releaseRequests()
        await enabling.value

        #expect(harness.permission.requestCount == 1)
        #expect(controller.runningKeys == [Fixtures.loopbackToUsb, Fixtures.usbToHdmi])
    }

    @Test func aRouteThatJoinedARequestLeftUndeterminedIsNotAskedAgain() async {
        harness.permission.status = .undetermined
        harness.permission.holdsRequests = true
        harness.permission.leavesUndetermined = true
        harness.storeRoutes([loopbackToUsbOn, RouteDefinition(key: Fixtures.usbToHdmi, inputName: "USB Interface", outputName: "HDMI")])
        controller.start()
        #expect(await eventually { harness.permission.pendingRequests == 1 })

        let enabling = Task { await controller.enable(Fixtures.usbToHdmi) }
        #expect(await eventually { controller.isEnabled(Fixtures.usbToHdmi) })
        harness.permission.releaseRequests()
        await enabling.value
        await controller.awaitPendingStarts()

        #expect(harness.permission.requestCount == 1)
        #expect(controller.runningKeys.isEmpty)
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == .microphoneDenied)
        #expect(controller.routeMessages[Fixtures.usbToHdmi] == .microphoneDenied)
        #expect(controller.isEnabled(Fixtures.loopbackToUsb))
        #expect(controller.isEnabled(Fixtures.usbToHdmi))
    }

    @Test func aWaitingRouteDoesNotBlockOutputMapEdits() async {
        harness.storeRoutes([absentMicOn])

        await harness.launch()

        #expect(controller.isEnabled(absentMic))
        #expect(!controller.isRunning(absentMic))
        #expect(controller.canEditOutputMap("hdmi"))
        #expect(controller.setOutputMap(.contiguous(from: 2), for: "hdmi"))
        #expect(controller.outputPreferences(for: "hdmi").outputMap == .contiguous(from: 2))
    }

    @Test func aDisableDuringTheRequestKeepsTheRouteOffAfterItReturns() async {
        harness.permission.status = .undetermined
        harness.permission.holdsRequests = true
        harness.storeRoutes([loopbackToUsbOn])
        controller.start()
        #expect(await eventually { harness.permission.pendingRequests == 1 })

        controller.disable(Fixtures.loopbackToUsb)
        harness.permission.releaseRequests()
        await controller.awaitPendingStarts()

        #expect(engine.addCalls.isEmpty)
        #expect(!controller.isEnabled(Fixtures.loopbackToUsb))
        #expect(harness.storedEnabled() == [false])
    }

    @Test func anEngineErrorKeepsTheRouteOnAndTheNextDeviceListRetriesIt() async {
        harness.storeRoutes([loopbackToUsbOn])
        engine.addError = .deviceStartFailed

        await harness.launch()

        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == .engine(.deviceStartFailed))
        #expect(controller.isEnabled(Fixtures.loopbackToUsb))
        #expect(harness.makeMenu().rows.first?.status == "Waiting")

        engine.addError = nil
        await harness.publishDevices(Fixtures.all)

        #expect(controller.isRunning(Fixtures.loopbackToUsb))
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == nil)
        #expect(engine.addCalls.count == 2)
    }

    @Test func aUserDisableOfAWaitingRouteClearsTheMessageAndItNoLongerStarts() async {
        harness.storeRoutes([loopbackToUsbOn])
        harness.catalog.devices = [Fixtures.usb, Fixtures.hdmi]
        await harness.launch()
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == .deviceUnavailable)

        controller.disable(Fixtures.loopbackToUsb)

        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == nil)
        #expect(harness.makeMenu().rows.first?.status == "Off")

        await harness.publishDevices(Fixtures.all)

        #expect(engine.addCalls.isEmpty)
    }

    @Test func afterShutdownNoTriggerReachesTheEngine() async {
        harness.storeRoutes([usbToHdmiOn, loopbackToUsbOn])
        harness.catalog.devices = [Fixtures.usb, Fixtures.hdmi]
        await harness.launch()
        #expect(engine.addCalls.map(\.inputUID) == ["usb"])

        controller.shutdown()
        await harness.publishDevices(Fixtures.all)

        #expect(engine.routes.isEmpty)
        #expect(engine.addCalls.count == 1)
        #expect(harness.storedEnabled() == [true, true])
        #expect(!harness.activity.isHeld)
    }

    @Test func theActivityGuardHoldsWhileAnyRouteIsOnAndTheIconOnlyWhileOneRuns() async {
        harness.storeRoutes([on(Fixtures.loopbackToHdmi, input: "Loopback 6ch", output: "HDMI"), absentMicOn])

        await harness.launch()

        #expect(controller.runningKeys == [Fixtures.loopbackToHdmi])
        #expect(harness.activity.isHeld)
        #expect(harness.makeMenu().hasRunningRoutes)

        controller.disable(Fixtures.loopbackToHdmi)

        #expect(!harness.makeMenu().hasRunningRoutes)
        #expect(harness.activity.isHeld)

        controller.disable(absentMic)

        #expect(!harness.activity.isHeld)
    }

    @Test func aRestoredWaitingRouteBeginsTheActivityAtLaunch() async {
        harness.storeRoutes([absentMicOn])

        await harness.launch()

        #expect(!controller.hasRunningRoutes)
        #expect(harness.activity.isHeld)
    }
}

@MainActor
@Suite struct AppRouteRestoreTests {
    let harness = Harness(apps: [AppFixtures.spotify()])
    let spotifyOn = RouteDefinition(key: AppFixtures.spotifyToUsb, inputName: "Spotify", outputName: "USB Interface", enabled: true)

    @Test func anOnAppRouteRestoresOnItsTapAggregate() async {
        harness.permission.status = .undetermined
        harness.storeRoutes([spotifyOn])

        await harness.launch()
        await harness.controller.awaitTapOperations(for: AppFixtures.spotifyToUsb)

        #expect(harness.log.entries(withPrefix: "addRoute") == ["addRoute input=\(AppFixtures.spotifyAggregate) output=usb"])
        #expect(harness.permission.requestCount == 0)
        #expect(harness.controller.tapInfo(for: AppFixtures.spotifyToUsb)?.deviceUID == "builtin")
    }

    @Test func belowMacOS144AnOnAppRouteWaitsWithTheNote() async {
        harness.appRoutesSupported = false
        harness.storeRoutes([spotifyOn])

        await harness.launch()

        #expect(harness.engine.addCalls.isEmpty)
        #expect(harness.makeMenu().rows.first?.status == "Waiting")
        #expect(harness.makeMenu().rows.first?.messageText == "App sources need macOS 14.4 or later.")
        #expect(harness.makeMenu(l10n: Fixtures.german).rows.first?.status == "Wartet")
    }

    @Test func anAbsentOutputShowsWaitingForItsName() async {
        harness.storeRoutes([spotifyOn])
        harness.catalog.devices = [Fixtures.builtin, Fixtures.hdmi]

        await harness.launch()

        #expect(harness.engine.addCalls.isEmpty)
        #expect(harness.makeMenu().rows.first?.status == "Waiting for USB Interface")
    }
}
