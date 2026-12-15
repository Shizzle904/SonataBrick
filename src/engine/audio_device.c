/*
 * SDL audio device management, native USB DAC sample-rate selection,
 * serialized AUDIODEV environment handling, and runtime reconfiguration.
 */
#define _GNU_SOURCE
#include "engine_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Read kernel-negotiated format from /proc/asound/card<N>/pcm0p/sub0/hw_params
 * so we NEVER mistake a silently downgraded S16_LE stream for 24/32-bit (DoP safety!). */
static int probe_procfs_hw_bits(int card_index, char *fmt_out, size_t fmt_sz) {
    if (fmt_out && fmt_sz > 0) fmt_out[0] = '\0';
    if (card_index < 0) return 0;
    char path[96];
    snprintf(path, sizeof(path), "/proc/asound/card%d/pcm0p/sub0/hw_params", card_index);
    FILE *fp = fopen(path, "re");
    if (!fp) return 0;
    char line[128];
    int bits = 0;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "format:", 7) == 0) {
            const char *p = line + 7;
            while (*p == ' ' || *p == '\t') p++;
            char tmp[32];
            size_t i = 0;
            while (p[i] && p[i] != '\n' && p[i] != '\r' && p[i] != ' ' && i < sizeof(tmp) - 1) {
                tmp[i] = p[i];
                i++;
            }
            tmp[i] = '\0';
            if (fmt_out && fmt_sz > 0) snprintf(fmt_out, fmt_sz, "%s", tmp);
            if (strstr(tmp, "32") || strstr(tmp, "FLOAT")) bits = 32;
            else if (strstr(tmp, "24")) bits = 24;
            else if (strstr(tmp, "16")) bits = 16;
            break;
        }
    }
    fclose(fp);
    return bits;
}

void device_plan_audio(int src_rate, const EngineAudioConfig *cfg, OsPlan *out_plan) {
    if (!out_plan) return;
    memset(out_plan, 0, sizeof(*out_plan));
    int is_direct = (cfg && (cfg->out_route != ENGINE_ROUTE_DMIX || cfg->use_usb));
    if (!is_direct || cfg->num_supported_rates <= 0) {
        out_plan->target_rate = DEFAULT_OUT_RATE;
        out_plan->swr_rate = DEFAULT_OUT_RATE;
        out_plan->factor = 1;
        out_plan->eff_out = OS_OUT_OFF;
        out_plan->eff_filter = OS_FLT_SOXR_LIN;
        return;
    }
    int allow_dsd = (cfg->out_route == ENGINE_ROUTE_USB && cfg->allow_dsd);
    OsOutMode req_out = cfg->oversample_out_mode;
    if (!allow_dsd && os_out_meta(req_out)->is_dsd) {
        /* Built-in audiocodec has no DSD/DoP path: safely fall back to PCM oversampling */
        req_out = OS_OUT_PCM;
    }
    unsigned int eff_mask = cfg->hi_res_32bit ? cfg->dac_fmt_mask : ENGINE_DAC_FMT_S16;
    if (!allow_dsd) eff_mask &= (ENGINE_DAC_FMT_S16 | ENGINE_DAC_FMT_S24 | ENGINE_DAC_FMT_S32);
    int eff_dsd_osr = (allow_dsd && cfg->hi_res_32bit) ? cfg->max_native_dsd_osr : 0;
    os_plan_target_v2(src_rate, req_out, cfg->oversample_filter,
                      cfg->oversample_mult, cfg->oversample_dsd_mode,
                      cfg->supported_rates, cfg->num_supported_rates,
                      eff_mask, eff_dsd_osr, cfg->sw_vol_fallback,
                      cfg->native_rate, DEFAULT_OUT_RATE, out_plan);
    if (!allow_dsd) {
        out_plan->is_dop = 0;
        out_plan->is_native_dsd = 0;
        out_plan->native_dsd_fmt = 0u;
    }
}

int device_select_target_rate(int src_rate, const EngineAudioConfig *cfg) {
    OsPlan plan;
    device_plan_audio(src_rate, cfg, &plan);
    return plan.target_rate;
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
int device_open_audio_locked(const EngineAudioConfig *cfg, int target_rate,
                             unsigned int native_dsd_fmt, int start_paused) {
    int had_dev = (g_eng.dev != 0 || g_eng.dsd_dev != NULL || g_eng.bt_dev != NULL);
    if (g_eng.dsd_dev) {
        os_alsa_dsd_close(g_eng.dsd_dev);
        g_eng.dsd_dev = NULL;
    }
    if (g_eng.bt_dev) {
        os_alsa_bt_close(g_eng.bt_dev);
        g_eng.bt_dev = NULL;
    }
    if (g_eng.dev) {
        SDL_PauseAudioDevice(g_eng.dev, 1);
        SDL_CloseAudioDevice(g_eng.dev);
        g_eng.dev = 0;
    }

    int use_usb = (cfg && (cfg->out_route == ENGINE_ROUTE_USB || cfg->use_usb) && cfg->card_index >= 0);
    int use_bt = (!use_usb && cfg && cfg->out_route == ENGINE_ROUTE_BT);
    int use_builtin_direct = (!use_usb && !use_bt && cfg && cfg->out_route == ENGINE_ROUTE_BUILTIN_DIRECT && cfg->card_index >= 0);
    int use_direct = (use_usb || use_bt || use_builtin_direct);
    if (had_dev && use_usb) {
        /* Allow sunxi-ehci / snd-usb-audio URB teardown & UAC2 clock settle on rate/altset switch */
        usleep(35000);
    } else if (had_dev && (use_builtin_direct || use_bt)) {
        usleep(12000);
    }

    int rate = (target_rate >= 8000 && target_rate <= 384000) ? target_rate : DEFAULT_OUT_RATE;

    /* Priority 1: Direct ALSA Native DSD (hw:N,0 DSD_U32_BE/LE / DSD_U16_BE/LE) — USB DAC only */
    if (use_usb && cfg->allow_dsd && native_dsd_fmt != 0u) {
        OsAlsaDsdDev *dsd = NULL;
        for (int attempt = 0; attempt < 2 && !dsd; attempt++) {
            if (attempt > 0) usleep(60000);
            dsd = os_alsa_dsd_open(cfg->card_index, native_dsd_fmt, rate, engine_audio_cb, NULL);
        }
        if (dsd) {
            int bpf = os_alsa_dsd_bytes_per_frame(dsd);
            int new_rate = os_alsa_dsd_rate(dsd);
            int need_cb_frames = 16384;
            if (need_cb_frames > g_eng.cb_f32_cap) {
                float *nb = realloc(g_eng.cb_f32_buf, (size_t)need_cb_frames * (size_t)RING_BPF);
                if (!nb) {
                    os_alsa_dsd_close(dsd);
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
            g_eng.cur.is_dop = 0;
            g_eng.cur.is_native_dsd = 0;
            g_eng.cur.native_dsd_fmt = 0u;
            g_eng.cur.os_out_mode = OS_OUT_OFF;
            g_eng.cur.os_filter = OS_FLT_SOXR_LIN;
            g_eng.cur.os_factor = 1;
            __atomic_store_n(&g_eng.out_rate, new_rate, __ATOMIC_RELEASE);
            g_eng.out_format = AUDIO_S32SYS;
            g_eng.out_bytes_per_frame = bpf;
            g_eng.out_hw_bits = 1;
            g_eng.out_direct_hw = 1;
            g_eng.out_native_dsd_fmt = native_dsd_fmt;
            g_eng.ring_cap_frames = RING_CAP_FRAMES;
            g_eng.ring_wake_low = RING_CAP_FRAMES * 3 / 4;
            g_eng.period_frames = 4096;
            g_eng.rd_pos = g_eng.wr_pos = 0;
            g_eng.nmarks = 0;
            g_eng.cb_time_us = 0;
            g_eng.cb_rd = 0;
            g_eng.dbg_grace = 12;
            pthread_mutex_unlock(&g_eng.mu);

            dsp_reset_state();
            g_eng.dsd_dev = dsd;
            os_alsa_dsd_pause(g_eng.dsd_dev, start_paused ? 1 : 0);
            snprintf(g_eng.audio_info, sizeof(g_eng.audio_info),
                     "ALSA Native DSD hw:%d,0 fmt=0x%x freq=%d bpf=%d",
                     cfg->card_index, native_dsd_fmt, new_rate, bpf);
            fprintf(stderr, "[AUDIO] %s (paused=%d)\n", g_eng.audio_info, start_paused ? 1 : 0);
            return 0;
        }
        fprintf(stderr, "[AUDIO] WARN: Native DSD open failed (card=%d fmt=0x%x rate=%d) -> fallback SDL\n",
                cfg->card_index, native_dsd_fmt, rate);
        usleep(30000);
    }

    /* Priority 2: Direct ALSA Bluetooth (BlueALSA) — bypasses SDL2 ALSA wrapper to prevent
     * snd_pcm_drain deadlocks on bluealsa ioplug, while keeping full 10-band EQ & HQPlayer oversampling. */
    if (use_bt) {
        int want_24 = (cfg->hi_res_32bit && cfg->bt_hw_bits >= 24) ? 1 : 0;
        OsAlsaBtDev *bt = NULL;
        for (int attempt = 0; attempt < 2 && !bt; attempt++) {
            if (attempt > 0) usleep(40000);
            bt = os_alsa_bt_open(rate, want_24, engine_audio_cb, NULL);
        }
        if (bt) {
            int bpf = os_alsa_bt_bytes_per_frame(bt);
            int new_rate = os_alsa_bt_rate(bt);
            int bt_bits = os_alsa_bt_hw_bits(bt);
            int per_frames = os_alsa_bt_period_frames(bt);
            SDL_AudioFormat bt_fmt = (bt_bits >= 24) ? AUDIO_S32SYS : AUDIO_S16SYS;
            int need_cb_frames = (per_frames > 16384) ? per_frames : 16384;
            if (need_cb_frames > g_eng.cb_f32_cap) {
                float *nb = realloc(g_eng.cb_f32_buf, (size_t)need_cb_frames * (size_t)RING_BPF);
                if (!nb) {
                    os_alsa_bt_close(bt);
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
            g_eng.cur.is_dop = 0;
            g_eng.cur.is_native_dsd = 0;
            g_eng.cur.native_dsd_fmt = 0u;
            g_eng.cur.os_out_mode = OS_OUT_OFF;
            g_eng.cur.os_filter = OS_FLT_SOXR_LIN;
            g_eng.cur.os_factor = 1;
            __atomic_store_n(&g_eng.out_rate, new_rate, __ATOMIC_RELEASE);
            g_eng.out_format = bt_fmt;
            g_eng.out_bytes_per_frame = bpf;
            g_eng.out_hw_bits = bt_bits;
            g_eng.out_direct_hw = 0;
            g_eng.out_native_dsd_fmt = 0u;
            g_eng.ring_cap_frames = RING_CAP_FRAMES;
            g_eng.ring_wake_low = RING_CAP_FRAMES / 2;
            g_eng.period_frames = per_frames;
            g_eng.audio_cfg.use_usb = 0;
            g_eng.audio_cfg.out_route = ENGINE_ROUTE_BT;
            g_eng.rd_pos = g_eng.wr_pos = 0;
            g_eng.nmarks = 0;
            g_eng.cb_time_us = 0;
            g_eng.cb_rd = 0;
            g_eng.dbg_grace = 12;
            pthread_mutex_unlock(&g_eng.mu);

            dsp_reset_state();
            dsp_eq_rebuild_for_rate(new_rate);

            g_eng.bt_dev = bt;
            os_alsa_bt_pause(g_eng.bt_dev, start_paused ? 1 : 0);
            snprintf(g_eng.audio_info, sizeof(g_eng.audio_info),
                     "ALSA BT Direct dev=%s route=%d freq=%d period=%d fmt=%s hw_bits=%d(%s)",
                     os_alsa_bt_dev_name(bt), (int)ENGINE_ROUTE_BT, new_rate, per_frames,
                     (bt_bits >= 24) ? "S32_LE" : "S16_LE", bt_bits,
                     cfg->bt_codec[0] ? cfg->bt_codec : "BT");
            fprintf(stderr, "[AUDIO] %s (paused=%d)\n", g_eng.audio_info, start_paused ? 1 : 0);
            return 0;
        }
        fprintf(stderr, "[AUDIO] WARN: Direct ALSA BT open failed at rate=%d, falling back to default\n", rate);
        use_bt = 0;
        use_direct = 0;
    }
    /* Keep ~92 ms per ALSA period (~185 ms total 2-period buffer) across ALL sample rates
     * so high-rate USB oversampling (176.4-384 kHz) has the same XRUN immunity as 44.1 kHz. */
    uint16_t want_samples = (rate >= 352800) ? 32768
                          : (rate >= 176400) ? 16384
                          : (rate >= 88200)  ? 8192
                                             : 4096;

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
            /* Auto-match DAC's highest supported bit depth (32 -> 24 -> 16):
             * never force plughw S32->S16 truncation on 16-bit-only USB DACs. */
            if (mask & ENGINE_DAC_FMT_S32) {
                /* Prefer direct hw:N,0 S32_LE to bypass ALSA plug and keep usbeq sfmt==dfmt */
                cands[ncands++] = (OpenCand){ dev_hw, AUDIO_S32SYS, SDL_AUDIO_ALLOW_FORMAT_CHANGE, 32, 1 };
                cands[ncands++] = (OpenCand){ dev_plug, AUDIO_S32SYS, 0, 32, 0 };
            } else if (mask & ENGINE_DAC_FMT_S24) {
                /* S24_3LE / S24_LE DAC: pack upper 24 bits via S32_LE over plughw (no F32 conversion) */
                cands[ncands++] = (OpenCand){ dev_plug, AUDIO_S32SYS, 0, 24, 0 };
            }
            if (mask & ENGINE_DAC_FMT_S16) {
                cands[ncands++] = (OpenCand){ dev_hw, AUDIO_S16SYS, SDL_AUDIO_ALLOW_FORMAT_CHANGE, 16, 1 };
            }
            cands[ncands++] = (OpenCand){ dev_plug, AUDIO_S16SYS, 0, 16, 0 };
        } else {
            cands[ncands++] = (OpenCand){ dev_hw, AUDIO_S16SYS, SDL_AUDIO_ALLOW_FORMAT_CHANGE, 16, 1 };
            cands[ncands++] = (OpenCand){ dev_plug, AUDIO_S16SYS, 0, 16, 0 };
        }
    } else if (use_bt) {
        /* Bluetooth HD Audio via BlueALSA (LDAC 96k/24b, aptX-HD 48k/24b, aptX/AAC/SBC-XQ 16b).
         * Try direct "bluealsa" first, then "plug:bluealsa" so S32_LE cleanly adapts to S24_3LE
         * (aptX-HD / LDAC) without ever downgrading to 16-bit or falling back to speaker. */
        int bt_bits = (cfg->bt_hw_bits >= 24) ? 24 : 16;
        if (cfg->hi_res_32bit && bt_bits >= 24) {
            cands[ncands++] = (OpenCand){ "bluealsa", AUDIO_S32SYS, 0, 24, 0 };
            cands[ncands++] = (OpenCand){ "plug:bluealsa", AUDIO_S32SYS, 0, 24, 0 };
        }
        cands[ncands++] = (OpenCand){ "bluealsa", AUDIO_S16SYS, 0, 16, 0 };
        cands[ncands++] = (OpenCand){ "plug:bluealsa", AUDIO_S16SYS, 0, 16, 0 };
    } else if (use_builtin_direct) {
        /* Route A: Built-in audiocodec exclusive lossless path (S24_LE via plughw -> usbeq -> hw) */
        snprintf(dev_hw, sizeof(dev_hw), "hw:%d,0", cfg->card_index);
        snprintf(dev_plug, sizeof(dev_plug), "plughw:%d,0", cfg->card_index);
        unsigned int mask = cfg->dac_fmt_mask;
        if (mask == 0u) mask = ENGINE_DAC_FMT_S24 | ENGINE_DAC_FMT_S16;
        if (cfg->hi_res_32bit && (mask & ENGINE_DAC_FMT_S24)) {
            /* ALSA plug shifts S32_LE right by 8 bits into S24_LE with zero loss into usbeq -> hw */
            cands[ncands++] = (OpenCand){ dev_plug, AUDIO_S32SYS, 0, 24, 0 };
        }
        cands[ncands++] = (OpenCand){ dev_hw, AUDIO_S16SYS, SDL_AUDIO_ALLOW_FORMAT_CHANGE, 16, 1 };
        cands[ncands++] = (OpenCand){ dev_plug, AUDIO_S16SYS, 0, 16, 0 };
    } else {
        cands[ncands++] = (OpenCand){ NULL, AUDIO_S16SYS, 0, 16, 0 };
    }

    SDL_AudioDeviceID opened = 0;
    SDL_AudioSpec have;
    SDL_zero(have);
    const char *used_dev = "default";
    int hw_bits = 16;
    int direct_hw = 0;
    int max_attempts = use_direct ? 2 : 1;

    for (int attempt = 0; attempt < max_attempts && !opened; attempt++) {
        if (attempt > 0) {
            fprintf(stderr, "[AUDIO] Direct open retry #%d (card=%d rate=%d)\n",
                    attempt, cfg ? cfg->card_index : -1, rate);
            usleep(use_usb ? 60000 : 25000);
        }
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
    }

    if (!opened && use_direct) {
        fprintf(stderr, "[AUDIO] WARN: %s card %d open failed at rate=%d, falling back to default (PlaybackDmix)\n",
                use_usb ? "USB" : (use_bt ? "BT(bluealsa)" : "Built-in"), cfg->card_index, rate);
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
        use_bt = 0;
        use_builtin_direct = 0;
        use_direct = 0;
    }

    if (!opened) return -1;

    /* Verify true kernel ALSA hw_params bit depth for USB DACs & Built-in exclusive direct */
    char real_hw_fmt[32] = "";
    if (use_direct && !use_bt) {
        int real_bits = probe_procfs_hw_bits(cfg->card_index, real_hw_fmt, sizeof(real_hw_fmt));
        if (real_bits > 0) hw_bits = real_bits;
    } else if (use_bt) {
        snprintf(real_hw_fmt, sizeof(real_hw_fmt), "%s", cfg->bt_codec[0] ? cfg->bt_codec : "BT");
    }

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
    /* Clear stale DoP / oversampling flags on every device reopen so callback never emits
     * bogus DoP idle markers onto a freshly opened PCM stream (prevents DAC mute/lockup). */
    g_eng.cur.is_dop = 0;
    g_eng.cur.is_native_dsd = 0;
    g_eng.cur.native_dsd_fmt = 0u;
    g_eng.cur.os_out_mode = OS_OUT_OFF;
    g_eng.cur.os_filter = OS_FLT_SOXR_LIN;
    g_eng.cur.os_factor = 1;
    __atomic_store_n(&g_eng.out_rate, new_rate, __ATOMIC_RELEASE);
    g_eng.out_format = have.format;
    g_eng.out_bytes_per_frame = bpf;
    g_eng.out_hw_bits = hw_bits;
    g_eng.out_direct_hw = direct_hw;
    g_eng.out_native_dsd_fmt = 0u;
    g_eng.ring_cap_frames = RING_CAP_FRAMES;
    g_eng.ring_wake_low = (new_rate >= 176400) ? (RING_CAP_FRAMES * 3 / 4) : (RING_CAP_FRAMES / 2);
    if (have.samples > 0) g_eng.period_frames = have.samples;
    if (!use_usb) g_eng.audio_cfg.use_usb = 0;
    if (!use_direct) g_eng.audio_cfg.out_route = ENGINE_ROUTE_DMIX;
    else g_eng.audio_cfg.out_route = use_usb ? ENGINE_ROUTE_USB : (use_bt ? ENGINE_ROUTE_BT : ENGINE_ROUTE_BUILTIN_DIRECT);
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
             "SDL driver=%s dev=%s route=%d direct=%d usb=%d freq=%d samples=%d ch=%d fmt=0x%x hw_bits=%d(%s)",
             SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?",
             used_dev, (int)(use_usb ? ENGINE_ROUTE_USB : (use_bt ? ENGINE_ROUTE_BT : (use_builtin_direct ? ENGINE_ROUTE_BUILTIN_DIRECT : ENGINE_ROUTE_DMIX))),
             direct_hw, use_usb, have.freq, have.samples, have.channels,
             (unsigned)have.format, hw_bits, real_hw_fmt[0] ? real_hw_fmt : "?");
    fprintf(stderr, "[AUDIO] %s (paused=%d)\n", g_eng.audio_info, start_paused ? 1 : 0);
    return 0;
}

void engine_reconfigure_audio(const EngineAudioConfig *cfg, int force_pause) {
    Snap sn_before;
    engine_snapshot(&sn_before);

    pthread_mutex_lock(&g_eng.mu);
    int was_valid = g_eng.cur_valid && !g_eng.ended && g_eng.norder > 0;
    int resume_song = g_eng.cur_valid ? g_eng.cur.song : -1;
    int src_rate = g_eng.cur_valid ? g_eng.cur.src_rate : 0;
    double cur_dur = g_eng.cur_valid ? g_eng.cur.dur : 0.0;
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

    OsPlan plan;
    device_plan_audio(src_rate, &local_cfg, &plan);

    /* Keep newly opened audio device paused until audio_reopening clears and playback resumes */
    pthread_mutex_lock(&g_eng.dev_mu);
    device_open_audio_locked(&local_cfg, plan.target_rate, plan.native_dsd_fmt, 1);
    pthread_mutex_unlock(&g_eng.dev_mu);

    double resume_seek = sn_before.elapsed;
    if (resume_seek < 0.0) resume_seek = 0.0;
    if (cur_dur > 2.0 && resume_seek > cur_dur - 1.5) resume_seek = cur_dur - 1.5;

    pthread_mutex_lock(&g_eng.mu);
    g_eng.cur.is_dop = 0;
    g_eng.cur.is_native_dsd = 0;
    g_eng.cur.native_dsd_fmt = 0u;
    __atomic_store_n(&g_eng.audio_reopening, 0, __ATOMIC_RELEASE);
    if (was_valid && resume_song >= 0) {
        int p = engine_find_pos_locked(resume_song);
        engine_play_locked(p, resume_seek, 1);
        g_eng.paused = want_pause;
        g_eng.cur.offset = resume_seek;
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
    out->out_route = g_eng.audio_cfg.out_route;
    out->using_usb = (g_eng.audio_cfg.out_route == ENGINE_ROUTE_USB && g_eng.audio_cfg.card_index >= 0) ? 1 : 0;
    out->card_index = (g_eng.audio_cfg.out_route != ENGINE_ROUTE_DMIX && g_eng.audio_cfg.card_index >= 0)
                      ? g_eng.audio_cfg.card_index : 0;
    out->sample_rate = g_eng.out_rate;
    out->bit_depth = (g_eng.out_format == AUDIO_F32SYS || g_eng.out_format == AUDIO_S32SYS) ? 32 : 16;
    out->hw_bit_depth = g_eng.out_hw_bits > 0 ? g_eng.out_hw_bits : out->bit_depth;
    out->direct_hw = g_eng.out_direct_hw;
    out->is_float = (g_eng.out_format == AUDIO_F32SYS) ? 1 : 0;
    out->playing_valid = (g_eng.cur_valid && !g_eng.ended) ? 1 : 0;
    snprintf(out->bt_codec, sizeof(out->bt_codec), "%s", g_eng.audio_cfg.bt_codec);
    if (g_eng.cur_valid) {
        out->src_sample_rate = g_eng.cur.src_rate;
        out->src_bit_depth = g_eng.cur.src_bits;
        out->src_channels = g_eng.cur.src_ch;
        out->src_bitrate_kbps = g_eng.cur.src_kbps;
        snprintf(out->src_codec, sizeof(out->src_codec), "%s", g_eng.cur.src_codec);
        out->os_out_mode = g_eng.cur.os_out_mode;
        out->os_filter = g_eng.cur.os_filter;
        out->os_factor = g_eng.cur.os_factor > 0 ? g_eng.cur.os_factor : 1;
        out->os_is_dop = g_eng.cur.is_dop;
        out->os_is_native_dsd = g_eng.cur.is_native_dsd;
    }
    pthread_mutex_unlock(&g_eng.mu);
}

const char *engine_audio_info(void) {
    return g_eng.audio_info;
}
