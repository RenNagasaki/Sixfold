# Sixfold documentation

As of: 2026-12-12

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
    AppSrc[App processes<br/>macOS 14.4+] --> Tap[Process tap<br/>private, on the tapped device]
    Tap --> Agg[Private tap aggregate<br/>tap only]
    Agg -- input IOProc --> Det
    Det --> Ring[Ring buffer<br/>+ fill estimator]
    Ring -- output IOProc --> Dip[Seam dip]
    Dip --> Res[Drift resampler]
    Res --> Up[Upmix + bass management]
    Res --> Pass[Passthrough + 7.1 fold]
    Up --> Mix[Mode crossfade]
    Pass --> Mix
    Det -. format .-> Mix
    Mix --> Fade[Fades / route meters]
    Fade --> Sum[Output bus: sum of up to 8 routes]
    In2[Other routes<br/>same pipeline] --> Sum
    Sum --> Tone[Test tone]
    Tone --> Cal[Speaker calibration<br/>trim + delay per channel]
    Cal --> Lim[Peak limiter<br/>-0.1 dBFS, 1.5 ms lookahead]
    Lim --> Out[Output device<br/>6 of 2-8 ch]
    Ctl[Drift controller] -. ratio .-> Res
    Ring -. fill .-> Ctl
    App[SwiftUI menu + settings window] -- C API --> Eng[Engine<br/>control queue]
    Eng -. stats, meters .-> App
    Eng --- Ring
    Eng --- Sum
    App -- tap build / teardown --> Tap
```

## Architecture decisions

- **Routes:** each route = 1 input device (2-8 ch) -> 1 output device (2-8 ch), keyed by the two device UIDs;
  input and output may be the same device. Inputs are audio devices (Loopback, BlackHole, ...) or one app per
  route (M3.5, macOS 14.4+): the Kit taps the app's processes (helpers included) on the output device the app
  plays on with a private CoreAudio process tap and hands the engine a private tap-only aggregate device as an
  ordinary input UID; by default the app is muted while routed. Several routes run at once; up to 8 routes on one output device are summed at unity gain in an
  output bus (one output IOProc per device, one input IOProc per route), followed by the test tone, the speaker
  calibration (per-channel trim -12..+12 dB and delay 0..30 ms, live and click-free, M4) and a linked
  lookahead peak limiter (ceiling -0.1 dBFS sample peak, 1.5 ms lookahead, 100 ms release, bit-exact delay while
  nothing exceeds the ceiling) (M3). A same-device route whose input and output channels overlap shows a
  feedback warning but is not blocked.
- **Automatic restart (M3):** a device loss or a rate/format change stops the affected IOProcs at once; the
  routes wait (`WAITING_DEVICE` / `WAITING_FORMAT`) and restart by themselves when the device with the same UID
  is back (any AudioObjectID) or its format has been quiet for 200 ms; waiting routes are retried on every
  device event and every 2 s, without back-off. Routes on other devices are not touched.
- **Engine (architecture A):** per-device HAL IOProcs, per-route lock-free ring buffer + adaptive
  resampler whose drift control keeps the fill level centred. Rejected: aggregate devices to combine hardware
  devices (Apple drift correction, shared sub-device issues); a private tap-only aggregate is used only because it
  is the only way to read a process tap. Also rejected: AU plugin in a paid host, own virtual driver now (later option).
- **Stack:** DSP core = standalone C++ library, SwiftUI menu bar app on top, C API in between.
- **Build:** SwiftPM for app and core; the C++ core also builds standalone with CMake (reuse for AU/driver).
- **Upmix:** two latency modes. Video (time-domain matrix, about 24 ms internal at 512 buffers) first;
  music mode (STFT primary-ambient extraction, ~50-100 ms) in M5.
- Real multichannel input (signal on C/LFE/rears, up to 8 input roles L R C LFE Ls Rs Lb Rb) is detected (-60 dBFS,
  more than 75 % activity over a sliding 2 s span so sounds shorter than about 1.5 s such as notifications do not
  switch, history cleared after 2 s of silence, hold 5-60 s; M4; after every route start or restart 5.1 plays upmixed
  for 2 s before the crossfade, and sources below -60 dBFS show "no signal") and passed through, 7.1 folded to 5.1 at
  -3 dB, with a manual override per route (M2). The passthrough stage is bit-exact (identity); end to end it is
  transparent within 1e-4 because the drift resampler stays in the route. Upmix and passthrough crossfade over 100 ms;
  input seams (device gaps, overruns, discards) are dipped, output gaps faded in.
- **App capture permission (M3.5):** the audio capture prompt blocks the thread that creates the first IOProc on a
  tap aggregate, and while it is open the HAL blocks starting any device of the process. So a capture probe runs
  off the main actor at every launch, and no route starts until it returns. A denied tap reports no error
  and delivers zeros; a heuristic on the engine's `input_signal_cycles` shows a hint with a button to the privacy
  pane and rebuilds the tap every 5 s until signal arrives.
- Sample rate follows the device. Devices stay running continuously; every transition fades (users hear
  clicks when a source starts with other routing tools).
- **Verification without a hardware loopback cable:** per-channel test signals, meters, internal counters,
  overnight soak log, offline DSP tests (`sixfold-render`). Clock behaviour of virtual devices is measured
  with the drift counter, never assumed.

## Units

**SixfoldCore** (`Sources/SixfoldCore/`): C++20 DSP building blocks without any OS dependency: SPSC ring
buffer, polyphase drift resampler, fill estimator, PI drift controller, biquad and LR4 crossover, time-domain
upmix, input format detector, passthrough stage with 7.1 fold, seam queue and dip, test tone, meter,
smoothed values, fades, `Route`, which ties them into one input -> output path, and the output bus DSP
`OutputMix` (sum, test tone, `ChannelCalibration`, `PeakLimiter`, output meter).

**SixfoldEngine** (`Sources/SixfoldEngine/`): runs several routes on CoreAudio. A `DeviceBackend` interface
(real: `CoreAudioBackend`, tests: `FakeBackend`) hides the HAL; the engine resolves devices by UID, validates
the configuration, maps the input roles (L R C LFE Ls Rs Lb Rb) and the six output roles to device channels,
runs one output bus per output device with an input IOProc per route, watches device properties and the device
list, restarts routes automatically on a serial control queue (timers injected for tests) and exposes
everything through the C API `sixfold_engine.h`.

**SixfoldKit** (`Sources/SixfoldKit/`): Swift layer: `CoreRouteEngine` wraps the C API, `CoreAudioDeviceCatalog`
lists devices and follows their changes, `CoreAudioAppProcessCatalog` lists running apps with audio processes,
`CoreAudioProcessTapSystem` creates and destroys taps and tap aggregates on its own serial queue,
`CoreProcessTapManager` decides per app route which device to tap with which input map and reports changes, `UserDefaultsSettingsStore` persists `SixfoldSettings` (route list,
settings per route and per output device) as JSON and migrates the M1/M2 keys once, `RoutesController` enables,
configures and polls the routes (persisted on/off toggle; on routes that cannot start yet wait and start by
themselves) and sequences every tap change on a per-route operation chain, `CsvSoakLogger` writes the soak log,
`ServiceManagementLoginItem` + `AutostartModel` handle "Open at login", `MenuModel` and `SettingsWindowModel` drive
the menu and the settings window, `DisplayText` and `L10n` provide the en/de texts.

**SixfoldApp** (`Sources/SixfoldApp/`): the `MenuBarExtra` app; builds the Kit objects and shows the route list
in the menu and the General page, route and output editors in a separate settings window (not opened at launch);
the app delegate calls `shutdown()` on every termination (Quit and logout).

**sixfold-render** (`tools/render/`): command-line tool that upmixes a stereo WAV file offline.

## Data flows

1. Audio, per route: input IOProc -> deinterleave the wired input roles -> format detector -> ring buffer (seams
   from device gaps, cycles without data and overruns queued); output IOProc of the output device -> for every
   route on it: seam dip -> resampler (ratio from the drift controller) -> upmix with bass management and
   passthrough with 7.1 fold in parallel -> mode crossfade (auto: passthrough while 5.1/7.1 is detected) ->
   fades, output-gap fade-in, route meters; then the bus: unity sum -> test tone -> speaker calibration -> peak
   limiter -> output meter -> output map -> device output channels.
2. Clock: both IOProcs of a route report their callback time to the fill estimator; the drift controller turns
   the timestamp-corrected fill into a resampler ratio, frozen while priming or while the input stalls.
3. Control: menu or settings window -> `MenuModel` / `SettingsWindowModel` -> `RoutesController` ->
   `CoreRouteEngine` -> `sf_engine_*` (main actor) -> engine control queue -> atomics read by the audio thread.
4. Device events: HAL property or device-list listener -> engine events queue (affected IOProcs stopped at once)
   -> control queue: routes `WAITING_DEVICE` / `WAITING_FORMAT`, 200 ms debounce per device UID, retries on every
   event and every 2 s -> restart with the UID resolved again and the last settings re-applied -> state polled by
   the Kit -> menu row and settings window show it with the reason.
5. Diagnostics: `sf_engine_get_route_stats` / `sf_engine_get_output_stats` polled every 1 s for every enabled
   route and its output; meters every 50 ms for the route or output selected in the visible settings window ->
   menu rows, settings window counters and meters, soak CSV in `~/Library/Logs/Sixfold/` (one row per route).
6. App routes: at launch `RoutesController.start()` runs the capture probe (private empty tap on the default
   output, IOProc created, started and destroyed off the main actor; the prompt appears here on the first launch;
   no route starts until it returns). Enable: engine `addRoute` with the tap aggregate UID
   `sixfold.apptap:<bundle id>|<output UID>` and the planned input map (route waits in `WAITING_DEVICE`) -> on the
   route's operation chain the tap manager builds tap and tap aggregate -> the engine's device-list listener starts
   the route. App process list or tapped device layout changes -> tap event (debounced 200/500 ms) -> chain:
   teardown -> `sf_engine_set_route_input_map` -> build, or the process list updated in place; app quit ->
   teardown, "Waiting for <app>"; relaunch -> build. `pollStats` watches `input_signal_cycles` for the capture
   hint and the paused-app status.
7. Settings: `RoutesController` edits -> `SixfoldSettings` -> `UserDefaultsSettingsStore` (JSON under
   `settings.v3`, incl. each route's on/off toggle); the device catalog's change stream refreshes the device list
   and the stored device names.
8. Launch and restore (M4): login item (`SMAppService.mainApp`, optional) or user starts the app -> settings loaded,
   every on route is waiting -> `start()` starts the capture probe and tries every on route; a route starts once the
   probe ended, its devices are present and the microphone is granted (one shared request, only after the probe),
   retried on every device list change, at probe end and when the request returns; a map that does not fit the
   device switches the route off with the problem message.

## Where is what in the code

| Concern | Location |
|---|---|
| C API contract | `Sources/SixfoldEngine/include/sixfold_engine.h` |
| Route state machine, priming, stall detection | `Sources/SixfoldCore/route.cpp` |
| Output bus DSP (sum, test tone, speaker calibration, limiter, output meter) | `Sources/SixfoldCore/output_mix.cpp`, `Sources/SixfoldCore/channel_calibration.cpp`, `Sources/SixfoldCore/peak_limiter.cpp` |
| Resampler | `Sources/SixfoldCore/resampler.cpp` |
| Drift control | `Sources/SixfoldCore/drift_controller.cpp`, `Sources/SixfoldCore/fill_estimator.cpp` |
| Upmix and bass management | `Sources/SixfoldCore/upmix.cpp`, `Sources/SixfoldCore/crossover.cpp` |
| Format detection, passthrough, seam dip | `Sources/SixfoldCore/input_format_detector.cpp`, `Sources/SixfoldCore/passthrough.cpp`, `Sources/SixfoldCore/seam_dip.cpp` |
| Input map, route and output settings, M1/M2 migration | `Sources/SixfoldKit/RouteTypes.swift`, `Sources/SixfoldKit/SixfoldSettings.swift` |
| Routes, output buses, control queue, restart policy, listeners, discontinuity counters | `Sources/SixfoldEngine/engine.cpp` |
| Control queue timers (debounce, retry) | `Sources/SixfoldEngine/control_timer.cpp` |
| CoreAudio access | `Sources/SixfoldEngine/coreaudio_backend.cpp` |
| Config validation | `Sources/SixfoldEngine/validation.cpp` |
| Output channel map | `Sources/SixfoldEngine/channel_map.cpp`, `Sources/SixfoldKit/RouteTypes.swift` |
| Swift engine wrapper | `Sources/SixfoldKit/RouteEngine.swift` |
| Settings persistence | `Sources/SixfoldKit/SixfoldSettings.swift` |
| Route enable/disable, restore and waiting routes, setters, polling, feedback warning | `Sources/SixfoldKit/RoutesController.swift` |
| Login item (autostart) | `Sources/SixfoldKit/LoginItem.swift`, `Sources/SixfoldApp/GeneralDetailView.swift` |
| Device list and change listeners | `Sources/SixfoldKit/AudioDeviceCatalog.swift` |
| App audio processes and grouping by app | `Sources/SixfoldKit/AppProcessCatalog.swift` |
| Process taps, tap aggregates, capture probe (HAL) | `Sources/SixfoldKit/ProcessTapSystem.swift` |
| Tapped device rule, tap events, probe state | `Sources/SixfoldKit/ProcessTapManager.swift` |
| App route input map from the channel layout | `Sources/SixfoldKit/AppInputMap.swift` |
| App route sequencing, capture heuristic, app statuses | `Sources/SixfoldKit/RoutesController.swift` |
| Installed app lookup for icons | `Sources/SixfoldKit/AppLocator.swift` |
| IOProc client blocks (retired, never freed) | `Sources/SixfoldEngine/io_proc_slot.hpp`, `Sources/SixfoldEngine/coreaudio_backend.cpp` |
| Soak log | `Sources/SixfoldKit/SoakLogger.swift` |
| Menu and settings window logic, texts | `Sources/SixfoldKit/MenuModel.swift`, `Sources/SixfoldKit/SettingsWindowModel.swift`, `Sources/SixfoldKit/DisplayText.swift` |
| Menu UI | `Sources/SixfoldApp/MenuContentView.swift` |
| Settings window UI and launch behaviour | `Sources/SixfoldApp/SettingsWindowView.swift`, `Sources/SixfoldApp/RouteDetailView.swift`, `Sources/SixfoldApp/OutputDetailView.swift`, `Sources/SixfoldApp/Editors.swift`, `Sources/SixfoldApp/SettingsWindowPresenter.swift`, `Sources/SixfoldApp/SixfoldApp.swift` |
| Localized strings | `Sources/SixfoldKit/Resources/` |
| App bundle assembly | `tools/make-app.sh`, `Support/` |
| Check command | `.claude/verify.js` |
| Build definitions | `Package.swift`, `CMakeLists.txt` |
