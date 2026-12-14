import Foundation
import SixfoldKit
import Testing

@MainActor
@Suite struct CalibrationPreferencesTests {
    let environment = TestEnvironment()

    var store: UserDefaultsSettingsStore { UserDefaultsSettingsStore(defaults: environment.defaults) }

    static func preferences(trim: [Float], delay: [Float]) -> OutputPreferences {
        OutputPreferences(
            outputMap: .identity, smallSpeakers: [], crossoverHz: 80, lfeGainDb: 0, channelTrimDb: trim, channelDelayMs: delay
        )
    }

    @Test func nonZeroCalibrationSurvivesTheRoundTripThroughTheStore() {
        var settings = SixfoldSettings()
        settings.outputPreferences["usb"] = Self.preferences(trim: [1.5, -3, 0, 6, -12, 12], delay: [0.1, 2.5, 30, 0, 12.3, 7])
        store.save(settings)

        let loaded = store.load().outputPreferences(for: "usb")

        #expect(loaded.channelTrimDb == [1.5, -3, 0, 6, -12, 12])
        #expect(loaded.channelDelayMs == [Float(0.1), 2.5, 30, 0, Float(12.3), 7])
    }

    @Test func storedJSONWithoutCalibrationLoadsWithZeros() {
        let json = """
            {"outputPreferences":{"x":{"crossoverHz":100,"lfeGainDb":-6,"outputMap":[2,3,4,5,6,7],"smallSpeakers":3}},
             "routePreferences":[],"routes":[]}
            """
        environment.defaults.set(Data(json.utf8), forKey: "settings.v3")

        let loaded = store.load().outputPreferences(for: "x")

        #expect(loaded.channelTrimDb == [0, 0, 0, 0, 0, 0])
        #expect(loaded.channelDelayMs == [0, 0, 0, 0, 0, 0])
        #expect(loaded.crossoverHz == 100)
        #expect(loaded.outputMap.channels == [2, 3, 4, 5, 6, 7])
    }

    @Test func storedCalibrationOutsideTheRangeIsClampedAndRoundedOnLoad() {
        let json = """
            {"outputPreferences":{"x":{"crossoverHz":80,"lfeGainDb":0,"outputMap":[0,1,2,3,4,5],"smallSpeakers":0,
               "channelTrimDb":[20,12.3,-20,0.3,12.24,-0.2],"channelDelayMs":[45,29.96,-1,1.26,0,15]}},
             "routePreferences":[],"routes":[]}
            """
        environment.defaults.set(Data(json.utf8), forKey: "settings.v3")

        let loaded = store.load().outputPreferences(for: "x")

        #expect(loaded.channelTrimDb == [12, 12, -12, 0.5, 12, 0])
        #expect(loaded.channelDelayMs == [30, 30, 0, Float(1.3), 0, 15])
    }

    @Test func initClampsAndRoundsToTheEditorSteps() {
        let preferences = Self.preferences(trim: [20, 12.3, 0.3, 12.24, -12.24, -0.2], delay: [45, 29.96, 1.26, 0.04, 7.75, -3])

        #expect(preferences.channelTrimDb == [12, 12, 0.5, 12, -12, 0])
        #expect(preferences.channelDelayMs == [30, 30, Float(1.3), 0, Float(7.8), 0])
        #expect(preferences.channelTrimDb[5].sign == .plus)
    }

    @Test func nonFiniteValuesBecomeZeroAndAWrongCountGivesSixZeros() {
        let nonFinite = Self.preferences(trim: [.nan, .infinity, -.infinity, 1, 2, 3], delay: [4, .nan, 5, .infinity, 6, 7])
        let wrongCount = Self.preferences(trim: [1, 2], delay: [1, 2, 3, 4, 5, 6, 7])

        #expect(nonFinite.channelTrimDb == [0, 0, 0, 1, 2, 3])
        #expect(nonFinite.channelDelayMs == [4, 0, 5, 0, 6, 7])
        #expect(wrongCount.channelTrimDb == [0, 0, 0, 0, 0, 0])
        #expect(wrongCount.channelDelayMs == [0, 0, 0, 0, 0, 0])
    }
}

@MainActor
@Suite struct CalibrationControllerTests {
    let harness = Harness()

    var controller: RoutesController { harness.controller }
    var engine: FakeEngine { harness.engine }

    var storedUSB: OutputPreferences {
        UserDefaultsSettingsStore(defaults: harness.environment.defaults).load().outputPreferences(for: "usb")
    }

    @Test func addConfigCarriesTheStoredCalibrationOfItsOutput() async throws {
        harness.addRoutes(Fixtures.loopbackToUsb)
        controller.setChannelTrim(-6, channel: .center, for: "usb")
        controller.setChannelDelay(2.5, channel: .leftSurround, for: "usb")
        controller.setChannelDelay(12.3, channel: .rightSurround, for: "usb")

        await controller.enable(Fixtures.loopbackToUsb)

        let added = try #require(engine.addCalls.first)
        #expect(added.config.channelTrimDb == [0, 0, -6, 0, 0, 0])
        #expect(added.config.channelDelayMs == [0, 0, 0, 0, 2.5, Float(12.3)])
        #expect(engine.setterCalls.isEmpty)
    }

    @Test func setterWithARunningRouteSendsAllSixTrimsAndDelays() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        await controller.enable(Fixtures.loopbackToUsb)

        controller.setChannelTrim(20, channel: .lfe, for: "usb")
        controller.setChannelDelay(1.26, channel: .left, for: "usb")

        #expect(engine.setterCalls == [
            "calibration usb [0.0, 0.0, 0.0, 12.0, 0.0, 0.0] [0.0, 0.0, 0.0, 0.0, 0.0, 0.0]",
            "calibration usb [0.0, 0.0, 0.0, 12.0, 0.0, 0.0] [1.3, 0.0, 0.0, 0.0, 0.0, 0.0]",
        ])
        #expect(engine.calibration["usb"] == FakeEngine.Calibration(trimDb: [0, 0, 0, 12, 0, 0], delayMs: [Float(1.3), 0, 0, 0, 0, 0]))
        #expect(storedUSB.channelTrimDb == [0, 0, 0, 12, 0, 0])
        #expect(storedUSB.channelDelayMs == [Float(1.3), 0, 0, 0, 0, 0])
        #expect(controller.message == nil)
    }

    @Test func setterWithoutARunningRouteOnlyPersists() async {
        harness.addRoutes(Fixtures.loopbackToUsb, Fixtures.usbToHdmi)
        await controller.enable(Fixtures.usbToHdmi)

        controller.setChannelTrim(-3.5, channel: .right, for: "usb")
        controller.setChannelDelay(30, channel: .center, for: "usb")

        #expect(engine.setterCalls.isEmpty)
        #expect(engine.calibration["usb"] == nil)
        #expect(storedUSB.channelTrimDb == [0, -3.5, 0, 0, 0, 0])
        #expect(storedUSB.channelDelayMs == [0, 0, 30, 0, 0, 0])
        #expect(harness.makeController().outputPreferences(for: "usb").channelTrimDb == [0, -3.5, 0, 0, 0, 0])
    }

    @Test func resetSetsAllTwelveValuesToZeroAndAppliesThem() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        for channel in OutputChannel.allCases {
            controller.setChannelTrim(Float(channel.rawValue) + 1, channel: channel, for: "usb")
            controller.setChannelDelay(Float(channel.rawValue) * 2 + 1, channel: channel, for: "usb")
        }
        await controller.enable(Fixtures.loopbackToUsb)
        #expect(engine.calibration["usb"] == FakeEngine.Calibration(trimDb: [1, 2, 3, 4, 5, 6], delayMs: [1, 3, 5, 7, 9, 11]))

        controller.resetCalibration(for: "usb")

        #expect(engine.setterCalls == ["calibration usb [0.0, 0.0, 0.0, 0.0, 0.0, 0.0] [0.0, 0.0, 0.0, 0.0, 0.0, 0.0]"])
        #expect(engine.calibration["usb"] == FakeEngine.Calibration(trimDb: [0, 0, 0, 0, 0, 0], delayMs: [0, 0, 0, 0, 0, 0]))
        #expect(storedUSB.channelTrimDb == [0, 0, 0, 0, 0, 0])
        #expect(storedUSB.channelDelayMs == [0, 0, 0, 0, 0, 0])
    }
}

@MainActor
@Suite struct CalibrationWindowTests {
    let harness = Harness()

    var controller: RoutesController { harness.controller }

    func outputWindow(l10n: L10n = Fixtures.english) -> SettingsWindowModel {
        harness.addRoutes(Fixtures.loopbackToUsb, Fixtures.usbToHdmi)
        let window = harness.makeWindow(l10n: l10n)
        window.select(.output("usb"))
        return window
    }

    @Test func rowsForTheSelectedOutputReflectTheStoredValues() {
        let window = outputWindow()
        controller.setChannelTrim(1.5, channel: .left, for: "usb")
        controller.setChannelTrim(-12, channel: .center, for: "usb")
        controller.setChannelDelay(2.5, channel: .center, for: "usb")
        controller.setChannelTrim(-4, channel: .left, for: "hdmi")

        let rows = window.calibrationRows

        #expect(rows.map(\.id) == OutputChannel.allCases)
        #expect(rows.map(\.label) == ["L", "R", "C", "LFE", "Ls", "Rs"])
        #expect(rows.map(\.trimDb) == [1.5, 0, -12, 0, 0, 0])
        #expect(rows.map(\.delayMs) == [0, 0, 2.5, 0, 0, 0])
        #expect(rows.map(\.trimText) == ["+1.5 dB", "0.0 dB", "-12.0 dB", "0.0 dB", "0.0 dB", "0.0 dB"])
        #expect(rows[2].delayText == "2.5 ms")
        #expect(rows[2].trimAccessibilityLabel == "Level: center")
        #expect(rows[4].delayAccessibilityLabel == "Delay: left surround")
        #expect(window.canResetCalibration)
    }

    @Test func germanRowsUseTheGermanDecimalSeparatorAndLabels() {
        let window = outputWindow(l10n: Fixtures.german)
        controller.setChannelTrim(1.5, channel: .center, for: "usb")
        controller.setChannelDelay(1.26, channel: .center, for: "usb")

        let center = window.calibrationRows[2]

        #expect(center.trimText == "+1,5 dB")
        #expect(center.delayText == "1,3 ms")
        #expect(center.trimAccessibilityLabel == "Pegel: Center")
        #expect(center.delayAccessibilityLabel == "Verz\u{00F6}gerung: Center")
    }

    @Test func editsGoToTheSelectedOutputAndResetClearsThem() async {
        let window = outputWindow()
        await controller.enable(Fixtures.loopbackToUsb)

        window.setChannelTrim(-2.5, channel: .rightSurround)
        window.setChannelDelay(4.2, channel: .lfe)

        #expect(controller.outputPreferences(for: "usb").channelTrimDb == [0, 0, 0, 0, 0, -2.5])
        #expect(controller.outputPreferences(for: "usb").channelDelayMs == [0, 0, 0, Float(4.2), 0, 0])
        #expect(harness.engine.calibration["usb"] == FakeEngine.Calibration(trimDb: [0, 0, 0, 0, 0, -2.5], delayMs: [0, 0, 0, Float(4.2), 0, 0]))

        window.resetCalibration()

        #expect(window.calibrationRows.allSatisfy { $0.trimDb == 0 && $0.delayMs == 0 })
        #expect(!window.canResetCalibration)
        #expect(harness.engine.calibration["usb"] == FakeEngine.Calibration(trimDb: [0, 0, 0, 0, 0, 0], delayMs: [0, 0, 0, 0, 0, 0]))
    }

    @Test func withoutASelectedOutputTheRowsAreZeroAndEditsDoNothing() {
        harness.addRoutes(Fixtures.loopbackToUsb)
        let window = harness.makeWindow()

        window.setChannelTrim(3, channel: .left)
        window.resetCalibration()

        #expect(window.calibrationRows.map(\.trimDb) == [0, 0, 0, 0, 0, 0])
        #expect(!window.canResetCalibration)
        #expect(controller.outputPreferences(for: "usb").channelTrimDb == [0, 0, 0, 0, 0, 0])
    }

    @Test func calibrationStringsInEnglishAndGerman() {
        let keys: [L10nKey] = [.settingsCalibration, .calibrationLevel, .calibrationDelay, .calibrationReset, .unitMilliseconds]

        #expect(keys.map { Fixtures.english($0) } == ["Speaker calibration", "Level", "Delay", "Reset calibration", "ms"])
        #expect(keys.map { Fixtures.german($0) } == [
            "Lautsprecher-Kalibrierung", "Pegel", "Verz\u{00F6}gerung", "Kalibrierung zur\u{00FC}cksetzen", "ms",
        ])
    }
}
