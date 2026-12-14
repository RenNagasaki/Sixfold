import Foundation
import SixfoldKit
import Testing

@MainActor
@Suite struct RoutesControllerEnableTests {
    let harness = Harness()

    var controller: RoutesController { harness.controller }
    var engine: FakeEngine { harness.engine }

    @Test func twoRoutesOnOneOutputGiveTwoAddCallsAndBothArePolled() async throws {
        harness.addRoutes(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi)

        await harness.enable(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi)
        harness.tick(seconds: 1)

        #expect(engine.addCalls.map(\.inputUID) == ["loopback", "usb"])
        #expect(engine.addCalls.map(\.outputUID) == ["hdmi", "hdmi"])
        let first = try #require(engine.id(of: Fixtures.loopbackToHdmi))
        let second = try #require(engine.id(of: Fixtures.usbToHdmi))
        #expect(controller.routeIDs == [Fixtures.loopbackToHdmi: first, Fixtures.usbToHdmi: second])
        #expect(engine.statsReads == [first, second])
        #expect(engine.outputStatsReads == ["hdmi"])
        #expect(harness.statsScheduler.interval == 1)
        #expect(harness.activity.isHeld)
        #expect(controller.stats(for: Fixtures.usbToHdmi).state == .priming)
    }

    @Test func addRouteCallCarriesTheStoredRoutePreferencesAndTheOutputBassSettings() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        controller.setInputMap(.contiguous(from: 2, channelCount: 6), for: Fixtures.loopbackToUsb)
        controller.setMode(.upmix, for: Fixtures.loopbackToUsb)
        controller.setDetectHold(30, for: Fixtures.loopbackToUsb)
        controller.setIntensity(0.8, for: Fixtures.loopbackToUsb)
        controller.setOutputMap(.contiguous(from: 2), for: "usb")
        controller.setSmallSpeakers(.mains, for: "usb")
        controller.setCrossover(100, for: "usb")

        await controller.enable(Fixtures.loopbackToUsb)

        #expect(engine.addCalls == [
            FakeEngine.Added(
                config: RouteConfig(
                    inputMap: InputChannelMap(channels: [2, 3, 4, 5, nil, nil, nil, nil])!,
                    outputMap: [2, 3, 4, 5, 6, 7],
                    intensity: 0.8,
                    smallSpeakers: .mains,
                    crossoverHz: 100,
                    lfeGainDb: 0,
                    safetyMs: 2,
                    mode: .upmix,
                    detectHoldSec: 30
                ),
                inputUID: "loopback",
                outputUID: "usb"
            ),
        ])
        #expect(engine.setterCalls.isEmpty)
    }

    @Test func sameDeviceAsInputAndOutputIsEnabled() async {
        harness.addRoutes(Fixtures.usbToUsb)

        await controller.enable(Fixtures.usbToUsb)

        #expect(engine.addCalls.map(\.inputUID) == ["usb"])
        #expect(engine.addCalls.map(\.outputUID) == ["usb"])
        #expect(engine.addCalls.first?.config.inputMap == InputChannelMap(left: 0, right: 1))
        #expect(controller.isEnabled(Fixtures.usbToUsb))
    }

    @Test func disableRemovesOnlyThatRouteAndTheLastOneReleasesPollAndActivity() async throws {
        harness.addRoutes(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi)
        await harness.enable(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi)
        let first = try #require(engine.id(of: Fixtures.loopbackToHdmi))
        let second = try #require(engine.id(of: Fixtures.usbToHdmi))

        await controller.setEnabled(false, for: Fixtures.loopbackToHdmi)

        #expect(engine.removeCalls == [first])
        #expect(controller.routeIDs == [Fixtures.usbToHdmi: second])
        #expect(controller.routeStats[Fixtures.loopbackToHdmi] == nil)
        #expect(harness.statsScheduler.isRunning)
        #expect(harness.activity.isHeld)

        controller.disable(Fixtures.usbToHdmi)

        #expect(engine.removeCalls == [first, second])
        #expect(controller.routeIDs.isEmpty)
        #expect(!harness.statsScheduler.isRunning)
        #expect(!harness.activity.isHeld)
    }

    @Test func enablingWithAnInputMapProblemShowsTheHintAndAddsNothing() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        controller.setInputMap(InputChannelMap(channels: [0, 1, 0, nil, nil, nil, nil, nil])!, for: Fixtures.loopbackToUsb)

        await controller.enable(Fixtures.loopbackToUsb)

        #expect(engine.addCalls.isEmpty)
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == .inputMap(.duplicate(.left, .center, channel: 0)))
        #expect(!controller.isEnabled(Fixtures.loopbackToUsb))
        #expect(!harness.activity.isHeld)

        controller.setInputMap(InputChannelMap(left: 0, right: 1), for: Fixtures.loopbackToUsb)
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == nil)
    }

    @Test func enablingWithAnOutputMapBeyondTheDeviceShowsTheHint() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        controller.setOutputMap(.contiguous(from: 2), for: "usb")
        let smaller = AudioDevice(id: 20, uid: "usb", name: "USB Interface", inputChannels: 2, outputChannels: 6, nominalRate: 48000)
        harness.catalog.devices = [Fixtures.loopback, smaller]

        await controller.enable(Fixtures.loopbackToUsb)

        #expect(engine.addCalls.isEmpty)
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == .outputMap(.outOfRange(.leftSurround, channel: 6, available: 6)))
    }

    @Test func anAbsentDeviceLetsTheRouteWaitWithTheDeviceHint() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        harness.catalog.devices = [Fixtures.loopback, Fixtures.hdmi]

        await controller.enable(Fixtures.loopbackToUsb)

        #expect(engine.addCalls.isEmpty)
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == .deviceUnavailable)
        #expect(controller.devices == [Fixtures.loopback, Fixtures.hdmi])
        #expect(controller.isEnabled(Fixtures.loopbackToUsb))
        #expect(!controller.isRunning(Fixtures.loopbackToUsb))
    }

    @Test func anEngineErrorOnAddShowsTheErrorAndLeavesTheRouteOnAndWaiting() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        engine.addError = .deviceStartFailed

        await controller.enable(Fixtures.loopbackToUsb)

        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == .engine(.deviceStartFailed))
        #expect(controller.isEnabled(Fixtures.loopbackToUsb))
        #expect(!controller.isRunning(Fixtures.loopbackToUsb))
        #expect(!harness.statsScheduler.isRunning)
    }

    @Test func deniedPermissionShowsTheHintWithoutRequestOrEngineCall() async {
        harness.permission.status = .denied
        harness.addRoutes(Fixtures.loopbackToUsb)

        await controller.enable(Fixtures.loopbackToUsb)

        #expect(harness.permission.requestCount == 0)
        #expect(engine.addCalls.isEmpty)
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == .microphoneDenied)
    }

    @Test(arguments: [true, false])
    func undeterminedPermissionIsRequestedOnTheFirstEnable(grants: Bool) async {
        harness.permission.status = .undetermined
        harness.permission.grantsRequest = grants
        harness.addRoutes(Fixtures.loopbackToUsb, Fixtures.usbToHdmi)

        await harness.enable(Fixtures.loopbackToUsb, Fixtures.usbToHdmi)

        #expect(harness.permission.requestCount == 1)
        #expect(engine.addCalls.count == (grants ? 2 : 0))
        #expect(controller.routeMessages[Fixtures.loopbackToUsb] == (grants ? nil : .microphoneDenied))
    }

    @Test func permissionTurningDeniedWhileRunningShowsTheHintAndKeepsTheRoute() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        await controller.enable(Fixtures.loopbackToUsb)

        harness.permission.status = .denied
        harness.tick(seconds: 1)

        #expect(controller.message == .microphoneDenied)
        #expect(controller.isEnabled(Fixtures.loopbackToUsb))
        #expect(engine.removeCalls.isEmpty)
    }

    @Test func shutdownRemovesEveryRouteAndStopsEveryPoll() async {
        harness.addRoutes(Fixtures.loopbackToHdmi, Fixtures.usbToUsb)
        await harness.enable(Fixtures.loopbackToHdmi, Fixtures.usbToUsb)
        controller.setMeterTarget(.route(Fixtures.usbToUsb))
        controller.setSoakLogging(true)

        controller.shutdown()

        #expect(engine.removeCalls.count == 2)
        #expect(engine.routes.isEmpty)
        #expect(controller.routeIDs.isEmpty)
        #expect(!harness.statsScheduler.isRunning)
        #expect(!harness.meterScheduler.isRunning)
        #expect(!harness.activity.isHeld)
        #expect(controller.soakLogURL == nil)
    }

    @Test func theEngineStateIsShownAndTheControllerNeverRestartsByItself() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        await controller.enable(Fixtures.loopbackToUsb)
        engine.setState(.waitingDevice, for: Fixtures.loopbackToUsb) {
            $0.lastInterruption = .deviceLost
            $0.lastError = .deviceStartFailed
        }

        harness.tick(seconds: 3)

        #expect(controller.stats(for: Fixtures.loopbackToUsb).state == .waitingDevice)
        #expect(controller.stats(for: Fixtures.loopbackToUsb).lastError == .deviceStartFailed)
        #expect(controller.isEnabled(Fixtures.loopbackToUsb))
        #expect(engine.addCalls.count == 1)
        #expect(engine.removeCalls.isEmpty)
    }

    @Test func settingsSurviveANewControllerAndResolveByUID() {
        harness.addRoutes(Fixtures.loopbackToUsb, Fixtures.usbToHdmi)
        controller.setMode(.passthrough, for: Fixtures.usbToHdmi)
        controller.setCrossover(120, for: "hdmi")

        let second = harness.makeController()

        #expect(second.routes.map(\.key) == [Fixtures.loopbackToUsb, Fixtures.usbToHdmi])
        #expect(second.routes.map(\.inputName) == ["Loopback 6ch", "USB Interface"])
        #expect(second.preferences(for: Fixtures.usbToHdmi).mode == .passthrough)
        #expect(second.outputPreferences(for: "hdmi").crossoverHz == 120)
        #expect(second.routeIDs.isEmpty)
    }
}

@MainActor
@Suite struct RoutesControllerEditTests {
    let harness = Harness()

    var controller: RoutesController { harness.controller }
    var engine: FakeEngine { harness.engine }

    @Test func settersAreRoutedByRouteIdAndOutputUID() async throws {
        harness.addRoutes(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi)
        await harness.enable(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi)
        let second = try #require(engine.id(of: Fixtures.usbToHdmi))

        controller.setMode(.passthrough, for: Fixtures.usbToHdmi)
        controller.setDetectHold(75, for: Fixtures.usbToHdmi)
        controller.setIntensity(-1, for: Fixtures.usbToHdmi)
        controller.setSmallSpeakers([.center, .lfe], for: "hdmi")
        controller.setCrossover(60, for: "hdmi")
        controller.setTestTone(.center, for: "hdmi")

        #expect(engine.setterCalls == [
            "mode \(second) passthrough", "hold \(second) 60.0", "intensity \(second) 0.0",
            "bass hdmi 12 80.0 0.0", "bass hdmi 12 60.0 0.0", "tone hdmi 2",
        ])
        #expect(engine.testTones == ["hdmi": .center])
        #expect(controller.testTones == ["hdmi": .center])
        #expect(controller.preferences(for: Fixtures.usbToHdmi) == RoutePreferences(mode: .passthrough, detectHold: 60, intensity: 0))
        #expect(controller.routeMessages.isEmpty)
        #expect(controller.message == nil)
    }

    @Test func settersOnADisabledRouteOnlyPersist() {
        harness.addRoutes(Fixtures.loopbackToUsb)

        controller.setMode(.upmix, for: Fixtures.loopbackToUsb)
        controller.setSmallSpeakers(.surrounds, for: "usb")
        controller.setTestTone(.left, for: "usb")

        #expect(engine.setterCalls.isEmpty)
        #expect(controller.testTones.isEmpty)
        let stored = UserDefaultsSettingsStore(defaults: harness.environment.defaults).load()
        #expect(stored.preferences(for: Fixtures.loopbackToUsb).mode == .upmix)
        #expect(stored.outputPreferences(for: "usb").smallSpeakers == .surrounds)
    }

    @Test func deviceEditIsRefusedWhileTheRouteIsOn() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        await controller.enable(Fixtures.loopbackToUsb)

        let refused = controller.changeDevices(of: Fixtures.loopbackToUsb, inputUID: "loopback", outputUID: "hdmi")
        let mapRefused = controller.setInputMap(InputChannelMap(left: 2, right: 3), for: Fixtures.loopbackToUsb)

        #expect(refused == nil)
        #expect(!mapRefused)
        #expect(controller.routes.map(\.key) == [Fixtures.loopbackToUsb])
        #expect(controller.preferences(for: Fixtures.loopbackToUsb).inputMap == nil)

        controller.disable(Fixtures.loopbackToUsb)
        #expect(controller.changeDevices(of: Fixtures.loopbackToUsb, inputUID: "loopback", outputUID: "hdmi") == Fixtures.loopbackToHdmi)
        #expect(controller.routes.map(\.key) == [Fixtures.loopbackToHdmi])
        #expect(controller.routes.map(\.outputName) == ["HDMI"])
    }

    @Test func outputMapEditIsRefusedWhileAnyRouteOnThatOutputIsOn() async {
        harness.addRoutes(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi, Fixtures.loopbackToUsb)
        await controller.enable(Fixtures.usbToHdmi)

        #expect(!controller.setOutputMap(.contiguous(from: 2), for: "hdmi"))
        #expect(controller.setOutputMap(.contiguous(from: 1), for: "usb"))
        #expect(controller.outputPreferences(for: "hdmi").outputMap == .identity)
        #expect(controller.outputPreferences(for: "usb").outputMap == .contiguous(from: 1))

        controller.disable(Fixtures.usbToHdmi)
        #expect(controller.setOutputMap(.contiguous(from: 2), for: "hdmi"))
    }

    @Test func addingADuplicateOrANinthRouteShowsASettingsMessage() {
        harness.addRoutes(Fixtures.loopbackToUsb)

        #expect(controller.addRoute(inputUID: "loopback", outputUID: "usb") == nil)
        #expect(controller.message == .settings(.duplicateRoute(Fixtures.loopbackToUsb)))

        for index in 1..<8 {
            #expect(controller.addRoute(inputUID: "in\(index)", outputUID: "usb") != nil)
        }
        #expect(controller.message == nil)
        #expect(controller.addRoute(inputUID: "in8", outputUID: "usb") == nil)
        #expect(controller.message == .settings(.tooManyRoutes(outputUID: "usb")))
    }

    @Test func removingAnEnabledRouteDisablesItFirstAndKeepsItsPreferences() async throws {
        harness.addRoutes(Fixtures.loopbackToUsb)
        controller.setMode(.upmix, for: Fixtures.loopbackToUsb)
        await controller.enable(Fixtures.loopbackToUsb)
        let id = try #require(engine.id(of: Fixtures.loopbackToUsb))

        controller.removeRoute(Fixtures.loopbackToUsb)

        #expect(engine.removeCalls == [id])
        #expect(controller.routes.isEmpty)
        #expect(controller.routeIDs.isEmpty)
        harness.addRoutes(Fixtures.loopbackToUsb)
        #expect(controller.preferences(for: Fixtures.loopbackToUsb).mode == .upmix)
    }

    @Test func theTestToneEndsWithTheLastRouteOnItsOutput() async {
        harness.addRoutes(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi)
        await harness.enable(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi)
        controller.setTestTone(.lfe, for: "hdmi")

        controller.disable(Fixtures.loopbackToHdmi)
        #expect(controller.testTones == ["hdmi": .lfe])

        controller.disable(Fixtures.usbToHdmi)
        #expect(controller.testTones.isEmpty)
        #expect(controller.outputStats["hdmi"] == nil)
    }

    @Test func catalogChangesUpdateDeviceNamesAndPersistThem() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        let renamed = AudioDevice(id: 77, uid: "usb", name: "Studio Interface", inputChannels: 2, outputChannels: 8, nominalRate: 48000)
        harness.catalog.publish([Fixtures.loopback, renamed])

        await controller.observeCatalogChanges()
        harness.catalog.publish([Fixtures.loopback])
        await controller.observeCatalogChanges()

        #expect(controller.routes == [RouteDefinition(key: Fixtures.loopbackToUsb, inputName: "Loopback 6ch", outputName: "Studio Interface")])
        #expect(controller.displayName(uid: "usb") == "Studio Interface")
        #expect(controller.displayName(uid: "gone") == "gone")
        #expect(UserDefaultsSettingsStore(defaults: harness.environment.defaults).load().routes.first?.outputName == "Studio Interface")
    }
}

@MainActor
@Suite struct RoutesControllerMeterTests {
    let harness = Harness()

    var controller: RoutesController { harness.controller }
    var engine: FakeEngine { harness.engine }

    @Test func metersPollOnlyTheTargetEveryFiftyMilliseconds() async throws {
        harness.addRoutes(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi)
        await harness.enable(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi)
        let first = try #require(engine.id(of: Fixtures.loopbackToHdmi))
        let second = try #require(engine.id(of: Fixtures.usbToHdmi))
        engine.meters[first] = RouteMeters(inputPeak: [0.5, 0, 0, 0, 0, 0, 0, 0])
        engine.meters[second] = RouteMeters(inputPeak: [0.1, 0, 0, 0, 0, 0, 0, 0], outputPeak: [0, 0, 1, 0, 0, 0])

        controller.setMeterTarget(.route(Fixtures.usbToHdmi))
        harness.meterScheduler.fire()

        #expect(harness.meterScheduler.interval == 0.05)
        #expect(abs(controller.inputMeters[0].peakDb - -20) < 0.001)
        #expect(controller.routeOutputMeters[2].peakDb == 0)
        #expect(controller.outputMeters == Array(repeating: .silent, count: 6))

        controller.setMeterTarget(nil)
        #expect(!harness.meterScheduler.isRunning)
        #expect(controller.inputMeters == Array(repeating: .silent, count: 8))
    }

    @Test func outputMetersHoldThePeakForOnePointFiveSeconds() async {
        harness.addRoutes(Fixtures.loopbackToHdmi)
        await controller.enable(Fixtures.loopbackToHdmi)
        controller.setMeterTarget(.output("hdmi"))
        engine.outputMetersByUID["hdmi"] = OutputMeters(peak: [0.5, 0, 0, 0, 0, 0], rms: [0.25, 0, 0, 0, 0, 0])
        harness.meterScheduler.fire()
        engine.outputMetersByUID["hdmi"] = OutputMeters(peak: [0.1, 0, 0, 0, 0, 0], rms: [0.05, 0, 0, 0, 0, 0])

        harness.clock.advance(1.4)
        harness.meterScheduler.fire()
        let held = controller.outputMeters[0]
        harness.clock.advance(0.1)
        harness.meterScheduler.fire()
        let decayed = controller.outputMeters[0]

        #expect(abs(held.holdDb - -6.0206) < 0.001)
        #expect(abs(held.peakDb - -20) < 0.001)
        #expect(abs(held.rmsDb - -26.0206) < 0.001)
        #expect(abs(decayed.holdDb - -20) < 0.001)
    }

    @Test func aTargetThatIsNotEnabledReadsSilence() {
        harness.addRoutes(Fixtures.loopbackToHdmi)
        controller.setMeterTarget(.output("hdmi"))

        harness.meterScheduler.fire()

        #expect(harness.meterScheduler.isRunning)
        #expect(controller.outputMeters == Array(repeating: .silent, count: 6))
    }
}
