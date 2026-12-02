/*
 * Audio DSP module:
 * - 10-band 64-bit Biquad EQ with lock-free 3-slot triple-buffered parameter sets (R4)
 * - Single-pass fused EQ + smooth master/ReplayGain ramp + stereo VU RMS + soft-clip (P5)
 * - Resettable AudioDspState encapsulated cleanly for engine_reset() / device reopen
 * - ReplayGain / R128 tag parser
 */
#define _GNU_SOURCE
#include "engine_internal.h"
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const double EQ_FREQ[EQ_BANDS] = {
    31.0, 62.0, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0
};

typedef struct {
    double b0, b1, b2, a1, a2;
} Biquad;

typedef struct {
    int    n_active;
    int    rate;
    double pre;
    int    band_idx[EQ_BANDS];
    Biquad active_bq[EQ_BANDS];
} EqSet;

/* R4: 3-slot triple-buffered EQ parameter sets so rapid UI updates can never
 * overwrite the slot currently being read by audio_cb(). */
static EqSet           eq_sets[3];
static int             eq_pub_idx = 0;   /* atomic: latest published slot [0..2] */
static int             eq_cb_idx = -1;   /* atomic: slot currently read by audio_cb, or -1 */
static int             eq_z_reset = 0;   /* atomic: request Biquad delay-line zeroing */
static int             dsp_reset_req = 0;/* atomic: request full AudioDspState reset */
static pthread_mutex_t eq_mu = PTHREAD_MUTEX_INITIALIZER;
static float           eq_gain[EQ_BANDS];

/* Audio-thread-owned DSP state (reset via dsp_reset_req or dsp_init) */
static AudioDspState   dsp_st;

/* Control & telemetry atomics */
static int             vu_enabled_flag = 1;
static int             vu_dyn_reset_flag = 1;
static float           vu_l = 0.0f;
static float           vu_r = 0.0f;
static float           master_gain = 1.0f;
static int             eq_bypass = 0;
static int             rg_mode_val = RG_OFF;

static void dsp_state_zero_internal(void) {
    dsp_st.eq_mix = 0.0;
    dsp_st.eq_pre_cur = 1.0;
    dsp_st.prev_gain = 1.0f;
    dsp_st.sm_l = 0.0f;
    dsp_st.sm_r = 0.0f;
    dsp_st.dyn_floor_db = -38.0f;
    dsp_st.dyn_peak_db = -14.0f;
    memset(dsp_st.eq_z, 0, sizeof(dsp_st.eq_z));
}

void dsp_init(void) {
    dsp_state_zero_internal();
    memset(eq_sets, 0, sizeof(eq_sets));
    for (int i = 0; i < 3; i++) {
        eq_sets[i].rate = DEFAULT_OUT_RATE;
        eq_sets[i].pre = 1.0;
    }
    __atomic_store_n(&eq_pub_idx, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&eq_cb_idx, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&eq_z_reset, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&dsp_reset_req, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&vu_dyn_reset_flag, 1, __ATOMIC_RELEASE);
    float z = 0.0f;
    __atomic_store(&vu_l, &z, __ATOMIC_RELAXED);
    __atomic_store(&vu_r, &z, __ATOMIC_RELAXED);
}

void dsp_reset_state(void) {
    __atomic_store_n(&dsp_reset_req, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&vu_dyn_reset_flag, 1, __ATOMIC_RELEASE);
    float z = 0.0f;
    __atomic_store(&vu_l, &z, __ATOMIC_RELAXED);
    __atomic_store(&vu_r, &z, __ATOMIC_RELAXED);
}

void dsp_reset_vu_dyn(void) {
    __atomic_store_n(&vu_dyn_reset_flag, 1, __ATOMIC_RELEASE);
}

void dsp_clear_vu(void) {
    float z = 0.0f;
    __atomic_store(&vu_l, &z, __ATOMIC_RELAXED);
    __atomic_store(&vu_r, &z, __ATOMIC_RELAXED);
}

static void eq_rebuild_for_rate_locked(int rate) {
    if (rate < 8000) rate = DEFAULT_OUT_RATE;
    int cur = __atomic_load_n(&eq_pub_idx, __ATOMIC_RELAXED);
    int busy = __atomic_load_n(&eq_cb_idx, __ATOMIC_ACQUIRE);
    int next = 0;
    while (next == cur || next == busy) next++;

    EqSet *e = &eq_sets[next];
    double maxg = 0.0;
    int na = 0;
    for (int k = 0; k < EQ_BANDS; k++) {
        double g = (double)eq_gain[k];
        double freq = EQ_FREQ[k];
        if (freq >= (double)rate * 0.45) continue;
        if (fabs(g) < 0.05) continue;
        if (g > maxg) maxg = g;
        double A = pow(10.0, g / 40.0);
        double w0 = 2.0 * M_PI * freq / (double)rate;
        double al = sin(w0) / (2.0 * 1.41);
        double c = cos(w0);
        double a0 = 1.0 + al / A;
        e->band_idx[na] = k;
        e->active_bq[na].b0 = (1.0 + al * A) / a0;
        e->active_bq[na].b1 = -2.0 * c / a0;
        e->active_bq[na].b2 = (1.0 - al * A) / a0;
        e->active_bq[na].a1 = -2.0 * c / a0;
        e->active_bq[na].a2 = (1.0 - al / A) / a0;
        na++;
    }
    e->n_active = na;
    e->rate = rate;
    e->pre = pow(10.0, -maxg / 20.0);
    __atomic_store_n(&eq_pub_idx, next, __ATOMIC_RELEASE);
}

void dsp_eq_rebuild_for_rate(int rate) {
    pthread_mutex_lock(&eq_mu);
    eq_rebuild_for_rate_locked(rate);
    pthread_mutex_unlock(&eq_mu);
}

/* ---- Public EQ / Gain / VU / ReplayGain API ---- */

void engine_eq_set(int band, float db) {
    if (band < 0 || band >= EQ_BANDS) return;
    pthread_mutex_lock(&eq_mu);
    eq_gain[band] = db < -12.f ? -12.f : db > 12.f ? 12.f : db;
    int rate = __atomic_load_n(&g_eng.out_rate, __ATOMIC_RELAXED);
    eq_rebuild_for_rate_locked(rate);
    pthread_mutex_unlock(&eq_mu);
}

float engine_eq_get(int band) {
    if (band < 0 || band >= EQ_BANDS) return 0.f;
    pthread_mutex_lock(&eq_mu);
    float v = eq_gain[band];
    pthread_mutex_unlock(&eq_mu);
    return v;
}

void engine_eq_reset(void) {
    pthread_mutex_lock(&eq_mu);
    for (int k = 0; k < EQ_BANDS; k++) eq_gain[k] = 0.f;
    __atomic_store_n(&eq_z_reset, 1, __ATOMIC_RELEASE);
    int rate = __atomic_load_n(&g_eng.out_rate, __ATOMIC_RELAXED);
    eq_rebuild_for_rate_locked(rate);
    pthread_mutex_unlock(&eq_mu);
}

void engine_set_eq_bypass(int bypass) {
    __atomic_store_n(&eq_bypass, bypass ? 1 : 0, __ATOMIC_RELAXED);
}

int engine_get_eq_bypass(void) {
    return __atomic_load_n(&eq_bypass, __ATOMIC_RELAXED) ? 1 : 0;
}

int engine_has_active_eq(void) {
    pthread_mutex_lock(&eq_mu);
    int active = 0;
    for (int k = 0; k < EQ_BANDS; k++) {
        if (fabsf(eq_gain[k]) >= 0.05f) { active = 1; break; }
    }
    pthread_mutex_unlock(&eq_mu);
    return active;
}

void engine_set_master_gain(float gain) {
    if (gain < 0.0f) gain = 0.0f;
    if (gain > 1.0f) gain = 1.0f;
    __atomic_store(&master_gain, &gain, __ATOMIC_RELAXED);
}

float dsp_get_master_gain(void) {
    float g;
    __atomic_load(&master_gain, &g, __ATOMIC_RELAXED);
    return g;
}

void engine_set_vu_enabled(int enabled) {
    __atomic_store_n(&vu_enabled_flag, enabled ? 1 : 0, __ATOMIC_RELAXED);
}

int dsp_is_vu_enabled(void) {
    return __atomic_load_n(&vu_enabled_flag, __ATOMIC_RELAXED);
}

void engine_get_vu(float *out_l, float *out_r) {
    if (out_l) __atomic_load(&vu_l, out_l, __ATOMIC_RELAXED);
    if (out_r) __atomic_load(&vu_r, out_r, __ATOMIC_RELAXED);
}

void engine_set_replaygain_mode(ReplayGainMode mode) {
    if ((int)mode < 0 || mode >= RG_COUNT) mode = RG_OFF;
    __atomic_store_n(&rg_mode_val, (int)mode, __ATOMIC_RELAXED);
}

ReplayGainMode engine_get_replaygain_mode(void) {
    return (ReplayGainMode)__atomic_load_n(&rg_mode_val, __ATOMIC_RELAXED);
}

/* ---- P5: Single-pass fused DSP block processor ---- */

static inline double dsp_soft_clip(double x) {
    if (x > 0.96) {
        double d = (x - 0.96) / 0.04;
        return 0.96 + 0.04 * (d / (1.0 + d));
    }
    if (x < -0.96) {
        double d = (-0.96 - x) / 0.04;
        return -0.96 - 0.04 * (d / (1.0 + d));
    }
    return x;
}

static inline double dsp_eq_sample_64(const EqSet *e, int c, double x, double pre) {
    x *= pre;
    int na = e->n_active;
    for (int k = 0; k < na; k++) {
        const Biquad *q = &e->active_bq[k];
        double *z = dsp_st.eq_z[c][e->band_idx[k]];
        double y = q->b0 * x + z[0];
        z[0] = q->b1 * x - q->a1 * y + z[1];
        z[1] = q->b2 * x - q->a2 * y;
        x = y;
    }
    return x;
}

/* fmt_kind: 0 = F32SYS, 1 = S32SYS, 2 = S16SYS
 * eq_mode : 0 = off,    1 = steady, 2 = ramping
 * Constant-folded by GCC -O2 into branch-free inner loops. */
static inline void dsp_fused_loop(uint8_t *stream, int frames, int fmt_kind,
                                  const EqSet *e, int eq_mode,
                                  double target_mix, double target_pre,
                                  double mix_step, double pre_step,
                                  int gain_active, double g_cur, double g_step,
                                  int vu_on, double *out_sl, double *out_sr) {
    double sl = 0.0, sr = 0.0;
    const double inv_s32 = 1.0 / 2147483648.0;
    const double inv_s16 = 1.0 / 32768.0;
    float   *sf = (float *)stream;
    int32_t *si = (int32_t *)stream;
    int16_t *ss = (int16_t *)stream;
    double steady_pre = dsp_st.eq_pre_cur;

    for (int i = 0; i < frames; i++) {
        double dl, dr;
        if (fmt_kind == 0) {
            dl = (double)sf[i * 2];
            dr = (double)sf[i * 2 + 1];
        } else if (fmt_kind == 1) {
            dl = (double)si[i * 2] * inv_s32;
            dr = (double)si[i * 2 + 1] * inv_s32;
        } else {
            dl = (double)ss[i * 2] * inv_s16;
            dr = (double)ss[i * 2 + 1] * inv_s16;
        }

        if (eq_mode == 1) {
            dl = dsp_eq_sample_64(e, 0, dl, steady_pre);
            dr = dsp_eq_sample_64(e, 1, dr, steady_pre);
        } else if (eq_mode == 2) {
            if (dsp_st.eq_mix < target_mix) {
                dsp_st.eq_mix += mix_step;
                if (dsp_st.eq_mix > target_mix) dsp_st.eq_mix = target_mix;
            } else if (dsp_st.eq_mix > target_mix) {
                dsp_st.eq_mix -= mix_step;
                if (dsp_st.eq_mix < target_mix) dsp_st.eq_mix = target_mix;
            }
            double dp = target_pre - dsp_st.eq_pre_cur;
            if (fabs(dp) <= pre_step) dsp_st.eq_pre_cur = target_pre;
            else dsp_st.eq_pre_cur += (dp > 0.0 ? pre_step : -pre_step);

            double wl = dsp_eq_sample_64(e, 0, dl, dsp_st.eq_pre_cur);
            double wr = dsp_eq_sample_64(e, 1, dr, dsp_st.eq_pre_cur);
            dl = dl + (wl - dl) * dsp_st.eq_mix;
            dr = dr + (wr - dr) * dsp_st.eq_mix;
        }

        if (gain_active) {
            dl *= g_cur;
            dr *= g_cur;
            g_cur += g_step;
        }

        dl = dsp_soft_clip(dl);
        dr = dsp_soft_clip(dr);

        if (vu_on) {
            sl += dl * dl;
            sr += dr * dr;
        }

        if (fmt_kind == 0) {
            sf[i * 2]     = (float)dl;
            sf[i * 2 + 1] = (float)dr;
        } else if (fmt_kind == 1) {
            double vl = dl * 2147483647.0;
            double vr = dr * 2147483647.0;
            si[i * 2]     = (int32_t)(vl > 2147483647.0 ? 2147483647 : vl < -2147483648.0 ? (-2147483647 - 1) : vl);
            si[i * 2 + 1] = (int32_t)(vr > 2147483647.0 ? 2147483647 : vr < -2147483648.0 ? (-2147483647 - 1) : vr);
        } else {
            double vl = dl * 32767.0;
            double vr = dr * 32767.0;
            ss[i * 2]     = (int16_t)(vl > 32767.0 ? 32767 : vl < -32768.0 ? -32768 : vl);
            ss[i * 2 + 1] = (int16_t)(vr > 32767.0 ? 32767 : vr < -32768.0 ? -32768 : vr);
        }
    }
    *out_sl = sl;
    *out_sr = sr;
}

static void dsp_vu_only_scan(const uint8_t *stream, int frames, SDL_AudioFormat fmt,
                             double *out_sl, double *out_sr) {
    double sl = 0.0, sr = 0.0;
    if (fmt == AUDIO_F32SYS) {
        const float *f = (const float *)stream;
        for (int i = 0; i < frames; i++) {
            double fl = (double)f[i * 2], fr = (double)f[i * 2 + 1];
            sl += fl * fl; sr += fr * fr;
        }
    } else if (fmt == AUDIO_S32SYS) {
        const int32_t *q = (const int32_t *)stream;
        const double inv = 1.0 / 2147483648.0;
        for (int i = 0; i < frames; i++) {
            double fl = (double)q[i * 2] * inv, fr = (double)q[i * 2 + 1] * inv;
            sl += fl * fl; sr += fr * fr;
        }
    } else {
        const int16_t *s = (const int16_t *)stream;
        const double inv = 1.0 / 32768.0;
        for (int i = 0; i < frames; i++) {
            double fl = (double)s[i * 2] * inv, fr = (double)s[i * 2 + 1] * inv;
            sl += fl * fl; sr += fr * fr;
        }
    }
    *out_sl = sl;
    *out_sr = sr;
}

void dsp_process_block(uint8_t *stream, int frames, SDL_AudioFormat fmt,
                       float target_gain, int vu_enabled) {
    if (__atomic_exchange_n(&dsp_reset_req, 0, __ATOMIC_ACQUIRE)) {
        dsp_state_zero_internal();
    }
    if (__atomic_exchange_n(&eq_z_reset, 0, __ATOMIC_ACQUIRE)) {
        memset(dsp_st.eq_z, 0, sizeof(dsp_st.eq_z));
    }

    if (target_gain < 0.0f) target_gain = 0.0f;
    if (target_gain > 3.0f) target_gain = 3.0f;

    /* Acquire active EQ parameter slot from 3-slot triple buffer */
    int idx = __atomic_load_n(&eq_pub_idx, __ATOMIC_ACQUIRE);
    __atomic_store_n(&eq_cb_idx, idx, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    idx = __atomic_load_n(&eq_pub_idx, __ATOMIC_ACQUIRE);
    __atomic_store_n(&eq_cb_idx, idx, __ATOMIC_RELEASE);
    const EqSet *e = &eq_sets[idx];

    int bypass = __atomic_load_n(&eq_bypass, __ATOMIC_RELAXED);
    int eq_target_on = (!bypass && e->n_active > 0) ? 1 : 0;
    double target_mix = eq_target_on ? 1.0 : 0.0;
    double target_pre = eq_target_on ? e->pre : 1.0;

    int eq_mode = 0;
    if (!eq_target_on && dsp_st.eq_mix <= 1e-4) {
        dsp_st.eq_mix = 0.0;
        dsp_st.eq_pre_cur = 1.0;
        eq_mode = 0;
    } else if (eq_target_on && dsp_st.eq_mix >= 1.0 - 1e-6 &&
               fabs(dsp_st.eq_pre_cur - target_pre) < 1e-6) {
        eq_mode = 1; /* steady fast path */
    } else {
        eq_mode = 2; /* ramping slow path */
    }

    int rate = e->rate > 0 ? e->rate : __atomic_load_n(&g_eng.out_rate, __ATOMIC_RELAXED);
    if (rate < 8000) rate = DEFAULT_OUT_RATE;
    int ramp_n = rate * 8 / 1000;
    if (ramp_n < 16) ramp_n = 16;
    double mix_step = 1.0 / (double)ramp_n;
    double pre_step = 1.0 / (double)ramp_n;

    float g0 = dsp_st.prev_gain;
    int gain_active = (fabsf(target_gain - 1.0f) > 0.0005f || fabsf(g0 - 1.0f) > 0.0005f);
    double g_step = (frames > 0) ? ((double)target_gain - (double)g0) / (double)frames : 0.0;

    double sl = 0.0, sr = 0.0;
    if (frames > 0) {
        if (eq_mode == 0 && !gain_active) {
            if (vu_enabled) {
                dsp_vu_only_scan(stream, frames, fmt, &sl, &sr);
            }
        } else {
            int fmt_kind = (fmt == AUDIO_F32SYS) ? 0 : (fmt == AUDIO_S32SYS) ? 1 : 2;
            if (fmt_kind == 0) {
                if (eq_mode == 1) {
                    dsp_fused_loop(stream, frames, 0, e, 1, target_mix, target_pre,
                                   mix_step, pre_step, gain_active, (double)g0, g_step,
                                   vu_enabled, &sl, &sr);
                } else if (eq_mode == 2) {
                    dsp_fused_loop(stream, frames, 0, e, 2, target_mix, target_pre,
                                   mix_step, pre_step, gain_active, (double)g0, g_step,
                                   vu_enabled, &sl, &sr);
                } else {
                    dsp_fused_loop(stream, frames, 0, e, 0, target_mix, target_pre,
                                   mix_step, pre_step, gain_active, (double)g0, g_step,
                                   vu_enabled, &sl, &sr);
                }
            } else if (fmt_kind == 1) {
                if (eq_mode == 1) {
                    dsp_fused_loop(stream, frames, 1, e, 1, target_mix, target_pre,
                                   mix_step, pre_step, gain_active, (double)g0, g_step,
                                   vu_enabled, &sl, &sr);
                } else if (eq_mode == 2) {
                    dsp_fused_loop(stream, frames, 1, e, 2, target_mix, target_pre,
                                   mix_step, pre_step, gain_active, (double)g0, g_step,
                                   vu_enabled, &sl, &sr);
                } else {
                    dsp_fused_loop(stream, frames, 1, e, 0, target_mix, target_pre,
                                   mix_step, pre_step, gain_active, (double)g0, g_step,
                                   vu_enabled, &sl, &sr);
                }
            } else {
                if (eq_mode == 1) {
                    dsp_fused_loop(stream, frames, 2, e, 1, target_mix, target_pre,
                                   mix_step, pre_step, gain_active, (double)g0, g_step,
                                   vu_enabled, &sl, &sr);
                } else if (eq_mode == 2) {
                    dsp_fused_loop(stream, frames, 2, e, 2, target_mix, target_pre,
                                   mix_step, pre_step, gain_active, (double)g0, g_step,
                                   vu_enabled, &sl, &sr);
                } else {
                    dsp_fused_loop(stream, frames, 2, e, 0, target_mix, target_pre,
                                   mix_step, pre_step, gain_active, (double)g0, g_step,
                                   vu_enabled, &sl, &sr);
                }
            }

            /* End-of-block denormal flush (|z| < 1e-18) */
            if (eq_mode != 0) {
                int na = e->n_active;
                for (int c = 0; c < 2; c++) {
                    for (int k = 0; k < na; k++) {
                        int b = e->band_idx[k];
                        if (fabs(dsp_st.eq_z[c][b][0]) < 1e-18) dsp_st.eq_z[c][b][0] = 0.0;
                        if (fabs(dsp_st.eq_z[c][b][1]) < 1e-18) dsp_st.eq_z[c][b][1] = 0.0;
                    }
                }
            }
        }
    }

    __atomic_store_n(&eq_cb_idx, -1, __ATOMIC_RELEASE);
    dsp_st.prev_gain = target_gain;

    /* Adaptive loudness / dynamic-range stereo VU for RGB LED reactivity */
    if (!vu_enabled) {
        dsp_st.sm_l = 0.0f;
        dsp_st.sm_r = 0.0f;
        float z = 0.0f;
        __atomic_store(&vu_l, &z, __ATOMIC_RELAXED);
        __atomic_store(&vu_r, &z, __ATOMIC_RELAXED);
        return;
    }

    if (__atomic_exchange_n(&vu_dyn_reset_flag, 0, __ATOMIC_ACQUIRE)) {
        dsp_st.dyn_floor_db = -38.0f;
        dsp_st.dyn_peak_db = -14.0f;
    }

    float tgt_l = 0.0f, tgt_r = 0.0f;
    if (frames > 0) {
        float rl = sqrtf((float)(sl / (double)frames));
        float rr = sqrtf((float)(sr / (double)frames));
        float db_l = 20.0f * log10f(rl + 1e-5f);
        float db_r = 20.0f * log10f(rr + 1e-5f);
        float db_mid = 0.5f * (db_l + db_r);

        if (db_mid > -56.0f) {
            if (db_mid > dsp_st.dyn_peak_db) dsp_st.dyn_peak_db += (db_mid - dsp_st.dyn_peak_db) * 0.25f;
            else dsp_st.dyn_peak_db -= 0.03f;
            if (db_mid < dsp_st.dyn_floor_db) dsp_st.dyn_floor_db += (db_mid - dsp_st.dyn_floor_db) * 0.08f;
            else dsp_st.dyn_floor_db += (db_mid - dsp_st.dyn_floor_db) * 0.008f;

            if (dsp_st.dyn_peak_db > -0.5f)  dsp_st.dyn_peak_db = -0.5f;
            if (dsp_st.dyn_peak_db < -40.0f) dsp_st.dyn_peak_db = -40.0f;
            if (dsp_st.dyn_floor_db < -60.0f) dsp_st.dyn_floor_db = -60.0f;
            if (dsp_st.dyn_floor_db > dsp_st.dyn_peak_db - 6.0f) dsp_st.dyn_floor_db = dsp_st.dyn_peak_db - 6.0f;

            float span = dsp_st.dyn_peak_db - dsp_st.dyn_floor_db;
            if (span < 7.0f)  span = 7.0f;
            if (span > 28.0f) span = 28.0f;
            float floor_use = dsp_st.dyn_peak_db - span;

            tgt_l = (db_l - floor_use) / span;
            tgt_r = (db_r - floor_use) / span;
            if (tgt_l < 0.0f) tgt_l = 0.0f; else if (tgt_l > 1.0f) tgt_l = 1.0f;
            if (tgt_r < 0.0f) tgt_r = 0.0f; else if (tgt_r > 1.0f) tgt_r = 1.0f;
        }
    }

    dsp_st.sm_l = (tgt_l > dsp_st.sm_l) ? (dsp_st.sm_l * 0.15f + tgt_l * 0.85f) : (dsp_st.sm_l * 0.62f + tgt_l * 0.38f);
    dsp_st.sm_r = (tgt_r > dsp_st.sm_r) ? (dsp_st.sm_r * 0.15f + tgt_r * 0.85f) : (dsp_st.sm_r * 0.62f + tgt_r * 0.38f);
    if (dsp_st.sm_l < 0.002f) dsp_st.sm_l = 0.0f;
    if (dsp_st.sm_r < 0.002f) dsp_st.sm_r = 0.0f;
    __atomic_store(&vu_l, &dsp_st.sm_l, __ATOMIC_RELAXED);
    __atomic_store(&vu_r, &dsp_st.sm_r, __ATOMIC_RELAXED);
}

/* ---- ReplayGain / R128 tag parser ---- */

static const char *av_tag_lookup(AVFormatContext *fc, AVStream *st, const char *key) {
    AVDictionaryEntry *e = av_dict_get(fc->metadata, key, NULL, 0);
    if (e && e->value && e->value[0]) return e->value;
    if (st) {
        e = av_dict_get(st->metadata, key, NULL, 0);
        if (e && e->value && e->value[0]) return e->value;
    }
    return NULL;
}

static float rg_db_to_linear(float db, float peak) {
    if (db < -24.0f) db = -24.0f;
    if (db > 12.0f) db = 12.0f;
    float g = powf(10.0f, db / 20.0f);
    if (peak > 0.01f && g * peak > 1.0f) g = 1.0f / peak;
    if (g < 0.1f) g = 0.1f;
    if (g > 3.0f) g = 3.0f;
    return g;
}

void dsp_parse_replaygain_tags(struct AVFormatContext *fc, struct AVStream *st,
                               float *out_track, float *out_album) {
    *out_track = 1.0f;
    *out_album = 1.0f;
    if (!fc) return;
    const char *tg = av_tag_lookup(fc, st, "REPLAYGAIN_TRACK_GAIN");
    const char *tp = av_tag_lookup(fc, st, "REPLAYGAIN_TRACK_PEAK");
    const char *ag = av_tag_lookup(fc, st, "REPLAYGAIN_ALBUM_GAIN");
    const char *ap = av_tag_lookup(fc, st, "REPLAYGAIN_ALBUM_PEAK");
    float tpeak = tp ? (float)atof(tp) : 0.0f;
    float apeak = ap ? (float)atof(ap) : 0.0f;
    if (tg) {
        *out_track = rg_db_to_linear((float)atof(tg), tpeak);
    } else {
        const char *r128t = av_tag_lookup(fc, st, "R128_TRACK_GAIN");
        if (r128t) *out_track = rg_db_to_linear((float)atof(r128t) / 256.0f + 5.0f, 0.0f);
    }
    if (ag) {
        *out_album = rg_db_to_linear((float)atof(ag), apeak);
    } else {
        const char *r128a = av_tag_lookup(fc, st, "R128_ALBUM_GAIN");
        if (r128a) *out_album = rg_db_to_linear((float)atof(r128a) / 256.0f + 5.0f, 0.0f);
        else *out_album = *out_track;
    }
}
