/*
 * Real-Hardware ARM64 Benchmark & Precision Verification Suite for Trimui Brick (A133P):
 * - Benchmarks all PCM (8x -> 352.8 kHz) & DSD (64/128/256, CLANS-7 & Trellis-8 EC) algorithms
 * - Measures real-time speed (xRT), stopband attenuation (dB), pop ratio, DSD in-band SNR (dB)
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

static double measure_stopband_db(const float *out_stereo, int frames, int rate, double f_sig) {
    int N = 65536;
    if (frames < N + 4096) return 0.0;
    int start = (frames - N) / 2;
    double *re = calloc((size_t)N, sizeof(double));
    double *im = calloc((size_t)N, sizeof(double));
    if (!re || !im) { free(re); free(im); return 0.0; }

    /* 4-term Blackman-Harris window (-92 dB -> wait: 7-term Blackman-Harris gives -180 dB!)
     * Actually use exact Kaiser window beta=24 (-215 dB sidelobes!) so window doesn't floor -218 dB! */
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
    /* Measure worst-case mirror image above 24 kHz */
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
    /* Extract left-channel 1-bit DSD samples into a 2^19 FFT (for DSD64/128/256) */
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
        uint32_t raw;
        if (native_fmt == 0u) {
            raw = ((uint32_t)words[w * 2] >> 8) & 0xFFFFu;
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
    /* 1. Test Lipshitz 5-tap noise shaping gain in 1-6 kHz vs plain white TPDF */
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

    /* 2. Test Dynamic Look-Ahead True-Peak ISP Limiter */
    OsLimiter *lim = os_limiter_create(352800);
    int M = 8192;
    float *buf = calloc((size_t)M * 2u, sizeof(float));
    /* First half: -3 dBFS clean sine (must be 0.000 dB bit-transparent)
     * Second half: +3 dBFS ISP overshoot burst (must be held <= 0.995) */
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
        int src_i = i; /* output sample i corresponds to input sample i (after startup skip) */
        if (src_i >= 100 && src_i < 3500) {
            float ref = 0.707f * sinf(2.0f * (float)M_PI * 1000.0f * (float)src_i / 352800.0f);
            float err = fabsf(buf[i * 2] - ref);
            if (err > max_clean_err) max_clean_err = err;
        }
        if (src_i >= 4096) {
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
    int dur_sec = (argc > 1) ? atoi(argv[1]) : 3;
    if (dur_sec < 2) dur_sec = 2;

    if (test_dither_and_limiter() != 0) {
        printf("FAIL: dither or limiter check failed!\n");
        return 1;
    }

    const int fs = 44100;
    const int in_total = fs * dur_sec;
    float *in_sig = calloc((size_t)in_total * 2u, sizeof(float));
    if (!in_sig) return 1;

    /* 10 kHz test tone (-3 dBFS, double-precision phase to avoid float32 FM spurs) */
    const double f_sig = 9970.0;
    for (int i = 0; i < in_total; i++) {
        float s = (float)(0.707 * sin(2.0 * M_PI * f_sig * (double)i / (double)fs));
        in_sig[i * 2]     = s;
        in_sig[i * 2 + 1] = s;
    }

    static const int CHUNKS[3] = { 1152, 4096, 4608 };
    printf("%-16s | %-6s | %-7s | %-7s | %-9s | %-9s\n",
           "Algorithm", "Mode", "xRT", "CPU%", "SB/SNR", "PopRatio");
    printf("-----------------+--------+---------+---------+-----------+----------\n");

    int failures = 0;
    for (int a = 1; a < OS_ALGO_COUNT; a++) {
        const OsAlgoMeta *m = os_algo_meta((OsAlgo)a);
        int factor = m->is_dsd ? m->dsd_osr : 8;
        unsigned int nfmt = m->requires_native ? OS_DAC_FMT_DSD_U32_BE : 0u;
        int hr = m->is_dsd ? OS_HR_OFF : OS_HR_TRUE_PEAK;

        OsContext *ctx = os_create_ex((OsAlgo)a, fs, factor, hr, nfmt);
        if (!ctx) {
            printf("%-16s | CREATE FAILED\n", m->short_badge);
            failures++;
            continue;
        }

        int out_cap = os_max_output_frames(ctx, in_total) + 262144;
        float *out_buf = malloc((size_t)out_cap * 8u);
        if (!out_buf) { os_destroy(ctx); return 1; }

        double t0 = now_sec();
        int pos = 0, out_n = 0, ci = 0;
        while (pos < in_total) {
            int ch = CHUNKS[ci % 3];
            ci++;
            if (pos + ch > in_total) ch = in_total - pos;
            int got = os_process(ctx, in_sig + (size_t)pos * 2u, ch,
                                 out_buf + (size_t)out_n * 2u, out_cap - out_n);
            out_n += got;
            pos += ch;
        }
        int fl = os_flush(ctx, out_buf + (size_t)out_n * 2u, out_cap - out_n);
        out_n += fl;
        double elapsed = now_sec() - t0;
        double xrt = (double)dur_sec / (elapsed > 1e-6 ? elapsed : 1e-6);
        double cpu_pct = 100.0 / xrt;

        if (!m->is_dsd) {
            double sb = measure_stopband_db(out_buf, out_n, fs * factor, f_sig);
            /* Compute pop ratio in steady-state middle half */
            int s0 = out_n / 4, s1 = out_n * 3 / 4;
            double max_step = 0.0, sum_step = 0.0;
            for (int i = s0 + 1; i < s1; i++) {
                double d = fabs((double)out_buf[i * 2] - (double)out_buf[(i - 1) * 2]);
                if (d > max_step) max_step = d;
                sum_step += d;
            }
            double avg_step = sum_step / (double)(s1 - s0 - 1);
            double pop = (avg_step > 1e-9) ? (max_step / (avg_step * 1.5707963)) : 0.0;
            printf("%-16s | PCM 8x | %6.2fx | %6.1f%% | %7.1f dB | %.3f\n",
                   m->short_badge, xrt, cpu_pct, sb, pop);
            if (sb > -140.0 || pop > 1.15) failures++;
        } else {
            double snr = measure_dsd_inband_snr((const int32_t *)out_buf, out_n,
                                                m->dsd_osr, nfmt, f_sig);
            printf("%-16s | %s | %6.2fx | %6.1f%% | +%6.1f dB | n/a\n",
                   m->short_badge, nfmt ? "NatDSD" : "DoP   ", xrt, cpu_pct, snr);
            if (snr < 110.0) failures++;
        }

        free(out_buf);
        os_destroy(ctx);
    }

    free(in_sig);
    printf("SUMMARY: failures=%d\n", failures);
    return failures ? 1 : 0;
}
