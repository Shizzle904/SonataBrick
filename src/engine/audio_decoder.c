/*
 * FFmpeg background audio decoder thread:
 * - Persistent AVPacket, AVFrame, and resample scratch buffer reused across tracks (P5)
 * - Blocks cleanly on cv_space when paused ahead of a USB rate switch (P5)
 * - Gapless decoding into the 8 MB ring buffer with native USB rate switching
 */
#define _GNU_SOURCE
#include "engine_internal.h"
#include "library.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mathematics.h>
#include <libavutil/opt.h>

static int emit(int gen, SwrContext *swr, AVCodecContext *cc, AVFrame *fr,
                uint8_t **buf, int *cap, int swr_rate,
                OsContext *os, float **os_buf, int *os_cap, float pre_gain) {
    int64_t delay = swr_get_delay(swr, cc->sample_rate);
    int n_in = fr ? fr->nb_samples : 0;
    int need = (int)av_rescale_rnd(delay + n_in, swr_rate, cc->sample_rate, AV_ROUND_UP) + 64;
    if (need > *cap) {
        uint8_t *nb = realloc(*buf, (size_t)need * (size_t)RING_BPF);
        if (!nb) return 0;
        *buf = nb;
        *cap = need;
    }
    uint8_t *o[1] = { *buf };
    int n = swr_convert(swr, o, need, fr ? (const uint8_t **)fr->extended_data : NULL, n_in);
    if (n <= 0) return 1;

    float *f_in = (float *)*buf;
    if (!os) {
        return ring_write(gen, f_in, n);
    }
    if (pre_gain > 0.0f && (pre_gain < 0.9995f || pre_gain > 1.0005f)) {
        for (int i = 0; i < n * 2; i++) f_in[i] *= pre_gain;
    }
    int max_out = os_max_output_frames(os, n);
    if (max_out > *os_cap) {
        float *nb = realloc(*os_buf, (size_t)max_out * (size_t)RING_BPF);
        if (!nb) return 0;
        *os_buf = nb;
        *os_cap = max_out;
    }
    int n_out = os_process(os, f_in, n, *os_buf, *os_cap);
    if (n_out <= 0) return 1;
    return ring_write(gen, *os_buf, n_out);
}

static void format_codec_name(const AVCodec *codec, const AVFormatContext *fc, char out[24]) {
    const char *nm = (codec && codec->name) ? codec->name : "AUDIO";
    if (!strncmp(nm, "dsd_", 4)) nm = "DSD";
    else if (!strncmp(nm, "pcm_", 4)) {
        const char *fn = (fc && fc->iformat && fc->iformat->name) ? fc->iformat->name : "";
        if (strstr(fn, "wav")) nm = "WAV";
        else if (strstr(fn, "aiff")) nm = "AIFF";
        else nm = "PCM";
    }
    else if (!strncmp(nm, "mp3", 3)) nm = "MP3";
    else if (!strcmp(nm, "vorbis")) nm = "OGG";
    else if (!strcmp(nm, "wavpack")) nm = "WV";
    size_t i = 0;
    for (; nm[i] && i < 23; i++) out[i] = (char)toupper((unsigned char)nm[i]);
    out[i] = '\0';
}

/* returns 1 = finished normally, 0 = aborted (new request/reopen), -1 = failed to open */
static int decode_track(int gen, int pos, double seek,
                        AVPacket *pkt, AVFrame *fr,
                        uint8_t **buf, int *bufcap,
                        float **os_buf, int *os_cap) {
    char path[512];
    int song;
    EngineAudioConfig local_cfg;
    int cur_rate, cur_hw_bits, prev_is_dop, prev_is_native_dsd;
    unsigned int cur_native_dsd_fmt;
    SDL_AudioFormat cur_fmt;

    AVFormatContext *fc = NULL;
    AVCodecContext *cc = NULL;
    SwrContext *swr = NULL;
    OsContext *os = NULL;
    const AVCodec *codec = NULL;
    AVChannelLayout outl;
    int si, result = -1;
    double dur;

    pthread_mutex_lock(&g_eng.mu);
    if (pos >= g_eng.norder || g_eng.order[pos] >= g_nsongs ||
        gen != g_eng.generation || g_eng.quit || g_eng.audio_reopening) {
        pthread_mutex_unlock(&g_eng.mu);
        return 0;
    }
    song = g_eng.order[pos];
    snprintf(path, sizeof(path), "%s", g_songs[song].path);
    local_cfg = g_eng.audio_cfg;
    cur_rate = g_eng.out_rate;
    cur_fmt = g_eng.out_format;
    cur_hw_bits = g_eng.out_hw_bits;
    cur_native_dsd_fmt = g_eng.out_native_dsd_fmt;
    prev_is_dop = (g_eng.nmarks > 0) ? g_eng.marks[g_eng.nmarks - 1].is_dop
                                     : (g_eng.cur_valid ? g_eng.cur.is_dop : 0);
    prev_is_native_dsd = (g_eng.nmarks > 0) ? g_eng.marks[g_eng.nmarks - 1].is_native_dsd
                                            : (g_eng.cur_valid ? g_eng.cur.is_native_dsd : 0);
    pthread_mutex_unlock(&g_eng.mu);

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

    /* Native sample rate & SoC oversampling / Native DSD / DoP planning (USB DAC + Built-in exclusive direct) */
    OsPlan plan;
    device_plan_audio(cc->sample_rate, &local_cfg, &plan);
    int is_direct_route = (local_cfg.out_route != ENGINE_ROUTE_DMIX || local_cfg.use_usb);
    int need_rate_switch = is_direct_route &&
                           (local_cfg.native_rate || local_cfg.oversample_out_mode != OS_OUT_OFF || cur_native_dsd_fmt != 0u) &&
                           (plan.target_rate != cur_rate || plan.native_dsd_fmt != cur_native_dsd_fmt);
    int need_dop_drain = (plan.is_dop != prev_is_dop) || (plan.is_native_dsd != prev_is_native_dsd);

    if (need_rate_switch || need_dop_drain) {
        /* Wait for previous track audio in ring to finish playing cleanly */
        pthread_mutex_lock(&g_eng.mu);
        while (gen == g_eng.generation && !g_eng.quit && !g_eng.audio_reopening &&
               (g_eng.wr_pos - g_eng.rd_pos) > 0) {
            if (g_eng.paused) {
                pthread_cond_wait(&g_eng.cv_space, &g_eng.mu);
            } else {
                engine_wait_space_locked(100);
            }
        }
        int aborted = (gen != g_eng.generation || g_eng.quit || g_eng.audio_reopening);
        int start_paused = g_eng.paused;
        pthread_mutex_unlock(&g_eng.mu);
        if (aborted) { result = 0; goto end; }

        if (need_rate_switch) {
            pthread_mutex_lock(&g_eng.dev_mu);
            pthread_mutex_lock(&g_eng.mu);
            aborted = (gen != g_eng.generation || g_eng.quit || g_eng.audio_reopening);
            start_paused = g_eng.paused;
            pthread_mutex_unlock(&g_eng.mu);
            int open_rc = 0;
            if (!aborted) {
                open_rc = device_open_audio_locked(&local_cfg, plan.target_rate, plan.native_dsd_fmt, start_paused);
            }
            pthread_mutex_unlock(&g_eng.dev_mu);
            if (aborted) { result = 0; goto end; }
            if (open_rc < 0) {
                fprintf(stderr, "[AUDIO] ERROR: device reopen failed at rate=%d, pausing playback\n",
                        plan.target_rate);
                pthread_mutex_lock(&g_eng.mu);
                g_eng.paused = 1;
                pthread_mutex_unlock(&g_eng.mu);
                result = 0;
                goto end;
            }

            pthread_mutex_lock(&g_eng.mu);
            cur_rate = g_eng.out_rate;
            cur_fmt = g_eng.out_format;
            cur_hw_bits = g_eng.out_hw_bits;
            cur_native_dsd_fmt = g_eng.out_native_dsd_fmt;
            pthread_mutex_unlock(&g_eng.mu);
        }
    }

    /* Validate Native DSD & DoP transport requirements against actual opened hardware */
    if (plan.is_native_dsd && (cur_native_dsd_fmt != plan.native_dsd_fmt || cur_rate != plan.target_rate)) {
        fprintf(stderr, "[AUDIO] Native DSD unavailable (got fmt=0x%x rate=%d) -> fallback PCM\n",
                cur_native_dsd_fmt, cur_rate);
        plan.is_native_dsd = 0;
        plan.native_dsd_fmt = 0u;
        plan.eff_out = OS_OUT_OFF;
        plan.factor = 1;
        plan.swr_rate = cur_rate;
    }
    if (plan.is_dop && (cur_native_dsd_fmt != 0u || cur_fmt != AUDIO_S32SYS || cur_hw_bits < 24 || cur_rate != plan.target_rate)) {
        fprintf(stderr, "[AUDIO] DoP blocked (sdl_fmt=0x%x hw_bits=%d rate=%d want=%d) -> fallback PCM\n",
                (unsigned)cur_fmt, cur_hw_bits, cur_rate, plan.target_rate);
        plan.is_dop = 0;
        plan.eff_out = OS_OUT_OFF;
        plan.factor = 1;
        plan.swr_rate = cur_rate;
    }
    if (!plan.is_dop && !plan.is_native_dsd && plan.eff_out != OS_OUT_OFF && plan.target_rate != cur_rate) {
        plan.eff_out = OS_OUT_OFF;
        plan.factor = 1;
        plan.swr_rate = cur_rate;
    }

    int swr_out_rate = (plan.eff_out != OS_OUT_OFF) ? plan.swr_rate : cur_rate;
    if (plan.eff_out != OS_OUT_OFF) {
        os = os_create_v2(plan.eff_out, plan.eff_filter, swr_out_rate, plan.factor,
                          local_cfg.oversample_headroom, plan.native_dsd_fmt);
        if (!os) {
            plan.eff_out = OS_OUT_OFF;
            plan.is_dop = 0;
            plan.is_native_dsd = 0;
            plan.native_dsd_fmt = 0u;
            plan.factor = 1;
            swr_out_rate = cur_rate;
        }
    }
    {
        char cbadge[48];
        os_combo_badge(plan.eff_out, plan.eff_filter, cbadge, sizeof(cbadge));
        fprintf(stderr, "[AUDIO] track plan: src=%d -> swr=%d -> out=%d mode=%d flt=%d(%s) x%d dop=%d nat_dsd=0x%x hw_bits=%d\n",
                cc->sample_rate, swr_out_rate, cur_rate, (int)plan.eff_out, (int)plan.eff_filter,
                cbadge[0] ? cbadge : "Off", plan.factor, plan.is_dop,
                plan.native_dsd_fmt, cur_hw_bits);
    }

    /* Unified 32-bit float internal pipeline: preserves >0 dBFS inter-sample peaks
     * into ReplayGain/EQ and avoids double 16-bit quantization. 16/24-bit integer
     * PCM round-trips 100% bit-exact in IEEE-754 float. */
    av_channel_layout_default(&outl, 2);
    if (swr_alloc_set_opts2(&swr, &outl, AV_SAMPLE_FMT_FLT, swr_out_rate,
                            &cc->ch_layout, cc->sample_fmt, cc->sample_rate, 0, NULL) < 0) {
        goto end;
    }
    if (swr_out_rate != cc->sample_rate) {
        /* Note: "internal_sample_fmt" (NOT "isf" which overrides in_sample_fmt!) */
        av_opt_set_sample_fmt(swr, "internal_sample_fmt", AV_SAMPLE_FMT_FLTP, 0);
        av_opt_set_int(swr, "filter_size", 64, 0);
        av_opt_set_double(swr, "kaiser_beta", 12.0, 0);
        av_opt_set_double(swr, "cutoff", 0.96, 0);
        av_opt_set_int(swr, "exact_rational", 1, 0);
    }
    if (swr_init(swr) < 0) {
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
    if (mk.src_bits <= 0 && codec && !strncmp(codec->name, "dsd_", 4)) {
        mk.src_bits = 1;
    } else if (mk.src_bits <= 0 && codec && !strncmp(codec->name, "pcm_", 4)) {
        mk.src_bits = av_get_bits_per_sample(cc->codec_id);
    }
    int is_lossless_int = (cc->sample_fmt == AV_SAMPLE_FMT_S16 ||
                           cc->sample_fmt == AV_SAMPLE_FMT_S16P ||
                           cc->sample_fmt == AV_SAMPLE_FMT_S32 ||
                           cc->sample_fmt == AV_SAMPLE_FMT_S32P);
    int eff_bits = mk.src_bits;
    if (eff_bits <= 0 && is_lossless_int) {
        eff_bits = (cc->sample_fmt == AV_SAMPLE_FMT_S16 || cc->sample_fmt == AV_SAMPLE_FMT_S16P) ? 16 : 24;
    }
    mk.os_out_mode = os ? plan.eff_out : OS_OUT_OFF;
    mk.os_filter = os ? plan.eff_filter : OS_FLT_SOXR_LIN;
    mk.os_factor = os ? plan.factor : 1;
    mk.is_dop = (os && plan.is_dop) ? 1 : 0;
    mk.is_native_dsd = (os && plan.is_native_dsd) ? 1 : 0;
    mk.native_dsd_fmt = mk.is_native_dsd ? plan.native_dsd_fmt : 0u;
    mk.needs_dither = (mk.is_dop || mk.is_native_dsd) ? 0
                    : (os || !is_lossless_int || swr_out_rate != cc->sample_rate ||
                       cc->ch_layout.nb_channels != 2 || eff_bits > cur_hw_bits) ? 1 : 0;

    int64_t br = fc->bit_rate > 0 ? fc->bit_rate : cc->bit_rate;
    if (br <= 0 && fc->pb && dur > 0.1) {
        int64_t fsz = avio_size(fc->pb);
        if (fsz > 0) br = (int64_t)((double)fsz * 8.0 / dur);
    }
    mk.src_kbps = (br > 0) ? (int)(br / 1000) : 0;
    format_codec_name(codec, fc, mk.src_codec);
    dsp_parse_replaygain_tags(fc, fc->streams[si], &mk.rg_track_gain, &mk.rg_album_gain);

    /* For DSD (Native or DoP), apply ReplayGain in float BEFORE SDM (never alter packed DSD bits!) */
    float dop_pre_gain = 1.0f;
    if (mk.is_dop || mk.is_native_dsd) {
        ReplayGainMode rgm = engine_get_replaygain_mode();
        if (rgm == RG_TRACK && mk.rg_track_gain > 0.01f) dop_pre_gain = mk.rg_track_gain;
        else if (rgm == RG_ALBUM && mk.rg_album_gain > 0.01f) dop_pre_gain = mk.rg_album_gain;
        else if (rgm == RG_ALBUM && mk.rg_track_gain > 0.01f) dop_pre_gain = mk.rg_track_gain;
    }

    if (!ring_push_mark(gen, &mk)) { result = 0; goto end; }

    result = 1;
    while (result == 1 && av_read_frame(fc, pkt) >= 0) {
        if (pkt->stream_index == si && avcodec_send_packet(cc, pkt) >= 0) {
            while (avcodec_receive_frame(cc, fr) >= 0) {
                if (!emit(gen, swr, cc, fr, buf, bufcap, swr_out_rate, os, os_buf, os_cap, dop_pre_gain)) {
                    result = 0;
                    break;
                }
                av_frame_unref(fr);
            }
        }
        av_packet_unref(pkt);
        if (__atomic_load_n(&g_eng.generation, __ATOMIC_RELAXED) != gen ||
            __atomic_load_n(&g_eng.quit, __ATOMIC_RELAXED) ||
            __atomic_load_n(&g_eng.audio_reopening, __ATOMIC_RELAXED)) {
            result = 0;
        }
    }
    if (result == 1) {
        avcodec_send_packet(cc, NULL);
        while (result == 1 && avcodec_receive_frame(cc, fr) >= 0) {
            if (!emit(gen, swr, cc, fr, buf, bufcap, swr_out_rate, os, os_buf, os_cap, dop_pre_gain)) result = 0;
            av_frame_unref(fr);
        }
        if (result == 1 && !emit(gen, swr, cc, NULL, buf, bufcap, swr_out_rate, os, os_buf, os_cap, dop_pre_gain)) result = 0;
        if (result == 1 && os) {
            int max_f = os_max_output_frames(os, 256);
            if (max_f > *os_cap) {
                float *nb = realloc(*os_buf, (size_t)max_f * (size_t)RING_BPF);
                if (nb) { *os_buf = nb; *os_cap = max_f; }
            }
            if (*os_buf && *os_cap > 0) {
                int nf = os_flush(os, *os_buf, *os_cap);
                if (nf > 0 && !ring_write(gen, *os_buf, nf)) result = 0;
            }
        }
    }

end:
    if (pkt) av_packet_unref(pkt);
    if (fr)  av_frame_unref(fr);
    if (os)  os_destroy(os);
    if (swr) swr_free(&swr);
    if (cc)  avcodec_free_context(&cc);
    if (fc)  avformat_close_input(&fc);
    return result;
}

void *decoder_main(void *arg) {
    (void)arg;
    if (setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), -5)) {}

    /* P5: Reuse persistent AVPacket, AVFrame, and resample scratch buffer across tracks */
    AVPacket *pkt = av_packet_alloc();
    AVFrame  *fr  = av_frame_alloc();
    uint8_t  *buf = NULL;
    int       bufcap = 0;
    float    *os_buf = NULL;
    int       os_cap = 0;

    for (;;) {
        pthread_mutex_lock(&g_eng.mu);
        g_eng.dec_busy = 0;
        pthread_cond_broadcast(&g_eng.cv_dec_idle);
        while (!g_eng.quit && (!g_eng.req_pending || g_eng.audio_reopening)) {
            pthread_cond_wait(&g_eng.cv_cmd, &g_eng.mu);
        }
        if (g_eng.quit) {
            pthread_mutex_unlock(&g_eng.mu);
            break;
        }
        g_eng.req_pending = 0;
        g_eng.dec_busy = 1;
        int gen = g_eng.generation, pos = g_eng.req_pos;
        double seek = g_eng.req_seek;
        pthread_mutex_unlock(&g_eng.mu);

        if (!pkt || !fr) continue;

        int fails = 0;
        for (;;) {
            pthread_mutex_lock(&g_eng.mu);
            g_eng.dec_pos = pos;
            pthread_mutex_unlock(&g_eng.mu);

            int r = decode_track(gen, pos, seek, pkt, fr, &buf, &bufcap, &os_buf, &os_cap);
            seek = 0;
            if (r == 0) break;
            fails = r < 0 ? fails + 1 : 0;

            pthread_mutex_lock(&g_eng.mu);
            int np = (gen != g_eng.generation || g_eng.audio_reopening)
                         ? -2
                         : engine_next_pos_locked(g_eng.dec_pos);
            if (np >= 0 && fails >= g_eng.norder) np = -1;
            if (np == -1) g_eng.dec_finished = 1;
            pthread_mutex_unlock(&g_eng.mu);
            if (np < 0) break;
            pos = np;
        }
    }

    free(os_buf);
    free(buf);
    if (pkt) av_packet_free(&pkt);
    if (fr)  av_frame_free(&fr);
    return NULL;
}
