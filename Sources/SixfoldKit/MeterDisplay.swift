import Foundation

public struct MeterReading: Equatable, Sendable {
    public static let floorDb: Float = -60
    public static let silent = MeterReading(rmsDb: floorDb, peakDb: floorDb, holdDb: floorDb)

    public var rmsDb: Float
    public var peakDb: Float
    public var holdDb: Float

    public init(rmsDb: Float, peakDb: Float, holdDb: Float) {
        self.rmsDb = rmsDb
        self.peakDb = peakDb
        self.holdDb = holdDb
    }

    public static func dbfs(_ linear: Float) -> Float {
        guard linear.isFinite, linear > 0 else { return floorDb }
        return max(floorDb, 20 * log10(linear))
    }

    public static func fraction(_ db: Float) -> Double {
        Double(min(max((db - floorDb) / -floorDb, 0), 1))
    }
}

public struct PeakHold: Sendable {
    public static let holdTime: TimeInterval = 1.5

    public private(set) var valueDb: Float = MeterReading.floorDb
    private var since: Date?

    public init() {}

    public mutating func update(peakDb: Float, at now: Date) -> Float {
        if let since, peakDb < valueDb, now.timeIntervalSince(since) < Self.holdTime {
            return valueDb
        }
        valueDb = peakDb
        since = now
        return valueDb
    }
}
