#define _GNU_SOURCE
#include <SDL.h>
#include <math.h>
#include <stdint.h>
#include "app_state.h"

/* ---------- visualizer (now playing, P3: precomputed Hann/FFT/bin/circle LUTs) ---------- */
#define VIS_N 1024
static float vis_lv[48];
static int   vis_lut_ready = 0;
static float vis_hann[VIS_N];
static int   vis_bitrev[VIS_N];
static float vis_tw_re[VIS_N / 2];
static float vis_tw_im[VIS_N / 2];
static int   vis_bin0[48], vis_bin1[48];
static float vis_tilt[48];
static float vis_circ_c[72], vis_circ_s[72];

void vis_lut_init(void) {
    if (vis_lut_ready) return;
    for (int i = 0; i < VIS_N; i++) {
        vis_hann[i] = 0.5f - 0.5f * cosf(2.f * (float)M_PI * (float)i / (float)(VIS_N - 1));
    }
    for (int i = 0, j = 0; i < VIS_N; i++) {
        vis_bitrev[i] = j;
        int bit = VIS_N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
    }
    for (int k = 0; k < VIS_N / 2; k++) {
        float ang = -2.f * (float)M_PI * (float)k / (float)VIS_N;
        vis_tw_re[k] = cosf(ang);
        vis_tw_im[k] = sinf(ang);
    }
    for (int b = 0; b < 48; b++) {
        int i0 = (int)powf(300.f, (float)b / 48.f);
        int i1 = (int)powf(300.f, (float)(b + 1) / 48.f);
        if (i1 <= i0) i1 = i0 + 1;
        if (i0 >= VIS_N / 2) i0 = VIS_N / 2 - 1;
        if (i1 > VIS_N / 2) i1 = VIS_N / 2;
        vis_bin0[b] = i0;
        vis_bin1[b] = i1;
        vis_tilt[b] = 1.f + 0.5f * (float)b / 48.f;
    }
    for (int j = 0; j < 72; j++) {
        float ang = (float)j / 72.f * 6.2831853f - 1.5707963f;
        vis_circ_c[j] = cosf(ang);
        vis_circ_s[j] = sinf(ang);
    }
    vis_lut_ready = 1;
}

static void fft_(float *re, float *im) {
    for (int i = 0; i < VIS_N; i++) {
        int j = vis_bitrev[i];
        if (i < j) { float t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; }
    }
    for (int len = 2; len <= VIS_N; len <<= 1) {
        int half = len >> 1;
        int step = VIS_N / len;
        for (int i = 0; i < VIS_N; i += len) {
            for (int k = 0; k < half; k++) {
                int a = i + k, b = a + half;
                float cr = vis_tw_re[k * step], ci = vis_tw_im[k * step];
                float vr = re[b] * cr - im[b] * ci, vi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - vr; im[b] = im[a] - vi; re[a] += vr; im[a] += vi;
            }
        }
    }
}

static void spectrum(const float *mono, float *out, int nb) {
    vis_lut_init();
    static float re[VIS_N], im[VIS_N];
    for (int i = 0; i < VIS_N; i++) { re[i] = mono[i] * vis_hann[i]; im[i] = 0.f; }
    fft_(re, im);
    if (nb > 48) nb = 48;
    const float inv_half = 1.f / (VIS_N / 2.f);
    for (int b = 0; b < nb; b++) {
        int i0 = vis_bin0[b], i1 = vis_bin1[b];
        float m2 = 0.f;
        for (int i = i0; i < i1; i++) { float p2 = re[i] * re[i] + im[i] * im[i]; if (p2 > m2) m2 = p2; }
        float m = sqrtf(m2) * inv_half;
        float lv = (20.f * log10f(m + 1e-6f) + 65.f) / 65.f;
        lv *= vis_tilt[b];
        out[b] = lv < 0.f ? 0.f : lv > 1.f ? 1.f : lv;
    }
}

void thick_line(int x0, int y0, int x1, int y1, float nx, float ny) {
    for (int o = -1; o <= 1; o++)
        SDL_RenderDrawLine(ren, x0 + (int)(nx * o), y0 + (int)(ny * o), x1 + (int)(nx * o), y1 + (int)(ny * o));
}

void draw_visualizer(int cx, int cy, int A) {
    if (!vis_mode) return;
    vis_lut_init();
    static int16_t pcm[VIS_N * 2];
    static float mono[VIS_N];
    int got = (sn.paused || !sn.valid) ? 0 : engine_peek(pcm, VIS_N);
    for (int i = 0; i < VIS_N; i++) mono[i] = i < got ? (pcm[2 * i] + pcm[2 * i + 1]) / 65536.f : 0.f;
    int r = (int)gcol[0], g = (int)gcol[1], b = (int)gcol[2];
    if (vis_mode == 2) {                                            /* waveform */
        int t0 = 0;                                                 /* start at a rising zero crossing so the shape holds still */
        for (int i = 1; i < 320; i++) if (mono[i - 1] < 0.f && mono[i] >= 0.f) { t0 = i; break; }
        enum { NP = 220 };
        int px = 0, py = H / 2, amp = H * 30 / 100;
        SDL_SetRenderDrawColor(ren, r, g, b, 210);
        for (int p = 0; p < NP; p++) {
            int s0 = t0 + p * 3;
            float v = (mono[s0] + mono[s0 + 1] + mono[s0 + 2]) / 3.f * 2.f;
            v = v < -1.f ? -1.f : v > 1.f ? 1.f : v;
            int x = p * W / (NP - 1), y = H / 2 - (int)(v * amp);
            if (p) thick_line(px, py, x, y, 0.f, 1.f);
            px = x; py = y;
        }
        return;
    }
    float lv[48];
    spectrum(mono, lv, 48);
    for (int i = 0; i < 48; i++) vis_lv[i] = lv[i] > vis_lv[i] ? lv[i] : vis_lv[i] * 0.88f;   /* fast attack, slow decay */
    if (vis_mode == 1) {                                            /* bars */
        int bw = W / 48;
        for (int i = 0; i < 48; i++) { int h = (int)(vis_lv[i] * H * 0.55f); fill(i * bw + 2, H - h, bw - 4, h, r, g, b, 150); }
    } else {                                                        /* circle */
        float r0 = A * 0.62f, maxl = A * 0.38f;
        SDL_SetRenderDrawColor(ren, r, g, b, 170);
        for (int j = 0; j < 72; j++) {
            int idx = j < 36 ? j : 71 - j;
            float c = vis_circ_c[j], sn_ = vis_circ_s[j];
            float l = vis_lv[idx * 47 / 35] * maxl + S(4);
            thick_line(cx + (int)(c * r0), cy + (int)(sn_ * r0), cx + (int)(c * (r0 + l)), cy + (int)(sn_ * (r0 + l)), -sn_, c);
        }
    }
}
