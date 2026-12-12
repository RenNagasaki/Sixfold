import Darwin
import Foundation
import SixfoldKit
import Testing

@MainActor
@Suite struct SoakLoggerTests {
    let environment = TestEnvironment()
    let clock = FakeClock(Fixtures.utc("2026-12-09T23:59:55Z"))

    static let running: RouteStats = {
        var stats = RouteStats()
        stats.state = .running
        stats.inputRate = 48000
        stats.outputRate = 44100
        stats.inputBufferFrames = 512
        stats.outputBufferFrames = 480
        stats.fillFrames = 1234.5
        stats.targetFillFrames = 1200
        stats.ratio = 1.088435374
        stats.driftPpm = -12.345
        stats.underruns = 1
        stats.overruns = 2
        stats.excessDiscards = 3
        stats.inputOverloads = 4
        stats.outputOverloads = 5
        stats.inputRateScalar = 1.000012
        stats.outputRateScalar = 0.999988
        stats.internalLatencyMs = 26.75
        stats.inputSignalCycles = 1234
        return stats
    }()

    static let output: OutputStats = {
        var stats = OutputStats()
        stats.limiterEngagements = 2
        stats.limiterMaxReductionDb = 3.456
        return stats
    }()

    static let odd = RouteKey(inputUID: "in,\"x", outputUID: "out")
    static let values = "48000.0,44100.0,512,480,1234.50,1200.00,1.088435374,-12.345,1,2,3,4,5,1.000012000,0.999988000,26.750,0,0,0.00,0.00,none,upmix,0,0,0,0,0,2,3.46,1234"

    static func row(_ key: RouteKey = Fixtures.loopbackToUsb, _ stats: RouteStats = running, output: OutputStats = output) -> SoakRow {
        SoakRow(key: key, stats: stats, output: output)
    }

    func lines(_ url: URL) throws -> [String] {
        try String(contentsOf: url, encoding: .utf8).split(separator: "\n").map(String.init)
    }

    @Test func headerAndOneRowPerRouteEveryIntervalWithQuotedUIDsUnderAGermanLocale() throws {
        let previous = String(cString: setlocale(LC_ALL, nil))
        #expect(setlocale(LC_ALL, "de_DE.UTF-8") != nil)
        defer { setlocale(LC_ALL, previous) }
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        let rows = [Self.row(), Self.row(Self.odd)]

        let url = try logger.enable(with: rows)
        for _ in 0..<15 {
            clock.advance(1)
            try logger.record(rows)
        }
        let content = try String(contentsOf: url, encoding: .utf8)

        #expect(url == environment.directory.appendingPathComponent("soak-20261209-235955Z.csv"))
        #expect(logger.fileURL == url)
        #expect(content == """
            input_uid,output_uid,timestamp,state,input_rate,output_rate,input_buffer,output_buffer,fill_frames,target_fill_frames,ratio,drift_ppm,underruns,overruns,excess_discards,input_overloads,output_overloads,input_rate_scalar,output_rate_scalar,internal_latency_ms,input_discontinuities,output_discontinuities,last_input_gap_frames,last_output_gap_frames,input_format,active_mode,mode_switches,input_seam_fades,input_seams_skipped,output_gap_fades,restarts,limiter_engagements,limiter_max_reduction_db,input_signal_cycles
            "loopback","usb",2026-12-09T23:59:55Z,running,\(Self.values)
            "in,""x","out",2026-12-09T23:59:55Z,running,\(Self.values)
            "loopback","usb",2026-12-10T00:00:05Z,running,\(Self.values)
            "in,""x","out",2026-12-10T00:00:05Z,running,\(Self.values)

            """)
    }

    @Test func headerAndRowsHaveTheSameColumnCount() throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)

        let url = try logger.enable(with: [Self.row()])
        let lines = try lines(url)

        #expect(lines[0].split(separator: ",").count == 34)
        #expect(lines[1].split(separator: ",").count == 34)
    }

    @Test func waitingRoutesAreLoggedWithTheirStateAndRestarts() throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        var waiting = Self.running
        waiting.state = .waitingFormat
        waiting.restarts = 7

        let url = try logger.enable(with: [Self.row(Self.odd, waiting)])
        let lines = try lines(url)

        #expect(lines[1].hasPrefix("\"in,\"\"x\",\"out\",2026-12-09T23:59:55Z,waiting_format,"))
        #expect(lines[1].hasSuffix(",0,0,0,0,7,2,3.46,1234"))
    }

    @Test func pollJitterStillGivesOneLinePerInterval() throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        let url = try logger.enable(with: [Self.row()])
        for step in [0.98, 1.03] + Array(repeating: 1.0, count: 8) + [0.97, 1.02] {
            clock.advance(step)
            try logger.record([Self.row()])
        }
        let lines = try lines(url)

        #expect(lines.count == 3)
        #expect(lines[2].hasPrefix("\"loopback\",\"usb\",2026-12-10T00:00:05Z,running"))
    }

    @Test func disableStopsWritingAndRecordIsANoOp() throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        let url = try logger.enable(with: [Self.row()])

        logger.disable()
        clock.advance(10)
        try logger.record([Self.row()])

        #expect(logger.fileURL == nil)
        #expect(try lines(url).count == 2)
    }

    @Test(arguments: [
        \RouteStats.restarts, \.inputDiscontinuities, \.outputDiscontinuities, \.modeSwitches, \.inputSeamFades,
        \.inputSeamsSkipped, \.outputGapFades,
    ])
    func aCounterIncreaseOfOneRouteWritesAnImmediateRowForThatRouteOnly(counter: WritableKeyPath<RouteStats, UInt64> & Sendable) throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        var event = Self.running
        event[keyPath: counter] = 1
        let other = Self.row(Fixtures.usbToHdmi)

        let url = try logger.enable(with: [Self.row(), other])
        clock.advance(2)
        try logger.record([Self.row(), other])
        clock.advance(1)
        try logger.record([Self.row(Fixtures.loopbackToUsb, event), other])
        clock.advance(1)
        try logger.record([Self.row(Fixtures.loopbackToUsb, event), other])
        let lines = try lines(url)

        #expect(lines.count == 4)
        #expect(lines[3].hasPrefix("\"loopback\",\"usb\",2026-12-09T23:59:58Z,running"))
    }

    @Test func aLimiterEngagementWritesAnImmediateRow() throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        var engaged = Self.output
        engaged.limiterEngagements = 3
        engaged.limiterMaxReductionDb = 6.02

        let url = try logger.enable(with: [Self.row()])
        clock.advance(1)
        try logger.record([Self.row(output: engaged)])
        let lines = try lines(url)

        #expect(lines.count == 3)
        #expect(lines[2].hasSuffix(",0,3,6.02,1234"))
    }

    @Test func aRouteThatJoinsGetsAnImmediateRowAndADroppedRouteNoMore() throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        let joining = Self.row(Fixtures.usbToHdmi)

        let url = try logger.enable(with: [Self.row()])
        clock.advance(3)
        try logger.record([Self.row(), joining])
        clock.advance(1)
        try logger.record([Self.row(), joining])
        clock.advance(6)
        try logger.record([joining])
        let lines = try lines(url)

        #expect(lines.count == 4)
        #expect(lines[2].hasPrefix("\"usb\",\"hdmi\",2026-12-09T23:59:58Z"))
        #expect(lines[3].hasPrefix("\"usb\",\"hdmi\",2026-12-10T00:00:05Z"))
    }

    @Test func aResetCounterIsNoEventAndAnEventDoesNotShiftTheInterval() throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        var counted = Self.running
        counted.inputDiscontinuities = 3
        counted.restarts = 2

        let url = try logger.enable(with: [Self.row(Fixtures.loopbackToUsb, counted)])
        clock.advance(4)
        try logger.record([Self.row()])
        clock.advance(4)
        try logger.record([Self.row(Fixtures.loopbackToUsb, counted)])
        clock.advance(2)
        try logger.record([Self.row(Fixtures.loopbackToUsb, counted)])
        let lines = try lines(url)

        #expect(lines.count == 4)
        #expect(lines[2].hasPrefix("\"loopback\",\"usb\",2026-12-10T00:00:03Z"))
        #expect(lines[3].hasPrefix("\"loopback\",\"usb\",2026-12-10T00:00:05Z"))
    }

    @Test func newColumnsCarryFormatModeAndCounters() throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        var stats = Self.running
        stats.inputFormat = .surround71
        stats.activeMode = .passthrough
        stats.modeSwitches = 7
        stats.inputSeamFades = 8
        stats.inputSeamsSkipped = 9
        stats.outputGapFades = 10

        let url = try logger.enable(with: [Self.row(Fixtures.loopbackToUsb, stats)])

        #expect(try lines(url)[1].hasSuffix(",26.750,0,0,0.00,0.00,7.1,passthrough,7,8,9,10,0,2,3.46,1234"))
    }
}
