# Sixfold documentation

As of: 2026-12-10

Documentation lives in the repo and is derived from the code. When code and this page disagree, the code
wins and this page is fixed in the same change.

## Contents

| Document | What |
|---|---|
| [README.md](README.md) | This page: system overview, architecture decisions, units, data flows, where is what |
| [ROADMAP.md](ROADMAP.md) | Milestones M0-M6 and backlog |
| [project.yml](project.yml) | Project profile for the project portal |
| [plans/](plans/) | Active implementation plans |
| [workpackages/](workpackages/) | Active work packages (goal, scope, acceptance criteria) |
| [../CLAUDE.md](../CLAUDE.md) | AI index: units, commands, conventions, pitfalls |

## System overview

```mermaid
flowchart LR
    In[Input device<br/>virtual, 2-8 ch] -- input IOProc --> Det[Format detector]
    Det --> Ring[Ring buffer<br/>+ fill estimator]
    Ring -- output IOProc --> Dip[Seam dip]
    Dip --> Res[Drift resampler]
    Res --> Up[Upmix + bass management]
    Res --> Pass[Passthrough + 7.1 fold]
    Up --> Mix[Mode crossfade]
    Pass --> Mix
    Det -. format .-> Mix
    Mix --> Fade[Test tone / fades / meters]
    Fade --> Out[Output device<br/>6 of 2-8 ch]
    Ctl[Drift controller] -. ratio .-> Res
    Ring -. fill .-> Ctl
    App[SwiftUI menu bar app] -- C API --> Eng[Engine]
    Eng -. stats, meters .-> App
    Eng --- Ring
```

## Architecture decisions

- **Routes:** each route = 1 input device (2-8 ch) -> 1 output device (2-8 ch); several routes may sum
  into one output (M3). Inputs are audio devices (Loopback, BlackHole, ...), not per-app capture.
- **Engine (architecture A):** per-device HAL IOProcs, per-route lock-free ring buffer + adaptive
  resampler whose drift control keeps the fill level centred. Rejected: aggregate devices (Apple drift
  correction, shared sub-device issues), AU plugin in a paid host, own virtual driver now (later option).
- **Stack:** DSP core = standalone C++ library, SwiftUI menu bar app on top, C API in between.
- **Build:** SwiftPM for app and core; the C++ core also builds standalone with CMake (reuse for AU/driver).
- **Upmix:** two latency modes. Video (time-domain matrix, about 24 ms internal at 512 buffers) first;
  music mode (STFT primary-ambient extraction, ~50-100 ms) in M5.
- Real multichannel input (signal on C/LFE/rears, up to 8 input roles L R C LFE Ls Rs Lb Rb) is detected
  (-80 dBFS, 20 ms attack, hold 5-60 s) and passed through, 7.1 folded to 5.1 at -3 dB, with a manual override
  per input device (M2). The passthrough stage is bit-exact (identity); end to end it is transparent within 1e-4
  because the drift resampler stays in the route. Upmix and passthrough crossfade over 100 ms; input seams
  (device gaps, overruns, discards) are dipped, output gaps faded in.
- Sample rate follows the device. Devices stay running continuously; every transition fades (users hear
  clicks when a source starts with other routing tools).
- **Verification without a hardware loopback cable:** per-channel test signals, meters, internal counters,
  overnight soak log, offline DSP tests (`sixfold-render`). Clock behaviour of virtual devices is measured
  with the drift counter, never assumed.

## Units

**SixfoldCore** (`Sources/SixfoldCore/`): C++20 DSP building blocks without any OS dependency: SPSC ring
buffer, polyphase drift resampler, fill estimator, PI drift controller, biquad and LR4 crossover, time-domain
upmix, input format detector, passthrough stage with 7.1 fold, seam queue and dip, test tone, meter,
smoothed values, fades, and `Route`, which ties them into one input -> output path.

**SixfoldEngine** (`Sources/SixfoldEngine/`): runs one route on CoreAudio. A `DeviceBackend` interface
(real: `CoreAudioBackend`, tests: `FakeBackend`) hides the HAL; the engine validates the configuration,
maps the input roles (L R C LFE Ls Rs Lb Rb) and the six output roles to device channels, starts one IOProc per device, watches device properties and
exposes everything through the C API `sixfold_engine.h`.

**SixfoldKit** (`Sources/SixfoldKit/`): Swift layer: `CoreRouteEngine` wraps the C API, `AudioDeviceCatalog`
lists devices, `RouteSettingsStore` persists settings per device UID, `CsvSoakLogger` writes the soak log,
`MenuViewModel` drives the menu, `L10n` resolves en/de strings.

**SixfoldApp** (`Sources/SixfoldApp/`): the `MenuBarExtra` app; builds the Kit objects and shows the menu.

**sixfold-render** (`tools/render/`): command-line tool that upmixes a stereo WAV file offline.

## Data flows

1. Audio: input IOProc -> deinterleave the wired input roles -> format detector -> ring buffer (seams from
   device gaps, cycles without data and overruns queued); output IOProc -> seam dip -> resampler (ratio from
   the drift controller) -> upmix with bass management and passthrough with 7.1 fold in parallel -> mode
   crossfade (auto: passthrough while 5.1/7.1 is detected) -> test tone, fades, output-gap fade-in, meters ->
   output map -> device output channels.
2. Clock: both IOProcs report their callback time to the fill estimator; the drift controller turns the
   timestamp-corrected fill into a resampler ratio, frozen while priming or while the input stalls.
3. Control: menu -> `MenuViewModel` -> `CoreRouteEngine` -> `sf_engine_*` (main thread) -> engine ->
   atomics read by the audio thread.
4. Device events: HAL property listener -> engine event queue -> devices stopped, route state
   `STOPPED_*` -> polled by the Kit -> menu shows the reason.
5. Diagnostics: `sf_engine_get_stats`/`sf_engine_get_meters` polled every 1 s (meters every 50 ms) ->
   menu diagnostics and soak CSV in `~/Library/Logs/Sixfold/`.

## Where is what in the code

| Concern | Location |
|---|---|
| C API contract | `Sources/SixfoldEngine/include/sixfold_engine.h` |
| Route state machine, priming, stall detection | `Sources/SixfoldCore/route.cpp` |
| Resampler | `Sources/SixfoldCore/resampler.cpp` |
| Drift control | `Sources/SixfoldCore/drift_controller.cpp`, `Sources/SixfoldCore/fill_estimator.cpp` |
| Upmix and bass management | `Sources/SixfoldCore/upmix.cpp`, `Sources/SixfoldCore/crossover.cpp` |
| Format detection, passthrough, seam dip | `Sources/SixfoldCore/input_format_detector.cpp`, `Sources/SixfoldCore/passthrough.cpp`, `Sources/SixfoldCore/seam_dip.cpp` |
| Input map, mode and hold per input UID | `Sources/SixfoldKit/RouteTypes.swift`, `Sources/SixfoldKit/RouteSettingsStore.swift` |
| Engine life cycle, listeners, discontinuity counters | `Sources/SixfoldEngine/engine.cpp` |
| CoreAudio access | `Sources/SixfoldEngine/coreaudio_backend.cpp` |
| Config validation | `Sources/SixfoldEngine/validation.cpp` |
| Output channel map | `Sources/SixfoldEngine/channel_map.cpp`, `Sources/SixfoldKit/RouteTypes.swift` |
| Swift engine wrapper | `Sources/SixfoldKit/RouteEngine.swift` |
| Settings persistence | `Sources/SixfoldKit/RouteSettingsStore.swift` |
| Soak log | `Sources/SixfoldKit/SoakLogger.swift` |
| Menu logic | `Sources/SixfoldKit/MenuViewModel.swift` |
| Menu UI | `Sources/SixfoldApp/MenuContentView.swift` |
| Localized strings | `Sources/SixfoldKit/Resources/` |
| App bundle assembly | `tools/make-app.sh`, `Support/` |
| Check command | `.claude/verify.js` |
| Build definitions | `Package.swift`, `CMakeLists.txt` |
