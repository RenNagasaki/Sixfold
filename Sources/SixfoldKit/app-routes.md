# SixfoldKit: app routes (M3.5)

Area file: [CLAUDE.md](CLAUDE.md). Root: [CLAUDE.md](../../CLAUDE.md).

## Terms and availability
Terms: app route (code) / app source (UI) = a route whose input is one app; tap = the private CATap; tap aggregate
= the private aggregate device around it; tapped device = the output device the tap reads. macOS 14.4+
(`#available`); below it the App injects `UnavailableAppProcessCatalog` (no apps) and `UnavailableProcessTapSystem`
(every call `.unavailable`), and a stored app route switched on waits with status "Waiting" and the 14.4 note,
never reaching the engine.
- Process catalog (`AppProcessCatalog.swift`): `AppProcessCatalog` protocol + `CoreAudioAppProcessCatalog`
  (`@MainActor`): `apps: [AudioApp]` (bundle id, name, bundle URL, process object ids incl. helpers,
  `isRunningOutput`, output device UIDs of processes running output) and `changes` (new stream per access). Listens
  to the process object list and per process to `IsRunningOutput` and `Devices` (output scope), one coalesced
  reload on the main queue; excludes Sixfold's own process. `AppGrouping.group` (pure, tested): a process belongs
  to the app of its responsible PID (`responsibility_get_pid_responsible_for_pid` via `dlsym`, bundle id from the
  OUTERMOST `.app` on `proc_pidpath`), else to an app whose bundle id is a dot-prefix of its own, else to its own
  bundle id; no bundle id -> dropped. `AudioApp.forBundle(url:)` reads a not running app (nil without
  `CFBundleIdentifier`).
- Tap system (`ProcessTapSystem.swift`): `ProcessTapSystem: Sendable`, every method `async`, the HAL boundary for
  tests; `CoreAudioProcessTapSystem` is an actor on the serial queue `sixfold.taps.operations` (tap and aggregate
  create/update/destroy, the UID lookup `existingAggregate(uid:)`, 0.2-0.4 s per rebuild, and the capture probe);
  reads (default output, channel count, preferred layout) and the `deviceChanges` and `serviceRestarts` listener
  blocks use `sixfold.taps.reads`, so a blocked probe never stalls them. Failed tap, aggregate and probe HAL calls,
  removed orphan aggregates and coreaudiod restarts go to the unified log (`TapLog`, subsystem `dev.sixfold.kit`,
  category `taps`, values public: bundle ids, UIDs, statuses). It is the only Kit component off the main actor; only `Sendable` values cross (a layout is a label array).
  Taps are private, non-mixdown, on stream 0 of the tapped device; tap aggregates contain only the tap (no
  sub-device, drift compensation on), UID `sixfold.apptap:<bundle id>|<output UID>` (stable across rebuilds), name
  "Sixfold tap <app>". Private objects die with the process. `TapError`: `.processGone` (`'!obj'`, the process
  exited), `.unavailable`, `.serviceRestarted` (a build overtaken by a coreaudiod restart; no route message, the
  retry builds again), `.failed(OSStatus)`; there is no permission error.
- `AppInputMap.map(layout:channels:)` (pure, tested): input map from the tapped device's preferred output layout
  (tags and bitmaps expanded), only the tapped stream's channels; rear labels go to Ls/Rs without side labels, else
  to Lb/Rb; `defaultMap` when L or R is unlabelled.
- Tap manager (`ProcessTapManager.swift`): `ProcessTapManager` + `CoreProcessTapManager` (`@MainActor`; catalog,
  tap system, `OneShotScheduler`, clock injected). `register`/`unregister` per route key (the controller registers
  every stored app route, so picker and status know the app state while the route is off), `build(key:mute:)`,
  `teardown` (tap aggregate before tap; one build per key at a time, a second one fails with 'nope'), `updateProcesses` and `setMute` (in place via
  `kAudioTapPropertyDescription`), `state(for:)` (`.appAbsent` / `.notBuilt` / `.tapping(TapInfo)`),
  `plannedInputMap(for:)`. Tapped device rule (`TappedDeviceRule.choose`, pure): keep the current device while the
  app runs output on it, else the default output if among them, else the first by UID; nothing running -> keep
  current, else default output. It only computes and reports, never builds on its own: `TapEvent.needsRebuild`
  (tapped device, channel count or layout changed; 200 ms debounce; a nominal-rate change alone does not count, the
  engine follows the tap aggregate's own rate events), `.processesChanged` (500 ms), `.appGone`, `.appAppeared`.
  It listens to tapped devices only, never to a tap aggregate.
- coreaudiod restart (seen 2026-12-12): every tap, aggregate and device listener of the process dies. The manager
  listens to `kAudioHardwarePropertyServiceRestarted`, drops every recorded tap without HAL calls, emits
  `.needsRebuild` for each, re-subscribes the device listeners and makes builds in flight throw
  `.serviceRestarted`. While the server recovers, create and destroy calls can fail with 0x10000004
  (`MACH_SEND_TIMED_OUT`, 30 s client timeout, blocking the operation queue for every route) and still complete
  later; a late create leaves an orphan aggregate holding the route's UID, so every later create failed with
  `kAudioHardwareIllegalOperationError` ('nope') until relaunch. `build` therefore destroys an aggregate holding its
  UID that no recorded tap owns before it creates one (the probe likewise for its UID); a late destroy is harmless
  because destroys go by object id. Taps from late creates leak until quit (random UUIDs, no reader, no mute).
- Operation chain (`RoutesController`): one chain per app route, one tap operation at a time; other routes are
  independent. Every operation re-validates after each await (route still exists, same source, running;
  `routeIDs[key]` read fresh) and stops otherwise; `.routeNotFound` from a chained engine call is ignored. The
  `tapManager.events` loop only enqueues. Disable, remove, source change and `shutdown` are synchronous: engine
  `removeRoute` at once (fade), teardown and `unregister` enqueued on the chain (`shutdown` does not wait). Enable (only once the route is on and `attemptStart` finds no
  waiting cause: probe pending, below 14.4, output absent, the last shown as "Waiting for <output>"):
  `addRoute` with the tap aggregate UID and the planned map first (enabled at once, engine waits in
  `WAITING_DEVICE`), then `build` on the chain when the app has processes. Rebuild: teardown -> `setInputMap`
  (before the new device exists; often takes the engine rebuild path and ends `WAITING_DEVICE`) -> build; the new
  aggregate's device-list event restarts the route. App gone: teardown, "Waiting for <app>". Failed build:
  `.tapFailed`, retried on every app list change and every 2 s (`tapRetryInterval`) while an enabled app route
  with a running app lacks its tap, only when the chain is idle, no back-off. `.processGone` is no failure: the
  route shows "Waiting for <app>" until a build succeeds, also while the app list still names the app.
  Tests wait with `awaitTapOperations(for:)`.
- Launch capture probe: the audio capture prompt (TCC `AudioCapture`) appears at the first
  `AudioDeviceCreateIOProcID` on a tap aggregate and blocks that thread until answered; the engine creates IOProcs
  on its control queue, which the main actor calls synchronously. So `start()` runs `startCaptureProbe()` on every
  launch (14.4+): a private empty-process tap on the default output in `sixfold.apptap:probe`, IOProc created,
  started, stopped, all destroyed. While it is pending NO route starts (on routes wait with "Waiting for audio capture
  permission"): with the prompt open the HAL blocks starting any device of this process (manual test 2026-12-12).
  Done when it returns without error in < 50 s (`probeTimeout`; >= 50 s = the prompt timed out); an error or the
  timeout gives `.needsProbe`, and the next `build` probes again first (route shows the permission wait). The
  probe cannot tell grant from denial.
- Capture heuristic (`pollStats`, injected clock): route `RUNNING`, `input_callbacks` grew, the app ran output for
  >= 3 s since the build (`captureHintDelay`) and `inputSignalCycles` stayed flat since the build -> `.captureMissing`
  with the "open privacy settings" button; cleared when the counter grows. Once it grew, a later flat counter
  gives no hint until the next build. A denied tap still mutes the app, so while the
  hint shows the tap is set to `.keepPlaying` in place (once, not per poll) and every build uses it; and the tap is
  rebuilt every 5 s (`captureRebuildInterval`, chain idle only), because a tap built while denied stays silent
  after a grant while a fresh one delivers at once (no relaunch). Each such rebuild counts as an engine restart.
- Statuses (`appWait`, only while the route runs; an on route that does not run shows its `RouteStartWait`): waiting for audio capture permission > "Waiting for <app>" > engine device/format wait >
  "Waiting for <app> to play" (`PRIMING`/`RUNNING`, flat `input_callbacks`, app runs no output: a tap on a paused
  app delivers no callbacks). Warnings: double playback (`.keepPlaying` and tapped device == output) and "muted by
  another route" (another running route taps the app with `.muteWhileRouted`; any muting tap mutes it).
- Limitations: an app on two output devices is captured only on the tapped one; the default mute removes the app
  from a Loopback device another route reads; a permission reset while Sixfold runs can make the engine's next
  IOProc creation on a tap aggregate show the prompt and block the control queue until answered; an app running
  output with digital silence also gets the soft hint.
