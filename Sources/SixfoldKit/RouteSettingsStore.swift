import Foundation

public struct RouteSettings: Equatable, Sendable {
    public var inputDeviceUID: String?
    public var outputDeviceUID: String?
    public var intensity: Float
    public var smallSpeakers: SpeakerMask
    public var crossoverHz: Float
    public var lfeGainDb: Float
    public var outputMaps: [String: OutputChannelMap]
    /// Only maps the user edited (or a migrated legacy pair); every other input UID uses the default map.
    public var inputMaps: [String: InputChannelMap]
    public var modes: [String: RouteMode]
    public var detectHolds: [String: Float]

    public init(
        inputDeviceUID: String? = nil,
        outputDeviceUID: String? = nil,
        intensity: Float,
        smallSpeakers: SpeakerMask,
        crossoverHz: Float,
        lfeGainDb: Float,
        outputMaps: [String: OutputChannelMap] = [:],
        inputMaps: [String: InputChannelMap] = [:],
        modes: [String: RouteMode] = [:],
        detectHolds: [String: Float] = [:]
    ) {
        self.inputDeviceUID = inputDeviceUID
        self.outputDeviceUID = outputDeviceUID
        self.intensity = intensity
        self.smallSpeakers = smallSpeakers
        self.crossoverHz = crossoverHz
        self.lfeGainDb = lfeGainDb
        self.outputMaps = outputMaps
        self.inputMaps = inputMaps
        self.modes = modes
        self.detectHolds = detectHolds
    }

    public func outputMap(for uid: String?) -> OutputChannelMap {
        uid.flatMap { outputMaps[$0] } ?? .identity
    }

    /// `inputChannels` nil = device unknown; the default then wires L/R on channels 1/2.
    public func inputMap(for uid: String?, inputChannels: Int?) -> InputChannelMap {
        uid.flatMap { inputMaps[$0] } ?? .defaultMap(inputChannels: inputChannels)
    }

    public func mode(for uid: String?) -> RouteMode {
        uid.flatMap { modes[$0] } ?? Self.defaultMode
    }

    public func detectHold(for uid: String?) -> Float {
        uid.flatMap { detectHolds[$0] } ?? Self.defaultDetectHold
    }

    public static var defaults: RouteSettings {
        let config = RouteConfig.defaults
        return RouteSettings(
            intensity: config.intensity,
            smallSpeakers: config.smallSpeakers,
            crossoverHz: config.crossoverHz,
            lfeGainDb: config.lfeGainDb
        )
    }

    public static var defaultMode: RouteMode { RouteConfig.defaults.mode }
    public static var defaultDetectHold: Float { RouteConfig.defaults.detectHoldSec }

    public static let intensityRange: ClosedRange<Float> = 0...1
    public static let crossoverRange: ClosedRange<Float> = 40...200
    public static let lfeGainRange: ClosedRange<Float> = -20...10
    public static let detectHoldRange: ClosedRange<Float> = 5...60

    public static func clampedHold(_ seconds: Float) -> Float {
        guard seconds.isFinite else { return defaultDetectHold }
        return min(max(seconds, detectHoldRange.lowerBound), detectHoldRange.upperBound)
    }
}

@MainActor
public protocol RouteSettingsStore: AnyObject {
    func load() -> RouteSettings
    func save(_ settings: RouteSettings)
}

@MainActor
public final class UserDefaultsRouteSettingsStore: RouteSettingsStore {
    private enum Key {
        static let inputDeviceUID = "route.inputDeviceUID"
        static let outputDeviceUID = "route.outputDeviceUID"
        static let legacyInputLeft = "route.inputLeft"
        static let legacyInputRight = "route.inputRight"
        static let intensity = "route.intensity"
        static let smallMask = "route.smallMask"
        static let crossoverHz = "route.crossoverHz"
        static let lfeGainDb = "route.lfeGainDb"
        static let outputMaps = "route.outputMaps"
        static let inputMaps = "route.inputMaps"
        static let modes = "route.modes"
        static let detectHolds = "route.detectHolds"
    }

    private static let unwired = -1

    private let defaults: UserDefaults

    public init(defaults: UserDefaults) {
        self.defaults = defaults
        migrateLegacyInputPair()
    }

    public func load() -> RouteSettings {
        let fallback = RouteSettings.defaults
        return RouteSettings(
            inputDeviceUID: defaults.string(forKey: Key.inputDeviceUID),
            outputDeviceUID: defaults.string(forKey: Key.outputDeviceUID),
            intensity: float(Key.intensity, in: RouteSettings.intensityRange) ?? fallback.intensity,
            smallSpeakers: uint32(Key.smallMask).map { SpeakerMask(rawValue: $0).intersection(.all) } ?? fallback.smallSpeakers,
            crossoverHz: float(Key.crossoverHz, in: RouteSettings.crossoverRange) ?? fallback.crossoverHz,
            lfeGainDb: float(Key.lfeGainDb, in: RouteSettings.lfeGainRange) ?? fallback.lfeGainDb,
            outputMaps: outputMaps(),
            inputMaps: inputMaps(),
            modes: modes(),
            detectHolds: detectHolds()
        )
    }

    public func save(_ settings: RouteSettings) {
        defaults.set(settings.inputDeviceUID, forKey: Key.inputDeviceUID)
        defaults.set(settings.outputDeviceUID, forKey: Key.outputDeviceUID)
        defaults.set(settings.intensity, forKey: Key.intensity)
        defaults.set(Int(settings.smallSpeakers.rawValue), forKey: Key.smallMask)
        defaults.set(settings.crossoverHz, forKey: Key.crossoverHz)
        defaults.set(settings.lfeGainDb, forKey: Key.lfeGainDb)
        defaults.set(settings.outputMaps.mapValues { $0.channels.map(Int.init) }, forKey: Key.outputMaps)
        writeInputMaps(settings.inputMaps)
        defaults.set(settings.modes.mapValues { Int($0.rawValue) }, forKey: Key.modes)
        defaults.set(settings.detectHolds.mapValues { RouteSettings.clampedHold($0) }, forKey: Key.detectHolds)
    }

    /// The M1 pair was global: 0/1 equals the new default, any other pair belongs to the stored input device.
    /// Runs before the first load and writes at once, so it happens exactly once.
    private func migrateLegacyInputPair() {
        let hasLegacy = defaults.object(forKey: Key.legacyInputLeft) != nil
            || defaults.object(forKey: Key.legacyInputRight) != nil
        guard hasLegacy else { return }
        if let left = uint32(Key.legacyInputLeft), let right = uint32(Key.legacyInputRight),
           left != 0 || right != 1, let uid = defaults.string(forKey: Key.inputDeviceUID) {
            var maps = inputMaps()
            if maps[uid] == nil {
                maps[uid] = InputChannelMap(left: left, right: right)
                writeInputMaps(maps)
            }
        }
        defaults.removeObject(forKey: Key.legacyInputLeft)
        defaults.removeObject(forKey: Key.legacyInputRight)
    }

    private func writeInputMaps(_ maps: [String: InputChannelMap]) {
        defaults.set(maps.mapValues { $0.channels.map { $0.map(Int.init) ?? Self.unwired } }, forKey: Key.inputMaps)
    }

    private func outputMaps() -> [String: OutputChannelMap] {
        guard let stored = defaults.dictionary(forKey: Key.outputMaps) else { return [:] }
        return stored.compactMapValues { value in
            guard let numbers = value as? [NSNumber] else { return nil }
            let channels = numbers.compactMap { UInt32(exactly: $0.int64Value) }
            return channels.count == numbers.count ? OutputChannelMap(channels: channels) : nil
        }
    }

    private func inputMaps() -> [String: InputChannelMap] {
        guard let stored = defaults.dictionary(forKey: Key.inputMaps) else { return [:] }
        return stored.compactMapValues { value in
            guard let numbers = value as? [NSNumber] else { return nil }
            var channels: [UInt32?] = []
            for number in numbers {
                if number.int64Value == Int64(Self.unwired) {
                    channels.append(nil)
                } else if let channel = UInt32(exactly: number.int64Value) {
                    channels.append(channel)
                } else {
                    return nil
                }
            }
            return InputChannelMap(channels: channels)
        }
    }

    private func modes() -> [String: RouteMode] {
        guard let stored = defaults.dictionary(forKey: Key.modes) else { return [:] }
        return stored.compactMapValues { value in
            (value as? NSNumber).flatMap { Int32(exactly: $0.int64Value) }.flatMap(RouteMode.init(rawValue:))
        }
    }

    private func detectHolds() -> [String: Float] {
        guard let stored = defaults.dictionary(forKey: Key.detectHolds) else { return [:] }
        return stored.compactMapValues { value in
            guard let number = value as? NSNumber, number.floatValue.isFinite else { return nil }
            return RouteSettings.clampedHold(number.floatValue)
        }
    }

    private func uint32(_ key: String) -> UInt32? {
        guard let number = defaults.object(forKey: key) as? NSNumber else { return nil }
        return UInt32(exactly: number.int64Value)
    }

    private func float(_ key: String, in range: ClosedRange<Float>) -> Float? {
        guard let number = defaults.object(forKey: key) as? NSNumber else { return nil }
        let value = number.floatValue
        return value.isFinite ? min(max(value, range.lowerBound), range.upperBound) : nil
    }
}
