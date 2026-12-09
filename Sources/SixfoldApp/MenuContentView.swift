import SixfoldKit
import SwiftUI

struct MenuContentView: View {
    let model: MenuViewModel
    let quit: () -> Void

    private var l10n: L10n { model.l10n }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            header
            if let message = model.messageText {
                Label(message, systemImage: "exclamationmark.triangle")
                    .font(.callout)
                    .foregroundStyle(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }
            Divider()
            routeSection
            outputMapSection
            Divider()
            soundSection
            Divider()
            testToneSection
            Divider()
            metersSection
            Divider()
            countersSection
            Divider()
            footer
        }
        .padding(14)
        .frame(width: 360)
        .onAppear { model.setMenuVisible(true) }
        .onDisappear { model.setMenuVisible(false) }
    }

    private var header: some View {
        HStack {
            Text(l10n(.appName)).font(.headline)
            Spacer()
            Toggle(l10n(.routeToggle), isOn: Binding(
                get: { model.isRouteActive },
                set: { active in Task { await model.setRouteActive(active) } }
            ))
            .toggleStyle(.switch)
            .disabled(!model.isRouteActive && !model.canStart)
            .keyboardShortcut(.return, modifiers: .command)
            .accessibilityLabel(l10n(.routeToggle))
        }
    }

    private var routeSection: some View {
        Form {
            Picker(l10n(.inputDevice), selection: Binding(
                get: { model.selectedInputUID },
                set: { model.selectInput(uid: $0) }
            )) {
                deviceOptions(model.inputOptions)
            }
            .accessibilityLabel(l10n(.inputDevice))
            Picker(l10n(.inputChannels), selection: Binding(
                get: { model.selectedPair },
                set: { model.selectPair($0) }
            )) {
                ForEach(model.channelPairOptions, id: \.self) { pair in
                    Text(pair.label).tag(pair)
                }
            }
            .disabled(model.channelPairOptions.isEmpty)
            .accessibilityLabel(l10n(.inputChannels))
            Picker(l10n(.outputDevice), selection: Binding(
                get: { model.selectedOutputUID },
                set: { model.selectOutput(uid: $0) }
            )) {
                deviceOptions(model.outputOptions)
            }
            .accessibilityLabel(l10n(.outputDevice))
        }
        .formStyle(.columns)
        .disabled(model.isRouteActive)
    }

    private var outputMapSection: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack {
                Text(l10n(.outputChannels))
                Spacer()
                Text(l10n(.outputStartingAt)).foregroundStyle(.secondary)
                Picker(l10n(.outputFirstChannel), selection: Binding(
                    get: { model.outputMap.contiguousStart.flatMap { model.firstChannelOptions.contains($0) ? $0 : nil } },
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
                    GridRow { channelPickers(OutputChannel.allCases.prefix(3)) }
                    GridRow { channelPickers(OutputChannel.allCases.suffix(3)) }
                }
                .padding(.top, 4)
            }
            if let hint = model.outputMapHint, hint != model.messageText {
                Text(hint)
                    .font(.caption)
                    .foregroundStyle(.orange)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
        .disabled(!model.canEditOutputMap)
    }

    @ViewBuilder
    private func channelPickers(_ roles: ArraySlice<OutputChannel>) -> some View {
        ForEach(roles) { role in
            Text(model.shortName(role)).foregroundStyle(.secondary)
            Picker(model.outputChannelLabel(role), selection: Binding(
                get: { model.outputMap[role] },
                set: { model.setOutputChannel(role, to: $0) }
            )) {
                ForEach(model.outputChannelOptions, id: \.self) { channel in
                    Text(model.channelLabel(channel)).tag(channel)
                }
            }
            .labelsHidden()
            .fixedSize()
            .accessibilityLabel(model.outputChannelLabel(role))
        }
    }

    @ViewBuilder
    private func deviceOptions(_ options: [DeviceOption]) -> some View {
        Text(l10n(.deviceNone)).tag(String?.none)
        ForEach(options) { option in
            Text(option.name).tag(Optional(option.id))
        }
    }

    private var soundSection: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(l10n(.intensity)).font(.subheadline.weight(.semibold))
            HStack {
                Text(l10n(.intensitySubtle)).font(.caption).foregroundStyle(.secondary)
                Slider(value: Binding(
                    get: { Double(model.intensity) },
                    set: { model.setIntensity(Float($0)) }
                ), in: 0...1)
                .accessibilityLabel(l10n(.intensity))
                .accessibilityValue(model.intensityText)
                Text(l10n(.intensityEnveloping)).font(.caption).foregroundStyle(.secondary)
            }
            Text(l10n(.smallSpeakers)).font(.subheadline.weight(.semibold))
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
                ForEach(MenuViewModel.crossoverOptions, id: \.self) { hz in
                    Text(model.crossoverLabel(hz)).tag(hz)
                }
            }
            .pickerStyle(.segmented)
            .accessibilityLabel(l10n(.crossover))
        }
    }

    private var testToneSection: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(l10n(.testTone)).font(.subheadline.weight(.semibold))
            HStack(spacing: 4) {
                ForEach(OutputChannel.allCases) { channel in
                    toneButton(model.shortName(channel), label: model.testToneLabel(channel), channel: channel)
                }
                toneButton(l10n(.testToneOff), label: l10n(.formatLabeled, l10n(.testTone), l10n(.testToneOff)), channel: nil)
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

    private var metersSection: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(l10n(.levels)).font(.subheadline.weight(.semibold))
            HStack(alignment: .bottom, spacing: 10) {
                ForEach(Array(model.meterRows.enumerated()), id: \.element.id) { index, row in
                    if index == 2 {
                        Divider().frame(height: 72)
                    }
                    MeterBar(row: row)
                }
            }
        }
    }

    private var countersSection: some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(l10n(.diagnostics)).font(.subheadline.weight(.semibold))
            Grid(alignment: .leading, horizontalSpacing: 12, verticalSpacing: 2) {
                ForEach(model.counters) { row in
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

    private var footer: some View {
        VStack(alignment: .leading, spacing: 6) {
            Toggle(l10n(.soakLog), isOn: Binding(
                get: { model.soakLogURL != nil },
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
            HStack {
                Spacer()
                Button(l10n(.quit), action: quit)
                    .keyboardShortcut("q")
                    .accessibilityLabel(l10n(.quit))
            }
        }
    }
}

private struct MeterBar: View {
    let row: MeterRow

    private static let height: CGFloat = 72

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
