import AppKit

/// Finds an installed app by bundle id, so a saved app route shows its icon while the app is not running.
@MainActor
public protocol AppLocator: AnyObject {
    func applicationURL(bundleID: String) -> URL?
}

@MainActor
public final class WorkspaceAppLocator: AppLocator {
    public init() {}

    public func applicationURL(bundleID: String) -> URL? {
        NSWorkspace.shared.urlForApplication(withBundleIdentifier: bundleID)
    }
}
