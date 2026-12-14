# Per-channel level and delay per output

Implementation plan: [2026-12-14-per-channel-trim-delay](../plans/2026-12-14-per-channel-trim-delay.md)

## Goal

Let the user calibrate the speakers of an output device: a level trim (dB) and a delay (ms) per output channel
L R C LFE Ls Rs, applied live without clicks or device restarts, persisted per output UID. This is the base the
later test-signal wizard (M4) builds on, so the test tone passes through the calibration.

## Starting point

- `OutputMix` (`Sources/SixfoldCore`) per output device: unity sum of the routes, test tone (replaces the program),
  linked peak limiter (lookahead 1.5 ms), post-limiter meter. No per-channel gain or delay anywhere.
- Per-output settings so far: output map, bass management (`OutputPreferences`, `sf_engine_set_output_bass_management`,
  first route's `SfRouteConfig` sets the bus), test tone (`sf_engine_set_output_test_tone`).
- Engine re-applies stored bus values to every new `OutputMix` on a restart; removing the last route waits for the
  limiter tail (L frames, bounded 200 ms in total) before stopping the output IOProc.

## Scope

- Core: new DSP stage `ChannelCalibration` (6 channels): per-channel gain from trim dB, smoothed with
  `SmoothedValue` (5 ms); per-channel delay line (capacity for 30 ms at the output rate plus one block, allocated in
  `prepare`, no allocation on the audio thread); a delay change crossfades from the old tap to the new tap over
  20 ms raised cosine; a change arriving during a crossfade waits until it ends, then the latest value starts the
  next crossfade (latest wins, intermediate values are skipped). Wired into `OutputMix::finish` after the test tone
  and before the limiter and meter. Control setters via atomics; values set before the first `finish` after
  `prepare` apply immediately (no ramp, no crossfade).
- Ranges: trim -12..+12 dB, delay 0..30 ms (engine accepts any finite value in range; the UI steps 0.5 dB and
  0.1 ms). Delay in frames = round(ms * rate / 1000).
- Engine / C API: append `output_trim_db[6]` and `output_delay_ms[6]` to `SfRouteConfig` (defaults 0; the first
  route on an output sets the bus calibration, like bass management); new
  `sf_engine_set_output_calibration(engine, output_uid, const float trim_db[6], const float delay_ms[6])` (validate
  range first, NULL UID or array -> `SF_ERR_INVALID_ARGUMENT`, then `SF_ERR_ROUTE_NOT_FOUND` when no route uses the
  UID); stored on the bus and re-applied to every new `OutputMix`; the last-route removal waits for the limiter tail
  plus the largest channel delay (still bounded by 200 ms in total).
- Kit: `OutputPreferences` gains `channelTrimDb` and `channelDelayMs` (6 values each, default 0; its init rounds to
  0.5 dB / 0.1 ms and clamps, non-finite or wrong length -> defaults; decoded only when present so older
  `settings.v3` JSON loads unchanged);
  `RouteConfig` carries them into the add; `RouteEngine.setCalibration(outputUID:trimDb:delayMs:)`;
  `RoutesController` setters per channel (persist, apply live when a route on the output runs; editable at any time
  like bass management) plus reset-to-zero for the output.
- App: section "Speaker calibration" on the output page: per channel (in the order L R C LFE Ls Rs, labelled like
  the test-tone buttons) a "Level" stepper (dB) and a "Delay" stepper with a numeric field (ms), plus "Reset
  calibration" (all six channels to 0); all strings en + de.

## Out of scope

- Test-signal wizard, distance (m) input, automatic measurement (next M4 task).
- Profiles.
- Per-route calibration.
- Showing the added delay in route latency stats (`internal latency` stays the route's own latency).
- The two coreaudiod-restart backlog items.
- Known effect, accepted: the trim sits before the linked limiter, so a positive trim on one channel can make the
  limiter reduce all channels together.

## Acceptance criteria

- [x] `ChannelCalibration` core tests: trim +6 dB gives a settled gain of 1.99526 (10^(6/20)) within 1e-5 on a DC
      input; -12 dB gives 0.251189; delay 10 ms at 48 kHz shifts an impulse by exactly 480 frames, at 44.1 kHz by
      441; settled trim 0 / delay 0 is bit-exact identity; a delay change by a quarter period (0 -> 5.25 ms on 1 kHz,
      issued at frame 5120) produces no sample step larger than 0.0654 + 1e-3 while an instant switch exceeds 0.5,
      and ends bitwise on the new tap after 20 ms; a second change during a crossfade is applied after it (latest
      wins); `maxDelayFrames` includes the crossfade source tap; zero allocations in `process`.
- [x] `OutputMix` test: the test tone passes through the calibration (tone on C with trim -6 dB measures 0.1 RMS
      * 0.501187 within 1 %, delayed by the set delay); post-limiter meter reflects the calibrated output.
- [x] Engine tests (`FakeBackend`): first route's config sets the bus calibration, later routes' fields are
      ignored; `sf_engine_set_output_calibration` applies to the running bus, is stored, and survives a bus restart
      (output device returning under a new id) without a ramp from unity; a setter on a waiting bus applies when its
      device appears; last-route removal plays the delayed tail out (red with the old wait); range, NaN/inf, NULL arrays and unknown UID give the documented
      errors in the documented order; zero allocations in the output cycle with a non-zero delay.
- [x] Validation tests: trim -12..+12 and delay 0..30 boundaries accepted, just outside rejected, in
      `SfRouteConfig` and in the setter.
- [x] Kit tests: `OutputPreferences` round-trips through `settings.v3`; older JSON without the fields loads with
      zeros; clamping and rounding to 0.5 dB / 0.1 ms; the add config carries the stored calibration; a setter on an
      output with a running route reaches the engine with all six values, without a running route it only persists;
      reset sets all to 0.
- [x] Output page shows the calibration section; every new string present in en and de (`LocalizationTests`).
- [x] `VERIFY_LEVEL=quick node .claude/verify.js` green on the plan branch tree.
- [x] `docs/ROADMAP.md` task "Per-channel level and delay" ticked; `CLAUDE.md` recipe "New engine parameter"
      (per-output DSP path), the area files and `docs/README.md` (diagram and bus order) updated.

## Post-merge checks

- Full verify on `main` (no CI): `node .claude/verify.js` green.
- Manual (developer, from `dist/`): trim and delay change live on a running 5.1 route without clicks; test tone on
  each channel follows its trim; values persist across Quit/relaunch.

## Open questions

None.
