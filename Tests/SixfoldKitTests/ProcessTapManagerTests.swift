import CoreAudio
import Foundation
import SixfoldKit
import Testing

/// Virtual time: `advance(by:)` runs every due action in due order.
@MainActor
final class FakeOneShotScheduler: OneShotScheduler {
    private final class Item: OneShotTimer {
        let due: Duration
        let action: @MainActor @Sendable () -> Void
        var cancelled = false

        init(due: Duration, action: @escaping @MainActor @Sendable () -> Void) {
            self.due = due
            self.action = action
        }

        func cancel() {
            cancelled = true
        }
    }

    private(set) var now: Duration = .zero
    private var items: [Item] = []

    var pendingDelays: [Duration] {
        items.filter { !$0.cancelled }.map { $0.due - now }
    }

    func schedule(after delay: Duration, _ action: @escaping @MainActor @Sendable () -> Void) -> any OneShotTimer {
        let item = Item(due: now + delay, action: action)
        items.append(item)
        return item
    }

    func advance(by delay: Duration) {
        let target = now + delay
        while let next = items.filter({ !$0.cancelled && $0.due <= target }).min(by: { $0.due < $1.due }) {
            items.removeAll { $0 === next }
            now = next.due
            next.action()
        }
        items.removeAll { $0.cancelled }
        now = target
    }
}

private enum TapFixtures {
    static let stereoLabels: [AudioChannelLabel] = [kAudioChannelLabel_Left, kAudioChannelLabel_Right]
    static let surroundLabels: [AudioChannelLabel] = [
        kAudioChannelLabel_Left, kAudioChannelLabel_Right, kAudioChannelLabel_Center,
        kAudioChannelLabel_LFEScreen, kAudioChannelLabel_LeftSurround, kAudioChannelLabel_RightSurround,
    ]
    static let unlabelledSurround: [AudioChannelLabel] = stereoLabels + Array(repeating: kAudioChannelLabel_Unknown, count: 4)

    static let devices: [String: FakeProcessTapSystem.Device] = [
        "speakers": .init(channels: 2, layout: stereoLabels),
        "usb": .init(channels: 6, layout: surroundLabels),
        "hdmi": .init(channels: 8, layout: []),
    ]

    static let safariKey = RouteKey(inputUID: "sixfold.app:com.apple.Safari", outputUID: "hdmi")
    static let safariAggregate = "sixfold.apptap:com.apple.Safari|hdmi"
    static let surroundMap = InputChannelMap.contiguous(from: 0, channelCount: 6)
    static let builtAt = Fixtures.utc("2026-12-11T09:00:00Z")

    static func safari(processes: [AudioObjectID] = [11, 12], devices: [String] = ["usb"]) -> AudioApp {
        AudioApp(
            bundleID: "com.apple.Safari",
            name: "Safari",
            bundleURL: nil,
            processObjectIDs: processes,
            isRunningOutput: !devices.isEmpty,
            outputDeviceUIDs: devices
        )
    }
}

@MainActor
private final class TapHarness {
    let log = CallLog()
    let catalog: FakeAppProcessCatalog
    let system: FakeProcessTapSystem
    let scheduler = FakeOneShotScheduler()
    let clock = FakeClock(TapFixtures.builtAt)
    let manager: CoreProcessTapManager
    let events: AsyncStream<TapEvent>

    init(apps: [AudioApp] = [TapFixtures.safari()], defaultOutput: String? = "speakers") {
        catalog = FakeAppProcessCatalog(apps: apps)
        system = FakeProcessTapSystem(log: log, devices: TapFixtures.devices, defaultOutput: defaultOutput)
        manager = CoreProcessTapManager(catalog: catalog, tapSystem: system, scheduler: scheduler, clock: clock)
        events = manager.events
    }

    func registerSafari(mute: AppOutputBehavior = .muteWhileRouted) async {
        manager.register(key: TapFixtures.safariKey, bundleID: "com.apple.Safari", mute: mute)
        await manager.refresh()
    }

    func publish(_ apps: [AudioApp]) async {
        catalog.publish(apps)
        await manager.refresh()
    }

    /// Stops the manager so its events streams finish, then returns every event emitted so far.
    func stopAndCollectEvents() async -> [TapEvent] {
        manager.stopObserving()
        var collected: [TapEvent] = []
        for await event in events {
            collected.append(event)
        }
        return collected
    }

    func tapEntries() -> [String] {
        log.entries.filter {
            $0.hasPrefix("createTap ") || $0.hasPrefix("updateTap") || $0.hasPrefix("destroyTap ") || $0.hasPrefix("probeCapture")
        }
    }
}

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

@Suite struct TappedDeviceRuleTests {
    @Test func keepsTheCurrentDeviceWhileTheAppStillRunsOutputOnIt() {
        #expect(TappedDeviceRule.choose(current: "usb", running: ["hdmi", "usb"], defaultOutput: "hdmi") == "usb")
    }

    @Test func prefersTheDefaultOutputWhenTheCurrentDeviceIsNotAmongThem() {
        #expect(TappedDeviceRule.choose(current: "speakers", running: ["hdmi", "usb"], defaultOutput: "usb") == "usb")
    }

    @Test func takesTheFirstByUIDWithoutCurrentOrDefaultAmongThem() {
        #expect(TappedDeviceRule.choose(current: "speakers", running: ["usb", "hdmi"], defaultOutput: "speakers2") == "hdmi")
    }

    @Test func keepsTheCurrentDeviceWhenNoProcessRunsOutput() {
        #expect(TappedDeviceRule.choose(current: "usb", running: [], defaultOutput: "speakers") == "usb")
    }

    @Test func usesTheDefaultOutputWithoutAnyDeviceYet() {
        #expect(TappedDeviceRule.choose(current: nil, running: [], defaultOutput: "speakers") == "speakers")
        #expect(TappedDeviceRule.choose(current: nil, running: [], defaultOutput: nil) == nil)
    }

    @Test func neverChoosesASixfoldTapAggregate() {
        #expect(TappedDeviceRule.choose(current: nil, running: ["sixfold.apptap:com.apple.Music|usb"], defaultOutput: "speakers") == "speakers")
    }
}

@MainActor
@Suite struct ProcessTapManagerTests {
    @Test func inputDevicesOfACallAppAreIgnored() async {
        let group = AppProcessGroup(bundleID: "us.zoom.xos", processes: [
            AudioProcess(objectID: 31, pid: 300, bundleID: "us.zoom.xos", isRunningOutput: true, outputDeviceUIDs: ["usb"]),
            AudioProcess(objectID: 32, pid: 301, bundleID: "us.zoom.xos.capture", isRunningOutput: false, outputDeviceUIDs: ["headset-mic"]),
        ])
        let harness = TapHarness(apps: [AudioApp(group: group, name: "Zoom", bundleURL: nil)])
        let key = RouteKey(inputUID: "sixfold.app:us.zoom.xos", outputUID: "hdmi")
        harness.manager.register(key: key, bundleID: "us.zoom.xos", mute: .keepPlaying)
        await harness.manager.refresh()

        try? await harness.manager.build(key: key)

        #expect(harness.log.entries(withPrefix: "createTap ") == ["createTap processes=[31, 32] device=usb stream=0 mute=keepPlaying"])
        #expect(await harness.system.observedDeviceUIDs() == ["usb"])
    }

    @Test func absentAppCannotBeBuiltAndLeavingGivesAppGone() async {
        let harness = TapHarness()
        await harness.registerSafari()
        await harness.publish([])

        await #expect(throws: TapError.processGone) {
            try await harness.manager.build(key: TapFixtures.safariKey)
        }

        #expect(harness.log.entries(withPrefix: "createTap ").isEmpty)
        #expect(harness.manager.state(for: TapFixtures.safariKey) == .appAbsent)
        #expect(await harness.stopAndCollectEvents() == [.appGone(TapFixtures.safariKey)])
    }

    @Test func appearingAppGivesAppAppeared() async {
        let harness = TapHarness(apps: [])
        await harness.registerSafari()
        #expect(harness.manager.state(for: TapFixtures.safariKey) == .appAbsent)

        await harness.publish([TapFixtures.safari()])

        #expect(harness.manager.state(for: TapFixtures.safariKey) == .notBuilt)
        #expect(harness.scheduler.pendingDelays.isEmpty)
        #expect(await harness.stopAndCollectEvents() == [.appAppeared(TapFixtures.safariKey)])
    }

    @Test func buildCreatesTheTapWithHelperAndMuteThenTheAggregate() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        harness.manager.startCaptureProbe()

        try await harness.manager.build(key: TapFixtures.safariKey)

        #expect(harness.log.entries.filter { $0.hasPrefix("create") } == [
            "createTap processes=[11, 12] device=usb stream=0 mute=muteWhileRouted",
            "createTapAggregate uid=sixfold.apptap:com.apple.Safari|hdmi name=Sixfold tap Safari tap=1000",
        ])
        #expect(harness.manager.tapAggregateUID(for: TapFixtures.safariKey) == TapFixtures.safariAggregate)
        #expect(harness.manager.state(for: TapFixtures.safariKey) == .tapping(TapInfo(
            deviceUID: "usb", channels: 6, inputMap: TapFixtures.surroundMap, processObjectIDs: [11, 12], builtAt: TapFixtures.builtAt
        )))
        #expect(await harness.system.aggregates[TapFixtures.safariAggregate] == TapAggregate(id: 2000, uid: TapFixtures.safariAggregate))
        #expect(harness.log.entries(withPrefix: "destroyTapAggregate").isEmpty)
        #expect(await harness.system.destroyedAggregateIDs.isEmpty)
    }

    @Test func aFailedAggregateDestroysTheNewTap() async {
        let harness = TapHarness()
        await harness.registerSafari()
        await harness.system.failNextBuild(with: .failed(-50), at: .aggregate)

        await #expect(throws: TapError.failed(-50)) {
            try await harness.manager.build(key: TapFixtures.safariKey)
        }

        #expect(harness.log.entries(withPrefix: "destroyTap tap=") == ["destroyTap tap=1000"])
        #expect(await harness.system.taps.isEmpty)
        #expect(harness.manager.state(for: TapFixtures.safariKey) == .notBuilt)
    }

    @Test func aBurstOfDeviceMovesGivesOneRebuildAfter200Milliseconds() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        try await harness.manager.build(key: TapFixtures.safariKey)

        await harness.publish([TapFixtures.safari(devices: ["speakers"])])
        harness.scheduler.advance(by: .milliseconds(150))
        await harness.publish([TapFixtures.safari(devices: ["hdmi"])])
        harness.scheduler.advance(by: .milliseconds(199))
        #expect(harness.scheduler.pendingDelays == [.milliseconds(1)])

        harness.scheduler.advance(by: .milliseconds(1))

        #expect(harness.scheduler.pendingDelays.isEmpty)
        #expect(harness.manager.plannedInputMap(for: TapFixtures.safariKey) == InputChannelMap.defaultMap(inputChannels: 8))
        #expect(await harness.stopAndCollectEvents() == [.needsRebuild(TapFixtures.safariKey)])
    }

    @Test func aMoveAndBackWithinTheDebounceGivesNoRebuild() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        try await harness.manager.build(key: TapFixtures.safariKey)

        await harness.publish([TapFixtures.safari(devices: ["speakers"])])
        await harness.publish([TapFixtures.safari(devices: ["usb"])])
        harness.scheduler.advance(by: .milliseconds(200))

        #expect(await harness.stopAndCollectEvents() == [])
    }

    @Test func layoutChangeOnTheTappedDeviceGivesRebuildWithTheNewPlannedMap() async throws {
        let harness = TapHarness()
        await harness.system.setDevice("usb", channels: 6, layout: TapFixtures.unlabelledSurround)
        await harness.registerSafari()
        try await harness.manager.build(key: TapFixtures.safariKey)
        #expect(harness.manager.plannedInputMap(for: TapFixtures.safariKey) == InputChannelMap(left: 0, right: 1))

        await harness.system.setDevice("usb", channels: 6, layout: TapFixtures.surroundLabels)
        await harness.system.emitDeviceChange("usb")
        #expect(await waitUntil { harness.scheduler.pendingDelays == [.milliseconds(200)] })
        harness.scheduler.advance(by: .milliseconds(200))

        #expect(harness.manager.plannedInputMap(for: TapFixtures.safariKey) == TapFixtures.surroundMap)
        #expect(await harness.stopAndCollectEvents() == [.needsRebuild(TapFixtures.safariKey)])
    }

    @Test func deviceEventWithUnchangedChannelsAndLayoutGivesNoRebuild() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        try await harness.manager.build(key: TapFixtures.safariKey)
        let readsBefore = harness.log.entries(withPrefix: "outputChannelCount device=usb").count

        // A nominal rate or stream format change leaves channel count and layout as they are.
        await harness.system.emitDeviceChange("usb")
        #expect(await waitUntil { harness.log.entries(withPrefix: "outputChannelCount device=usb").count > readsBefore })
        await harness.manager.refresh()

        #expect(harness.scheduler.pendingDelays.isEmpty)
        #expect(await harness.stopAndCollectEvents() == [])
    }

    @Test func helperBurstGivesOneProcessesChangedAfter500Milliseconds() async throws {
        let harness = TapHarness(apps: [TapFixtures.safari(processes: [11])])
        await harness.registerSafari()
        try await harness.manager.build(key: TapFixtures.safariKey)

        await harness.publish([TapFixtures.safari(processes: [11, 12])])
        harness.scheduler.advance(by: .milliseconds(300))
        await harness.publish([TapFixtures.safari(processes: [11, 12, 13])])
        harness.scheduler.advance(by: .milliseconds(499))
        #expect(harness.scheduler.pendingDelays == [.milliseconds(1)])

        harness.scheduler.advance(by: .milliseconds(1))

        #expect(await harness.stopAndCollectEvents() == [.processesChanged(TapFixtures.safariKey)])
    }

    @Test func updateProcessesChangesTheTapInPlace() async throws {
        let harness = TapHarness(apps: [TapFixtures.safari(processes: [11])])
        await harness.registerSafari()
        try await harness.manager.build(key: TapFixtures.safariKey)
        await harness.publish([TapFixtures.safari(processes: [11, 12])])

        try await harness.manager.updateProcesses(TapFixtures.safariKey)

        #expect(harness.tapEntries().filter { !$0.hasPrefix("probeCapture") } == [
            "createTap processes=[11] device=usb stream=0 mute=muteWhileRouted",
            "updateTap tap=1000 processes=[11, 12] mute=muteWhileRouted",
        ])
        #expect(await harness.system.taps[1000]?.processes == [11, 12])
        if case .tapping(let info) = harness.manager.state(for: TapFixtures.safariKey) {
            #expect(info.processObjectIDs == [11, 12])
        } else {
            Issue.record("expected a tap")
        }
    }

    @Test func setMuteChangesAnExistingTapInPlace() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        try await harness.manager.build(key: TapFixtures.safariKey)

        try await harness.manager.setMute(.keepPlaying, for: TapFixtures.safariKey)

        #expect(harness.log.entries(withPrefix: "updateTap") == ["updateTap tap=1000 processes=[11, 12] mute=keepPlaying"])
        #expect(await harness.system.taps[1000]?.mute == .keepPlaying)
        #expect(harness.log.entries(withPrefix: "destroy").isEmpty)
    }

    @Test func setMuteWithoutATapOnlyChangesTheRegistrationForTheNextBuild() async throws {
        let harness = TapHarness()
        await harness.registerSafari(mute: .muteWhileRouted)

        try await harness.manager.setMute(.keepPlaying, for: TapFixtures.safariKey)
        #expect(harness.log.entries(withPrefix: "updateTap").isEmpty)
        try await harness.manager.build(key: TapFixtures.safariKey)

        #expect(harness.log.entries(withPrefix: "createTap ") == ["createTap processes=[11, 12] device=usb stream=0 mute=keepPlaying"])
    }

    @Test func explicitBuildMuteWinsOverTheRegistration() async throws {
        let harness = TapHarness()
        await harness.registerSafari(mute: .muteWhileRouted)

        try await harness.manager.build(key: TapFixtures.safariKey, mute: .keepPlaying)

        #expect(harness.log.entries(withPrefix: "createTap ") == ["createTap processes=[11, 12] device=usb stream=0 mute=keepPlaying"])
    }

    @Test func teardownDestroysTheAggregateBeforeTheTap() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        try await harness.manager.build(key: TapFixtures.safariKey)

        await harness.manager.teardown(TapFixtures.safariKey)

        #expect(harness.log.entries(withPrefix: "destroy") == [
            "destroyTapAggregate uid=sixfold.apptap:com.apple.Safari|hdmi",
            "destroyTap tap=1000",
        ])
        #expect(harness.manager.state(for: TapFixtures.safariKey) == .notBuilt)
        #expect(await harness.system.aggregates.isEmpty)
    }

    @Test func rebuildWithTheSameAggregateUIDAfterTeardown() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        try await harness.manager.build(key: TapFixtures.safariKey)
        await harness.manager.teardown(TapFixtures.safariKey)

        try await harness.manager.build(key: TapFixtures.safariKey)

        #expect(harness.log.entries(withPrefix: "createTapAggregate").map { $0.contains("uid=\(TapFixtures.safariAggregate) ") } == [true, true])
        #expect(await harness.system.aggregates[TapFixtures.safariAggregate]?.id == 2001)
    }

    @Test func launchProbeRunsOnceAndIsPendingUntilReleased() async {
        let harness = TapHarness()
        await harness.system.holdProbes()

        harness.manager.startCaptureProbe()
        #expect(harness.manager.captureProbe == .pending)
        #expect(await waitUntil { await harness.system.pendingProbes == 1 })
        #expect(harness.manager.captureProbe == .pending)

        await harness.system.releaseProbe(result: .success(.seconds(3)))
        #expect(await waitUntil { harness.manager.captureProbe == .done })
        harness.manager.startCaptureProbe()

        #expect(harness.manager.captureProbe == .done)
        #expect(harness.log.entries(withPrefix: "probeCapture") == ["probeCapture"])
    }

    @Test func probeErrorNeedsAProbeAndTheNextBuildProbesBeforeTheTap() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        await harness.system.setProbeResult(.failure(.failed(-1)))
        harness.manager.startCaptureProbe()
        #expect(await waitUntil { harness.manager.captureProbe == .needsProbe })
        await harness.system.setProbeResult(.success(.milliseconds(5)))

        try await harness.manager.build(key: TapFixtures.safariKey)

        #expect(harness.tapEntries() == [
            "probeCapture",
            "probeCapture",
            "createTap processes=[11, 12] device=usb stream=0 mute=muteWhileRouted",
        ])
        #expect(harness.manager.captureProbe == .done)
    }

    @Test func aFailingProbeInsideBuildRethrowsAndCreatesNoTap() async {
        let harness = TapHarness()
        await harness.registerSafari()
        await harness.system.setProbeResult(.failure(.failed(-1)))

        await #expect(throws: TapError.failed(-1)) {
            try await harness.manager.build(key: TapFixtures.safariKey)
        }

        #expect(harness.tapEntries() == ["probeCapture"])
        #expect(harness.manager.captureProbe == .needsProbe)
    }

    @Test(arguments: [(Duration.seconds(50), CaptureProbeState.needsProbe), (.seconds(49), .done)])
    func probeBlockingTimeDecidesTheState(blocked: Duration, expected: CaptureProbeState) async {
        let harness = TapHarness()
        await harness.system.setProbeResult(.success(blocked))

        harness.manager.startCaptureProbe()

        #expect(await waitUntil { harness.manager.captureProbe != .pending })
        #expect(harness.manager.captureProbe == expected)
    }

    @Test func buildStartedWhileTheProbeIsPendingWaitsForIt() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        await harness.system.holdProbes()
        harness.manager.startCaptureProbe()
        #expect(await waitUntil { await harness.system.pendingProbes == 1 })

        let build = Task { @MainActor in
            try await harness.manager.build(key: TapFixtures.safariKey)
        }
        await harness.manager.refresh()
        #expect(harness.log.entries(withPrefix: "createTap").isEmpty)

        await harness.system.releaseProbe(result: .success(.seconds(1)))
        try await build.value

        #expect(harness.tapEntries() == ["probeCapture", "createTap processes=[11, 12] device=usb stream=0 mute=muteWhileRouted"])
        #expect(harness.manager.captureProbe == .done)
    }

    @Test func buildThatThrowsProcessGoneRethrowsAndLeavesNoTap() async {
        let harness = TapHarness()
        await harness.registerSafari()
        await harness.system.failNextBuild(with: .processGone)

        await #expect(throws: TapError.processGone) {
            try await harness.manager.build(key: TapFixtures.safariKey)
        }

        #expect(harness.log.entries(withPrefix: "createTapAggregate").isEmpty)
        #expect(await harness.system.taps.isEmpty)
        #expect(harness.manager.state(for: TapFixtures.safariKey) == .notBuilt)
    }

    @Test func noTapAggregateUIDIsEverObserved() async throws {
        let harness = TapHarness(apps: [TapFixtures.safari(devices: ["usb", "sixfold.apptap:com.apple.Music|usb"])])
        await harness.registerSafari()
        harness.manager.startCaptureProbe()
        try await harness.manager.build(key: TapFixtures.safariKey)
        await harness.publish([TapFixtures.safari(devices: ["sixfold.apptap:com.apple.Music|usb"])])

        let observed = harness.log.entries(withPrefix: "deviceChanges")
        #expect(observed == ["deviceChanges device=usb"])
        #expect(await harness.system.observedDeviceUIDs() == ["usb"])
    }

    @Test func unregisteredKeyHasNoStateMapOrAggregateUID() async {
        let harness = TapHarness()
        await harness.registerSafari()
        #expect(harness.manager.plannedInputMap(for: TapFixtures.safariKey) == TapFixtures.surroundMap)

        harness.manager.unregister(key: TapFixtures.safariKey)

        #expect(harness.manager.state(for: TapFixtures.safariKey) == nil)
        #expect(harness.manager.plannedInputMap(for: TapFixtures.safariKey) == nil)
        #expect(harness.manager.tapAggregateUID(for: TapFixtures.safariKey) == nil)
    }

    // MARK: Orphaned aggregates and coreaudiod restarts

    @Test func anOrphanHoldingTheAggregateUIDIsDestroyedByItsIDBeforeTheCreate() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        let orphan = await harness.system.leaveOrphanAggregate(uid: TapFixtures.safariAggregate)

        try await harness.manager.build(key: TapFixtures.safariKey)

        #expect(orphan.id == 2000)
        #expect(await harness.system.destroyedAggregateIDs == [2000])
        #expect(harness.log.entries.filter { $0.hasPrefix("create") || $0.hasPrefix("destroy") } == [
            "createTap processes=[11, 12] device=usb stream=0 mute=muteWhileRouted",
            "destroyTapAggregate uid=\(TapFixtures.safariAggregate)",
            "createTapAggregate uid=\(TapFixtures.safariAggregate) name=Sixfold tap Safari tap=1000",
        ])
        #expect(await harness.system.aggregates[TapFixtures.safariAggregate] == TapAggregate(id: 2001, uid: TapFixtures.safariAggregate))
        #expect(isTapping(harness.manager.state(for: TapFixtures.safariKey)))
    }

    @Test func aSecondBuildWhileTheFirstRunsFailsAndDestroysNothing() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        await harness.system.hold(.createTap)
        let first = Task { @MainActor in
            try await harness.manager.build(key: TapFixtures.safariKey)
        }
        #expect(await waitUntil { await harness.system.pendingCount(.createTap) == 1 })

        await #expect(throws: TapError.failed(OSStatus(kAudioHardwareIllegalOperationError))) {
            try await harness.manager.build(key: TapFixtures.safariKey)
        }
        await harness.system.release(.createTap)
        try await first.value

        #expect(await harness.system.destroyedAggregateIDs.isEmpty)
        #expect(await harness.system.aggregates == [TapFixtures.safariAggregate: TapAggregate(id: 2000, uid: TapFixtures.safariAggregate)])
        #expect(await harness.system.taps.count == 1)
    }

    @Test func aBuildOfAKeyThatHasATapFailsAndDestroysNothing() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        try await harness.manager.build(key: TapFixtures.safariKey)

        await #expect(throws: TapError.failed(OSStatus(kAudioHardwareIllegalOperationError))) {
            try await harness.manager.build(key: TapFixtures.safariKey)
        }

        #expect(await harness.system.destroyedAggregateIDs.isEmpty)
        #expect(await harness.system.aggregates[TapFixtures.safariAggregate]?.id == 2000)
    }

    @Test func aServiceRestartDropsTheTapWithoutHALCallsAndAsksForARebuild() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        try await harness.manager.build(key: TapFixtures.safariKey)
        #expect(await waitUntil { await harness.system.restartSubscribers == 1 })
        let destroysBefore = harness.log.entries(withPrefix: "destroy")

        await harness.system.emitServiceRestart()
        #expect(await waitUntil { harness.log.entries(withPrefix: "deviceChanges device=usb").count == 2 })

        #expect(harness.manager.state(for: TapFixtures.safariKey) == .notBuilt)
        #expect(harness.log.entries(withPrefix: "destroy") == destroysBefore)
        try await harness.manager.build(key: TapFixtures.safariKey)
        #expect(await harness.system.destroyedAggregateIDs.isEmpty)
        #expect(await harness.system.aggregates[TapFixtures.safariAggregate]?.id == 2001)
        #expect(await harness.stopAndCollectEvents() == [.needsRebuild(TapFixtures.safariKey)])
    }

    @Test func aServiceRestartWithALateCreateLeavesAnOrphanTheNextBuildRemoves() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        try await harness.manager.build(key: TapFixtures.safariKey)
        #expect(await waitUntil { await harness.system.restartSubscribers == 1 })

        await harness.system.emitServiceRestart(keepingAggregates: [TapFixtures.safariAggregate])
        #expect(await waitUntil { harness.manager.state(for: TapFixtures.safariKey) == .notBuilt })
        try await harness.manager.build(key: TapFixtures.safariKey)

        #expect(await harness.system.destroyedAggregateIDs == [2000])
        #expect(await harness.system.aggregates[TapFixtures.safariAggregate]?.id == 2001)
    }

    @Test func aBuildOvertakenByAServiceRestartRecordsNothing() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        #expect(await waitUntil { await harness.system.restartSubscribers == 1 })
        await harness.system.hold(.createTapAggregate)
        let build = Task { @MainActor in
            try await harness.manager.build(key: TapFixtures.safariKey)
        }
        #expect(await waitUntil { await harness.system.pendingCount(.createTapAggregate) == 1 })

        await harness.system.emitServiceRestart()
        #expect(await waitUntil { harness.log.entries(withPrefix: "deviceChanges device=usb").count == 2 })
        await harness.system.release(.createTapAggregate)

        await #expect(throws: TapError.serviceRestarted) {
            try await build.value
        }
        #expect(harness.manager.state(for: TapFixtures.safariKey) == .notBuilt)
        #expect(harness.log.entries(withPrefix: "destroy").isEmpty)
    }

    @Test func aServiceRestartAfterStopObservingChangesNothing() async throws {
        let harness = TapHarness()
        await harness.registerSafari()
        try await harness.manager.build(key: TapFixtures.safariKey)
        #expect(await waitUntil { await harness.system.restartSubscribers == 1 })

        let events = await harness.stopAndCollectEvents()
        await harness.system.emitServiceRestart()
        for _ in 0..<1_000 {
            await Task.yield()
        }

        #expect(events.isEmpty)
        #expect(isTapping(harness.manager.state(for: TapFixtures.safariKey)))
        #expect(harness.log.entries(withPrefix: "deviceChanges").count == 1)
    }
}

private func isTapping(_ state: TapState?) -> Bool {
    if case .tapping = state { return true }
    return false
}
