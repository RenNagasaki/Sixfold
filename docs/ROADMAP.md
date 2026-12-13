# Roadmap - Sixfold

Architecture and decisions: [CLAUDE.md](../CLAUDE.md). Finished tasks are ticked here; the project
portal derives progress and status from the checkboxes.

## M0: Repository setup

- [x] License (AGPL-3.0), .gitignore, project profile and roadmap
- [x] CLAUDE.md skeleton with the architecture decisions

## M1: Core engine and first route end to end

- [x] Build structure: SwiftPM package, standalone CMake build of the C++ core, verify.js
- [x] C++ core: lock-free SPSC ring buffer and adaptive drift resampler
- [x] C++ core: time-domain upmix (stereo to 5.1) with intensity and LR4 bass management
- [x] HAL device layer: device list, per-device IOProcs, one route from input to output device
- [x] Per-channel test tones, level meters, underrun/drift/resampler-ratio counters, soak log
- [x] Minimal menu bar UI: pick route devices, start/stop, test tones, meters, counters

## M2: Multichannel passthrough and click-free transitions

- [x] Detect real multichannel input (signal on C/LFE/rears) and pass it through bit-exact
- [x] Manual override per route (auto / upmix / passthrough)
- [x] Menu shows the detected input format at all times (stereo, 5.1, 7.1, ...) and the active mode
- [x] Keep devices running continuously, fade on every transition
- [x] Crossfade over device sample-time discontinuities (counted since M1)

## M3: Multiple routes

- [x] Several routes at once, summing into one output device
- [x] Device hot-plug and sample-rate changes without restarting the app
- [x] Same device as input and output

## M3.5: Per-app sources

- [x] Pick a running app (one per route) as route input via CoreAudio process taps and a private aggregate device
- [x] Per route: mute the app's original output or let it play on
- [x] Permission flow for "System Audio Recording" (NSAudioCaptureUsageDescription), en + de
- [x] App sources survive the app quitting and relaunching, like devices since M3

## M4: Calibration, profiles and app life cycle

- [ ] Per-channel level and delay
- [ ] Test-signal wizard for speaker setup
- [ ] Profiles (routes + settings), switch from the menu bar
- [ ] Autostart at login
- [ ] Restore the enabled routes on app launch (user toggle persisted; a route whose device is missing waits for it)
- [ ] Format detection robust against short sounds (minimum level above -80 dBFS, sustained activity before switching), so notification sounds no longer toggle a stereo route into passthrough

## M5: Music mode

- [ ] STFT primary-ambient upmix (~50-100 ms latency), switchable per route

## M6: Distribution

- [ ] Signed and notarized app bundle, release process
- [ ] Universal binary (Intel)

## Backlog

- Device routes after a coreaudiod restart: verify and test that the engine recovers
- App routes after a coreaudiod restart: confirm on hardware that playback recovers without relaunch (restart detection verified, playback not)
- Own virtual audio driver (replaces Loopback as input)
- Loudness-compensated centre extraction with a true-peak limiter (centre currently peak-safe, about 3-6 dB quieter)
