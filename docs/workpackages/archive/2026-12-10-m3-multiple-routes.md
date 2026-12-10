# M3: multiple routes, automatic restart, same device in and out

Implementation plan: [2026-12-10-m3-multiple-routes](../plans/2026-12-10-m3-multiple-routes.md)

## Goal

Run several routes at once, each from an input device to an output device, with all routes on one output
device summed into it through a transparent peak limiter. Routes survive device hot-plug and sample-rate or
format changes without user action and without restarting the app. The same device may be input and output of
a route. Route editing moves into a separate settings window; the menu keeps a compact route list.
This covers all three M3 roadmap tasks.

## Starting point

- M2 on `main` (cddb2e0): the engine owns exactly one route (`sf_engine_start`/`stop`), one input IOProc and one
  output IOProc. Device loss or a rate/format/channel change ends in `STOPPED_DEVICE_LOST` /
  `STOPPED_FORMAT_CHANGED`; the Kit then stops the route and shows a message. Same device for input and output
  is rejected (`SF_ERR_INVALID_ARGUMENT`).
- Settings (`UserDefaultsRouteSettingsStore`): one input UID and one output UID; input map, mode and hold per
  input UID; output map per output UID; intensity and bass management global.
- The test tone, bass management and output meters live inside `Route`.
- UI: one `MenuBarExtra` window (`MenuContentView`) that scrolls between a fixed header and footer.

## Definitions used below (binding)

- Route: an ordered pair (input device UID, output device UID) plus its settings. Route key = that pair. At most
  one route per key. The same input UID may appear in several routes (with different outputs); input UID ==
  output UID is allowed.
- Route settings (per route key): input map, mode, detect hold, intensity.
- Output settings (per output UID): output map, small-speaker mask, crossover, LFE gain. Test tone is per output
  UID and not persisted.
- Route key vs route id: the key is the persisted UID pair; the id is the engine handle of one enable session
  (`SfRouteId`, new on every enable). "Enabled" = the Kit/UI toggle; `RUNNING` is only the engine state.
- Bus: the per-output-device mix of every route on that device: sum of the routes' 6-channel outputs at unity
  gain, then test tone (replaces the program as today), then the limiter, then the output meter and the output
  channel map. At most 8 routes per output device. `OutputMix` = the core DSP class of the bus, `OutputBus` = the
  engine record (output IOProc, `OutputMix`, route slots, output settings).
- Test tone: per bus; sounds whenever the bus IOProc runs (also while its routes prime or wait); survives route
  add/remove and bus restarts; reset to off when the bus is destroyed (last route removed). Removing the last
  route fades a sounding tone out (20 ms) before the output IOProc stops.
- Limiter: linked (one gain for all 6 channels) lookahead peak limiter on the bus. Ceiling 0.98855 (-0.1 dBFS
  sample peak), lookahead 1.5 ms (rounded to frames at the output rate), release time constant 100 ms.
  Properties: (a) every output sample |y| <= ceiling; (b) while no input sample in the stream exceeds the
  ceiling, y[n] == x[n - L] bitwise (L = lookahead frames); (c) the gain reaches a reduction by ramping over at
  least L frames (no gain step larger than (1 - g_target) / L + 1e-6 per frame); (d) after the last over-ceiling
  sample the gain is back within 1 % of 1 after 500 ms. Engagement = a transition of the gain from exactly 1 to
  below 1. The release snaps the gain to exactly 1.0f once 1 - g < 1e-6, so (b) holds again after a release
  and every later burst counts as a new engagement.
- Route states (`SfRouteState`, appended): `IDLE`, `PRIMING`, `RUNNING`, `WAITING_DEVICE` (5: the input or
  output device is absent, not alive, or failed to start), `WAITING_FORMAT` (6: both devices present but the
  route cannot run with their current format: not float32, a mapped channel beyond the device, rate ratio
  outside 0.25..4). `STOPPED_DEVICE_LOST` / `STOPPED_FORMAT_CHANGED` are no longer produced; their values stay
  as interruption reasons.
- Interruption: a route leaves PRIMING/RUNNING because of a device event. Restart: a successful PRIMING entry
  after an interruption (a route that was waiting since `add_route` does not count; failed retries do not count).
  Restarts and the last interruption reason are counted per route.
- Restart policy (automatic, unlimited):
  - Format event (nominal rate, stream format, stream configuration) on a device: at once, every route using it
    stops rendering the old format: an input-side event stops that route's input IOProc and the route fades out
    from what is left in its ring (20 ms stop fade) and detaches from its bus; an output-side event stops the
    output IOProc at once (no fade possible: the device already switched) and the input IOProcs of all its
    routes. The routes show `WAITING_FORMAT` with last interruption = format changed. Once the device has been
    quiet for 200 ms (debounce per device UID), every affected route and bus is re-prepared with the new format
    and restarts with the normal priming fade-in; if the format does not fit, the route stays `WAITING_FORMAT`.
  - Lost device (alive false, or gone from the device list): its routes move to `WAITING_DEVICE` (same stop rules
    as above). When a device with the same UID is present and alive again (any AudioObjectID; the UID is resolved
    and compared again on every attempt), they restart.
  - Waiting routes are retried on every device-list or property event and every 2 s while any route waits.
  - Routes that use neither affected device keep running untouched.
  - Every re-prepare re-applies the last accepted settings: mode, hold, intensity per route; bass management per
    output on every route of the bus; the bus test tone.
  - A device that flaps (e.g. a headset switching profiles) restarts each time; no back-off (accepted; visible in
    `restarts` and the soak log).
- Click metric (from M1/M2): max |y[n] - y_ref[n]| over the event, y_ref = the unaffected signals with the ideal
  gain curves; click-free = <= 0.001.

## Scope

- Core: `PeakLimiter` stage; `OutputMix` (bus: sum, test tone, limiter, output meter); test tone moves from
  `Route` to `OutputMix`; `Route` keeps upmix, passthrough, bass management, fades, seam and gap handling.
  `tools/render` stays unchanged (it runs `Upmix` directly, no route, no limiter).
- Engine and C API: routes identified by a route id, added and removed while others run; one output IOProc per
  output device shared by its routes, one input IOProc per route; route ids resolved to devices by UID; device
  list listener; serial control queue for all control work incl. automatic restarts; restart policy as defined;
  same device in and out; per-route and per-output stats and meters; the M1/M2 single-route functions are
  removed (structs stay append-only).
- Kit and app: settings model with route list, route settings per route key, output settings per output UID,
  last known device names; one-time migration from the M2 keys; engine wrapper and a routes controller (enable,
  disable, add, remove, polling, soak log per route); menu with route rows (name, status, on/off toggle),
  "Settings..." and "Quit"; settings window with route and output editing, meters and counters; all strings
  en + de.

## Out of scope

- Calibration, profiles, autostart (M4): routes are not switched on at app launch; the route list and settings
  persist, the on/off state does not.
- Music mode (M5), signing and Intel (M6), loudness-compensated centre (backlog).
- Changing a route's devices or input map while it runs, or an output map while any route on that output runs
  (switch off first, as in M2).
- More than 8 routes per output device; 7.1 output devices.
- Inter-sample (true) peak limiting: the ceiling is a sample-peak ceiling.
- Restart back-off for flapping devices.
- A route whose input or output device changes to a format the route cannot run with stays in
  `WAITING_FORMAT` until the format is usable again; no automatic channel-map adaption.

## Acceptance criteria

- [x] Limiter (core tests): properties (a)-(d) of the definition hold for a sine burst at +6 dBFS, a full-scale
      square wave and an impulse; below the ceiling the output is bit-exact delayed by L; engagements and the
      maximum reduction are counted; zero allocations in `process`.
- [x] Bus (core tests): two routes summed at unity (output = sum of the single-route outputs delayed by L within
      1e-6 when below the ceiling); the test tone replaces the summed program on the selected output; output
      meter reads post-limiter.
- [x] Engine (FakeBackend, ASan): two routes on one output both reach RUNNING and the output equals their sum;
      adding and removing a route while another runs leaves the other route's output click-free (click metric)
      and never stops the shared output IOProc; removing the last route fades program, limiter tail and test
      tone out (last written samples < 0.001, last sample 0) and then stops and destroys the output IOProc.
- [x] Engine: settings survive every restart (mode, hold, intensity, bass management, test tone re-applied);
      route objects are never freed while a stats or meter read can touch them (concurrent reader under ASan);
      listener contexts do not accumulate over repeated restarts.
- [x] Engine: input device lost -> that route `WAITING_DEVICE`, the other route on the same output keeps running;
      the device returns with the same UID and a new AudioObjectID -> the route restarts by itself (PRIMING ->
      RUNNING), `restarts` = 1, last interruption = device lost. Output device lost -> all its routes wait and
      all restart when it returns.
- [x] Engine: a nominal-rate change on an input or output device stops the affected IOProcs at once (no output
      cycle in the old format after the event) and re-prepares exactly the affected routes after
      the 200 ms debounce (a burst of events within 200 ms gives one restart) and they run at the new rate; a
      change to an unusable format gives `WAITING_FORMAT`, recovering when the format is usable again; a start
      failure is retried on the 2 s timer.
- [x] Engine: input and output on the same device are accepted and run (two IOProcs on one device); validation
      no longer rejects it.
- [x] Engine: every control call and every automatic restart runs on the control queue (only the immediate
      IOProc stops of a device event run on the events queue, as in M2); no allocation, lock,
      log or OS call on the IOProc threads (existing allocation checks extended to the bus path).
- [x] C API: `sixfold_engine.h` documents every new call; `SfStats`/`SfMeters` only appended; the single-route
      functions are gone and nothing references them.
- [x] Kit: settings round-trip (route list order, per-key route settings, per-output settings, device names);
      duplicate route keys rejected; more than 8 routes per output rejected; migration from the M2 keys (one
      route from the stored pair, per-input-UID maps/modes/holds moved to (input UID, stored output UID),
      global intensity to every migrated route, global bass management to the stored output UID, old keys
      removed, migration runs once) is tested with concrete values.
- [x] Kit: routes controller tested with a fake engine: enable/disable per route, settings applied to the engine
      by route id or output UID, states incl. `WAITING_DEVICE`/`WAITING_FORMAT` shown, stats polled for every
      enabled route, soak CSV writes one row per enabled route with the route key columns.
- [x] Kit: a route whose input and output are the same device and whose input map and output map share
      device channels shows a feedback warning (en + de) in the menu row, the route page, the output page and
      the add-route sheet; it only warns, the route can still be enabled; separate channels or two devices
      show no warning (added after the manual check: Loopback to itself fed back).
- [x] Kit: the CoreAudio device catalog follows name, channel and nominal-rate changes of devices already in
      the list (listeners per device, added and removed with the list, a burst gives one reload); a device
      that grows to six output channels and is renamed shows up in the output options under its new name
      (added after the manual check: a new Loopback device stayed invisible until an app restart).
- [x] Kit: the route page summarizes its output's channel map (contiguous "3-8" or the list) and links to the
      output page, where output map, bass management and test tones are edited (added after the manual check).
- [x] App: menu lists every route with its status and toggle and opens the settings window; the window adds,
      removes and edits routes and outputs with the M2 editors (input map, output map, mode, hold, intensity,
      bass management, test tones, meters, counters); editing locks follow the out-of-scope rules; all new
      strings exist in en and de (localization tests green).
- [x] Manual check in the reference environment (user): two routes into one output play summed without clicks
      when one is switched on or off; unplugging and replugging the output interface resumes playback by
      itself (new AudioObjectID resolved by UID); changing the interface sample rate in Audio MIDI Setup
      resumes playback by itself; a route with the same device as input and output plays on separate channels and shows the feedback warning on shared ones; switching off the
      last route on an output with a test tone sounding gives no click; the settings window does not open at
      app launch (macOS 14.2+) and comes to the front from the menu; settings survive an app restart and the M2
      settings were migrated; a device created and configured in Loopback appears without an app restart.
- [x] `VERIFY_LEVEL=quick node .claude/verify.js` green on the final plan-branch tree; all three M3 roadmap
      tasks ticked; CLAUDE.md files and docs/README.md updated.

## Post-merge checks

- Full verify (`node .claude/verify.js`) green on `main` in the main checkout.
- M1 post-merge checks still open from earlier sessions (user, when convenient): 10 min playback without
  audible clicks, German strings with `.build` renamed, soak run >= 30 min; drift ppm and counters recorded in
  `Sources/SixfoldEngine/CLAUDE.md`.

## Open questions

None. Decided with the user on 2026-12-10: route = input/output pair keyed by both UIDs; unity sum plus bus
limiter; automatic unlimited restart; route editing in a separate settings window.
