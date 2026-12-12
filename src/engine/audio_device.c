/*
 * SDL audio device management, native USB DAC sample-rate selection,
 * serialized AUDIODEV environment handling, and runtime reconfiguration.
 */
#define _GNU_SOURCE
#include "engine_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int device_select_target_rate(int src_rate, const EngineAudioConfig *cfg) {
    if (!cfg || !cfg->use_usb || cfg->num_supported_rates <= 0) {
        return DEFAULT_OUT_RATE;
    }
    if (!cfg->native_rate || src_rate <= 0) {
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

/* Serialize AUDIODEV mutation under g_eng.env_mu and restore/unset immediately
 * after SDL_OpenAudioDevice() so process environment stays clean. */
static SDL_AudioDeviceID open_sdl_with_audiodev(const char *audiodev,
                                                const SDL_AudioSpec *want,
                                                SDL_AudioSpec *have,
                                                int allowed_changes) {
    pthread_mutex_lock(&g_eng.env_mu);
    const char *prev = getenv("AUDIODEV");
    char saved[128];
    int had_prev = 0;
    if (prev) {
        snprintf(saved, sizeof(saved), "%s", prev);
        had_prev = 1;
    }

    if (audiodev) {
        setenv("AUDIODEV", audiodev, 1);
    } else {
        unsetenv("AUDIODEV");
    }

    SDL_AudioDeviceID opened = SDL_OpenAudioDevice(NULL, 0, want, have, allowed_changes);

    if (had_prev) {
        setenv("AUDIODEV", saved, 1);
    } else {
        unsetenv("AUDIODEV");
    }
    pthread_mutex_unlock(&g_eng.env_mu);
    return opened;
}

typedef struct {
    const char     *dev;
    SDL_AudioFormat fmt;
    int             allow_changes;
    int             hw_bits;
    int             direct_hw;
} OpenCand;

/* g_eng.dev_mu MUST be held; g_eng.mu MUST NOT be held */
int device_open_sdl_locked(const EngineAudioConfig *cfg, int target_rate, int start_paused) {
    if (g_eng.dev) {
        SDL_CloseAudioDevice(g_eng.dev);
        g_eng.dev = 0;
    }

    int use_usb = (cfg && cfg->use_usb && cfg->card_index >= 1);
    int rate = (target_rate >= 8000 && target_rate <= 384000) ? target_rate : DEFAULT_OUT_RATE;
    uint16_t want_samples = (rate >= 352800) ? 16384 : (rate >= 88200) ? 8192 : 4096;

    char dev_plug[32], dev_hw[32];
    OpenCand cands[6];
    int ncands = 0;
    if (use_usb) {
        snprintf(dev_hw, sizeof(dev_hw), "hw:%d,0", cfg->card_index);
        snprintf(dev_plug, sizeof(dev_plug), "plughw:%d,0", cfg->card_index);
        unsigned int mask = cfg->dac_fmt_mask;
        if (mask == 0u) {
            mask = ENGINE_DAC_FMT_S32 | ENGINE_DAC_FMT_S24 | ENGINE_DAC_FMT_S16;
        }
        if (cfg->hi_res_32bit) {
            /* Prefer direct hw:N,0 S32_LE to bypass ALSA plug and keep usbeq sfmt==dfmt */
            if (mask & ENGINE_DAC_FMT_S32) {
                cands[ncands++] = (OpenCand){ dev_hw, AUDIO_S32SYS, SDL_AUDIO_ALLOW_FORMAT_CHANGE, 32, 1 };
            }
            /* S24_3LE-only DAC: pack upper 24 bits via S32_LE over plughw (no F32 conversion) */
            if (mask & ENGINE_DAC_FMT_S24) {
                cands[ncands++] = (OpenCand){ dev_plug, AUDIO_S32SYS, 0, 24, 0 };
            }
            /* Catch-all S32 over plughw if direct hw:N,0 failed */
            cands[ncands++] = (OpenCand){ dev_plug, AUDIO_S32SYS, 0, 32, 0 };
            if (mask & ENGINE_DAC_FMT_S16) {
                cands[ncands++] = (OpenCand){ dev_hw, AUDIO_S16SYS, SDL_AUDIO_ALLOW_FORMAT_CHANGE, 16, 1 };
            }
            cands[ncands++] = (OpenCand){ dev_plug, AUDIO_S16SYS, 0, 16, 0 };
        } else {
            cands[ncands++] = (OpenCand){ dev_hw, AUDIO_S16SYS, SDL_AUDIO_ALLOW_FORMAT_CHANGE, 16, 1 };
            cands[ncands++] = (OpenCand){ dev_plug, AUDIO_S16SYS, 0, 16, 0 };
        }
    } else {
        cands[ncands++] = (OpenCand){ NULL, AUDIO_S16SYS, 0, 16, 0 };
    }

    SDL_AudioDeviceID opened = 0;
    SDL_AudioSpec have;
    SDL_zero(have);
    const char *used_dev = "default";
    int hw_bits = 16;
    int direct_hw = 0;

    for (int ci = 0; ci < ncands && !opened; ci++) {
        SDL_AudioSpec want;
        SDL_zero(want);
        want.freq = rate;
        want.format = cands[ci].fmt;
        want.channels = 2;
        want.samples = want_samples;
        want.callback = engine_audio_cb;
        SDL_AudioDeviceID id = open_sdl_with_audiodev(cands[ci].dev, &want, &have, cands[ci].allow_changes);
        if (!id) continue;
        /* When probing direct hw:N,0 with ALLOW_FORMAT_CHANGE, reject silent downgrade */
        if (cands[ci].allow_changes && have.format != cands[ci].fmt) {
            SDL_CloseAudioDevice(id);
            continue;
        }
        opened = id;
        used_dev = cands[ci].dev ? cands[ci].dev : "default";
        hw_bits = cands[ci].hw_bits;
        direct_hw = cands[ci].direct_hw;
    }

    if (!opened && use_usb) {
        used_dev = "default";
        hw_bits = 16;
        direct_hw = 0;
        SDL_AudioSpec want;
        SDL_zero(want);
        want.freq = DEFAULT_OUT_RATE;
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 4096;
        want.callback = engine_audio_cb;
        opened = open_sdl_with_audiodev(NULL, &want, &have, 0);
        use_usb = 0;
    }

    if (!opened) return -1;

    int bpf = (have.format == AUDIO_F32SYS || have.format == AUDIO_S32SYS) ? 8 : 4;
    int new_rate = have.freq > 0 ? have.freq : DEFAULT_OUT_RATE;
    int need_cb_frames = (have.samples > 16384) ? (int)have.samples : 16384;
    if (need_cb_frames > g_eng.cb_f32_cap) {
        float *nb = realloc(g_eng.cb_f32_buf, (size_t)need_cb_frames * (size_t)RING_BPF);
        if (!nb) {
            SDL_CloseAudioDevice(opened);
            return -1;
        }
        g_eng.cb_f32_buf = nb;
        g_eng.cb_f32_cap = need_cb_frames;
    }

    pthread_mutex_lock(&g_eng.mu);
    if (g_eng.cur_valid && g_eng.out_rate > 0) {
        double el = g_eng.cur.offset + (double)(g_eng.rd_pos - g_eng.cur.frame) / (double)g_eng.out_rate;
        if (el < 0.0) el = 0.0;
        if (g_eng.cur.dur > 0.0 && el > g_eng.cur.dur) el = g_eng.cur.dur;
        g_eng.cur.offset = el;
        g_eng.cur.frame = 0;
    }
    __atomic_store_n(&g_eng.out_rate, new_rate, __ATOMIC_RELEASE);
    g_eng.out_format = have.format;
    g_eng.out_bytes_per_frame = bpf;
    g_eng.out_hw_bits = hw_bits;
    g_eng.out_direct_hw = direct_hw;
    g_eng.ring_cap_frames = RING_CAP_FRAMES;
    g_eng.ring_wake_low = (new_rate >= 176400) ? (RING_CAP_FRAMES / 2) : (RING_CAP_FRAMES / 4);
    if (have.samples > 0) g_eng.period_frames = have.samples;
    if (!use_usb) g_eng.audio_cfg.use_usb = 0;
    g_eng.rd_pos = g_eng.wr_pos = 0;
    g_eng.nmarks = 0;
    g_eng.cb_time_us = 0;
    g_eng.cb_rd = 0;
    g_eng.dbg_grace = 12;
    pthread_mutex_unlock(&g_eng.mu);

    dsp_reset_state();
    dsp_eq_rebuild_for_rate(new_rate);

    g_eng.dev = opened;
    SDL_PauseAudioDevice(g_eng.dev, start_paused ? 1 : 0);
    snprintf(g_eng.audio_info, sizeof(g_eng.audio_info),
             "SDL driver=%s dev=%s direct=%d usb=%d freq=%d samples=%d ch=%d fmt=0x%x hw_bits=%d",
             SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?",
             used_dev, direct_hw, use_usb, have.freq, have.samples, have.channels,
             (unsigned)have.format, hw_bits);
    return 0;
}

void engine_reconfigure_audio(const EngineAudioConfig *cfg, int force_pause) {
    Snap sn_before;
    engine_snapshot(&sn_before);

    pthread_mutex_lock(&g_eng.mu);
    int was_valid = g_eng.cur_valid && !g_eng.ended && g_eng.norder > 0;
    int resume_song = g_eng.cur_valid ? g_eng.cur.song : -1;
    int src_rate = g_eng.cur_valid ? g_eng.cur.src_rate : 0;
    int want_pause = force_pause ? 1 : g_eng.paused;

    __atomic_store_n(&g_eng.audio_reopening, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_eng.generation, g_eng.generation + 1, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&g_eng.cv_space);
    pthread_cond_broadcast(&g_eng.cv_cmd);
    while (g_eng.dec_busy) {
        pthread_cond_wait(&g_eng.cv_dec_idle, &g_eng.mu);
    }
    if (cfg) g_eng.audio_cfg = *cfg;
    else memset(&g_eng.audio_cfg, 0, sizeof(g_eng.audio_cfg));
    EngineAudioConfig local_cfg = g_eng.audio_cfg;
    if (force_pause) g_eng.paused = 1;
    pthread_mutex_unlock(&g_eng.mu);

    int target_rate = device_select_target_rate(src_rate, &local_cfg);

    pthread_mutex_lock(&g_eng.dev_mu);
    device_open_sdl_locked(&local_cfg, target_rate, want_pause);
    pthread_mutex_unlock(&g_eng.dev_mu);

    pthread_mutex_lock(&g_eng.mu);
    __atomic_store_n(&g_eng.audio_reopening, 0, __ATOMIC_RELEASE);
    if (was_valid && resume_song >= 0) {
        int p = engine_find_pos_locked(resume_song);
        engine_play_locked(p, sn_before.elapsed, 1);
        g_eng.paused = want_pause;
        g_eng.cur.offset = sn_before.elapsed;
        g_eng.cur.frame = g_eng.rd_pos;
    } else {
        pthread_cond_broadcast(&g_eng.cv_cmd);
    }
    pthread_mutex_unlock(&g_eng.mu);

    engine_apply_pause();
}

void engine_get_audio_info(EngineAudioInfo *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    pthread_mutex_lock(&g_eng.mu);
    out->using_usb = (g_eng.audio_cfg.use_usb && g_eng.audio_cfg.card_index >= 1) ? 1 : 0;
    out->card_index = out->using_usb ? g_eng.audio_cfg.card_index : 0;
    out->sample_rate = g_eng.out_rate;
    out->bit_depth = (g_eng.out_format == AUDIO_F32SYS || g_eng.out_format == AUDIO_S32SYS) ? 32 : 16;
    out->hw_bit_depth = g_eng.out_hw_bits > 0 ? g_eng.out_hw_bits : out->bit_depth;
    out->direct_hw = g_eng.out_direct_hw;
    out->is_float = (g_eng.out_format == AUDIO_F32SYS) ? 1 : 0;
    out->playing_valid = (g_eng.cur_valid && !g_eng.ended) ? 1 : 0;
    if (g_eng.cur_valid) {
        out->src_sample_rate = g_eng.cur.src_rate;
        out->src_bit_depth = g_eng.cur.src_bits;
        out->src_channels = g_eng.cur.src_ch;
        out->src_bitrate_kbps = g_eng.cur.src_kbps;
        snprintf(out->src_codec, sizeof(out->src_codec), "%s", g_eng.cur.src_codec);
    }
    pthread_mutex_unlock(&g_eng.mu);
}

const char *engine_audio_info(void) {
    return g_eng.audio_info;
}
