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
- Test tone: 1 kHz (LFE 50 Hz) sine at 0.1 RMS, 20 ms fades, replaces the program on all outputs.
- Parameter smoothing: `SmoothedValue` tau 5 ms. Fades: raised cosine.
