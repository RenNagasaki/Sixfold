import AppKit
import SixfoldKit
import SwiftUI

@main
struct SixfoldApp: App {
    @State private var model: MenuViewModel

    init() {
        let clock = SystemClock()
        let model = MenuViewModel(
            catalog: CoreAudioDeviceCatalog(),
            engine: CoreRouteEngine(),
            permission: AVCaptureMicrophonePermission(),
            settings: UserDefaultsRouteSettingsStore(defaults: .standard),
            soakLogger: CsvSoakLogger(directory: CsvSoakLogger.defaultDirectory, clock: clock),
            meterScheduler: TimerScheduler(),
            statsScheduler: TimerScheduler(),
            clock: clock,
            activity: ProcessActivityGuard(),
            l10n: L10n()
        )
        _model = State(initialValue: model)
        Task { await model.observeCatalogChanges() }
    }

    var body: some Scene {
        MenuBarExtra {
            MenuContentView(model: model) {
                model.shutdown()
                NSApplication.shared.terminate(nil)
            }
        } label: {
            Image(systemName: model.isRouteActive ? "hifispeaker.2.fill" : "hifispeaker.2")
                .accessibilityLabel(model.l10n(.appName))
        }
        .menuBarExtraStyle(.window)
    }
}
