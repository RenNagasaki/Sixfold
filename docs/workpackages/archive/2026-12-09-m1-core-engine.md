# M1: core engine and first route end to end

Implementation plan: [2026-12-09-m1-core-engine](../plans/2026-12-09-m1-core-engine.md)

## Goal

One route plays end to end on real hardware: a stereo signal from an input audio device (in the reference
environment a 6-channel virtual device at 48 kHz) is upmixed to 5.1 in real time and played on an output device
(a USB interface with at least 6 outputs). Clock drift between the two devices is absorbed by an adaptive
resampler, and everything needed to verify this without a hardware loopback cable is in place: per-channel
test tones, level meters, counters (underruns, overruns, excess discards, overloads, fill level, resampler
ratio, drift ppm, device sample-time discontinuities) and a soak log. The DSP core is a standalone C++ library with unit tests; a minimal SwiftUI
menu bar app drives it. This covers all six M1 tasks of `docs/ROADMAP.md`.

## Starting point

- Bootstrap commit on `main`: LICENSE.md (AGPL-3.0), .gitignore, docs/project.yml, docs/ROADMAP.md, CLAUDE.md
  skeleton with the architecture decisions. No code.
- `.claude/verify.js` is the unfinished starter (fails with "not configured yet").
- Toolchain: Xcode 27.2, Swift 6.4, Apple clang, CMake 4.5 (Homebrew). No ninja (CMake uses Unix Makefiles).
- Decisions in CLAUDE.md apply (architecture A, C++ core without allocation/locks on the audio thread,
  Swift never on the audio thread, SwiftPM + standalone CMake core build, vendored doctest).

## Scope

- Build structure: `Package.swift` (SwiftPM: C++ core, C++ engine with a C API, Swift kit, Swift app),
  top-level `CMakeLists.txt` building core, engine, C++ tests and the offline render tool standalone,
  vendored doctest (`ThirdParty/doctest/`, MIT, license file kept), `Support/Info.plist`,
  `tools/make-app.sh` (ad-hoc signed `.app` bundle), finished `.claude/verify.js`.
- C++ core (`Sources/SixfoldCore`, no CoreAudio dependency):
  - lock-free SPSC multichannel ring buffer,
  - polyphase windowed-sinc resampler with continuously variable ratio,
  - drift controller (PI on smoothed fill level) giving ratio, drift ppm and fill level,
  - LR4 crossover (Linkwitz-Riley 4th order, cascaded Butterworth biquads),
  - time-domain upmix stereo -> 5.1 (correlation-limited centre, decorrelated and delayed difference
    surrounds, intensity 0..1, bass management with small/large mains and LFE),
  - per-channel test tone generator, peak/RMS meters, parameter smoothing, fades on start/stop/underrun recovery,
  - `Route`: input side (push) and output side (pull) joined by ring buffer + resampler + upmix.
- C++ engine (`Sources/SixfoldEngine`, CoreAudio HAL): per-device IOProcs, AudioBufferList channel mapping
  for any stream layout, device liveness/format change listeners (route stops cleanly and reports why),
  processor overload counter, sample-time discontinuity counters per side (added after the first hardware
  test to attribute single clicks), C API `sixfold_engine.h` for Swift.
- Offline tool `sixfold-render` (CMake only): renders a stereo WAV through the upmix into a 6-channel WAV.
- Swift kit (`Sources/SixfoldKit`): device catalog (CoreAudio enumeration + change events), engine wrapper
  behind a protocol, menu bar view model, soak logger (CSV), microphone permission handling, localization en + de.
- Swift app (`Sources/SixfoldApp`): `MenuBarExtra` with route device pickers, input channel pair,
  output channel map (device channel per L R C LFE Ls Rs, added after the first hardware test: the reference
  interface uses outputs 3-8), start/stop, intensity, bass management (small speakers, crossover), test tones per channel, meters,
  counters, internal latency, soak log toggle. Last route selection persists.

## Out of scope

- STFT upmix / music mode (M5), virtual audio driver (backlog), signing and notarization (M6).
- Multichannel detection and passthrough, continuous device running, transition fades beyond
  start/stop/underrun (M2).
- More than one route, summing routes into one output, the same device as input and output, automatic restart
  after hot-plug, rate change or sleep/wake (M3). M1 stops the route cleanly and reports the reason; a stalled
  input (for example after sleep) shows as underrun + priming.
- Intel Macs: M1 builds and is tested for arm64 only; universal binaries come with M6.
- Per-channel level/delay, test-signal wizard, profiles, autostart (M4).
- CI pipeline.

## Definitions used below

- **Click metric:** max |y[n] - y_ref[n]| over the event, where y_ref is the ideal output (the unprocessed
  signal multiplied by the ideal fade/gain curve). A transition is click-free when the metric is <= -60 dBFS (0.001).
- **dBFS RMS:** plain RMS relative to 1.0 (a full-scale sine is -3.01 dBFS RMS; -20 dBFS RMS = RMS 0.1).
- **Overrun:** an input write dropped because the ring is full. **Excess discard:** frames dropped on purpose
  because the fill exceeded the allowed maximum. Separate counters.
- **Internal latency:** (smoothed fill + resampler latency) / input rate, in ms.
- **Drift sign:** input clock faster than nominal by d ppm -> reported drift = +d.

## Acceptance criteria

- [x] `node .claude/verify.js` is green and runs: CMake configure + build + ctest (core and engine tests),
      `swift build --build-tests` + `swift test`, app bundle via `tools/make-app.sh` + `codesign --verify --strict`.
      The starter marker is gone; parallelism is capped at 80 % of the cores (or `SIXFOLD_JOBS`).
- [x] Ring buffer: wraparound, full/empty, overrun and underrun counts are correct; a two-thread test moving
      10^7 frames (long suite; 10^6 in quick) in random block sizes delivers every frame in order.
- [x] Resampler: at ratio 1.0 a 1 kHz sine passes with SNR >= 90 dB after latency alignment; 44.1 -> 48 kHz
      keeps a 1 kHz sine at 1 kHz (+-0.1 Hz) with THD+N <= -80 dB; output blocks of 1, 7, 64 and 333 frames at a
      constant ratio give bit-identical output to a single call; a ratio step of 500 ppm never produces a
      sample-to-sample step above the signal's own maximum step + 1 %; `maxOutputFrames` is the exact inverse of
      `inputFramesRequired`.
- [x] Drift control (two simulated clocks, timestamp-corrected fill): for drifts of -300, 0, +300 ppm, both with
      jittered block sizes 64..1024 and with fixed sizes in/out 512/512, 256/480 and 1024/64, the fill settles within
      10 s of simulated time to target +-25 % of the nominal output buffer (512 frames for the jittered case); then
      1 h of simulated time (long suite; 60 s in quick) has zero underruns and overruns; the drift estimate averaged
      over the last 60 s is within +-2 ppm of the simulated value and never deviates by more than 5 ppm after settling.
      Exception: the fixed 512/512 case with up to 1 ms callback-time jitter per side applies the 5 ppm bound from
      30 s on (fill noise of 0.41 ms bounds any estimator to about 4.6 ppm sigma at 10 s).
- [x] LR4: LP and HP are each -6.02 dB (+-0.1) at fc, their sum is flat within +-0.05 dB from 20 Hz to 20 kHz,
      LP at 4 fc is <= -45 dB.
- [x] Upmix (intensity 1, after settling): L=R pink noise -> C RMS equals the input RMS +-0.5 dB, L'/R' and Ls/Rs
      <= -40 dB re input; L=-R -> C <= -40 dB, Ls/Rs carry it; L only -> R' and C <= -30 dB re L; intensity 0
      (also 100 ms after a change from 1 to 0) -> L'/R' bit-exact equal to the input when bass management is off,
      C/Ls/Rs/LFE exactly 0; digital silence in -> all outputs exactly 0, no NaN; no output channel peak exceeds the
      input peak by more than 1 dB, for full-scale (uniform in [-1, 1]) uncorrelated noise and for full-scale L=R noise. Bass management
      with small mains: mains at 30 Hz attenuated >= 20 dB (fc 80 Hz); L only at 30 Hz -> LFE level = L level +
      lfeGainDb +-1 dB; L=R at 30 Hz -> +6.02 dB +-1 dB on LFE.
- [x] Realtime safety: a test that counts global operator new/delete during `Route` push/pull, upmix and
      resampler processing sees zero calls; no locks or syscalls appear in these paths (code review in audit).
- [x] Route end to end offline: at drift 0 an impulse on L arrives on L' (intensity 0) after exactly the reported
      internal latency +-1 frame; at +-300 ppm the measured delay of an impulse train stays within
      +-(0.25 * output buffer + 1) frames of the reported internal latency; start fade-in, stop fade-out and
      underrun recovery are click-free by the click metric.
- [x] Engine (fake device backend, no hardware): AudioBufferList mapping covers interleaved, non-interleaved and
      multi-stream layouts; `sf_engine_start` returns SF_ERR_DEVICE_NOT_FOUND for an unknown device,
      SF_ERR_CHANNEL_OUT_OF_RANGE for a channel index beyond the device, SF_ERR_FORMAT_UNSUPPORTED for an int16
      stream, SF_ERR_INVALID_ARGUMENT for the same device as input and output; the state machine of the C API
      semantics table holds (including start after a STOPPED_* state); a device-lost event during
      `sf_engine_destroy` does not touch freed state (engine and core libraries built with AddressSanitizer for
      the engine tests), one during `sf_engine_stop` does not deadlock, and a stale stop event does not stop a new route.
- [x] Swift kit tests (fake engine, fake catalog, fake permission): start/stop state transitions, error ->
      localized message, route selection persistence (by device UID), device list update when the catalog
      changes, undetermined permission -> request -> granted starts / denied shows the localized hint without an
      engine call, a STOPPED_* state shows the localized reason, the soak logger writes the documented CSV header
      and one line per 10 s soak interval with `.` decimals and UTC timestamps (also under a German locale), every
      `L10nKey` case exists in en and de, no `.strings` key without a case, both `InfoPlist.strings` have the same keys.
- [x] Output channel map: each of L R C LFE Ls Rs can be assigned any output channel of the device in the menu,
      duplicates block start with a localized hint, the map persists per output device UID and is sent as
      `output_map`; kit tests cover default 1-6, an offset map 3-8, persistence and duplicate handling.
- [x] Discontinuity diagnostics (added after a single unexplained click in the first hardware test): the engine
      counts input and output sample-time gaps (device sample time vs frames processed, |gap| > 0.5 frame), keeps the
      size and time of the last gap per side, shows both counters in the menu and logs them in the soak CSV (new
      columns plus an extra line whenever a counter increased); engine tests with the fake backend cover no gap,
      a forward gap of 512 frames, a backward gap and an invalid sample time; kit tests cover the new columns.
- [x] Manual check, part confirmed by the user in the reference environment before the merge: the route virtual
      device -> USB interface plays stereo music upmixed on all 5.1 speakers; the test tone of each of the 6
      channels comes out of the matching speaker (outputs 3-8 via the output map); meters move; counters and
      internal latency are shown; measured drift +0.2 ppm, all counters 0. The rest moved to the post-merge checks
      (user decision 2026-12-10: M2 passthrough is more urgent for the user's real 5.1 content than
      waiting for the remaining checks; none of them blocks the merge technically).
- [x] All six M1 tasks ticked in `docs/ROADMAP.md`; CLAUDE.md describes structure, C API, threading rules,
      verify, DSP constants (resampler taps/phases, controller constants) and the measured clock behaviour.

## Post-merge checks

- Moved from the acceptance criteria (user decision 2026-12-10): 10 minutes of playback without audible clicks
  (a click is matched against the discontinuity counters in the soak log); the assembled app resolves German
  strings with `.build` renamed; soak run of at least 30 minutes with drift ppm and underrun/overrun/excess-discard
  counts recorded in CLAUDE.md.
- Overnight soak run (>= 8 h) on `main` with the merged build; underruns/overruns and drift ppm reported to
  the user and added to CLAUDE.md in a follow-up commit if they differ from the 30-minute run.
- One full `node .claude/verify.js` run on `main` (no CI yet).

## Open questions

- Answered: channel order L R C LFE Ls Rs (SMPTE/WAVE order) confirmed by the test-tone check; the reference
  interface carries it on outputs 3-8, set through the output channel map.
- Bundle identifier: `dev.sixfold.Sixfold` is a neutral placeholder; the final one is decided with signing in M6.
- Clock behaviour of the virtual input device (own clock or following a hardware device) is unknown and is measured
  by the drift counter and the soak run, not assumed.
