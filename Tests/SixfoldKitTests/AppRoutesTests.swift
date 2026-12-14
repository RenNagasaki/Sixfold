import Foundation
import Observation
@testable import SixfoldKit
import Testing

/// Yields until the condition holds; no wall-clock time is involved, only the bound on yields.
@MainActor
private func waitUntil(_ condition: @MainActor () async -> Bool) async -> Bool {
    for _ in 0..<100_000 {
        if await condition() {
            return true
        }
        await Task.yield()
    }
    return false
}

private let spotify = AppFixtures.spotifyToUsb
private let spotifyAggregate = AppFixtures.spotifyAggregate

extension Harness {
    /// Engine and tap system calls in order, without the tap manager's device reads.
    func tapCalls() -> [String] {
        let prefixes = [
            "addRoute", "removeRoute", "setInputMap", "createTap ", "createTapAggregate", "destroyTap ",
            "destroyTapAggregate", "updateTap", "probeCapture",
        ]
        return log.entries.filter { entry in prefixes.contains { entry.hasPrefix($0) } }
    }

    /// Adds an app route and waits until the tap manager has evaluated it.
    @discardableResult
    func addApp(_ bundleID: String = AppFixtures.spotifyID, name: String = "Spotify", output: String = "usb") async -> RouteKey {
        let key = controller.addAppRoute(bundleID: bundleID, name: name, outputUID: output)!
        await tapManager.refresh()
        return key
    }

    func enableAndWait(_ key: RouteKey) async {
        await controller.enable(key)
        await controller.awaitTapOperations(for: key)
    }

    /// A new app list as the catalog observers of manager and controller see it.
    func publish(_ apps: [AudioApp]) async {
        appCatalog.publish(apps)
        controller.appsChanged(apps)
        await tapManager.refresh()
    }

    func poll(after seconds: TimeInterval, _ key: RouteKey = spotify, state: RouteState = .running, callbacks: UInt64, signal: UInt64 = 0) {
        clock.advance(seconds)
        engine.setState(state, for: key) {
            $0.inputCallbacks = callbacks
            $0.inputSignalCycles = signal
        }
        controller.pollStats()
    }

    func count(_ prefix: String) -> Int {
        log.entries(withPrefix: prefix).count
    }
}

@MainActor
@Suite struct AppRouteSettingsTests {
    @Test func appKeyCarriesTheBundleIDAndDeviceKeysHaveNone() {
        #expect(AppFixtures.spotifyToUsb == RouteKey(inputUID: "sixfold.app:com.spotify.client", outputUID: "usb"))
        #expect(AppFixtures.spotifyToUsb.appBundleID == "com.spotify.client")
        #expect(Fixtures.loopbackToUsb.appBundleID == nil)
        #expect(RouteKey(inputUID: "sixfold.app:", outputUID: "usb").appBundleID == nil)
    }

    @Test func appRouteAndItsMuteChoiceSurviveAJsonRoundTrip() throws {
        let environment = TestEnvironment()
        let store = UserDefaultsSettingsStore(defaults: environment.defaults)
        var settings = SixfoldSettings()
        try settings.addRoute(RouteDefinition(key: spotify, inputName: "Spotify", outputName: "USB Interface"))
        settings.routePreferences[spotify] = RoutePreferences(mode: .upmix, detectHold: 20, intensity: 0.5, appOutput: .keepPlaying)

        store.save(settings)
        let json = String(data: try #require(environment.defaults.data(forKey: UserDefaultsSettingsStore.key)), encoding: .utf8) ?? ""

        #expect(UserDefaultsSettingsStore(defaults: environment.defaults).load() == settings)
        #expect(json.contains("\"appOutput\":\"keepPlaying\""))
        #expect(json.contains("\"inputUID\":\"sixfold.app:com.spotify.client\""))
    }

    @Test func storedJsonWithoutTheMuteChoiceLoadsWithMuteWhileRouted() throws {
        let environment = TestEnvironment()
        let json = """
            {"outputPreferences":{},"routePreferences":[{"key":{"inputUID":"loopback","outputUID":"usb"},\
            "preferences":{"detectHold":30,"intensity":0.8,"mode":1}}],"routes":[{"key":{"inputUID":"loopback","outputUID":"usb"}}]}
            """
        environment.defaults.set(Data(json.utf8), forKey: UserDefaultsSettingsStore.key)

        let settings = UserDefaultsSettingsStore(defaults: environment.defaults).load()

        #expect(settings.routes.map(\.key) == [Fixtures.loopbackToUsb])
        #expect(settings.preferences(for: Fixtures.loopbackToUsb) == RoutePreferences(mode: .upmix, detectHold: 30, intensity: 0.8))
        #expect(settings.preferences(for: Fixtures.loopbackToUsb).appOutput == .muteWhileRouted)
    }

    @Test func switchingADeviceRouteToAnAppDropsTheInputMapAndKeepsTheRest() {
        let harness = Harness(apps: [AppFixtures.spotify()])
        harness.addRoutes(Fixtures.loopbackToUsb)
        harness.controller.setInputMap(.contiguous(from: 2, channelCount: 6), for: Fixtures.loopbackToUsb)
        harness.controller.setIntensity(0.7, for: Fixtures.loopbackToUsb)

        let newKey = harness.controller.changeSource(of: Fixtures.loopbackToUsb, to: .app(bundleID: AppFixtures.spotifyID, name: "Spotify"))

        #expect(newKey == spotify)
        #expect(harness.controller.routes.map(\.key) == [spotify])
        #expect(harness.controller.routes.first?.inputName == "Spotify")
        #expect(harness.controller.preferences(for: spotify).inputMap == nil)
        #expect(harness.controller.preferences(for: spotify).intensity == 0.7)
        #expect(harness.log.entries(withPrefix: "manager.register") == ["manager.register \(spotify) mute=muteWhileRouted"])
    }

    @Test func addAppRouteStoresTheNameWhichOutlivesTheAppAndFallsBackToTheBundleID() async {
        let harness = Harness()
        let key = await harness.addApp()

        #expect(harness.controller.routes.first == RouteDefinition(key: key, inputName: "Spotify", outputName: "USB Interface"))
        #expect(harness.makeMenu().rows.first?.label == "Spotify -> USB Interface")
        #expect(harness.controller.displayName(uid: "sixfold.app:com.example.player") == "com.example.player")
    }

    @Test func storedAppRoutesAreRegisteredAtLaunch() async {
        let harness = Harness()
        await harness.addApp()
        harness.log.clear()

        _ = harness.makeController()

        #expect(harness.log.entries(withPrefix: "manager.register") == ["manager.register \(spotify) mute=muteWhileRouted"])
    }

    @Test func ownTapAggregatesAreDroppedFromTheDeviceList() {
        let uids: [String?] = ["usb", "sixfold.apptap:com.spotify.client|usb", "sixfold.apptap:probe", nil, "loopback"]

        #expect(DeviceListFilter.excludingOwnAggregates(uids) { $0 } == ["usb", "loopback"])
    }
}

@MainActor
@Suite struct AppRouteEnableTests {
    let harness = Harness(apps: [AppFixtures.spotify()])
    var controller: RoutesController { harness.controller }

    @Test func enableAddsTheEngineRouteOnTheTapAggregateFirstThenBuildsWithoutAskingForTheMicrophone() async {
        harness.permission.status = .undetermined
        await harness.addApp()
        harness.log.clear()

        await controller.enable(spotify)
        let enabledAtOnce = controller.isEnabled(spotify)
        await controller.awaitTapOperations(for: spotify)

        #expect(enabledAtOnce)
        #expect(harness.permission.requestCount == 0)
        #expect(harness.tapCalls() == [
            "addRoute input=\(spotifyAggregate) output=usb",
            "probeCapture",
            "createTap processes=[21, 22] device=builtin stream=0 mute=muteWhileRouted",
            "createTapAggregate uid=\(spotifyAggregate) name=Sixfold tap Spotify tap=1000",
        ])
        #expect(harness.engine.addCalls.first?.config.inputMap == AppFixtures.stereoMap)
        #expect(controller.tapInfo(for: spotify)?.deviceUID == "builtin")
    }

    @Test func appOnASurroundDeviceGivesTheEngineTheSurroundMapAndSixInputMeterRows() async {
        await harness.publish([AppFixtures.spotify(playingOn: ["usb"])])
        await harness.addApp()
        await harness.enableAndWait(spotify)
        let window = harness.makeWindow()
        window.select(.route(spotify))
        window.setVisible(true)

        #expect(harness.engine.addCalls.first?.config.inputMap == AppFixtures.surroundMap)
        #expect(harness.engine.inputMapCalls.isEmpty)
        #expect(window.routeMeterRows.filter(\.isInput).map(\.id) == ["in.0", "in.1", "in.2", "in.3", "in.4", "in.5"])
        #expect(window.tappedDeviceSummary == "USB Interface: 6 channels")
        #expect(window.showsInputMapEditor == false)
        #expect(window.isAppRoute)
    }

    @Test func enablingWhileTheAppIsAbsentWaitsForItAndBuildsWhenItAppears() async {
        await harness.publish([])
        await harness.addApp()
        harness.log.clear()

        await harness.enableAndWait(spotify)

        #expect(harness.tapCalls() == ["addRoute input=\(spotifyAggregate) output=usb"])
        #expect(harness.makeMenu().rows.first?.status == "Waiting for Spotify")

        await harness.publish([AppFixtures.spotify()])
        controller.handle(.appAppeared(spotify))
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.count("createTapAggregate") == 1)
        #expect(controller.tapInfo(for: spotify)?.processObjectIDs == [21, 22])
    }

    @Test func needsRebuildTearsDownSetsTheNewMapAndBuildsInThatOrder() async {
        await harness.addApp()
        await harness.enableAndWait(spotify)
        harness.log.clear()

        await harness.publish([AppFixtures.spotify(playingOn: ["usb"])])
        controller.handle(.needsRebuild(spotify))
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.tapCalls() == [
            "destroyTapAggregate uid=\(spotifyAggregate)",
            "destroyTap tap=1000",
            "setInputMap id=1 map=[0, 1, 2, 3, 4, 5, -, -]",
            "createTap processes=[21, 22] device=usb stream=0 mute=muteWhileRouted",
            "createTapAggregate uid=\(spotifyAggregate) name=Sixfold tap Spotify tap=1001",
        ])
    }

    @Test func appGoneTearsDownAndTheRouteWaitsForTheApp() async {
        await harness.addApp()
        await harness.enableAndWait(spotify)
        harness.log.clear()

        await harness.publish([])
        controller.handle(.appGone(spotify))
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.tapCalls() == ["destroyTapAggregate uid=\(spotifyAggregate)", "destroyTap tap=1000"])
        #expect(controller.isEnabled(spotify))
        #expect(harness.makeMenu().rows.first?.status == "Waiting for Spotify")
    }

    @Test func appQuittingBetweenCatalogAndBuildWaitsForItWithoutATapFailure() async {
        await harness.addApp()
        harness.appCatalog.publish([])

        await harness.enableAndWait(spotify)

        #expect(controller.routeMessages[spotify] == nil)
        #expect(harness.count("createTap ") == 0)
        #expect(harness.makeMenu().rows.first?.status == "Waiting for Spotify")
        #expect(harness.makeMenu().rows.first?.messageText == nil)
    }

    @Test func processGoneAtTapCreationWhileTheCatalogStillListsTheAppWaitsForItUntilABuildSucceeds() async {
        await harness.addApp()
        await harness.tapSystem.failNextBuild(with: .processGone)

        await harness.enableAndWait(spotify)
        harness.poll(after: 1, state: .waitingDevice, callbacks: 0)

        #expect(controller.routeMessages[spotify] == nil)
        #expect(harness.makeMenu().rows.first?.status == "Waiting for Spotify")

        controller.retryTick()
        await controller.awaitTapOperations(for: spotify)
        harness.poll(after: 1, state: .waitingDevice, callbacks: 0)

        #expect(controller.tapInfo(for: spotify)?.deviceUID == "builtin")
        #expect(harness.makeMenu().rows.first?.status == "Waiting for device")
    }

    @Test func absentOutputWithThePresentAppShowsWaitingForDevice() async {
        await harness.addApp()
        await harness.enableAndWait(spotify)

        harness.poll(after: 1, state: .waitingDevice, callbacks: 0)

        #expect(harness.makeMenu().rows.first?.status == "Waiting for device")
    }

    @Test func disableRemovesTheEngineRouteBeforeTheTeardown() async {
        await harness.addApp()
        await harness.enableAndWait(spotify)
        harness.log.clear()

        controller.disable(spotify)
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.tapCalls() == ["removeRoute id=1", "destroyTapAggregate uid=\(spotifyAggregate)", "destroyTap tap=1000"])
    }

    @Test func shutdownRemovesEveryEngineRouteAtOnceWithoutWaitingForAPendingProbe() async {
        harness.addRoutes(Fixtures.loopbackToHdmi)
        await harness.addApp()
        await harness.tapSystem.holdProbes()
        await controller.enable(spotify)
        await controller.enable(Fixtures.loopbackToHdmi)
        #expect(await waitUntil { await harness.tapSystem.pendingProbes == 1 })
        harness.log.clear()

        controller.shutdown()

        #expect(Set(harness.log.entries(withPrefix: "removeRoute")) == ["removeRoute id=1", "removeRoute id=2"])
        #expect(harness.engine.routes.isEmpty)
        #expect(await harness.tapSystem.pendingProbes == 1)

        await harness.tapSystem.releaseProbe(result: .success(.zero))
        await controller.awaitTapOperations(for: spotify)

        #expect(await harness.tapSystem.aggregates.isEmpty)
        #expect(await harness.tapSystem.taps.isEmpty)
    }

    @Test func microphoneDeniedIsNotShownWhileOnlyAppRoutesAreEnabled() async {
        harness.permission.status = .denied
        await harness.addApp()
        await harness.enableAndWait(spotify)

        harness.poll(after: 1, callbacks: 10)

        #expect(controller.isEnabled(spotify))
        #expect(controller.message == nil)
    }

    @Test func appRoutesBelowMacOS144WaitWithTheNoteAndNeverReachTheEngine() async {
        harness.appRoutesSupported = false
        await harness.addApp()
        let window = harness.makeWindow()

        await controller.enable(spotify)

        #expect(controller.isEnabled(spotify))
        #expect(controller.isRunning(spotify) == false)
        #expect(harness.count("addRoute") == 0)
        #expect(controller.routeMessages[spotify] == .appRoutesUnavailable)
        #expect(harness.makeMenu().rows.first?.status == "Waiting")
        #expect(harness.makeMenu().rows.first?.messageText == "App sources need macOS 14.4 or later.")
        #expect(window.canChooseAppSource == false)
        #expect(window.appSourceNote == "App sources need macOS 14.4 or later.")
    }
}

@MainActor
@Suite struct AppRouteMuteTests {
    let harness = Harness(apps: [AppFixtures.spotify()])
    var controller: RoutesController { harness.controller }

    @Test func toggleOnAnEnabledRouteUpdatesTheTapInPlaceAndPersists() async {
        await harness.addApp()
        await harness.enableAndWait(spotify)
        harness.log.clear()

        controller.setAppOutput(.keepPlaying, for: spotify)
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.tapCalls() == ["updateTap tap=1000 processes=[21, 22] mute=keepPlaying"])
        #expect(harness.makeController().preferences(for: spotify).appOutput == .keepPlaying)
    }

    @Test func toggleOnADisabledRouteOnlyPersistsAndUpdatesTheRegistration() async {
        await harness.addApp()
        harness.log.clear()

        controller.setAppOutput(.keepPlaying, for: spotify)
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.tapCalls().isEmpty)
        #expect(harness.log.entries(withPrefix: "manager.") == ["manager.register \(spotify) mute=keepPlaying"])
        #expect(harness.makeController().preferences(for: spotify).appOutput == .keepPlaying)
    }

    @Test func toggleWhileARebuildIsPendingReachesTheNewBuild() async {
        await harness.addApp()
        await harness.enableAndWait(spotify)
        await harness.tapSystem.hold(.destroyTapAggregate)

        controller.handle(.needsRebuild(spotify))
        #expect(await waitUntil { await harness.tapSystem.pendingCount(.destroyTapAggregate) == 1 })
        controller.setAppOutput(.keepPlaying, for: spotify)
        await harness.tapSystem.release(.destroyTapAggregate)
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.log.entries(withPrefix: "createTap ") == [
            "createTap processes=[21, 22] device=builtin stream=0 mute=muteWhileRouted",
            "createTap processes=[21, 22] device=builtin stream=0 mute=keepPlaying",
        ])
        #expect(harness.count("updateTap") == 0)
    }

    @Test func doublePlaybackWarnsOnlyForKeepPlayingOnTheTappedOutput() async {
        await harness.publish([AppFixtures.spotify(playingOn: ["usb"])])
        await harness.addApp()
        await harness.addApp(output: "hdmi")
        let menu = harness.makeMenu()
        let warning = "Spotify keeps playing on this output device, so you hear it twice: directly and through this route."

        #expect(menu.rows.map(\.warningText) == [nil, nil])

        controller.setAppOutput(.keepPlaying, for: spotify)
        controller.setAppOutput(.keepPlaying, for: AppFixtures.spotifyToHdmi)

        #expect(menu.rows.map(\.warningText) == [warning, nil])

        await harness.enableAndWait(spotify)
        let window = harness.makeWindow()
        window.select(.route(spotify))

        #expect(controller.tapInfo(for: spotify)?.deviceUID == "usb")
        #expect(window.routeDoublePlaybackWarning == warning)
    }

    @Test func addRouteDraftWarnsAboutDoublePlaybackForKeepPlaying() async {
        await harness.publish([AppFixtures.spotify(playingOn: ["usb"])])
        let window = harness.makeWindow()
        window.newRouteSourceKind = .app
        window.selectApp(bundleID: AppFixtures.spotifyID)
        window.newRouteOutputUID = "usb"

        #expect(window.addRouteWarningText == nil)

        window.newRouteAppOutput = .keepPlaying

        #expect(window.addRouteWarningText == "Spotify keeps playing on this output device, so you hear it twice: directly and through this route.")
        #expect(window.addRoute())
        #expect(controller.routes.map(\.key) == [spotify])
        #expect(controller.preferences(for: spotify).appOutput == .keepPlaying)
        #expect(window.selectedRouteKey == spotify)
        #expect(window.newRouteApp == nil)
    }

    @Test func keepPlayingRouteNotesWhenAnotherEnabledRouteMutesTheSameApp() async {
        await harness.addApp()
        await harness.addApp(output: "hdmi")
        controller.setAppOutput(.keepPlaying, for: AppFixtures.spotifyToHdmi)
        let menu = harness.makeMenu()

        #expect(menu.rows.map(\.noteText) == [nil, nil])

        await harness.enableAndWait(spotify)

        #expect(menu.rows.map(\.noteText) == [nil, "Spotify is muted by another route that captures it."])

        controller.disable(spotify)

        #expect(menu.rows.map(\.noteText) == [nil, nil])
    }
}

@MainActor
@Suite struct AppRouteRetryTests {
    let harness = Harness(apps: [AppFixtures.spotify()])
    var controller: RoutesController { harness.controller }

    @Test func failedBuildShowsTapFailedIsRetriedOnTheTickAndOnACatalogChangeAndClearsAfterSuccess() async {
        controller.start()
        #expect(await waitUntil { controller.captureProbe == .done })
        await harness.addApp()
        await harness.tapSystem.failNextBuild(with: .failed(-50))

        await harness.enableAndWait(spotify)

        #expect(controller.routeMessages[spotify] == .tapFailed(.failed(-50)))
        #expect(harness.makeMenu().rows.first?.messageText == "The app's audio could not be captured (error -50). Sixfold tries again.")
        #expect(harness.retryScheduler.interval == 2)

        await harness.tapSystem.failNextBuild(with: .failed(-66))
        harness.retryScheduler.fire()
        await controller.awaitTapOperations(for: spotify)

        #expect(controller.routeMessages[spotify] == .tapFailed(.failed(-66)))

        controller.appsChanged(harness.appCatalog.apps)
        await controller.awaitTapOperations(for: spotify)

        #expect(controller.routeMessages[spotify] == nil)
        #expect(harness.count("createTap ") == 3)
        #expect(harness.count("createTapAggregate") == 1)
    }

    @Test func aCoreaudiodRestartRebuildsTheTapOfAnEnabledAppRoute() async {
        controller.start()
        #expect(await waitUntil { controller.captureProbe == .done })
        await harness.addApp()
        await harness.enableAndWait(spotify)
        #expect(await waitUntil { await harness.tapSystem.restartSubscribers == 1 })
        #expect(await harness.tapSystem.aggregates[spotifyAggregate]?.id == 2000)

        await harness.tapSystem.emitServiceRestart()
        #expect(await waitUntil { await harness.tapSystem.aggregates[spotifyAggregate]?.id == 2001 })
        await controller.awaitTapOperations(for: spotify)

        #expect(await harness.tapSystem.destroyedAggregateIDs.isEmpty)
        #expect(controller.tapInfo(for: spotify)?.processObjectIDs == [21, 22])
        #expect(controller.routeMessages[spotify] == nil)
        #expect(controller.isEnabled(spotify))
    }

    @Test func aBuildOvertakenByARestartShowsNoMessageAndTheRetryBuildsAgain() async {
        controller.start()
        #expect(await waitUntil { controller.captureProbe == .done })
        await harness.addApp()
        #expect(await waitUntil { await harness.tapSystem.restartSubscribers == 1 })
        await harness.tapSystem.hold(.createTapAggregate)
        await controller.enable(spotify)
        #expect(await waitUntil { await harness.tapSystem.pendingCount(.createTapAggregate) == 1 })
        let observersBefore = harness.count("deviceChanges")

        await harness.tapSystem.emitServiceRestart()
        #expect(await waitUntil { harness.count("deviceChanges") > observersBefore })
        await harness.tapSystem.release(.createTapAggregate)
        await controller.awaitTapOperations(for: spotify)

        #expect(controller.routeMessages[spotify] == nil)
        #expect(controller.tapInfo(for: spotify) == nil)

        harness.retryScheduler.fire()
        await controller.awaitTapOperations(for: spotify)

        #expect(controller.tapInfo(for: spotify)?.processObjectIDs == [21, 22])
        #expect(await harness.tapSystem.destroyedAggregateIDs == [2000])
        #expect(controller.routeMessages[spotify] == nil)
    }

    /// The held build fails, so any retry queued behind it would show up as a second build attempt.
    @Test func retriesWaitForAHeldBuildSoOnlyOneBuildRuns() async {
        await harness.addApp()
        await harness.tapSystem.hold(.createTap)
        await harness.tapSystem.failNextBuild(with: .failed(-50))
        await controller.enable(spotify)
        #expect(await waitUntil { await harness.tapSystem.pendingCount(.createTap) == 1 })

        controller.retryTick()
        controller.retryTick()
        controller.retryTick()
        controller.appsChanged(harness.appCatalog.apps)
        await harness.tapSystem.release(.createTap)
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.count("createTap ") == 1)
        #expect(controller.routeMessages[spotify] == .tapFailed(.failed(-50)))

        controller.retryTick()
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.count("createTap ") == 2)
        #expect(harness.count("createTapAggregate") == 1)
    }

    @Test func absentAppGetsNoRetryBuild() async {
        await harness.publish([])
        await harness.addApp()
        await harness.enableAndWait(spotify)

        controller.retryTick()
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.count("createTap ") == 0)
    }

    @Test func failedProcessUpdateShowsTapFailedTearsDownAndTheTickBuildsAgain() async {
        await harness.addApp()
        await harness.enableAndWait(spotify)
        await harness.tapSystem.failNextUpdate(with: .failed(-50))
        harness.log.clear()

        await harness.publish([AppFixtures.spotify(processes: [21, 22, 23])])
        controller.handle(.processesChanged(spotify))
        await controller.awaitTapOperations(for: spotify)

        #expect(controller.routeMessages[spotify] == .tapFailed(.failed(-50)))
        #expect(controller.tapInfo(for: spotify) == nil)
        #expect(harness.tapCalls() == [
            "updateTap tap=1000 processes=[21, 22, 23] mute=muteWhileRouted",
            "destroyTapAggregate uid=\(spotifyAggregate)",
            "destroyTap tap=1000",
        ])

        controller.retryTick()
        await controller.awaitTapOperations(for: spotify)

        #expect(controller.routeMessages[spotify] == nil)
        #expect(controller.tapInfo(for: spotify)?.processObjectIDs == [21, 22, 23])
        #expect(harness.tapCalls().suffix(2) == [
            "createTap processes=[21, 22, 23] device=builtin stream=0 mute=muteWhileRouted",
            "createTapAggregate uid=\(spotifyAggregate) name=Sixfold tap Spotify tap=1001",
        ])
    }

    @Test func processUpdateFailingWithProcessGoneTearsDownWithoutATapFailure() async {
        await harness.addApp()
        await harness.enableAndWait(spotify)
        await harness.tapSystem.failNextUpdate(with: .processGone)

        await harness.publish([AppFixtures.spotify(processes: [21])])
        controller.handle(.processesChanged(spotify))
        await controller.awaitTapOperations(for: spotify)

        #expect(controller.routeMessages[spotify] == nil)
        #expect(controller.tapInfo(for: spotify) == nil)
        #expect(harness.count("destroyTap ") == 1)
    }
}

@MainActor
@Suite struct AppRouteChainTests {
    let harness = Harness(apps: [AppFixtures.spotify(), AppFixtures.safari()])
    var controller: RoutesController { harness.controller }

    @Test func rebuildsOfOneRouteRunInTurnWhileAnotherRouteIsNotDelayed() async {
        await harness.addApp()
        await harness.addApp(AppFixtures.safariID, name: "Safari", output: "hdmi")
        await harness.enableAndWait(spotify)
        await harness.enableAndWait(AppFixtures.safariToHdmi)
        harness.log.clear()
        await harness.tapSystem.hold(.createTap)

        controller.handle(.needsRebuild(spotify))
        controller.handle(.needsRebuild(spotify))
        #expect(await waitUntil { await harness.tapSystem.pendingCount(.createTap) == 1 })
        await harness.publish([AppFixtures.spotify(), AppFixtures.safari(processes: [31, 32, 33])])
        controller.handle(.processesChanged(AppFixtures.safariToHdmi))
        await controller.awaitTapOperations(for: AppFixtures.safariToHdmi)

        #expect(harness.log.entries(withPrefix: "updateTap") == ["updateTap tap=1001 processes=[31, 32, 33] mute=muteWhileRouted"])
        #expect(await harness.tapSystem.pendingCount(.createTap) == 1)

        await harness.tapSystem.release(.createTap)
        await controller.awaitTapOperations(for: spotify)
        let spotifyTapCalls = harness.tapCalls().filter { !$0.hasPrefix("updateTap") }

        #expect(spotifyTapCalls == [
            "destroyTapAggregate uid=\(spotifyAggregate)",
            "destroyTap tap=1000",
            "createTap processes=[21, 22] device=builtin stream=0 mute=muteWhileRouted",
            "createTapAggregate uid=\(spotifyAggregate) name=Sixfold tap Spotify tap=1002",
            "destroyTapAggregate uid=\(spotifyAggregate)",
            "destroyTap tap=1002",
            "createTap processes=[21, 22] device=builtin stream=0 mute=muteWhileRouted",
            "createTapAggregate uid=\(spotifyAggregate) name=Sixfold tap Spotify tap=1003",
        ])
    }

    @Test func disableDuringARebuildTeardownStopsBeforeTheMapAndTheBuild() async throws {
        await harness.addApp()
        await harness.enableAndWait(spotify)
        await harness.publish([AppFixtures.spotify(playingOn: ["usb"]), AppFixtures.safari()])
        await harness.tapSystem.hold(.destroyTapAggregate)

        controller.handle(.needsRebuild(spotify))
        #expect(await waitUntil { await harness.tapSystem.pendingCount(.destroyTapAggregate) == 1 })
        controller.disable(spotify)
        await harness.tapSystem.release(.destroyTapAggregate)
        await controller.awaitTapOperations(for: spotify)
        let entries = harness.tapCalls()
        let removed = try #require(entries.firstIndex(of: "removeRoute id=1"))

        #expect(entries[removed...].allSatisfy { !$0.hasPrefix("setInputMap") && !$0.hasPrefix("createTap") })
        #expect(harness.engine.inputMapCalls.isEmpty)
        #expect(await harness.tapSystem.aggregates.isEmpty)
        #expect(await harness.tapSystem.taps.isEmpty)
    }

    @Test func sourceChangeWithAPendingTeardownUnregistersAfterIt() async throws {
        await harness.addApp()
        await harness.enableAndWait(spotify)
        await harness.tapSystem.hold(.destroyTapAggregate)

        controller.disable(spotify)
        #expect(await waitUntil { await harness.tapSystem.pendingCount(.destroyTapAggregate) == 1 })
        let newKey = controller.changeSource(of: spotify, to: .device(uid: "loopback"))
        await harness.tapSystem.release(.destroyTapAggregate)
        await controller.awaitTapOperations(for: spotify)
        let entries = harness.log.entries
        let destroyed = try #require(entries.firstIndex(of: "destroyTap tap=1000"))
        let unregistered = try #require(entries.firstIndex(of: "manager.unregister \(spotify)"))

        #expect(newKey == Fixtures.loopbackToUsb)
        #expect(destroyed < unregistered)
        #expect(controller.tapInfo(for: spotify) == nil)
    }

    @Test func removeWhileTheBuildIsPendingLeavesNoEngineRouteAndNoTap() async {
        await harness.addApp()
        await harness.tapSystem.hold(.createTap)
        await controller.enable(spotify)
        #expect(await waitUntil { await harness.tapSystem.pendingCount(.createTap) == 1 })

        controller.removeRoute(spotify)
        await harness.tapSystem.release(.createTap)
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.engine.routes.isEmpty)
        #expect(await harness.tapSystem.aggregates.isEmpty)
        #expect(await harness.tapSystem.taps.isEmpty)
        #expect(harness.log.entries(withPrefix: "manager.unregister") == ["manager.unregister \(spotify)"])
    }

    @Test func enableAgainAfterDisableWhileTheFirstBuildIsPendingLeavesExactlyOneTap() async {
        await harness.addApp()
        await harness.tapSystem.hold(.createTap)
        await controller.enable(spotify)
        #expect(await waitUntil { await harness.tapSystem.pendingCount(.createTap) == 1 })

        controller.disable(spotify)
        await controller.enable(spotify)
        await harness.tapSystem.release(.createTap)
        await controller.awaitTapOperations(for: spotify)

        #expect(controller.isEnabled(spotify))
        #expect(await harness.tapSystem.taps.count == 1)
        #expect(await harness.tapSystem.aggregates.keys.sorted() == [spotifyAggregate])
        #expect(harness.engine.routes.count == 1)
    }
}

@MainActor
@Suite struct AppRouteCaptureTests {
    let harness = Harness(apps: [AppFixtures.spotify()])
    var controller: RoutesController { harness.controller }

    /// Enabled and built at the start time with Spotify playing; returns after the capture hint at 3 s.
    func showHint() async {
        await harness.addApp()
        await harness.enableAndWait(spotify)
        harness.poll(after: 1, callbacks: 100)
        harness.poll(after: 1, callbacks: 200)
        harness.poll(after: 1, callbacks: 300)
        await controller.awaitTapOperations(for: spotify)
    }

    @Test func hintAppearsAfterThreeSecondsOfRunningOutputWithAFlatCounterAndClearsWithSignal() async {
        await harness.addApp()
        await harness.enableAndWait(spotify)
        let menu = harness.makeMenu()

        harness.poll(after: 1, callbacks: 100)
        harness.poll(after: 1, callbacks: 200)
        harness.poll(after: 0.9, callbacks: 300)

        #expect(controller.routeMessages[spotify] == nil)

        harness.poll(after: 0.1, callbacks: 400)

        #expect(controller.routeMessages[spotify] == .captureMissing(app: "Spotify"))
        #expect(menu.rows.first?.messageText
            == "Sixfold receives only silence from Spotify. If it is playing, allow Sixfold under Screen & System Audio Recording in System Settings.")
        #expect(menu.rows.first?.opensPrivacySettings == true)
        #expect(menu.privacySettingsURL.absoluteString == "x-apple.systempreferences:com.apple.preference.security?Privacy_AudioCapture")

        harness.poll(after: 1, callbacks: 500, signal: 7)

        #expect(controller.routeMessages[spotify] == nil)
        #expect(menu.rows.first?.opensPrivacySettings == false)
    }

    @Test func noHintWhileTheRouteWaitsForItsDevice() async {
        await harness.addApp()
        await harness.enableAndWait(spotify)

        for second in 1...4 {
            harness.poll(after: 1, state: .waitingDevice, callbacks: UInt64(second * 100))
        }

        #expect(controller.routeMessages[spotify] == nil)
    }

    @Test func signalSinceTheBuildKeepsTheHintAwayWhenTheCounterStaysFlatLater() async {
        await harness.addApp()
        await harness.enableAndWait(spotify)

        harness.poll(after: 1, callbacks: 100, signal: 5)
        harness.poll(after: 1, callbacks: 200, signal: 10)
        for second in 1...5 {
            harness.poll(after: 1, callbacks: UInt64(200 + second * 100), signal: 10)
        }
        await controller.awaitTapOperations(for: spotify)

        #expect(controller.routeMessages[spotify] == nil)
        #expect(controller.captureMissingRoutes.isEmpty)
        #expect(harness.count("updateTap") == 0)
        #expect(harness.count("destroyTapAggregate") == 0)
    }

    @Test func hintKeepsTheAppPlayingOnceAndSignalRestoresTheMute() async {
        await showHint()
        harness.poll(after: 1, callbacks: 400)
        harness.poll(after: 1, callbacks: 500)
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.log.entries(withPrefix: "updateTap") == ["updateTap tap=1000 processes=[21, 22] mute=keepPlaying"])

        harness.poll(after: 1, callbacks: 600, signal: 3)
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.log.entries(withPrefix: "updateTap") == [
            "updateTap tap=1000 processes=[21, 22] mute=keepPlaying",
            "updateTap tap=1000 processes=[21, 22] mute=muteWhileRouted",
        ])
        #expect(controller.preferences(for: spotify).appOutput == .muteWhileRouted)
    }

    @Test func rebuildWhileTheHintShowsBuildsWithKeepPlayingAndKeepsTheHint() async {
        await showHint()

        controller.handle(.needsRebuild(spotify))
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.log.entries(withPrefix: "createTap ").last == "createTap processes=[21, 22] device=builtin stream=0 mute=keepPlaying")
        #expect(controller.routeMessages[spotify] == .captureMissing(app: "Spotify"))
    }

    @Test func captureRebuildEveryFiveSecondsWhileTheHintShowsOnlyWhenTheChainIsIdle() async {
        await showHint()

        harness.poll(after: 4.9, callbacks: 400)
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.count("destroyTapAggregate") == 0)

        harness.poll(after: 0.1, callbacks: 500)
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.count("destroyTapAggregate") == 1)
        #expect(harness.log.entries(withPrefix: "createTap ").last == "createTap processes=[21, 22] device=builtin stream=0 mute=keepPlaying")
        #expect(controller.routeMessages[spotify] == .captureMissing(app: "Spotify"))

        await harness.tapSystem.hold(.destroyTapAggregate)
        harness.poll(after: 5, callbacks: 600)
        #expect(await waitUntil { await harness.tapSystem.pendingCount(.destroyTapAggregate) == 1 })
        harness.poll(after: 5, callbacks: 700)
        await harness.tapSystem.release(.destroyTapAggregate)
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.count("destroyTapAggregate") == 2)

        harness.poll(after: 1, callbacks: 800, signal: 9)
        harness.poll(after: 10, callbacks: 900, signal: 20)
        await controller.awaitTapOperations(for: spotify)

        #expect(harness.count("destroyTapAggregate") == 2)
        #expect(controller.routeMessages[spotify] == nil)
    }

    @Test func pausedAppShowsWaitingToPlayUntilCallbacksGrow() async {
        await harness.publish([AppFixtures.spotify(playingOn: [])])
        await harness.addApp()
        await harness.enableAndWait(spotify)
        let menu = harness.makeMenu()

        harness.poll(after: 1, state: .priming, callbacks: 0)

        #expect(menu.rows.first?.status == "Waiting for Spotify to play")

        harness.poll(after: 1, state: .priming, callbacks: 50)

        #expect(controller.appWait(for: spotify) == nil)
        #expect(menu.rows.first?.status == menu.text.routeStatus(isEnabled: true, stats: controller.stats(for: spotify), mode: .auto))
        #expect(controller.routeMessages[spotify] == nil)
    }
}

@MainActor
@Suite struct AppRouteProbeTests {
    let harness = Harness(apps: [AppFixtures.spotify()])
    var controller: RoutesController { harness.controller }

    @Test func startRunsTheLaunchProbeOnce() async {
        await harness.tapSystem.holdProbes()

        controller.start()
        controller.start()

        #expect(await waitUntil { await harness.tapSystem.pendingProbes == 1 })
        #expect(controller.captureProbe == .pending)
        #expect(harness.count("probeCapture") == 1)
    }

    @Test func finishedLaunchProbeNotifiesObserversOfTheBlockerWithoutARetryTick() async {
        await harness.addApp()
        await harness.tapSystem.holdProbes()
        controller.start()
        #expect(await waitUntil { await harness.tapSystem.pendingProbes == 1 })
        let observed = CallLog()
        withObservationTracking {
            _ = controller.enableBlocker(for: spotify)
        } onChange: {
            observed.append("changed")
        }

        await harness.tapSystem.releaseProbe(result: .success(.seconds(1)))

        #expect(await waitUntil { observed.entries == ["changed"] })
        #expect(controller.enableBlocker(for: spotify) == nil)
    }

    @Test func pendingLaunchProbeKeepsAppAndDeviceRoutesWaitingAndStartsThemWhenItReturns() async {
        harness.addRoutes(Fixtures.loopbackToHdmi)
        await harness.addApp()
        await harness.tapSystem.holdProbes()
        controller.start()
        let menu = harness.makeMenu()

        #expect(controller.enableBlocker(for: spotify) == .capturePermissionPending)
        #expect(controller.enableBlocker(for: Fixtures.loopbackToHdmi) == .capturePermissionPending)
        #expect(menu.rows.map(\.messageText) == ["Waiting for audio capture permission", "Waiting for audio capture permission"])

        await controller.enable(spotify)
        await controller.enable(Fixtures.loopbackToHdmi)

        #expect(controller.isEnabled(spotify))
        #expect(controller.isEnabled(Fixtures.loopbackToHdmi))
        #expect(controller.isRunning(spotify) == false)
        #expect(controller.isRunning(Fixtures.loopbackToHdmi) == false)
        #expect(menu.rows.map(\.status) == ["Waiting for audio capture permission", "Waiting for audio capture permission"])
        #expect(harness.count("addRoute") == 0)

        await harness.tapSystem.releaseProbe(result: .success(.seconds(2)))
        await controller.awaitPendingStarts()

        #expect(controller.captureProbe == .done)
        #expect(controller.enableBlocker(for: spotify) == nil)
        #expect(controller.enableBlocker(for: Fixtures.loopbackToHdmi) == nil)
        #expect(harness.log.entries(withPrefix: "addRoute") == [
            "addRoute input=loopback output=hdmi", "addRoute input=\(spotifyAggregate) output=usb",
        ])
        #expect(controller.routeMessages.isEmpty)
    }

    @Test func failedLaunchProbeLetsEnableAndShowsThePermissionWaitUntilTheRerunReturns() async {
        await harness.addApp()
        await harness.tapSystem.holdProbes()
        controller.start()
        #expect(await waitUntil { await harness.tapSystem.pendingProbes == 1 })
        await harness.tapSystem.releaseProbe(result: .failure(.failed(-1)))
        #expect(await waitUntil { controller.captureProbe == .needsProbe })

        await controller.enable(spotify)
        #expect(await waitUntil { await harness.tapSystem.pendingProbes == 1 })

        #expect(controller.isEnabled(spotify))
        #expect(harness.makeMenu().rows.first?.status == "Waiting for audio capture permission")

        await harness.tapSystem.releaseProbe(result: .success(.zero))
        await controller.awaitTapOperations(for: spotify)

        #expect(controller.captureProbe == .done)
        #expect(controller.tapInfo(for: spotify)?.deviceUID == "builtin")
        #expect(harness.makeMenu().rows.first?.status != "Waiting for audio capture permission")
        #expect(controller.routeMessages[spotify] == nil)
    }

    @Test func timedOutRerunProbeKeepsThePermissionWaitInsteadOfATapFailure() async {
        await harness.addApp()
        await harness.tapSystem.setProbeResult(.success(.seconds(50)))

        await harness.enableAndWait(spotify)

        #expect(controller.captureProbe == .needsProbe)
        #expect(controller.routeMessages[spotify] == nil)
        #expect(harness.makeMenu().rows.first?.status == "Waiting for audio capture permission")
    }
}

@MainActor
@Suite struct AppSourceDraftTests {
    let harness = Harness(apps: [
        AppFixtures.spotify(playingOn: []),
        AppFixtures.safari(),
        AudioApp(bundleID: "com.apple.Music", name: "Music", bundleURL: nil, processObjectIDs: [41], isRunningOutput: false, outputDeviceUIDs: []),
    ])

    func makeBundle(_ name: String, info: [String: String]) throws -> URL {
        let url = harness.environment.directory.appendingPathComponent("\(name).app")
        let contents = url.appendingPathComponent("Contents")
        try FileManager.default.createDirectory(at: contents, withIntermediateDirectories: true)
        try (info as NSDictionary).write(to: contents.appendingPathComponent("Info.plist"))
        return url
    }

    @Test func appListShowsPlayingAppsFirstThenByNameWithIconsAndLabels() {
        harness.appLocator.urls["com.apple.Music"] = URL(fileURLWithPath: "/System/Applications/Music.app")
        let window = harness.makeWindow()

        #expect(window.appOptions.map(\.name) == ["Safari", "Music", "Spotify"])
        #expect(window.appOptions.map(\.bundleURL?.path) == ["/Applications/Safari.app", "/System/Applications/Music.app", "/Applications/Spotify.app"])
        #expect(window.appOptions.first?.iconAccessibilityLabel == "Icon of Safari")
        #expect(window.sourceKinds.map(window.sourceKindLabel) == ["Device", "App"])
        #expect(window.appOutputOptions.map(window.appOutputLabel) == ["Mute while routed", "Keep playing"])
    }

    @Test func selectAppRefusesSixfoldAndBundlesWithoutAnIdentifier() throws {
        let window = harness.makeWindow()
        window.newRouteSourceKind = .app
        window.newRouteOutputUID = "usb"

        #expect(window.selectApp(url: try makeBundle("Sixfold", info: ["CFBundleIdentifier": "dev.sixfold.Sixfold"])) == false)
        #expect(window.addRouteProblemText == "Sixfold cannot capture its own audio.")
        #expect(window.canAddRoute == false)

        #expect(window.selectApp(url: try makeBundle("Nameless", info: ["CFBundleName": "Nameless"])) == false)
        #expect(window.addRouteProblemText == "This app has no bundle identifier, so its audio cannot be captured.")

        #expect(window.selectApp(url: try makeBundle("Player", info: ["CFBundleIdentifier": "com.example.player", "CFBundleName": "Player"])))
        #expect(window.addRouteProblemText == nil)
        #expect(window.newRouteAppBundleID == "com.example.player")
        #expect(window.appOptions.last?.name == "Player")
        #expect(window.addRoute())
        #expect(harness.controller.routes.last == RouteDefinition(
            key: RouteKey.app(bundleID: "com.example.player", outputUID: "usb"), inputName: "Player", outputName: "USB Interface"
        ))
    }

    @Test func resetAddRouteDraftClearsAppSelectionRefusalKindAndMuteChoice() throws {
        let window = harness.makeWindow()
        window.newRouteSourceKind = .app
        window.newRouteInputUID = "loopback"
        window.newRouteOutputUID = "usb"
        window.newRouteAppOutput = .keepPlaying
        window.selectApp(bundleID: AppFixtures.spotifyID)
        #expect(window.selectApp(url: try makeBundle("Sixfold", info: ["CFBundleIdentifier": "dev.sixfold.Sixfold"])) == false)

        #expect(window.newRouteApp?.bundleID == AppFixtures.spotifyID)
        #expect(window.newRouteAppRefusal == "Sixfold cannot capture its own audio.")

        window.resetAddRouteDraft()

        #expect(window.newRouteApp == nil)
        #expect(window.newRouteAppRefusal == nil)
        #expect(window.newRouteSourceKind == .device)
        #expect(window.newRouteAppOutput == .muteWhileRouted)
        #expect(window.newRouteInputUID == nil)
        #expect(window.newRouteOutputUID == nil)
        #expect(window.addRouteProblemText == nil)
    }

    @Test func routePageSwitchesADisabledRouteBetweenDeviceAndApp() {
        harness.addRoutes(Fixtures.loopbackToUsb)
        let window = harness.makeWindow()
        window.select(.route(Fixtures.loopbackToUsb))

        #expect(window.routeSourceKind == .device)
        #expect(window.routeAppOptions.map(\.name) == ["Safari", "Music", "Spotify"])

        window.setRouteSourceKind(.app)

        #expect(window.routeSourceKind == .app)
        #expect(harness.controller.routes.map(\.key) == [Fixtures.loopbackToUsb])

        window.setRouteApp(bundleID: AppFixtures.spotifyID)

        #expect(harness.controller.routes.map(\.key) == [AppFixtures.spotifyToUsb])
        #expect(window.selectedRouteKey == AppFixtures.spotifyToUsb)
        #expect(window.routeSourceKindDraft == nil)
        #expect(window.routeSourceKind == .app)

        window.setRouteSourceKind(.device)

        #expect(window.routeSourceKind == .device)
        #expect(window.selectedRouteKey == AppFixtures.spotifyToUsb)

        window.setRouteInput(uid: "loopback")

        #expect(harness.controller.routes.map(\.key) == [Fixtures.loopbackToUsb])
        #expect(window.routeSourceKind == .device)
    }

    @Test func routePageRefusesSixfoldAsAppSourceAndKeepsTheRoute() throws {
        harness.addRoutes(Fixtures.loopbackToUsb)
        let window = harness.makeWindow()
        window.select(.route(Fixtures.loopbackToUsb))
        window.setRouteSourceKind(.app)

        #expect(window.setRouteApp(url: try makeBundle("Sixfold", info: ["CFBundleIdentifier": "dev.sixfold.Sixfold"])) == false)
        #expect(window.routeAppRefusal == "Sixfold cannot capture its own audio.")
        #expect(harness.controller.routes.map(\.key) == [Fixtures.loopbackToUsb])

        #expect(window.setRouteApp(url: try makeBundle("Player", info: ["CFBundleIdentifier": "com.example.player", "CFBundleName": "Player"])))
        #expect(window.routeAppRefusal == nil)
        #expect(harness.controller.routes.first == RouteDefinition(
            key: RouteKey.app(bundleID: "com.example.player", outputUID: "usb"), inputName: "Player", outputName: "USB Interface"
        ))
    }

    @Test func routePageSourceKindIgnoresSwitchesWhileTheRouteRuns() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        let window = harness.makeWindow()
        window.select(.route(Fixtures.loopbackToUsb))
        await harness.controller.enable(Fixtures.loopbackToUsb)

        #expect(window.isRouteEnabled)

        window.setRouteSourceKind(.app)

        #expect(window.routeSourceKind == .device)
    }

    @Test func routePageSourceKindRefusesAppBelowMacOS144() {
        let unsupported = Harness(apps: [AppFixtures.spotify()])
        unsupported.appRoutesSupported = false
        unsupported.addRoutes(Fixtures.loopbackToUsb)
        let window = unsupported.makeWindow()
        window.select(.route(Fixtures.loopbackToUsb))

        window.setRouteSourceKind(.app)

        #expect(window.routeSourceKind == .device)
    }

    @Test func storedRouteOfAnAppThatIsNotRunningResolvesItsIconByBundleID() async {
        harness.appLocator.urls["com.example.player"] = URL(fileURLWithPath: "/Applications/Player.app")
        let key = harness.controller.addAppRoute(bundleID: "com.example.player", name: "Player", outputUID: "usb")!
        let window = harness.makeWindow()
        window.select(.route(key))

        #expect(window.routeAppName == "Player")
        #expect(window.routeAppBundleURL?.path == "/Applications/Player.app")
        #expect(window.routeAppIconAccessibilityLabel == "Icon of Player")
        #expect(window.inputOptions.map(\.id) == ["loopback", "usb"])

        harness.appLocator.urls = [:]

        #expect(window.routeAppBundleURL == nil)
    }
}

@Suite struct AppRouteTextTests {
    @Test func germanTextsForTheNewStatusesAndMessages() {
        let text = DisplayText(l10n: Fixtures.german)
        var stats = RouteStats()
        stats.state = .running

        #expect(text.routeStatus(isEnabled: true, stats: stats, mode: .auto, appWait: .app("Spotify")) == "Wartet auf Spotify")
        #expect(text.routeStatus(isEnabled: true, stats: stats, mode: .auto, appWait: .appToPlay("Spotify")) == "Wartet, bis Spotify abspielt")
        #expect(text.routeStatus(isEnabled: true, stats: stats, mode: .auto, appWait: .capturePermission)
            == "Wartet auf die Erlaubnis zur Audioaufnahme")
        #expect(text.routeStatus(isEnabled: false, stats: stats, mode: .auto, appWait: .app("Spotify")) == "Aus")
        #expect(text.tappedDeviceSummary(device: "UMC 1820", channels: 8) == "UMC 1820: 8 Kan\u{00E4}le")
        #expect(text.message(.tapFailed(.failed(-50)), name: { $0 })
            == "Der Ton der App konnte nicht aufgenommen werden (Fehler -50). Sixfold versucht es erneut.")
    }

    @Test func waitingToPlayGivesWayToTheEngineWaitingStates() {
        let text = DisplayText(l10n: Fixtures.english)
        var stats = RouteStats()
        stats.state = .waitingFormat

        #expect(text.routeStatus(isEnabled: true, stats: stats, mode: .auto, appWait: .appToPlay("Spotify")) == "Waiting for a supported format")
        #expect(text.tappedDeviceSummary(device: "UMC 1820", channels: 8) == "UMC 1820: 8 channels")
    }

    @Test func routeCountersEndWithTheSignalCycles() {
        var stats = RouteStats()
        stats.inputSignalCycles = 98765

        let last = DisplayText(l10n: Fixtures.english).routeCounters(stats).last

        #expect(last?.label == "Input cycles with signal")
        #expect(last?.value == "98765")
    }
}
