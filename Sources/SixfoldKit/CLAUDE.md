# SixfoldKit and SixfoldApp (Swift)

Root: [CLAUDE.md](../../CLAUDE.md).

## Settings and UI
- Settings in `UserDefaults`, keyed by device UID (not AudioObjectID): route devices, input pair,
  intensity, bass management; output map per output UID. Safety is not persisted (C default 2 ms).
- Output map UI: "starting at channel n" shortcut for contiguous wiring plus per-role pickers; map problems
  (duplicates, channel beyond the device) block start with a localized hint. Output order is L R C LFE Ls Rs
  (confirmed by test tones; the reference interface carries it on outputs 3-8).

## Engine wrapper and app life cycle
- `RouteEngine` protocol + `CoreRouteEngine` (`@MainActor` class around the C API); stats polled every 1 s,
  meters every 50 ms. `ProcessActivityGuard` (`Scheduling.swift`) keeps App Nap away while a route runs.
