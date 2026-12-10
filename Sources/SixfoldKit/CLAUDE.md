# SixfoldKit and SixfoldApp (Swift)

Root: [CLAUDE.md](../../CLAUDE.md).

## Settings and UI
- Settings in `UserDefaults`, keyed by device UID (not AudioObjectID): route devices, intensity, bass
  management; output map per output UID (`route.outputMaps`); input map, mode and detect hold per input UID
  (`route.inputMaps` with -1 = unwired, `route.modes`, `route.detectHolds` clamped 5..60, defaults auto/10 s).
  Safety is not persisted (C default 2 ms).
- Input map (`InputChannelMap`, roles L R C LFE Ls Rs Lb Rb, L/R required): only edited maps are stored; any
  other UID gets `defaultMap(inputChannels:)` on demand (L/R on 1/2, mono on a 1-channel device, extras
  contiguous only on exactly 6 or 8 channels so open preamp inputs never look like 5.1). Problems: range
  before duplicates, L == R allowed, an extra equal to L/R/another extra is a duplicate; a stored map that no
  longer fits blocks start (no rewrite). `contiguousStart(inputChannels:)` needs the device count because the
  contiguous wiring depends on it.
- Legacy migration (M1 global `route.inputLeft/inputRight`): runs once in `UserDefaultsRouteSettingsStore.init`,
  writes at once and removes both keys. 0/1 stores nothing (default applies); any other pair is stored for the
  stored `route.inputDeviceUID` as L/R only; without a stored input UID it is dropped.
- Mode picker and hold stepper are live while running (`sf_engine_set_mode`/`set_detect_hold`) and passed in
  the start config. Status line: running -> `status.running` (format, active mode, auto/manual, positional
  args), else "Not running"; `stats` is reset at start so an old format never shows. The bass-management note
  shows while the active mode is passthrough. Input meter rows only for wired roles.
- Soak CSV appends `input_format,active_mode,mode_switches,input_seam_fades,input_seams_skipped,output_gap_fades`
  and writes an immediate row when a discontinuity, mode-switch, seam-fade, seam-skip or gap-fade counter grows.
- Output map UI: "starting at channel n" shortcut for contiguous wiring plus per-role pickers; map problems
  (duplicates, channel beyond the device) block start with a localized hint. Output order is L R C LFE Ls Rs
  (confirmed by test tones; the reference interface carries it on outputs 3-8).

## Engine wrapper and app life cycle
- `RouteEngine` protocol + `CoreRouteEngine` (`@MainActor` class around the C API); stats polled every 1 s,
  meters every 50 ms. `ProcessActivityGuard` (`Scheduling.swift`) keeps App Nap away while a route runs.
