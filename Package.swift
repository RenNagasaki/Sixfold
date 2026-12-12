// swift-tools-version:6.0
import Foundation
import PackageDescription

let infoPlist = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
    .appendingPathComponent("Support/Info.plist").path

let package = Package(
    name: "Sixfold",
    defaultLocalization: "en",
    platforms: [.macOS(.v14)],
    products: [
        .executable(name: "SixfoldApp", targets: ["SixfoldApp"]),
    ],
    targets: [
        .target(
            name: "SixfoldCore",
            path: "Sources/SixfoldCore"
        ),
        .target(
            name: "SixfoldEngine",
            dependencies: ["SixfoldCore"],
            path: "Sources/SixfoldEngine",
            linkerSettings: [
                .linkedFramework("CoreAudio"),
                .linkedFramework("AudioToolbox"),
                .linkedFramework("CoreFoundation"),
            ]
        ),
        .target(
            name: "SixfoldKit",
            dependencies: ["SixfoldEngine"],
            path: "Sources/SixfoldKit",
            exclude: ["CLAUDE.md", "app-routes.md"],
            resources: [.process("Resources")]
        ),
        .executableTarget(
            name: "SixfoldApp",
            dependencies: ["SixfoldKit"],
            path: "Sources/SixfoldApp",
            linkerSettings: [
                .unsafeFlags(["-Xlinker", "-sectcreate", "-Xlinker", "__TEXT", "-Xlinker", "__info_plist", "-Xlinker", infoPlist]),
            ]
        ),
        .testTarget(
            name: "SixfoldKitTests",
            dependencies: ["SixfoldKit"],
            path: "Tests/SixfoldKitTests"
        ),
    ],
    cxxLanguageStandard: .cxx20
)
