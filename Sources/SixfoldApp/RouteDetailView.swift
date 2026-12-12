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
                if model.canEditRoute {
                    SourceKindPicker(model: model, selection: Binding(
                        get: { model.routeSourceKind },
                        set: { model.setRouteSourceKind($0) }
                    ))
                }
                if model.routeSourceKind == .app {
                    appSource
                } else {
                    inputPicker
                }
                outputPicker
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
            if model.showsInputMapEditor {
                Section(l10n(.inputChannels)) {
                    InputMapEditor(model: model)
                        .disabled(!model.canEditRoute)
                }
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
            if model.routeOpensPrivacySettings {
                PrivacySettingsButton(label: model.openPrivacySettingsLabel, url: model.privacySettingsURL)
            }
        }
    }

    @ViewBuilder
    private var appSource: some View {
        if model.canEditRoute, model.canChooseAppSource {
            AppPickerList(
                model: model,
                options: model.routeAppOptions,
                selection: Binding(
                    get: { key.appBundleID },
                    set: { if let bundleID = $0 { model.setRouteApp(bundleID: bundleID) } }
                ),
                choose: { model.setRouteApp(url: $0) }
            )
            if let refusal = model.routeAppRefusal {
                HintText(text: refusal)
            }
        }
        if model.isAppRoute {
            appRouteDetails
        }
    }

    @ViewBuilder
    private var appRouteDetails: some View {
        LabeledContent(l10n(.settingsApp)) {
            HStack(spacing: 6) {
                AppIcon(bundleURL: model.routeAppBundleURL, accessibilityLabel: model.routeAppIconAccessibilityLabel ?? "")
                Text(model.routeAppName ?? "")
            }
        }
        AppOutputPicker(model: model, selection: Binding(
            get: { model.routeAppOutput },
            set: { model.setRouteAppOutput($0) }
        ))
        if let summary = model.tappedDeviceSummary {
            Text(summary)
                .font(.callout)
                .foregroundStyle(.secondary)
                .accessibilityAddTraits(.updatesFrequently)
        }
        if let warning = model.routeDoublePlaybackWarning {
            HintText(text: warning)
        }
        if let note = model.routeMutedByOtherNote {
            HintText(text: note, color: .secondary)
        }
    }

    private var inputPicker: some View {
        Picker(l10n(.inputDevice), selection: Binding(
            get: { key.isApp ? nil : key.inputUID },
            set: { if let uid = $0 { model.setRouteInput(uid: uid) } }
        )) {
            OptionalDeviceOptionsContent(l10n: l10n, options: model.inputOptions, includesNone: key.isApp)
        }
        .accessibilityLabel(l10n(.inputDevice))
        .disabled(!model.canEditRoute)
    }

    private var outputPicker: some View {
        Picker(l10n(.outputDevice), selection: Binding(
            get: { key.outputUID },
            set: { model.setRouteOutput(uid: $0) }
        )) {
            DeviceOptionsContent(options: model.outputOptions)
        }
        .accessibilityLabel(l10n(.outputDevice))
        .disabled(!model.canEditRoute)
    }
}
