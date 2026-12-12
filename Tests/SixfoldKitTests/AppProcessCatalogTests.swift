import CoreAudio
import Foundation
import SixfoldKit
import Testing

@Suite struct AppGroupingTests {
    private static let ownPID: pid_t = 1

    private func process(_ objectID: AudioObjectID, pid: pid_t, bundleID: String?, running: Bool = false, devices: [String] = []) -> AudioProcess {
        AudioProcess(objectID: objectID, pid: pid, bundleID: bundleID, isRunningOutput: running, outputDeviceUIDs: devices)
    }

    private func group(
        _ processes: [AudioProcess],
        responsible: [pid_t: pid_t] = [:],
        bundleIDs: [pid_t: String] = [:]
    ) -> [AppProcessGroup] {
        AppGrouping.group(
            processes: processes,
            ownPID: Self.ownPID,
            responsible: { responsible[$0] },
            bundleIDForPID: { bundleIDs[$0] }
        )
    }

    private func summary(_ groups: [AppProcessGroup]) -> [String: [AudioObjectID]] {
        Dictionary(uniqueKeysWithValues: groups.map { ($0.bundleID, $0.processes.map(\.objectID)) })
    }

    @Test func chromeHelperJoinsChromeByBundleIDPrefix() {
        let groups = group([
            process(11, pid: 100, bundleID: "com.google.Chrome"),
            process(12, pid: 101, bundleID: "com.google.Chrome.helper"),
        ])

        #expect(summary(groups) == ["com.google.Chrome": [11, 12]])
    }

    @Test func webKitGPUProcessJoinsSafariByResponsiblePID() {
        let groups = group(
            [
                process(21, pid: 200, bundleID: "com.apple.Safari"),
                process(22, pid: 201, bundleID: "com.apple.WebKit.GPU"),
            ],
            responsible: [200: 200, 201: 200],
            bundleIDs: [200: "com.apple.Safari"]
        )

        #expect(summary(groups) == ["com.apple.Safari": [21, 22]])
    }

    @Test func unrelatedBundleIDsStayApart() {
        let groups = group([
            process(31, pid: 300, bundleID: "com.apple.Music"),
            process(32, pid: 301, bundleID: "com.apple.Musical"),
            process(33, pid: 302, bundleID: "com.spotify.client"),
        ])

        #expect(groups.map(\.bundleID) == ["com.apple.Music", "com.apple.Musical", "com.spotify.client"])
        #expect(summary(groups) == ["com.apple.Music": [31], "com.apple.Musical": [32], "com.spotify.client": [33]])
    }

    @Test func processWithoutAnyBundleIDIsDropped() {
        let groups = group(
            [
                process(41, pid: 400, bundleID: nil),
                process(42, pid: 401, bundleID: ""),
                process(43, pid: 402, bundleID: "com.spotify.client"),
            ],
            responsible: [400: 400, 401: 401]
        )

        #expect(summary(groups) == ["com.spotify.client": [43]])
    }

    @Test func processWithoutOwnBundleIDJoinsItsResponsibleApp() {
        let groups = group(
            [process(44, pid: 403, bundleID: nil)],
            responsible: [403: 500],
            bundleIDs: [500: "com.apple.Terminal"]
        )

        #expect(summary(groups) == ["com.apple.Terminal": [44]])
    }

    @Test func ownProcessIsExcluded() {
        let groups = group(
            [
                process(51, pid: Self.ownPID, bundleID: "dev.sixfold.Sixfold"),
                process(52, pid: 600, bundleID: "com.spotify.client"),
            ],
            responsible: [Self.ownPID: Self.ownPID],
            bundleIDs: [Self.ownPID: "dev.sixfold.Sixfold"]
        )

        #expect(summary(groups) == ["com.spotify.client": [52]])
    }

    @Test func nestedHelperAppResolvesToTheOutermostApp() {
        let path = "/Applications/Google Chrome.app/Contents/Frameworks/Google Chrome Framework.framework/Versions/1/"
            + "Helpers/Google Chrome Helper (Renderer).app/Contents/MacOS/Google Chrome Helper (Renderer)"

        #expect(AppGrouping.outermostAppBundle(path: path)?.path == "/Applications/Google Chrome.app")
        #expect(AppGrouping.outermostAppBundle(path: "/usr/bin/afplay") == nil)
    }

    @Test func helperResolvedThroughItsPathJoinsTheApp() {
        let groups = group(
            [
                process(61, pid: 700, bundleID: "com.google.Chrome"),
                process(62, pid: 701, bundleID: "com.google.Chrome.helper.Renderer"),
            ],
            responsible: [701: 701],
            bundleIDs: [701: "com.google.Chrome"]
        )

        #expect(summary(groups) == ["com.google.Chrome": [61, 62]])
    }

    @Test func appCollectsOutputDevicesOnlyFromProcessesRunningOutput() {
        let group = AppProcessGroup(bundleID: "com.apple.Safari", processes: [
            process(71, pid: 800, bundleID: "com.apple.Safari", running: false, devices: ["hdmi"]),
            process(72, pid: 801, bundleID: "com.apple.WebKit.GPU", running: true, devices: ["usb", "builtin"]),
            process(73, pid: 802, bundleID: "com.apple.WebKit.GPU", running: true, devices: ["usb"]),
        ])

        let app = AudioApp(group: group, name: "Safari", bundleURL: nil)

        #expect(app.processObjectIDs == [71, 72, 73])
        #expect(app.isRunningOutput)
        #expect(app.outputDeviceUIDs == ["builtin", "usb"])
    }

    @Test func appWithoutRunningOutputHasNoOutputDevices() {
        let group = AppProcessGroup(bundleID: "com.spotify.client", processes: [
            process(81, pid: 900, bundleID: "com.spotify.client", running: false, devices: ["usb"]),
        ])

        let app = AudioApp(group: group, name: "Spotify", bundleURL: nil)

        #expect(app.isRunningOutput == false)
        #expect(app.outputDeviceUIDs == [])
    }
}

@Suite struct AudioAppBundleTests {
    private func makeBundle(_ info: [String: String], name: String = "Player") throws -> URL {
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent("sixfold-tests-\(UUID().uuidString)")
            .appendingPathComponent("\(name).app")
        let contents = url.appendingPathComponent("Contents")
        try FileManager.default.createDirectory(at: contents, withIntermediateDirectories: true)
        try (info as NSDictionary).write(to: contents.appendingPathComponent("Info.plist"))
        return url
    }

    @Test func readsIdentifierAndDisplayName() throws {
        let url = try makeBundle(["CFBundleIdentifier": "com.example.player", "CFBundleName": "Plyr", "CFBundleDisplayName": "Player Pro"])
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }

        let app = AudioApp.forBundle(url: url)

        #expect(app?.bundleID == "com.example.player")
        #expect(app?.name == "Player Pro")
        #expect(app?.bundleURL == url)
        #expect(app?.processObjectIDs == [])
    }

    @Test func nameFallsBackToBundleNameThenFileName() throws {
        let named = try makeBundle(["CFBundleIdentifier": "com.example.a", "CFBundleName": "Alpha"])
        let unnamed = try makeBundle(["CFBundleIdentifier": "com.example.b"], name: "Beta")
        defer {
            try? FileManager.default.removeItem(at: named.deletingLastPathComponent())
            try? FileManager.default.removeItem(at: unnamed.deletingLastPathComponent())
        }

        #expect(AudioApp.forBundle(url: named)?.name == "Alpha")
        #expect(AudioApp.forBundle(url: unnamed)?.name == "Beta")
    }

    @Test func bundleWithoutIdentifierGivesNil() throws {
        let url = try makeBundle(["CFBundleName": "Nameless"])
        defer { try? FileManager.default.removeItem(at: url.deletingLastPathComponent()) }

        #expect(AudioApp.forBundle(url: url) == nil)
    }
}
