import AudioToolbox
import CoreAudio
import Foundation

/// Input map of an app route from the tapped device's preferred output channel layout.
public enum AppInputMap {
    /// `layout` holds one label per device output channel; only the first `channels` (the tapped stream, which is
    /// the device's first output stream) count. Falls back to `InputChannelMap.defaultMap` when L or R is unlabelled.
    public static func map(layout: [AudioChannelLabel], channels: Int) -> InputChannelMap {
        let labels = Array(layout.prefix(max(channels, 0)))
        func channel(_ label: AudioChannelLabel) -> UInt32? {
            labels.firstIndex(of: label).map { UInt32($0) }
        }
        guard let left = channel(kAudioChannelLabel_Left), let right = channel(kAudioChannelLabel_Right) else {
            return .defaultMap(inputChannels: channels)
        }
        let sideLeft = channel(kAudioChannelLabel_LeftSurround) ?? channel(kAudioChannelLabel_LeftSurroundDirect)
        let sideRight = channel(kAudioChannelLabel_RightSurround) ?? channel(kAudioChannelLabel_RightSurroundDirect)
        let rearLeft = channel(kAudioChannelLabel_RearSurroundLeft)
        let rearRight = channel(kAudioChannelLabel_RearSurroundRight)

        var map = InputChannelMap(left: left, right: right)
        map[.center] = channel(kAudioChannelLabel_Center)
        map[.lfe] = channel(kAudioChannelLabel_LFEScreen)
        if sideLeft != nil || sideRight != nil {
            map[.leftSurround] = sideLeft
            map[.rightSurround] = sideRight
            map[.leftBack] = rearLeft
            map[.rightBack] = rearRight
        } else {
            map[.leftSurround] = rearLeft
            map[.rightSurround] = rearRight
        }
        return map
    }

    /// Channel labels of a layout; a layout given as a tag or a bitmap is expanded through AudioToolbox.
    /// Returns an empty list when the tag cannot be expanded.
    public static func labels(
        layoutTag: AudioChannelLayoutTag,
        bitmap: AudioChannelBitmap,
        descriptions: [AudioChannelLabel]
    ) -> [AudioChannelLabel] {
        switch layoutTag {
        case kAudioChannelLayoutTag_UseChannelDescriptions:
            return descriptions
        case kAudioChannelLayoutTag_UseChannelBitmap:
            var specifier = bitmap.rawValue
            return expanded(property: kAudioFormatProperty_ChannelLayoutForBitmap, specifier: &specifier)
        default:
            var specifier = layoutTag
            return expanded(property: kAudioFormatProperty_ChannelLayoutForTag, specifier: &specifier)
        }
    }

    /// Labels of a raw `AudioChannelLayout` as read from the HAL (variable length).
    public static func labels(of layout: UnsafeRawPointer) -> [AudioChannelLabel] {
        let header = layout.load(as: AudioChannelLayout.self)
        return labels(
            layoutTag: header.mChannelLayoutTag,
            bitmap: header.mChannelBitmap,
            descriptions: descriptionLabels(of: layout, count: Int(header.mNumberChannelDescriptions))
        )
    }

    private static func descriptionLabels(of layout: UnsafeRawPointer, count: Int) -> [AudioChannelLabel] {
        guard count > 0, let offset = MemoryLayout<AudioChannelLayout>.offset(of: \.mChannelDescriptions) else { return [] }
        let first = (layout + offset).assumingMemoryBound(to: AudioChannelDescription.self)
        return (0..<count).map { first[$0].mChannelLabel }
    }

    private static func expanded<Specifier: BitwiseCopyable>(property: AudioFormatPropertyID, specifier: inout Specifier) -> [AudioChannelLabel] {
        let specifierSize = UInt32(MemoryLayout<Specifier>.size)
        var size: UInt32 = 0
        guard AudioFormatGetPropertyInfo(property, specifierSize, &specifier, &size) == noErr,
              size >= UInt32(MemoryLayout<AudioChannelLayout>.size) else { return [] }
        let raw = UnsafeMutableRawPointer.allocate(byteCount: Int(size), alignment: MemoryLayout<AudioChannelLayout>.alignment)
        defer { raw.deallocate() }
        guard AudioFormatGetProperty(property, specifierSize, &specifier, &size, raw) == noErr else { return [] }
        let header = raw.load(as: AudioChannelLayout.self)
        return descriptionLabels(of: raw, count: Int(header.mNumberChannelDescriptions))
    }
}
