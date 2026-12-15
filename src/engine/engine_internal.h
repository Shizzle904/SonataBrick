/*
 * Internal definitions shared across the modular SonataBrick audio engine
 * (src/engine/{engine,audio_dsp,audio_ring,audio_decoder,audio_device}.c).
 */
#pragma once

#include "engine.h"
#include "oversample/os_alsa_dsd.h"
#include "oversample/os_dither.h"
#include <SDL.h>
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>

#define DEFAULT_OUT_RATE 48000          /* Matches Trimui Stock OS built-in PlaybackDmix 48 kHz */
#define RING_BYTES       (1 << 24)      /* 16 MB power-of-2 ring: 2M stereo F32 frames (~5.9s @ 352.8k) */
#define RING_BPF         8              /* Unified internal 32-bit float stereo (2 * sizeof(float)) */
#define RING_CAP_FRAMES  (RING_BYTES / RING_BPF)
#define MAXMARK          16
#define RING_HISTORY     16384          /* played frames kept behind rd_pos for visualizer */
#define EQ_BANDS         10

typedef struct {
    int64_t frame;
    int     song;
    double  dur, offset;
    int     src_rate, src_bits, src_ch, src_kbps;
    int     needs_dither;               /* 0 = untouched lossless int PCM <= hw_bits (bit-exact) */
    OsOutMode    os_out_mode;           /* effective output engine for this track */
    OsFilter     os_filter;             /* effective pre-filter for this track */
    int          os_factor;             /* 1/2/4/8 or 64/128/256 */
    int          is_dop;                /* 1 = ring holds packed DoP v1.1 S32_LE stereo pairs */
    int          is_native_dsd;         /* 1 = ring holds packed Native DSD words */
    unsigned int native_dsd_fmt;        /* OS_DAC_FMT_DSD_* bit */
    char    src_codec[24];
    float   rg_track_gain;
    float   rg_album_gain;
} Mark;

typedef struct {
    double   eq_mix;
    double   eq_pre_cur;
    float    prev_gain;
    float    sm_l;
    float    sm_r;
    float    dyn_floor_db;
    float    dyn_peak_db;
    double   lim_env;
    OsDitherState dither_st;
    double        eq_z[2][EQ_BANDS][2];
} AudioDspState;

typedef struct {
    /* Unified F32 ring buffer & active SDL output format (protected by mu) */
    float            *ring_buf;
    float            *cb_f32_buf;       /* heap scratch buffer for audio_cb (avoids stack bloat) */
    int               cb_f32_cap;
    int64_t           rd_pos;
    int64_t           wr_pos;
    int               out_rate;
    SDL_AudioFormat   out_format;
    int               out_bytes_per_frame;
    int               out_hw_bits;      /* effective DAC bit depth: 1 (Native DSD), 16, 24, or 32 */
    int               out_direct_hw;    /* 1 if opened via hw:N,0 */
    unsigned int      out_native_dsd_fmt; /* 0 = PCM/DoP via SDL, else OS_DAC_FMT_DSD_* via ALSA */
    uint8_t           dop_marker;       /* 0x05/0xFA continuity for DoP silence fill */
    int               ring_cap_frames;
    int               ring_wake_low;

    /* Synchronization */
    pthread_mutex_t   mu;
    pthread_mutex_t   dev_mu;
    pthread_mutex_t   env_mu;       /* serializes AUDIODEV environment changes */
    pthread_cond_t    cv_space;     /* CLOCK_MONOTONIC timed waits */
    pthread_cond_t    cv_cmd;
    pthread_cond_t    cv_dec_idle;

    /* Lifecycle & transport state (protected by mu) */
    int               generation;
    int               quit;
    int               audio_reopening;
    int               dec_busy;
    int               req_pending;
    int               req_pos;
    double            req_seek;
    int               dec_finished;
    int               ended;
    int               paused;
    int               shuffle_on;
    int               repeat_mode;

    /* Track boundary Mark FIFO (protected by mu) */
    Mark              marks[MAXMARK];
    int               nmarks;
    Mark              cur;
    int               cur_valid;

    /* Playback queue (protected by mu) */
    int              *order;
    int              *base;
    int               norder;
    int               nbase;
    int               queue_cap;
    int               dec_pos;

    /* Audio devices (SDL for USB/Built-in PCM, ALSA direct for Native DSD & Bluetooth BlueALSA) */
    SDL_AudioDeviceID dev;
    OsAlsaDsdDev     *dsd_dev;
    OsAlsaBtDev      *bt_dev;
    pthread_t         dec_thr;
    int               dec_thr_started;
    EngineAudioConfig audio_cfg;
    char              audio_info[256];

    /* Sleep boundary stop (mode/album under mu; sleep_stop_fired atomic) */
    int               sleep_stop_mode;
    char              sleep_stop_album[128];
    int               sleep_stop_fired;

    /* Diagnostics & visualizer sync (protected by mu) */
    int               dbg_underruns;
    int               dbg_late;
    int               dbg_late_max;
    int               dbg_lockwait;
    int               dbg_lock_max;
    int               dbg_fill_min;
    int               dbg_grace;
    int64_t           dbg_last_us;
    int64_t           cb_time_us;
    int64_t           cb_rd;
    int               period_frames;
    int               vis_sync_ms;
} EngineState;

extern EngineState g_eng;

/* ---- engine.c internal helpers ---- */
int64_t engine_now_us(void);
void    engine_wait_space_locked(int ms);
void    engine_audio_cb(void *ud, Uint8 *stream, int len);
void    engine_play_locked(int pos, double seek, int keep_pause);
void    engine_apply_pause(void);
int     engine_find_pos_locked(int song);
int     engine_next_pos_locked(int pos);

/* ---- audio_dsp.c ---- */
struct AVFormatContext;
struct AVStream;

void  dsp_init(void);
void  dsp_reset_state(void);
void  dsp_reset_vu_dyn(void);
void  dsp_clear_vu(void);
void  dsp_eq_rebuild_for_rate(int rate);
float dsp_get_master_gain(void);
int   dsp_is_vu_enabled(void);
void  dsp_process_block(const float *in_f32, uint8_t *out_stream, int frames,
                        SDL_AudioFormat fmt, int hw_bits,
                        float target_gain, int src_needs_dither, int vu_enabled);
void  dsp_parse_replaygain_tags(struct AVFormatContext *fc, struct AVStream *st,
                                float *out_track, float *out_album);

/* ---- audio_ring.c ---- */
int   ring_write(int gen, const float *s, int frames);
int   ring_read_locked(float *dst, int want_frames, int cap);
int   ring_push_mark(int gen, const Mark *m_in);
int   ring_try_seek_locked(double target_sec);

/* ---- audio_decoder.c ---- */
void *decoder_main(void *arg);

/* ---- audio_device.c ---- */
void  device_plan_audio(int src_rate, const EngineAudioConfig *cfg, OsPlan *out_plan);
int   device_select_target_rate(int src_rate, const EngineAudioConfig *cfg);
int   device_open_audio_locked(const EngineAudioConfig *cfg, int target_rate,
                               unsigned int native_dsd_fmt, int start_paused);
