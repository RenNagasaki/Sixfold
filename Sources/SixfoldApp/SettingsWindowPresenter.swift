import AppKit
import SwiftUI

/// Opens the settings window on request and tells the window whether it was requested.
@MainActor
final class SettingsWindowPresenter {
    static let windowID = "settings"

    // macOS 14 may open or restore the window at launch; the window closes itself unless it was requested.
    private(set) var wasRequested = false

    func open(with openWindow: OpenWindowAction) {
        wasRequested = true
        openWindow(id: Self.windowID)
        // A menu bar agent app is not active, so its new window would stay behind the frontmost app.
        NSApp.activate()
    }
}

/// Owns the composition so that every termination, logout included, shuts the routes down.
@MainActor
final class AppDelegate: NSObject, NSApplicationDelegate {
    let app = AppComposition()

    func applicationWillTerminate(_ notification: Notification) {
        app.shutdown()
    }

    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool {
        false
    }
}
