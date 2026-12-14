import Foundation
import SixfoldKit
import Testing

@MainActor
@Suite struct MenuModelTests {
    let harness = Harness()

    var controller: RoutesController { harness.controller }

    @Test func emptyStateWithoutRoutes() {
        let menu = harness.makeMenu()
        let german = harness.makeMenu(l10n: Fixtures.german)

        #expect(menu.isEmpty)
        #expect(menu.rows.isEmpty)
        #expect(menu.emptyText == "No routes yet. Add one in Settings.")
        #expect(german.emptyText == "Noch keine Routen. F\u{00FC}ge in den Einstellungen eine hinzu.")
    }

    @Test func rowsListEveryRouteInOrderWithLabelAndOffStatus() {
        harness.addRoutes(Fixtures.usbToHdmi, Fixtures.loopbackToUsb, Fixtures.usbToUsb)
        let menu = harness.makeMenu()

        #expect(menu.rows.map(\.id) == [Fixtures.usbToHdmi, Fixtures.loopbackToUsb, Fixtures.usbToUsb])
        #expect(menu.rows.map(\.label) == ["USB Interface -> HDMI", "Loopback 6ch -> USB Interface", "USB Interface -> USB Interface"])
        #expect(menu.rows.map(\.status) == ["Off", "Off", "Off"])
        #expect(menu.rows.map(\.canToggle) == [true, true, true])
        #expect(menu.rows[0].toggleLabel == "Switch USB Interface -> HDMI on or off")
        #expect(menu.rows.map(\.messageText) == [nil, nil, nil])
    }

    @Test func aDisconnectedDeviceKeepsItsLastNameAndShowsTheHintButTheToggleStillSwitchesOn() {
        harness.addRoutes(Fixtures.loopbackToUsb)
        controller.refreshDevices([Fixtures.loopback])
        let menu = harness.makeMenu()

        #expect(menu.rows[0].label == "Loopback 6ch -> USB Interface")
        #expect(menu.rows[0].canToggle)
        #expect(menu.rows[0].messageText == "The selected device is not available. Connect it or choose another device.")
    }

    @Test func runningRowShowsFormatModeAndSettingInEnglishAndGerman() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        controller.setMode(.passthrough, for: Fixtures.loopbackToUsb)
        await controller.enable(Fixtures.loopbackToUsb)
        harness.engine.setState(.running, for: Fixtures.loopbackToUsb) {
            $0.inputFormat = .surround51
            $0.activeMode = .passthrough
        }

        harness.tick(seconds: 1)

        #expect(harness.makeMenu().rows[0].status == "Input: 5.1 - Passthrough (manual)")
        #expect(harness.makeMenu(l10n: Fixtures.german).rows[0].status == "Eingang: 5.1 - Durchleitung (manuell)")
        #expect(harness.makeMenu().rows[0].isEnabled)
        #expect(harness.makeMenu().hasRunningRoutes)
    }

    @Test func primingRowRightAfterEnableShowsNoSignalNotOldStats() async {
        harness.addRoutes(Fixtures.loopbackToUsb)

        await controller.enable(Fixtures.loopbackToUsb)

        #expect(harness.makeMenu().rows[0].status == "Input: No signal - Upmix (auto)")
    }

    @Test(arguments: [
        (RouteState.waitingDevice, Optional(RouteInterruption.deviceLost), Optional(EngineError.deviceStartFailed),
         "Waiting for device (device could not be started)",
         "Wartet auf Ger\u{00E4}t (Ger\u{00E4}t konnte nicht gestartet werden)"),
        (.waitingDevice, .deviceLost, nil, "Waiting for device (device disconnected)", "Wartet auf Ger\u{00E4}t (Ger\u{00E4}t getrennt)"),
        (.waitingFormat, .formatChanged, nil,
         "Waiting for a supported format (sample rate or format changed)",
         "Wartet auf ein unterst\u{00FC}tztes Format (Abtastrate oder Format ge\u{00E4}ndert)"),
        (.waitingFormat, nil, .formatUnsupported,
         "Waiting for a supported format (format not supported)",
         "Wartet auf ein unterst\u{00FC}tztes Format (Format nicht unterst\u{00FC}tzt)"),
        (.waitingDevice, nil, nil, "Waiting for device", "Wartet auf Ger\u{00E4}t"),
        (.waitingDevice, nil, .unknown(77), "Waiting for device (error 77)", "Wartet auf Ger\u{00E4}t (Fehler 77)"),
        (.idle, nil, nil, "Not running", "Nicht aktiv"),
    ])
    func waitingRowsShowTheStateWithTheReason(
        state: RouteState, interruption: RouteInterruption?, error: EngineError?, english: String, german: String
    ) async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        await controller.enable(Fixtures.loopbackToUsb)
        harness.engine.setState(state, for: Fixtures.loopbackToUsb) {
            $0.lastInterruption = interruption
            $0.lastError = error
        }

        harness.tick(seconds: 1)

        #expect(harness.makeMenu().rows[0].status == english)
        #expect(harness.makeMenu(l10n: Fixtures.german).rows[0].status == german)
        #expect(harness.makeMenu().rows[0].isEnabled)
        #expect(harness.makeMenu().rows[0].canToggle)
    }

    @Test func toggleEnablesAndDisablesTheRoute() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        let menu = harness.makeMenu()

        await menu.setEnabled(true, for: Fixtures.loopbackToUsb)
        #expect(menu.rows[0].isEnabled)
        #expect(harness.engine.routes.count == 1)

        await menu.setEnabled(false, for: Fixtures.loopbackToUsb)
        #expect(!menu.rows[0].isEnabled)
        #expect(menu.rows[0].status == "Off")
        #expect(harness.engine.routes.isEmpty)
    }

    @Test(arguments: [
        (EngineError.deviceNotFound, "The device was not found or is no longer available."),
        (.channelOutOfRange, "The selected channels do not exist on the device."),
        (.formatUnsupported, "The device format is not supported. Set the device to 32-bit float in Audio MIDI Setup."),
        (.deviceStartFailed, "The audio device could not be started. Check that no other app uses it exclusively, then try again."),
        (.alreadyRunning, "Upmix is already running."),
        (.notRunning, "Upmix is not running."),
        (.invalidArgument, "A setting is out of range."),
        (.tooManyRoutes, "This output device already has the most routes it takes."),
        (.routeNotFound, "The engine no longer knows this route."),
        (.duplicateRoute, "A route with this input and output already runs."),
        (.outputMapConflict, "Another route on this output uses a different output channel assignment."),
        (.notImplemented, "This function is not available in this build."),
        (.unknown(42), "The engine reported an unexpected error (code 42)."),
    ])
    func engineErrorOnEnableShowsTheLocalizedMessageInTheRow(error: EngineError, expected: String) async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        harness.engine.addError = error
        let menu = harness.makeMenu()

        await menu.setEnabled(true, for: Fixtures.loopbackToUsb)

        #expect(menu.rows[0].messageText == expected)
        #expect(menu.rows[0].isEnabled)
        #expect(menu.rows[0].status == "Waiting")
    }

    @Test func mapProblemOnEnableShowsTheHintInEnglishAndGerman() async {
        harness.addRoutes(Fixtures.loopbackToUsb)
        controller.setInputMap(InputChannelMap(channels: [0, 1, nil, 7, nil, nil, nil, nil])!, for: Fixtures.loopbackToUsb)

        await controller.enable(Fixtures.loopbackToUsb)

        #expect(harness.engine.addCalls.isEmpty)
        #expect(harness.makeMenu().rows[0].messageText == "Input channel 8 for LFE does not exist on this device; it has 6 input channels.")
        #expect(harness.makeMenu(l10n: Fixtures.german).rows[0].messageText
            == "Eingangskanal 8 f\u{00FC}r LFE gibt es auf diesem Ger\u{00E4}t nicht; es hat 6 Eingangskan\u{00E4}le.")
    }

    @Test func settingsErrorsUseDeviceNames() {
        harness.addRoutes(Fixtures.loopbackToUsb, Fixtures.loopbackToUsb)

        #expect(harness.makeMenu().messageText == "A route from Loopback 6ch to USB Interface already exists.")
        #expect(harness.makeMenu(l10n: Fixtures.german).messageText == "Eine Route von Loopback 6ch nach USB Interface gibt es bereits.")
    }

    @Test func tooManyRoutesMessageNamesTheOutputAndTheLimit() {
        for index in 0..<9 {
            controller.addRoute(inputUID: "in\(index)", outputUID: "hdmi")
        }

        #expect(harness.makeMenu().messageText == "HDMI already has 8 routes, the most one output takes.")
    }

    @Test func soakLogThroughTheMenuWritesOneRowPerEnabledRoutePerInterval() async throws {
        harness.addRoutes(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi, Fixtures.loopbackToUsb)
        await harness.enable(Fixtures.loopbackToHdmi, Fixtures.usbToHdmi)
        harness.engine.setState(.running, for: Fixtures.loopbackToHdmi)
        harness.engine.setState(.waitingDevice, for: Fixtures.usbToHdmi)
        let menu = harness.makeMenu()

        harness.tick(seconds: 1)
        menu.setSoakLogging(true)
        harness.tick(seconds: 10)
        let url = try #require(controller.soakLogURL)
        let lines = try String(contentsOf: url, encoding: .utf8).split(separator: "\n").map(String.init)

        #expect(menu.isSoakLogging)
        #expect(menu.soakLogPath?.hasSuffix("soak-20261209-100001Z.csv") == true)
        #expect(lines.count == 5)
        #expect(lines.dropFirst().map { $0.prefix(56) } == [
            "\"loopback\",\"hdmi\",2026-12-09T10:00:01Z,running,0.0,0.0,0",
            "\"usb\",\"hdmi\",2026-12-09T10:00:01Z,waiting_device,0.0,0.0",
            "\"loopback\",\"hdmi\",2026-12-09T10:00:11Z,running,0.0,0.0,0",
            "\"usb\",\"hdmi\",2026-12-09T10:00:11Z,waiting_device,0.0,0.0",
        ])

        menu.setSoakLogging(false)
        #expect(!menu.isSoakLogging)
    }

    @Test func soakLogFailureShowsTheMessage() throws {
        let blocker = harness.environment.directory
        try FileManager.default.createDirectory(at: blocker.deletingLastPathComponent(), withIntermediateDirectories: true)
        try Data().write(to: blocker)
        let menu = harness.makeMenu()

        menu.setSoakLogging(true)

        #expect(!menu.isSoakLogging)
        #expect(menu.messageText == "The soak log could not be written.")
    }

    @Test func shutdownThroughTheMenuRemovesEveryRoute() async {
        harness.addRoutes(Fixtures.loopbackToHdmi, Fixtures.usbToUsb)
        await harness.enable(Fixtures.loopbackToHdmi, Fixtures.usbToUsb)

        harness.makeMenu().shutdown()

        #expect(harness.engine.routes.isEmpty)
        #expect(harness.engine.removeCalls.count == 2)
        #expect(!harness.makeMenu().hasRunningRoutes)
    }
}

@MainActor
@Suite struct MenuAutostartTests {
    let harness = Harness()

    @Test func offAndToggleableWhileNotRegistered() {
        let row = harness.makeMenu().autostart

        #expect(row.label == "Open at login")
        #expect(!row.isOn)
        #expect(row.canToggle)
        #expect(row.hintText == nil)
        #expect(!row.opensLoginItems)
        #expect(row.errorText == nil)
    }

    @Test func enabledShowsOnWithoutHint() {
        harness.loginItem.status = .enabled
        let menu = harness.makeMenu()
        menu.refreshAutostart()

        #expect(menu.autostart.isOn)
        #expect(menu.autostart.hintText == nil)
        #expect(!menu.autostart.opensLoginItems)
    }

    @Test func requiresApprovalShowsOnWithHintAndLoginItemsButton() {
        harness.loginItem.status = .requiresApproval
        let menu = harness.makeMenu()
        menu.refreshAutostart()

        #expect(menu.autostart.isOn)
        #expect(menu.autostart.hintText == "Allow Sixfold in System Settings > General > Login Items.")
        #expect(menu.autostart.opensLoginItems)
        #expect(menu.autostart.openLoginItemsLabel == "Open Login Items")

        menu.openLoginItems()
        #expect(harness.loginItem.settingsOpened == 1)
    }

    @Test func unavailableDisablesTheToggleWithItsText() {
        harness.loginItem.status = .unavailable
        let menu = harness.makeMenu()
        let german = harness.makeMenu(l10n: Fixtures.german)
        menu.refreshAutostart()

        #expect(!menu.autostart.canToggle)
        #expect(!menu.autostart.isOn)
        #expect(menu.autostart.hintText == "Open at login is not available for this copy of Sixfold.")
        #expect(german.autostart.hintText == "Beim Anmelden starten ist f\u{00FC}r diese Kopie von Sixfold nicht verf\u{00FC}gbar.")
        #expect(!menu.autostart.opensLoginItems)
    }

    @Test func togglingOnRegistersOnce() {
        let menu = harness.makeMenu()

        menu.setAutostart(true)

        #expect(harness.loginItem.registerCalls == 1)
        #expect(menu.autostart.isOn)
    }

    @Test func failedRegisterShowsTheErrorAndTheRealStatus() {
        harness.loginItem.registerFails = true
        let menu = harness.makeMenu()

        menu.setAutostart(true)

        #expect(menu.autostart.errorText == "Could not add Sixfold to the login items.")
        #expect(!menu.autostart.isOn)
    }

    @Test func failedUnregisterShowsItsError() {
        harness.loginItem.status = .enabled
        harness.loginItem.unregisterFails = true
        let menu = harness.makeMenu()
        menu.refreshAutostart()

        menu.setAutostart(false)

        #expect(harness.loginItem.unregisterCalls == 1)
        #expect(menu.autostart.errorText == "Could not remove Sixfold from the login items.")
        #expect(menu.autostart.isOn)
    }

    @Test func menuAndWindowShareOneAutostartState() {
        let menu = harness.makeMenu()
        let window = harness.makeWindow()

        window.setAutostart(true)

        #expect(menu.autostart.isOn)
    }
}
