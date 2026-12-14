import AppKit
import SixfoldKit
import SwiftUI

// SceneBuilder has no `if #available`, so the macOS 15 launch modifiers need their own App type.
@main
enum SixfoldMain {
    static func main() {
        if #available(macOS 15, *) {
            SixfoldApp.main()
        } else {
            LegacySixfoldApp.main()
        }
    }
}

@available(macOS 15, *)
struct SixfoldApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) private var appDelegate

    var body: some Scene {
        AppScenes(
            app: appDelegate.app,
            settingsWindow: appDelegate.app.settingsWindow()
                .defaultLaunchBehavior(.suppressed)
                .restorationBehavior(.disabled)
        )
    }
}

struct LegacySixfoldApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) private var appDelegate

    var body: some Scene {
        AppScenes(app: appDelegate.app, settingsWindow: appDelegate.app.settingsWindow())
    }
}

@MainActor
final class AppComposition {
    let menu: MenuModel
    let settings: SettingsWindowModel
    let presenter = SettingsWindowPresenter()
    private let controller: RoutesController

    init() {
        let clock = SystemClock()
        let l10n = L10n()
        let (appCatalog, tapSystem) = Self.appCaptureServices()
        let controller = RoutesController(
            engine: CoreRouteEngine(),
            catalog: CoreAudioDeviceCatalog(),
            permission: AVCaptureMicrophonePermission(),
            store: UserDefaultsSettingsStore(defaults: .standard),
            soakLogger: CsvSoakLogger(directory: CsvSoakLogger.defaultDirectory, clock: clock),
            statsScheduler: TimerScheduler(),
            meterScheduler: TimerScheduler(),
            clock: clock,
            activity: ProcessActivityGuard(),
            appCatalog: appCatalog,
            tapManager: CoreProcessTapManager(
                catalog: appCatalog,
                tapSystem: tapSystem,
                scheduler: DispatchOneShotScheduler(),
                clock: clock
            ),
            retryScheduler: TimerScheduler()
        )
        let autostart = AutostartModel(loginItem: ServiceManagementLoginItem())
        self.controller = controller
        menu = MenuModel(controller: controller, autostart: autostart, l10n: l10n)
        settings = SettingsWindowModel(controller: controller, autostart: autostart, l10n: l10n)
        controller.start()
        Task { await controller.observeCatalogChanges() }
    }

    func shutdown() {
        controller.shutdown()
    }

    private static func appCaptureServices() -> (AppProcessCatalog, ProcessTapSystem) {
        if #available(macOS 14.4, *) {
            return (CoreAudioAppProcessCatalog(), CoreAudioProcessTapSystem())
        }
        return (UnavailableAppProcessCatalog(), UnavailableProcessTapSystem())
    }

    func settingsWindow() -> some Scene {
        Window(settings.l10n(.settingsTitle), id: SettingsWindowPresenter.windowID) {
            SettingsWindowView(model: self.settings, presenter: self.presenter)
        }
        .defaultSize(width: 860, height: 680)
    }
}

struct AppScenes<SettingsWindow: Scene>: Scene {
    let app: AppComposition
    let settingsWindow: SettingsWindow

    // The menu bar extra comes first so that the window is not the primary scene opened at launch.
    var body: some Scene {
        MenuBarExtra {
            MenuContentView(model: app.menu, presenter: app.presenter) {
                app.menu.shutdown()
                NSApplication.shared.terminate(nil)
            }
        } label: {
            Image(systemName: app.menu.hasRunningRoutes ? "hifispeaker.2.fill" : "hifispeaker.2")
                .accessibilityLabel(app.menu.l10n(.appName))
        }
        .menuBarExtraStyle(.window)

        settingsWindow
    }
}
