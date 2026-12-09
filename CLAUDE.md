# Sixfold

Open-source macOS menu bar app that upmixes stereo to 5.1 in real time. License AGPL-3.0, macOS 14.2+.
Roadmap: `docs/ROADMAP.md`. Active plans: `docs/plans/`.

## Status
- M0 done (repository setup). No code yet; M1 (core engine + first route) is planned next.

## Architecture decisions
- **Routes:** each route = 1 input device (2-8 ch) -> 1 output device (2-8 ch); several routes may sum
  into one output. Inputs are audio devices (Loopback, BlackHole, ...), not per-app capture.
- **Engine (architecture A):** per-device HAL IOProcs, per-route lock-free ring buffer + adaptive
  resampler whose drift control keeps the fill level centred. Rejected: aggregate devices (Apple drift
  correction, shared sub-device issues), AU plugin in a paid host, own virtual driver now (later option).
- **Stack:** DSP core = standalone C++ library (no allocation, locks or syscalls on the audio thread),
  SwiftUI menu bar app on top. Swift never runs on the audio thread.
- **Build:** SwiftPM for app and core; the C++ core also builds standalone with CMake (reuse for AU/driver).
  C++ unit tests use vendored doctest.
- **Upmix:** two latency modes. Video (< ~20 ms, time-domain matrix: correlation-limited centre,
  decorrelated difference surrounds, LR4 bass management) first; music mode (STFT primary-ambient
  extraction, ~50-100 ms) later.
- Real multichannel input (signal on C/LFE/rears) is detected and passed through bit-exact, with manual override.
- Sample rate follows the device. Devices stay running continuously; every transition fades (users hear
  clicks when a source starts with other routing tools).
- **Verification without a hardware loopback cable:** per-channel test signals, meters, internal counters
  (underruns, resampler ratio, drift ppm), overnight soak log, offline DSP tests on files.
  Clock behaviour of virtual devices is measured with the drift counter, never assumed.

## Pitfalls
- All user-facing strings localizable (en + de).
