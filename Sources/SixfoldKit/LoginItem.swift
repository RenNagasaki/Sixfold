import Observation
import ServiceManagement

public enum LoginItemStatus: Equatable, Sendable {
    case enabled, disabled, requiresApproval, unavailable
}

@MainActor
public protocol LoginItem {
    var status: LoginItemStatus { get }
    func register() throws
    func unregister() throws
    func openSystemSettings()
}

@MainActor
public final class ServiceManagementLoginItem: LoginItem {
    public init() {}

    public var status: LoginItemStatus { Self.map(SMAppService.mainApp.status) }

    public func register() throws {
        try SMAppService.mainApp.register()
    }

    public func unregister() throws {
        try SMAppService.mainApp.unregister()
    }

    public func openSystemSettings() {
        SMAppService.openSystemSettingsLoginItems()
    }

    public nonisolated static func map(_ status: SMAppService.Status) -> LoginItemStatus {
        switch status {
        case .enabled: .enabled
        case .requiresApproval: .requiresApproval
        // Ad-hoc builds report .notFound before the first register.
        case .notRegistered, .notFound: .disabled
        @unknown default: .unavailable
        }
    }
}

public enum AutostartError: Equatable, Sendable {
    case registerFailed, unregisterFailed
}

@Observable
@MainActor
public final class AutostartModel {
    public private(set) var status: LoginItemStatus
    public private(set) var error: AutostartError?
    @ObservationIgnored private let loginItem: any LoginItem

    public init(loginItem: any LoginItem) {
        self.loginItem = loginItem
        status = loginItem.status
    }

    public var isOn: Bool { status == .enabled || status == .requiresApproval }
    public var isAvailable: Bool { status != .unavailable }
    public var needsApproval: Bool { status == .requiresApproval }

    public func refresh() {
        status = loginItem.status
    }

    public func setOn(_ on: Bool) {
        do {
            if on {
                try loginItem.register()
            } else {
                try loginItem.unregister()
            }
            error = nil
        } catch {
            self.error = on ? .registerFailed : .unregisterFailed
        }
        refresh()
    }

    public func openSystemSettings() {
        loginItem.openSystemSettings()
    }
}
