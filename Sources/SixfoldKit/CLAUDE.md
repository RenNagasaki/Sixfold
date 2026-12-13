# SixfoldKit and SixfoldApp (Swift)

Root: [CLAUDE.md](../../CLAUDE.md).

## Settings (`SixfoldSettings.swift`)
- `SixfoldSettings`: ordered route list (`RouteDefinition` = `RouteKey` (inputUID, outputUID; input == output
  allowed) + last known device names), `RoutePreferences` per route key (input map, nil = default map on demand;
  mode; detect hold clamped 5..60, default auto/10 s; intensity 0..1; `appOutput` `.muteWhileRouted` (default) /
  `.keepPlaying`, decoded only when present so older `settings.v3` JSON loads unchanged), `OutputPreferences` per output UID (output
  map, small speakers, crossover 40..200, LFE gain -20..+10). Preferences outlive their route (remove and re-add
  keeps them). `addRoute` rejects a duplicate key and a ninth route per output UID; `replaceRoute` keeps the old
  preferences unless the new key has its own, without the input map when the input changed (also between a device
  and an app source). The on/off state and safety (C default 2 ms) are not persisted.
- App route key: `RouteKey.app(bundleID:outputUID:)` = input UID `sixfold.app:<bundle id>`; `appBundleID` / `isApp`
  (nil / false for device routes). The stored `inputName` of an app route is the app name.
- `SettingsStore` protocol + `UserDefaultsSettingsStore`: one JSON value under `settings.v3` (sorted keys); missing
  or corrupt JSON loads as empty settings.
- Migration (`LegacySettingsMigration`, runs in the store's `init` only while `settings.v3` is absent and any M1/M2
  `route.*` key exists; writes at once and removes every M1/M2 key): the M1 pair `route.inputLeft/inputRight`
  becomes an L/R input map for the stored input UID (0/1 stores nothing, a stored M2 map wins); one route from the
  stored input and output UID when both exist; every per-input-UID map, mode and hold moves to (that input UID,
  stored output UID), dropped without a stored output UID; the global intensity goes to every migrated entry; global
  bass management goes to the stored output UID; output maps stay per output UID.
- Input map (`InputChannelMap`, roles L R C LFE Ls Rs Lb Rb, L/R required): `defaultMap(inputChannels:)` puts L/R on
  1/2, mono on a 1-channel device, extras contiguous only on exactly 6 or 8 channels so open preamp inputs never
  look like 5.1. Problems: range before duplicates, L == R allowed, an extra equal to L/R/another extra is a
  duplicate; a stored map that no longer fits blocks enabling (no rewrite). `contiguousStart(inputChannels:)` needs
  the device count because the contiguous wiring depends on it.
- Output map: "starting at channel n" shortcut plus per-role pickers; problems (duplicates, channel beyond the
  device) block enabling with a localized hint. Output order L R C LFE Ls Rs (confirmed by test tones; the reference
  interface carries it on outputs 3-8).

## Engine wrapper and controller
- `RouteEngine` protocol + `CoreRouteEngine` (`@MainActor`, the only caller of `sf_engine_*`): `addRoute(config,
  inputUID:outputUID:) -> RouteID`, `removeRoute`, `setIntensity/setMode/setDetectHold(_:for:)`,
  `setBassManagement(outputUID:...)`, `setTestTone(outputUID:...)`, `setInputMap(_:for:)` (M3.5; blocks up to about
  100 ms on an active route: engine rebuild without a restart count), `routeStats` (incl. `inputSignalCycles`), `routeMeters`, `outputStats`,
  `outputMeters`. `RouteTypes.swift` maps the C values (`RouteState` incl. waiting states; unknown values and the M2
  stop states -> idle; `RouteInterruption`; `EngineError` with localized messages; `OutputStats`, `OutputMeters`).
- `RoutesController` (`@MainActor @Observable`, constructor-injected engine, catalog, permission, settings store,
  soak logger, stats and meter schedulers, clock, activity guard, app process catalog, process tap manager, tap
  retry scheduler, `appRoutesSupported`): a route is enabled exactly while it has an engine `RouteID` (new on every
  enable). Enable: device routes ask for the microphone (requested while undetermined, message when denied); app
  routes skip it and start the tap instead (App routes below). Then blockers (pending capture probe for every
  route, device absent, input or output map problem; app routes: below macOS 14.4, output absent, output map) refuse
  without calling the engine; the add config carries the route preferences and the output's bass settings. Live
  setters go by route id or output UID; test tone only while a route on the output is enabled. Device, source and
  input-map edits only while the route is off (exception: tap rebuilds change an app route's map live, the user
  cannot edit it); output-map edits only while every route on that output is off. `.microphoneDenied` shows only
  while an enabled route is a device route. The controller never restarts routes: the engine
  does, and the status shows `WAITING_DEVICE`/`WAITING_FORMAT` with the last error (else the interruption).
- Polling: stats every 1 s for every enabled route and its output; meters every 50 ms only for the route or output
  selected in the settings window while it is visible. `ProcessActivityGuard` (`Scheduling.swift`) keeps App Nap
  away while any route is enabled. Device names are refreshed from the catalog and persisted. `shutdown()` disables
  every route and stops the soak log.
- Feedback warning: `RoutesController.feedbackChannels(for:)` = device channels a same-device route both reads
  (input map) and writes (output map); `DisplayText.feedbackWarning` (en + de) shows in the menu row, the route
  page, the output page and the add-route sheet. It only warns, enabling is never blocked.
- `CoreAudioDeviceCatalog` listens to the system device list and, per listed device, to name, input and output
  stream configuration, streams and nominal rate (listeners added and removed with the list); a burst of changes
  gives one coalesced reload on the main queue, published through `changes` only when the list differs. It drops
  Sixfold's own tap aggregates (`DeviceListFilter.excludingOwnAggregates`, UID prefix `sixfold.apptap`, route and
  probe) BEFORE attaching its per-device main-queue listeners: a main-queue listener on a tap aggregate makes the
  next `AudioHardwareCreateProcessTap` take about 1.25 s and return object id 0 (spike, listener pitfall).

## App routes (M3.5)
Details: [app-routes.md](app-routes.md) (process catalog, tap system, tap manager, operation chain, capture
probe and heuristic, coreaudiod restart, statuses, limitations). Read it before changing anything app-route related.
Kit log: `os` `Logger` subsystem `dev.sixfold.kit`, category `taps` (failed tap HAL calls, orphan removal, restarts).

## Models and UI
- `DisplayText`: localized texts shared by menu and window: route label `"%@ -> %@"`, status (Off; while active
  format, active mode, auto/manual; "Waiting for device"/"Waiting for a supported format" with the reason),
  messages, meter rows (input rows only for wired roles), route and output counter rows.
- `MenuModel`: one row per route (label, status, toggle, message or enable blocker, feedback or double playback
  warning, "muted by another route" note, `opensPrivacySettings` for the capture hint), empty state, soak-log
  toggle, shutdown. `SettingsWindowModel`: selection of a route or an output, add-route draft (source kind device |
  app, app only when `canChooseAppSource` else `appSourceNote`; `appOptions` = running audio apps, playing first,
  then by name, plus one chosen with the open panel; `selectApp(url:)` refuses Sixfold's own bundle id and bundles
  without an id; mute picker; same device allowed, refusal reason, feedback or double playback warning;
  `resetAddRouteDraft()`), source switch of a disabled route on the route page (`changeSource`), icons from the
  bundle URL or `AppLocator` (`NSWorkspace.urlForApplication`, generic icon when not found), tapped device summary
  ("UMC 1820: 8 channels"), no input map editor for app routes, the M2 editors (input map, output map, mode, hold, intensity, bass
  management, test tones), meter rows, counters incl. restarts, last interruption, limiter engagements, max
  reduction, lookahead. Output map, bass management and test tones live on the output page; the route page
  shows `routeOutputSummary` ("USB Interface: channels 3-8") and `selectRouteOutput()` jumps there. The
  bass-management note shows while an enabled route on the output passes through.
- App (`Sources/SixfoldApp`): `MenuBarExtra` (`MenuContentView`: route rows, "Settings...", soak log, "Quit") plus a
  `Window` scene id `settings` (`SettingsWindowView`, `NavigationSplitView`: sidebar Routes and Outputs,
  `RouteDetailView`, `OutputDetailView`, shared editors in `Editors.swift`). `SixfoldMain` picks the App type: macOS
  15+ uses `.defaultLaunchBehavior(.suppressed)` and `.restorationBehavior(.disabled)`; on macOS 14 the window
  closes itself on appear unless `SettingsWindowPresenter.open` requested it. The presenter calls `openWindow` and
  `NSApp.activate()` (an agent app's window would stay behind). `AppComposition` injects
  `CoreAudioAppProcessCatalog` + `CoreAudioProcessTapSystem` on macOS 14.4+, else the `Unavailable*` pair, and
  calls `controller.start()`. The capture hint button opens `PrivacySettings.audioCaptureURL` with `NSWorkspace`.
  `Info.plist` has `NSAudioCaptureUsageDescription` (en/de in `Support/*.lproj/InfoPlist.strings`). `AppDelegate` returns false from
  `applicationShouldTerminateAfterLastWindowClosed`, so closing the window keeps the app running.
- Soak CSV (`CsvSoakLogger`): one file per logging session, one row per enabled route; columns and row rules in
  `Sources/SixfoldEngine/CLAUDE.md` > Diagnostics and soak log.
