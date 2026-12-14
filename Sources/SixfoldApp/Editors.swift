import AppKit
import SixfoldKit
import SwiftUI
import UniformTypeIdentifiers

struct HintText: View {
    let text: String
    var color: Color = .orange

    var body: some View {
        Text(text)
            .font(.caption)
            .foregroundStyle(color)
            .fixedSize(horizontal: false, vertical: true)
    }
}

struct MessageBanner: View {
    let text: String

    var body: some View {
        Label(text, systemImage: "exclamationmark.triangle")
            .font(.callout)
            .foregroundStyle(.orange)
            .fixedSize(horizontal: false, vertical: true)
    }
}

struct AppIcon: View {
    let bundleURL: URL?
    let accessibilityLabel: String
    var size: CGFloat = 20

    var body: some View {
        Image(nsImage: bundleURL.map { NSWorkspace.shared.icon(forFile: $0.path) } ?? NSWorkspace.shared.icon(for: .application))
            .resizable()
            .frame(width: size, height: size)
            .accessibilityLabel(accessibilityLabel)
    }
}

struct PrivacySettingsButton: View {
    let label: String
    let url: URL

    var body: some View {
        Button(label) { NSWorkspace.shared.open(url) }
            .controlSize(.small)
            .accessibilityLabel(label)
    }
}

struct AppOutputPicker: View {
    let model: SettingsWindowModel
    let selection: Binding<AppOutputBehavior>

    var body: some View {
        Picker(model.l10n(.appOutput), selection: selection) {
            ForEach(model.appOutputOptions, id: \.self) { behavior in
                Text(model.appOutputLabel(behavior)).tag(behavior)
            }
        }
        .accessibilityLabel(model.l10n(.appOutput))
    }
}

struct SourceKindPicker: View {
    let model: SettingsWindowModel
    let selection: Binding<RouteSourceKind>

    var body: some View {
        Picker(model.l10n(.settingsSource), selection: selection) {
            ForEach(model.sourceKinds, id: \.self) { kind in
                Text(model.sourceKindLabel(kind))
                    .tag(kind)
                    .selectionDisabled(kind == .app && !model.canChooseAppSource)
            }
        }
        .pickerStyle(.segmented)
        .accessibilityLabel(model.l10n(.settingsSource))
        if let note = model.appSourceNote {
            HintText(text: note, color: .secondary)
        }
    }
}

struct AppPickerList: View {
    let model: SettingsWindowModel
    let options: [AppOption]
    let selection: Binding<String?>
    let choose: (URL) -> Void

    private var l10n: L10n { model.l10n }

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            List(selection: selection) {
                ForEach(options) { option in
                    HStack(spacing: 8) {
                        AppIcon(bundleURL: option.bundleURL, accessibilityLabel: option.iconAccessibilityLabel)
                        Text(option.name).lineLimit(1)
                        Spacer()
                        if option.isPlaying {
                            Image(systemName: "speaker.wave.2.fill")
                                .foregroundStyle(.secondary)
                                .help(l10n(.appPlaying))
                                .accessibilityLabel(l10n(.appPlaying))
                        }
                    }
                    .tag(option.id)
                }
            }
            .listStyle(.bordered)
            .frame(height: 180)
            .accessibilityLabel(l10n(.settingsApp))
            Button(model.chooseAppLabel, action: openPanel)
                .accessibilityLabel(model.chooseAppLabel)
        }
    }

    private func openPanel() {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.application]
        panel.directoryURL = URL(fileURLWithPath: "/Applications", isDirectory: true)
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        panel.message = model.openPanelMessage
        panel.prompt = model.openPanelPrompt
        guard panel.runModal() == .OK, let url = panel.url else { return }
        choose(url)
    }
}

struct DeviceOptionsContent: View {
    let options: [DeviceOption]

    var body: some View {
        ForEach(options) { option in
            Text(option.name).tag(option.id)
        }
    }
}

struct OptionalDeviceOptionsContent: View {
    let l10n: L10n
    let options: [DeviceOption]
    var includesNone = true

    var body: some View {
        if includesNone {
            Text(l10n(.deviceNone)).tag(String?.none)
        }
        ForEach(options) { option in
            Text(option.name).tag(Optional(option.id))
        }
    }
}

struct InputMapEditor: View {
    let model: SettingsWindowModel

    private var l10n: L10n { model.l10n }

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack {
                Text(l10n(.inputChannels))
                Spacer()
                Text(l10n(.outputStartingAt)).foregroundStyle(.secondary)
                Picker(l10n(.inputFirstChannel), selection: Binding(
                    get: { model.inputContiguousStart },
                    set: { if let first = $0 { model.setFirstInputChannel(first) } }
                )) {
                    Text(l10n(.outputMapCustom)).tag(UInt32?.none)
                    ForEach(model.inputFirstChannelOptions, id: \.self) { first in
                        Text(model.channelLabel(first)).tag(Optional(first))
                    }
                }
                .labelsHidden()
                .fixedSize()
                .accessibilityLabel(l10n(.inputFirstChannel))
            }
            DisclosureGroup(l10n(.outputAssign)) {
                Grid(alignment: .leading, horizontalSpacing: 8, verticalSpacing: 4) {
                    ForEach(Array(stride(from: 0, to: InputRole.allCases.count, by: 2)), id: \.self) { first in
                        GridRow { pickers(InputRole.allCases[first..<first + 2]) }
                    }
                }
                .padding(.top, 4)
            }
            if let hint = model.inputMapHint, hint != model.messageText {
                HintText(text: hint)
            }
        }
    }

    @ViewBuilder
    private func pickers(_ roles: ArraySlice<InputRole>) -> some View {
        ForEach(roles) { role in
            Text(model.shortName(role)).foregroundStyle(.secondary)
            Picker(model.inputChannelLabel(role), selection: Binding(
                get: { model.inputMap[role] },
                set: { model.setInputChannel(role, to: $0) }
            )) {
                if !role.isRequired {
                    Text(l10n(.inputNotUsed)).tag(UInt32?.none)
                }
                ForEach(model.inputChannelOptions, id: \.self) { channel in
                    Text(model.channelLabel(channel)).tag(Optional(channel))
                }
            }
            .labelsHidden()
            .fixedSize()
            .accessibilityLabel(model.inputChannelLabel(role))
        }
    }
}

struct OutputMapEditor: View {
    let model: SettingsWindowModel

    private var l10n: L10n { model.l10n }

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack {
                Text(l10n(.outputChannels))
                Spacer()
                Text(l10n(.outputStartingAt)).foregroundStyle(.secondary)
                Picker(l10n(.outputFirstChannel), selection: Binding(
                    get: { model.outputContiguousStart },
                    set: { if let first = $0 { model.setFirstOutputChannel(first) } }
                )) {
                    Text(l10n(.outputMapCustom)).tag(UInt32?.none)
                    ForEach(model.firstChannelOptions, id: \.self) { first in
                        Text(model.channelLabel(first)).tag(Optional(first))
                    }
                }
                .labelsHidden()
                .fixedSize()
                .accessibilityLabel(l10n(.outputFirstChannel))
            }
            DisclosureGroup(l10n(.outputAssign)) {
                Grid(alignment: .leading, horizontalSpacing: 8, verticalSpacing: 4) {
                    GridRow { pickers(OutputChannel.allCases.prefix(3)) }
                    GridRow { pickers(OutputChannel.allCases.suffix(3)) }
                }
                .padding(.top, 4)
            }
            if let hint = model.outputMapHint, hint != model.messageText {
                HintText(text: hint)
            }
        }
    }

    @ViewBuilder
    private func pickers(_ channels: ArraySlice<OutputChannel>) -> some View {
        ForEach(channels) { channel in
            Text(model.shortName(channel)).foregroundStyle(.secondary)
            Picker(model.outputChannelLabel(channel), selection: Binding(
                get: { model.outputMap[channel] },
                set: { model.setOutputChannel(channel, to: $0) }
            )) {
                ForEach(model.outputChannelOptions, id: \.self) { deviceChannel in
                    Text(model.channelLabel(deviceChannel)).tag(deviceChannel)
                }
            }
            .labelsHidden()
            .fixedSize()
            .accessibilityLabel(model.outputChannelLabel(channel))
        }
    }
}

struct ModeEditor: View {
    let model: SettingsWindowModel

    private var l10n: L10n { model.l10n }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Picker(l10n(.mode), selection: Binding(
                get: { model.mode },
                set: { model.setMode($0) }
            )) {
                ForEach(RouteMode.allCases) { mode in
                    Text(model.modeLabel(mode)).tag(mode)
                }
            }
            .pickerStyle(.segmented)
            .accessibilityLabel(l10n(.mode))
            Stepper(value: Binding(
                get: { Double(model.detectHold) },
                set: { model.setDetectHold(Float($0)) }
            ), in: Self.holdRange, step: 1) {
                Text(l10n(.formatLabeled, l10n(.detectHold), model.detectHoldText))
            }
            .accessibilityLabel(l10n(.detectHold))
            .accessibilityValue(model.detectHoldText)
        }
    }

    private static let holdRange = Double(RoutePreferences.detectHoldRange.lowerBound)...Double(RoutePreferences.detectHoldRange.upperBound)
}

struct IntensityEditor: View {
    let model: SettingsWindowModel

    private var l10n: L10n { model.l10n }

    var body: some View {
        HStack {
            Text(l10n(.intensitySubtle)).font(.caption).foregroundStyle(.secondary)
            Slider(value: Binding(
                get: { Double(model.intensity) },
                set: { model.setIntensity(Float($0)) }
            ), in: Double(RoutePreferences.intensityRange.lowerBound)...Double(RoutePreferences.intensityRange.upperBound))
            .accessibilityLabel(l10n(.intensity))
            .accessibilityValue(model.intensityText)
            Text(l10n(.intensityEnveloping)).font(.caption).foregroundStyle(.secondary)
        }
    }
}

struct BassManagementEditor: View {
    let model: SettingsWindowModel

    private var l10n: L10n { model.l10n }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(l10n(.smallSpeakers))
            HStack {
                ForEach(model.speakerGroups) { group in
                    Toggle(group.label, isOn: Binding(
                        get: { model.smallSpeakers.isSuperset(of: group.mask) },
                        set: { model.setSmall(group.mask, isSmall: $0) }
                    ))
                    .toggleStyle(.checkbox)
                    .accessibilityLabel(l10n(.formatLabeled, l10n(.smallSpeakers), group.label))
                }
            }
            Picker(l10n(.crossover), selection: Binding(
                get: { model.crossoverHz },
                set: { model.setCrossover($0) }
            )) {
                ForEach(SettingsWindowModel.crossoverOptions, id: \.self) { hz in
                    Text(model.crossoverLabel(hz)).tag(hz)
                }
            }
            .pickerStyle(.segmented)
            .accessibilityLabel(l10n(.crossover))
            if let note = model.bassManagementNote {
                HintText(text: note, color: .secondary)
            }
        }
    }
}

struct TestToneEditor: View {
    let model: SettingsWindowModel

    private var l10n: L10n { model.l10n }

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack(spacing: 4) {
                ForEach(OutputChannel.allCases) { channel in
                    toneButton(model.shortName(channel), label: model.testToneLabel(channel), channel: channel)
                }
                toneButton(l10n(.testToneOff), label: l10n(.formatLabeled, l10n(.testTone), l10n(.testToneOff)), channel: nil)
            }
            .disabled(!model.canUseTestTone)
            if let note = model.testToneNote {
                HintText(text: note, color: .secondary)
            }
        }
    }

    @ViewBuilder
    private func toneButton(_ title: String, label: String, channel: OutputChannel?) -> some View {
        let selected = model.testTone == channel
        Button(title) { model.setTestTone(channel) }
            .buttonStyle(.bordered)
            .tint(selected ? .accentColor : nil)
            .controlSize(.small)
            .accessibilityLabel(label)
            .accessibilityAddTraits(selected ? .isSelected : [])
    }
}

struct CalibrationEditor: View {
    let model: SettingsWindowModel

    private var l10n: L10n { model.l10n }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Grid(alignment: .leading, horizontalSpacing: 16, verticalSpacing: 6) {
                ForEach(model.calibrationRows) { row in
                    GridRow {
                        Text(row.label)
                            .accessibilityHidden(true)
                        Stepper(value: Binding(
                            get: { Double(row.trimDb) },
                            set: { model.setChannelTrim(Float($0), channel: row.id) }
                        ), in: Self.trimRange, step: Double(OutputPreferences.trimStep)) {
                            Text(l10n(.formatLabeled, l10n(.calibrationLevel), row.trimText))
                                .monospacedDigit()
                        }
                        .accessibilityLabel(row.trimAccessibilityLabel)
                        .accessibilityValue(row.trimText)
                        HStack(spacing: 4) {
                            Text(l10n(.calibrationDelay))
                                .accessibilityHidden(true)
                            TextField(row.delayAccessibilityLabel, value: delayBinding(row), format: delayFormat)
                                .labelsHidden()
                                .multilineTextAlignment(.trailing)
                                .monospacedDigit()
                                .frame(width: 56)
                                .accessibilityLabel(row.delayAccessibilityLabel)
                                .accessibilityValue(row.delayText)
                            Text(l10n(.unitMilliseconds))
                                .accessibilityHidden(true)
                            Stepper(value: delayBinding(row), in: Self.delayRange, step: Double(OutputPreferences.delayStep)) {
                                EmptyView()
                            }
                            .labelsHidden()
                            .accessibilityLabel(row.delayAccessibilityLabel)
                            .accessibilityValue(row.delayText)
                        }
                    }
                }
            }
            Button(l10n(.calibrationReset)) { model.resetCalibration() }
                .disabled(!model.canResetCalibration)
        }
    }

    private var delayFormat: FloatingPointFormatStyle<Double> {
        .number.precision(.fractionLength(1)).grouping(.never).locale(l10n.locale)
    }

    private func delayBinding(_ row: CalibrationRow) -> Binding<Double> {
        Binding(
            get: { Double(row.delayMs) },
            set: { model.setChannelDelay(Float($0), channel: row.id) }
        )
    }

    private static let trimRange = Double(OutputPreferences.trimRange.lowerBound)...Double(OutputPreferences.trimRange.upperBound)
    private static let delayRange = Double(OutputPreferences.delayRange.lowerBound)...Double(OutputPreferences.delayRange.upperBound)
}

struct MeterStrip: View {
    let rows: [MeterRow]

    var body: some View {
        HStack(alignment: .bottom, spacing: 6) {
            ForEach(Array(rows.enumerated()), id: \.element.id) { index, row in
                if index > 0, !row.isInput, rows[index - 1].isInput {
                    Divider().frame(height: MeterBar.height)
                }
                MeterBar(row: row)
            }
        }
    }
}

struct MeterBar: View {
    let row: MeterRow

    static let height: CGFloat = 72

    var body: some View {
        VStack(spacing: 3) {
            ZStack(alignment: .bottom) {
                RoundedRectangle(cornerRadius: 2).fill(.quaternary)
                RoundedRectangle(cornerRadius: 2)
                    .fill(.green.opacity(0.45))
                    .frame(height: Self.height * MeterReading.fraction(row.reading.peakDb))
                RoundedRectangle(cornerRadius: 2)
                    .fill(.green)
                    .frame(height: Self.height * MeterReading.fraction(row.reading.rmsDb))
                Rectangle()
                    .fill(row.reading.holdDb > -1 ? Color.red : Color.primary)
                    .frame(height: 2)
                    .offset(y: -Self.height * MeterReading.fraction(row.reading.holdDb) + 1)
                    .opacity(row.reading.holdDb > MeterReading.floorDb ? 1 : 0)
            }
            .frame(width: 14, height: Self.height)
            Text(row.shortLabel).font(.caption2).foregroundStyle(.secondary)
        }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(row.accessibilityLabel)
        .accessibilityValue(row.valueText)
    }
}

struct CounterGrid: View {
    let rows: [CounterRow]

    var body: some View {
        Grid(alignment: .leading, horizontalSpacing: 12, verticalSpacing: 2) {
            ForEach(rows) { row in
                GridRow {
                    Text(row.label).foregroundStyle(.secondary)
                    Text(row.value).monospacedDigit().textSelection(.enabled)
                }
                .accessibilityElement(children: .combine)
            }
        }
        .font(.caption)
    }
}
