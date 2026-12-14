# SixfoldEngine C API (`sixfold_engine.h`)

Area file: [../CLAUDE.md](../CLAUDE.md). Root: [CLAUDE.md](../../../CLAUDE.md).

## Contract
- Every `sf_engine_*` call may come from any one non-audio thread at a time (the Kit calls from the main actor
  through `CoreRouteEngine`). Errors are `SF_*` codes; the header comments are the contract for each call.
  Append-only: `SfRouteConfig`/`SfStats`/`SfMeters` fields are only ever appended (Swift imports the plain C
  structs, no C++ interop). Engine side: `c_api.cpp` -> `Engine` (`engine.cpp`) -> `validation.cpp`.
- Calls: `sf_engine_create` (no routes), `sf_engine_add_route(config, input_uid, output_uid, &id)`,
  `sf_engine_remove_route(id)`, per route `set_route_intensity`/`set_route_mode`/`set_route_detect_hold`/
  `set_route_input_map` (M3.5), per output
  UID `set_output_bass_management`/`set_output_test_tone` (-1 off, 0..5)/`set_output_calibration` (M4), reads `get_route_stats`,
  `get_route_meters`, `get_output_stats`, `get_output_meters`, `sf_engine_destroy`. A route is keyed by (input UID,
  output UID); `SfRouteId` (0 = no route) is the handle of one add, new on every add.
- `sf_engine_destroy` removes every route, fading all buses out at once (one wait), cancels the timers, removes the
  listeners and drains both queues.
- Errors appended in M3: `SF_ERR_TOO_MANY_ROUTES` (ninth route on one output, `SF_MAX_ROUTES_PER_OUTPUT` = 8),
  `SF_ERR_ROUTE_NOT_FOUND` (unknown id, or no route uses the output UID), `SF_ERR_DUPLICATE_ROUTE`,
  `SF_ERR_OUTPUT_MAP_CONFLICT` (output map differs from the routes already on that output).
  `SF_ERR_ALREADY_RUNNING`, `SF_ERR_NOT_RUNNING` and `SF_ERR_NOT_IMPLEMENTED` are unused. An allocation failure on
  the control queue returns `SF_ERR_DEVICE_START_FAILED`.

## Route states
- A route exists from add to remove: `PRIMING` -> `RUNNING`, or `WAITING_DEVICE` (input or output device absent, not
  alive, or failed to start) / `WAITING_FORMAT` (devices present, but a mapped channel beyond the device, a used
  stream not float32, or a rate ratio outside 0.25..4). Both are retried automatically (restart policy in
  [../CLAUDE.md](../CLAUDE.md)); `add_route` still returns `SF_OK` for a waiting route.
- `IDLE` is unused. `STOPPED_DEVICE_LOST` / `STOPPED_FORMAT_CHANGED` are never states, only interruption reasons in
  `SfStats.last_interruption`.

## Config, setters and validation
- `SfRouteConfig`: `input_device`/`output_device` are ignored (routes resolve by UID). Input roles L/R
  (`input_left/right`, equal allowed) plus `input_extra[6]` (C LFE Ls Rs Lb Rb, `SF_CHANNEL_NONE` = unwired),
  `output_map[6]` (device channel per L R C LFE Ls Rs, distinct), intensity 0..1, `small_mask`, crossover 40..200
  Hz, LFE gain -20..+10 dB, safety 0..20 ms, `mode` (auto/upmix/passthrough), `detect_hold_sec` 5..60, appended in M4
  `output_trim_db[6]` -12..+12 and `output_delay_ms[6]` 0..30 (default 0). Input and output may be the same device.
  The first route on an output sets the bus bass management and speaker calibration from its config; later routes'
  fields are ignored (use `set_output_bass_management` / `set_output_calibration`).
- `set_output_calibration(uid, trim_db[6], delay_ms[6])`: NULL UID or array, a value out of range or not finite ->
  `SF_ERR_INVALID_ARGUMENT` (first, also for an unknown UID); no bus for the UID (also empty) ->
  `SF_ERR_ROUTE_NOT_FOUND`. Stored on the bus and applied live (trim smoothed, delay crossfaded 20 ms); a bus waiting
  for its device applies it at its start.
- `add_route` order, first failure wins: NULL id pointer, NULL or empty UID -> `SF_ERR_INVALID_ARGUMENT`;
  `validateRouteConfig`: parameters (intensity, bass management, calibration, safety, mode, hold; NaN/inf rejected) -> output map
  duplicates -> extras duplicates (equal to L, R or another extra), all `SF_ERR_INVALID_ARGUMENT`; then on the
  control queue duplicate key -> ninth route on the output -> output map conflict.
- Every start and restart attempt checks the devices, UIDs resolved again: output present and alive -> output map
  range -> output float32 -> then per route: input present and alive -> L/R and extras range -> float32 for every
  wired input role -> rate ratio (0.25..4 including the 2000 ppm drift margin, so 192k <-> 48k is rejected). Absent:
  `WAITING_DEVICE` + `SF_ERR_DEVICE_NOT_FOUND`; range, format or ratio: `WAITING_FORMAT` +
  `SF_ERR_CHANNEL_OUT_OF_RANGE` / `SF_ERR_FORMAT_UNSUPPORTED`; listener or IOProc failure: `WAITING_DEVICE` +
  `SF_ERR_DEVICE_START_FAILED`. A route on a bus that does not run takes the bus's state and error. `validateRoute`
  combines the same checks in this order for the validation tests.
- Setters validate the range first (`SF_ERR_INVALID_ARGUMENT`), then the id or UID (`SF_ERR_ROUTE_NOT_FOUND`). They
  apply live (smoothed; mode with the route's 100 ms crossfade; hold applies to the frames already counted) and are
  stored, so every restart re-applies them; in `WAITING_*` they take effect at the restart. No setter and no format
  or fold change ever stops or starts a device, except `set_route_input_map` on a priming or running route.
- `set_route_input_map(id, left, right, extra[6])` (M3.5, for app routes whose tap changes): extra NULL = all
  `SF_CHANNEL_NONE`. Order: extras equal to L, R or each other -> `SF_ERR_INVALID_ARGUMENT` (`validateInputRoles`,
  shared with `validateRouteConfig`), then unknown id -> `SF_ERR_ROUTE_NOT_FOUND`; roles equal to the stored ones ->
  `SF_OK`, no effect. The roles go into the route's config (wired mask recomputed), so every later start uses them.
  `WAITING_*`: only stored. `PRIMING`/`RUNNING`: rebuild = fade out and unlink like an interruption (silence wait up
  to 100 ms, input IOProc destroyed), then one start attempt at once with all start checks (role beyond the device
  -> `WAITING_FORMAT`, device absent -> `WAITING_DEVICE`, both retried). The rebuild changes neither `restarts` nor
  `last_interruption`, also when the route waits and starts later.
- Test tone: per output, sounds whenever the bus IOProc runs (also while its routes prime or wait), survives route
  add/remove and bus restarts, reset to off when the bus ends (last route removed; a sounding tone fades out).

## Stats and meters
- `get_*` do not wait for the control queue: they read under the registry lock; fields may come from different
  moments. Meters start a new window and have one reader each. NULL UID -> `SF_ERR_INVALID_ARGUMENT`.
- `SfStats` per route: fill/target, ratio, drift ppm, underruns, overruns, excess discards, HAL overloads (input =
  the route's input device, output = its bus), rate scalars, internal latency, callback counts, sample-time
  discontinuities per side (gap > 0.5 frame between expected and actual device sample time; last gap size in frames
  and time since the first cycle), detected input format and active mode, mode switches, input seam fades, skipped
  seams, output gap fades. `output_*` fields mirror the route's bus. In `WAITING_*` the rates, format and mode of
  the last run stay (`SF_FORMAT_NONE` before the first run); counters are cumulative over the route id. Appended in
  M3: `restarts` (successful starts after an interruption), `last_interruption` (`SF_ROUTE_STOPPED_DEVICE_LOST` /
  `SF_ROUTE_STOPPED_FORMAT_CHANGED`, 0 = none), `last_error` (`SF_ERR_*` of the last failed start attempt, `SF_OK`
  after a successful one). Appended in M3.5: `input_signal_cycles` (input cycles in which any sample of a wired
  role is not exactly 0.0f; the Kit's audio capture heuristic).
- `SfMeters` per route: input L/R plus `input_extra_*` (roles 2..7, 0 when unwired), output = the route's pre-sum
  output. `SfOutputStats` per output: routes, running, rate, buffer frames, limiter `lookahead_ms`,
  `limiter_engagements`, `limiter_max_reduction_db` (both since the bus IOProc last started), output callbacks,
  overloads, discontinuities. `SfOutputMeters`: post-limiter peak and RMS per output channel.
