#ifndef SIXFOLD_ENGINE_H
#define SIXFOLD_ENGINE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Real-time stereo to 5.1 upmix and multichannel passthrough engine. All sf_engine_* calls come from one
   non-audio thread. */
typedef struct SixfoldEngine SixfoldEngine;

enum {
  SF_OK = 0,
  SF_ERR_DEVICE_NOT_FOUND = 1,     /* id unknown or device not alive */
  SF_ERR_CHANNEL_OUT_OF_RANGE = 2, /* an input role or the output map beyond the device's channels */
  SF_ERR_FORMAT_UNSUPPORTED = 3,   /* a used stream is not linear PCM float32 */
  SF_ERR_DEVICE_START_FAILED = 4,  /* IOProc creation or AudioDeviceStart failed */
  SF_ERR_ALREADY_RUNNING = 5,
  SF_ERR_NOT_RUNNING = 6,
  SF_ERR_INVALID_ARGUMENT = 7,     /* null pointer, value out of range, same device for input and output */
  SF_ERR_NOT_IMPLEMENTED = 99      /* unused, kept for ABI stability */
};

typedef enum {
  SF_ROUTE_IDLE = 0,
  SF_ROUTE_PRIMING = 1,            /* running, waiting for the target fill level */
  SF_ROUTE_RUNNING = 2,
  SF_ROUTE_STOPPED_DEVICE_LOST = 3,
  SF_ROUTE_STOPPED_FORMAT_CHANGED = 4 /* nominal rate, stream format or channel count changed */
} SfRouteState;

enum { SF_OUTPUT_CHANNELS = 6 };   /* order L R C LFE Ls Rs */
enum { SF_INPUT_ROLES = 8 };        /* order L R C LFE Ls Rs Lb Rb */
enum { SF_INPUT_EXTRA_ROLES = 6 };  /* C LFE Ls Rs Lb Rb = roles 2..7 */
#define SF_CHANNEL_NONE 0xFFFFFFFFu /* role not wired */

typedef enum { SF_MODE_AUTO = 0, SF_MODE_UPMIX = 1, SF_MODE_PASSTHROUGH = 2 } SfMode;
typedef enum { SF_FORMAT_NONE = 0, SF_FORMAT_STEREO = 2, SF_FORMAT_5_1 = 6, SF_FORMAT_7_1 = 8 } SfInputFormat;
typedef enum { SF_ACTIVE_UPMIX = 0, SF_ACTIVE_PASSTHROUGH = 1 } SfActiveMode;

typedef struct {
  uint32_t input_device;           /* AudioObjectID */
  uint32_t output_device;          /* AudioObjectID, must differ from input_device in M1 */
  uint32_t input_left;             /* 0-based device input channel of role L */
  uint32_t input_right;            /* role R; equal to input_left allowed (mono) */
  uint32_t output_map[SF_OUTPUT_CHANNELS]; /* 0-based device output channel per L R C LFE Ls Rs, distinct */
  float intensity;                 /* 0..1 */
  uint32_t small_mask;             /* bit i = channel i (L R C LFE Ls Rs) is a small speaker; LFE bit ignored */
  float crossover_hz;              /* 40..200 */
  float lfe_gain_db;               /* -20..+10, gain of the redirected bass on the LFE output */
  float safety_ms;                 /* 0..20, extra ring buffer fill above the minimum */
  uint32_t input_extra[SF_INPUT_EXTRA_ROLES]; /* 0-based device input channel per C LFE Ls Rs Lb Rb, or SF_CHANNEL_NONE */
  int32_t mode;                    /* SfMode */
  float detect_hold_sec;           /* 5..60, release hold of the format detector */
} SfRouteConfig;

/* ids 0, input 0/1, map 0..5, intensity 0.5, small_mask 0, crossover 80, lfe_gain 0, safety 2,
   input_extra all SF_CHANNEL_NONE, mode SF_MODE_AUTO, detect_hold_sec 10 */
void sf_route_config_default(SfRouteConfig *config);
/* New engine in IDLE; NULL only on allocation failure. */
SixfoldEngine *sf_engine_create(void);
/* NULL is a no-op; otherwise stops a running route, then frees. */
void sf_engine_destroy(SixfoldEngine *engine);
/* IDLE or STOPPED_*: validate, then PRIMING. PRIMING or RUNNING: SF_ERR_ALREADY_RUNNING. */
int32_t sf_engine_start(SixfoldEngine *engine, const SfRouteConfig *config);
/* PRIMING or RUNNING: fade out, stop devices, IDLE. STOPPED_*: tear down, IDLE. IDLE: SF_ERR_NOT_RUNNING. */
int32_t sf_engine_stop(SixfoldEngine *engine);
/* Setters validate in any state (out of range -> SF_ERR_INVALID_ARGUMENT) and apply live when running. */
int32_t sf_engine_set_intensity(SixfoldEngine *engine, float intensity);
int32_t sf_engine_set_bass_management(SixfoldEngine *engine, uint32_t small_mask, float crossover_hz, float lfe_gain_db);
int32_t sf_engine_set_test_tone(SixfoldEngine *engine, int32_t channel); /* -1 off, 0..5 = L R C LFE Ls Rs */
/* Validates in any state (bad value -> SF_ERR_INVALID_ARGUMENT) and applies live with a crossfade. */
int32_t sf_engine_set_mode(SixfoldEngine *engine, int32_t mode);
int32_t sf_engine_set_detect_hold(SixfoldEngine *engine, float seconds);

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
  int32_t input_format;          /* SfInputFormat; SF_FORMAT_NONE in IDLE and until the first active role; STOPPED_*: last value */
  int32_t active_mode;           /* SfActiveMode, the target of a running crossfade */
  uint64_t mode_switches;        /* crossfades started between upmix and passthrough */
  uint64_t input_seam_fades;     /* input seams (device gaps, cycles without data, overrun cuts, excess discards) smoothed with the seam dip */
  uint64_t output_gap_fades;     /* output discontinuities followed by a fade-in */
  uint64_t input_seams_skipped;  /* input seams not smoothed: discarded before reaching the output or queue overflow */
} SfStats;

typedef struct {
  float input_peak[2], input_rms[2];                    /* linear, window since the previous read */
  float output_peak[SF_OUTPUT_CHANNELS], output_rms[SF_OUTPUT_CHANNELS];
  float input_extra_peak[SF_INPUT_EXTRA_ROLES], input_extra_rms[SF_INPUT_EXTRA_ROLES]; /* 0 for unwired roles */
} SfMeters;

/* SF_OK in any state, zeros in IDLE. Read lock-free: fields may come from different moments. */
int32_t sf_engine_get_stats(SixfoldEngine *engine, SfStats *stats);
int32_t sf_engine_get_meters(SixfoldEngine *engine, SfMeters *meters); /* starts a new window */

#ifdef __cplusplus
}
#endif

#endif
