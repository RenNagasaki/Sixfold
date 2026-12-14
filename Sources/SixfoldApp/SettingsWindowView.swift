import SixfoldKit
import SwiftUI

struct SettingsWindowView: View {
    let model: SettingsWindowModel
    let presenter: SettingsWindowPresenter

    @Environment(\.dismissWindow) private var dismissWindow
    @State private var isAddingRoute = false

    private var l10n: L10n { model.l10n }

    var body: some View {
        NavigationSplitView {
            sidebar
                .navigationSplitViewColumnWidth(min: 220, ideal: 260)
        } detail: {
            detail
        }
        .frame(minWidth: 680, minHeight: 480)
        .sheet(isPresented: $isAddingRoute) {
            AddRouteView(model: model, isPresented: $isAddingRoute)
        }
        .onAppear {
            guard presenter.wasRequested else {
                dismissWindow(id: SettingsWindowPresenter.windowID)
                return
            }
            model.setVisible(true)
        }
        .onDisappear { model.setVisible(false) }
    }

    private var sidebar: some View {
        List(selection: Binding(
            get: { model.selection },
            set: { model.select($0) }
        )) {
            Label(l10n(.settingsGeneral), systemImage: "gearshape")
                .tag(SettingsSelection.general)
            Section(l10n(.settingsRoutes)) {
                ForEach(model.routeItems) { item in
                    SidebarRow(item: item)
                        .tag(item.id)
                        .contextMenu {
                            if case .route(let key) = item.id {
                                Button(l10n(.settingsRemoveRoute), role: .destructive) {
                                    model.removeRoute(key)
                                }
                            }
                        }
                }
            }
            if !model.outputItems.isEmpty {
                Section(l10n(.settingsOutputs)) {
                    ForEach(model.outputItems) { item in
                        SidebarRow(item: item).tag(item.id)
                    }
                }
            }
        }
        .onDeleteCommand { model.removeSelectedRoute() }
        .toolbar {
            ToolbarItem {
                Button {
                    isAddingRoute = true
                } label: {
                    Label(l10n(.settingsAddRoute), systemImage: "plus")
                }
                .help(l10n(.settingsAddRoute))
                .accessibilityLabel(l10n(.settingsAddRoute))
            }
        }
    }

    @ViewBuilder
    private var detail: some View {
        VStack(alignment: .leading, spacing: 0) {
            if let message = model.messageText {
                MessageBanner(text: message)
                    .padding([.horizontal, .top], 16)
            }
            if model.selection == .general {
                GeneralDetailView(model: model)
            } else if let key = model.selectedRouteKey {
                RouteDetailView(model: model, key: key)
            } else if model.selectedOutputUID != nil {
                OutputDetailView(model: model)
            } else {
                emptyDetail
            }
        }
    }

    private var emptyDetail: some View {
        VStack(spacing: 12) {
            Text(model.hasRoutes ? l10n(.settingsNoSelection) : l10n(.settingsNoRoutes))
                .foregroundStyle(.secondary)
                .multilineTextAlignment(.center)
            if !model.hasRoutes {
                Button(l10n(.settingsAddRoute)) { isAddingRoute = true }
            }
        }
        .padding(24)
        .frame(maxWidth: .infinity, maxHeight: .infinity)
        .navigationTitle(l10n(.settingsTitle))
    }
}

private struct SidebarRow: View {
    let item: SidebarItem

    var body: some View {
        HStack(spacing: 8) {
            Image(systemName: item.isActive ? "circle.fill" : "circle")
                .font(.system(size: 7))
                .foregroundStyle(item.isActive ? Color.green : Color.secondary)
                .accessibilityHidden(true)
            VStack(alignment: .leading, spacing: 2) {
                Text(item.title).lineLimit(1)
                Text(item.subtitle).font(.caption).foregroundStyle(.secondary).lineLimit(2)
            }
        }
        .accessibilityElement(children: .combine)
    }
}

private struct AddRouteView: View {
    let model: SettingsWindowModel
    @Binding var isPresented: Bool

    private var l10n: L10n { model.l10n }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            Text(l10n(.settingsAddRoute)).font(.headline)
            sourcePicker
            Form {
                if model.newRouteSourceKind == .app {
                    AppOutputPicker(model: model, selection: Binding(
                        get: { model.newRouteAppOutput },
                        set: { model.newRouteAppOutput = $0 }
                    ))
                } else {
                    Picker(l10n(.inputDevice), selection: Binding(
                        get: { model.newRouteInputUID },
                        set: { model.newRouteInputUID = $0 }
                    )) {
                        OptionalDeviceOptionsContent(l10n: l10n, options: model.inputOptions)
                    }
                    .accessibilityLabel(l10n(.inputDevice))
                }
                Picker(l10n(.outputDevice), selection: Binding(
                    get: { model.newRouteOutputUID },
                    set: { model.newRouteOutputUID = $0 }
                )) {
                    OptionalDeviceOptionsContent(l10n: l10n, options: model.outputOptions)
                }
                .accessibilityLabel(l10n(.outputDevice))
            }
            .formStyle(.columns)
            if let message = model.addRouteProblemText ?? model.messageText {
                MessageBanner(text: message)
            } else if let warning = model.addRouteWarningText {
                HintText(text: warning)
            }
            HStack {
                Spacer()
                Button(l10n(.settingsCancel), role: .cancel) {
                    model.resetAddRouteDraft()
                    isPresented = false
                }
                .keyboardShortcut(.cancelAction)
                Button(l10n(.settingsAdd)) {
                    if model.addRoute() {
                        isPresented = false
                    }
                }
                .keyboardShortcut(.defaultAction)
                .disabled(!model.canAddRoute)
            }
        }
        .padding(20)
        .frame(width: 460)
        .onAppear { model.resetAddRouteDraft() }
    }

    @ViewBuilder
    private var sourcePicker: some View {
        SourceKindPicker(model: model, selection: Binding(
            get: { model.newRouteSourceKind },
            set: { model.newRouteSourceKind = $0 }
        ))
        if model.newRouteSourceKind == .app, model.canChooseAppSource {
            AppPickerList(
                model: model,
                options: model.appOptions,
                selection: Binding(
                    get: { model.newRouteAppBundleID },
                    set: { if let bundleID = $0 { model.selectApp(bundleID: bundleID) } }
                ),
                choose: { model.selectApp(url: $0) }
            )
        }
    }
}
