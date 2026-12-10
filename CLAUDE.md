# Sixfold
<!-- developer-index: v1 -->
As of: 2026-12-10

- Product: open-source macOS menu bar app that upmixes stereo to 5.1 in real time and passes real 5.1/7.1
  input through (auto-detected, manual override) (AGPL-3.0).
- Users: people who route desktop audio through virtual devices (Loopback, BlackHole) to a 5.1 interface.
- Stack: C++20 DSP core and engine (CMake + SwiftPM), Swift (tools 6.0) / SwiftUI app, macOS 14.2+, arm64.
- System boundary: CoreAudio HAL only (device list, IOProcs, property listeners); no network, no per-app capture.

## Units

| Unit | What | Area file |
|---|---|---|
| `Sources/SixfoldCore` | C++ DSP core, no OS dependency, headers `include/sixfold/*.hpp` | `Sources/SixfoldCore/CLAUDE.md` |
| `Sources/SixfoldEngine` | C++ engine on the HAL + C API `include/sixfold_engine.h` (only interface to Swift) | `Sources/SixfoldEngine/CLAUDE.md` |
| `Sources/SixfoldKit` | Swift protocols + implementations: engine wrapper, devices, settings, soak log, view model, L10n | `Sources/SixfoldKit/CLAUDE.md` |
| `Sources/SixfoldApp` | SwiftUI `MenuBarExtra`, wires Kit implementations by constructor injection | `Sources/SixfoldKit/CLAUDE.md` |
| `tools/render` | `sixfold-render`: offline upmix of a stereo WAV to 6 channels (CMake only) | - |

Tests: `Tests/CoreTests`, `Tests/EngineTests` (doctest, vendored in `ThirdParty/doctest`),
`Tests/SixfoldKitTests` (Swift Testing). Read the area file before working in a unit.

## Commands
- Check: `node .claude/verify.js`; `VERIFY_LEVEL=quick` during work. Runs cmake configure
  (`-DSIXFOLD_LONG_TESTS=ON` full, `OFF` quick), cmake build, ctest, `swift build --build-tests`, `swift test`,
  `tools/make-app.sh debug .build/verify-app`, `codesign --verify --strict`.
- Jobs: `SIXFOLD_JOBS` (default 80 % of cores) caps every step. `swift test --num-workers` caps only XCTest;
  Swift Testing needs `SWT_EXPERIMENTAL_MAXIMUM_PARALLELIZATION_WIDTH` (verify sets it).
- Long tests (1 h simulated drift runs, core only; the engine has no long suite): configure with
  `-DSIXFOLD_LONG_TESTS=ON`, run `build/sixfold_core_tests --test-suite=long`.
- App: `tools/make-app.sh <debug|release> <out dir>` -> ad-hoc signed `Sixfold.app`; manual tests use
  `tools/make-app.sh release dist` (`dist/` is git-ignored).
- CMake: RelWithDebInfo with `NDEBUG` removed (asserts stay on), `-Wall -Wextra -Werror`; engine tests link
  ASan copies `sixfold_core_asan`/`sixfold_engine_asan`.
- No CI. Full verify runs once per tree on `main` in the main checkout.

## Conventions
- Swift never runs on the audio thread; the audio thread never allocates, locks, logs or calls the OS
  (details: `Sources/SixfoldEngine/CLAUDE.md`).
- C API structs are append-only. All user-facing strings localized en + de. DI by constructor, protocols +
  implementations in the Kit, events via `AsyncStream`.
- Tests are deterministic: simulated clocks (`Tests/CoreTests/clock_sim.hpp`), `FakeBackend` for the HAL.

## Docs
- [docs/README.md](docs/README.md): system overview, architecture decisions, data flows, where is what.
- [docs/ROADMAP.md](docs/ROADMAP.md): milestones M0-M6 and backlog. Plans: [docs/plans/](docs/plans/),
  work packages: [docs/workpackages/](docs/workpackages/).

## Important for working in the repo
- No-go: `build/`, `.build/`, `dist/`, `.swiftpm/` (generated), `ThirdParty/` (vendored, never edit).
- doctest include is `"doctest/doctest.h"` with `ThirdParty/` on the include path: `ThirdParty/doctest/VERSION`
  would shadow `<version>` on case-insensitive APFS if `ThirdParty/doctest/` were on the path.
- `Info.plist` is embedded with `-sectcreate`; SwiftPM does not track it, so `make-app.sh` deletes a binary older
  than the plist to force a relink.
- Microphone permission (TCC) is bound to the code signature. Ad-hoc rebuilds may re-prompt or keep a stale
  grant: `tccutil reset Microphone dev.sixfold.Sixfold`. `swift run` attributes the permission to the
  terminal, not the app; test permission flows with the assembled app. The bundle id is a placeholder.
- M6 (signed, hardened runtime) needs the `com.apple.security.device.audio-input` entitlement.
- Same device as input and output is rejected (M3). Intel/universal binary is not built (M6).
- The 1 ms callback-jitter drift test only meets 5 ppm from 30 s on: physical limit of the fill noise.

Recipes (change type -> artifact chain):
- New DSP stage: `Sources/SixfoldCore` unit + header (sources and tests are globbed by CMake; reconfigure picks
  them up) -> `Tests/CoreTests` test (incl. zero-allocation check) -> wire into `route.cpp` ->
  `Sources/SixfoldCore/CLAUDE.md` constants.
- New input role path: role index in `SF_INPUT_ROLES` order -> `Route` wired mask / detector groups ->
  engine channel locations -> Kit `InputRole`/`InputChannelMap` -> menu picker + strings.
- New engine parameter: append to `SfRouteConfig`/setter in `sixfold_engine.h` -> `validation.cpp` ->
  `engine.cpp`/`c_api.cpp` -> `Tests/EngineTests` -> Kit `RouteTypes`/`RouteEngine` -> settings store ->
  menu UI + `Localizable.strings` (en, de) -> Kit tests.
- New stat: append to `SfStats` -> engine fills it -> Kit stats type -> diagnostics row + soak CSV column.
- New UI string: key in both `Sources/SixfoldKit/Resources/*.lproj/Localizable.strings`, accessed via `L10n`.
