# Recover from an orphaned tap aggregate after a coreaudiod restart

Implementation plan: [2026-12-12-orphan-tap-aggregate](../plans/2026-12-12-orphan-tap-aggregate.md)

## Goal

An app route recovers by itself after a coreaudiod restart, without relaunching Sixfold. Today it can stay broken
until a relaunch, retrying every 2 s with `kAudioHardwareIllegalOperationError` ('nope').

## Starting point

Observed 2026-12-12 with a Music -> Loopback route: coreaudiod restarted at 04:30 (XPC connection interrupted, all
objects gone). Some event made the Kit rebuild; while the server recovered, `AudioHardwareCreateAggregateDevice` and
the aggregate destroy failed with 0x10000004 (`MACH_SEND_TIMED_OUT`, client-side timeout, 30 s each), so the Kit
treated the build as failed and destroyed the tap. At 04:31:50 the server completed the queued create: an aggregate
with the route's deterministic UID `sixfold.apptap:<bundle id>|<output UID>` existed, and the engine started on it
(it resolves the UID with `kAudioHardwarePropertyTranslateUIDToDevice`), without its tap. From then on every build
failed with 'nope' because the Kit does not know the orphan. Quitting Sixfold removes it (private aggregates die
with the process). Two more gaps: nothing listens to `kAudioHardwarePropertyServiceRestarted`, so a recorded tap
whose objects died with the server only gets rebuilt if some other event fires; and the Kit logs no failed HAL call.

## Scope

- Orphan removal: `ProcessTapSystem.existingAggregate(uid:)`; `CoreProcessTapManager.build` destroys an aggregate
  already holding the route's UID before creating its own (never one recorded in its own taps); the probe does the
  same for its UID.
- Service restart: `ProcessTapSystem.serviceRestarts()` (listener on `kAudioHardwarePropertyServiceRestarted`);
  the manager then drops every recorded tap without HAL calls and emits `.needsRebuild` for each; the controller's
  existing rebuild path builds them.
- Logging via `os_log` (subsystem `dev.sixfold.kit`, category `taps`, values `privacy: .public`; bundle ids, device
  UIDs and statuses only): every failed tap/aggregate/probe HAL call, every removed orphan, every service restart.
- Tests with the fake tap system; docs in `Sources/SixfoldKit/app-routes.md` and `Sources/SixfoldKit/CLAUDE.md`.

## Out of scope

- The per-second microphone status read of the stats poll (harmless, cheap).
- Process taps whose timed-out create completes later: they leak until quit; they have no reader, so they do not
  mute the app, and their random UUIDs never collide.
- Two Sixfold processes at once (dev and release build) holding the same private aggregate UID.
- Engine changes; restoring routes on launch (M4). Whether device routes recover after a coreaudiod restart goes
  to the roadmap Backlog.

## Acceptance criteria

- [x] A build whose aggregate UID is held by an orphan destroys exactly that orphan (by its object id) and succeeds (test, red before the fix).
- [x] A build without an orphan issues no aggregate destroy (explicit assertion in the manager build test).
- [x] A second build of a key that already has a tap never destroys that tap's aggregate (concurrency test).
- [x] A service restart drops every recorded tap without HAL calls, emits `.needsRebuild` for each and re-subscribes the device observers; an enabled app route then builds again (manager test and controller test, proven without the orphan path).
- [x] A build overtaken by a service restart records nothing, throws `.serviceRestarted` without a route message, and the retry builds the route again (tests).
- [x] After `stopObserving` a service restart changes nothing (test).
- [x] The capture probe removes an aggregate holding the probe UID before creating its own (code review; HAL only).
- [x] Failed tap, aggregate and probe HAL calls, removed orphans and service restarts are logged with readable values (code review of `privacy: .public`).
- [x] `Sources/SixfoldKit/app-routes.md` documents the coreaudiod-restart pitfall and recovery; `Sources/SixfoldKit/CLAUDE.md` names the Kit log.
- [x] Manual test on the assembled app (`tools/make-app.sh release dist`), regression check: with an enabled Music route, `sudo killall coreaudiod`; the route plays again without relaunch, within 10 s when no `dev.sixfold.kit` failure is logged, otherwise within 30 s after the last logged timeout; the log shows the service restart.
  Partially verified 2026-12-12 (accepted by the developer): the log showed "coreaudiod restarted" and no failed tap call afterwards; playback recovery was not confirmed because coreaudiod hung system-wide after the kill. Open half moved to the roadmap backlog.
- [x] Green `VERIFY_LEVEL=quick node .claude/verify.js` on the final tree.

## Open questions

None.
