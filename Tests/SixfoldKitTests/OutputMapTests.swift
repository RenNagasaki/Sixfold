import Foundation
import SixfoldKit
import Testing

@Suite struct OutputChannelMapTests {
    @Test func contiguousMapStartsAtTheGivenChannel() {
        #expect(OutputChannelMap.identity.channels == [0, 1, 2, 3, 4, 5])
        #expect(OutputChannelMap.contiguous(from: 2).channels == [2, 3, 4, 5, 6, 7])
        #expect(OutputChannelMap.contiguous(from: 2).contiguousStart == 2)
        #expect(OutputChannelMap(channels: [2, 3, 4, 5, 7, 6])?.contiguousStart == nil)
    }

    @Test func mapNeedsExactlySixEntries() {
        #expect(OutputChannelMap(channels: [0, 1, 2, 3, 4]) == nil)
        #expect(OutputChannelMap(channels: [0, 1, 2, 3, 4, 5, 6]) == nil)
    }

    @Test func firstChannelOptionsLeaveRoomForSixChannels() {
        #expect(OutputChannelMap.firstChannelOptions(outputChannels: 8) == [0, 1, 2])
        #expect(OutputChannelMap.firstChannelOptions(outputChannels: 6) == [0])
        #expect(OutputChannelMap.firstChannelOptions(outputChannels: 5) == [])
    }

    @Test func problemsAreReportedRangeFirstThenDuplicates() {
        let both = OutputChannelMap(channels: [0, 0, 2, 3, 4, 9])!

        #expect(both.problem(outputChannels: 8) == .outOfRange(.rightSurround, channel: 9, available: 8))
        #expect(both.problem(outputChannels: 10) == .duplicate(.left, .right, channel: 0))
        #expect(OutputChannelMap.contiguous(from: 2).problem(outputChannels: 8) == nil)
        #expect(OutputChannelMap.contiguous(from: 2).problem(outputChannels: 7) == .outOfRange(.rightSurround, channel: 7, available: 7))
    }
}

@MainActor
@Suite struct OutputMapStoreTests {
    let environment = TestEnvironment()

    @Test func mapsArePersistedPerDeviceUID() {
        var settings = RouteSettings.defaults
        settings.outputMaps = ["usb": .contiguous(from: 2), "hdmi": OutputChannelMap(channels: [5, 4, 3, 2, 1, 0])!]
        UserDefaultsRouteSettingsStore(defaults: environment.defaults).save(settings)

        let loaded = UserDefaultsRouteSettingsStore(defaults: environment.defaults).load()

        #expect(loaded.outputMap(for: "usb").channels == [2, 3, 4, 5, 6, 7])
        #expect(loaded.outputMap(for: "hdmi").channels == [5, 4, 3, 2, 1, 0])
        #expect(loaded.outputMap(for: "other") == .identity)
        #expect(loaded.outputMap(for: nil) == .identity)
    }

    @Test func malformedStoredMapsAreDropped() {
        environment.defaults.set(
            ["short": [0, 1, 2], "negative": [0, 1, 2, 3, 4, -1], "text": "x", "good": [7, 6, 5, 4, 3, 2]],
            forKey: "route.outputMaps"
        )

        let loaded = UserDefaultsRouteSettingsStore(defaults: environment.defaults).load()

        #expect(loaded.outputMaps == ["good": OutputChannelMap(channels: [7, 6, 5, 4, 3, 2])!])
    }
}

@MainActor
@Suite struct MenuViewModelOutputMapTests {
    let harness = Harness()

    @Test func defaultMapIsTheFirstSixChannels() {
        let model = harness.makeSelectedModel()

        #expect(model.outputMap.channels == [0, 1, 2, 3, 4, 5])
        #expect(model.firstChannelOptions == [0, 1, 2])
        #expect(model.firstChannelOptions.map(model.channelLabel) == ["1", "2", "3"])
        #expect(model.outputChannelOptions == [0, 1, 2, 3, 4, 5, 6, 7])
        #expect(model.canStart)
    }

    @Test func firstChannelThreeGivesChannelsTwoToSeven() {
        let model = harness.makeSelectedModel()

        model.setFirstOutputChannel(2)

        #expect(model.outputMap.channels == [2, 3, 4, 5, 6, 7])
        #expect(model.outputMap.contiguousStart == 2)
        #expect(model.canStart)
    }

    @Test func engineReceivesTheExactMap() async {
        let model = harness.makeSelectedModel()
        model.setFirstOutputChannel(2)
        model.setOutputChannel(.lfe, to: 0)
        model.setOutputChannel(.center, to: 1)

        await model.start()

        #expect(harness.engine.startCalls.map(\.outputMap) == [[2, 3, 1, 0, 6, 7]])
    }

    @Test func mapIsPersistedPerOutputDeviceAcrossModelInstances() {
        let first = harness.makeSelectedModel()
        first.setFirstOutputChannel(2)
        first.selectOutput(uid: Fixtures.hdmi.uid)
        first.setOutputChannel(.left, to: 7)
        first.setOutputChannel(.rightSurround, to: 0)

        let second = harness.makeModel()
        #expect(second.selectedOutputUID == Fixtures.hdmi.uid)
        #expect(second.outputMap.channels == [7, 1, 2, 3, 4, 0])

        second.selectOutput(uid: Fixtures.usb.uid)
        #expect(second.outputMap.channels == [2, 3, 4, 5, 6, 7])

        second.selectOutput(uid: nil)
        #expect(second.outputMap == .identity)
    }

    @Test func duplicateBlocksStartWithTheHint() async {
        let model = harness.makeSelectedModel()
        model.setOutputChannel(.leftSurround, to: 2)

        #expect(!model.canStart)
        #expect(model.outputMapProblem == .duplicate(.center, .leftSurround, channel: 2))
        #expect(model.outputMapHint == "C and Ls both use output channel 3. Give each speaker its own channel.")

        await model.start()

        #expect(harness.engine.startCalls.isEmpty)
        #expect(model.messageText == "C and Ls both use output channel 3. Give each speaker its own channel.")
        #expect(model.routeState == .idle)
    }

    @Test func mapBeyondASmallerDeviceBlocksStartWithTheHint() async {
        let model = harness.makeSelectedModel()
        model.setFirstOutputChannel(2)
        let smaller = AudioDevice(id: 20, uid: "usb", name: "USB Interface", inputChannels: 2, outputChannels: 6, nominalRate: 48000)
        harness.catalog.devices = [Fixtures.builtin, Fixtures.hdmi, Fixtures.loopback, smaller]

        await model.start()

        #expect(harness.engine.startCalls.isEmpty)
        #expect(!model.canStart)
        #expect(model.outputMapProblem == .outOfRange(.leftSurround, channel: 6, available: 6))
        #expect(model.messageText == "Output channel 7 for Ls does not exist on this device; it has 6 output channels.")
        #expect(model.outputChannelOptions == [0, 1, 2, 3, 4, 5, 6, 7])
        #expect(model.firstChannelOptions == [0])
    }

    @Test func fixingTheMapClearsTheHintAndAllowsStart() async {
        let model = harness.makeSelectedModel()
        model.setOutputChannel(.right, to: 0)
        await model.start()

        model.setOutputChannel(.right, to: 1)

        #expect(model.message == nil)
        #expect(model.outputMapHint == nil)
        #expect(model.canStart)
    }

    @Test func mapIsLockedWhileTheRouteRuns() async {
        let model = harness.makeSelectedModel()
        await model.start()

        model.setFirstOutputChannel(2)
        model.setOutputChannel(.left, to: 7)

        #expect(!model.canEditOutputMap)
        #expect(model.outputMap == .identity)
        #expect(harness.store.load().outputMaps.isEmpty)
    }

    @Test func mapCannotBeEditedWithoutAnOutputDevice() {
        let model = harness.makeModel()

        model.setFirstOutputChannel(2)

        #expect(!model.canEditOutputMap)
        #expect(model.outputMap == .identity)
    }

    @Test func germanHintsAndPickerLabels() {
        let model = harness.makeSelectedModel()
        let german = harness.makeModel(l10n: Fixtures.german)
        model.setOutputChannel(.right, to: 0)
        let germanAfter = harness.makeModel(l10n: Fixtures.german)

        #expect(german.outputChannelLabel(.leftSurround) == "Ausgangskanal f\u{00FC}r Surround links")
        #expect(germanAfter.outputMapHint == "L und R nutzen beide Ausgangskanal 1. Gib jedem Lautsprecher einen eigenen Kanal.")
    }
}
