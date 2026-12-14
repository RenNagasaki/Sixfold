import ServiceManagement
import SixfoldKit
import Testing

@MainActor
@Suite struct LoginItemTests {
    @Test func isOnPerStatus() {
        let expected: [(LoginItemStatus, Bool)] = [
            (.enabled, true), (.requiresApproval, true), (.disabled, false), (.unavailable, false),
        ]
        for (status, isOn) in expected {
            #expect(AutostartModel(loginItem: FakeLoginItem(status: status)).isOn == isOn)
        }
    }

    @Test func isAvailableIsFalseOnlyForUnavailable() {
        let expected: [(LoginItemStatus, Bool)] = [
            (.enabled, true), (.requiresApproval, true), (.disabled, true), (.unavailable, false),
        ]
        for (status, available) in expected {
            #expect(AutostartModel(loginItem: FakeLoginItem(status: status)).isAvailable == available)
        }
    }

    @Test func needsApprovalOnlyForRequiresApproval() {
        #expect(AutostartModel(loginItem: FakeLoginItem(status: .requiresApproval)).needsApproval)
        #expect(!AutostartModel(loginItem: FakeLoginItem(status: .enabled)).needsApproval)
    }

    @Test func setOnRegistersOnceAndShowsRefreshedStatus() {
        let item = FakeLoginItem(status: .disabled)
        let model = AutostartModel(loginItem: item)

        model.setOn(true)

        #expect(item.registerCalls == 1)
        #expect(model.status == .enabled)
        #expect(model.isOn)
        #expect(model.error == nil)
    }

    @Test func setOffUnregistersOnce() {
        let item = FakeLoginItem(status: .enabled)
        let model = AutostartModel(loginItem: item)

        model.setOn(false)

        #expect(item.unregisterCalls == 1)
        #expect(model.status == .disabled)
        #expect(!model.isOn)
    }

    @Test func registerFailureSetsErrorAndKeepsRealStatus() {
        let item = FakeLoginItem(status: .disabled)
        item.registerFails = true
        let model = AutostartModel(loginItem: item)

        model.setOn(true)

        #expect(model.error == .registerFailed)
        #expect(model.status == .disabled)
        #expect(!model.isOn)
    }

    @Test func unregisterFailureSetsErrorAndKeepsRealStatus() {
        let item = FakeLoginItem(status: .enabled)
        item.unregisterFails = true
        let model = AutostartModel(loginItem: item)

        model.setOn(false)

        #expect(model.error == .unregisterFailed)
        #expect(model.status == .enabled)
        #expect(model.isOn)
    }

    @Test func successAfterFailureClearsError() {
        let item = FakeLoginItem(status: .disabled)
        item.registerFails = true
        let model = AutostartModel(loginItem: item)
        model.setOn(true)
        item.registerFails = false

        model.setOn(true)

        #expect(model.error == nil)
        #expect(model.status == .enabled)
    }

    @Test func refreshPicksUpExternalChange() {
        let item = FakeLoginItem(status: .enabled)
        let model = AutostartModel(loginItem: item)
        item.status = .disabled

        model.refresh()

        #expect(model.status == .disabled)
    }

    @Test func openSystemSettingsForwards() {
        let item = FakeLoginItem(status: .requiresApproval)
        AutostartModel(loginItem: item).openSystemSettings()
        #expect(item.settingsOpened == 1)
    }

    @Test func serviceManagementStatusMapping() {
        #expect(ServiceManagementLoginItem.map(.enabled) == .enabled)
        #expect(ServiceManagementLoginItem.map(.requiresApproval) == .requiresApproval)
        #expect(ServiceManagementLoginItem.map(.notRegistered) == .disabled)
        #expect(ServiceManagementLoginItem.map(.notFound) == .disabled)
        #expect(ServiceManagementLoginItem.map(SMAppService.Status(rawValue: 999)!) == .unavailable)
    }
}
