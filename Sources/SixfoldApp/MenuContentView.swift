import AppKit
import SixfoldKit
import SwiftUI

struct MenuContentView: View {
    let model: MenuModel
    let presenter: SettingsWindowPresenter
    let quit: () -> Void

    @Environment(\.openWindow) private var openWindow
    @State private var rowsHeight: CGFloat = 0

    private var l10n: L10n { model.l10n }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(l10n(.appName)).font(.headline)
            if let message = model.messageText {
                MessageBanner(text: message)
            }
            if model.isEmpty {
                Text(model.emptyText)
                    .font(.callout)
                    .foregroundStyle(.secondary)
                    .fixedSize(horizontal: false, vertical: true)
            } else {
                ScrollView(.vertical) {
                    VStack(alignment: .leading, spacing: 10) {
                        ForEach(model.rows) { row in
                            routeRow(row)
                        }
                    }
                    .padding(.trailing, 4)
                    .onGeometryChange(for: CGFloat.self) { $0.size.height } action: { rowsHeight = $0 }
                }
                .frame(height: min(rowsHeight, maxRowsHeight))
            }
            Divider()
            footer
        }
        .padding(14)
        .frame(width: 360)
        .onAppear { model.refreshAutostart() }
    }

    // A MenuBarExtra window never scrolls by itself; header and footer stay visible, the rows scroll.
    private var maxRowsHeight: CGFloat {
        let screen = NSScreen.main?.visibleFrame.height ?? 800
        return max(200, screen - 260)
    }

    private func routeRow(_ row: MenuRouteRow) -> some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack {
                VStack(alignment: .leading, spacing: 2) {
                    Text(row.label)
                    Text(row.status)
                        .font(.caption)
                        .foregroundStyle(.secondary)
                        .accessibilityAddTraits(.updatesFrequently)
                }
                Spacer()
                Toggle(row.toggleLabel, isOn: Binding(
                    get: { row.isEnabled },
                    set: { enabled in Task { await model.setEnabled(enabled, for: row.id) } }
                ))
                .labelsHidden()
                .toggleStyle(.switch)
                .disabled(!row.canToggle)
                .accessibilityLabel(row.toggleLabel)
            }
            if let message = row.messageText {
                HintText(text: message)
            }
            if row.opensPrivacySettings {
                PrivacySettingsButton(label: model.openPrivacySettingsLabel, url: model.privacySettingsURL)
            }
            if let warning = row.warningText {
                HintText(text: warning)
            }
            if let note = row.noteText {
                HintText(text: note, color: .secondary)
            }
        }
    }

    private var footer: some View {
        VStack(alignment: .leading, spacing: 6) {
            Toggle(l10n(.soakLog), isOn: Binding(
                get: { model.isSoakLogging },
                set: { model.setSoakLogging($0) }
            ))
            .toggleStyle(.checkbox)
            .accessibilityLabel(l10n(.soakLog))
            if let path = model.soakLogPath {
                Text(l10n(.soakLogFile, path))
                    .font(.caption)
                    .foregroundStyle(.secondary)
                    .textSelection(.enabled)
                    .lineLimit(2)
                    .truncationMode(.middle)
            }
            AutostartControls(
                row: model.autostart,
                setOn: { model.setAutostart($0) },
                openLoginItems: { model.openLoginItems() }
            )
            .toggleStyle(.checkbox)
            HStack {
                Button(l10n(.menuSettings)) { presenter.open(with: openWindow) }
                    .keyboardShortcut(",")
                    .accessibilityLabel(l10n(.menuSettings))
                Spacer()
                Button(l10n(.quit), action: quit)
                    .keyboardShortcut("q")
                    .accessibilityLabel(l10n(.quit))
            }
        }
    }
}
