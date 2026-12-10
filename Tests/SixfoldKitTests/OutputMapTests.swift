import Foundation
import SixfoldKit
import Testing

@Suite struct OutputChannelMapTests {
    @Test func contiguousMapStartsAtTheGivenChannel() {
        #expect(OutputChannelMap.identity.channels == [0, 1, 2, 3, 4, 5])
        #expect(OutputChannelMap.contiguous(from: 2).channels == [2, 3, 4, 5, 6, 7])
        #expect(OutputChannelMap.contiguous(from: 2).contiguousStart == 2)
        #expect(OutputChannelMap(channels: [2, 3, 4, 5, 7, 6])?.contiguousStart == nil)
    }

    @Test func mapNeedsExactlySixEntries() {
        #expect(OutputChannelMap(channels: [0, 1, 2, 3, 4]) == nil)
        #expect(OutputChannelMap(channels: [0, 1, 2, 3, 4, 5, 6]) == nil)
    }

    @Test func firstChannelOptionsLeaveRoomForSixChannels() {
        #expect(OutputChannelMap.firstChannelOptions(outputChannels: 8) == [0, 1, 2])
        #expect(OutputChannelMap.firstChannelOptions(outputChannels: 6) == [0])
        #expect(OutputChannelMap.firstChannelOptions(outputChannels: 5) == [])
    }

    @Test func problemsAreReportedRangeFirstThenDuplicates() {
        let both = OutputChannelMap(channels: [0, 0, 2, 3, 4, 9])!

        #expect(both.problem(outputChannels: 8) == .outOfRange(.rightSurround, channel: 9, available: 8))
        #expect(both.problem(outputChannels: 10) == .duplicate(.left, .right, channel: 0))
        #expect(OutputChannelMap.contiguous(from: 2).problem(outputChannels: 8) == nil)
        #expect(OutputChannelMap.contiguous(from: 2).problem(outputChannels: 7) == .outOfRange(.rightSurround, channel: 7, available: 7))
    }
}
