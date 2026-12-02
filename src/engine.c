/*
 * Gapless Hi-Res audio engine for VibeBrick.
 * One decoder thread decodes track after track into an 8 MB byte-addressed ring
 * buffer supporting AUDIO_F32SYS / AUDIO_S32SYS / AUDIO_S16SYS and native USB
 * DAC sample rates (44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz).
 * Same-rate consecutive tracks remain 100% gapless; rate changes drain cleanly
 * and reopen the SDL audio device at the exact target rate.
 */
#define _GNU_SOURCE
#include "engine.h"
#include "library.h"
#include <SDL.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mathematics.h>
#include <math.h>

#define DEFAULT_OUT_RATE 44100
#define RING_BYTES       (1 << 23)      /* 8 MB fixed ring: 2M S16 frames or 1M F32/S32 frames */
#define MAXMARK          16
#define RING_HISTORY     16384          /* played frames kept behind rd_pos for visualizer */

typedef struct {
    int64_t frame;
    int     song;
    double  dur, offset;
    int     src_rate, src_bits, src_ch, src_kbps;
    char    src_codec[24];
} Mark;

static uint8_t         *ring_buf;
static int64_t          rd_pos, wr_pos;
static int              out_rate = DEFAULT_OUT_RATE;
static SDL_AudioFormat  out_format = AUDIO_S16SYS;
static int              out_bytes_per_frame = 4;
static int              ring_cap_frames = RING_BYTES / 4;
static int              ring_wake_low = (RING_BYTES / 4) / 4;

static pthread_mutex_t  mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t  dev_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t   cv_space = PTHREAD_COND_INITIALIZER;
static pthread_cond_t   cv_cmd = PTHREAD_COND_INITIALIZER;
static pthread_cond_t   cv_dec_idle = PTHREAD_COND_INITIALIZER;

static volatile int     generation, quit, audio_reopening;
static int              dec_busy;
static int              req_pending, req_pos;
static double           req_seek;
static int              dec_finished, ended, paused = 1, shuffle_on, repeat_mode = 1;
static Mark             marks[MAXMARK];
static int              nmarks;
static Mark             cur;
static int              cur_valid;
static int             *order, *base;
static int              norder, nbase, dec_pos;
static SDL_AudioDeviceID dev;
static pthread_t        dec_thr;
static EngineAudioConfig audio_cfg;

volatile int g_track_changed;

/* ---- VU metering for RGB LED stereo reactive lighting ---- */
static volatile int   vu_enabled = 1;
static volatile int   vu_dyn_reset = 1;
static volatile float vu_l = 0.0f;
static volatile float vu_r = 0.0f;

/* ---- diagnostics ---- */
static volatile int dbg_underruns, dbg_late, dbg_late_max, dbg_lockwait, dbg_lock_max, dbg_fill_min = 1 << 30, dbg_grace;
static int64_t      dbg_last_us;
static int64_t      cb_time_us, cb_rd;
static int          period_frames = 4096, vis_sync_ms;
static char         audio_info[256] = "";

static int64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}

/* ---------------- 10-band equalizer ---------------- */
#define EQ_BANDS 10
static const float EQ_FREQ[EQ_BANDS] = { 31.f, 62.f, 125.f, 250.f, 500.f, 1000.f, 2000.f, 4000.f, 8000.f, 16000.f };
typedef struct { float b0, b1, b2, a1, a2; } Biquad;
typedef struct { int active; float pre; char on[EQ_BANDS]; Biquad bq[EQ_BANDS]; } EqSet;
static EqSet        eq_sets[2];
static volatile int eq_cur;
static float        eq_gain[EQ_BANDS];
static float        eq_z[2][EQ_BANDS][2];
static int          eq_rate = DEFAULT_OUT_RATE;

static void eq_rebuild_for_rate(int rate) {
    if (rate < 8000) rate = DEFAULT_OUT_RATE;
    eq_rate = rate;
    EqSet *e = &eq_sets[1 - eq_cur];
    float maxg = 0.f;
    int any = 0;
    for (int k = 0; k < EQ_BANDS; k++) {
        float g = eq_gain[k];
        float freq = EQ_FREQ[k];
        if (freq >= rate * 0.45f) {
            e->on[k] = 0;
            continue;
        }
        e->on[k] = fabsf(g) >= 0.05f;
        if (e->on[k]) any = 1;
        if (g > maxg) maxg = g;
        float A = powf(10.f, g / 40.f);
        float w0 = 2.f * (float)M_PI * freq / (float)rate;
        float al = sinf(w0) / (2.f * 1.41f);
        float c = cosf(w0);
        float a0 = 1.f + al / A;
        e->bq[k].b0 = (1.f + al * A) / a0;
        e->bq[k].b1 = -2.f * c / a0;
        e->bq[k].b2 = (1.f - al * A) / a0;
        e->bq[k].a1 = -2.f * c / a0;
        e->bq[k].a2 = (1.f - al / A) / a0;
    }
    e->active = any;
    e->pre = powf(10.f, -maxg / 20.f);
    __sync_synchronize();
    eq_cur = 1 - eq_cur;
}

void engine_eq_set(int band, float db) {
    if (band < 0 || band >= EQ_BANDS) return;
    eq_gain[band] = db < -12.f ? -12.f : db > 12.f ? 12.f : db;
    eq_rebuild_for_rate(out_rate);
}
float engine_eq_get(int band) { return band >= 0 && band < EQ_BANDS ? eq_gain[band] : 0.f; }
void engine_eq_reset(void) {
    for (int k = 0; k < EQ_BANDS; k++) eq_gain[k] = 0.f;
    memset(eq_z, 0, sizeof(eq_z));
    eq_rebuild_for_rate(out_rate);
}

static inline float eq_sample(const EqSet *e, int c, float x) {
    x *= e->pre;
    for (int k = 0; k < EQ_BANDS; k++) {
        if (!e->on[k]) continue;
        const Biquad *q = &e->bq[k];
        float *z = eq_z[c][k];
        float y = q->b0 * x + z[0];
        z[0] = q->b1 * x - q->a1 * y + z[1];
        z[1] = q->b2 * x - q->a2 * y;
        x = y;
    }
    return x;
}

static void eq_process(Uint8 *stream, int n, SDL_AudioFormat fmt) {
    const EqSet *e = &eq_sets[eq_cur];
    if (!e->active) return;
    if (fmt == AUDIO_F32SYS) {
        float *s = (float *)stream;
        for (int i = 0; i < n; i++) {
            for (int c = 0; c < 2; c++) {
                float x = eq_sample(e, c, s[i * 2 + c]);
                if (x > 1.0f) x = 1.0f; else if (x < -1.0f) x = -1.0f;
                s[i * 2 + c] = x;
            }
        }
    } else if (fmt == AUDIO_S32SYS) {
        int32_t *s = (int32_t *)stream;
        const float inv = 1.0f / 2147483648.0f;
        for (int i = 0; i < n; i++) {
            for (int c = 0; c < 2; c++) {
                float x = eq_sample(e, c, (float)s[i * 2 + c] * inv);
                if (x > 0.999999f) x = 0.999999f; else if (x < -1.0f) x = -1.0f;
                s[i * 2 + c] = (int32_t)(x * 2147483647.0f);
            }
        }
    } else {
        int16_t *s = (int16_t *)stream;
        for (int i = 0; i < n; i++) {
            for (int c = 0; c < 2; c++) {
                float x = eq_sample(e, c, (float)s[i * 2 + c]);
                s[i * 2 + c] = (int16_t)(x > 32767.f ? 32767 : x < -32768.f ? -32768 : x);
            }
        }
    }
}

static void wait_space(int ms) { /* mu must be held */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    pthread_cond_timedwait(&cv_space, &mu, &ts);
}

static int select_target_rate(int src_rate, const EngineAudioConfig *cfg) {
    if (!cfg || !cfg->use_usb || !cfg->native_rate || cfg->num_supported_rates <= 0) {
        return DEFAULT_OUT_RATE;
    }
    if (src_rate <= 0) {
        for (int i = 0; i < cfg->num_supported_rates; i++) {
            if (cfg->supported_rates[i] == 48000) return 48000;
        }
        for (int i = 0; i < cfg->num_supported_rates; i++) {
            if (cfg->supported_rates[i] == 44100) return 44100;
        }
        return cfg->supported_rates[0];
    }
    /* 1. Exact native match */
    for (int i = 0; i < cfg->num_supported_rates; i++) {
        if (cfg->supported_rates[i] == src_rate) return src_rate;
    }
    /* 2. Integer multiple (e.g., 44100 -> 88200) */
    for (int i = 0; i < cfg->num_supported_rates; i++) {
        int r = cfg->supported_rates[i];
        if (r > src_rate && (r % src_rate) == 0) return r;
    }
    /* 3. Fallback to 48000 or 44100 if supported */
    for (int i = 0; i < cfg->num_supported_rates; i++) {
        if (cfg->supported_rates[i] == 48000) return 48000;
    }
    for (int i = 0; i < cfg->num_supported_rates; i++) {
        if (cfg->supported_rates[i] == 44100) return 44100;
    }
    /* 4. Closest supported rate */
    int best = cfg->supported_rates[0], best_diff = abs(best - src_rate);
    for (int i = 1; i < cfg->num_supported_rates; i++) {
        int d = abs(cfg->supported_rates[i] - src_rate);
        if (d < best_diff) { best_diff = d; best = cfg->supported_rates[i]; }
    }
    return best;
}

static void audio_cb(void *ud, Uint8 *stream, int len);

/* dev_mu MUST be held; mu MUST NOT be held */
static int open_sdl_audio_device_locked(const EngineAudioConfig *cfg, int target_rate, int start_paused) {
    if (dev) {
        SDL_CloseAudioDevice(dev);
        dev = 0;
    }

    int use_usb = (cfg && cfg->use_usb && cfg->card_index >= 1);
    int rate = (target_rate >= 8000 && target_rate <= 192000) ? target_rate : DEFAULT_OUT_RATE;

    SDL_AudioFormat fmts[3];
    int nfmts = 0;
    if (use_usb && cfg->hi_res_32bit) {
        fmts[nfmts++] = AUDIO_F32SYS;
        fmts[nfmts++] = AUDIO_S32SYS;
        fmts[nfmts++] = AUDIO_S16SYS;
    } else {
        fmts[nfmts++] = AUDIO_S16SYS;
    }

    const char *devs[2] = { NULL, NULL };
    char dev_plug[32], dev_hw[32];
    int ndevs = 1;
    if (use_usb) {
        snprintf(dev_plug, sizeof(dev_plug), "plughw:%d,0", cfg->card_index);
        snprintf(dev_hw, sizeof(dev_hw), "hw:%d,0", cfg->card_index);
        devs[0] = dev_plug;
        devs[1] = dev_hw;
        ndevs = 2;
    }

    SDL_AudioDeviceID opened = 0;
    SDL_AudioSpec have;
    SDL_zero(have);
    const char *used_dev = "default";

    for (int di = 0; di < ndevs && !opened; di++) {
        if (devs[di]) {
            SDL_setenv("AUDIODEV", devs[di], 1);
            used_dev = devs[di];
        } else {
            unsetenv("AUDIODEV");
            used_dev = "default";
        }
        for (int fi = 0; fi < nfmts && !opened; fi++) {
            SDL_AudioSpec want;
            SDL_zero(want);
            want.freq = rate;
            want.format = fmts[fi];
            want.channels = 2;
            want.samples = (rate >= 88200) ? 8192 : 4096;
            want.callback = audio_cb;
            opened = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        }
    }

    if (!opened && use_usb) {
        unsetenv("AUDIODEV");
        used_dev = "default";
        SDL_AudioSpec want;
        SDL_zero(want);
        want.freq = DEFAULT_OUT_RATE;
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 4096;
        want.callback = audio_cb;
        opened = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        use_usb = 0;
    }

    if (!opened) return -1;

    int bpf = (have.format == AUDIO_F32SYS || have.format == AUDIO_S32SYS) ? 8 : 4;
    pthread_mutex_lock(&mu);
    out_rate = have.freq > 0 ? have.freq : DEFAULT_OUT_RATE;
    out_format = have.format;
    out_bytes_per_frame = bpf;
    ring_cap_frames = RING_BYTES / bpf;
    ring_wake_low = ring_cap_frames / 4;
    if (have.samples > 0) period_frames = have.samples;
    if (!use_usb) audio_cfg.use_usb = 0;
    rd_pos = wr_pos = 0;
    nmarks = 0;
    cb_time_us = 0;
    cb_rd = 0;
    dbg_grace = 12;
    pthread_mutex_unlock(&mu);

    memset(eq_z, 0, sizeof(eq_z));
    eq_rebuild_for_rate(out_rate);

    dev = opened;
    SDL_PauseAudioDevice(dev, start_paused ? 1 : 0);
    snprintf(audio_info, sizeof(audio_info),
             "SDL driver=%s dev=%s usb=%d freq=%d samples=%d ch=%d fmt=0x%x bpf=%d",
             SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?",
             used_dev, use_usb, have.freq, have.samples, have.channels, (unsigned)have.format, bpf);
    return 0;
}

/* ---------- audio callback ---------- */
static void audio_cb(void *ud, Uint8 *stream, int len) {
    (void)ud;
    static int rt_done;
    if (!rt_done) {
        rt_done = 1;
        struct sched_param sp;
        sp.sched_priority = 20;
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp)) {}
    }

    int64_t t0 = now_us();
    pthread_mutex_lock(&mu);
    int bpf = out_bytes_per_frame;
    SDL_AudioFormat fmt = out_format;
    int rate = out_rate;
    int cap = ring_cap_frames;
    int want = (bpf > 0) ? (len / bpf) : 0;

    int64_t period_us = (rate > 0) ? ((int64_t)want * 1000000LL / rate) : 40000LL;
    if (dbg_last_us && t0 - dbg_last_us > period_us * 3 / 2 && dbg_grace <= 0) {
        int late = (int)((t0 - dbg_last_us) / 1000);
        dbg_late++;
        if (late > dbg_late_max) dbg_late_max = late;
    }
    dbg_last_us = t0;

    int lw = (int)((now_us() - t0) / 1000);
    if (lw >= 3) { dbg_lockwait++; if (lw > dbg_lock_max) dbg_lock_max = lw; }

    int avail = (int)(wr_pos - rd_pos);
    int n = (paused || audio_reopening) ? 0 : (avail < want ? avail : want);
    if (dbg_grace > 0) dbg_grace--;
    else if (!paused && !audio_reopening) {
        if (avail < dbg_fill_min) dbg_fill_min = avail;
        if (n < want && cur_valid && !(dec_finished && avail == 0)) dbg_underruns++;
    }

    if (n > 0) {
        int idx = (int)(rd_pos & (cap - 1));
        int first = cap - idx;
        if (first > n) first = n;
        memcpy(stream, ring_buf + (size_t)idx * (size_t)bpf, (size_t)first * (size_t)bpf);
        if (n > first) {
            memcpy(stream + (size_t)first * (size_t)bpf, ring_buf, (size_t)(n - first) * (size_t)bpf);
        }
        rd_pos += n;
    }
    if (n < want) {
        memset(stream + (size_t)n * (size_t)bpf, 0, (size_t)(want - n) * (size_t)bpf);
    }
    cb_time_us = t0;
    cb_rd = rd_pos;

    while (nmarks > 0 && marks[0].frame <= rd_pos) {
        cur = marks[0];
        cur_valid = 1;
        memmove(&marks[0], &marks[1], (size_t)(nmarks - 1) * sizeof(Mark));
        nmarks--;
        g_track_changed = 1;
        vu_dyn_reset = 1;
    }
    if (dec_finished && !ended && nmarks == 0 && rd_pos == wr_pos) {
        ended = 1;
        paused = 1;
        g_track_changed = 1;
    }
    if (n > 0 && (wr_pos - rd_pos) < ring_wake_low) {
        pthread_cond_signal(&cv_space);
    }
    pthread_mutex_unlock(&mu);

    if (n > 0) eq_process(stream, n, fmt);

    /* Adaptive loudness / dynamic-range stereo VU outside lock for RGB LED reactivity */
    static float sm_l = 0.0f, sm_r = 0.0f;
    static float dyn_floor_db = -38.0f, dyn_peak_db = -14.0f;
    if (!vu_enabled) {
        sm_l = sm_r = 0.0f;
        vu_l = vu_r = 0.0f;
        return;
    }
    if (vu_dyn_reset) {
        vu_dyn_reset = 0;
        dyn_floor_db = -38.0f;
        dyn_peak_db = -14.0f;
    }
    float tgt_l = 0.0f, tgt_r = 0.0f;
    if (n > 0) {
        float sl = 0.0f, sr = 0.0f;
        if (fmt == AUDIO_F32SYS) {
            const float *fout = (const float *)stream;
            for (int i = 0; i < n; i++) {
                float fl = fout[i * 2], fr = fout[i * 2 + 1];
                sl += fl * fl; sr += fr * fr;
            }
        } else if (fmt == AUDIO_S32SYS) {
            const int32_t *iout = (const int32_t *)stream;
            const float inv = 1.0f / 2147483648.0f;
            for (int i = 0; i < n; i++) {
                float fl = (float)iout[i * 2] * inv, fr = (float)iout[i * 2 + 1] * inv;
                sl += fl * fl; sr += fr * fr;
            }
        } else {
            const int16_t *sout = (const int16_t *)stream;
            const float inv = 1.0f / 32768.0f;
            for (int i = 0; i < n; i++) {
                float fl = (float)sout[i * 2] * inv, fr = (float)sout[i * 2 + 1] * inv;
                sl += fl * fl; sr += fr * fr;
            }
        }
        float rl = sqrtf(sl / (float)n);
        float rr = sqrtf(sr / (float)n);
        float db_l = 20.0f * log10f(rl + 1e-5f);
        float db_r = 20.0f * log10f(rr + 1e-5f);
        float db_mid = 0.5f * (db_l + db_r);

        if (db_mid > -56.0f) {
            if (db_mid > dyn_peak_db) dyn_peak_db += (db_mid - dyn_peak_db) * 0.25f;
            else dyn_peak_db -= 0.03f;
            if (db_mid < dyn_floor_db) dyn_floor_db += (db_mid - dyn_floor_db) * 0.08f;
            else dyn_floor_db += (db_mid - dyn_floor_db) * 0.008f;

            if (dyn_peak_db > -0.5f)  dyn_peak_db = -0.5f;
            if (dyn_peak_db < -40.0f) dyn_peak_db = -40.0f;
            if (dyn_floor_db < -60.0f) dyn_floor_db = -60.0f;
            if (dyn_floor_db > dyn_peak_db - 6.0f) dyn_floor_db = dyn_peak_db - 6.0f;

            float span = dyn_peak_db - dyn_floor_db;
            if (span < 7.0f)  span = 7.0f;
            if (span > 28.0f) span = 28.0f;
            float floor_use = dyn_peak_db - span;

            tgt_l = (db_l - floor_use) / span;
            tgt_r = (db_r - floor_use) / span;
            if (tgt_l < 0.0f) tgt_l = 0.0f; else if (tgt_l > 1.0f) tgt_l = 1.0f;
            if (tgt_r < 0.0f) tgt_r = 0.0f; else if (tgt_r > 1.0f) tgt_r = 1.0f;
        }
    }
    sm_l = (tgt_l > sm_l) ? (sm_l * 0.15f + tgt_l * 0.85f) : (sm_l * 0.62f + tgt_l * 0.38f);
    sm_r = (tgt_r > sm_r) ? (sm_r * 0.15f + tgt_r * 0.85f) : (sm_r * 0.62f + tgt_r * 0.38f);
    if (sm_l < 0.002f) sm_l = 0.0f;
    if (sm_r < 0.002f) sm_r = 0.0f;
    vu_l = sm_l;
    vu_r = sm_r;
}

/* ---------- decoder side ---------- */
static int ring_write(int gen, const uint8_t *s, int frames, int bpf) {
    pthread_mutex_lock(&mu);
    while (frames > 0) {
        if (gen != generation || quit || audio_reopening) {
            pthread_mutex_unlock(&mu);
            return 0;
        }
        int cap = ring_cap_frames;
        int space = cap - RING_HISTORY - (int)(wr_pos - rd_pos);
        if (space <= 0) {
            while (gen == generation && !quit && !audio_reopening &&
                   (wr_pos - rd_pos) >= ring_wake_low) {
                wait_space(500);
            }
            continue;
        }
        int n = space < frames ? space : frames;
        int idx = (int)(wr_pos & (cap - 1));
        int first = cap - idx;
        if (first > n) first = n;
        memcpy(ring_buf + (size_t)idx * (size_t)bpf, s, (size_t)first * (size_t)bpf);
        if (n > first) {
            memcpy(ring_buf, s + (size_t)first * (size_t)bpf, (size_t)(n - first) * (size_t)bpf);
        }
        wr_pos += n;
        s += (size_t)n * (size_t)bpf;
        frames -= n;
    }
    pthread_mutex_unlock(&mu);
    return 1;
}

static int push_mark(int gen, const Mark *m_in) {
    pthread_mutex_lock(&mu);
    while (nmarks >= MAXMARK && gen == generation && !quit && !audio_reopening) wait_space(200);
    if (gen != generation || quit || audio_reopening) {
        pthread_mutex_unlock(&mu);
        return 0;
    }
    marks[nmarks] = *m_in;
    marks[nmarks].frame = wr_pos;
    nmarks++;
    pthread_mutex_unlock(&mu);
    return 1;
}

static int emit(int gen, SwrContext *swr, AVCodecContext *cc, AVFrame *fr,
                uint8_t **buf, int *cap, int cur_rate, int cur_bpf) {
    int64_t delay = swr_get_delay(swr, cc->sample_rate);
    int n_in = fr ? fr->nb_samples : 0;
    int need = (int)av_rescale_rnd(delay + n_in, cur_rate, cc->sample_rate, AV_ROUND_UP) + 64;
    if (need > *cap) {
        uint8_t *nb = realloc(*buf, (size_t)need * (size_t)cur_bpf);
        if (!nb) return 0;
        *buf = nb;
        *cap = need;
    }
    uint8_t *o[1] = { *buf };
    int n = swr_convert(swr, o, need, fr ? (const uint8_t **)fr->extended_data : NULL, n_in);
    if (n <= 0) return 1;
    return ring_write(gen, *buf, n, cur_bpf);
}

static void format_codec_name(const AVCodec *codec, char out[24]) {
    const char *nm = (codec && codec->name) ? codec->name : "AUDIO";
    if (!strncmp(nm, "pcm_", 4)) nm = "PCM";
    else if (!strncmp(nm, "mp3", 3)) nm = "MP3";
    size_t i = 0;
    for (; nm[i] && i < 23; i++) out[i] = (char)toupper((unsigned char)nm[i]);
    out[i] = '\0';
}

/* returns 1 = finished normally, 0 = aborted (new request/reopen), -1 = failed to open */
static int decode_track(int gen, int pos, double seek) {
    char path[512];
    int song;
    EngineAudioConfig local_cfg;
    int cur_rate, cur_bpf;
    SDL_AudioFormat cur_fmt;

    AVFormatContext *fc = NULL;
    AVCodecContext *cc = NULL;
    SwrContext *swr = NULL;
    AVPacket *pkt = NULL;
    AVFrame *fr = NULL;
    uint8_t *buf = NULL;
    int bufcap = 0;
    const AVCodec *codec = NULL;
    AVChannelLayout outl;
    int si, result = -1;
    double dur;

    pthread_mutex_lock(&mu);
    if (pos >= norder || order[pos] >= g_nsongs || gen != generation || quit || audio_reopening) {
        pthread_mutex_unlock(&mu);
        return 0;
    }
    song = order[pos];
    snprintf(path, sizeof(path), "%s", g_songs[song].path);
    local_cfg = audio_cfg;
    cur_rate = out_rate;
    cur_fmt = out_format;
    cur_bpf = out_bytes_per_frame;
    pthread_mutex_unlock(&mu);

    if (avformat_open_input(&fc, path, NULL, NULL) < 0) goto end;
    if (avformat_find_stream_info(fc, NULL) < 0) goto end;
    si = av_find_best_stream(fc, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    if (si < 0 || !codec) goto end;
    cc = avcodec_alloc_context3(codec);
    if (!cc) goto end;
    avcodec_parameters_to_context(cc, fc->streams[si]->codecpar);
    if (cc->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC) {
        av_channel_layout_default(&cc->ch_layout, cc->ch_layout.nb_channels ? cc->ch_layout.nb_channels : 2);
    }
    if (avcodec_open2(cc, codec, NULL) < 0) goto end;

    /* Native USB sample rate adaptation between tracks */
    int target_rate = select_target_rate(cc->sample_rate, &local_cfg);
    if (local_cfg.use_usb && local_cfg.native_rate && target_rate != cur_rate) {
        /* Wait for previous track audio in ring to finish playing before switching sample rate */
        pthread_mutex_lock(&mu);
        while (gen == generation && !quit && !audio_reopening && (wr_pos - rd_pos) > 0) {
            wait_space(100);
        }
        int aborted = (gen != generation || quit || audio_reopening);
        int start_paused = paused;
        pthread_mutex_unlock(&mu);
        if (aborted) { result = 0; goto end; }

        pthread_mutex_lock(&dev_mu);
        pthread_mutex_lock(&mu);
        aborted = (gen != generation || quit || audio_reopening);
        start_paused = paused;
        pthread_mutex_unlock(&mu);
        if (!aborted) {
            open_sdl_audio_device_locked(&local_cfg, target_rate, start_paused);
        }
        pthread_mutex_unlock(&dev_mu);
        if (aborted) { result = 0; goto end; }

        pthread_mutex_lock(&mu);
        cur_rate = out_rate;
        cur_fmt = out_format;
        cur_bpf = out_bytes_per_frame;
        pthread_mutex_unlock(&mu);
    }

    enum AVSampleFormat av_out_fmt = AV_SAMPLE_FMT_S16;
    if (cur_fmt == AUDIO_F32SYS) av_out_fmt = AV_SAMPLE_FMT_FLT;
    else if (cur_fmt == AUDIO_S32SYS) av_out_fmt = AV_SAMPLE_FMT_S32;

    av_channel_layout_default(&outl, 2);
    if (swr_alloc_set_opts2(&swr, &outl, av_out_fmt, cur_rate,
                            &cc->ch_layout, cc->sample_fmt, cc->sample_rate, 0, NULL) < 0 ||
        swr_init(swr) < 0) {
        goto end;
    }

    dur = fc->duration > 0 ? fc->duration / (double)AV_TIME_BASE : 0;
    if (seek > 0) {
        av_seek_frame(fc, -1, (int64_t)(seek * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(cc);
    }

    Mark mk;
    memset(&mk, 0, sizeof(mk));
    mk.song = song;
    mk.dur = dur;
    mk.offset = seek;
    mk.src_rate = cc->sample_rate;
    mk.src_ch = cc->ch_layout.nb_channels;
    mk.src_bits = cc->bits_per_raw_sample;
    if (mk.src_bits <= 0 && codec && !strncmp(codec->name, "pcm_", 4)) {
        mk.src_bits = av_get_bits_per_sample(cc->codec_id);
    }
    int64_t br = fc->bit_rate > 0 ? fc->bit_rate : cc->bit_rate;
    mk.src_kbps = (br > 0) ? (int)(br / 1000) : 0;
    format_codec_name(codec, mk.src_codec);

    if (!push_mark(gen, &mk)) { result = 0; goto end; }

    pkt = av_packet_alloc();
    fr = av_frame_alloc();
    result = 1;
    while (result == 1 && av_read_frame(fc, pkt) >= 0) {
        if (pkt->stream_index == si && avcodec_send_packet(cc, pkt) >= 0) {
            while (avcodec_receive_frame(cc, fr) >= 0) {
                if (!emit(gen, swr, cc, fr, &buf, &bufcap, cur_rate, cur_bpf)) { result = 0; break; }
                av_frame_unref(fr);
            }
        }
        av_packet_unref(pkt);
        if (generation != gen || quit || audio_reopening) result = 0;
    }
    if (result == 1) {
        avcodec_send_packet(cc, NULL);
        while (result == 1 && avcodec_receive_frame(cc, fr) >= 0) {
            if (!emit(gen, swr, cc, fr, &buf, &bufcap, cur_rate, cur_bpf)) result = 0;
            av_frame_unref(fr);
        }
        if (result == 1 && !emit(gen, swr, cc, NULL, &buf, &bufcap, cur_rate, cur_bpf)) result = 0;
    }
end:
    free(buf);
    if (pkt) av_packet_free(&pkt);
    if (fr) av_frame_free(&fr);
    if (swr) swr_free(&swr);
    if (cc) avcodec_free_context(&cc);
    if (fc) avformat_close_input(&fc);
    return result;
}

static int next_pos(int pos) { /* mu held */
    if (repeat_mode == 2) return pos;
    if (pos + 1 < norder) return pos + 1;
    if (repeat_mode == 1) return 0;
    return -1;
}

static void *decoder_main(void *arg) {
    (void)arg;
    if (setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), -5)) {}
    for (;;) {
        pthread_mutex_lock(&mu);
        dec_busy = 0;
        pthread_cond_broadcast(&cv_dec_idle);
        while (!quit && (!req_pending || audio_reopening)) {
            pthread_cond_wait(&cv_cmd, &mu);
        }
        if (quit) { pthread_mutex_unlock(&mu); break; }
        req_pending = 0;
        dec_busy = 1;
        int gen = generation, pos = req_pos;
        double seek = req_seek;
        pthread_mutex_unlock(&mu);

        int fails = 0;
        for (;;) {
            pthread_mutex_lock(&mu);
            dec_pos = pos;
            pthread_mutex_unlock(&mu);
            int r = decode_track(gen, pos, seek);
            seek = 0;
            if (r == 0) break;
            fails = r < 0 ? fails + 1 : 0;
            pthread_mutex_lock(&mu);
            int np = (gen != generation || audio_reopening) ? -2 : next_pos(dec_pos);
            if (np >= 0 && fails >= norder) np = -1;
            if (np == -1) dec_finished = 1;
            pthread_mutex_unlock(&mu);
            if (np < 0) break;
            pos = np;
        }
    }
    return NULL;
}

/* ---------- control (main thread) ---------- */
static void play_locked(int pos, double seek, int keep_pause) {
    generation++;
    dbg_grace = 12;
    rd_pos = wr_pos;
    nmarks = 0;
    req_pending = 1;
    req_pos = pos;
    req_seek = seek;
    if (!keep_pause) paused = 0;
    ended = 0;
    dec_finished = 0;
    pthread_cond_signal(&cv_cmd);
    pthread_cond_broadcast(&cv_space);
}

static void apply_pause(void) {
    pthread_mutex_lock(&dev_mu);
    if (dev) SDL_PauseAudioDevice(dev, paused);
    pthread_mutex_unlock(&dev_mu);
}

static int find_pos(int song) {
    for (int i = 0; i < norder; i++) if (order[i] == song) return i;
    return 0;
}
static void shuffle_order(void) {
    for (int i = norder - 1; i > 0; i--) {
        int j = rand() % (i + 1);
        int t = order[i]; order[i] = order[j]; order[j] = t;
    }
}
static void set_base(const int *songs, int n) {
    if (!songs) { n = g_nsongs; for (int i = 0; i < n; i++) base[i] = i; }
    else memcpy(base, songs, (size_t)n * sizeof(int));
    nbase = n;
}
static int order_build(int startpos) {
    norder = nbase;
    memcpy(order, base, (size_t)norder * sizeof(int));
    if (!shuffle_on) return startpos;
    int s = order[startpos];
    shuffle_order();
    int j = find_pos(s);
    int t = order[0]; order[0] = order[j]; order[j] = t;
    return 0;
}

int engine_init(void) {
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_setprotocol(&ma, PTHREAD_PRIO_INHERIT);
    pthread_mutex_destroy(&mu);
    pthread_mutex_init(&mu, &ma);
    srand((unsigned)time(NULL));

    ring_buf = calloc(1, RING_BYTES);
    if (!ring_buf) return -1;
    order = malloc(sizeof(int) * (g_nsongs ? g_nsongs : 1));
    base  = malloc(sizeof(int) * (g_nsongs ? g_nsongs : 1));
    memset(&audio_cfg, 0, sizeof(audio_cfg));

    pthread_mutex_lock(&dev_mu);
    int rc = open_sdl_audio_device_locked(&audio_cfg, DEFAULT_OUT_RATE, 1);
    pthread_mutex_unlock(&dev_mu);
    if (rc < 0) return -1;

    pthread_create(&dec_thr, NULL, decoder_main, NULL);
    return 0;
}

void engine_shutdown(void) {
    pthread_mutex_lock(&mu);
    quit = 1;
    generation++;
    pthread_cond_broadcast(&cv_cmd);
    pthread_cond_broadcast(&cv_space);
    pthread_mutex_unlock(&mu);
    pthread_join(dec_thr, NULL);

    pthread_mutex_lock(&dev_mu);
    if (dev) { SDL_CloseAudioDevice(dev); dev = 0; }
    pthread_mutex_unlock(&dev_mu);

    free(ring_buf); ring_buf = NULL;
    free(order); order = NULL;
    free(base); base = NULL;
}

void engine_reconfigure_audio(const EngineAudioConfig *cfg, int force_pause) {
    Snap sn_before;
    engine_snapshot(&sn_before);

    pthread_mutex_lock(&mu);
    int was_valid = cur_valid && !ended && norder > 0;
    int resume_song = cur_valid ? cur.song : -1;
    int src_rate = cur_valid ? cur.src_rate : 0;
    int want_pause = force_pause ? 1 : paused;

    audio_reopening = 1;
    generation++;
    pthread_cond_broadcast(&cv_space);
    pthread_cond_broadcast(&cv_cmd);
    while (dec_busy) {
        pthread_cond_wait(&cv_dec_idle, &mu);
    }
    if (cfg) audio_cfg = *cfg;
    else memset(&audio_cfg, 0, sizeof(audio_cfg));
    EngineAudioConfig local_cfg = audio_cfg;
    if (force_pause) paused = 1;
    pthread_mutex_unlock(&mu);

    int target_rate = select_target_rate(src_rate, &local_cfg);

    pthread_mutex_lock(&dev_mu);
    open_sdl_audio_device_locked(&local_cfg, target_rate, want_pause);
    pthread_mutex_unlock(&dev_mu);

    pthread_mutex_lock(&mu);
    audio_reopening = 0;
    if (was_valid && resume_song >= 0) {
        int p = find_pos(resume_song);
        play_locked(p, sn_before.elapsed, 1);
        paused = want_pause;
        cur.offset = sn_before.elapsed;
        cur.frame = rd_pos;
    } else {
        pthread_cond_broadcast(&cv_cmd);
    }
    pthread_mutex_unlock(&mu);

    apply_pause();
}

void engine_get_audio_info(EngineAudioInfo *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    pthread_mutex_lock(&mu);
    out->using_usb = (audio_cfg.use_usb && audio_cfg.card_index >= 1) ? 1 : 0;
    out->card_index = out->using_usb ? audio_cfg.card_index : 0;
    out->sample_rate = out_rate;
    out->bit_depth = (out_format == AUDIO_F32SYS || out_format == AUDIO_S32SYS) ? 32 : 16;
    out->is_float = (out_format == AUDIO_F32SYS) ? 1 : 0;
    out->playing_valid = (cur_valid && !ended) ? 1 : 0;
    if (cur_valid) {
        out->src_sample_rate = cur.src_rate;
        out->src_bit_depth = cur.src_bits;
        out->src_channels = cur.src_ch;
        out->src_bitrate_kbps = cur.src_kbps;
        snprintf(out->src_codec, sizeof(out->src_codec), "%s", cur.src_codec);
    }
    pthread_mutex_unlock(&mu);
}

void engine_set_vu_enabled(int enabled) { vu_enabled = (enabled != 0); }
void engine_get_vu(float *out_l, float *out_r) {
    if (out_l) *out_l = vu_l;
    if (out_r) *out_r = vu_r;
}

void engine_start_queue_seek(const int *songs, int n, int startpos, double seek) {
    pthread_mutex_lock(&mu);
    set_base(songs, n);
    int pos = order_build(startpos);
    play_locked(pos, seek, 0);
    pthread_mutex_unlock(&mu);
    apply_pause();
}
void engine_start_queue(const int *songs, int n, int startpos) {
    engine_start_queue_seek(songs, n, startpos, 0.0);
}
void engine_set_modes(int shuffle, int repeat) {
    pthread_mutex_lock(&mu);
    shuffle_on = shuffle != 0;
    repeat_mode = ((repeat % 3) + 3) % 3;
    pthread_mutex_unlock(&mu);
}

int engine_shuffle_queue(const int *songs, int n) {
    pthread_mutex_lock(&mu);
    set_base(songs, n);
    shuffle_on = 1;
    int pos = order_build(rand() % nbase);
    int song = order[pos];
    play_locked(pos, 0, 0);
    pthread_mutex_unlock(&mu);
    apply_pause();
    return song;
}

void engine_set_pause(int p) {
    pthread_mutex_lock(&mu);
    if (!p && ended && cur_valid) play_locked(find_pos(cur.song), 0, 0);
    else paused = p;
    p = paused;
    if (p) { vu_l = 0.0f; vu_r = 0.0f; }
    pthread_mutex_unlock(&mu);
    pthread_mutex_lock(&dev_mu);
    if (dev) SDL_PauseAudioDevice(dev, p);
    pthread_mutex_unlock(&dev_mu);
}
void engine_toggle_pause(void) {
    pthread_mutex_lock(&mu);
    int p = !paused;
    pthread_mutex_unlock(&mu);
    engine_set_pause(p);
}

void engine_next(void) {
    pthread_mutex_lock(&mu);
    if (norder) {
        int cs = cur_valid ? cur.song : order[dec_pos];
        play_locked((find_pos(cs) + 1) % norder, 0, 0);
    }
    pthread_mutex_unlock(&mu);
    apply_pause();
}

void engine_prev(void) {
    pthread_mutex_lock(&mu);
    if (norder) {
        int cs = cur_valid ? cur.song : order[dec_pos];
        int p = find_pos(cs);
        double el = cur_valid ? cur.offset + (double)(rd_pos - cur.frame) / (double)out_rate : 0;
        play_locked(el > 3.0 ? p : (p - 1 + norder) % norder, 0, 0);
    }
    pthread_mutex_unlock(&mu);
    apply_pause();
}

void engine_seek(double delta) {
    pthread_mutex_lock(&mu);
    if (!cur_valid || !norder) { pthread_mutex_unlock(&mu); return; }
    double el = cur.offset + (double)(rd_pos - cur.frame) / (double)out_rate;
    double t = el + delta;
    if (t < 0) t = 0;
    if (cur.dur > 0 && t > cur.dur - 1.0) { pthread_mutex_unlock(&mu); engine_next(); return; }
    play_locked(find_pos(cur.song), t, 1);
    cur.offset = t;
    cur.frame = rd_pos;
    pthread_mutex_unlock(&mu);
}

void engine_toggle_shuffle(void) {
    pthread_mutex_lock(&mu);
    shuffle_on = !shuffle_on;
    if (norder) {
        int ds = order[dec_pos];
        norder = nbase;
        memcpy(order, base, (size_t)norder * sizeof(int));
        if (shuffle_on) {
            shuffle_order();
            int j = find_pos(ds);
            int t = order[0]; order[0] = order[j]; order[j] = t;
            dec_pos = 0;
        } else {
            dec_pos = 0;
            for (int i = 0; i < nbase; i++) if (base[i] == ds) { dec_pos = i; break; }
        }
    }
    pthread_mutex_unlock(&mu);
}

void engine_cycle_repeat(void) {
    pthread_mutex_lock(&mu);
    repeat_mode = (repeat_mode + 1) % 3;
    pthread_mutex_unlock(&mu);
}

void engine_snapshot(Snap *s) {
    pthread_mutex_lock(&mu);
    s->valid = cur_valid;
    s->song = cur.song;
    s->dur = cur.dur;
    double el = cur_valid ? cur.offset + (double)(rd_pos - cur.frame) / (double)out_rate : 0;
    if (el < 0) el = 0;
    if (cur.dur > 0 && el > cur.dur) el = cur.dur;
    s->elapsed = el;
    s->paused = paused;
    s->ended = ended;
    s->shuffle = shuffle_on;
    s->repeat = repeat_mode;
    pthread_mutex_unlock(&mu);
}

void engine_set_vis_sync(int ms) { vis_sync_ms = ms; }

int engine_peek(int16_t *out, int frames) {
    pthread_mutex_lock(&mu);
    if (!ring_buf || audio_reopening) { pthread_mutex_unlock(&mu); return 0; }
    int rate = out_rate;
    int cap = ring_cap_frames;
    int bpf = out_bytes_per_frame;
    SDL_AudioFormat fmt = out_format;

    int64_t pos = rd_pos;
    if (!paused && cb_time_us) {
        int64_t el = (now_us() - cb_time_us) * rate / 1000000;
        if (el < 0) el = 0;
        if (el > 2 * period_frames) el = 2 * period_frames;
        pos = cb_rd - 2 * period_frames + el - (int64_t)vis_sync_ms * rate / 1000;
    }
    if (pos < rd_pos - (RING_HISTORY - 1024)) pos = rd_pos - (RING_HISTORY - 1024);
    if (pos < 0) pos = 0;
    int64_t avail = wr_pos - pos;
    int n = avail < frames ? (int)avail : frames;
    if (n < 0) n = 0;

    for (int i = 0; i < n; i++) {
        int idx = (int)((pos + i) & (cap - 1));
        const uint8_t *p = ring_buf + (size_t)idx * (size_t)bpf;
        if (fmt == AUDIO_F32SYS) {
            const float *f = (const float *)p;
            float l = f[0] * 32767.f, r = f[1] * 32767.f;
            out[i * 2]     = (int16_t)(l > 32767.f ? 32767 : l < -32768.f ? -32768 : l);
            out[i * 2 + 1] = (int16_t)(r > 32767.f ? 32767 : r < -32768.f ? -32768 : r);
        } else if (fmt == AUDIO_S32SYS) {
            const int32_t *q = (const int32_t *)p;
            out[i * 2]     = (int16_t)(q[0] >> 16);
            out[i * 2 + 1] = (int16_t)(q[1] >> 16);
        } else {
            const int16_t *s = (const int16_t *)p;
            out[i * 2]     = s[0];
            out[i * 2 + 1] = s[1];
        }
    }
    pthread_mutex_unlock(&mu);
    return n;
}

void engine_reset(void) {
    pthread_mutex_lock(&mu);
    generation++;
    rd_pos = wr_pos;
    nmarks = 0;
    cur_valid = 0;
    norder = 0;
    nbase = 0;
    dec_pos = 0;
    req_pending = 0;
    paused = 1;
    ended = 0;
    dec_finished = 0;
    vu_l = 0.0f;
    vu_r = 0.0f;
    pthread_cond_broadcast(&cv_space);
    pthread_mutex_unlock(&mu);
    pthread_mutex_lock(&dev_mu);
    if (dev) SDL_PauseAudioDevice(dev, 1);
    pthread_mutex_unlock(&dev_mu);
}

void engine_resize(void) {
    pthread_mutex_lock(&mu);
    size_t n = (size_t)(g_nsongs ? g_nsongs : 1) * sizeof(int);
    order = realloc(order, n);
    base = realloc(base, n);
    pthread_mutex_unlock(&mu);
}

const char *engine_audio_info(void) { return audio_info; }

int engine_diag(char *buf, size_t sz) {
    int u = dbg_underruns, l = dbg_late, lw = dbg_lockwait;
    if (!u && !l && !lw) return 0;
    snprintf(buf, sz, "underruns=%d  late_callbacks=%d (worst %d ms)  lock_waits=%d (worst %d ms)  min_ring_fill=%d frames",
             u, l, dbg_late_max, lw, dbg_lock_max, dbg_fill_min);
    dbg_underruns = dbg_late = dbg_lockwait = 0;
    dbg_late_max = dbg_lock_max = 0;
    dbg_fill_min = 1 << 30;
    return 1;
}
