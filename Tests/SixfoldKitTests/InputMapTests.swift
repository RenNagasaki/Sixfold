import Foundation
import SixfoldKit
import Testing

@Suite struct InputChannelMapTests {
    @Test(arguments: [
        (UInt32(0), 1, [UInt32(0), 0, nil, nil, nil, nil, nil, nil] as [UInt32?]),
        (0, 2, [0, 1, nil, nil, nil, nil, nil, nil]),
        (0, 6, [0, 1, 2, 3, 4, 5, nil, nil]),
        (0, 8, [0, 1, 2, 3, 4, 5, 6, 7]),
        (0, 10, [0, 1, 2, 3, 4, 5, 6, 7]),
        (2, 2, [2, 2, nil, nil, nil, nil, nil, nil]),
        (2, 6, [2, 3, 4, 5, nil, nil, nil, nil]),
        (2, 8, [2, 3, 4, 5, 6, 7, nil, nil]),
        (2, 10, [2, 3, 4, 5, 6, 7, 8, 9]),
    ])
    func contiguousWiresRolesWhileTheChannelExists(first: UInt32, channels: Int, expected: [UInt32?]) {
        #expect(InputChannelMap.contiguous(from: first, channelCount: channels).channels == expected)
    }

    @Test func firstChannelOptionsKeepRoomForLAndR() {
        #expect(InputChannelMap.firstChannelOptions(inputChannels: 8) == [0, 1, 2, 3, 4, 5, 6])
        #expect(InputChannelMap.firstChannelOptions(inputChannels: 2) == [0])
        #expect(InputChannelMap.firstChannelOptions(inputChannels: 1) == [0])
        #expect(InputChannelMap.firstChannelOptions(inputChannels: 0) == [])
    }

    @Test func oneChannelDeviceGivesMonoWithoutExtras() {
        let map = InputChannelMap.contiguous(from: 0, channelCount: 1)

        #expect(map.left == 0)
        #expect(map.right == 0)
        #expect(map.wiredRoles == [.left, .right])
        #expect(map.problem(inputChannels: 1) == nil)
        #expect(map.contiguousStart(inputChannels: 1) == 0)
    }

    @Test func mapNeedsEightEntriesWithLAndR() {
        #expect(InputChannelMap(channels: [0, 1, nil, nil, nil, nil, nil]) == nil)
        #expect(InputChannelMap(channels: [nil, 1, nil, nil, nil, nil, nil, nil]) == nil)
        #expect(InputChannelMap(channels: [0, nil, nil, nil, nil, nil, nil, nil]) == nil)
        #expect(InputChannelMap(channels: [0, 1, nil, nil, nil, nil, nil, nil]) == InputChannelMap(left: 0, right: 1))
    }

    @Test func contiguousStartDependsOnTheDevice() {
        let six = InputChannelMap.contiguous(from: 0, channelCount: 6)

        #expect(six.contiguousStart(inputChannels: 6) == 0)
        #expect(six.contiguousStart(inputChannels: 8) == nil)
        #expect(InputChannelMap(left: 2, right: 3).contiguousStart(inputChannels: 6) == nil)
        #expect(InputChannelMap(left: 2, right: 3).contiguousStart(inputChannels: 4) == 2)
    }

    @Test func problemsAreReportedRangeFirstThenDuplicates() {
        let both = InputChannelMap(channels: [0, 1, 0, nil, nil, nil, nil, 9])!

        #expect(both.problem(inputChannels: 8) == .outOfRange(.rightBack, channel: 9, available: 8))
        #expect(both.problem(inputChannels: 10) == .duplicate(.left, .center, channel: 0))
    }

    @Test func extraEqualToROrAnotherExtraIsADuplicate() {
        #expect(InputChannelMap(channels: [0, 1, 1, nil, nil, nil, nil, nil])!.problem(inputChannels: 8)
            == .duplicate(.right, .center, channel: 1))
        #expect(InputChannelMap(channels: [0, 1, 2, nil, 5, 5, nil, nil])!.problem(inputChannels: 8)
            == .duplicate(.leftSurround, .rightSurround, channel: 5))
    }

    @Test func lEqualToRWithExtrasIsAllowed() {
        let mono = InputChannelMap(channels: [0, 0, 2, 3, 4, 5, nil, nil])!

        #expect(mono.problem(inputChannels: 6) == nil)
    }

    @Test func unwiredRolesNeverCountAsOutOfRange() {
        #expect(InputChannelMap(left: 0, right: 1).problem(inputChannels: 2) == nil)
        #expect(InputChannelMap(left: 0, right: 2).problem(inputChannels: 2) == .outOfRange(.right, channel: 2, available: 2))
    }

    @Test(arguments: [
        (1, [UInt32(0), 0, nil, nil, nil, nil, nil, nil] as [UInt32?]),
        (2, [0, 1, nil, nil, nil, nil, nil, nil]),
        (4, [0, 1, nil, nil, nil, nil, nil, nil]),
        (6, [0, 1, 2, 3, 4, 5, nil, nil]),
        (8, [0, 1, 2, 3, 4, 5, 6, 7]),
        (10, [0, 1, nil, nil, nil, nil, nil, nil]),
        (18, [0, 1, nil, nil, nil, nil, nil, nil]),
    ])
    func defaultExtrasOnlyOnSixOrEightChannelDevices(channels: Int, expected: [UInt32?]) {
        #expect(InputChannelMap.defaultMap(inputChannels: channels).channels == expected)
    }

    @Test func unknownDeviceDefaultsToLAndROnly() {
        #expect(InputChannelMap.defaultMap(inputChannels: nil) == InputChannelMap(left: 0, right: 1))
    }
}
