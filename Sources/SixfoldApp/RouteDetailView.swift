import SixfoldKit
import SwiftUI

struct RouteDetailView: View {
    let model: SettingsWindowModel
    let key: RouteKey

    private var l10n: L10n { model.l10n }

    var body: some View {
        Form {
            Section {
                header
            }
            Section(l10n(.settingsDevices)) {
                devicePickers
                if let warning = model.routeFeedbackWarning {
                    HintText(text: warning)
                }
                if let note = model.routeLockNote {
                    HintText(text: note, color: .secondary)
                }
            }
            Section(l10n(.settingsRouteOutput)) {
                HStack {
                    Text(model.routeOutputSummary ?? "")
                    Spacer()
                    Button(l10n(.settingsRouteOutputEdit)) { model.selectRouteOutput() }
                        .accessibilityLabel(l10n(.settingsRouteOutputEdit))
                }
            }
            Section(l10n(.inputChannels)) {
                InputMapEditor(model: model)
                    .disabled(!model.canEditRoute)
            }
            Section(l10n(.mode)) {
                ModeEditor(model: model)
            }
            Section(l10n(.intensity)) {
                IntensityEditor(model: model)
            }
            Section(l10n(.settingsRouteLevels)) {
                MeterStrip(rows: model.routeMeterRows)
            }
            Section(l10n(.diagnostics)) {
                CounterGrid(rows: model.routeCounters)
            }
            Section {
                Button(l10n(.settingsRemoveRoute), role: .destructive) {
                    model.removeRoute(key)
                }
                .accessibilityLabel(l10n(.settingsRemoveRoute))
            }
        }
        .formStyle(.grouped)
        .navigationTitle(model.routeTitle ?? l10n(.settingsTitle))
    }

    private var header: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack {
                Text(model.routeTitle ?? "").font(.headline)
                Spacer()
                Toggle(l10n(.routeToggle), isOn: Binding(
                    get: { model.isRouteEnabled },
                    set: { enabled in Task { await model.setRouteEnabled(enabled) } }
                ))
                .labelsHidden()
                .toggleStyle(.switch)
                .disabled(!model.canToggleRoute)
                .accessibilityLabel(l10n(.routeToggle))
            }
            Text(model.routeStatusText)
                .font(.callout)
                .foregroundStyle(.secondary)
                .accessibilityAddTraits(.updatesFrequently)
            if let message = model.routeMessageText {
                HintText(text: message)
            }
        }
    }

    private var devicePickers: some View {
        Group {
            Picker(l10n(.inputDevice), selection: Binding(
                get: { key.inputUID },
                set: { model.setRouteInput(uid: $0) }
            )) {
                DeviceOptionsContent(options: model.inputOptions)
            }
            .accessibilityLabel(l10n(.inputDevice))
            Picker(l10n(.outputDevice), selection: Binding(
                get: { key.outputUID },
                set: { model.setRouteOutput(uid: $0) }
            )) {
                DeviceOptionsContent(options: model.outputOptions)
            }
            .accessibilityLabel(l10n(.outputDevice))
        }
        .disabled(!model.canEditRoute)
    }
}
