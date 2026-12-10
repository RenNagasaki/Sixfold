import Foundation
import SixfoldKit
import Testing

@MainActor
@Suite struct FeedbackWarningTests {
    let harness = Harness()

    var controller: RoutesController { harness.controller }

    static let english = "This route reads and writes channels 1, 2 of the same device. If the device passes its output back to its input (Loopback, BlackHole), this causes loud feedback."
    static let german = "Diese Route liest und schreibt die Kan\u{E4}le 1, 2 desselben Ger\u{E4}ts. Gibt das Ger\u{E4}t seinen Ausgang auf den Eingang zur\u{FC}ck (Loopback, BlackHole), entsteht eine laute R\u{FC}ckkopplung."

    @Test func overlappingSameDeviceChannelsWarnEverywhereButTheRouteStillRuns() async {
        harness.addRoutes(Fixtures.usbToUsb)
        let window = harness.makeWindow()
        let german = harness.makeWindow(l10n: Fixtures.german)
        window.select(.route(Fixtures.usbToUsb))
        german.select(.route(Fixtures.usbToUsb))

        #expect(controller.feedbackChannels(for: Fixtures.usbToUsb) == [0, 1])
        #expect(window.routeFeedbackWarning == Self.english)
        #expect(german.routeFeedbackWarning == Self.german)
        #expect(controller.canEnable(Fixtures.usbToUsb))

        await controller.enable(Fixtures.usbToUsb)

        #expect(controller.isEnabled(Fixtures.usbToUsb))
        #expect(harness.makeMenu().rows.map(\.warningText) == [Self.english])
        window.select(.output("usb"))
        #expect(window.outputFeedbackWarning == Self.english)
    }

    @Test func separatedChannelsClearTheWarning() {
        harness.addRoutes(Fixtures.usbToUsb)

        #expect(controller.setOutputMap(.contiguous(from: 2), for: "usb"))

        let window = harness.makeWindow()
        window.select(.route(Fixtures.usbToUsb))
        #expect(controller.feedbackChannels(for: Fixtures.usbToUsb) == [])
        #expect(window.routeFeedbackWarning == nil)
        #expect(harness.makeMenu().rows.map(\.warningText) == [nil])
        window.select(.output("usb"))
        #expect(window.outputFeedbackWarning == nil)
    }

    @Test func aPartialOverlapNamesOnlyTheSharedChannel() {
        harness.addRoutes(Fixtures.usbToUsb)

        #expect(controller.setOutputMap(.contiguous(from: 1), for: "usb"))

        #expect(controller.feedbackChannels(for: Fixtures.usbToUsb) == [1])
        let window = harness.makeWindow()
        window.select(.route(Fixtures.usbToUsb))
        #expect(window.routeFeedbackWarning?.hasPrefix("This route reads and writes channels 2 of") == true)
    }

    @Test func twoDifferentDevicesNeverWarnEvenWithTheSameChannelNumbers() {
        harness.addRoutes(Fixtures.loopbackToUsb)
        let window = harness.makeWindow()
        window.select(.route(Fixtures.loopbackToUsb))

        #expect(controller.feedbackChannels(for: Fixtures.loopbackToUsb) == [])
        #expect(window.routeFeedbackWarning == nil)
        #expect(harness.makeMenu().rows.map(\.warningText) == [nil])
        window.select(.output("usb"))
        #expect(window.outputFeedbackWarning == nil)
    }

    @Test func theAddRouteDraftWarnsOnlyForTheSameDevice() {
        let window = harness.makeWindow()
        window.newRouteInputUID = "usb"
        #expect(window.addRouteWarningText == nil)

        window.newRouteOutputUID = "usb"
        #expect(window.addRouteWarningText == Self.english)
        #expect(window.canAddRoute)

        window.newRouteInputUID = "loopback"
        #expect(window.addRouteWarningText == nil)
    }
}
