import AVFoundation

public enum MicrophonePermissionStatus: Equatable, Sendable {
    case undetermined, granted, denied
}

@MainActor
public protocol MicrophonePermission: AnyObject {
    var status: MicrophonePermissionStatus { get }
    func request() async -> Bool
}

@MainActor
public final class AVCaptureMicrophonePermission: MicrophonePermission {
    public init() {}

    public var status: MicrophonePermissionStatus {
        switch AVCaptureDevice.authorizationStatus(for: .audio) {
        case .authorized: .granted
        case .notDetermined: .undetermined
        default: .denied
        }
    }

    public func request() async -> Bool {
        let granted = await withCheckedContinuation { continuation in
            AVCaptureDevice.requestAccess(for: .audio) { granted in
                continuation.resume(returning: granted)
            }
        }
        return granted
    }
}
