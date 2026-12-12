/*
 * Standalone host unit test for the decoupled SonataBrick oversampling engine
 * (src/oversample/{os_engine,os_fft_core,os_fir,os_fft,os_dsd}.c).
 */
#include "oversample/os_engine.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int g_fails = 0;
#define CHECK(cond, fmt, ...) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FAIL] " fmt "\n", ##__VA_ARGS__); \
        g_fails++; \
    } \
} while (0)

static double goertzel_mag(const double *x, int n, double freq, double fs) {
    double w = 2.0 * M_PI * freq / fs;
    double cr = cos(w), ci = sin(w);
    double re = 0.0, im = 0.0;
    /* Hann-windowed single-bin DFT */
    double wsum = 0.0;
    for (int i = 0; i < n; i++) {
        double win = 0.5 - 0.5 * cos(2.0 * M_PI * (double)i / (double)(n - 1));
        double v = x[i] * win;
        double ang = w * (double)i;
        re += v * cos(ang);
        im -= v * sin(ang);
        wsum += win;
    }
    (void)cr; (void)ci;
    return 2.0 * hypot(re, im) / wsum;
}

static void test_pcm_algo(OsAlgo algo, int factor, int isp_hr, double min_img_db) {
    const OsAlgoMeta *m = os_algo_meta(algo);
    OsContext *ctx = os_create(algo, factor, isp_hr);
    CHECK(ctx != NULL, "os_create failed for algo=%d factor=%d", (int)algo, factor);
    if (!ctx) return;

    const int fs_in = 44100;
    const int fs_out = fs_in * factor;
    const int n_in = (algo == OS_ALGO_DPSS16K) ? 32768 : 8192;
    float *in = calloc((size_t)n_in * 2u, sizeof(float));
    int max_out = os_max_output_frames(ctx, n_in) + 65536;
    float *out = calloc((size_t)max_out * 2u, sizeof(float));

    /* L = 1 kHz sine @ 0.8 amplitude, R = 0.0 (tests exact gain + L->R crosstalk!) */
    for (int i = 0; i < n_in; i++) {
        in[i * 2]     = 0.8f * sinf((float)(2.0 * M_PI * 1000.0 * (double)i / (double)fs_in));
        in[i * 2 + 1] = 0.0f;
    }

    /* Feed in realistic mixed decoder chunks (1152 MP3, 4096/4608 FLAC) to expose any boundary drops */
    static const int CHUNKS[4] = { 1152, 4096, 4608, 1024 };
    int ci = 0;
    int total_out = 0;
    double t0 = now_sec();
    for (int pos = 0; pos < n_in; ) {
        int chunk = CHUNKS[ci++ & 3];
        if (pos + chunk > n_in) chunk = n_in - pos;
        int got = os_process(ctx, in + (size_t)pos * 2u, chunk,
                             out + (size_t)total_out * 2u, max_out - total_out);
        total_out += got;
        pos += chunk;
    }
    total_out += os_flush(ctx, out + (size_t)total_out * 2u, max_out - total_out);
    double dt = now_sec() - t0;
    double xrt = ((double)n_in / (double)fs_in) / (dt > 1e-6 ? dt : 1e-6);

    CHECK(total_out >= n_in * factor / 2, "%s %dx produced too few frames: %d", m->short_badge, factor, total_out);

    /* Analyze steady-state middle segment + continuity (glitch/pop detector) */
    int seg_n = 4096 * factor;
    if (seg_n > total_out / 2) seg_n = total_out / 2;
    int start = (total_out - seg_n) / 2;
    double *xl = calloc((size_t)seg_n, sizeof(double));
    double *xr = calloc((size_t)seg_n, sizeof(double));
    int bad_fp = 0;
    double max_r = 0.0;
    double max_diff = 0.0;
    for (int i = 0; i < seg_n; i++) {
        float l = out[(start + i) * 2];
        float r = out[(start + i) * 2 + 1];
        if (!isfinite(l) || !isfinite(r)) bad_fp++;
        if (fabs((double)r) > max_r) max_r = fabs((double)r);
        xl[i] = (double)l;
        xr[i] = (double)r;
        if (i > 0) {
            double d = fabs(xl[i] - xl[i - 1]);
            if (d > max_diff) max_diff = d;
        }
    }

    double exp_amp = 0.8 * (isp_hr ? 0.84139514 : 1.0);
    double exp_max_diff = exp_amp * (2.0 * M_PI * 1000.0 / (double)fs_out);
    double diff_ratio = max_diff / (exp_max_diff > 1e-9 ? exp_max_diff : 1e-9);
    double mag_1k  = goertzel_mag(xl, seg_n, 1000.0, (double)fs_out);
    double mag_img = goertzel_mag(xl, seg_n, 43100.0, (double)fs_out); /* 44.1k - 1k first image */
    double gain_err_db = 20.0 * log10((mag_1k + 1e-15) / exp_amp);
    double img_rej_db  = 20.0 * log10((mag_1k + 1e-15) / (mag_img + 1e-15));

    printf("[PCM] %-8s %dx hr=%d | gain=%+6.3fdB | img=-%5.1fdB | pop_ratio=%.3f | %6.1fxRT | R=%.1e\n",
           m->short_badge, factor, isp_hr, gain_err_db, img_rej_db, diff_ratio, xrt, max_r);

    CHECK(bad_fp == 0, "%s %dx produced NaN/Inf", m->short_badge, factor);
    CHECK(fabs(gain_err_db) < 0.05, "%s %dx gain error %.3f dB", m->short_badge, factor, gain_err_db);
    CHECK(max_r < 1e-5, "%s %dx L->R crosstalk %.2e", m->short_badge, factor, max_r);
    CHECK(img_rej_db >= min_img_db, "%s %dx image rejection %.1f dB < %.1f dB",
          m->short_badge, factor, img_rej_db, min_img_db);
    CHECK(diff_ratio < 1.15, "%s %dx waveform glitch/pop detected (diff_ratio=%.3f)",
          m->short_badge, factor, diff_ratio);

    free(xl); free(xr); free(in); free(out);
    os_destroy(ctx);
}

static void test_dsd_algo(OsAlgo algo, int osr) {
    const OsAlgoMeta *m = os_algo_meta(algo);
    OsContext *ctx = os_create(algo, osr, 0);
    CHECK(ctx != NULL, "os_create failed for %s", m->short_badge);
    if (!ctx) return;

    const int n_in = 4096;
    float *in = calloc((size_t)n_in * 2u, sizeof(float));
    int max_out = os_max_output_frames(ctx, n_in) + 4096;
    int32_t *out = calloc((size_t)max_out * 2u, sizeof(int32_t));

    /* L = 1 kHz @ 1.0 full scale (scaled to 0.50 SACD inside modulator), R = 0.0 */
    for (int i = 0; i < n_in; i++) {
        in[i * 2]     = sinf((float)(2.0 * M_PI * 1000.0 * (double)i / 44100.0));
        in[i * 2 + 1] = 0.0f;
    }

    int total_dop = os_process(ctx, in, n_in, (float *)out, max_out);
    total_dop += os_flush(ctx, (float *)(out + (size_t)total_dop * 2u), max_out - total_dop);
    CHECK(total_dop >= n_in * (osr / 16), "%s produced %d DoP frames", m->short_badge, total_dop);

    /* Verify DoP v1.1 markers (0x05 / 0xFA alternating, low byte 0x00) and unpack L bitstream */
    int bad_marker = 0;
    uint8_t exp_m = 0x05u;
    int total_bits = total_dop * 16;
    double *bits_l = calloc((size_t)total_bits, sizeof(double));
    double *bits_r = calloc((size_t)total_bits, sizeof(double));
    for (int i = 0; i < total_dop; i++) {
        uint32_t wl = (uint32_t)out[i * 2];
        uint32_t wr = (uint32_t)out[i * 2 + 1];
        if ((wl >> 24) != exp_m || (wr >> 24) != exp_m || (wl & 0xFFu) != 0u || (wr & 0xFFu) != 0u) {
            bad_marker++;
        }
        exp_m = (exp_m == 0x05u) ? 0xFAu : 0x05u;
        uint16_t bl = (uint16_t)((wl >> 8) & 0xFFFFu);
        uint16_t br = (uint16_t)((wr >> 8) & 0xFFFFu);
        for (int b = 0; b < 16; b++) {
            bits_l[i * 16 + b] = ((bl >> (15 - b)) & 1u) ? 1.0 : -1.0;
            bits_r[i * 16 + b] = ((br >> (15 - b)) & 1u) ? 1.0 : -1.0;
        }
    }

    int skip = 16384;
    int seg = total_bits - skip - 16384;
    if (seg > 131072) seg = 131072;
    double fs_dsd = 44100.0 * (double)osr;
    double mag_l_1k = goertzel_mag(bits_l + skip, seg, 1000.0, fs_dsd);
    double mag_l_5k = goertzel_mag(bits_l + skip, seg, 5000.0, fs_dsd);
    double mag_r_1k = goertzel_mag(bits_r + skip, seg, 1000.0, fs_dsd);
    double sfdr_5k  = 20.0 * log10((mag_l_1k + 1e-15) / (mag_l_5k + 1e-15));
    double xtalk    = 20.0 * log10((mag_l_1k + 1e-15) / (mag_r_1k + 1e-15));

    printf("[DSD] %-8s OSR=%3d | dop=%6d | bad_hdr=%d | 1k_amp=%.4f | noise@5k=-%5.1f dB | L->R=-%5.1f dB\n",
           m->short_badge, osr, total_dop, bad_marker, mag_l_1k, sfdr_5k, xtalk);

    CHECK(bad_marker == 0, "%s had %d invalid DoP markers", m->short_badge, bad_marker);
    CHECK(fabs(mag_l_1k - 0.50) < 0.03, "%s 1kHz amplitude %.4f != 0.50 (SACD -6dB)", m->short_badge, mag_l_1k);
    CHECK(sfdr_5k > 95.0, "%s 5kHz noise floor too high (-%.1f dB)", m->short_badge, sfdr_5k);
    CHECK(xtalk > 95.0, "%s L->R crosstalk too high (-%.1f dB)", m->short_badge, xtalk);

    free(bits_l); free(bits_r); free(in); free(out);
    os_destroy(ctx);
}

static void test_planner(void) {
    const int rates_384[] = { 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000 };
    const int rates_48only[] = { 48000, 96000, 192000 };
    OsPlan p;

    /* 44.1k + Max -> 352.8k (8x) */
    os_plan_target(44100, OS_ALGO_DPSS16K, OS_MULT_MAX, rates_384, 8, 7u, 0, 1, 48000, &p);
    CHECK(p.target_rate == 352800 && p.swr_rate == 44100 && p.factor == 8 && !p.is_dop,
          "Plan 44.1k Max failed: rate=%d factor=%d", p.target_rate, p.factor);

    /* 48k + DSD128 -> rebase to 44.1k -> 352.8k DoP128 */
    os_plan_target(48000, OS_ALGO_DSD128, OS_MULT_MAX, rates_384, 8, 7u, 0, 1, 48000, &p);
    CHECK(p.target_rate == 352800 && p.swr_rate == 44100 && p.is_dop == 1 && p.eff_algo == OS_ALGO_DSD128,
          "Plan 48k DSD128 failed: rate=%d dop=%d", p.target_rate, p.is_dop);

    /* DSD128 with sw_vol_fallback=1 must safely fall back to PCM (no DoP corruption!) */
    os_plan_target(44100, OS_ALGO_DSD128, OS_MULT_4X, rates_384, 8, 7u, 1, 1, 48000, &p);
    CHECK(p.is_dop == 0 && p.eff_algo == OS_ALGO_HB191 && p.target_rate == 176400,
          "Plan sw_vol DoP fallback failed: dop=%d algo=%d rate=%d", p.is_dop, p.eff_algo, p.target_rate);

    /* 44.1k on 48k-only DAC with 4x -> swr_rate=48000, target=192000 */
    os_plan_target(44100, OS_ALGO_HB191, OS_MULT_4X, rates_48only, 3, 7u, 0, 1, 48000, &p);
    CHECK(p.swr_rate == 48000 && p.target_rate == 192000 && p.factor == 4,
          "Plan 48k-only 4x failed: swr=%d target=%d factor=%d", p.swr_rate, p.target_rate, p.factor);

    printf("[PLAN] All planner matrix checks passed.\n");
}

int main(void) {
    test_planner();
    test_pcm_algo(OS_ALGO_HB191,     2, 0, 100.0);
    test_pcm_algo(OS_ALGO_HB191,     4, 1, 100.0);
    test_pcm_algo(OS_ALGO_HB191,     8, 1, 100.0);
    test_pcm_algo(OS_ALGO_MP128,     8, 0, 100.0);
    test_pcm_algo(OS_ALGO_APOD255,   8, 1, 115.0);
    test_pcm_algo(OS_ALGO_GAUSS1023, 8, 1, 115.0);
    test_pcm_algo(OS_ALGO_SOXR_LIN,  8, 1, 120.0);
    test_pcm_algo(OS_ALGO_SOXR_INT,  8, 0, 120.0);
    test_pcm_algo(OS_ALGO_DPSS16K,   8, 1, 120.0);
    test_pcm_algo(OS_ALGO_R8B_LIN,   8, 1, 125.0);
    test_pcm_algo(OS_ALGO_R8B_MIN,   8, 0, 125.0);
    test_dsd_algo(OS_ALGO_DSD64,    64);
    test_dsd_algo(OS_ALGO_DSD128,  128);
    if (g_fails == 0) {
        printf("=== ALL OVERSAMPLING ENGINE TESTS PASSED ===\n");
        return 0;
    }
    fprintf(stderr, "=== %d TEST(S) FAILED ===\n", g_fails);
    return 1;
}
