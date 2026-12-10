# M2: multichannel passthrough and click-free transitions

Implementation plan: [2026-12-10-m2-multichannel-passthrough](../plans/2026-12-10-m2-multichannel-passthrough.md)

## Goal

Original 5.1 and 7.1 mixes that arrive on a multichannel virtual input are no longer ruined: today the route
reads only one input pair and upmixes it, so centre, LFE and surround content is dropped. After M2 the route
reads up to eight input roles, detects real multichannel content and passes it through unchanged (output map
only; 7.1 folded to 5.1), falls back to the upmix for stereo content with a hold time so quiet passages do not
toggle modes, and lets the user override the mode per route. While the route runs, the menu always shows what
arrives (detected format) and what the route does with it (active mode). Every transition (upmix <-> passthrough, 7.1 fold on/off)
is a crossfade with the devices kept running, and device sample-time discontinuities, counted since M1, are
smoothed instead of clicking. Covers all five M2 tasks of `docs/ROADMAP.md`.

## Starting point

- `main` at 801b58e: M1 merged (11eb15b). One route, input pair -> ring (2 ch) -> drift resampler -> upmix ->
  output map; start/stop/underrun fades; test tones; meters; `SfStats` incl. sample-time discontinuity
  counters (`SampleTimeTracker` in `engine.cpp`, counted only, no audio treatment).
- `RingBuffer` and `Meter` already support up to 8 channels; `Route` is hard-wired to 2 input channels and
  `Route::push(left, right, ...)`.
- Kit: input pair setting (`route.inputLeft/inputRight`, global, not per UID), output map per output UID with a
  "starting at channel n" shortcut plus per-role pickers.
- Reference environment: 6-channel virtual input device at 48 kHz carrying L R C LFE Ls Rs on channels 1-6,
  USB interface with the 5.1 speakers on outputs 3-8.

## Definitions used below (binding)

- Roles (input): L R C LFE Ls Rs Lb Rb, index 0..7. Extra roles = C LFE Ls Rs Lb Rb (index 2..7).
  5.1 group = C LFE Ls Rs; 7.1 group = Lb Rb. A role is wired when the input map assigns it a device channel.
- Detector window: max(pushed chunk, 10 ms of input frames); peaks are accumulated across chunks until the
  window is full, so the result does not depend on the device buffer size.
- Active (per role, per window): sample peak |x| >= 1e-4 (-80 dBFS peak).
- Attack: a group becomes detected after >= 20 ms (input frames) of consecutive windows in which at least one
  wired role of the group is active; an inactive window resets the attack count.
- Release: a detected group is dropped after the hold time (5..60 s, default 10 s) of input frames in which the
  group is inactive while at least one wired role outside the group is active. Windows in which every wired role
  is inactive (total silence) do not count towards release and do not reset it. A hold changed during a running
  release applies to the frames already counted (shorter hold -> release at the next window if exceeded).
- Detected format: `none` until any wired role was active since start; then `7.1` if the 7.1 group is detected,
  else `5.1` if the 5.1 group is detected, else `stereo`.
- Mode: `auto` (passthrough while the format is 5.1 or 7.1, else upmix), `upmix`, `passthrough` (forced).
  Active mode = what the output renders (the target of a running crossfade).
- Passthrough stage: out L R C LFE = in L R C LFE; out Ls = g*Ls + f*Lb, Rs = g*Rs + f*Rb, with (g, f) = (1, 0)
  while 7.1 is not detected and (0.70710678, 0.70710678) while it is; unwired roles read as 0. No bass
  management, no test-tone change (the test tone still replaces the program in both modes).
- Bit-exact: with (g, f) settled at (1, 0) the passthrough stage output equals its input sample for sample
  (bitwise, incl. sign and denormals as delivered). The drift resampler stays in the route (separate device
  clocks), so the route end to end is "transparent", measured as the error below.
- Click metric (from M1): max |y[n] - y_ref[n]| over the event, y_ref = the unprocessed signals combined with the
  ideal gain curves; click-free = <= 0.001.
- Fades: mode crossfade 100 ms raised cosine, complementary (gains sum to 1); fold ramp 50 ms; seam dip 2.5 ms
  out + 2.5 ms in; output-gap fade-in 2.5 ms.
- Input seam: a point in the input frame stream where audio is cut: a device input sample-time gap, an input
  cycle without data, an overrun short write or an excess discard. Seams are smoothed with the seam dip.
- Discontinuity: the HAL-level sample-time gap counted since M1 (`input/output_discontinuities`).
- "Per route" (roadmap) = per input UID while there is one route (M2); M3 moves it to the route key.

## Scope

- Core: input format detector (window, attack, hold, release as defined), passthrough stage with smoothed 7.1
  fold, `Route` carrying all wired input roles through ring and resampler, upmix and passthrough rendered in
  parallel with a crossfade on every mode change, live mode and hold setters, input seam dip for every input
  seam (incl. excess discards and overrun short writes) and output-gap fade-in, new stats.
- Engine and C API (append-only): input map for the extra roles, mode, hold time, setters, detected format,
  active mode, switch and fade counters, meters for the extra input roles; validation; IOProcs read all wired
  roles and pass discontinuity flags to the route. Devices are never stopped or restarted by mode, hold, format
  or fold changes.
- Kit and app: input channel map per input UID (shortcut "starting at channel n" plus per-role pickers, like the
  output map; legacy pair migrated), mode picker and hold time (5-60 s) persisted per input UID and applied live,
  status line with detected format and active mode, input meters per wired role, counters, soak CSV columns,
  all strings en + de.

## Out of scope

- Multiple routes, hot-plug, rate changes, same device in and out (M3); calibration and profiles (M4); music
  mode (M5); signing (M6); loudness-compensated centre (backlog).
- Changing the input or output map while the route runs (start/stop as in M1).
- Format detection while no route runs: the engine has no input IOProc then, so the menu shows "Not running"
  instead of a format (no idle input monitor). While the route runs, format and mode are always visible.
- A limiter after the 7.1 fold: correlated Ls + Lb can peak above 0 dBFS and clip at the device (accepted).
- 7.1 on real hardware: the reference virtual device has 6 channels, so 7.1 detection and fold are covered by
  automated tests only.
- Reading the device's channel layout property; other layouts than L R C LFE Ls Rs [Lb Rb] (the input map covers
  different orders); 7.1 output devices (output stays 5.1).
- Bass management in passthrough (user decision 2026-12-10).
- Undoing an output-side gap: samples the device dropped cannot be crossfaded after the fact; M2 fades the
  resumption in.

## Acceptance criteria

- [x] Detector (core test, 48 kHz, 1 kHz sines, levels as sample peak): with 512-frame chunks L/R only ->
  `stereo`; C at -70 dBFS added -> `5.1` after the 2nd consecutive active chunk (21.3 ms >= 20 ms) and not
  after the 1st; with 32-frame chunks a 40 Hz LFE-only sine at -70 dBFS -> `5.1` within 40 ms; C at -90 dBFS
  -> stays `stereo`; C silent while L/R active: still `5.1` after hold - 1 window, `stereo` after hold + 1 window
  (hold 10 s and 5 s); hold changed during a release (7 s into hold 10 s: set 5 s -> `stereo` at the next
  window; set 20 s -> still `5.1` at 19 s, `stereo` at 20 s + 1 window); 120 s of total silence keeps `5.1`;
  Lb at -60 dBFS -> `7.1`, also with the 5.1 group silent; `7.1`, then Lb/Rb silent while only C is active for
  hold + 1 window -> `5.1`; unwired roles never count.
- [x] Passthrough stage bit-exact: for 6 and 8 wired roles with fold settled off, output == input bitwise
  (memcmp) for random data incl. negative zero and denormals; unwired roles output exactly 0.
- [x] 7.1 fold: with 7.1 detected, after the 50 ms ramp Ls' = 0.70710678 * (Ls + Lb) within 1e-6; the ramp is
  click-free by the click metric; without 7.1 detected Ls' == Ls bitwise.
- [x] Route transparency (core test, drift 0, 48 kHz both sides, mode passthrough, 6 and 8 roles, 1 kHz sine at
  -6 dBFS in phase on every wired role): per output channel the residual of a least-squares sine fit (method of
  the M1 route tests) has a peak <= 1e-4 over >= 1 s after the start fade and the fold ramp; the fitted amplitude
  is within 1e-4 of 0.5 (with 8 roles 7.1 is detected, so Ls/Rs expect 0.70710678 * (0.5 + 0.5) = 0.7071); all
  outputs have the same fitted phase within 1e-3 rad; an impulse on every 5.1 role arrives within +-1 frame of
  the reported internal latency. Measured values are reported.
- [x] Mode crossfade: auto switches (both directions), manual overrides and a reversal 50 ms into a crossfade are
  click-free by the click metric against the ideal complementary mix of separately rendered upmix and
  passthrough, starting at the output frame the route records for the crossfade start; an underrun during a
  crossfade resumes in the target mode without an extra switch; no underrun caused by a switch and no device
  stop/start during setter-driven or format-driven switches (fake backend call log unchanged).
- [x] Test tone: in passthrough with 6 wired roles a tone on C appears only on output C (others exactly 0); a
  tone during a crossfade keeps 0.1 RMS without modulation.
- [x] Input seam: a seam in a 1 kHz sine input (100 frames cut out) is click-free by the click metric against the
  input with the ideal dip; with the dip disabled the peak second difference of the output within +-2.5 ms of
  the seam is >= 10x that of the continuous sine, with the dip <= 1.5x (the undipped run pushes the same cut with
  `seamBefore = false`; no test switch in `Route`); `input_seam_fades` counts 1; latency unchanged within 1
  frame. Three seams 512 frames apart before the output reaches the first -> 3 fades, each click-free. Two seams
  at the same position or closer than 5 ms -> one merged dip, both counted. A seam inside the priming trim -> 0
  fades, `input_seams_skipped` 1. An excess discard and an overrun short write are smoothed the same way
  (click-free, counted as fades). With 32-frame blocks on both sides and safety 0 the shortened fall is
  reported (click metric value, no threshold).
- [x] Output gap: after a fake output sample-time gap the next block starts with the 2.5 ms raised-cosine fade-in
  (within 1e-6); `output_gap_fades` counts 1; during priming or after the stop fade it is a no-op and not counted.
- [x] Zero allocations in `Route::push`/`Route::pull` with 8 roles, detector, crossfade, fold and seam handling
  (`AllocationScope`).
- [x] C API: fields and setters exactly as in the plan's contract, existing fields unchanged (append-only);
  validation errors and order as specified (extra role out of range -> `SF_ERR_CHANNEL_OUT_OF_RANGE`, duplicate
  wired channel, bad mode, hold outside 5..60 or NaN/inf -> `SF_ERR_INVALID_ARGUMENT`); engine tests with the
  fake backend read 8 roles from interleaved and non-interleaved input streams and write passthrough to the
  mapped outputs; an input cycle without data followed by data is smoothed as a seam.
- [x] Kit: input map per input UID with shortcut and per-role pickers, problems block start with a localized
  hint, legacy pair migrated once; default extras only on 6- or 8-channel input devices; mode and hold persisted
  per input UID and applied at start and live; `RouteConfig.cValue` carries every new field (round trip and
  defaults equal `sf_route_config_default`); status text for every (format, active mode, mode setting)
  combination in en and de; bass-management note "upmix only" while passthrough is active; soak CSV has the new
  columns; all new strings in both `Localizable.strings` (localization test green).
- [x] Reference environment, manual with the user: a 5.1 test file through the virtual device -> menu shows
  `5.1` and passthrough, each test channel arrives on its speaker; stereo music -> `Stereo`, upmix after the
  hold; switching sources and modes back and forth without audible clicks; override persisted after an app
  restart.
- [x] `VERIFY_LEVEL=quick node .claude/verify.js` green on the final plan tree; long core suite run once green.
- [x] All five M2 roadmap tasks ticked; area `CLAUDE.md` files and `docs/README.md` updated.

## Post-merge checks

- Full `node .claude/verify.js` on `main` once the session's work there is done (no CI).
- Carried over from M1 (user, when convenient): 10 minutes of playback without audible clicks, German strings
  with `.build` renamed, a soak run >= 30 minutes; drift ppm and counters recorded in
  `Sources/SixfoldEngine/CLAUDE.md`.

## Open questions

None. Settled with the user on 2026-12-10: input map like the output map (shortcut + per role), -80 dBFS with an
adjustable hold of 5-60 s (default 10 s), no bass management in passthrough, 7.1 folded at -3 dB.
