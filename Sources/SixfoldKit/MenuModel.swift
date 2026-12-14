import Foundation
import Observation

public struct MenuRouteRow: Identifiable, Equatable, Sendable {
    public let id: RouteKey
    public let label: String
    public let status: String
    public let isEnabled: Bool
    /// A route that is on can always be switched off; an off one unless its map does not fit its present devices.
    public let canToggle: Bool
    public let toggleLabel: String
    /// The last route message, else why the route cannot be switched on.
    public let messageText: String?
    /// Shown even while the route runs: same-device channels that may feed back, or an app heard twice.
    public let warningText: String?
    /// The message comes with a button that opens `PrivacySettings.audioCaptureURL` (the App performs it).
    public let opensPrivacySettings: Bool
    /// An app route that keeps playing while another route mutes the same app.
    public let noteText: String?
}

/// The compact menu: one row per route with status and toggle, soak log, autostart, settings and quit.
@Observable
@MainActor
public final class MenuModel {
    public let l10n: L10n
    public let text: DisplayText
    @ObservationIgnored private let controller: RoutesController
    @ObservationIgnored private let autostartModel: AutostartModel

    public init(controller: RoutesController, autostart: AutostartModel, l10n: L10n) {
        self.controller = controller
        autostartModel = autostart
        self.l10n = l10n
        text = DisplayText(l10n: l10n)
    }

    public var rows: [MenuRouteRow] {
        controller.routes.map { route in
            let key = route.key
            let isEnabled = controller.isEnabled(key)
            let label = routeLabel(key)
            let message = controller.routeMessages[key] ?? (isEnabled ? nil : controller.enableBlocker(for: key))
            return MenuRouteRow(
                id: key,
                label: label,
                status: text.routeStatus(
                    isEnabled: isEnabled,
                    stats: controller.stats(for: key),
                    mode: controller.preferences(for: key).mode,
                    appWait: controller.appWait(for: key),
                    startWait: controller.startWait(for: key)
                ),
                isEnabled: isEnabled,
                canToggle: isEnabled || controller.canEnable(key),
                toggleLabel: l10n(.routeToggleFor, label),
                messageText: message.map(describe),
                warningText: RouteNotes.warning(for: key, controller: controller, text: text),
                opensPrivacySettings: message?.opensPrivacySettings ?? false,
                noteText: RouteNotes.mutedByOtherRoute(for: key, controller: controller, text: text)
            )
        }
    }

    public var isEmpty: Bool { controller.routes.isEmpty }
    public var emptyText: String { l10n(.menuEmpty) }
    public var hasRunningRoutes: Bool { controller.hasRunningRoutes }

    public var messageText: String? {
        controller.message.map(describe)
    }

    public var openPrivacySettingsLabel: String { l10n(.openPrivacySettings) }
    public var privacySettingsURL: URL { PrivacySettings.audioCaptureURL }

    public func setEnabled(_ enabled: Bool, for key: RouteKey) async {
        await controller.setEnabled(enabled, for: key)
    }

    public var isSoakLogging: Bool { controller.soakLogURL != nil }

    public var soakLogPath: String? {
        controller.soakLogURL.map { ($0.path as NSString).abbreviatingWithTildeInPath }
    }

    public func setSoakLogging(_ enabled: Bool) {
        controller.setSoakLogging(enabled)
    }

    public var autostart: AutostartRow { text.autostartRow(autostartModel) }

    public func setAutostart(_ on: Bool) {
        autostartModel.setOn(on)
    }

    public func openLoginItems() {
        autostartModel.openSystemSettings()
    }

    public func refreshAutostart() {
        autostartModel.refresh()
    }

    public func shutdown() {
        controller.shutdown()
    }

    private func routeLabel(_ key: RouteKey) -> String {
        text.routeLabel(input: controller.displayName(uid: key.inputUID), output: controller.displayName(uid: key.outputUID))
    }

    private func describe(_ message: StatusMessage) -> String {
        text.message(message, name: controller.displayName)
    }
}
