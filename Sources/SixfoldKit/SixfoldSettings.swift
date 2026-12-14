import Foundation
import SixfoldEngine

/// Persisted identity of a route: the ordered pair of device UIDs. Input and output may be the same device.
public struct RouteKey: Hashable, Codable, Sendable, CustomStringConvertible {
    public var inputUID: String
    public var outputUID: String

    public init(inputUID: String, outputUID: String) {
        self.inputUID = inputUID
        self.outputUID = outputUID
    }

    public var description: String { "\(inputUID) -> \(outputUID)" }

    /// Input UID prefix of an app route: `sixfold.app:<bundle id>`.
    public static let appInputPrefix = "sixfold.app:"

    public static func app(bundleID: String, outputUID: String) -> RouteKey {
        RouteKey(inputUID: appInputUID(bundleID: bundleID), outputUID: outputUID)
    }

    public static func appInputUID(bundleID: String) -> String {
        appInputPrefix + bundleID
    }

    /// The bundle id of an app input UID, nil for a device UID.
    public static func appBundleID(inputUID: String) -> String? {
        guard inputUID.hasPrefix(appInputPrefix) else { return nil }
        let id = String(inputUID.dropFirst(appInputPrefix.count))
        return id.isEmpty ? nil : id
    }

    /// nil for a device route.
    public var appBundleID: String? { Self.appBundleID(inputUID: inputUID) }

    public var isApp: Bool { appBundleID != nil }
}

/// A route in the ordered route list, with the device names last seen in the catalog and the user's on/off toggle.
public struct RouteDefinition: Equatable, Codable, Sendable, Identifiable {
    public var key: RouteKey
    public var inputName: String?
    public var outputName: String?
    /// Switched on by the user; restored at launch. Decoded only when present, so older JSON loads with every route off.
    public var enabled: Bool

    public init(key: RouteKey, inputName: String? = nil, outputName: String? = nil, enabled: Bool = false) {
        self.key = key
        self.inputName = inputName
        self.outputName = outputName
        self.enabled = enabled
    }

    public var id: RouteKey { key }

    private enum CodingKeys: String, CodingKey {
        case key, inputName, outputName, enabled
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        self.init(
            key: try container.decode(RouteKey.self, forKey: .key),
            inputName: try container.decodeIfPresent(String.self, forKey: .inputName),
            outputName: try container.decodeIfPresent(String.self, forKey: .outputName),
            enabled: try container.decodeIfPresent(Bool.self, forKey: .enabled) ?? false
        )
    }
}

public struct RoutePreferences: Equatable, Codable, Sendable {
    /// nil = the default map of the input device, resolved on demand (only edited maps are stored).
    public var inputMap: InputChannelMap?
    public var mode: RouteMode
    public var detectHold: Float
    public var intensity: Float
    /// App routes only: what happens to the app's own output while the route runs.
    public var appOutput: AppOutputBehavior

    public init(
        inputMap: InputChannelMap? = nil,
        mode: RouteMode,
        detectHold: Float,
        intensity: Float,
        appOutput: AppOutputBehavior = .muteWhileRouted
    ) {
        self.inputMap = inputMap
        self.mode = mode
        self.detectHold = Self.clampedHold(detectHold)
        self.intensity = Self.clampedIntensity(intensity)
        self.appOutput = appOutput
    }

    public static var defaults: RoutePreferences {
        let config = RouteConfig.defaults
        return RoutePreferences(mode: config.mode, detectHold: config.detectHoldSec, intensity: config.intensity)
    }

    public static let intensityRange: ClosedRange<Float> = 0...1
    public static let detectHoldRange: ClosedRange<Float> = 5...60

    public static func clampedHold(_ seconds: Float) -> Float {
        guard seconds.isFinite else { return RouteConfig.defaults.detectHoldSec }
        return seconds.clamped(to: detectHoldRange)
    }

    public static func clampedIntensity(_ value: Float) -> Float {
        guard value.isFinite else { return RouteConfig.defaults.intensity }
        return value.clamped(to: intensityRange)
    }

    /// `inputChannels` nil = device unknown; the default then wires L/R on channels 1/2.
    public func resolvedInputMap(inputChannels: Int?) -> InputChannelMap {
        inputMap ?? .defaultMap(inputChannels: inputChannels)
    }

    private enum CodingKeys: String, CodingKey {
        case inputMap, mode, detectHold, intensity, appOutput
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        self.init(
            inputMap: try container.decodeIfPresent(InputChannelMap.self, forKey: .inputMap),
            mode: try container.decode(RouteMode.self, forKey: .mode),
            detectHold: try container.decode(Float.self, forKey: .detectHold),
            intensity: try container.decode(Float.self, forKey: .intensity),
            appOutput: try container.decodeIfPresent(AppOutputBehavior.self, forKey: .appOutput) ?? .muteWhileRouted
        )
    }
}

public struct OutputPreferences: Equatable, Codable, Sendable {
    public var outputMap: OutputChannelMap
    public var smallSpeakers: SpeakerMask
    public var crossoverHz: Float
    public var lfeGainDb: Float
    /// Speaker calibration per output channel in `OutputChannel` order; normalized only by `init`.
    public var channelTrimDb: [Float]
    public var channelDelayMs: [Float]

    public init(
        outputMap: OutputChannelMap,
        smallSpeakers: SpeakerMask,
        crossoverHz: Float,
        lfeGainDb: Float,
        channelTrimDb: [Float] = OutputPreferences.zeroCalibration,
        channelDelayMs: [Float] = OutputPreferences.zeroCalibration
    ) {
        let fallback = RouteConfig.defaults
        self.outputMap = outputMap
        self.smallSpeakers = smallSpeakers.intersection(.all)
        self.crossoverHz = crossoverHz.isFinite ? crossoverHz.clamped(to: Self.crossoverRange) : fallback.crossoverHz
        self.lfeGainDb = lfeGainDb.isFinite ? lfeGainDb.clamped(to: Self.lfeGainRange) : fallback.lfeGainDb
        self.channelTrimDb = Self.normalized(channelTrimDb, stepsPerUnit: 2, range: Self.trimRange)
        self.channelDelayMs = Self.normalized(channelDelayMs, stepsPerUnit: 10, range: Self.delayRange)
    }

    public static var defaults: OutputPreferences {
        let config = RouteConfig.defaults
        return OutputPreferences(
            outputMap: .identity,
            smallSpeakers: config.smallSpeakers,
            crossoverHz: config.crossoverHz,
            lfeGainDb: config.lfeGainDb
        )
    }

    public static let crossoverRange: ClosedRange<Float> = 40...200
    public static let lfeGainRange: ClosedRange<Float> = -20...10
    public static let trimRange: ClosedRange<Float> = -12...12
    public static let delayRange: ClosedRange<Float> = 0...30
    public static let trimStep: Float = 0.5
    public static let delayStep: Float = 0.1
    public static let zeroCalibration = Array(repeating: Float(0), count: OutputChannel.allCases.count)

    /// Rounds before clamping, so a stored value is the nearest Float to its decimal step and stays in the engine range.
    private static func normalized(_ values: [Float], stepsPerUnit: Float, range: ClosedRange<Float>) -> [Float] {
        guard values.count == zeroCalibration.count else { return zeroCalibration }
        return values.map { value in
            guard value.isFinite else { return 0 }
            // Adding 0 turns -0 into +0, so -0.2 dB is stored and shown as 0.
            return ((value * stepsPerUnit).rounded() / stepsPerUnit).clamped(to: range) + 0
        }
    }

    private enum CodingKeys: String, CodingKey {
        case outputMap, smallSpeakers, crossoverHz, lfeGainDb, channelTrimDb, channelDelayMs
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        self.init(
            outputMap: try container.decode(OutputChannelMap.self, forKey: .outputMap),
            smallSpeakers: try container.decode(SpeakerMask.self, forKey: .smallSpeakers),
            crossoverHz: try container.decode(Float.self, forKey: .crossoverHz),
            lfeGainDb: try container.decode(Float.self, forKey: .lfeGainDb),
            channelTrimDb: try container.decodeIfPresent([Float].self, forKey: .channelTrimDb) ?? Self.zeroCalibration,
            channelDelayMs: try container.decodeIfPresent([Float].self, forKey: .channelDelayMs) ?? Self.zeroCalibration
        )
    }
}

public enum SettingsError: Error, Equatable, Sendable {
    case duplicateRoute(RouteKey)
    case tooManyRoutes(outputUID: String)
}

/// Route list in user order, route preferences per route key, output preferences per output UID.
/// Preferences outlive their route: removing and re-adding a route keeps its settings.
public struct SixfoldSettings: Equatable, Codable, Sendable {
    public static let maxRoutesPerOutput = Int(SF_MAX_ROUTES_PER_OUTPUT)

    public private(set) var routes: [RouteDefinition]
    public var routePreferences: [RouteKey: RoutePreferences]
    public var outputPreferences: [String: OutputPreferences]

    public init(
        routes: [RouteDefinition] = [],
        routePreferences: [RouteKey: RoutePreferences] = [:],
        outputPreferences: [String: OutputPreferences] = [:]
    ) {
        self.routes = []
        self.routePreferences = routePreferences
        self.outputPreferences = outputPreferences
        for route in routes where validate(route.key) == nil {
            self.routes.append(route)
        }
    }

    public static let empty = SixfoldSettings()

    public func route(_ key: RouteKey) -> RouteDefinition? {
        routes.first { $0.key == key }
    }

    public func routes(onOutput uid: String) -> [RouteDefinition] {
        routes.filter { $0.key.outputUID == uid }
    }

    /// Every output UID used by a route, in route order.
    public var outputUIDs: [String] {
        var seen = Set<String>()
        return routes.map(\.key.outputUID).filter { seen.insert($0).inserted }
    }

    public func preferences(for key: RouteKey) -> RoutePreferences {
        routePreferences[key] ?? .defaults
    }

    public func outputPreferences(for uid: String) -> OutputPreferences {
        outputPreferences[uid] ?? .defaults
    }

    /// `ignoring` is the route being replaced, so it neither counts as a duplicate nor towards the output limit.
    public func validate(_ key: RouteKey, ignoring: RouteKey? = nil) -> SettingsError? {
        let others = routes.filter { $0.key != ignoring }
        if others.contains(where: { $0.key == key }) {
            return .duplicateRoute(key)
        }
        if others.filter({ $0.key.outputUID == key.outputUID }).count >= Self.maxRoutesPerOutput {
            return .tooManyRoutes(outputUID: key.outputUID)
        }
        return nil
    }

    public mutating func addRoute(_ route: RouteDefinition) throws(SettingsError) {
        if let error = validate(route.key) {
            throw error
        }
        routes.append(route)
    }

    public mutating func removeRoute(_ key: RouteKey) {
        routes.removeAll { $0.key == key }
    }

    /// Changes the devices or the source of a route in place; the new route is off. Stored preferences of the new
    /// key win; otherwise the old ones carry over, without the input map when the input changed (also between a
    /// device and an app).
    public mutating func replaceRoute(_ key: RouteKey, with route: RouteDefinition) throws(SettingsError) {
        guard let index = routes.firstIndex(where: { $0.key == key }) else { return }
        if let error = validate(route.key, ignoring: key) {
            throw error
        }
        var route = route
        route.enabled = false
        routes[index] = route
        if route.key != key, routePreferences[route.key] == nil, var carried = routePreferences[key] {
            if route.key.inputUID != key.inputUID {
                carried.inputMap = nil
            }
            routePreferences[route.key] = carried
        }
    }

    public mutating func setEnabled(_ enabled: Bool, for key: RouteKey) {
        guard let index = routes.firstIndex(where: { $0.key == key }) else { return }
        routes[index].enabled = enabled
    }

    public mutating func updateNames(_ update: (RouteDefinition) -> RouteDefinition) {
        routes = routes.map(update)
    }

    private struct PreferenceEntry: Codable {
        var key: RouteKey
        var preferences: RoutePreferences
    }

    private enum CodingKeys: String, CodingKey {
        case routes, routePreferences, outputPreferences
    }

    public init(from decoder: Decoder) throws {
        let container = try decoder.container(keyedBy: CodingKeys.self)
        let entries = try container.decode([PreferenceEntry].self, forKey: .routePreferences)
        self.init(
            routes: try container.decode([RouteDefinition].self, forKey: .routes),
            routePreferences: Dictionary(entries.map { ($0.key, $0.preferences) }) { first, _ in first },
            outputPreferences: try container.decode([String: OutputPreferences].self, forKey: .outputPreferences)
        )
    }

    public func encode(to encoder: Encoder) throws {
        var container = encoder.container(keyedBy: CodingKeys.self)
        try container.encode(routes, forKey: .routes)
        let entries = routePreferences
            .map { PreferenceEntry(key: $0.key, preferences: $0.value) }
            .sorted { ($0.key.inputUID, $0.key.outputUID) < ($1.key.inputUID, $1.key.outputUID) }
        try container.encode(entries, forKey: .routePreferences)
        try container.encode(outputPreferences, forKey: .outputPreferences)
    }
}

extension RouteMode: Codable {}
extension SpeakerMask: Codable {}

extension InputChannelMap: Codable {
    public init(from decoder: Decoder) throws {
        let container = try decoder.singleValueContainer()
        guard let map = InputChannelMap(channels: try container.decode([UInt32?].self)) else {
            throw DecodingError.dataCorruptedError(in: container, debugDescription: "input map needs 8 entries with L and R")
        }
        self = map
    }

    public func encode(to encoder: Encoder) throws {
        var container = encoder.singleValueContainer()
        try container.encode(channels)
    }
}

extension OutputChannelMap: Codable {
    public init(from decoder: Decoder) throws {
        let container = try decoder.singleValueContainer()
        guard let map = OutputChannelMap(channels: try container.decode([UInt32].self)) else {
            throw DecodingError.dataCorruptedError(in: container, debugDescription: "output map needs 6 entries")
        }
        self = map
    }

    public func encode(to encoder: Encoder) throws {
        var container = encoder.singleValueContainer()
        try container.encode(channels)
    }
}

extension Comparable {
    func clamped(to range: ClosedRange<Self>) -> Self {
        min(max(self, range.lowerBound), range.upperBound)
    }
}

@MainActor
public protocol SettingsStore: AnyObject {
    func load() -> SixfoldSettings
    func save(_ settings: SixfoldSettings)
}

/// One JSON value under `settings.v3`. Missing or corrupt data loads as empty settings.
@MainActor
public final class UserDefaultsSettingsStore: SettingsStore {
    public static let key = "settings.v3"

    private let defaults: UserDefaults

    public init(defaults: UserDefaults) {
        self.defaults = defaults
        if defaults.object(forKey: Self.key) == nil, let migrated = LegacySettingsMigration(defaults: defaults).run() {
            save(migrated)
        }
    }

    public func load() -> SixfoldSettings {
        guard let data = defaults.data(forKey: Self.key),
              let settings = try? JSONDecoder().decode(SixfoldSettings.self, from: data)
        else { return .empty }
        return settings
    }

    public func save(_ settings: SixfoldSettings) {
        let encoder = JSONEncoder()
        encoder.outputFormatting = .sortedKeys
        guard let data = try? encoder.encode(settings) else { return }
        defaults.set(data, forKey: Self.key)
    }
}

/// Converts the M1/M2 keys (one route, per-input-UID maps, global intensity and bass management) once.
struct LegacySettingsMigration {
    enum Key {
        static let inputDeviceUID = "route.inputDeviceUID"
        static let outputDeviceUID = "route.outputDeviceUID"
        static let inputLeft = "route.inputLeft"
        static let inputRight = "route.inputRight"
        static let intensity = "route.intensity"
        static let smallMask = "route.smallMask"
        static let crossoverHz = "route.crossoverHz"
        static let lfeGainDb = "route.lfeGainDb"
        static let outputMaps = "route.outputMaps"
        static let inputMaps = "route.inputMaps"
        static let modes = "route.modes"
        static let detectHolds = "route.detectHolds"

        static let all = [
            inputDeviceUID, outputDeviceUID, inputLeft, inputRight, intensity, smallMask, crossoverHz, lfeGainDb,
            outputMaps, inputMaps, modes, detectHolds,
        ]
    }

    private static let unwired: Int64 = -1

    let defaults: UserDefaults

    /// nil when no legacy key exists; otherwise the converted settings, with every legacy key removed.
    func run() -> SixfoldSettings? {
        guard Key.all.contains(where: { defaults.object(forKey: $0) != nil }) else { return nil }
        let settings = convert()
        for key in Key.all {
            defaults.removeObject(forKey: key)
        }
        return settings
    }

    private func convert() -> SixfoldSettings {
        let inputUID = nonEmptyString(Key.inputDeviceUID)
        let outputUID = nonEmptyString(Key.outputDeviceUID)
        var inputMaps = readInputMaps()
        if let uid = inputUID, inputMaps[uid] == nil, let left = uint32(Key.inputLeft), let right = uint32(Key.inputRight),
           left != 0 || right != 1 {
            inputMaps[uid] = InputChannelMap(left: left, right: right)
        }
        let modes = readModes()
        let holds = readHolds()
        let fallback = RoutePreferences.defaults
        let intensity = float(Key.intensity) ?? fallback.intensity

        var settings = SixfoldSettings()
        if let outputUID {
            var inputUIDs = Set(inputMaps.keys).union(modes.keys).union(holds.keys)
            if let inputUID {
                try? settings.addRoute(RouteDefinition(key: RouteKey(inputUID: inputUID, outputUID: outputUID)))
                inputUIDs.insert(inputUID)
            }
            for uid in inputUIDs {
                settings.routePreferences[RouteKey(inputUID: uid, outputUID: outputUID)] = RoutePreferences(
                    inputMap: inputMaps[uid],
                    mode: modes[uid] ?? fallback.mode,
                    detectHold: holds[uid] ?? fallback.detectHold,
                    intensity: intensity
                )
            }
        }
        for (uid, map) in readOutputMaps() {
            var preferences = OutputPreferences.defaults
            preferences.outputMap = map
            settings.outputPreferences[uid] = preferences
        }
        if let outputUID {
            let base = settings.outputPreferences(for: outputUID)
            settings.outputPreferences[outputUID] = OutputPreferences(
                outputMap: base.outputMap,
                smallSpeakers: uint32(Key.smallMask).map(SpeakerMask.init(rawValue:)) ?? base.smallSpeakers,
                crossoverHz: float(Key.crossoverHz) ?? base.crossoverHz,
                lfeGainDb: float(Key.lfeGainDb) ?? base.lfeGainDb
            )
        }
        return settings
    }

    private func nonEmptyString(_ key: String) -> String? {
        defaults.string(forKey: key).flatMap { $0.isEmpty ? nil : $0 }
    }

    private func readOutputMaps() -> [String: OutputChannelMap] {
        guard let stored = defaults.dictionary(forKey: Key.outputMaps) else { return [:] }
        return stored.compactMapValues { value in
            guard let numbers = value as? [NSNumber] else { return nil }
            let channels = numbers.compactMap { UInt32(exactly: $0.int64Value) }
            return channels.count == numbers.count ? OutputChannelMap(channels: channels) : nil
        }
    }

    private func readInputMaps() -> [String: InputChannelMap] {
        guard let stored = defaults.dictionary(forKey: Key.inputMaps) else { return [:] }
        return stored.compactMapValues { value in
            guard let numbers = value as? [NSNumber] else { return nil }
            var channels: [UInt32?] = []
            for number in numbers {
                if number.int64Value == Self.unwired {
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

    private func readModes() -> [String: RouteMode] {
        guard let stored = defaults.dictionary(forKey: Key.modes) else { return [:] }
        return stored.compactMapValues { value in
            (value as? NSNumber).flatMap { Int32(exactly: $0.int64Value) }.flatMap(RouteMode.init(rawValue:))
        }
    }

    private func readHolds() -> [String: Float] {
        guard let stored = defaults.dictionary(forKey: Key.detectHolds) else { return [:] }
        return stored.compactMapValues { value in
            guard let number = value as? NSNumber, number.floatValue.isFinite else { return nil }
            return number.floatValue
        }
    }

    private func uint32(_ key: String) -> UInt32? {
        guard let number = defaults.object(forKey: key) as? NSNumber else { return nil }
        return UInt32(exactly: number.int64Value)
    }

    private func float(_ key: String) -> Float? {
        guard let number = defaults.object(forKey: key) as? NSNumber, number.floatValue.isFinite else { return nil }
        return number.floatValue
    }
}
