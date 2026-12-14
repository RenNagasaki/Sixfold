# Sixfold
<!-- developer-index: v1 -->
As of: 2026-12-14

- Product: open-source macOS menu bar app that upmixes stereo to 5.1 in real time and passes real 5.1/7.1
  input through (auto-detected, manual override) (AGPL-3.0). Several routes (input device or one running app ->
  output device) run at once, summed per output device through a peak limiter, and restart by themselves after
  hot-plug, format changes or the app quitting and coming back.
- Users: people who route desktop audio through virtual devices (Loopback, BlackHole) to a 5.1 interface.
- Stack: C++20 DSP core and engine (CMake + SwiftPM), Swift (tools 6.0) / SwiftUI app, macOS 14.2+, arm64.
- System boundary: CoreAudio HAL only (device list, process objects, IOProcs, property listeners, private process
  taps and tap aggregates for per-app capture, implemented in M3.5; app routes need macOS 14.4+); TCC microphone
  (device routes) and audio capture (app routes); no network.

## Units

| Unit | What | Area file |
|---|---|---|
| `Sources/SixfoldCore` | C++ DSP core, no OS dependency, headers `include/sixfold/*.hpp` | `Sources/SixfoldCore/CLAUDE.md` |
| `Sources/SixfoldEngine` | C++ engine on the HAL: routes, output buses, control queue, restart policy; C API `include/sixfold_engine.h` (only interface to Swift) | `Sources/SixfoldEngine/CLAUDE.md`, `Sources/SixfoldEngine/include/CLAUDE.md` |
| `Sources/SixfoldKit` | Swift protocols + implementations: engine wrapper, routes controller (per-route tap operation chain, persisted on/off toggles, waiting routes restored at launch), device catalog, app process catalog, process tap system and manager (app routes, capture probe), settings (`settings.v3` JSON, M1/M2 migration), login item (autostart via `SMAppService`), soak log, menu and settings-window models, display texts, L10n | `Sources/SixfoldKit/CLAUDE.md`, `Sources/SixfoldKit/app-routes.md` |
| `Sources/SixfoldApp` | SwiftUI `MenuBarExtra` (route list) + settings window, wires Kit implementations by constructor injection | `Sources/SixfoldKit/CLAUDE.md` |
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
  (details: `Sources/SixfoldEngine/CLAUDE.md`). The Kit calls `sf_engine_*` only from the main actor; inside the
  engine every control call and all automatic restarts run on one serial control queue.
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
- Audio capture permission (TCC `AudioCapture`, app routes): `tccutil reset AudioCapture dev.sixfold.Sixfold`; every
  new ad-hoc signature asks again. The app must be registered with LaunchServices (an app under `/private/tmp`
  cannot be added to the privacy list), so manual tests run from `dist/`. Launch test builds from your own terminal
  (`open dist/Sixfold.app`). In the M3.5 manual test the preferences daemon served an empty settings domain for
  Sixfold until `killall -u $USER cfprefsd` (cause unknown).
- M6 (signed, hardened runtime) needs the `com.apple.security.device.audio-input` entitlement.
- Intel/universal binary is not built (M6).
- The 1 ms callback-jitter drift test only meets 5 ppm from 30 s on: physical limit of the fill noise.

Recipes (change type -> artifact chain):
- New DSP stage: `Sources/SixfoldCore` unit + header (sources and tests are globbed by CMake; reconfigure picks
  them up) -> `Tests/CoreTests` test (incl. zero-allocation check) -> wire into `route.cpp` (per route) or
  `output_mix.cpp` (per output bus) -> `Sources/SixfoldCore/CLAUDE.md` constants.
- New input role path: role index in `SF_INPUT_ROLES` order -> `Route` wired mask / detector groups ->
  engine channel locations -> Kit `InputRole`/`InputChannelMap` -> input map editor
  (`Sources/SixfoldApp/Editors.swift`) + strings.
- New engine parameter: per route append to `SfRouteConfig` + `sf_engine_set_route_*`, per output
  `sf_engine_set_output_*` (`sixfold_engine.h`) -> `validation.cpp` -> `engine.cpp` (store it in the route record
  or bus so every restart re-applies it; per-output DSP: field on `OutputBus`, set on the new `OutputMix` in
  `startBus` before the swap, forward through an `OutputMix` setter) / `c_api.cpp` -> `Tests/EngineTests` -> Kit `RouteTypes`/`RouteEngine` ->
  `SixfoldSettings` (`RoutePreferences` / `OutputPreferences`) -> `RoutesController` -> `SettingsWindowModel` +
  settings window editor (`Sources/SixfoldApp`) + `Localizable.strings` (en, de) -> Kit tests.
- New stat: append to `SfStats` (per route; a counter also needs its restart base in `engine.cpp` `Counters`) or
  `SfOutputStats` (per output) -> engine fills it -> Kit `RouteStats`/`OutputStats` -> `DisplayText` counter row +
  soak CSV column.
- New source kind: `RouteKey` input UID scheme + `isApp`-style accessor (`SixfoldSettings.swift`) and its
  preference fields -> HAL layer behind a `Sendable` protocol with a fake (`ProcessTapSystem.swift`,
  `Tests/SixfoldKitTests/TapFakes.swift`; filter its own devices in `AudioDeviceCatalog` before listeners) ->
  manager that only computes and reports events (`ProcessTapManager.swift`) -> `RoutesController` (engine input UID,
  enable blockers, operation chain, statuses, `RouteSource`) -> `SixfoldApp.swift` injection (`Unavailable*` below
  the OS minimum) -> `SettingsWindowModel` source kind + `MenuModel` + `DisplayText` -> add-route sheet and route
  page (`Sources/SixfoldApp`) + `Localizable.strings` (en, de) -> Kit tests -> `Sources/SixfoldKit/app-routes.md`.
- New UI string: key in both `Sources/SixfoldKit/Resources/*.lproj/Localizable.strings`, accessed via `L10n`.
