import SixfoldKit
import SwiftUI

struct OutputDetailView: View {
    let model: SettingsWindowModel

    private static let limiterCounters: Set<L10nKey> = [.counterLookahead, .counterLimiterEngagements, .counterLimiterMaxReduction]

    private var l10n: L10n { model.l10n }

    var body: some View {
        let counters = model.outputCounters
        Form {
            Section {
                Text(model.outputTitle ?? "").font(.headline)
            }
            Section(l10n(.outputChannels)) {
                OutputMapEditor(model: model)
                    .disabled(!model.canEditOutputMap)
                if let warning = model.outputFeedbackWarning {
                    HintText(text: warning)
                }
                if let note = model.outputLockNote {
                    HintText(text: note, color: .secondary)
                }
            }
            Section(l10n(.settingsBassManagement)) {
                BassManagementEditor(model: model)
            }
            Section(l10n(.settingsCalibration)) {
                CalibrationEditor(model: model)
            }
            Section(l10n(.testTone)) {
                TestToneEditor(model: model)
            }
            Section(l10n(.settingsOutputLevels)) {
                MeterStrip(rows: model.outputMeterRows)
            }
            Section(l10n(.settingsLimiter)) {
                CounterGrid(rows: counters.filter { Self.limiterCounters.contains($0.id) })
            }
            Section(l10n(.diagnostics)) {
                CounterGrid(rows: counters.filter { !Self.limiterCounters.contains($0.id) })
            }
        }
        .formStyle(.grouped)
        .navigationTitle(model.outputTitle ?? l10n(.settingsTitle))
    }
}
