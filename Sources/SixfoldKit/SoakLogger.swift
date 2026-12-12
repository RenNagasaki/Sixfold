import Foundation

/// One enabled route at one poll: its stats and the stats of its output.
public struct SoakRow: Equatable, Sendable {
    public var key: RouteKey
    public var stats: RouteStats
    public var output: OutputStats

    public init(key: RouteKey, stats: RouteStats, output: OutputStats = OutputStats()) {
        self.key = key
        self.stats = stats
        self.output = output
    }
}

@MainActor
public protocol SoakLogger: AnyObject {
    var fileURL: URL? { get }
    func enable(with rows: [SoakRow]) throws -> URL
    func disable()
    func record(_ rows: [SoakRow]) throws
}

@MainActor
public final class CsvSoakLogger: SoakLogger {
    public static let header =
        "input_uid,output_uid,timestamp,state,input_rate,output_rate,input_buffer,output_buffer,fill_frames,target_fill_frames,ratio,drift_ppm,underruns,overruns,excess_discards,input_overloads,output_overloads,input_rate_scalar,output_rate_scalar,internal_latency_ms,input_discontinuities,output_discontinuities,last_input_gap_frames,last_output_gap_frames,input_format,active_mode,mode_switches,input_seam_fades,input_seams_skipped,output_gap_fades,restarts,limiter_engagements,limiter_max_reduction_db,input_signal_cycles"
    public static let interval: TimeInterval = 10
    // Poll ticks jitter around the interval; half a 1 s poll keeps one line per interval.
    private static let dueTolerance: TimeInterval = 0.5

    public static var defaultDirectory: URL {
        FileManager.default.urls(for: .libraryDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("Logs", isDirectory: true)
            .appendingPathComponent("Sixfold", isDirectory: true)
    }

    private let directory: URL
    private let clock: WallClock
    private var handle: FileHandle?
    private var nextDue: Date?
    private var lastEventCounters: [RouteKey: [UInt64]] = [:]
    public private(set) var fileURL: URL?

    public init(directory: URL, clock: WallClock) {
        self.directory = directory
        self.clock = clock
    }

    public func enable(with rows: [SoakRow]) throws -> URL {
        disable()
        let now = clock.now
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        let url = directory.appendingPathComponent("soak-\(Self.fileStamp(now))Z.csv")
        guard FileManager.default.createFile(atPath: url.path, contents: nil) else {
            throw CocoaError(.fileWriteUnknown, userInfo: [NSFilePathErrorKey: url.path])
        }
        let handle = try FileHandle(forWritingTo: url)
        self.handle = handle
        fileURL = url
        try write(Self.header)
        for row in rows {
            try write(Self.line(row, at: now))
            lastEventCounters[row.key] = Self.eventCounters(row)
        }
        nextDue = now.addingTimeInterval(Self.interval)
        return url
    }

    public func disable() {
        try? handle?.close()
        handle = nil
        fileURL = nil
        nextDue = nil
        lastEventCounters = [:]
    }

    /// Every interval one line per route; in between a line for a route that is new in the log or whose event
    /// counters (discontinuities, mode switches, seam/gap fades, restarts, limiter engagements) increased.
    public func record(_ rows: [SoakRow]) throws {
        guard handle != nil, var due = nextDue else { return }
        let now = clock.now
        let isDue = now.timeIntervalSince(due) >= -Self.dueTolerance
        var counters: [RouteKey: [UInt64]] = [:]
        for row in rows {
            let current = Self.eventCounters(row)
            counters[row.key] = current
            let eventOccurred = lastEventCounters[row.key].map { zip(current, $0).contains { $0 > $1 } } ?? true
            if isDue || eventOccurred {
                try write(Self.line(row, at: now))
            }
        }
        lastEventCounters = counters
        while now.timeIntervalSince(due) >= -Self.dueTolerance {
            due = due.addingTimeInterval(Self.interval)
        }
        nextDue = due
    }

    private static func eventCounters(_ row: SoakRow) -> [UInt64] {
        let s = row.stats
        return [
            s.inputDiscontinuities, s.outputDiscontinuities, s.modeSwitches, s.inputSeamFades, s.inputSeamsSkipped,
            s.outputGapFades, s.restarts, row.output.limiterEngagements,
        ]
    }

    private func write(_ line: String) throws {
        try handle?.write(contentsOf: Data((line + "\n").utf8))
    }

    private static func line(_ row: SoakRow, at date: Date) -> String {
        let s = row.stats
        return [
            quoted(row.key.inputUID),
            quoted(row.key.outputUID),
            timestamp(date),
            s.state.csvName,
            fixed(s.inputRate, 1),
            fixed(s.outputRate, 1),
            String(s.inputBufferFrames),
            String(s.outputBufferFrames),
            fixed(s.fillFrames, 2),
            fixed(s.targetFillFrames, 2),
            fixed(s.ratio, 9),
            fixed(s.driftPpm, 3),
            String(s.underruns),
            String(s.overruns),
            String(s.excessDiscards),
            String(s.inputOverloads),
            String(s.outputOverloads),
            fixed(s.inputRateScalar, 9),
            fixed(s.outputRateScalar, 9),
            fixed(s.internalLatencyMs, 3),
            String(s.inputDiscontinuities),
            String(s.outputDiscontinuities),
            fixed(s.lastInputGapFrames, 2),
            fixed(s.lastOutputGapFrames, 2),
            s.inputFormat.csvName,
            s.activeMode.csvName,
            String(s.modeSwitches),
            String(s.inputSeamFades),
            String(s.inputSeamsSkipped),
            String(s.outputGapFades),
            String(s.restarts),
            String(row.output.limiterEngagements),
            fixed(row.output.limiterMaxReductionDb, 2),
            String(s.inputSignalCycles),
        ].joined(separator: ",")
    }

    /// RFC 4180: every UID quoted, inner quotes doubled.
    private static func quoted(_ field: String) -> String {
        "\"" + field.replacingOccurrences(of: "\"", with: "\"\"") + "\""
    }

    private static let posix = Locale(identifier: "en_US_POSIX")

    private static func fixed(_ value: Double, _ digits: Int) -> String {
        String(format: "%.\(digits)f", locale: posix, value)
    }

    private static func timestamp(_ date: Date) -> String {
        let formatter = ISO8601DateFormatter()
        formatter.timeZone = TimeZone(identifier: "UTC")
        formatter.formatOptions = [.withInternetDateTime]
        return formatter.string(from: date)
    }

    private static func fileStamp(_ date: Date) -> String {
        let formatter = DateFormatter()
        formatter.locale = posix
        formatter.timeZone = TimeZone(identifier: "UTC")
        formatter.dateFormat = "yyyyMMdd-HHmmss"
        return formatter.string(from: date)
    }
}
