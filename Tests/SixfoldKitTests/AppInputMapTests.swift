import CoreAudio
import SixfoldKit
import Testing

@Suite struct AppInputMapTests {
    private let left = kAudioChannelLabel_Left
    private let right = kAudioChannelLabel_Right
    private let center = kAudioChannelLabel_Center
    private let lfe = kAudioChannelLabel_LFEScreen
    private let surroundLeft = kAudioChannelLabel_LeftSurround
    private let surroundRight = kAudioChannelLabel_RightSurround
    private let rearLeft = kAudioChannelLabel_RearSurroundLeft
    private let rearRight = kAudioChannelLabel_RearSurroundRight
    private let directLeft = kAudioChannelLabel_LeftSurroundDirect
    private let directRight = kAudioChannelLabel_RightSurroundDirect
    private let unknown = kAudioChannelLabel_Unknown

    @Test func stereoDeviceWiresLAndR() {
        let map = AppInputMap.map(layout: [left, right], channels: 2)

        #expect(map.channels == [0, 1, nil, nil, nil, nil, nil, nil])
    }

    @Test func fivePointOneOnDeviceChannelsThreeToEight() {
        let layout = [unknown, unknown, left, right, center, lfe, surroundLeft, surroundRight]

        let map = AppInputMap.map(layout: layout, channels: 8)

        #expect(map.channels == [2, 3, 4, 5, 6, 7, nil, nil])
    }

    @Test func sevenPointOneWiresEveryRole() {
        let layout = [left, right, center, lfe, surroundLeft, surroundRight, rearLeft, rearRight]

        let map = AppInputMap.map(layout: layout, channels: 8)

        #expect(map.channels == [0, 1, 2, 3, 4, 5, 6, 7])
    }

    @Test func onlyTheTappedStreamCounts() {
        let layout = [left, right, center, lfe, surroundLeft, surroundRight, unknown, unknown]

        let map = AppInputMap.map(layout: layout, channels: 2)

        #expect(map.channels == [0, 1, nil, nil, nil, nil, nil, nil])
    }

    @Test func labelsBeyondTheTappedStreamDoNotWireLAndR() {
        let layout = [unknown, unknown, left, right, center, lfe, surroundLeft, surroundRight]

        let map = AppInputMap.map(layout: layout, channels: 2)

        #expect(map == InputChannelMap.defaultMap(inputChannels: 2))
        #expect(map.channels == [0, 1, nil, nil, nil, nil, nil, nil])
    }

    @Test func rearLabelsWithoutSideLabelsGoToLsAndRs() {
        let layout = [left, right, center, lfe, rearLeft, rearRight]

        let map = AppInputMap.map(layout: layout, channels: 6)

        #expect(map.channels == [0, 1, 2, 3, 4, 5, nil, nil])
    }

    @Test func sideAndRearLabelsPutRearOnLbAndRb() {
        let layout = [left, right, center, lfe, rearLeft, rearRight, directLeft, directRight]

        let map = AppInputMap.map(layout: layout, channels: 8)

        #expect(map.channels == [0, 1, 2, 3, 6, 7, 4, 5])
    }

    @Test func layoutTagIsExpanded() {
        let labels = AppInputMap.labels(layoutTag: kAudioChannelLayoutTag_MPEG_5_1_A, bitmap: [], descriptions: [])

        #expect(labels == [left, right, center, lfe, surroundLeft, surroundRight])
        #expect(AppInputMap.map(layout: labels, channels: 6).channels == [0, 1, 2, 3, 4, 5, nil, nil])
    }

    @Test func channelDescriptionsArePassedThrough() {
        let labels = AppInputMap.labels(
            layoutTag: kAudioChannelLayoutTag_UseChannelDescriptions,
            bitmap: [],
            descriptions: [right, left]
        )

        #expect(labels == [right, left])
    }

    @Test func unlabelledEightChannelsUseTheDefaultMap() {
        let map = AppInputMap.map(layout: Array(repeating: unknown, count: 8), channels: 8)

        #expect(map.channels == [0, 1, 2, 3, 4, 5, 6, 7])
    }

    @Test func layoutWithoutRightUsesTheDefaultMap() {
        let layout = [left, unknown, center, lfe, surroundLeft, surroundRight]

        let map = AppInputMap.map(layout: layout, channels: 6)

        #expect(map.channels == [0, 1, 2, 3, 4, 5, nil, nil])
    }

    @Test func emptyLayoutOnFourChannelsUsesTheDefaultMap() {
        #expect(AppInputMap.map(layout: [], channels: 4).channels == [0, 1, nil, nil, nil, nil, nil, nil])
    }
}
