import Foundation
import SixfoldKit
import Testing

@Suite struct LocalizationTests {
    static let supportDirectory = URL(fileURLWithPath: #filePath)
        .deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
        .appendingPathComponent("Support")

    static func strings(at url: URL?) throws -> [String: String] {
        let url = try #require(url)
        let dictionary = try #require(NSDictionary(contentsOf: url) as? [String: String])
        return dictionary
    }

    static func kitStrings(_ language: String) throws -> [String: String] {
        try strings(at: L10n.resourceBundle.url(forResource: "Localizable", withExtension: "strings", subdirectory: nil, localization: language))
    }

    /// Sorted list of placeholders; positional ones keep their index, so reordering in a language is allowed.
    static func placeholders(_ text: String) -> [String] {
        let regex = /%(\d+\$)?@/
        return text.matches(of: regex).map { String($0.output.0) }.sorted()
    }

    @Test(arguments: ["en", "de"])
    func everyKeyHasATranslationAndNoStringIsOrphaned(language: String) throws {
        let table = try Self.kitStrings(language)

        #expect(Set(table.keys) == Set(L10nKey.allCases.map(\.rawValue)))
        #expect(table.values.allSatisfy { !$0.isEmpty })
    }

    @Test func englishAndGermanUseTheSamePlaceholders() throws {
        let english = try Self.kitStrings("en")
        let german = try Self.kitStrings("de")

        for key in L10nKey.allCases {
            #expect(Self.placeholders(english[key.rawValue] ?? "") == Self.placeholders(german[key.rawValue] ?? ""), "\(key)")
        }
    }

    @Test func lookupUsesTheRequestedLanguage() {
        #expect(Fixtures.english(.stateRunning) == "Running")
        #expect(Fixtures.german(.stateRunning) == "L\u{00E4}uft")
        #expect(Fixtures.german(.testToneChannel, Fixtures.german(.channelLeftSurround)) == "Testton Surround links")
        #expect(Fixtures.english(.formatPercent, "50") == "50 %")
    }

    @Test func infoPlistStringsHaveTheSameKeysInEnglishAndGerman() throws {
        let english = try Self.strings(at: Self.supportDirectory.appendingPathComponent("en.lproj/InfoPlist.strings"))
        let german = try Self.strings(at: Self.supportDirectory.appendingPathComponent("de.lproj/InfoPlist.strings"))

        #expect(Set(english.keys) == Set(german.keys))
        #expect(english.keys.contains("NSMicrophoneUsageDescription"))
        #expect(english.keys.contains("NSAudioCaptureUsageDescription"))
        #expect(german.keys.contains("NSAudioCaptureUsageDescription"))
    }
}
