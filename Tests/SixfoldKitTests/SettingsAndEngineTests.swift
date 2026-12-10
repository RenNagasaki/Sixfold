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
