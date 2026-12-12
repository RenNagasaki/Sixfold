# M3.5 per-app sources via CoreAudio process taps

Implementation plan: [2026-12-11-per-app-sources](../plans/2026-12-11-per-app-sources.md)

## Goal

A route's source can be one app (identified by bundle id, including its helper processes) instead of an input
device. Sixfold captures the app with a CoreAudio process tap in a private aggregate device and feeds it into the
existing route and output bus pipeline, so app audio is upmixed (or passed through when the app plays 5.1/7.1) to
the 5.1 output without a virtual loopback device. Several apps reach one output through several routes, which the
output bus already sums.

## Starting point

- M3 on `main` (b0e4627, afe1b15): several routes keyed by (input UID, output UID), output buses with limiter,
  automatic restart by device UID (`WAITING_DEVICE` / `WAITING_FORMAT`, retries on device-list events and every
  2 s), same-device feedback warning.
- Inputs are always HAL devices; the Kit asks for microphone permission before enabling a route.
- Minimum macOS 14.2 for the app. The process tap API exists since 14.2, but the audio capture permission flow is
  only documented from 14.4, so app routes require macOS 14.4 (device routes keep 14.2).
  `CATapDescription.bundleIDs` and `processRestoreEnabled` exist only since 26.0 and are not used.

## Scope

- Source model: an app route is a `RouteKey` whose input UID is the synthetic id `sixfold.app:<bundle id>`;
  exactly one bundle id per route. `settings.v3` stays; new fields are additive (decoded when present). The input
  name stores the app's display name.
- App process catalog (Kit, protocol + CoreAudio implementation): process objects
  (`kAudioHardwarePropertyProcessObjectList`) with PID, bundle id, `IsRunningOutput` and output devices; helper
  processes belong to the app of their responsible PID (`responsibility_get_pid_responsible_for_pid`, resolved
  with `dlsym`), falling back to the bundle-id prefix rule (helper id starts with the app id plus a dot); a change
  stream like the device catalog's.
- Process tap manager (Kit, protocol + implementation over a HAL boundary protocol): per enabled app route one
  private tap (`CATapDescription(processes:deviceUID:stream:)`, not a mixdown, private) on the device the app plays
  on, inside one private aggregate device whose UID is derived from the route key; the engine uses that UID as the
  route's input. The tapped device follows the app: the output device its processes run output on, else the last
  one seen, initially the system default output. A process-set change updates the tap in place where the HAL
  allows it; a device change rebuilds tap and aggregate. While no process of the app exists there is no aggregate
  and the route waits (`WAITING_DEVICE`, shown as "Waiting for <app>").
- Mute per route: default "mute while the route runs" (`CATapMutedWhenTapped`), switchable to "keep playing"
  (`CATapUnmuted`), persisted in the route preferences, applied live.
- Input map of an app route: derived from the tapped device's preferred output channel layout (labelled L R C
  LFE Ls Rs Lb Rb), else `InputChannelMap.defaultMap` by channel count; not editable. A rebuild with another
  channel count or layout hands the new map to the engine through the new `sf_engine_set_route_input_map` (stored
  in the route record, restarts a running route, re-applied on every restart).
- Channel count, layout and app device switches rebuild the tap in an order the Kit controller sequences (tear
  down, new input map to the engine, build), debounced; a rate-only change reaches the engine through the tap
  aggregate's own format events (no rebuild).
- Warnings: double playback (keep playing on the route's own output device), "muted by another route".
- Engine: append `sf_engine_set_route_input_map` and `SfStats.input_signal_cycles` (input cycles with any non-zero
  sample on a wired role, cumulative over the route id, real-time safe).
- Permission: `NSAudioCaptureUsageDescription` in `Info.plist` (en + de `InfoPlist.strings`). App routes never ask
  for microphone permission. Missing grant heuristic: the app runs output for >= 3 s since the tap started but
  `input_signal_cycles` has not grown -> hint on the menu row and the route page with a button that opens System
  Settings > Privacy & Security > Screen & System Audio Recording (en + de). While the hint shows, the tap is
  rebuilt every 5 s so a grant given meanwhile takes effect without a relaunch. A capture probe runs at every
  launch (macOS 14.4+), so the prompt appears at the first launch; while it is pending, no route can be
  enabled ("Waiting for audio capture permission"). A probe that failed or timed out runs again before the next
  tap build. An app route whose app is paused shows "Waiting for <app> to play".
- UI: add-route sheet with a Device | App switch; App lists running apps with an audio process (icon, name; apps
  currently playing first) plus "Choose another app..." (`NSOpenPanel` for `.app` bundles, bundle id and name read
  from the bundle). Menu rows of app routes look like device routes ("Spotify -> UMC"). Route page: mute toggle,
  tapped device and channel count, no input map editor. Changing the source of a disabled route between device
  and app works like changing devices.
- Device catalog hides Sixfold's own aggregate devices.
- Docs: area CLAUDE.md files, root CLAUDE.md, `docs/README.md`, roadmap (M3.5 tasks ticked, first task worded
  "one app per route").

## Out of scope

- Several bundle ids in one route; global "everything except" taps; system-audio capture.
- Robust format detection against short sounds (M4 task), restoring enabled routes on launch (M4).
- M1 post-merge checks (German strings, 10 min playback, soak drift evaluation).
- The investigation why notification sounds put signal on channels 3-6 of the Loopback device "1. Rest".
- macOS 26 native bundle-id taps and process restore; Intel build; signing with hardened runtime (M6).
- A user-editable input map for app routes.

## Acceptance criteria

- [x] An app route can be added from the add-route sheet (running app or one chosen with the open panel), is
      persisted in `settings.v3` and survives a relaunch of Sixfold (route definition and preferences; enabling
      stays manual).
- [x] Enabling an app route while the app plays stereo produces upmixed 5.1 on the output (manual test with the
      assembled app), and the app is silent on its original device while the route runs (default mute) and audible
      again after disabling.
- [x] Switching the route to "keep playing" makes the app audible on its original device while the route runs,
      applied without disabling the route; the choice persists.
- [x] An app playing 5.1 to a 6- or 8-channel device is detected as multichannel and passed through (manual test
      with a 5.1 test file in a player app).
- [x] Quitting the app puts the route into "Waiting for <app>"; relaunching it resumes the route without user
      action; moving the app to another output device resumes the route on the new device (Kit tests with fakes
      plus manual test).
- [x] Changing the tapped device's sample rate or channel configuration (Audio MIDI Setup) while an app route runs
      resumes the route with the new format and input map without user action (Kit tests: channel or layout
      change rebuilds, rate-only does not; manual test for both).
- [x] Two app routes on one app and the double playback case show their warnings (Kit tests).
- [x] Helper-process apps work: a Safari tab and a Chromium-based app (Discord, or a Chromium browser) are
      captured through their app routes (manual test).
- [x] Without the capture grant the route shows the permission hint with the button that opens the right System
      Settings pane; after granting while Sixfold runs, the hint disappears within about 5 s without a relaunch
      (manual test with the assembled app, TCC reset with `tccutil reset AudioCapture dev.sixfold.Sixfold`).
- [x] The audio capture prompt appears at the first launch of Sixfold; until it is answered no route can be
      enabled (Kit tests plus manual test).
- [x] An app route enabled while its app is paused shows "Waiting for <app> to play" and starts when the app
      plays (Kit tests plus manual test).
- [x] Enabling an app route never shows the microphone prompt.
- [x] While the audio capture prompt is open, the menu stays usable and no route can be enabled ("Waiting for
      audio capture permission"); after the answer routes enable normally (manual test with the assembled app
      after a TCC reset).
- [x] Engine: `sf_engine_set_route_input_map` validates like `add_route`, is stored and re-applied on restart,
      restarts a running route with the new roles; `input_signal_cycles` counts only non-zero cycles; zero
      allocations in the input cycle still hold (engine tests).
- [x] Sixfold's private aggregate devices never appear in the device lists.
- [x] All new user-facing strings exist in en and de (localization test green).
- [x] Docs updated (area CLAUDE.md files, root CLAUDE.md, docs/README.md, roadmap M3.5 ticked).
- [x] `VERIFY_LEVEL=quick node .claude/verify.js` green on the plan branch.

## Post-merge checks

- One full `node .claude/verify.js` on `main` in the main checkout (no CI).

## Open questions

- Answered by the spike T0 on 2026-12-11 (plan section "Spike results"). Two answers changed the design, both
  decided by the developer on 2026-12-11: a capture permission probe off the main actor (the open prompt blocks the
  calling thread for minutes) and an async tap system on its own serial queue (a rebuild takes 0.2-0.4 s).
  After the re-review on 2026-12-11 the developer decided: the probe runs at every launch and blocks app-route
  enable while pending; a failed or timed-out probe runs again before the next build; the tap is rebuilt every
  5 s while the capture hint shows; a paused app shows "Waiting for <app> to play".
