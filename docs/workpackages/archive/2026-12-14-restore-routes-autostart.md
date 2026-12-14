# Restore enabled routes on launch and autostart at login

Implementation plan: [2026-12-14-restore-routes-autostart](../plans/2026-12-14-restore-routes-autostart.md)

## Goal

Sixfold comes back the way the user left it: the route toggles are persisted, every route that was switched on
starts again on the next launch, and the app can start itself at login. A route that cannot start right now for a transient
reason (device missing, capture probe pending, microphone not granted yet, engine refusal) stays switched on and
starts by itself as soon as the cause is gone; a map that does not fit the device switches the route off. Together the two M4 tasks make an unattended setup possible: log in, audio is
upmixed without opening the menu.

## Starting point

- `RoutesController`: a route is enabled exactly while it has an engine `RouteID`. `enable` refuses with a message
  when `enableBlocker` reports a blocker (probe pending, device absent, input or output map problem, app routes
  below 14.4); nothing retries later. The on/off state is not persisted (`Sources/SixfoldKit/CLAUDE.md` > Settings).
- Once an engine route exists, the engine already waits for and recovers lost devices (`WAITING_DEVICE`) and app
  routes already wait for their app ("Waiting for <app>").
- The engine can add a route whose device is absent, but the Kit resolves the default input map from the device
  channel count, so adding before the device exists would wire a 6/8-channel device as L/R only and skip the map
  checks. Decision (developer, 2026-12-14): the controller waits, not the engine.
- No autostart; `ServiceManagement` is not used anywhere.

## Scope

Terms: "on" = the user switched the route on (persisted `enabled`, `isEnabled` in code); "running" = it has an
engine route (`isRunning`). An on route that is not running is "waiting".

- Persisted toggle: `RouteDefinition` gains `enabled` (encoded in `settings.v3`, decoded only when present so
  existing JSON loads with every route off; an older build ignores the key). Set on user enable, cleared on user
  disable; `shutdown()` (Quit, logout) keeps it. Removing or replacing a route drops it (replace only happens while
  the route is off).
- Waiting: the controller tries to start every waiting route at the end of `start()`, after every device list
  change, and when the capture probe leaves `pending`. Transient causes keep the route on and waiting with a
  message or status: device absent, capture probe pending, microphone not granted, engine add error. Manual enable
  behaves the same (developer decision 2026-12-14): a route with an absent device is switched on and waits.
- Map problems (developer decision 2026-12-14): an input or output map that does not fit the present device is a
  configuration error, not a wait. An attempt that finds one switches the route off (persisted off) and shows the
  problem message; the user edits and switches it on again. Manual enable with a map problem is refused as today.
  A map whose device is absent cannot be checked; the check runs when the device appears. Known limitation: a
  device that briefly reports fewer channels while it comes up can switch a route with an edited map off.
- Microphone permission (device routes): every route switched on by the user and every route restored at launch
  is owed one request; owed routes share one request in flight; it is made only after the capture probe left
  `pending` and when the route's devices are present, so two TCC prompts never stack and a route that waits for
  its device is still asked once it appears. Not granted ->
  `.microphoneDenied` message, the route stays on; the OS never re-prompts after a denial; a later grant in System
  Settings is picked up at the next trigger because `.granted` needs no request.
- Engine add failure: message, the route stays on, retried on the next trigger (no timer).
- Edit rules: device, source and input-map edits still need the toggle off; output-map edits need no running route
  on that output (waiting routes do not block them).
- Statuses of a waiting route: device absent -> "Waiting for <device name>" (the existing "Waiting for %@" text,
  key generalized); capture probe pending -> the existing capture wait; any other cause -> "Waiting" (new) with the
  cause as the row message. App routes: the same rules; their app waits apply only while running.
- App Nap: the activity guard holds while any route is on (a waiting route must see device events promptly at
  login), not only while one runs.
- Quit and logout: the app delegate's `applicationWillTerminate` calls `shutdown()` (logout bypasses the menu
  Quit; autostart makes it the normal path); after `shutdown()` no automatic start reaches the engine.
- Autostart: `LoginItem` protocol + `ServiceManagementLoginItem` (`SMAppService.mainApp`, system framework
  `ServiceManagement`, no package) with status enabled / disabled / requires approval / unavailable (`.notFound`
  and `.notRegistered` count as disabled and registrable; ad-hoc builds report `.notFound` before the first
  register), register, unregister, open Login Items settings. An `@Observable` autostart model shared by the menu
  (toggle next to the soak log) and a new "General" page in the settings window sidebar (toggle, status text,
  "Open Login Items" button while approval is required, error message on a failed register/unregister). Status
  refreshed when the menu or the General page appears.
- All new strings en + de; Kit tests; docs (Kit area file, app-routes file, root CLAUDE.md, README, roadmap ticks
  for both tasks).

## Out of scope

- A global "restore routes on launch" preference (restoring is always on; the roadmap asks for the persisted
  toggle).
- Editing the input map of an on route (still needs the toggle off).
- Profiles, per-channel level and delay, test-signal wizard (separate M4 tasks).
- Observing TCC changes; re-prompting after a denial (the OS does not allow it).
- Engine changes (`Sources/SixfoldEngine`, C API): none needed.
- The two coreaudiod-restart backlog items.
- Login item for the signed M6 build (bundle id is a placeholder; registration follows the app path).

## Acceptance criteria

- [x] `settings.v3` JSON written before this change loads unchanged with every route off; a route switched on is
      written with `enabled: true` and survives a store round trip; Quit (`shutdown()`) leaves it `true`, a user
      disable writes `false`, `replaceRoute` yields `false`.
- [x] On `start()` every on route whose devices are present and unblocked gets an engine route with the same config
      as a manual enable (stored mode, hold, intensity, resolved input map, output map, output bass settings).
- [x] An on device route whose input or output device is absent creates no engine route, shows "Waiting for <device
      name>" (en) / "Wartet auf <device name>" (de) with the toggle on, and gets its engine route on the first device
      list change that brings the device; the default input map is resolved from the then-present device's channel
      count.
- [x] While the capture probe is pending no on route gets an engine route and no microphone request is made; when
      the probe ends every unblocked on route starts without user action.
- [x] An attempt that finds an input or output map problem switches the route off (persisted `false`), creates no
      engine route and shows the problem message; manual enable with a map problem is refused with the message and
      leaves the route off.
- [x] Manual enable of a route with an absent device switches it on, persists `enabled: true` and waits as above.
- [x] Microphone: with an undetermined permission one launch restore of two device routes makes exactly one
      `request()`, also when one route's device appears only after the probe ended, and a user enable during a
      request in flight joins it; a not granted result shows `.microphoneDenied` with the route on; later automatic attempts make no
      request; once the status becomes `.granted` the next trigger starts the route.
- [x] An engine `addRoute` error leaves the route on with the engine message and is retried on the next device list
      change; a success clears the message.
- [x] A user disable of a waiting route clears its waiting message, so the row shows the live enable hint (or none).
- [x] After `shutdown()` no automatic trigger (device list change, probe end, a resumed permission request) calls
      `engine.addRoute`.
- [x] `applicationWillTerminate` calls `shutdown()` (checked by code reading in the audit; not reachable from Kit
      tests).
- [x] On app routes restore through the same path as a manual enable (engine route at once with the tap aggregate
      UID, then waits for the app); below macOS 14.4 they stay on with status "Waiting" and the 14.4 note and never
      reach the engine; with an absent output they show "Waiting for <output name>".
- [x] The menu bar icon is filled only while a route runs; the activity guard holds while any route is on.
- [x] Autostart: the menu toggle and the General page toggle reflect `LoginItem` status (`.notFound` /
      `.notRegistered` -> off and switchable); switching calls register/unregister once; "requires approval" shows
      the hint and the "Open Login Items" button; a thrown error shows a localized message and the toggle returns to
      the real status; selecting General survives a route removal.
- [x] All new strings exist in en and de (`LocalizationTests` green); no user-facing string outside `L10n`.
- [x] Kit tests cover every criterion above with concrete expected values (fakes at the HAL, permission, login item
      and clock boundaries only).
- [x] Docs updated: `Sources/SixfoldKit/CLAUDE.md` (Settings, controller, Models and UI),
      `Sources/SixfoldKit/app-routes.md` (enable path, statuses), root `CLAUDE.md` (Kit unit line), `docs/README.md`
      (launch data flow), roadmap tasks "Autostart at login" and "Restore the enabled routes on app launch" ticked.
- [x] `VERIFY_LEVEL=quick node .claude/verify.js` green on the final plan tree.

## Post-merge checks

- Full verify on `main` in the main checkout (no CI), once the session's work on `main` is done.
- Manual test from `dist/` (`tools/make-app.sh release dist`, `open dist/Sixfold.app`), reported to the developer
  as their checklist: enable a route, Quit, relaunch -> it runs again; unplug the output interface, launch -> row
  shows "Waiting for <device>", plug it in -> route starts; switch autostart on, log out and in -> Sixfold starts
  and the route runs; autostart off -> no start at the next login; System Settings > Login Items shows the entry
  state that the General page reports.
- Login item spike on the ad-hoc `dist/` build: record the `SMAppService.mainApp` status before and after
  `register()`; if it stays `.notFound` after a successful register, report it to the developer (the toggle would
  then read off although registered).
- Microphone at login: after `tccutil reset Microphone dev.sixfold.Sixfold` with autostart on and a device route on,
  the first login shows the capture prompt first and the microphone prompt only after it.
- Logout with a running route: the app terminates cleanly (no crash report); the route is restored at the next login.
- Device with an edited input map, unplugged and plugged in several times: the route never switches itself off
  (known limitation if it does: report to the developer).

## Open questions

None.
