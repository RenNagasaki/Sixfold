#ifndef SIXFOLD_ENGINE_H
#define SIXFOLD_ENGINE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Real-time stereo to 5.1 upmix and multichannel passthrough engine with several routes. Every sf_engine_* call
   may come from any one non-audio thread at a time. Control calls (add, remove, setters, destroy) run on a
   private serial queue together with the engine's automatic restarts. The get_* calls do not wait for that
   queue: they take a short registry lock that the queue also takes whenever it links or frees a route or bus
   object, never across a device start or a fade wait. */
typedef struct SixfoldEngine SixfoldEngine;

enum {
  SF_OK = 0,
  SF_ERR_DEVICE_NOT_FOUND = 1,     /* id unknown or device not alive */
  SF_ERR_CHANNEL_OUT_OF_RANGE = 2, /* an input role or the output map beyond the device's channels */
  SF_ERR_FORMAT_UNSUPPORTED = 3,   /* a used stream is not linear PCM float32 */
  SF_ERR_DEVICE_START_FAILED = 4,  /* IOProc creation, listener registration or AudioDeviceStart failed */
  SF_ERR_ALREADY_RUNNING = 5,      /* unused since M3, kept for ABI stability */
  SF_ERR_NOT_RUNNING = 6,          /* unused since M3, kept for ABI stability */
  SF_ERR_INVALID_ARGUMENT = 7,     /* null pointer, value out of range, empty UID */
  SF_ERR_TOO_MANY_ROUTES = 8,      /* more than SF_MAX_ROUTES_PER_OUTPUT routes on one output device */
  SF_ERR_ROUTE_NOT_FOUND = 9,      /* unknown route id, or no route uses the output UID */
  SF_ERR_DUPLICATE_ROUTE = 10,     /* a route with the same input UID and output UID exists */
  SF_ERR_OUTPUT_MAP_CONFLICT = 11, /* output_map differs from the routes already on that output */
  SF_ERR_NOT_IMPLEMENTED = 99      /* unused, kept for ABI stability */
};

typedef enum {
  SF_ROUTE_IDLE = 0,               /* unused since M3: a route exists from add to remove */
  SF_ROUTE_PRIMING = 1,            /* running, waiting for the target fill level */
  SF_ROUTE_RUNNING = 2,
  SF_ROUTE_STOPPED_DEVICE_LOST = 3, /* since M3 only an interruption reason (SfStats.last_interruption) */
  SF_ROUTE_STOPPED_FORMAT_CHANGED = 4, /* nominal rate, stream format or channel count changed; since M3 only an
                                         interruption reason (SfStats.last_interruption), never a state */
  SF_ROUTE_WAITING_DEVICE = 5,     /* input or output device absent, not alive, or failed to start; retried */
  SF_ROUTE_WAITING_FORMAT = 6      /* devices present but their format does not fit the route; retried */
} SfRouteState;

enum { SF_MAX_ROUTES_PER_OUTPUT = 8 };
typedef uint32_t SfRouteId;        /* 0 = no route */

enum { SF_OUTPUT_CHANNELS = 6 };   /* order L R C LFE Ls Rs */
enum { SF_INPUT_ROLES = 8 };        /* order L R C LFE Ls Rs Lb Rb */
enum { SF_INPUT_EXTRA_ROLES = 6 };  /* C LFE Ls Rs Lb Rb = roles 2..7 */
#define SF_CHANNEL_NONE 0xFFFFFFFFu /* role not wired */

typedef enum { SF_MODE_AUTO = 0, SF_MODE_UPMIX = 1, SF_MODE_PASSTHROUGH = 2 } SfMode;
typedef enum { SF_FORMAT_NONE = 0, SF_FORMAT_STEREO = 2, SF_FORMAT_5_1 = 6, SF_FORMAT_7_1 = 8 } SfInputFormat;
typedef enum { SF_ACTIVE_UPMIX = 0, SF_ACTIVE_PASSTHROUGH = 1 } SfActiveMode;

typedef struct {
  uint32_t input_device;           /* ignored since M3: routes are resolved by UID */
  uint32_t output_device;          /* ignored since M3: routes are resolved by UID */
  uint32_t input_left;             /* 0-based device input channel of role L */
  uint32_t input_right;            /* role R; equal to input_left allowed (mono) */
  uint32_t output_map[SF_OUTPUT_CHANNELS]; /* 0-based device output channel per L R C LFE Ls Rs, distinct */
  float intensity;                 /* 0..1 */
  uint32_t small_mask;             /* bit i = channel i (L R C LFE Ls Rs) is a small speaker; LFE bit ignored.
                                      Bass fields apply to the whole output (see sf_engine_add_route). */
  float crossover_hz;              /* 40..200 */
  float lfe_gain_db;               /* -20..+10, gain of the redirected bass on the LFE output */
  float safety_ms;                 /* 0..20, extra ring buffer fill above the minimum */
  uint32_t input_extra[SF_INPUT_EXTRA_ROLES]; /* 0-based device input channel per C LFE Ls Rs Lb Rb, or SF_CHANNEL_NONE */
  int32_t mode;                    /* SfMode */
  float detect_hold_sec;           /* 5..60, release hold of the format detector */
  float output_trim_db[SF_OUTPUT_CHANNELS];  /* -12..+12 per L R C LFE Ls Rs; calibration of the whole output */
  float output_delay_ms[SF_OUTPUT_CHANNELS]; /* 0..30 per L R C LFE Ls Rs (see sf_engine_add_route) */
} SfRouteConfig;

/* ids 0, input 0/1, map 0..5, intensity 0.5, small_mask 0, crossover 80, lfe_gain 0, safety 2,
   input_extra all SF_CHANNEL_NONE, mode SF_MODE_AUTO, detect_hold_sec 10, output_trim_db and output_delay_ms 0 */
void sf_route_config_default(SfRouteConfig *config);
/* New engine without routes; NULL only on allocation failure. */
SixfoldEngine *sf_engine_create(void);
/* NULL is a no-op; otherwise removes every route, fading all outputs out at once (one wait), cancels the timers
   and drains the engine's queues, then frees. */
void sf_engine_destroy(SixfoldEngine *engine);

typedef struct {
  SfRouteState state;
  double input_rate, output_rate;                     /* nominal Hz */
  uint32_t input_buffer_frames, output_buffer_frames; /* largest block seen per side */
  double fill_frames, target_fill_frames;              /* smoothed, timestamp-corrected fill, input frames */
  double ratio;                                        /* input frames per output frame, incl. correction */
  double drift_ppm;                                    /* estimated deviation, input faster = positive */
  uint64_t underruns, overruns, excess_discards;
  uint64_t input_overloads, output_overloads;          /* kAudioDeviceProcessorOverload */
  double input_rate_scalar, output_rate_scalar;         /* AudioTimeStamp.mRateScalar, diagnostic */
  double internal_latency_ms;                           /* (smoothed fill + resampler latency) / input rate */
  uint64_t input_callbacks, output_callbacks;
  uint64_t input_discontinuities, output_discontinuities; /* device sample time gaps of more than 0.5 frame */
  double last_input_gap_frames, last_output_gap_frames;   /* signed: actual minus expected sample time */
  double last_input_gap_sec, last_output_gap_sec;         /* when the last gap occurred, seconds since the route's first device cycle */
  int32_t input_format;          /* SfInputFormat; SF_FORMAT_NONE until the first active role; WAITING_*: last value */
  int32_t active_mode;           /* SfActiveMode, the target of a running crossfade */
  uint64_t mode_switches;        /* crossfades started between upmix and passthrough */
  uint64_t input_seam_fades;     /* input seams (device gaps, cycles without data, overrun cuts, excess discards) smoothed with the seam dip */
  uint64_t output_gap_fades;     /* output discontinuities followed by a fade-in */
  uint64_t input_seams_skipped;  /* input seams not smoothed: discarded before reaching the output or queue overflow */
  uint64_t restarts;             /* automatic restarts after an interruption */
  int32_t last_interruption;     /* SF_ROUTE_STOPPED_DEVICE_LOST or SF_ROUTE_STOPPED_FORMAT_CHANGED, 0 = none */
  int32_t last_error;            /* SF_ERR_* of the last failed (re)start attempt, SF_OK after a successful one */
  uint64_t input_signal_cycles;  /* input cycles in which any sample of a wired input role is not exactly 0.0f */
} SfStats;
/* SfStats per route: output_* fields mirror the route's bus; input_overloads counts the route's input device.
   In WAITING_* the rates, format and mode of the last run stay; counters are cumulative over the route id. */

typedef struct {
  float input_peak[2], input_rms[2];                    /* linear, window since the previous read */
  float output_peak[SF_OUTPUT_CHANNELS], output_rms[SF_OUTPUT_CHANNELS];
  float input_extra_peak[SF_INPUT_EXTRA_ROLES], input_extra_rms[SF_INPUT_EXTRA_ROLES]; /* 0 for unwired roles */
} SfMeters;

typedef struct {
  uint32_t routes;                 /* routes on this output, any state */
  uint32_t running;                /* 1 while the output IOProc runs */
  double rate;                     /* nominal Hz */
  uint32_t buffer_frames;          /* largest block seen */
  double lookahead_ms;             /* limiter delay added to every route on this output */
  uint64_t limiter_engagements;    /* gain transitions from 1 to below 1 */
  double limiter_max_reduction_db; /* largest reduction since the output IOProc started, >= 0 */
  uint64_t output_callbacks, output_overloads, output_discontinuities;
} SfOutputStats;

typedef struct {
  float peak[SF_OUTPUT_CHANNELS], rms[SF_OUTPUT_CHANNELS]; /* post-limiter, window since the previous read */
} SfOutputMeters;

/* Validates the parameters (SF_ERR_INVALID_ARGUMENT, also for empty or NULL UIDs), rejects a duplicate key,
   a ninth route on an output and an output map conflict, then creates the route: PRIMING when both devices are
   present and fit, else WAITING_DEVICE / WAITING_FORMAT (still SF_OK; the engine keeps retrying). The first
   route on an output sets the bus bass management and speaker calibration from its config; later routes' bass
   and calibration fields are ignored (use sf_engine_set_output_bass_management / sf_engine_set_output_calibration). */
int32_t sf_engine_add_route(SixfoldEngine *engine, const SfRouteConfig *config, const char *input_uid,
                            const char *output_uid, SfRouteId *route);
/* Any state: fade out (20 ms) when running, detach from the output, free. The last route on an output stops
   and destroys the output IOProc. */
int32_t sf_engine_remove_route(SixfoldEngine *engine, SfRouteId route);
/* Range errors -> SF_ERR_INVALID_ARGUMENT, unknown id -> SF_ERR_ROUTE_NOT_FOUND; in WAITING_* the value is stored
   and applied at the restart. */
int32_t sf_engine_set_route_intensity(SixfoldEngine *engine, SfRouteId route, float intensity);
int32_t sf_engine_set_route_mode(SixfoldEngine *engine, SfRouteId route, int32_t mode);
int32_t sf_engine_set_route_detect_hold(SixfoldEngine *engine, SfRouteId route, float seconds);
/* Extras NULL = all SF_CHANNEL_NONE. The only setter that restarts a PRIMING/RUNNING route (input IOProc rebuilt,
   restarts and last_interruption unchanged); full contract in include/CLAUDE.md. */
int32_t sf_engine_set_route_input_map(SixfoldEngine *engine, SfRouteId route, uint32_t left, uint32_t right,
                                      const uint32_t extra[SF_INPUT_EXTRA_ROLES]);
/* Apply to every route on the output; SF_ERR_ROUTE_NOT_FOUND when no route uses output_uid. The test tone sounds
   whenever the bus IOProc runs, survives route add/remove and bus restarts, and is reset when the bus ends. */
int32_t sf_engine_set_output_bass_management(SixfoldEngine *engine, const char *output_uid, uint32_t small_mask,
                                             float crossover_hz, float lfe_gain_db);
int32_t sf_engine_set_output_test_tone(SixfoldEngine *engine, const char *output_uid, int32_t channel); /* -1 off, 0..5 */
/* Speaker calibration per L R C LFE Ls Rs: trim -12..+12 dB, delay 0..30 ms. NULL UID or array, or any value out
   of range or not finite -> SF_ERR_INVALID_ARGUMENT (checked first); no route uses output_uid (also an empty UID)
   -> SF_ERR_ROUTE_NOT_FOUND. Applies live (smoothed trim, crossfaded delay), stored on the output and re-applied
   to every new bus before it plays, so it survives bus restarts; a bus waiting for its device gets it at start. */
int32_t sf_engine_set_output_calibration(SixfoldEngine *engine, const char *output_uid,
                                         const float trim_db[SF_OUTPUT_CHANNELS],
                                         const float delay_ms[SF_OUTPUT_CHANNELS]);
/* Reads under the registry lock; fields may come from different moments. Meters start a new window, one reader
   each. Route meters: output = the route's pre-sum output. Unknown id or UID -> SF_ERR_ROUTE_NOT_FOUND. */
int32_t sf_engine_get_route_stats(SixfoldEngine *engine, SfRouteId route, SfStats *stats);
int32_t sf_engine_get_route_meters(SixfoldEngine *engine, SfRouteId route, SfMeters *meters);
int32_t sf_engine_get_output_stats(SixfoldEngine *engine, const char *output_uid, SfOutputStats *stats);
int32_t sf_engine_get_output_meters(SixfoldEngine *engine, const char *output_uid, SfOutputMeters *meters);

#ifdef __cplusplus
}
#endif

#endif
