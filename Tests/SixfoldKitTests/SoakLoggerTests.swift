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
        return stats
    }()

    static let prefix = "1234.50,1200.00,1.088435374,-12.345,1,2,3,4,5,1.000012000,0.999988000,26.750"
    static let values = "1234.50,1200.00,1.088435374,-12.345,1,2,3,4,5,1.000012000,0.999988000,26.750,0,0,0.00,0.00,none,upmix,0,0,0,0"
    static let m2Defaults = "none,upmix,0,0,0,0"

    @Test func twentyFiveSecondsWriteHeaderAndThreeLinesUnderAGermanLocale() throws {
        let previous = String(cString: setlocale(LC_ALL, nil))
        #expect(setlocale(LC_ALL, "de_DE.UTF-8") != nil)
        defer { setlocale(LC_ALL, previous) }
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)

        let url = try logger.enable(with: Self.running)
        for _ in 0..<25 {
            clock.advance(1)
            try logger.record(Self.running)
        }
        let content = try String(contentsOf: url, encoding: .utf8)

        #expect(url == environment.directory.appendingPathComponent("soak-20261209-235955Z.csv"))
        #expect(logger.fileURL == url)
        #expect(content == """
            timestamp,state,input_rate,output_rate,input_buffer,output_buffer,fill_frames,target_fill_frames,ratio,drift_ppm,underruns,overruns,excess_discards,input_overloads,output_overloads,input_rate_scalar,output_rate_scalar,internal_latency_ms,input_discontinuities,output_discontinuities,last_input_gap_frames,last_output_gap_frames,input_format,active_mode,mode_switches,input_seam_fades,input_seams_skipped,output_gap_fades
            2026-12-09T23:59:55Z,running,48000.0,44100.0,512,480,\(Self.values)
            2026-12-10T00:00:05Z,running,48000.0,44100.0,512,480,\(Self.values)
            2026-12-10T00:00:15Z,running,48000.0,44100.0,512,480,\(Self.values)

            """)
    }

    @Test func linesAreWrittenOnlyWhileTheRouteIsPrimingOrRunning() throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        var idle = RouteStats()
        idle.state = .idle
        var priming = Self.running
        priming.state = .priming

        let url = try logger.enable(with: idle)
        clock.advance(10)
        try logger.record(idle)
        clock.advance(1)
        try logger.record(priming)
        clock.advance(1)
        try logger.record(priming)
        let lines = try String(contentsOf: url, encoding: .utf8).split(separator: "\n")

        #expect(lines.count == 3)
        #expect(lines[1].hasPrefix("2026-12-09T23:59:55Z,idle,0.0,0.0,0,0,0.00"))
        #expect(lines[2].hasPrefix("2026-12-10T00:00:06Z,priming,48000.0"))
    }

    @Test func pollJitterStillGivesOneLinePerInterval() throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        let url = try logger.enable(with: Self.running)
        for step in [0.98, 1.03] + Array(repeating: 1.0, count: 8) + [0.97, 1.02] {
            clock.advance(step)
            try logger.record(Self.running)
        }
        let lines = try String(contentsOf: url, encoding: .utf8).split(separator: "\n")

        #expect(lines.count == 3)
        #expect(lines[2].hasPrefix("2026-12-10T00:00:05Z,running"))
    }

    @Test func disableStopsWritingAndRecordIsANoOp() throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        let url = try logger.enable(with: Self.running)

        logger.disable()
        clock.advance(10)
        try logger.record(Self.running)
        let lines = try String(contentsOf: url, encoding: .utf8).split(separator: "\n")

        #expect(logger.fileURL == nil)
        #expect(lines.count == 2)
    }

    @Test func aDiscontinuityIncreaseWritesAnExtraLineAtTheNextPoll() throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        var gap = Self.running
        gap.inputDiscontinuities = 1
        gap.lastInputGapFrames = 512
        var both = gap
        both.outputDiscontinuities = 1
        both.lastOutputGapFrames = -256.5

        let url = try logger.enable(with: Self.running)
        clock.advance(1)
        try logger.record(Self.running)
        clock.advance(2)
        try logger.record(gap)
        clock.advance(1)
        try logger.record(gap)
        clock.advance(6)
        try logger.record(gap)
        clock.advance(1)
        try logger.record(both)
        let lines = try String(contentsOf: url, encoding: .utf8).split(separator: "\n").map(String.init)

        #expect(lines.count == 5)
        #expect(lines[2] == "2026-12-09T23:59:58Z,running,48000.0,44100.0,512,480,\(Self.prefix),1,0,512.00,0.00,\(Self.m2Defaults)")
        #expect(lines[3] == "2026-12-10T00:00:05Z,running,48000.0,44100.0,512,480,\(Self.prefix),1,0,512.00,0.00,\(Self.m2Defaults)")
        #expect(lines[4] == "2026-12-10T00:00:06Z,running,48000.0,44100.0,512,480,\(Self.prefix),1,1,512.00,-256.50,\(Self.m2Defaults)")
    }

    @Test func anEventLineDoesNotShiftTheIntervalAndAResetCounterIsNoEvent() throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        var gaps = Self.running
        gaps.inputDiscontinuities = 3
        gaps.outputDiscontinuities = 2

        let url = try logger.enable(with: gaps)
        clock.advance(4)
        try logger.record(Self.running)
        clock.advance(4)
        try logger.record(gaps)
        clock.advance(2)
        try logger.record(gaps)
        let lines = try String(contentsOf: url, encoding: .utf8).split(separator: "\n").map(String.init)

        #expect(lines.count == 4)
        #expect(lines[2].hasPrefix("2026-12-10T00:00:03Z,running"))
        #expect(lines[3].hasPrefix("2026-12-10T00:00:05Z,running"))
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

        let url = try logger.enable(with: stats)
        let lines = try String(contentsOf: url, encoding: .utf8).split(separator: "\n").map(String.init)

        #expect(lines[0].hasSuffix(",last_output_gap_frames,input_format,active_mode,mode_switches,input_seam_fades,input_seams_skipped,output_gap_fades"))
        #expect(lines[1].hasSuffix(",26.750,0,0,0.00,0.00,7.1,passthrough,7,8,9,10"))
        #expect(lines[0].split(separator: ",").count == lines[1].split(separator: ",").count)
    }

    @Test(arguments: [\RouteStats.modeSwitches, \.inputSeamFades, \.inputSeamsSkipped, \.outputGapFades])
    func aSwitchFadeOrSkipIncreaseWritesAnImmediateLine(counter: WritableKeyPath<RouteStats, UInt64> & Sendable) throws {
        let logger = CsvSoakLogger(directory: environment.directory, clock: clock)
        var event = Self.running
        event[keyPath: counter] = 1

        let url = try logger.enable(with: Self.running)
        clock.advance(2)
        try logger.record(Self.running)
        clock.advance(1)
        try logger.record(event)
        clock.advance(1)
        try logger.record(event)
        let lines = try String(contentsOf: url, encoding: .utf8).split(separator: "\n").map(String.init)

        #expect(lines.count == 3)
        #expect(lines[2].hasPrefix("2026-12-09T23:59:58Z,running"))
    }
}
