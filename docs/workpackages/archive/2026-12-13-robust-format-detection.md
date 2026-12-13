# Format detection robust against short sounds

Implementation plan: [2026-12-13-robust-format-detection](../plans/2026-12-13-robust-format-detection.md)

## Goal

Short sounds on a multichannel role (system notification sounds, UI sounds) must no longer switch a stereo route
in auto mode into passthrough. Real 5.1/7.1 content, including content with pauses on the surround roles, must
still be detected: about 1.5 s after its onset when stereo was playing before, 2 s when the stream starts with it.

## Starting point

`InputFormatDetector` (`Sources/SixfoldCore/input_format_detector.*`, M2) closes a window per max(pushed chunk,
10 ms) of input frames. A role is active when a sample peak in the window is >= 1e-4 (-80 dBFS). A group (5.1 = C
LFE Ls Rs, 7.1 = Lb Rb) is detected after 20 ms of consecutive windows with a wired role of it active; any window
without the group resets the attack. Release: hold 5..60 s (per route, atomic) of windows in which the group is
inactive while a wired role outside it is active; windows of total silence do not count towards the release (the
attack is reset by any window without the group, silent or not). So any sound
longer than about 20 ms above -80 dBFS on C/LFE/rears toggles the route.

## Scope

Terms: an "active window" has at least one wired role with a sample peak >= -60 dBFS; an "inactive window" has
none (it is not necessarily digital silence). The "attack history" is the per-group ring of windows, its "span" the
sum of their frames.

- Activity threshold raised to -60 dBFS sample peak per window (`kActiveThreshold = 1e-3f`). It applies to every
  use of "active" in the detector: group attack, release (role outside the group active), and None -> Stereo.
- Attack replaced by a sliding span: per group a fixed-capacity attack history of the closed active windows
  (frames, group active). The group is detected once the span covers at least 2 s of input frames
  (`kAttackSpanSec = 2.0`) and the group-active frames are strictly more than 75 % of the span
  (`kAttackActiveFraction = 0.75`, compared exactly as `4 * activeFrames > 3 * spanFrames` in `uint64_t`). The
  oldest windows are dropped as long as the rest still covers 2 s. Gaps inside the span do not reset it.
- Inactive windows are not added. Shorter runs of them neither count nor reset (as before), but 2 s of consecutive
  inactive windows (`kSilenceClearSec = 2.0`) clear the attack history of both groups, so isolated notifications on
  an otherwise silent desktop never add up. Release and hold are unchanged (5.1 is kept through any silence).
- The history is also cleared on detection, on release and on `reset()`/`prepare()`. Capacity
  `kHistoryCapacity = 256` (covers every input rate >= 1 kHz); `prepare` asserts that the capacity covers the span
  plus one window. No allocation on the audio thread.
- Effective timing: the span slides, so with stereo playing before the onset the history already covers 2 s and
  5.1 is detected after strictly more than 1.5 s of group activity (72704 frames after onset at 512-frame chunks);
  when the stream starts with 5.1 it takes 2 s (96256 frames at 512-frame chunks).
- Inactive runs are measured in whole windows: a run clears only once its windows sum to >= 2 s (at 512-frame
  chunks 188 windows = 96256 frames).
- Boundary: a window counts as active when any sample in it is, so a burst covers up to two partial windows more
  than its length. A burst does not switch when it is shorter than 1.5 s minus two windows (1.47 s at 512-frame
  chunks) and no other group activity lies in the last 2 s of active input; tests use 1.4 s.
- Known consequences, documented, not changed: after every route start or restart (hot-plug, format change, app
  quit and return) 5.1 content plays upmixed for 2 s, then crossfades to passthrough with one counted mode switch
  (before, detection landed inside priming). Sources peaking below -60 dBFS show "no signal" as input format while
  the meters show level.
- Fixed constants, no C API, Kit, settings or UI change.
- Core and engine tests adapted to the new timing; new tests for notification-like bursts at detector and route level.
- Docs: `Sources/SixfoldCore/CLAUDE.md` detector paragraph, `docs/README.md` detection line, roadmap tick.

## Out of scope

- Per-route configurable threshold or attack (decided: fixed constants).
- Carrying the detected format across route restarts.
- Any change to release/hold semantics, passthrough, crossfade or the 7.1 fold.
- The other M4 tasks (calibration, wizard, profiles, autostart, restoring routes).
- The coreaudiod-restart backlog items.

## Acceptance criteria

All detector tests at 48 kHz; "512 chunks" = 512-frame chunks (one window per chunk), "32 chunks" = 32-frame chunks
(window = 15 chunks = 480 frames).

- [x] Constants in `input_format_detector.hpp`: `kActiveThreshold = 1e-3f`, `kAttackSpanSec = 2.0`,
      `kAttackActiveFraction = 0.75`, `kSilenceClearSec = 2.0`, `kHistoryCapacity = 256`; `kAttackSec` is gone.
- [x] Detector: L/R -20 dBFS continuous, C -20 dBFS burst of 1.4 s (512 chunks): Stereo after every chunk during
      the burst and for 10 s after it.
- [x] Detector: L/R continuous, C 1 s on / 2 s off for 60 s: Stereo throughout.
- [x] Detector, stream starts with 5.1: L/R and C from frame 0: Stereo at 95744, 5.1 at 96256 (512 chunks); Stereo
      at 95520, 5.1 at 96000 (32 chunks).
- [x] Detector, onset during stereo: L/R for 5 s, then C added: 5.1 exactly 72704 frames after the C onset, Stereo
      one chunk before (512 chunks, onset on a chunk boundary).
- [x] Detector: C pattern 400 ms on / 100 ms off (L/R continuous) is 5.1 at 96256; pattern 300 ms on / 200 ms off
      stays Stereo for 30 s.
- [x] Detector: C at -59 dBFS with L/R is 5.1 at 96256; C at -61 dBFS stays Stereo for 30 s; L/R only at -61 dBFS
      reports None after 5 s, at -59 dBFS Stereo after the first window.
- [x] Detector (512 chunks, segment lengths in chunks): inactive runs shorter than 2 s neither count nor reset:
      141 chunks C+L/R, 179 chunks of zeros, then C+L/R again -> Stereo at 187392, 5.1 at 187904.
- [x] Detector (512 chunks): 188 chunks of zeros (96256 frames >= 2 s) clear the history: 132 chunks C+L/R, 188
      chunks zeros, repeated for 60 s: Stereo throughout; the same with 179-chunk gaps detects 5.1.
- [x] Detector: a 40 Hz LFE-only sine at -50 dBFS (32 chunks) is 5.1 at 96000.
- [x] Detector: C active in only one 32-frame chunk of every 15-chunk window: 5.1 at 96000, Stereo at 95520
      (window accumulation).
- [x] Detector: after a release (5.1 -> Stereo) a 1.4 s C burst starting with the chunk right after the one that
      reported Stereo does not re-detect (checked after every chunk for the burst and 10 s after it).
- [x] Detector at 11025 Hz with 64-frame chunks (window = 2 chunks = 128 frames): 5.1 at 22144, Stereo at 22016.
- [x] Existing detector behaviour still covered and green: release after hold +- 1 window, hold change during a
      release, 120 s silence keeps 5.1, 7.1 detection (Lb test moved from -60 to -50 dBFS) and 7.1 -> 5.1 fall,
      unwired roles and null pointers ignored, hold clamp.
- [x] Detector allocation test (32 chunks): L/R from 0, C LFE Ls Rs Lb Rb from 0.5 s, 4 s in total, then 2.1 s of
      zeros, all inside the allocation scope (history fill, pop, detection, clear, silence clear): zero
      allocations, 7.1 reached.
- [x] Route: auto mode, L/R continuous, C burst 1.4 s: mode switch counter 0, active mode Upmix.
- [x] Route: auto stereo -> 5.1 -> stereo, C on for 3 s from input frame 144384 (history full): switch to
      passthrough between onset + 72704 and onset + 72704 + 2400 output frames, back at 528896 +- 2400, click
      metric within the existing limit.
- [x] Route tests "passthrough is transparent for 6 and 8 roles", "only Lb/Rb active detects 7.1" and the 8-role
      allocation test reach detection before their measurement windows (longer runs, shifted windows, bursts long
      enough); limits and `modeSwitches >= 3` unchanged.
- [x] Engine tests that expect 5.1 or the fold after a few blocks run long enough for the new attack:
      `engine_tests.cpp` 7.1 fold case (`run(10)` -> `run(200)` before the 5.1 checks, after the rears return
      `run(160)`, `mode_switches` 1 with a comment), 5.1 case (`run(5)` -> `run(180)`), `engine_route_tests.cpp`
      restart case (`run(20)` -> `run(200)` after the restart); other expected values unchanged.
- [x] `Sources/SixfoldCore/CLAUDE.md` and `docs/README.md` describe threshold, attack, silence clear and the known
      consequences; roadmap task ticked.
- [x] `VERIFY_LEVEL=quick node .claude/verify.js` green for exactly the final tree.

## Post-merge checks

- Full verify on `main` in the main checkout (no CI): `node .claude/verify.js` green.
- Manual check (developer, from `dist/`): a stereo app route in auto mode with a notification sound on C/rears
  stays Upmix; a 5.1 film switches to passthrough about 1.5 s after onset (2 s right after route start).

## Open questions

None.
