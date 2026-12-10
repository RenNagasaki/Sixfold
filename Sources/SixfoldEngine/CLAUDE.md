# SixfoldEngine (C++ engine, C API)

Root: [CLAUDE.md](../../CLAUDE.md).

## C API (`sixfold_engine.h`)
- All `sf_engine_*` calls come from ONE non-audio thread (the main actor, through the Kit's `CoreRouteEngine`). Errors are `SF_*` codes;
  the header comments are the contract for each call. Append-only: `SfStats`/`SfMeters` fields are only
  ever appended (Swift imports the plain C structs, no C++ interop).
- States: `IDLE -> start -> PRIMING -> RUNNING`; device loss or a format/rate/channel change ->
  `STOPPED_DEVICE_LOST` / `STOPPED_FORMAT_CHANGED` (devices stopped, no auto restart in M1).
  `stop` from PRIMING/RUNNING fades out (20 ms), stops devices, returns IDLE; from STOPPED_* tears down.
- `SfRouteConfig`: input roles L/R (`input_left/right`, equal allowed) plus `input_extra[6]` (C LFE Ls Rs Lb Rb,
  `SF_CHANNEL_NONE` = unwired), `output_map[6]` (device channel per L R C LFE Ls Rs, distinct), intensity 0..1,
  `small_mask`, crossover 40..200 Hz, LFE gain -20..+10 dB, safety 0..20 ms, `mode` (auto/upmix/passthrough),
  `detect_hold_sec` 5..60. Same device for input and output is rejected in M1 (M3 item). Rate ratio must be
  within 0.25..4 (e.g. 192k <-> 48k is rejected).
- Validation order (`validateRoute`, first failure wins): parameters (intensity, bass management, safety, mode,
  hold; NaN/inf rejected) -> same device -> device present and alive -> L/R range -> extras range (skipping
  `SF_CHANNEL_NONE`) -> output map range -> output map duplicates -> extras duplicates (equal to L, R or another
  extra) -> float32 for every wired input role and the output map, rate ratio.
- Setters validate in any state and apply live (smoothed; mode with the route's 100 ms crossfade, hold applies to
  the frames already counted). Values set in IDLE are overridden by the next start's config. `Route::prepare`
  resets mode and hold, so start applies them right after it. No setter and no format or fold change ever stops
  or starts a device. `sf_engine_get_meters` starts a new window and has a single reader.

## Threading and audio-thread rules
- Audio thread = the HAL IOProc threads (`CoreAudioBackend` creates IOProcs with a NULL dispatch queue,
  so callbacks run on the HAL thread). On them: no allocation, locks, syscalls, logging, ObjC or Swift.
  Tests assert zero allocations in `process`/`write`/`read`/`update`/`estimate` (`AllocationScope`).
- Input and output IOProcs share only lock-free state: the ring buffer, `FillEstimator` (seqlock; both
  sides pass the callback's `nowSec`), atomics for parameters and stats, the double-buffered `Meter`.
- Property listeners (alive, nominal rate, stream format, channel count) run on the serial queue
  `sixfold.engine.events`; their stop work only stops devices and sets the state. Full teardown (remove
  listeners, drain the queue twice, stop, destroy IOProcs) happens on the next control call, never inside
  a listener. Generation numbers discard events of an earlier start.

## Input roles and discontinuities (M2)
- `ActiveRoute` keeps a channel location and a planar scratch block per wired role; unwired roles are null
  pointers in the `roles8` array passed to `Route::push`. The wired mask (L/R plus every non-NONE extra) goes to
  `Route::prepare` (the engine uses only the role API; the M1 route overloads are gone).
- `SampleTimeTracker::observe` returns whether the cycle starts after a gap. Input: the gap is passed as
  `seamBefore` of the first chunk; a cycle with `input == nullptr` (or 0 frames) leaves a pending seam for the
  next push. Output: the gap is passed as `gapBefore` of the first chunk (pending across a cycle without buffers).
- Known limitation: an invalid time stamp resets the tracker's reference, so a gap right after it is not seen
  (neither counted nor smoothed).

## Diagnostics and soak log
- `SfStats`: fill/target, ratio, drift ppm, underruns, overruns, excess discards, HAL overloads per side,
  rate scalars, internal latency, callback counts, sample-time discontinuities per side (gap > 0.5 frame
  between expected and actual device sample time; last gap size in frames and time since the first cycle),
  detected input format and active mode (`SF_FORMAT_NONE` in IDLE; STOPPED_* keeps the route's last values),
  mode switches, input seam fades, skipped seams, output gap fades. `SfMeters.input_extra_*` = roles 2..7.
- Soak log (`SoakLogger` in the Kit): CSV in `~/Library/Logs/Sixfold/soak-<UTC timestamp>.csv`, POSIX locale, UTC,
  one row every 10 s plus an immediate row whenever a sample-time discontinuity, mode-switch, seam-fade,
  seam-skip or gap-fade counter increases.
- Reference measurement (manual check of a few minutes, not a soak; virtual 6 ch device -> USB interface,
  48 kHz, 512-frame buffers): drift +0.2 ppm, ratio 1.000000, internal latency 24 ms (256-frame buffers would give about 12 ms), all counters 0.
