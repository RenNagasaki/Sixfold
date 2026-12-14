# SixfoldCore (C++ DSP core)

Root: [CLAUDE.md](../../CLAUDE.md).

## DSP (M1, video mode)
- Resampler: polyphase Kaiser windowed sinc, 32 zero crossings, beta 9.5, 512 phases, passband 0.9,
  32-bit fractional phase, latency 36 input frames, ratio 0.25..4. Pull API: `inputFramesRequired(n)`,
  `maxOutputFrames(available)`.
- Drift: `FillEstimator` gives a timestamp-corrected fill; `DriftController` is a PI loop (damping 1) on the fill
  error low-passed with 50 ms; bandwidth 1.5 rad/s, after a 4 s hold narrowing as 1.5 / (1 + t / 3 s) down
  to 0.05 rad/s; correction clamped to +-2000 ppm; frozen during priming and input stalls.
  Target fill = output block * ratio + input block + safety. Sign: input faster = positive ppm.
- Priming ends only when target + resampler warm-up frames are really in the ring; then a 10 ms fade-in.
  Input stall = no input for 1.5 input blocks + 2 ms: the controller freezes (no extrapolated fill).
- Excess discard: fill above target + 4 output blocks drops the surplus (counted separately from overruns).
- Upmix: correlation rho over 30 ms (energy floor 1e-12), `g = intensity * clamp(rho, 0, 1)`,
  `M = (L+R)/2`, `C = g*M`, `L' = L - g*M`, `R' = R - g*M` (peak-safe: centre content is about 3-6 dB quieter
  than the stereo original; loudness compensation is in the backlog). Surrounds from `S = (L-R)/2`:
  12 ms delay, 7 kHz low-pass, 3-stage Schroeder allpass chains (left 1.3/2.9/4.7 ms, right 1.9/3.7/5.3 ms,
  coefficient 0.5), `Ls = a*D1(S)`, `Rs = -a*D2(S)`, `a = 0.7071 * intensity`. Intensity 0 = plain L/R.
- Bass management: LR4 crossover per small channel (`small_mask`), LFE = LFE gain * sum of the low-passes.
- Test tone (`TestTone`): 1 kHz (LFE 50 Hz) sine at 0.1 RMS, 20 ms fades, replaces the program on all outputs.
  It runs in `OutputMix` (see below), not in `Route`.
- Parameter smoothing: `SmoothedValue` tau 5 ms. Fades: raised cosine.

## Multichannel (M2)
- Roles L R C LFE Ls Rs Lb Rb (index 0..7, `InputRole`); `Route::prepare(format, params, wiredMask)` (L/R always
  wired). Ring, resampler and input meter carry only the wired roles (2..8 planar slots in role order).
  `readMeters` returns the input snapshot indexed by role (channels = highest wired role + 1, unwired 0).
- `InputFormatDetector` (input thread, raw input before the ring): window = max(pushed chunk, 10 ms), a role is
  active at sample peak >= 1e-3 (-60 dBFS; the same threshold gives None vs Stereo, so quieter sources show "no
  signal" while the meters move); 5.1 group C LFE Ls Rs, 7.1 group Lb Rb.
  Attack (M4, against notification sounds): per group a fixed ring (256 entries, no allocation) of the windows with any
  wired role active, trimmed to the last >= 2 s; detected when that span is >= 2 s and the group-active frames are >
  75 % of it. Gaps inside the span are tolerated. Effective: 72704 frames (about 1.5 s) after an onset during stereo,
  96256 frames (2 s) when a stream starts with 5.1 (512-frame chunks); a burst shorter than 1.5 s minus two windows
  never switches unless other group activity lies in the last 2 s of active input. Windows without any active role are
  skipped; a run of them summing to >= 2 s (whole windows) clears both attack histories. The history is also cleared
  on detection and release.
  Release after the hold (5..60 s, default 10 s, atomic, applies to frames already counted) of windows with the group
  inactive and a wired role outside it active; silent windows do not count. Every route start or restart begins with
  an empty detector: 5.1 content plays upmixed for 2 s, then crossfades (one counted mode switch). `InputFormat`
  values match `SfInputFormat`.
- `Passthrough`: L R C LFE copied (memcpy), Ls' = g*Ls + f*Lb, Rs' = g*Rs + f*Rb, (g, f) ramps (1, 0) <->
  (0.70710678, 0.70710678) over 50 ms raised cosine on detected 7.1. The stage is bit-exact (identity) while
  the fold is settled off; end to end the route is transparent within 1e-4 (measured about 1e-7 at drift 0),
  not bit-exact, because the drift resampler stays in the route.
- Rendering: upmix (on L/R) and passthrough run every block; output = a*upmix + (1-a)*passthrough, `a` a 100 ms
  complementary raised-cosine `Fade`; settled = the active branch is rendered straight into the output. Target =
  forced mode, or in auto passthrough while 5.1/7.1 is detected. A new target during a crossfade reverses over
  the frames already elapsed (Fade semantics). Priming (also after an underrun) snaps crossfade and fold, no
  switch counted. Mode is an atomic applied at output block start; `RouteStats::crossfadeStartFrame` is the
  output frame (counted from prepare) where the last crossfade started.
- Input seams (`SeamQueue`, 16 entries, wait-free, overflow drops the oldest): `push(..., seamBefore)` and an
  overrun short write (at the cut) enqueue the written-frame position. `SeamDip` on the output thread, applied to
  the input frames after the ring read and before the resampler: fall 2.5 ms ending at the seam (shortened to the
  frames still unprocessed when the seam is seen; 32/32 blocks with safety 0 give about 34 frames), rise 2.5 ms
  after it; seams closer than 5 ms share one dip (0 in between), each counted. Seams behind the read position
  (priming trim, warm-up, discards, priming after an underrun) count as skipped. The seams are fetched after the
  ring read, so a seam is always visible before the frames after it.
- Excess discard as a seam: fall over min(2.5 ms, block input) frames, discard min(surplus, available - input
  needed for the block at the max ratio), rise; it waits for the next block while a dip runs or a seam lies in
  the fall frames. Counted in `excessDiscards` and as one seam fade.
- Output gap: `pull(..., gapBefore)` fades the block in over 2.5 ms (separate multiplicative `Fade`); no-op while
  priming or after the stop fade.
- Measured (core tests): pull with 8 roles at 32-frame blocks about 6 us mean, 50 us max (block 667 us).

## Output bus (M3)
- `OutputMix` (`output_mix.hpp`) = the DSP of one output device shared by up to 8 routes
  (`SF_MAX_ROUTES_PER_OUTPUT`). `prepare(outputRate, maxBlock)` on the control thread before the object is linked
  (resets tone, limiter and counters; a restart builds a new object). Output thread per cycle: `begin(frames)`
  zeroes the accumulator, `add(out6, frames)` sums one route's 6-channel block at unity gain, `finish(out6,
  frames)` runs test tone (replaces the summed program), speaker calibration, limiter, post-limiter meter and
  copies out.
- Control side: `setTestTone` (also cancels a fade-out request), `requestToneFadeOut` + `isToneSilent` (true once
  a `finish` after the last tone change rendered no tone), `readMeter` (single reader, one window behind like
  `Route::readMeters`), atomics `limiterEngagements`, `limiterMaxReductionDb`, `lookaheadFrames`/`lookaheadMs`,
  `renderedFrames` (frames finished since prepare; the engine waits on it for the limiter tail).
- `PeakLimiter` (`peak_limiter.hpp`): linked (one gain for all channels, 6 on the bus, up to 8), y[n] = g[n] *
  x[n - L]. Ceiling `kCeiling` 0.98855 (-0.1 dBFS sample peak, not true peak), lookahead L = round(1.5 ms *
  rate) frames (72 at 48 kHz, 144 at 96 kHz), release time constant 100 ms. A sample above the ceiling enters the
  window L frames before it is output; the gain falls with the slope that reaches the required gain exactly then
  (no step larger than (1 - g_target) / L), holds while overs remain in the window, then releases exponentially
  and snaps to exactly 1.0 once 1 - g < 1e-6. While the gain is 1 the output is the bitwise delayed input.
  Engagement = gain leaving exactly 1; `maxReductionDb` since prepare/reset. Fixed buffers, no allocation.
- A +6 dBFS burst gives 6.12 dB reduction and snaps back to 1 about 1.31 s after the last over-ceiling sample;
  within 1 % of 1 after 500 ms. Below the ceiling and with calibration at 0 the bus is the bitwise delayed sum.
- Measured (core tests, one run): `OutputMix` plus 8 `Route::pull` at 32-frame blocks with the limiter engaged
  about 43 us mean, 170 us max (block 667 us).

## Speaker calibration (M4)
- `ChannelCalibration` (`channel_calibration.hpp`), one per `OutputMix`, between test tone and limiter (so the
  tone follows it): per channel trim -12..+12 dB (gain 10^(dB/20) through `SmoothedValue`) and delay 0..30 ms
  (lround(ms * rate / 1000) frames). Setters clamp and treat NaN/inf as 0; values sampled once per `process` at its
  first frame. `prepare` keeps the stored values and the first `process` after it applies them without ramp or
  crossfade (so a restarted bus starts calibrated). Delay line per channel `ceil(30 ms * rate) + maxBlock` frames,
  written every block, also on the identity path.
- Delay change: compared in frames with the target tap; equal -> nothing. Otherwise a 20 ms raised-cosine crossfade
  from the source tap to the new target tap; a change during a crossfade becomes the pending tap and starts the next
  crossfade at the exact frame the running one ends (latest wins; a pending value equal to the running target
  clears it). Settled gain 1 + target 0 + no crossfade = bitwise identity.
- `delayFrames(ch)` = target tap, `maxDelayFrames()` = max of target, crossfade source and pending tap (both as of
  the last `process`); `OutputMix::maxCalibrationDelayFrames()` feeds the engine's last-route tail wait.
- Known effect: the trim sits before the linked limiter, so a positive trim on one channel can make the limiter
  reduce all channels together.
