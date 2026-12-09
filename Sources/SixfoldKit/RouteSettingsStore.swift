import Foundation

public struct RouteSettings: Equatable, Sendable {
    public var inputDeviceUID: String?
    public var outputDeviceUID: String?
    public var inputPair: ChannelPair
    public var intensity: Float
    public var smallSpeakers: SpeakerMask
    public var crossoverHz: Float
    public var lfeGainDb: Float
    public var outputMaps: [String: OutputChannelMap]

    public init(
        inputDeviceUID: String? = nil,
        outputDeviceUID: String? = nil,
        inputPair: ChannelPair,
        intensity: Float,
        smallSpeakers: SpeakerMask,
        crossoverHz: Float,
        lfeGainDb: Float,
        outputMaps: [String: OutputChannelMap] = [:]
    ) {
        self.inputDeviceUID = inputDeviceUID
        self.outputDeviceUID = outputDeviceUID
        self.inputPair = inputPair
        self.intensity = intensity
        self.smallSpeakers = smallSpeakers
        self.crossoverHz = crossoverHz
        self.lfeGainDb = lfeGainDb
        self.outputMaps = outputMaps
    }

    public func outputMap(for uid: String?) -> OutputChannelMap {
        uid.flatMap { outputMaps[$0] } ?? .identity
    }

    public static var defaults: RouteSettings {
        let config = RouteConfig.defaults
        return RouteSettings(
            inputPair: config.inputPair,
            intensity: config.intensity,
            smallSpeakers: config.smallSpeakers,
            crossoverHz: config.crossoverHz,
            lfeGainDb: config.lfeGainDb
        )
    }

    public static let intensityRange: ClosedRange<Float> = 0...1
    public static let crossoverRange: ClosedRange<Float> = 40...200
    public static let lfeGainRange: ClosedRange<Float> = -20...10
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
        static let inputLeft = "route.inputLeft"
        static let inputRight = "route.inputRight"
        static let intensity = "route.intensity"
        static let smallMask = "route.smallMask"
        static let crossoverHz = "route.crossoverHz"
        static let lfeGainDb = "route.lfeGainDb"
        static let outputMaps = "route.outputMaps"
    }

    private let defaults: UserDefaults

    public init(defaults: UserDefaults) {
        self.defaults = defaults
    }

    public func load() -> RouteSettings {
        let fallback = RouteSettings.defaults
        var pair = fallback.inputPair
        if let left = uint32(Key.inputLeft), let right = uint32(Key.inputRight) {
            pair = ChannelPair(left: left, right: right)
        }
        return RouteSettings(
            inputDeviceUID: defaults.string(forKey: Key.inputDeviceUID),
            outputDeviceUID: defaults.string(forKey: Key.outputDeviceUID),
            inputPair: pair,
            intensity: float(Key.intensity, in: RouteSettings.intensityRange) ?? fallback.intensity,
            smallSpeakers: uint32(Key.smallMask).map { SpeakerMask(rawValue: $0).intersection(.all) } ?? fallback.smallSpeakers,
            crossoverHz: float(Key.crossoverHz, in: RouteSettings.crossoverRange) ?? fallback.crossoverHz,
            lfeGainDb: float(Key.lfeGainDb, in: RouteSettings.lfeGainRange) ?? fallback.lfeGainDb,
            outputMaps: outputMaps()
        )
    }

    public func save(_ settings: RouteSettings) {
        defaults.set(settings.inputDeviceUID, forKey: Key.inputDeviceUID)
        defaults.set(settings.outputDeviceUID, forKey: Key.outputDeviceUID)
        defaults.set(Int(settings.inputPair.left), forKey: Key.inputLeft)
        defaults.set(Int(settings.inputPair.right), forKey: Key.inputRight)
        defaults.set(settings.intensity, forKey: Key.intensity)
        defaults.set(Int(settings.smallSpeakers.rawValue), forKey: Key.smallMask)
        defaults.set(settings.crossoverHz, forKey: Key.crossoverHz)
        defaults.set(settings.lfeGainDb, forKey: Key.lfeGainDb)
        defaults.set(settings.outputMaps.mapValues { $0.channels.map(Int.init) }, forKey: Key.outputMaps)
    }

    private func outputMaps() -> [String: OutputChannelMap] {
        guard let stored = defaults.dictionary(forKey: Key.outputMaps) else { return [:] }
        return stored.compactMapValues { value in
            guard let numbers = value as? [NSNumber] else { return nil }
            let channels = numbers.compactMap { UInt32(exactly: $0.int64Value) }
            return channels.count == numbers.count ? OutputChannelMap(channels: channels) : nil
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
