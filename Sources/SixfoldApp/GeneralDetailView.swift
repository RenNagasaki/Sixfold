import SixfoldKit
import SwiftUI

struct GeneralDetailView: View {
    let model: SettingsWindowModel

    var body: some View {
        Form {
            Section {
                AutostartControls(
                    row: model.autostart,
                    setOn: { model.setAutostart($0) },
                    openLoginItems: { model.openLoginItems() }
                )
                .toggleStyle(.switch)
            }
        }
        .formStyle(.grouped)
        .navigationTitle(model.l10n(.settingsGeneral))
        .onAppear { model.refreshAutostart() }
    }
}

/// The autostart toggle with its hint, the Login Items button and the error; shared by the menu and the General page.
struct AutostartControls: View {
    let row: AutostartRow
    let setOn: @MainActor @Sendable (Bool) -> Void
    let openLoginItems: () -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            Toggle(row.label, isOn: Binding(get: { row.isOn }, set: { setOn($0) }))
                .disabled(!row.canToggle)
                .accessibilityLabel(row.label)
            if let hint = row.hintText {
                HintText(text: hint, color: row.canToggle ? .orange : .secondary)
            }
            if row.opensLoginItems {
                Button(row.openLoginItemsLabel, action: openLoginItems)
                    .controlSize(.small)
                    .accessibilityLabel(row.openLoginItemsLabel)
            }
            if let error = row.errorText {
                HintText(text: error)
            }
        }
    }
}
