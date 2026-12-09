# Roadmap - Sixfold

Architecture and decisions: [CLAUDE.md](../CLAUDE.md). Finished tasks are ticked here; the project
portal derives progress and status from the checkboxes.

## M0: Repository setup

- [x] License (AGPL-3.0), .gitignore, project profile and roadmap
- [x] CLAUDE.md skeleton with the architecture decisions

## M1: Core engine and first route end to end

- [ ] Build structure: SwiftPM package, standalone CMake build of the C++ core, verify.js
- [ ] C++ core: lock-free SPSC ring buffer and adaptive drift resampler
- [ ] C++ core: time-domain upmix (stereo to 5.1) with intensity and LR4 bass management
- [ ] HAL device layer: device list, per-device IOProcs, one route from input to output device
- [ ] Per-channel test tones, level meters, underrun/drift/resampler-ratio counters, soak log
- [ ] Minimal menu bar UI: pick route devices, start/stop, test tones, meters, counters

## M2: Multichannel passthrough and click-free transitions

- [ ] Detect real multichannel input (signal on C/LFE/rears) and pass it through bit-exact
- [ ] Manual override per route (auto / upmix / passthrough)
- [ ] Keep devices running continuously, fade on every transition

## M3: Multiple routes

- [ ] Several routes at once, summing into one output device
- [ ] Device hot-plug and sample-rate changes without restarting the app

## M4: Calibration, profiles and app life cycle

- [ ] Per-channel level and delay
- [ ] Test-signal wizard for speaker setup
- [ ] Profiles (routes + settings), switch from the menu bar
- [ ] Autostart at login

## M5: Music mode

- [ ] STFT primary-ambient upmix (~50-100 ms latency), switchable per route

## M6: Distribution

- [ ] Signed and notarized app bundle, release process

## Backlog

- Own virtual audio driver (replaces Loopback as input)
