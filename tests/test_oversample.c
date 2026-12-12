/*
 * Real-Hardware ARM64 Benchmark & Precision Verification Suite for Trimui Brick (A133P):
 * - Verifies all 5 new Character/Analog filters + 6 Reference PCM filters at 8x (352.8 kHz)
 *   including 1 kHz loudness alignment (0.00 dB), 18 kHz / 20 kHz roll-off, stopband & xRT
 * - Benchmarks HQPlayer-style Decoupled Pre-Filter x DSD (DSD64 / DSD128-EC / Native DSD256)
 *   including 0 dBFS full-scale modulator stability stress tests
 * - Verifies Dynamic Look-Ahead True-Peak ISP Limiter & Lipshitz 5-tap Psychoacoustic Dither
 */
#define _POSIX_C_SOURCE 200809L
#include "../src/oversample/os_engine.h"
#include "../src/oversample/os_internal.h"
#include "../src/oversample/os_dither.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static double measure_tone_gain_db(OsFilter flt, int fs, int factor, double freq_hz) {
    const int in_n = 8192;
    float *in_buf = calloc((size_t)in_n * 2u, sizeof(float));
    if (!in_buf) return -999.0;
    const double amp = 0.5;
    for (int i = 0; i < in_n; i++) {
        float s = (float)(amp * sin(2.0 * M_PI * freq_hz * (double)i / (double)fs));
        in_buf[i * 2] = s;
        in_buf[i * 2 + 1] = s;
    }
    OsContext *ctx = os_create_v2(OS_OUT_PCM, flt, fs, factor, OS_HR_OFF, 0u);
    if (!ctx) { free(in_buf); return -999.0; }
    int out_cap = os_max_output_frames(ctx, in_n) + 16384;
    float *out_buf = malloc((size_t)out_cap * 8u);
    int out_n = os_process(ctx, in_buf, in_n, out_buf, out_cap);
    out_n += os_flush(ctx, out_buf + (size_t)out_n * 2u, out_cap - out_n);

    /* Measure RMS in steady-state middle segment via Goertzel/DFT at exact freq_hz */
    int s0 = out_n / 3, s1 = (out_n * 2) / 3;
    int len = s1 - s0;
    double re = 0.0, im = 0.0;
    double w = 2.0 * M_PI * freq_hz / (double)(fs * factor);
    for (int i = 0; i < len; i++) {
        double v = (double)out_buf[(s0 + i) * 2];
        double ang = w * (double)i;
        re += v * cos(ang);
        im += v * sin(ang);
    }
    double mag = (2.0 / (double)len) * hypot(re, im);
    double db = 20.0 * log10(mag / amp + 1e-15);

    free(out_buf);
    free(in_buf);
    os_destroy(ctx);
    return db;
}

static double measure_stopband_db(const float *out_stereo, int frames, int rate, double f_sig) {
    int N = 65536;
    if (frames < N + 4096) return 0.0;
    int start = (frames - N) / 2;
    double *re = calloc((size_t)N, sizeof(double));
    double *im = calloc((size_t)N, sizeof(double));
    if (!re || !im) { free(re); free(im); return 0.0; }

    double inv_i0 = 1.0 / os_bessel_i0(24.0);
    for (int i = 0; i < N; i++) {
        double r = (2.0 * (double)i / (double)(N - 1)) - 1.0;
        double a = 1.0 - r * r;
        double w = (a > 0.0) ? (os_bessel_i0(24.0 * sqrt(a)) * inv_i0) : 0.0;
        re[i] = (double)out_stereo[(start + i) * 2] * w;
        im[i] = 0.0;
    }
    os_fft_d(re, im, N, 0);

    int bin_sig = (int)llround(f_sig * (double)N / (double)rate);
    double sig_p = 1e-30;
    for (int k = bin_sig - 12; k <= bin_sig + 12; k++) {
        if (k >= 1 && k < N / 2) {
            double p = re[k] * re[k] + im[k] * im[k];
            if (p > sig_p) sig_p = p;
        }
    }
    int bin_lo = (int)llround(24000.0 * (double)N / (double)rate);
    double max_img = 1e-30;
    for (int k = bin_lo; k < N / 2 - 4; k++) {
        double p = re[k] * re[k] + im[k] * im[k];
        if (p > max_img) max_img = p;
    }
    free(re);
    free(im);
    return 10.0 * log10(max_img / sig_p);
}

static double measure_dsd_inband_snr(const int32_t *words, int n_words, int osr,
                                     unsigned int native_fmt, double f_sig) {
    int bpw = (native_fmt == OS_DAC_FMT_DSD_U32_BE || native_fmt == OS_DAC_FMT_DSD_U32_LE) ? 32 : 16;
    int total_bits = n_words * bpw;
    int N = 262144;
    if (total_bits < N + 16384) return 0.0;
    int start_word = ((total_bits - N) / 2) / bpw;

    double *re = calloc((size_t)N, sizeof(double));
    double *im = calloc((size_t)N, sizeof(double));
    if (!re || !im) { free(re); free(im); return 0.0; }

    double inv_i0 = 1.0 / os_bessel_i0(18.0);
    int bi = 0;
    for (int w = start_word; bi < N && w < n_words; w++) {
        if (native_fmt == 0u) {
            uint32_t raw = ((uint32_t)words[w * 2] >> 8) & 0xFFFFu;
            for (int b = 15; b >= 0 && bi < N; b--) {
                double val = ((raw >> b) & 1u) ? 1.0 : -1.0;
                double r = (2.0 * (double)bi / (double)(N - 1)) - 1.0;
                double a = 1.0 - r * r;
                double win = (a > 0.0) ? (os_bessel_i0(18.0 * sqrt(a)) * inv_i0) : 0.0;
                re[bi++] = val * win;
            }
        } else {
            const uint8_t *p = (const uint8_t *)&words[w * 2];
            uint32_t bits32 = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                              ((uint32_t)p[2] << 8) | (uint32_t)p[3];
            for (int b = 31; b >= 0 && bi < N; b--) {
                double val = ((bits32 >> b) & 1u) ? 1.0 : -1.0;
                double r = (2.0 * (double)bi / (double)(N - 1)) - 1.0;
                double a = 1.0 - r * r;
                double win = (a > 0.0) ? (os_bessel_i0(18.0 * sqrt(a)) * inv_i0) : 0.0;
                re[bi++] = val * win;
            }
        }
    }
    os_fft_d(re, im, N, 0);

    double fs_dsd = 44100.0 * (double)osr;
    int bin_sig = (int)llround(f_sig * (double)N / fs_dsd);
    int bin_lo  = (int)llround(20.0 * (double)N / fs_dsd);
    int bin_hi  = (int)llround(20000.0 * (double)N / fs_dsd);
    if (bin_lo < 2) bin_lo = 2;

    double sig_sum = 0.0, noise_sum = 1e-30;
    for (int k = bin_lo; k <= bin_hi; k++) {
        double p = re[k] * re[k] + im[k] * im[k];
        if (abs(k - bin_sig) <= 28) sig_sum += p;
        else noise_sum += p;
    }
    free(re);
    free(im);
    return 10.0 * log10(sig_sum / noise_sum);
}

static int test_dither_and_limiter(void) {
    const int N = 65536;
    const double fs = 44100.0;
    double *re_ns = calloc((size_t)N, sizeof(double));
    double *im_ns = calloc((size_t)N, sizeof(double));
    double *re_wh = calloc((size_t)N, sizeof(double));
    double *im_wh = calloc((size_t)N, sizeof(double));
    OsDitherState dst;
    memset(&dst, 0, sizeof(dst));
    os_dither_reset(&dst);
    uint32_t wrng = 0x13572468u;
    for (int i = 0; i < N; i++) {
        double x = 0.25 * sin(2.0 * M_PI * 1000.0 * (double)i / fs);
        long q_ns = os_dither_quantize_ns(&dst, 0, x, 32768.0, -32768, 32767, 0);
        long q_wh = lrint(x * 32768.0 + os_dither_tpdf(&wrng));
        double w = 0.5 * (1.0 - cos(2.0 * M_PI * (double)i / (double)(N - 1)));
        re_ns[i] = ((double)q_ns / 32768.0 - x) * w;
        re_wh[i] = ((double)q_wh / 32768.0 - x) * w;
    }
    os_fft_d(re_ns, im_ns, N, 0);
    os_fft_d(re_wh, im_wh, N, 0);
    int b1 = (int)(1500.0 * N / fs), b2 = (int)(5500.0 * N / fs);
    double p_ns = 1e-30, p_wh = 1e-30;
    for (int k = b1; k <= b2; k++) {
        p_ns += re_ns[k] * re_ns[k] + im_ns[k] * im_ns[k];
        p_wh += re_wh[k] * re_wh[k] + im_wh[k] * im_wh[k];
    }
    double drop_db = 10.0 * log10(p_wh / p_ns);
    printf("[DITHER] Lipshitz 5-tap 16-bit (1.5-5.5 kHz) noise drop vs white TPDF: +%.1f dB\n", drop_db);
    free(re_ns); free(im_ns); free(re_wh); free(im_wh);

    OsLimiter *lim = os_limiter_create(352800);
    int M = 8192;
    float *buf = calloc((size_t)M * 2u, sizeof(float));
    for (int i = 0; i < M; i++) {
        float amp = (i < 4096) ? 0.707f : 1.414f;
        float s = amp * sinf(2.0f * (float)M_PI * 1000.0f * (float)i / 352800.0f);
        buf[i * 2] = s;
        buf[i * 2 + 1] = s;
    }
    int n = os_limiter_process(lim, buf, M);
    float max_clean_err = 0.0f, max_burst_pk = 0.0f;
    int d = os_limiter_delay(lim);
    for (int i = 0; i < n; i++) {
        if (i >= 100 && i < 3500) {
            float ref = 0.707f * sinf(2.0f * (float)M_PI * 1000.0f * (float)i / 352800.0f);
            float err = fabsf(buf[i * 2] - ref);
            if (err > max_clean_err) max_clean_err = err;
        }
        if (i >= 4096) {
            float pk = fabsf(buf[i * 2]);
            if (pk > max_burst_pk) max_burst_pk = pk;
        }
    }
    printf("[LIMITER] delay=%d clean_err=%.2e burst_peak=%.5f (ceil=0.99426)\n",
           d, max_clean_err, max_burst_pk);
    os_limiter_destroy(lim);
    free(buf);
    return (drop_db > 14.0 && max_clean_err < 1e-6f && max_burst_pk <= 0.995f) ? 0 : 1;
}

int main(int argc, char **argv) {
    int dur_sec = (argc > 1) ? atoi(argv[1]) : 2;
    if (dur_sec < 2) dur_sec = 2;

    if (test_dither_and_limiter() != 0) {
        printf("FAIL: dither or limiter check failed!\n");
        return 1;
    }

    const int fs = 44100;
    const int in_total = fs * dur_sec;
    float *in_10k = calloc((size_t)in_total * 2u, sizeof(float));
    float *in_1k  = calloc((size_t)in_total * 2u, sizeof(float));
    if (!in_10k || !in_1k) return 1;

    const double f_10k = 9970.0;
    const double f_1k  = 997.0;
    for (int i = 0; i < in_total; i++) {
        float s10 = (float)(0.707 * sin(2.0 * M_PI * f_10k * (double)i / (double)fs));
        float s1  = (float)(0.707 * sin(2.0 * M_PI * f_1k  * (double)i / (double)fs));
        in_10k[i * 2] = in_10k[i * 2 + 1] = s10;
        in_1k[i * 2]  = in_1k[i * 2 + 1]  = s1;
    }

    static const int CHUNKS[3] = { 1152, 4096, 4608 };
    int failures = 0;

    printf("\n=== PART 1: PCM 8x (352.8 kHz) — 5 Character + 6 Reference Filters ===\n");
    printf("%-12s | %-7s | %-6s | %-7s | %-7s | %-7s | %-9s\n",
           "Filter", "xRT", "CPU%", "G@1kHz", "G@18kHz", "G@20kHz", "Img>24k");
    printf("-------------+---------+--------+---------+---------+---------+----------\n");

    for (int f = 0; f < OS_FLT_COUNT; f++) {
        const OsFilterMeta *fm = os_filter_meta((OsFilter)f);
        if (fm->dsd_only) continue;

        double g1  = measure_tone_gain_db((OsFilter)f, fs, 8, 1000.0);
        double g18 = measure_tone_gain_db((OsFilter)f, fs, 8, 18000.0);
        double g20 = measure_tone_gain_db((OsFilter)f, fs, 8, 20000.0);

        OsContext *ctx = os_create_v2(OS_OUT_PCM, (OsFilter)f, fs, 8, OS_HR_TRUE_PEAK, 0u);
        if (!ctx) { printf("%-12s | CREATE FAILED\n", fm->short_badge); failures++; continue; }

        int out_cap = os_max_output_frames(ctx, in_total) + 262144;
        float *out_buf = malloc((size_t)out_cap * 8u);
        double t0 = now_sec();
        int pos = 0, out_n = 0, ci = 0;
        while (pos < in_total) {
            int ch = CHUNKS[ci++ % 3];
            if (pos + ch > in_total) ch = in_total - pos;
            out_n += os_process(ctx, in_10k + (size_t)pos * 2u, ch,
                                out_buf + (size_t)out_n * 2u, out_cap - out_n);
            pos += ch;
        }
        out_n += os_flush(ctx, out_buf + (size_t)out_n * 2u, out_cap - out_n);
        double elapsed = now_sec() - t0;
        double xrt = (double)dur_sec / (elapsed > 1e-6 ? elapsed : 1e-6);
        double cpu_pct = 100.0 / xrt;
        double sb = measure_stopband_db(out_buf, out_n, fs * 8, f_10k);

        printf("%-12s | %6.2fx | %5.1f%% | %+6.2fdB | %+6.2fdB | %+6.2fdB | %7.1f dB\n",
               fm->short_badge, xrt, cpu_pct, g1, g18, g20, sb);

        /* Verify 1 kHz gain alignment within +/-0.08 dB for ALL filters */
        if (fabs(g1) > 0.08) failures++;
        /* Verify reference filters still achieve <-140 dB stopband */
        if (fm->group == OS_FGRP_REF && sb > -140.0) failures++;

        free(out_buf);
        os_destroy(ctx);
    }

    printf("\n=== PART 2: Decoupled Pre-Filter x DSD (Native DSD_U32_BE) ===\n");
    printf("%-20s | %-7s | %-6s | %-9s | %-8s\n",
           "Combo", "xRT", "CPU%", "SNR(1kHz)", "0dBFS");
    printf("---------------------+---------+--------+-----------+---------\n");

    struct { OsOutMode om; OsFilter flt; } dsd_cases[] = {
        { OS_OUT_DSD64_CLANS,    OS_FLT_DSD_DIRECT },
        { OS_OUT_DSD64_CLANS,    OS_FLT_NOS_ZOH },
        { OS_OUT_DSD64_CLANS,    OS_FLT_BESSEL_IIR },
        { OS_OUT_DSD64_CLANS,    OS_FLT_SHORT_MP },
        { OS_OUT_DSD64_CLANS,    OS_FLT_SOFT_HF },
        { OS_OUT_DSD64_TRELLIS,  OS_FLT_SHORT_MP },
        { OS_OUT_DSD128_CLANS,   OS_FLT_NOS_ZOH },
        { OS_OUT_DSD128_TRELLIS, OS_FLT_SOFT_HF },
        { OS_OUT_DSD128_TRELLIS, OS_FLT_R8B_MIN },
        { OS_OUT_DSD256_CLANS,   OS_FLT_DSD_DIRECT },
        { OS_OUT_DSD256_CLANS,   OS_FLT_NOS_ZOH },
        { OS_OUT_DSD256_CLANS,   OS_FLT_WADIA_SPLINE },
        { OS_OUT_DSD256_CLANS,   OS_FLT_BESSEL_IIR },
        { OS_OUT_DSD256_CLANS,   OS_FLT_SHORT_MP },
        { OS_OUT_DSD256_CLANS,   OS_FLT_SOFT_HF },
        { OS_OUT_DSD256_CLANS,   OS_FLT_SOXR_LIN },
        { OS_OUT_DSD256_CLANS,   OS_FLT_R8B_MIN },
        { OS_OUT_DSD256_CLANS,   OS_FLT_GAUSS_XLA },
        { OS_OUT_DSD256_CLANS,   OS_FLT_SINC_131K }
    };
    int n_cases = (int)(sizeof(dsd_cases) / sizeof(dsd_cases[0]));

    for (int idx = 0; idx < n_cases; idx++) {
        OsOutMode om = dsd_cases[idx].om;
        OsFilter flt = dsd_cases[idx].flt;
        const OsOutMeta *om_m = os_out_meta(om);
        char cbadge[48];
        os_combo_badge(om, flt, cbadge, sizeof(cbadge));

        OsContext *ctx = os_create_v2(om, flt, fs, om_m->dsd_osr, OS_HR_OFF, OS_DAC_FMT_DSD_U32_BE);
        if (!ctx) { printf("%-20s | CREATE FAILED\n", cbadge); failures++; continue; }

        int out_cap = os_max_output_frames(ctx, in_total) + 262144;
        float *out_buf = malloc((size_t)out_cap * 8u);
        double t0 = now_sec();
        int pos = 0, out_n = 0, ci = 0;
        while (pos < in_total) {
            int ch = CHUNKS[ci++ % 3];
            if (pos + ch > in_total) ch = in_total - pos;
            out_n += os_process(ctx, in_1k + (size_t)pos * 2u, ch,
                                out_buf + (size_t)out_n * 2u, out_cap - out_n);
            pos += ch;
        }
        out_n += os_flush(ctx, out_buf + (size_t)out_n * 2u, out_cap - out_n);
        double elapsed = now_sec() - t0;
        double xrt = (double)dur_sec / (elapsed > 1e-6 ? elapsed : 1e-6);
        double cpu_pct = 100.0 / xrt;
        double snr = measure_dsd_inband_snr((const int32_t *)out_buf, out_n,
                                            om_m->dsd_osr, OS_DAC_FMT_DSD_U32_BE, f_1k);

        /* 0 dBFS high-frequency square/sine stress test: feed enough frames to clear FDL latency
         * and verify modulator produces balanced non-stuck 1-bit stream */
        os_reset(ctx);
        float stress[4096 * 2];
        for (int i = 0; i < 4096; i++) {
            float v = (i < 2048) ? ((i & 1) ? 1.0f : -1.0f) /* 22.05 kHz 0 dBFS Nyquist square! */
                                 : sinf(2.0f * (float)M_PI * 19000.0f * (float)i / (float)fs);
            stress[i * 2] = stress[i * 2 + 1] = v;
        }
        int sn = 0;
        for (int rep = 0; rep < 20 && sn < 8192; rep++) {
            sn += os_process(ctx, stress, 4096, out_buf + (size_t)sn * 2u, out_cap - sn);
        }
        sn += os_flush(ctx, out_buf + (size_t)sn * 2u, out_cap - sn);
        int ones = 0, total_b = 0;
        int chk_n = (sn > 2048) ? 2048 : sn;
        const int32_t *w32 = (const int32_t *)out_buf;
        for (int i = sn - chk_n; i < sn; i++) {
            uint32_t v = (uint32_t)w32[i * 2];
            ones += __builtin_popcount(v);
            total_b += 32;
        }
        double ratio = (total_b > 0) ? ((double)ones / (double)total_b) : 0.0;
        int stress_ok = (sn > 0 && ratio > 0.35 && ratio < 0.65);

        printf("%-20s | %6.2fx | %5.1f%% | +%6.1f dB | %s\n",
               cbadge, xrt, cpu_pct, snr, stress_ok ? "STABLE" : "FAIL");
        if (snr < 105.0 || !stress_ok) failures++;

        free(out_buf);
        os_destroy(ctx);
    }

    free(in_10k);
    free(in_1k);
    printf("\nSUMMARY: failures=%d\n", failures);
    return failures ? 1 : 0;
}
