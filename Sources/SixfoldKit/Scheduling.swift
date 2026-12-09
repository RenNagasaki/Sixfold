import Foundation

@MainActor
public protocol RepeatingScheduler: AnyObject {
    var isRunning: Bool { get }
    func start(every interval: TimeInterval, _ action: @escaping @MainActor @Sendable () -> Void)
    func stop()
}

@MainActor
public final class TimerScheduler: RepeatingScheduler {
    private var timer: Timer?

    public init() {}

    public var isRunning: Bool { timer != nil }

    public func start(every interval: TimeInterval, _ action: @escaping @MainActor @Sendable () -> Void) {
        stop()
        let timer = Timer(timeInterval: interval, repeats: true) { _ in
            MainActor.assumeIsolated {
                action()
            }
        }
        timer.tolerance = interval / 10
        // Common modes keep the timer firing while the menu window tracks the mouse.
        RunLoop.main.add(timer, forMode: .common)
        self.timer = timer
    }

    public func stop() {
        timer?.invalidate()
        timer = nil
    }
}

@MainActor
public protocol WallClock: AnyObject {
    var now: Date { get }
}

@MainActor
public final class SystemClock: WallClock {
    public init() {}

    public var now: Date { Date() }
}

@MainActor
public protocol ActivityGuard: AnyObject {
    var isHeld: Bool { get }
    func begin()
    func end()
}

@MainActor
public final class ProcessActivityGuard: ActivityGuard {
    private var token: NSObjectProtocol?

    public init() {}

    public var isHeld: Bool { token != nil }

    public func begin() {
        guard token == nil else { return }
        token = ProcessInfo.processInfo.beginActivity(options: .userInitiated, reason: "Sixfold route running")
    }

    public func end() {
        guard let token else { return }
        ProcessInfo.processInfo.endActivity(token)
        self.token = nil
    }
}
