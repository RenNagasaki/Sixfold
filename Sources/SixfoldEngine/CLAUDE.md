# SixfoldEngine (C++ engine, C API)

Root: [CLAUDE.md](../../CLAUDE.md). C API (calls, errors, states, stats, validation): [include/CLAUDE.md](include/CLAUDE.md).

## Structure (M3)
- `Engine` (`engine.hpp`) holds routes by id (`RouteRecord`, ids monotonic from 1) and one `OutputBus` per output
  UID: output IOProc, `OutputMix`, output map, bass settings, test tone, 8 atomic route slots
  (`std::atomic<LiveRoute*>`), an epoch. `LiveRoute` = one prepared run of a route: `Route`, scratch blocks, its own
  input IOProc (ctx = the LiveRoute). Two routes from one input device = two input IOProcs; input == output device =
  an input and an output IOProc on one device. App routes (M3.5): the Kit passes its private tap aggregate UID
  (`sixfold.apptap:<bundle id>|<output UID>`) as the input UID; the engine treats it as an ordinary input device,
  so app quit, relaunch and rate changes go through the normal restart policy.
- Output cycle: zero the device buffers, per bus chunk `OutputMix::begin`, `Route::pull` of every non-null slot into
  its scratch + `add`, `finish`, write the mapped channels. The output-gap flag goes to every route's `pull`. Bus
  chunk = output buffer range max clamped to `Route::kMaxBlockFrames`; every route on the bus is prepared with
  `maxBlock >=` the chunk. Overload counters: input per route, output per bus.
- Quiescence: the bus epoch (`std::atomic<uint64_t>`, seq_cst) is incremented on output IOProc entry and exit. After
  clearing a slot the control queue reads it once: even -> no cycle holds the pointer; odd -> wait until it changes
  (no timeout; a stopped IOProc never leaves it odd).
- A (re)prepare never runs on a linked object: a restart builds a new `LiveRoute` / `OutputMix`, prepares it
  unlinked and swaps it in under the registry lock; the old one is freed afterwards on the control queue.
- Joining a running bus primes and fades in without touching the other slots. Removing a route: `requestStop`, wait
  for silence (real time, <= 100 ms), clear the slot, quiesce, stop and destroy its input IOProc, free. Removing the
  last route also fades the bus tone out and waits until the bus rendered L + `maxCalibrationDelayFrames()` more frames
  (limiter and calibration delay tail), bounded by 200 ms in total, then stops and destroys the output IOProc. A bus runs while its output device is usable, even
  when all its routes wait.

## Threads, queues and locks
- Audio thread = the HAL IOProc threads (`CoreAudioBackend` creates IOProcs with a NULL dispatch queue). On them: no
  allocation, locks, syscalls, logging, ObjC or Swift. Tests assert zero allocations in the input and output cycle
  (3 routes on a bus) and in `process`/`write`/`read`/`update`/`estimate` (`AllocationScope`).
- Input and output IOProcs of a route share only lock-free state: ring buffer, `FillEstimator` (seqlock; both sides
  pass the callback's `nowSec`), atomics for parameters and stats, double-buffered meters.
- Control queue `sixfold.engine.control` (serial): every public control call runs there (`dispatch_sync`), plus all
  automatic work (debounce, retries, restarts, teardown) and timer callbacks. Listeners run on the serial queue
  `sixfold.engine.events` and only `dispatch_async` to the control queue, never the reverse.
- Engine mutex: guards the IOProc running flags (immediate stops on the events queue against starts and stops on the
  control queue). Registry lock: guards the route and bus maps and every non-atomic field `get_*` read; the control
  queue takes it only to link, unlink or free, never across a device start or a fade wait. Lock order: engine mutex,
  then registry lock.
- Time: injected `ControlTimer` (`control_timer.hpp`, one-shot callbacks on the control queue; dispatch timers in
  production, `ManualControlTimer` (`Tests/EngineTests/manual_timer.hpp`) in tests). The only real-time waits are
  the bounded silence waits on route removal. Test hooks in `engine_internal.hpp` (`createWithBackend(backend,
  timer)`, `drainEvents`, `listenerContextCount`, `setOutputCycleHook`); `FakeBackend` records the dispatch queue
  label of every call.
- IOProc client blocks: `CoreAudioBackend` never frees one. `destroyIOProc` retires it (`IOProcSlot` in
  `io_proc_slot.hpp`: atomic active flag, calls after `retire()` are ignored) and keeps it in `retired_` until the
  backend is destroyed, because the HAL called an IOProc after its block was freed when a tap aggregate was
  destroyed under a running route (crash in the M3.5 manual test). A failed `AudioDeviceStop` or
  `AudioDeviceDestroyIOProcID` is logged with `os_log` (subsystem `dev.sixfold.engine`, category `backend`); the
  `'!dev'` of a destroy after a tap aggregate is gone is expected and harmless.

## Device watches and restart policy
- One watch per device UID used by any route (input or output), kept in sync with the route set (`syncWatches`):
  listeners for alive, nominal rate, stream format, stream configuration and processor overload on the resolved
  device, plus one device-list listener on the system object. A watch context carries an active flag; events of a
  removed watch are dropped. Contexts are freed on the control queue after `removeListener`, a drain of the events
  queue and one more control turn, so their count stays bounded over any number of restarts.
- Immediate stops (events queue, engine mutex, only `stop`, never free, unlink or start): a format event on a device
  stops the input IOProcs of its routes (they fade over what is left in the ring) and, for an output device, the
  output IOProc and the input IOProcs of all its routes. Alive false or a device-list change stops every IOProc on a
  device whose UID no longer resolves to the same AudioObjectID.
- Control queue then: format event -> interrupt the affected routes and bus (`WAITING_FORMAT`, last interruption
  format changed) and start a 200 ms debounce per device UID (each new event restarts it); after it the watch is
  re-registered and everything is retried. Loss -> `WAITING_DEVICE`, last interruption device lost; recovery comes
  from the device-list listener or the 2 s retry.
- Retries: on every device-list or property event and every 2 s while any route is not running (one-shot timer
  re-armed after each pass). Every attempt resolves the UID again (`deviceForUID`), so a reused AudioObjectID with
  another UID is never started. No back-off. A device in debounce is skipped by the retry.
- Every start re-applies the last accepted values: intensity, mode, hold per route (stored in the route's config),
  bass management of the bus on every route, the bus test tone and speaker calibration (`OutputBus` trim/delay,
  set right after the tone in `startBus`, before the swap) on the new `OutputMix`. Counters: `Route::prepare`
  zeroes the route counters, so the record keeps a base per route id (added up at every swap) and `get_route_stats`
  reports base + live. A restart = successful start after an interruption.
- Input map rebuild (`set_route_input_map` on an active route, `rebuildRoute`): `detachRoute` (the fade and unlink
  part shared with `interruptRoute`) without setting `interrupted` or `last_interruption`, then `startRoute` at once
  on the control queue, then `updateRetryTimer`. A failed start leaves the route waiting with `interrupted` false,
  so its later start counts no restart.

## Input roles and discontinuities (M2)
- `LiveRoute` keeps a channel location and a planar scratch block per wired role; unwired roles are null pointers in
  the `roles8` array passed to `Route::push`. The wired mask (L/R plus every non-NONE extra, `wiredMaskFor`) goes to
  `Route::prepare` (the engine uses only the role API).
- `input_signal_cycles`: the input IOProc scans the copied role blocks of the cycle (wired roles only) for a sample
  `!= 0.0f` and bumps a relaxed atomic in `LiveRoute` once per such cycle; `Counters` carries it across restarts.
- `SampleTimeTracker::observe` returns whether the cycle starts after a gap. Input: the gap is passed as
  `seamBefore` of the first chunk; a cycle with `input == nullptr` (or 0 frames) leaves a pending seam for the next
  push. Output: the gap is passed as `gapBefore` of the first chunk (pending across a cycle without buffers).
- Known limitation: an invalid time stamp resets the tracker's reference, so a gap right after it is not seen
  (neither counted nor smoothed).

## Diagnostics and soak log
- Stats and meters: see [include/CLAUDE.md](include/CLAUDE.md). Soak log (`SoakLogger` in the Kit): CSV in
  `~/Library/Logs/Sixfold/soak-<UTC timestamp>Z.csv`, POSIX locale, UTC, one row per enabled route every 10 s plus
  an immediate row for a route that is new in the log or whose discontinuity, mode-switch, seam-fade, seam-skip,
  gap-fade, restart or limiter-engagement counter increased. Columns: `input_uid,output_uid` (RFC 4180 quoted),
  `timestamp,state`, the M1/M2 stats columns, then `restarts,limiter_engagements,limiter_max_reduction_db` (limiter
  values of the route's output), then `input_signal_cycles` (M3.5, last column).
- Reference measurement (manual check of a few minutes, not a soak; virtual 6 ch device -> USB interface, 48 kHz,
  512-frame buffers): drift +0.2 ppm, ratio 1.000000, internal latency 24 ms (256-frame buffers would give about 12
  ms), all counters 0.
