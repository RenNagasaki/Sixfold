import SixfoldKit
import Testing

@MainActor
@Suite struct CoreRouteEngineBridgeTests {
    @Test func statsOfAnUnknownRouteThrowRouteNotFound() {
        let engine = CoreRouteEngine()
        #expect(throws: EngineError.routeNotFound) {
            _ = try engine.routeStats(RouteID(rawValue: 1))
        }
        #expect(throws: EngineError.routeNotFound) {
            _ = try engine.outputStats(outputUID: "no such output")
        }
    }

    @Test func addRouteWithAnEmptyUIDThrowsInvalidArgument() {
        let engine = CoreRouteEngine()
        #expect(throws: EngineError.invalidArgument) {
            _ = try engine.addRoute(.defaults, inputUID: "", outputUID: "sixfold.test.out")
        }
        #expect(throws: EngineError.invalidArgument) {
            _ = try engine.addRoute(.defaults, inputUID: "sixfold.test.in", outputUID: "")
        }
    }

    @Test func calibrationReachesTheEngineThroughTheCArrays() throws {
        let engine = CoreRouteEngine()
        let zeros: [Float] = [0, 0, 0, 0, 0, 0]
        #expect(throws: EngineError.routeNotFound) {
            try engine.setCalibration(outputUID: "sixfold.test.absent.out", trimDb: zeros, delayMs: zeros)
        }
        _ = try engine.addRoute(.defaults, inputUID: "sixfold.test.absent.in", outputUID: "sixfold.test.absent.out")

        try engine.setCalibration(outputUID: "sixfold.test.absent.out", trimDb: [12, -12, 0, 1.5, 0, 0], delayMs: [0, 30, 0, 0, 0, 2.5])

        #expect(throws: EngineError.invalidArgument) {
            try engine.setCalibration(outputUID: "sixfold.test.absent.out", trimDb: [0, 0, 0, 0, 0, 12.5], delayMs: zeros)
        }
        #expect(throws: EngineError.invalidArgument) {
            try engine.setCalibration(outputUID: "sixfold.test.absent.out", trimDb: zeros, delayMs: [0, 0, 0, 0, 0, 30.5])
        }
    }

    @Test func aRouteToUnknownDevicesWaitsUntilItIsRemoved() throws {
        let engine = CoreRouteEngine()
        let first = try engine.addRoute(.defaults, inputUID: "sixfold.test.absent.in", outputUID: "sixfold.test.absent.out")
        #expect(first == RouteID(rawValue: 1))
        let stats = try engine.routeStats(first)
        #expect(stats.state == .waitingDevice)
        #expect(stats.lastError == .deviceNotFound)
        #expect(stats.restarts == 0)
        #expect(throws: EngineError.duplicateRoute) {
            _ = try engine.addRoute(.defaults, inputUID: "sixfold.test.absent.in", outputUID: "sixfold.test.absent.out")
        }

        try engine.removeRoute(first)
        #expect(throws: EngineError.routeNotFound) {
            _ = try engine.routeStats(first)
        }
        #expect(throws: EngineError.routeNotFound) {
            try engine.removeRoute(first)
        }
        let second = try engine.addRoute(.defaults, inputUID: "sixfold.test.absent.in", outputUID: "sixfold.test.absent.out")
        #expect(second == RouteID(rawValue: 2))
        try engine.removeRoute(second)
    }
}
