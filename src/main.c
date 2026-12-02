#define _GNU_SOURCE
#include <SDL.h>
#include <SDL_ttf.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <time.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <dirent.h>
#include <zlib.h>
#include "library.h"
#include "engine.h"
#include "browse.h"
#include "dl.h"
#include "platform.h"
#include "usbaudio_link.h"
#include "lyrics.h"
#include "i18n.h"

UiLang g_ui_lang = LANG_ZH;

#define CTL_PATH "/tmp/vibe.ctl"   /* echo toggle|play|pause|next|prev|show|quit > this */
#define PID_PATH "/tmp/vibe.pid"
#define UI_PATH  "/tmp/vibe.ui"    /* exists while the UI owns the screen (launch.sh waits on it) */
#define DEFAULT_MUSIC "/mnt/SDCARD/Music"

/* ============================ graphics state ============================ */
enum { F_S, F_M, F_L, F_XL, F_NOTE, NF };
#define NFB 10
static TTF_Font *fonts[NF];
static TTF_Font *fbf[NFB][NF];     /* fallback fonts (fonts/fb_*): Arabic, Hebrew, Thai, ... */
static int nfb;
static SDL_Window *win;
static SDL_Renderer *ren;
static int W = 1024, H = 768;
static float sc = 1.f;
#define S(x) ((int)((x) * sc + 0.5f))

static const SDL_Color WHITE = { 255, 255, 255, 255 };
static const SDL_Color GRAY  = { 170, 170, 182, 255 };
static const SDL_Color DIM   = { 120, 120, 132, 255 };
static const SDL_Color ACCENT = { 100, 210, 150, 255 };

/* ---------- text cache (P2: 512-slot 8-way Hash LRU + 128-slot width cache) ---------- */
#define TCN     512
#define TC_WAYS 8
#define WCN     128
#define WC_WAYS 4
typedef struct { uint32_t h, col, last_use; int font, maxw, w, hgt; char *s; SDL_Texture *t; } TC;
typedef struct { uint32_t h, last_use; int font, w; char *s; } WC;
static TC tc[TCN];
static uint32_t tc_clock;
static WC wc[WCN];
static uint32_t wc_clock;

static uint32_t fnv1a_str(const char *s) {
    uint32_t h = 2166136261u;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) h = (h ^ *p) * 16777619u;
    return h;
}

static void tc_clear(void) {
    for (int i = 0; i < TCN; i++) {
        if (tc[i].t) SDL_DestroyTexture(tc[i].t);
        free(tc[i].s);
        memset(&tc[i], 0, sizeof tc[i]);
    }
    tc_clock = 0;
    for (int i = 0; i < WCN; i++) {
        free(wc[i].s);
        memset(&wc[i], 0, sizeof wc[i]);
    }
    wc_clock = 0;
}

/* ---- per-character font fallback (SDL_ttf has none built in) ---- */
static int u8next(const char **pp) {
    const unsigned char *p = (const unsigned char *)*pp; int cp, n;
    if (p[0] < 0x80) { cp = p[0]; n = 1; }
    else if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) { cp = ((p[0] & 0x1F) << 6) | (p[1] & 0x3F); n = 2; }
    else if ((p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) { cp = ((p[0] & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); n = 3; }
    else if ((p[0] & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 && (p[3] & 0xC0) == 0x80) { cp = ((p[0] & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F); n = 4; }
    else { cp = 0xFFFD; n = 1; }
    *pp += n;
    return cp;
}
static TTF_Font *font_for(int f, int cp) {
    if (cp <= 0x20 || cp > 0xFFFF || TTF_GlyphIsProvided(fonts[f], (Uint16)cp)) return fonts[f];
    for (int j = 0; j < nfb; j++) if (fbf[j][f] && TTF_GlyphIsProvided(fbf[j][f], (Uint16)cp)) return fbf[j][f];
    return fonts[f];
}
typedef struct { TTF_Font *ft; char s[640]; int len; } Run;
static Run runs_[24];
static int split_runs(int f, const char *s) {
    int n = 0;
    for (const char *p = s; *p; ) {
        const char *nx = p; int cp = u8next(&nx);
        TTF_Font *ft = font_for(f, cp);
        if (n == 0 || runs_[n - 1].ft != ft) {
            if (n == 24) break;
            runs_[n].ft = ft; runs_[n].len = 0; runs_[n].s[0] = 0; n++;
        }
        Run *r = &runs_[n - 1];
        int l = (int)(nx - p);
        if (r->len + l < (int)sizeof r->s - 1) { memcpy(r->s + r->len, p, (size_t)l); r->len += l; r->s[r->len] = 0; }
        p = nx;
    }
    return n;
}
static int chain_width_raw(int f, const char *s) {
    if (f < 0 || f >= NF || !fonts[f] || !s || !*s) return 0;
    int total = 0, n = split_runs(f, s);
    for (int i = 0; i < n; i++) { int w = 0; TTF_SizeUTF8(runs_[i].ft, runs_[i].s, &w, NULL); total += w; }
    return total;
}
static int chain_width(int f, const char *s) {
    if (f < 0 || f >= NF || !fonts[f] || !s || !*s) return 0;
    uint32_t h = fnv1a_str(s) ^ (uint32_t)(f * 2654435761u);
    int base = (int)((h ^ (h >> 7)) & (WCN - 1)) & ~(WC_WAYS - 1);
    int evict = base;
    uint32_t oldest = 0xFFFFFFFFu;
    for (int k = 0; k < WC_WAYS; k++) {
        int i = base + k;
        if (wc[i].s && wc[i].h == h && wc[i].font == f && !strcmp(wc[i].s, s)) {
            wc[i].last_use = ++wc_clock;
            return wc[i].w;
        }
        if (!wc[i].s) { evict = i; oldest = 0; }
        else if (wc[i].last_use < oldest) { oldest = wc[i].last_use; evict = i; }
    }
    int w = chain_width_raw(f, s);
    WC *e = &wc[evict];
    free(e->s);
    e->s = strdup(s);
    if (e->s) { e->h = h; e->font = f; e->w = w; e->last_use = ++wc_clock; }
    return w;
}
static SDL_Surface *render_chain(int f, const char *s, SDL_Color c) {
    int n = split_runs(f, s);
    if (n == 0) return NULL;
    if (n == 1) return TTF_RenderUTF8_Blended(runs_[0].ft, runs_[0].s, c);
    SDL_Surface *part[24];
    int w = 0, h = TTF_FontHeight(fonts[f]), asc = TTF_FontAscent(fonts[f]);
    TTF_Font *fts[24];
    for (int i = 0; i < n; i++) {
        fts[i] = runs_[i].ft;
        part[i] = TTF_RenderUTF8_Blended(runs_[i].ft, runs_[i].s, c);
        if (part[i]) { w += part[i]->w; if (part[i]->h > h) h = part[i]->h; }
    }
    SDL_Surface *out = SDL_CreateRGBSurfaceWithFormat(0, w > 0 ? w : 1, h, 32, SDL_PIXELFORMAT_ARGB8888);
    if (out) {
        SDL_FillRect(out, NULL, 0);
        int x = 0;
        for (int i = 0; i < n; i++) {
            if (!part[i]) continue;
            int dy = asc - TTF_FontAscent(fts[i]); if (dy < 0) dy = 0;
            SDL_Rect d = { x, dy, 0, 0 };
            SDL_SetSurfaceBlendMode(part[i], SDL_BLENDMODE_NONE);       /* straight copy onto the transparent target */
            SDL_BlitSurface(part[i], NULL, out, &d);
            x += part[i]->w;
        }
    }
    for (int i = 0; i < n; i++) if (part[i]) SDL_FreeSurface(part[i]);
    return out;
}
/* Word-wrap (breaks inside long words, e.g. CJK) into one surface; max 8 lines.
   Uses TTF_GlyphMetrics stepping to avoid O(L^2) full-line re-measurement. */
static SDL_Surface *render_wrapped(int f, const char *s, int maxw, SDL_Color c) {
    enum { MAXL = 8 };
    static char line[MAXL][400];
    char cur[400]; int nl = 0, cl = 0, lastsp = -1, est_w = 0;
    int fh = TTF_FontHeight(fonts[f]);
    if (fh <= 0) fh = 24;
    cur[0] = 0;
    const char *p = s;
    while (*p && nl < MAXL) {
        const char *nx = p; int cp = u8next(&nx), n = (int)(nx - p);
        if (cp == '\r') { p = nx; continue; }
        if (cp == '\n') { memcpy(line[nl++], cur, (size_t)cl + 1); cl = 0; cur[0] = 0; lastsp = -1; est_w = 0; p = nx; continue; }
        if (cl + n >= (int)sizeof cur - 1) { memcpy(line[nl++], cur, (size_t)cl + 1); cl = 0; cur[0] = 0; lastsp = -1; est_w = 0; if (nl >= MAXL) break; }
        memcpy(cur + cl, p, (size_t)n); cl += n; cur[cl] = 0;
        if (cp == ' ') lastsp = cl - 1;
        int adv = 0;
        TTF_Font *gft = font_for(f, cp);
        if (cp <= 0xFFFF && gft && TTF_GlyphMetrics(gft, (Uint16)cp, NULL, NULL, NULL, NULL, &adv) == 0 && adv > 0) est_w += adv;
        else est_w += fh;
        if (cl > n && est_w > maxw) {
            int real_w = chain_width_raw(f, cur);
            if (real_w <= maxw) {
                est_w = real_w;
            } else {
                if (lastsp > 0) {
                    memcpy(line[nl], cur, (size_t)lastsp); line[nl][lastsp] = 0; nl++;
                    int rem = cl - (lastsp + 1);
                    memmove(cur, cur + lastsp + 1, (size_t)rem + 1); cl = rem;
                } else {
                    memcpy(line[nl], cur, (size_t)(cl - n)); line[nl][cl - n] = 0; nl++;
                    memcpy(cur, p, (size_t)n); cur[n] = 0; cl = n;
                }
                lastsp = -1;
                est_w = cl > 0 ? chain_width_raw(f, cur) : 0;
            }
        }
        p = nx;
    }
    if (cl > 0 && nl < MAXL) memcpy(line[nl++], cur, (size_t)cl + 1);
    if (nl == 0) return NULL;
    SDL_Surface *ls[MAXL]; int w = 1, skip = TTF_FontLineSkip(fonts[f]);
    for (int i = 0; i < nl; i++) { ls[i] = render_chain(f, line[i], c); if (ls[i] && ls[i]->w > w) w = ls[i]->w; }
    SDL_Surface *out = SDL_CreateRGBSurfaceWithFormat(0, w, skip * nl, 32, SDL_PIXELFORMAT_ARGB8888);
    if (out) {
        SDL_FillRect(out, NULL, 0);
        for (int i = 0; i < nl; i++) if (ls[i]) {
            SDL_SetSurfaceBlendMode(ls[i], SDL_BLENDMODE_NONE);
            SDL_Rect d = { 0, i * skip, 0, 0 };
            SDL_BlitSurface(ls[i], NULL, out, &d);
        }
    }
    for (int i = 0; i < nl; i++) if (ls[i]) SDL_FreeSurface(ls[i]);
    return out;
}

#define WRAP 0x100
static TC *text_get(int fw, const char *s, int maxw, SDL_Color c) {
    int wrap = fw & WRAP, f = fw & 0xff;
    if (!ren || f < 0 || f >= NF || !fonts[f] || !s || !*s) return NULL;
    uint32_t col = ((uint32_t)c.a << 24) | ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | c.b;
    uint32_t h = fnv1a_str(s) ^ (uint32_t)(fw * 131 + maxw * 7) ^ col;
    /* 8-way set-associative O(1) hash lookup + LRU eviction */
    int base = (int)((h ^ (h >> 9)) & (TCN - 1)) & ~(TC_WAYS - 1);
    int evict = base;
    uint32_t oldest = 0xFFFFFFFFu;
    for (int k = 0; k < TC_WAYS; k++) {
        int i = base + k;
        if (tc[i].t && tc[i].h == h && tc[i].font == fw && tc[i].maxw == maxw && tc[i].col == col && !strcmp(tc[i].s, s)) {
            tc[i].last_use = ++tc_clock;
            return &tc[i];
        }
        if (!tc[i].t) { evict = i; oldest = 0; }
        else if (tc[i].last_use < oldest) { oldest = tc[i].last_use; evict = i; }
    }
    SDL_Surface *sf = NULL;
    if (wrap) {
        sf = render_wrapped(f, s, maxw, c);
    } else {
        char buf[640];
        snprintf(buf, sizeof buf, "%s", s);
        if (maxw > 0 && chain_width(f, buf) > maxw) {
            /* O(log L) binary search over UTF-8 codepoint boundaries */
            size_t offs[640];
            int ncp = 0;
            size_t blen = strlen(buf);
            for (size_t pos = 0; pos < blen && ncp < 639; ) {
                offs[ncp++] = pos;
                pos++;
                while (pos < blen && (((unsigned char)buf[pos]) & 0xC0) == 0x80) pos++;
            }
            offs[ncp] = blen;
            int lo = 0, hi = ncp - 1, best = -1;
            while (lo <= hi) {
                int mid = lo + (hi - lo) / 2;
                char t[656];
                size_t keep = offs[mid];
                if (keep > 635) keep = 635;
                memcpy(t, buf, keep);
                memcpy(t + keep, "\xE2\x80\xA6", 4);
                if (chain_width_raw(f, t) <= maxw) { best = mid; lo = mid + 1; }
                else hi = mid - 1;
            }
            if (best > 0) {
                size_t keep = offs[best];
                if (keep > 635) keep = 635;
                memcpy(buf + keep, "\xE2\x80\xA6", 4);
            } else {
                snprintf(buf, sizeof buf, "\xE2\x80\xA6");
            }
        }
        sf = render_chain(f, buf, c);
    }
    if (!sf) return NULL;
    TC *e = &tc[evict];
    if (e->t) SDL_DestroyTexture(e->t);
    free(e->s);
    memset(e, 0, sizeof *e);
    e->t = SDL_CreateTextureFromSurface(ren, sf);
    e->w = sf->w; e->hgt = sf->h;
    SDL_FreeSurface(sf);
    if (!e->t) return NULL;
    e->s = strdup(s);
    if (!e->s) { SDL_DestroyTexture(e->t); e->t = NULL; return NULL; }
    e->h = h; e->col = col; e->font = fw; e->maxw = maxw; e->last_use = ++tc_clock;
    return e;
}

/* align: 0 left, 1 center, 2 right (x is the anchor) */
static int draw_text(int f, const char *s, int x, int y, int maxw, int align, SDL_Color c) {
    TC *t = text_get(f, s, maxw, c);
    if (!t) return 0;
    SDL_Rect d = { x, y, t->w, t->hgt };
    if (align == 1) d.x = x - t->w / 2; else if (align == 2) d.x = x - t->w;
    SDL_RenderCopy(ren, t->t, NULL, &d);
    return t->w;
}

static int draw_text_a(int f, const char *s, int x, int y, int maxw, int align, SDL_Color c, int alpha) {
    if (alpha <= 0) return 0;
    if (alpha >= 255) return draw_text(f, s, x, y, maxw, align, c);
    TC *t = text_get(f, s, maxw, c);
    if (!t) return 0;
    SDL_Rect d = { x, y, t->w, t->hgt };
    if (align == 1) d.x = x - t->w / 2; else if (align == 2) d.x = x - t->w;
    SDL_SetTextureAlphaMod(t->t, (Uint8)alpha);
    SDL_RenderCopy(ren, t->t, NULL, &d);
    SDL_SetTextureAlphaMod(t->t, 255);
    return t->w;
}

static int draw_text_vcenter(int f, const char *s, int x, int box_y, int box_h, int maxw, int align, SDL_Color c) {
    int fh = (f >= 0 && f < NF && fonts[f]) ? TTF_FontHeight(fonts[f]) : S(24);
    int y = box_y + (box_h - fh) / 2;
    return draw_text(f, s, x, y, maxw, align, c);
}

static int draw_text_vcenter_a(int f, const char *s, int x, int box_y, int box_h, int maxw, int align, SDL_Color c, int alpha) {
    int fh = (f >= 0 && f < NF && fonts[f]) ? TTF_FontHeight(fonts[f]) : S(24);
    int y = box_y + (box_h - fh) / 2;
    return draw_text_a(f, s, x, y, maxw, align, c, alpha);
}

/* V3/P2: Selected-item smooth marquee (0.8s hold, 36px/s scroll, clipped, zero idle 30fps burn) */
#define MARQUEE_SLOTS 4
typedef struct { uint32_t key; Uint32 t0; uint32_t last_frame; } MarqueeSlot;
static MarqueeSlot g_mq_slots[MARQUEE_SLOTS];
static Uint32      g_marquee_next_ms = 0;

static void marquee_schedule(Uint32 target_ms) {
    if (g_marquee_next_ms == 0 || (int32_t)(target_ms - g_marquee_next_ms) < 0) {
        g_marquee_next_ms = target_ms;
    }
}

static int draw_text_marquee(int f, const char *s, int x, int y, int maxw, SDL_Color c) {
    if (!ren || !s || !*s || maxw <= 0) return 0;
    TC *t = text_get(f, s, 0, c);
    if (!t) return 0;
    if (t->w <= maxw) {
        SDL_Rect d = { x, y, t->w, t->hgt };
        SDL_RenderCopy(ren, t->t, NULL, &d);
        return 0;
    }
    uint32_t k = fnv1a_str(s) ^ (uint32_t)(f * 131 + maxw * 17 + x * 7 + y * 3);
    Uint32 now = SDL_GetTicks();
    int slot = -1, oldest = 0;
    for (int i = 0; i < MARQUEE_SLOTS; i++) {
        if (g_mq_slots[i].key == k) { slot = i; break; }
        if (g_mq_slots[i].last_frame < g_mq_slots[oldest].last_frame) oldest = i;
    }
    if (slot < 0) {
        slot = oldest;
        g_mq_slots[slot].key = k;
        g_mq_slots[slot].t0 = now;
    }
    g_mq_slots[slot].last_frame = frame_no;
    Uint32 elapsed = now - g_mq_slots[slot].t0;
    int overflow = t->w - maxw + S(16);
    Uint32 pause_start = 800u, pause_end = 1000u;
    int spd = S(36); if (spd < 18) spd = 18;
    Uint32 scroll_ms = (Uint32)((overflow * 1000) / spd);
    if (scroll_ms < 400u) scroll_ms = 400u;
    Uint32 cycle = pause_start + scroll_ms + pause_end;
    Uint32 phase = elapsed % cycle;
    int offset = 0;
    if (phase < pause_start) {
        offset = 0;
        marquee_schedule(now + (pause_start - phase));
    } else if (phase < pause_start + scroll_ms) {
        Uint32 p = phase - pause_start;
        offset = (int)((Uint64)overflow * p / scroll_ms);
        marquee_schedule(now + 33u);
    } else {
        offset = overflow;
        marquee_schedule(now + (cycle - phase));
    }
    SDL_bool had_clip = SDL_RenderIsClipEnabled(ren);
    SDL_Rect prev_clip;
    if (had_clip) SDL_RenderGetClipRect(ren, &prev_clip);
    SDL_Rect clip = { x, y, maxw, t->hgt + 2 };
    if (had_clip) {
        SDL_Rect inter;
        if (SDL_IntersectRect(&prev_clip, &clip, &inter)) SDL_RenderSetClipRect(ren, &inter);
        else { SDL_RenderSetClipRect(ren, &prev_clip); return 1; }
    } else {
        SDL_RenderSetClipRect(ren, &clip);
    }
    SDL_Rect d = { x - offset, y, t->w, t->hgt };
    SDL_RenderCopy(ren, t->t, NULL, &d);
    SDL_RenderSetClipRect(ren, had_clip ? &prev_clip : NULL);
    return 1;
}

static int draw_text_wrap(int f, const char *s, int x, int y, int w, int maxh, SDL_Color c) {
    TC *t = text_get(f | WRAP, s, w, c);
    if (!t) return 0;
    int h = t->hgt > maxh ? maxh : t->hgt, sw = t->w > w ? w : t->w;
    SDL_Rect src = { 0, 0, sw, h }, d = { x, y, sw, h };
    SDL_RenderCopy(ren, t->t, &src, &d);
    return h;
}

/* ---------- primitives (P1: 9-Slice SDF anti-aliased rounded textures) ---------- */
static void fill(int x, int y, int w, int h, int r, int g, int b, int a) {
    if (!ren || w <= 0 || h <= 0) return;
    SDL_SetRenderDrawColor(ren, r, g, b, a);
    SDL_Rect d = { x, y, w, h };
    SDL_RenderFillRect(ren, &d);
}
static SDL_Texture *get_round_fill_tex(void);
static void circle_a(int cx, int cy, int r, int cr, int cg, int cb, int ca) {
    if (!ren || r <= 0 || ca <= 0) return;
    if (ca > 255) ca = 255;
    SDL_Texture *tex = get_round_fill_tex();
    if (tex) {
        SDL_SetTextureColorMod(tex, (Uint8)cr, (Uint8)cg, (Uint8)cb);
        SDL_SetTextureAlphaMod(tex, (Uint8)ca);
        SDL_Rect d = { cx - r, cy - r, r * 2, r * 2 };
        SDL_RenderCopy(ren, tex, NULL, &d);
        return;
    }
    SDL_SetRenderDrawColor(ren, cr, cg, cb, ca);
    for (int dy = -r; dy <= r; dy++) {
        int dx = (int)sqrtf((float)(r * r - dy * dy));
        SDL_RenderDrawLine(ren, cx - dx, cy + dy, cx + dx, cy + dy);
    }
}
static void circle(int cx, int cy, int r, int cr, int cg, int cb) {
    circle_a(cx, cy, r, cr, cg, cb, 255);
}
static void tri_a(int cx, int cy, int h, int dir, int r, int g, int b, int a) {   /* dir +1 right, -1 left */
    if (!ren || h <= 0 || a <= 0) return;
    if (a > 255) a = 255;
    SDL_SetRenderDrawColor(ren, r, g, b, a);
    for (int i = 0; i < h; i++) {
        float f = 1.f - fabsf((i - h / 2.f) / (h / 2.f));
        int len = (int)(f * h * 0.9f);
        int y = cy - h / 2 + i;
        int x0 = cx - (int)(h * 0.35f) * dir;
        SDL_RenderDrawLine(ren, x0, y, x0 + len * dir, y);
    }
}
static void tri(int cx, int cy, int h, int dir, int r, int g, int b) {
    tri_a(cx, cy, h, dir, r, g, b, 255);
}

/* ============================ thumbnails / art ============================ */
#define THUMB_CAP 150
static SDL_Texture **th_tex; static uint8_t *th_state; static uint32_t *th_used, *th_col;
static int th_loaded, inflight, th_n, lbusy; static uint32_t frame_no;
static SDL_Texture *now_tex, *blur_tex;
typedef struct { SDL_Texture *tex; int sz, n; } GlowSlot;
static GlowSlot glow_slots[2];
static int glow_next_slot = 0;
static SDL_Texture *g_wifi_tex = NULL;
static int g_wifi_tex_sz = 0;
static uint32_t now_col;
static int now_wanted = -1, now_state;      /* 0 none, 1 pending, 2 loaded, 3 no art */

typedef struct { int song, kind, size; char path[512]; } Job;
typedef struct { int song, kind, ok; Img img; } Res;
#define QN 64
static Job jq[QN]; static int jq_n;
static Res rq[QN]; static int rq_n;
static pthread_mutex_t lmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t lcv = PTHREAD_COND_INITIALIZER;
static pthread_cond_t lcv_idle = PTHREAD_COND_INITIALIZER;
static int lquit; static pthread_t loader_thr;

/* ---------- P4: compressed disk thumbnail cache (cache/thumbs/, 40MB cap, mtime LRU prune) ---------- */
#define THB_MAGIC      0x54484231u
#define THB_DIR        "cache/thumbs"
#define THB_MAX_BYTES  (40ULL * 1024ULL * 1024ULL)
#define THB_TRIM_BYTES (32ULL * 1024ULL * 1024ULL)

typedef struct { char name[48]; time_t mt; size_t sz; } ThbFile;
static int cmp_thb_mt(const void *a, const void *b) {
    const ThbFile *x = (const ThbFile *)a, *y = (const ThbFile *)b;
    return (x->mt > y->mt) - (x->mt < y->mt);
}

static int thumb_disk_key(const char *song_path, int size, char *out_path, size_t out_n) {
    struct stat st;
    if (!song_path || !song_path[0] || stat(song_path, &st) != 0) return 0;
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)song_path; *p; p++) {
        h ^= (uint64_t)(*p);
        h *= 1099511628211ULL;
    }
    uint64_t meta[3] = { (uint64_t)st.st_mtime, (uint64_t)st.st_size, (uint64_t)size };
    const unsigned char *mp = (const unsigned char *)meta;
    for (size_t i = 0; i < sizeof(meta); i++) {
        h ^= (uint64_t)mp[i];
        h *= 1099511628211ULL;
    }
    snprintf(out_path, out_n, "%s/%016llx.thb", THB_DIR, (unsigned long long)h);
    return 1;
}

static int thumb_disk_load(const char *thb_path, int size, Img *out) {
    FILE *f = fopen(thb_path, "rb");
    if (!f) return -1;
    uint32_t hdr[3];
    if (fread(hdr, sizeof(uint32_t), 3, f) != 3 || hdr[0] != THB_MAGIC || (int)hdr[1] != size) {
        fclose(f);
        return -1;
    }
    size_t raw_bytes = (size_t)size * (size_t)size * 4;
    uint32_t zlen = hdr[2];
    if (zlen == 0 || (size_t)zlen > raw_bytes + 4096) { fclose(f); return -1; }
    uint8_t *zbuf = malloc(zlen);
    uint8_t *px = malloc(raw_bytes);
    if (!zbuf || !px) { free(zbuf); free(px); fclose(f); return -1; }
    int ok = (fread(zbuf, 1, zlen, f) == zlen);
    fclose(f);
    if (ok) {
        uLongf dlen = (uLongf)raw_bytes;
        if (uncompress(px, &dlen, zbuf, (uLong)zlen) == Z_OK && dlen == (uLongf)raw_bytes) {
            free(zbuf);
            out->px = px;
            out->size = size;
            return 0;
        }
    }
    free(zbuf);
    free(px);
    return -1;
}

static void thumb_disk_prune_if_needed(void) {
    DIR *dp = opendir(THB_DIR);
    if (!dp) return;
    ThbFile *arr = NULL;
    int n = 0, cap = 0;
    unsigned long long total = 0;
    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char full[128];
        if (snprintf(full, sizeof(full), "%s/%s", THB_DIR, de->d_name) >= (int)sizeof(full)) continue;
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        total += (unsigned long long)st.st_size;
        if (n == cap) {
            int nc = cap ? cap * 2 : 256;
            ThbFile *na = realloc(arr, (size_t)nc * sizeof(ThbFile));
            if (!na) break;
            arr = na; cap = nc;
        }
        snprintf(arr[n].name, sizeof(arr[n].name), "%s", de->d_name);
        arr[n].mt = st.st_mtime;
        arr[n].sz = (size_t)st.st_size;
        n++;
    }
    closedir(dp);
    if (total > THB_MAX_BYTES && n > 0) {
        qsort(arr, (size_t)n, sizeof(ThbFile), cmp_thb_mt);
        for (int i = 0; i < n && total > THB_TRIM_BYTES; i++) {
            char full[128];
            snprintf(full, sizeof(full), "%s/%s", THB_DIR, arr[i].name);
            if (unlink(full) == 0) {
                total = (total > (unsigned long long)arr[i].sz) ? (total - (unsigned long long)arr[i].sz) : 0;
            }
        }
    }
    free(arr);
}

static void thumb_disk_save(const char *thb_path, const Img *im) {
    static int dir_ok = 0;
    static unsigned writes = 0;
    if (!dir_ok) { mkdir("cache", 0755); mkdir(THB_DIR, 0755); dir_ok = 1; }
    size_t raw_bytes = (size_t)im->size * (size_t)im->size * 4;
    uLongf zbound = compressBound((uLong)raw_bytes);
    uint8_t *zbuf = malloc((size_t)zbound);
    if (!zbuf) return;
    uLongf zlen = zbound;
    if (compress2(zbuf, &zlen, im->px, (uLong)raw_bytes, Z_BEST_SPEED) != Z_OK) {
        free(zbuf);
        return;
    }
    char tmp[160];
    snprintf(tmp, sizeof(tmp), "%s.tmp", thb_path);
    FILE *f = fopen(tmp, "wb");
    if (f) {
        uint32_t hdr[3] = { THB_MAGIC, (uint32_t)im->size, (uint32_t)zlen };
        int ok = (fwrite(hdr, sizeof(uint32_t), 3, f) == 3 && fwrite(zbuf, 1, (size_t)zlen, f) == (size_t)zlen);
        fclose(f);
        if (ok) rename(tmp, thb_path);
        else unlink(tmp);
    }
    free(zbuf);
    if ((++writes & 63u) == 0u) thumb_disk_prune_if_needed();
}

static void *loader_main(void *a) {
    (void)a;
    thumb_disk_prune_if_needed();
    for (;;) {
        pthread_mutex_lock(&lmu);
        while (!lquit && jq_n == 0) pthread_cond_wait(&lcv, &lmu);
        if (lquit) { pthread_mutex_unlock(&lmu); break; }
        Job j = jq[0]; memmove(&jq[0], &jq[1], (size_t)(jq_n - 1) * sizeof(Job)); jq_n--; lbusy = 1;
        pthread_mutex_unlock(&lmu);
        Res r; memset(&r, 0, sizeof r);
        r.song = j.song; r.kind = j.kind;
        if (j.path[0]) {
            if (j.kind == 0) {
                char thb_path[128];
                int has_key = thumb_disk_key(j.path, j.size, thb_path, sizeof(thb_path));
                if (has_key && thumb_disk_load(thb_path, j.size, &r.img) == 0) {
                    r.ok = 1;
                } else if (art_extract(j.path, j.size, &r.img) == 0) {
                    r.ok = 1;
                    if (has_key) thumb_disk_save(thb_path, &r.img);
                }
            } else {
                r.ok = art_extract(j.path, j.size, &r.img) == 0;
            }
        }
        pthread_mutex_lock(&lmu);
        if (rq_n < QN) rq[rq_n++] = r; else if (r.ok) free(r.img.px);
        lbusy = 0;
        pthread_cond_broadcast(&lcv_idle);
        pthread_mutex_unlock(&lmu);
    }
    return NULL;
}

static void loader_clear_thumbs(void) {
    pthread_mutex_lock(&lmu);
    int w = 0;
    for (int i = 0; i < jq_n; i++) {
        if (jq[i].kind == 0) {
            int s = jq[i].song;
            if (s >= 0 && s < th_n && th_state && th_state[s] == 1) {
                th_state[s] = 0;
                if (inflight > 0) inflight--;
            }
        } else {
            jq[w++] = jq[i];
        }
    }
    jq_n = w;
    pthread_mutex_unlock(&lmu);
}

static void request_thumb(int song, int size) {
    if (song < 0 || song >= g_nsongs || th_state[song] != 0 || inflight >= 24) return;
    pthread_mutex_lock(&lmu);
    if (jq_n >= QN) {
        /* Evict oldest tail thumbnail job to make room for newly visible item */
        if (jq[QN - 1].kind == 0) {
            int old_s = jq[QN - 1].song;
            if (old_s >= 0 && old_s < th_n && th_state[old_s] == 1) {
                th_state[old_s] = 0;
                if (inflight > 0) inflight--;
            }
            jq_n--;
        }
    }
    if (jq_n < QN) {
        /* LIFO priority for visible thumbnails, right after any kind==1 now-playing art jobs */
        int pos = 0;
        while (pos < jq_n && jq[pos].kind == 1) pos++;
        if (pos < jq_n) memmove(&jq[pos + 1], &jq[pos], (size_t)(jq_n - pos) * sizeof(Job));
        Job *j = &jq[pos];
        j->song = song; j->kind = 0; j->size = size;
        snprintf(j->path, sizeof j->path, "%s", g_songs[song].path);
        jq_n++;
        th_state[song] = 1; inflight++;
        pthread_cond_signal(&lcv);
    }
    pthread_mutex_unlock(&lmu);
}
static void request_now(int song, int size) {
    if (song < 0 || song >= g_nsongs) return;
    pthread_mutex_lock(&lmu);
    if (jq_n < QN) {
        memmove(&jq[1], &jq[0], (size_t)jq_n * sizeof(Job));
        jq[0].song = song; jq[0].kind = 1; jq[0].size = size;
        snprintf(jq[0].path, sizeof jq[0].path, "%s", g_songs[song].path);
        jq_n++;
        pthread_cond_signal(&lcv);
    }
    pthread_mutex_unlock(&lmu);
}

static SDL_Texture *tex_from_px(const Img *im) {
    SDL_Texture *t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, im->size, im->size);
    if (t) { SDL_UpdateTexture(t, NULL, im->px, im->size * 4); SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND); }
    return t;
}

/* Round the corners of a square RGBA image by fading alpha. */
static void round_corners_r(Img *im, float r) {
    int n = im->size;
    if (r < 1.f) return;
    if (r > n * 0.5f) r = n * 0.5f;
    for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) {
        if (!((x < r || x >= n - r) && (y < r || y >= n - r))) continue;
        float cx = x < r ? r : n - r, cy = y < r ? r : n - r;
        float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
        float d = sqrtf(dx * dx + dy * dy) - r, a = d <= -0.5f ? 1.f : d >= 0.5f ? 0.f : 0.5f - d;
        im->px[((size_t)y * n + x) * 4 + 3] = (uint8_t)(a * 255.f + 0.5f);
    }
}
static void round_corners(Img *im) {
    round_corners_r(im, im->size * 0.12f);
}

/* Saturated "neon" version of the art's dominant color, packed 0xRRGGBB. */
static uint32_t neon_color(const Img *im) {
    double R = 0, G = 0, B = 0, Wt = 0;
    for (int y = 0; y < im->size; y += 4) for (int x = 0; x < im->size; x += 4) {
        const uint8_t *p = im->px + ((size_t)y * im->size + x) * 4;
        int mx = p[0] > p[1] ? p[0] : p[1]; if (p[2] > mx) mx = p[2];
        int mn = p[0] < p[1] ? p[0] : p[1]; if (p[2] < mn) mn = p[2];
        double w = (mx - mn) + 16.0; if (mx < 40) w *= 0.1;
        R += p[0] * w; G += p[1] * w; B += p[2] * w; Wt += w;
    }
    if (Wt <= 0) return 0x00DCFF;
    double r = R / Wt / 255, g = G / Wt / 255, b = B / Wt / 255;
    double mx = fmax(r, fmax(g, b)), mn = fmin(r, fmin(g, b)), d = mx - mn, h = 0, sat = mx > 0 ? d / mx : 0;
    if (d > 0) {
        if (mx == r) h = fmod((g - b) / d, 6); else if (mx == g) h = (b - r) / d + 2; else h = (r - g) / d + 4;
        h /= 6; if (h < 0) h += 1;
    }
    if (sat > 0.12) sat = fmax(sat, 0.8); else sat = 0.0;        /* gray art -> white glow */
    double v = 1.0, c = v * sat, hh = h * 6, xx = c * (1 - fabs(fmod(hh, 2) - 1)), m = v - c, rr, gg, bb;
    if (hh < 1) { rr = c; gg = xx; bb = 0; } else if (hh < 2) { rr = xx; gg = c; bb = 0; }
    else if (hh < 3) { rr = 0; gg = c; bb = xx; } else if (hh < 4) { rr = 0; gg = xx; bb = c; }
    else if (hh < 5) { rr = xx; gg = 0; bb = c; } else { rr = c; gg = 0; bb = xx; }
    return ((uint32_t)((rr + m) * 255) << 16) | ((uint32_t)((gg + m) * 255) << 8) | (uint32_t)((bb + m) * 255);
}

/* Gaussian-style blur: shrink to 64x64, then three box-blur passes (approximates a Gaussian). */
static SDL_Texture *make_blur(const Img *im) {
    enum { N = 64, R = 4 };
    static uint8_t a[N * N * 4], b[N * N * 4];
    for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {
        int x0 = x * im->size / N, x1 = (x + 1) * im->size / N, y0 = y * im->size / N, y1 = (y + 1) * im->size / N;
        if (x1 <= x0) x1 = x0 + 1;
        if (y1 <= y0) y1 = y0 + 1;
        long s[3] = { 0, 0, 0 }; int cnt = 0;
        for (int yy = y0; yy < y1; yy++) for (int xx = x0; xx < x1; xx++) {
            const uint8_t *p = im->px + ((size_t)yy * im->size + xx) * 4;
            s[0] += p[0]; s[1] += p[1]; s[2] += p[2]; cnt++;
        }
        uint8_t *o = a + (y * N + x) * 4;
        o[0] = s[0] / cnt; o[1] = s[1] / cnt; o[2] = s[2] / cnt; o[3] = 255;
    }
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {      /* horizontal a -> b */
            int s[3] = { 0, 0, 0 };
            for (int k = -R; k <= R; k++) { int xx = x + k; xx = xx < 0 ? 0 : xx >= N ? N - 1 : xx;
                const uint8_t *p = a + (y * N + xx) * 4; s[0] += p[0]; s[1] += p[1]; s[2] += p[2]; }
            uint8_t *o = b + (y * N + x) * 4; o[0] = s[0] / (2 * R + 1); o[1] = s[1] / (2 * R + 1); o[2] = s[2] / (2 * R + 1); o[3] = 255;
        }
        for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {      /* vertical b -> a */
            int s[3] = { 0, 0, 0 };
            for (int k = -R; k <= R; k++) { int yy = y + k; yy = yy < 0 ? 0 : yy >= N ? N - 1 : yy;
                const uint8_t *p = b + (yy * N + x) * 4; s[0] += p[0]; s[1] += p[1]; s[2] += p[2]; }
            uint8_t *o = a + (y * N + x) * 4; o[0] = s[0] / (2 * R + 1); o[1] = s[1] / (2 * R + 1); o[2] = s[2] / (2 * R + 1); o[3] = 255;
        }
    }
    SDL_Texture *t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, N, N);
    if (t) SDL_UpdateTexture(t, NULL, a, N * 4);
    return t;
}

/* Drop queued art jobs and wait for the loader to go idle (before the song list is replaced). */
static void loader_quiesce(void) {
    pthread_mutex_lock(&lmu);
    jq_n = 0;
    while (lbusy) pthread_cond_wait(&lcv_idle, &lmu);
    for (int i = 0; i < rq_n; i++) if (rq[i].ok) free(rq[i].img.px);
    rq_n = 0;
    pthread_mutex_unlock(&lmu);
    inflight = 0;
}
/* (Re)allocate the per-song texture/state arrays for the current g_nsongs. */
static void thumbs_realloc(void) {
    if (th_tex) for (int i = 0; i < th_n; i++) if (th_tex[i]) SDL_DestroyTexture(th_tex[i]);
    free(th_tex); free(th_state); free(th_used); free(th_col);
    th_n = g_nsongs;
    th_tex = calloc(th_n ? th_n : 1, sizeof(SDL_Texture *));
    th_state = calloc(th_n ? th_n : 1, 1);
    th_used = calloc(th_n ? th_n : 1, sizeof(uint32_t));
    th_col = calloc(th_n ? th_n : 1, sizeof(uint32_t));
    th_loaded = 0;
    if (now_tex) { SDL_DestroyTexture(now_tex); now_tex = NULL; }
    if (blur_tex) { SDL_DestroyTexture(blur_tex); blur_tex = NULL; }
    now_wanted = -1; now_state = 0;
}

static int loader_poll(void) {
    int got = 0;
    for (;;) {
        Res r;
        pthread_mutex_lock(&lmu);
        if (!rq_n) { pthread_mutex_unlock(&lmu); break; }
        r = rq[0]; memmove(&rq[0], &rq[1], (size_t)(rq_n - 1) * sizeof(Res)); rq_n--;
        pthread_mutex_unlock(&lmu);
        got = 1;
        if (r.song < 0 || r.song >= th_n) { if (r.ok) free(r.img.px); continue; }
        if (r.kind == 0) {
            if (inflight > 0) inflight--;
            if (ren && th_state[r.song] == 1) {
                if (r.ok) {
                    if (th_loaded >= THUMB_CAP) {          /* evict least-recently drawn */
                        int best = -1; uint32_t bu = 0xffffffffu;
                        for (int i = 0; i < g_nsongs; i++)
                            if (th_state[i] == 2 && th_used[i] < bu && th_used[i] + 2 < frame_no) { best = i; bu = th_used[i]; }
                        if (best >= 0) { SDL_DestroyTexture(th_tex[best]); th_tex[best] = NULL; th_state[best] = 0; th_loaded--; }
                    }
                    round_corners(&r.img);
                    th_tex[r.song] = tex_from_px(&r.img);
                    th_state[r.song] = th_tex[r.song] ? 2 : 3;
                    th_used[r.song] = frame_no;
                    th_col[r.song] = neon_color(&r.img);
                    if (th_tex[r.song]) th_loaded++;
                } else th_state[r.song] = 3;
            }
        } else if (ren && r.song == now_wanted && now_state == 1) {
            if (r.ok) {
                blur_tex = make_blur(&r.img);
                now_col = neon_color(&r.img);
                float nr = (float)S(16);
                if (nr > r.img.size * 0.12f) nr = r.img.size * 0.12f;
                round_corners_r(&r.img, nr);
                now_tex = tex_from_px(&r.img);
                now_state = 2;
            }
            else now_state = 3;
        }
        if (r.ok) free(r.img.px);
    }
    return got;
}

/* ============================ platform bits (delegated to platform.c) ============================ */
static int bl_default = 128;
static int screen_ioctl = 1, screen_backlight = 0;
static int dim_brightness_cfg = 2, dim_overlay_alpha_cfg = 165, led_dim_scale_cfg = 15;

/* ============================ input ============================ */
enum { BT_UP, BT_DOWN, BT_LEFT, BT_RIGHT, BT_A, BT_B, BT_X, BT_Y, BT_L1, BT_R1, BT_SELECT, BT_START, BT_MENU, BT_L2, BT_R2, BT_COUNT };
/* Joystick button indices (TrimUI Brick stock mapping). Override in buttons.ini. */
static int jmap[BT_COUNT] = { -1, -1, -1, -1, 1, 0, 3, 2, 4, 5, 6, 7, 8, -1, -1 };
static const char *bt_names[BT_COUNT] = { "UP", "DOWN", "LEFT", "RIGHT", "A", "B", "X", "Y", "L1", "R1", "SELECT", "START", "MENU", "L2", "R2" };

/* ---- global hotkeys (work while the player is hidden / in background) ---- */
enum { HK_PAUSE, HK_NEXT, HK_PREV, HK_N };
typedef struct { unsigned mask; int hold, armed, fired; Uint32 t0; } Hotkey;
static Hotkey hks[HK_N];
static int jsmap[BT_COUNT] = { -1, -1, -1, -1, 1, 0, 3, 2, 4, 5, 6, 7, 8, -1, -1 };   /* /dev/input/js0 button numbers */
static int audio_log = 0;
static int led_screen_off = 0;    /* "LEDs dark while the screen is off" (buttons.ini) */
static int start_dim = 0;         /* 1 = START directly enters Dim/Night mode; 0 = Shuffle/Album (long-press SELECT or MENU for Dim) */
static int toast_on = 1, clock_12h = 0, vis_ms = 33;     /* vis_ms: milliseconds per visualizer frame */
static int axis_l2 = 2, axis_r2 = 5;      /* L2/R2 triggers are analog axes on the Brick */

static int bt_from_name(const char *n) {
    for (int i = 0; i < BT_COUNT; i++) if (!strcasecmp(n, bt_names[i])) return i;
    return -1;
}
static void parse_hk(Hotkey *h, const char *v) {      /* "MENU+R1" or "MENU+SELECT@800" (hold ms) */
    char b[64]; snprintf(b, sizeof b, "%s", v);
    b[strcspn(b, "\r\n")] = 0;
    h->mask = 0; h->hold = 0; h->armed = h->fired = 0;
    char *at = strchr(b, '@'); if (at) { *at = 0; h->hold = atoi(at + 1); }
    for (char *t = strtok(b, "+ \t"); t; t = strtok(NULL, "+ \t")) {
        int i = bt_from_name(t);
        if (i >= BT_A) h->mask |= 1u << i;
    }
}

static void load_buttons(void) {
    parse_hk(&hks[HK_PAUSE], "MENU+START");
    parse_hk(&hks[HK_NEXT],  "MENU+R1");
    parse_hk(&hks[HK_PREV],  "MENU+L1");
    FILE *f = fopen("buttons.ini", "r");
    if (!f) return;
    char line[300];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '='); if (!eq || line[0] == '#') continue;
        *eq = 0; const char *val = eq + 1; int v = atoi(val);
        line[strcspn(line, " \t")] = 0;
        if (!strcasecmp(line, "screen_ioctl")) { screen_ioctl = v; continue; }
        if (!strcasecmp(line, "screen_backlight")) { screen_backlight = v; continue; }
        if (!strcasecmp(line, "screen_blank")) { /* never blank fb0 on Brick Stock OS */ continue; }
        if (!strcasecmp(line, "dim_brightness")) { dim_brightness_cfg = v; continue; }
        if (!strcasecmp(line, "dim_overlay_alpha")) { dim_overlay_alpha_cfg = v; continue; }
        if (!strcasecmp(line, "led_dim_scale")) { led_dim_scale_cfg = v; continue; }
        if (!strcasecmp(line, "start_dim")) { start_dim = v != 0; continue; }
        if (!strcasecmp(line, "audio_log"))    { audio_log = v; continue; }
        if (!strcasecmp(line, "led_screen_off")) { led_screen_off = v; continue; }
        if (!strcasecmp(line, "vis_sync_ms"))  { engine_set_vis_sync(v); continue; }
        if (!strcasecmp(line, "vis_ms"))       { vis_ms = v < 16 ? 16 : v > 200 ? 200 : v; continue; }
        if (!strcasecmp(line, "clock_12h"))    { clock_12h = v; continue; }
        if (!strcasecmp(line, "screen_off_cmd")) { /* disabled for security: /dev/disp ioctl handles screen off */ continue; }
        if (!strcasecmp(line, "screen_on_cmd"))  { /* disabled for security: /dev/disp ioctl handles screen on */ continue; }
        if (!strncasecmp(line, "js_", 3)) { int i = bt_from_name(line + 3); if (i >= BT_A) jsmap[i] = v; continue; }
        if (!strcasecmp(line, "hk_pause")) { parse_hk(&hks[HK_PAUSE], val); continue; }
        if (!strcasecmp(line, "hk_next"))  { parse_hk(&hks[HK_NEXT], val);  continue; }
        if (!strcasecmp(line, "hk_prev"))  { parse_hk(&hks[HK_PREV], val);  continue; }
        if (!strcasecmp(line, "toast"))    { toast_on = v; continue; }
        if (!strcasecmp(line, "axis_l2"))  { axis_l2 = v; continue; }
        if (!strcasecmp(line, "axis_r2"))  { axis_r2 = v; continue; }
        if (!strcasecmp(line, "brightness")) { bl_default = v; continue; }
        int i = bt_from_name(line); if (i >= BT_A) jmap[i] = v;
    }
    fclose(f);
    platform_set_display_opts(screen_ioctl, screen_backlight, bl_default, NULL, NULL);
    platform_set_dim_opts(dim_brightness_cfg, dim_overlay_alpha_cfg, led_dim_scale_cfg);
    platform_led_set_screen_off_dark(led_screen_off);
}

/* ============================ app state ============================ */
enum { SCR_GRID, SCR_NOW, SCR_SEARCH, SCR_EQ, SCR_TAGS, SCR_PLNAME, SCR_USB_AUDIO, SCR_USB_DAC_DETAIL };
enum {
    M_RESUME, M_RESUME_LAST, M_BG, M_QUIT, M_USB_MTP, M_THEME, M_RESCAN, M_SEARCH,
    M_EQ, M_TAGS, M_ADDPL, M_LANG,
    M_QUEUE, M_SLEEP, M_FAV, M_RG, M_LYRICS, M_LRC_OFFSET, M_SORT,
    M_KEEP_AWAKE, M_ECO, M_CPU, M_LED, M_DIM, M_USB_AUDIO,
    M_SUB_AUDIO, M_SUB_HW, M_CONTROLS
};
static int scr = SCR_GRID, dirty = 1, pending_song = -1, anim;
static int menu_open, menu_col, menu_sel;
static int menu_l_ids[14], menu_l_n, menu_r_ids[14], menu_r_n;
static int menu_target_song = -1;
static int sub_open = 0, sub_sel = 0, sub_ids[12], sub_n = 0;  /* 1=Audio & EQ, 2=Hardware & Power */
static int controls_open = 0, controls_scroll = 0;            /* Controls guide popup modal */
static int eq_ret_scr = SCR_NOW;
static Uint32 g_now_active_ms = 0, g_clean_last_ms = 0;       /* 5s idle minimal Now Playing UI */
static float  g_clean_t = 0.0f;                               /* 0.0 = full UI, 1.0 = minimal UI */
static int    g_clean_animating = 0;
static int bg, want_quit, dbg;
static int g_keep_awake_cfg = 1;
static int g_poweroff_modal = 0, g_poweroff_sel = 0; /* 0 = Cancel, 1 = Save & Poweroff */
static Uint32 g_dim_last_a_ms = 0;
static char g_dim_eq_saved_id[32] = "";
static UsbLinkConfig g_usb_cfg = { 1, 1, 1, USB_HOTPLUG_MODE_FULL, USB_DIM_EQ_NONE, 1 };
static UsbDacDetail g_dac_detail;
static int g_dac_detail_scroll = 0;
static int g_usb_sel = 0, g_usb_prev_scr = SCR_GRID;
#define USB_OPT_COUNT 9
static const char *music_root = DEFAULT_MUSIC;
/* what was playing last time (resume.cfg), and how the current queue was built (so it can be rebuilt) */
static int q_kind;                                        /* 1=Songs, 2=Album+rest, 3=Whole lib, 4=Playlist, 5=Folder */
static char q_pl_name[64], rs_pl_name[64];
static char q_folder_dir[512], rs_folder_dir[512];
static int rs_valid, rs_kind, rs_shuffle, rs_repeat; static double rs_pos; static char rs_path[512];
static Uint32 last_input;            /* ticks of the last button event (for audio.log) */
static int usb_on, usb_dirty;      /* USB Music (MTP) mode; dirty = library may have changed */
static int vis_mode;               /* 0 off, 1 bars, 2 waveform, 3 circle */
typedef struct { char name[40]; uint32_t color, bg, bar, color2; int has_bg, has_bar, has_c2; } Theme;   /* color2 (optional) turns the glow into a gradient */   /* color 0 = follow the album art */
static Theme themes[64]; static int nthemes, theme_cur;
static int theme_open, theme_sel, theme_top, theme_orig;
static int pick_open, pick_sel, pick_top;                 /* "Add to playlist" picker */
static int queue_open, queue_sel, queue_top;              /* U3: Current play queue modal */
static int *g_qbuf = NULL; static int g_qbuf_n = 0, g_qbuf_cur = -1;

/* U1: Sleep timer with 15-second linear volume fade-out */
enum { SLEEP_OFF = 0, SLEEP_15M, SLEEP_30M, SLEEP_45M, SLEEP_60M, SLEEP_TRACK, SLEEP_ALBUM, SLEEP_COUNT };
static int    g_sleep_mode = SLEEP_OFF;
static Uint32 g_sleep_end_ms = 0;

/* U4: Synced / unsynced lyrics */
static Lyrics g_lrc;
static int    g_lrc_song = -1;
static int    g_lrc_view = 0;
static int    g_lrc_scroll = 0;
static float  g_lrc_offset = 0.0f;

/* U5: Async UsbAudio daemon launch & async tag save */
static int            g_usb_launching = 0;
static int            g_usb_launch_enter_scr = 0;
static volatile int   g_tag_saving = 0;
static volatile int   g_tag_save_rc = 0;
static char           g_tag_save_err[160] = "";
static pthread_t      g_tag_thr;
static int            g_tag_thr_active = 0;

/* U6: In-memory folder browser & letter jump bubble */
static char         g_dir_stack[8][512];
static FolderEntry *g_fent = NULL;
static int          g_nfent = 0;
static char         g_fent_dir[512] = "\x01";
static char         g_jump_char[8] = "";
static Uint32       g_jump_t = 0;

#define FAV_PL_NAME "Favorites"
#define TINT_ALPHA 204                                    /* Now Playing: strength (0-255) of the theme-colored veil over the blurred art; alternate themes only */

/* themes that were renamed keep working from an old themes.ini / settings.cfg */
static const char *theme_alias(const char *n) {
    static const char *const m[][2] = { { "Gawr Gura", "Shark" }, { "Nanashi Mumei", "Owl" }, { "Shiori Novella", "Archiver" }, { "Mori Calliope", "Death" } };
    for (unsigned i = 0; i < sizeof m / sizeof m[0]; i++) if (!strcasecmp(n, m[i][0])) return m[i][1];
    return n;
}
static void themes_init(void) {
    static const struct { const char *n; uint32_t c, c2; } d[] = {
        { "Default", 0, 0 }, { "Monet Purple", 0xD0BCFF, 0 }, { "Monet Blue", 0xA8C8FF, 0 }, { "Monet Teal", 0x7FD6CC, 0 },
        { "Monet Green", 0x9FD89C, 0 }, { "Monet Orange", 0xFFB77A, 0 }, { "Monet Rose", 0xFFB0C8, 0 }, { "Detective", 0xD9A441, 0 },
        { "Jerboa", 0xE8956A, 0 }, { "Shark", 0x4FA3FF, 0 }, { "Fish", 0x5EC2B0, 0 }, { "Priestess", 0x9C63D6, 0 }, { "Phoenix", 0xFF6A1F, 0 },
        { "Death", 0xA8203F, 0 }, { "Hope", 0xD86BD0, 0 }, { "Warden", 0x2F5FE0, 0 }, { "Rat", 0xFF4B55, 0 }, { "Nature", 0x6BD66F, 0 },
        { "Tapir", 0xC4CAD6, 0 }, { "Owl", 0xD9B38C, 0 }, { "Orca", 0x22C1D6, 0 }, { "Space", 0xFFE06B, 0 }, { "Archiver", 0x9B7BFF, 0 },
        { "Demon", 0xC2185B, 0 }, { "Rock", 0xE1A0C8, 0 }, { "Hellhounds", 0xF78FB3, 0x8FD3FF }, { "Queen", 0xE02845, 0 },
        { "Snow Leopard", 0xA9C7E8, 0 }, { "Automaton", 0x7FC4B0, 0 }, { "Gremlin", 0xA6E34B, 0 },
    };
    int have_ini = 0;                                /* a themes.ini with at least one theme is the whole list (plus Default); the built-ins are only used without one */
    { FILE *tf = fopen("themes.ini", "r"); char tl[96];
      if (tf) { while (fgets(tl, sizeof tl, tf)) if (tl[0] != '#' && strchr(tl, '=')) { have_ini = 1; break; } fclose(tf); } }
    for (unsigned i = 0; i < sizeof d / sizeof d[0]; i++) { if (i > 0 && have_ini) break; snprintf(themes[nthemes].name, sizeof themes[0].name, "%s", d[i].n); themes[nthemes].color = d[i].c; themes[nthemes].color2 = d[i].c2; themes[nthemes].has_c2 = d[i].c2 != 0; nthemes++; }
    FILE *f = fopen("themes.ini", "r");              /* optional: "Name=RRGGBB" overrides or adds themes */
    if (!f) return;
    char line[96];
    while (fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        char *eq = strchr(s, '='); if (!eq || s[0] == '#') continue;
        *eq = 0;
        char *e = eq;
        while (e > s && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
        if (!s[0]) continue;
        uint32_t c[4] = { 0, 0, 0, 0 }; int ok[4] = { 0, 0, 0, 0 }, n = 0;     /* glow[,background[,bars[,glow2]]]  -- empty field = automatic */
        for (char *p = eq + 1; n < 4; ) {
            char *end; c[n] = (uint32_t)strtoul(p, &end, 16) & 0xFFFFFF; ok[n] = end != p; n++;
            while (*end == ' ' || *end == '\t') end++;
            if (*end != ',') break;
            p = end + 1;
        }
        if (!ok[0]) continue;
        int found = -1; const char *tname = theme_alias(s);
        for (int i = 0; i < nthemes; i++) if (!strcasecmp(themes[i].name, tname)) found = i;
        if (found < 0 && nthemes < 64) { found = nthemes++; snprintf(themes[found].name, sizeof themes[0].name, "%s", tname); }
        if (found > 0) { themes[found].color = c[0]; themes[found].has_bg = ok[1]; themes[found].bg = c[1]; themes[found].has_bar = ok[2]; themes[found].bar = c[2]; themes[found].has_c2 = ok[3]; themes[found].color2 = c[3]; }
    }
    fclose(f);
}
static uint32_t pick_color(uint32_t art) { return theme_cur > 0 ? themes[theme_cur].color : art; }
/* kind 0 = background, 1 = top/bottom bars (and menu boxes). Default theme keeps its fixed colors;
   other themes use the explicit color from themes.ini, or a dark shade of the glow color. */
static void theme_rgb(int kind, int dr, int dg, int db, int *r, int *g, int *b) {
    if (theme_cur <= 0) { *r = dr; *g = dg; *b = db; return; }
    const Theme *t = &themes[theme_cur];
    if (kind == 0 ? t->has_bg : t->has_bar) {
        uint32_t c = kind == 0 ? t->bg : t->bar;
        *r = (c >> 16) & 255; *g = (c >> 8) & 255; *b = c & 255; return;
    }
    float k = kind == 0 ? 0.09f : 0.20f;
    *r = (int)(((t->color >> 16) & 255) * k); *g = (int)(((t->color >> 8) & 255) * k); *b = (int)((t->color & 255) * k);
}
static void settings_save(void) {
    FILE *f = fopen("settings.cfg.tmp", "w"); if (!f) return;
    fprintf(f, "theme=%s\nvis=%d\nled=%d\nled_mode=%d\nlang=%s\nkeep_awake=%d\neco_mode=%d\ncpu_mode=%d\n",
            themes[theme_cur].name, vis_mode, platform_led_get_mode() != LED_MODE_OFF ? 1 : 0,
            (int)platform_led_get_mode(), g_ui_lang == LANG_ZH ? "zh" : "en",
            g_keep_awake_cfg, (int)platform_eco_get_mode(), (int)platform_cpu_get_mode());
    fprintf(f, "usb_link_enabled=%d\nusb_hi_res_32bit=%d\nusb_native_rate=%d\nusb_hotplug_mode=%d\nusb_dim_eq_preset=%d\nusb_bypass_builtin_eq=%d\nreplaygain=%d\nsort_mode=%d\nlrc_view=%d\neq=",
            g_usb_cfg.enabled, g_usb_cfg.hi_res_32bit, g_usb_cfg.native_rate,
            g_usb_cfg.hotplug_mode, g_usb_cfg.dim_eq_preset, g_usb_cfg.auto_bypass_builtin_eq,
            (int)engine_get_replaygain_mode(), (int)browse_get_sort(), g_lrc_view);
    for (int k = 0; k < 10; k++) fprintf(f, "%d%s", (int)lroundf(engine_eq_get(k)), k < 9 ? "," : "\n");
    fflush(f);
    fclose(f);
    rename("settings.cfg.tmp", "settings.cfg");
}
static void settings_load(void) {
    FILE *f = fopen("settings.cfg", "r"); if (!f) return;
    char line[128];
    int has_led_mode = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "vis=", 4)) vis_mode = atoi(line + 4) & 3;
        else if (!strncmp(line, "led_mode=", 9)) {
            int m = atoi(line + 9);
            if (m >= 0 && m < LED_MODE_COUNT) { platform_led_set_mode((LedMode)m); has_led_mode = 1; }
        }
        else if (!strncmp(line, "led=", 4)) {
            if (!has_led_mode) platform_led_set_mode(atoi(line + 4) ? LED_MODE_VU : LED_MODE_OFF);
        }
        else if (!strncmp(line, "lang=", 5)) {
            g_ui_lang = (!strcasecmp(line + 5, "en")) ? LANG_EN : LANG_ZH;
        }
        else if (!strncmp(line, "keep_awake=", 11)) g_keep_awake_cfg = atoi(line + 11) != 0;
        else if (!strncmp(line, "eco_mode=", 9)) {
            int m = atoi(line + 9);
            if (m >= 0 && m < ECO_MODE_COUNT) platform_eco_set_mode((EcoMode)m);
        }
        else if (!strncmp(line, "cpu_mode=", 9)) {
            int m = atoi(line + 9);
            if (m >= 0 && m < CPU_MODE_COUNT) platform_cpu_set_mode((CpuMode)m);
        }
        else if (!strncmp(line, "usb_link_enabled=", 17)) g_usb_cfg.enabled = atoi(line + 17) != 0;
        else if (!strncmp(line, "usb_hi_res_32bit=", 17)) g_usb_cfg.hi_res_32bit = atoi(line + 17) != 0;
        else if (!strncmp(line, "usb_native_rate=", 16))  g_usb_cfg.native_rate = atoi(line + 16) != 0;
        else if (!strncmp(line, "usb_hotplug_mode=", 17)) {
            int m = atoi(line + 17);
            if (m >= 0 && m < USB_HOTPLUG_MODE_COUNT) g_usb_cfg.hotplug_mode = m;
        }
        else if (!strncmp(line, "usb_dim_eq_preset=", 18)) {
            int m = atoi(line + 18);
            if (m >= 0 && m < USB_DIM_EQ_COUNT) g_usb_cfg.dim_eq_preset = m;
        }
        else if (!strncmp(line, "usb_bypass_builtin_eq=", 22)) g_usb_cfg.auto_bypass_builtin_eq = atoi(line + 22) != 0;
        else if (!strncmp(line, "replaygain=", 11)) {
            int m = atoi(line + 11);
            if (m >= 0 && m < RG_COUNT) engine_set_replaygain_mode((ReplayGainMode)m);
        }
        else if (!strncmp(line, "sort_mode=", 10)) {
            int m = atoi(line + 10);
            if (m >= 0 && m < SORT_MODE_COUNT) browse_set_sort((BrowseSortMode)m);
        }
        else if (!strncmp(line, "lrc_view=", 9)) g_lrc_view = atoi(line + 9) != 0;
        else if (!strncmp(line, "eq=", 3)) { char *p = line + 3; for (int k = 0; k < 10 && *p; k++) { engine_eq_set(k, (float)atoi(p)); char *c = strchr(p, ','); if (!c) break; p = c + 1; } }
        else if (!strncmp(line, "theme=", 6)) { const char *tn = theme_alias(line + 6); for (int i = 0; i < nthemes; i++) if (!strcasecmp(themes[i].name, tn)) theme_cur = i; }
    }
    fclose(f);
}
static Snap sn;
static Uint32 ev_base;
static int g_cols = 4, g_rows = 2, g_T, g_gx, g_x0, g_rowh, g_vis = 2, g_lrow = 104, g_lvis = 6;

static void grid_layout(void) {
    int area = H - S(60) - S(40);
    g_rowh = (area - S(40)) / g_rows;                 /* room above row 1 for the raised selection */
    g_T = g_rowh - S(66) - S(8);                      /* tile = row minus label space */
    int tw = (W - S(40)) / g_cols - S(8);
    if (g_T > tw) g_T = tw;
    g_gx = S(8);                                      /* tiles nearly touching */
    g_x0 = (W - (g_cols * g_T + (g_cols - 1) * g_gx)) / 2;
    g_vis = g_rows;
    g_lrow = S(104);
    g_lvis = area / g_lrow; if (g_lvis < 1) g_lvis = 1;
}

/* ---------- gfx lifecycle ---------- */
static const char *FONT_PATHS[] = {
    "fonts/font.otf",
    "fonts/font.ttf",
    "/mnt/SDCARD/Apps/SonataBrick/fonts/font.otf",
    "/mnt/SDCARD/Apps/Vibe/fonts/font.otf",
    "/mnt/SDCARD/Apps/FileManager/res/DroidSansFallback.ttf",
    NULL
};

static void round_gfx_prewarm(void);
static void vis_lut_init(void);

static int gfx_init(void) {
    if (SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK) < 0) return -1;
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");
    int w = 1024, h = 768; SDL_DisplayMode dm;
    if (SDL_GetCurrentDisplayMode(0, &dm) == 0) { w = dm.w; h = dm.h; }
    win = SDL_CreateWindow("Vibe", 0, 0, w, h, SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN);
    if (!win) return -1;
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) return -1;
    SDL_GetRendererOutputSize(ren, &W, &H);
    sc = H / 768.f;
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_ShowCursor(SDL_DISABLE);
    int px[NF] = { S(20), S(25), S(32), S(42), S(130) };
    for (int i = 0; i < NF; i++)
        for (int p = 0; FONT_PATHS[p] && !fonts[i]; p++) fonts[i] = TTF_OpenFont(FONT_PATHS[p], px[i]);
    nfb = 0;
    glob_t fg;
    if (glob("fonts/fb_*", 0, NULL, &fg) == 0) {
        for (size_t k = 0; k < fg.gl_pathc && nfb < NFB; k++) {
            int any = 0;
            for (int i = 0; i < NF; i++) { if (i == F_NOTE) continue; fbf[nfb][i] = TTF_OpenFont(fg.gl_pathv[k], px[i]); if (fbf[nfb][i]) any = 1; }
            if (any) nfb++;
        }
        globfree(&fg);
    }
    for (int i = 0; i < SDL_NumJoysticks(); i++) SDL_JoystickOpen(i);
    round_gfx_prewarm();
    vis_lut_init();
    grid_layout();
    return 0;
}

/* Cached anti-aliased 9-slice rounded primitives (P1 & V1) */
#define R_FILL_RAD 32
#define R_OUTLINE_CACHE_N 24
#define R_GLOW_CACHE_N 12
typedef struct { int r, t; SDL_Texture *tex; } RoundOutlineSlot;
typedef struct { int r, sp; SDL_Texture *tex; } RoundGlowSlot;
static SDL_Texture *g_round_fill_tex = NULL;
static RoundOutlineSlot g_round_outlines[R_OUTLINE_CACHE_N];
static int g_round_outline_next = 0;
static RoundGlowSlot g_round_glows[R_GLOW_CACHE_N];
static int g_round_glow_next = 0;

static void round_cache_clear(void) {
    if (g_round_fill_tex) { SDL_DestroyTexture(g_round_fill_tex); g_round_fill_tex = NULL; }
    for (int i = 0; i < R_OUTLINE_CACHE_N; i++) {
        if (g_round_outlines[i].tex) { SDL_DestroyTexture(g_round_outlines[i].tex); g_round_outlines[i].tex = NULL; }
        g_round_outlines[i].r = 0; g_round_outlines[i].t = 0;
    }
    g_round_outline_next = 0;
    for (int i = 0; i < R_GLOW_CACHE_N; i++) {
        if (g_round_glows[i].tex) { SDL_DestroyTexture(g_round_glows[i].tex); g_round_glows[i].tex = NULL; }
        g_round_glows[i].r = 0; g_round_glows[i].sp = 0;
    }
    g_round_glow_next = 0;
}

static SDL_Texture *get_round_fill_tex(void) {
    if (g_round_fill_tex || !ren) return g_round_fill_tex;
    const int sz = R_FILL_RAD * 2;
    uint8_t *px = malloc((size_t)sz * (size_t)sz * 4);
    if (!px) return NULL;
    float r = (float)R_FILL_RAD;
    for (int y = 0; y < sz; y++) {
        float dy = (float)y + 0.5f - r;
        for (int x = 0; x < sz; x++) {
            float dx = (float)x + 0.5f - r;
            float d = sqrtf(dx * dx + dy * dy) - (r - 0.5f);
            float a = (d <= -0.5f) ? 1.f : (d >= 0.5f) ? 0.f : (0.5f - d);
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            o[0] = 255; o[1] = 255; o[2] = 255; o[3] = (uint8_t)(a * 255.f + 0.5f);
        }
    }
    g_round_fill_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, sz, sz);
    if (g_round_fill_tex) {
        SDL_UpdateTexture(g_round_fill_tex, NULL, px, sz * 4);
        SDL_SetTextureBlendMode(g_round_fill_tex, SDL_BLENDMODE_BLEND);
    }
    free(px);
    return g_round_fill_tex;
}

static SDL_Texture *get_round_outline_tex(int r, int t) {
    if (!ren || r <= 0 || t <= 0) return NULL;
    for (int i = 0; i < R_OUTLINE_CACHE_N; i++)
        if (g_round_outlines[i].tex && g_round_outlines[i].r == r && g_round_outlines[i].t == t)
            return g_round_outlines[i].tex;
    int sz = r * 2;
    uint8_t *px = malloc((size_t)sz * (size_t)sz * 4);
    if (!px) return NULL;
    float fr = (float)r, inner = fr - (float)t;
    for (int y = 0; y < sz; y++) {
        float dy = (float)y + 0.5f - fr;
        for (int x = 0; x < sz; x++) {
            float dx = (float)x + 0.5f - fr;
            float d = sqrtf(dx * dx + dy * dy);
            float a_out = (d <= fr - 0.5f) ? 1.f : (d >= fr + 0.5f) ? 0.f : (fr + 0.5f - d);
            float a_in = (inner <= 0.f) ? 1.f : (d >= inner + 0.5f) ? 1.f : (d <= inner - 0.5f) ? 0.f : (d - (inner - 0.5f));
            float a = a_out * a_in;
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            o[0] = 255; o[1] = 255; o[2] = 255; o[3] = (uint8_t)(a * 255.f + 0.5f);
        }
    }
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, sz, sz);
    if (tex) {
        SDL_UpdateTexture(tex, NULL, px, sz * 4);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        RoundOutlineSlot *slot = &g_round_outlines[g_round_outline_next];
        g_round_outline_next = (g_round_outline_next + 1) % R_OUTLINE_CACHE_N;
        if (slot->tex) SDL_DestroyTexture(slot->tex);
        slot->r = r; slot->t = t; slot->tex = tex;
    }
    free(px);
    return tex;
}

static SDL_Texture *get_round_glow_tex(int r, int spread) {
    if (!ren || spread <= 0) return NULL;
    if (r < 2) r = 2;
    if (r > 48) r = 48;
    if (spread > 48) spread = 48;
    for (int i = 0; i < R_GLOW_CACHE_N; i++)
        if (g_round_glows[i].tex && g_round_glows[i].r == r && g_round_glows[i].sp == spread)
            return g_round_glows[i].tex;
    int q = r + spread, sz = q * 2;
    uint8_t *px = malloc((size_t)sz * (size_t)sz * 4);
    if (!px) return NULL;
    float fq = (float)q, fr = (float)r, fsp = (float)spread;
    for (int y = 0; y < sz; y++) {
        float dy = (float)y + 0.5f - fq;
        for (int x = 0; x < sz; x++) {
            float dx = (float)x + 0.5f - fq;
            float d = sqrtf(dx * dx + dy * dy);
            float a = 0.f;
            if (d >= fr) {
                float t = (d - fr) / fsp;
                if (t < 1.f) { float inv = 1.f - t; a = inv * inv * (0.45f + 0.55f * inv); }
            } else if (d >= fr - 2.f) {
                a = 0.65f * (1.f - (fr - d) / 2.f);
            }
            if (a < 0.f) a = 0.f; else if (a > 1.f) a = 1.f;
            uint8_t *o = px + ((size_t)y * (size_t)sz + (size_t)x) * 4;
            o[0] = 255; o[1] = 255; o[2] = 255; o[3] = (uint8_t)(a * 255.f + 0.5f);
        }
    }
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, sz, sz);
    if (tex) {
        SDL_UpdateTexture(tex, NULL, px, sz * 4);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_ADD);
        RoundGlowSlot *slot = &g_round_glows[g_round_glow_next];
        g_round_glow_next = (g_round_glow_next + 1) % R_GLOW_CACHE_N;
        if (slot->tex) SDL_DestroyTexture(slot->tex);
        slot->r = r; slot->sp = spread; slot->tex = tex;
    }
    free(px);
    return tex;
}

static void draw_round_glow(int x, int y, int w, int h, int r, int spread, int cr, int cg, int cb, int ca) {
    if (!ren || w <= 0 || h <= 0 || spread <= 0 || ca <= 0) return;
    if (r < 2) r = 2;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r > 48) r = 48;
    if (spread > 48) spread = 48;
    SDL_Texture *tex = get_round_glow_tex(r, spread);
    if (!tex) return;
    int q = r + spread;
    SDL_SetTextureColorMod(tex, (Uint8)cr, (Uint8)cg, (Uint8)cb);
    SDL_SetTextureAlphaMod(tex, (Uint8)ca);
    SDL_Rect src_tl = { 0, 0, q, q }, dst_tl = { x - spread, y - spread, q, q };
    SDL_Rect src_tr = { q, 0, q, q }, dst_tr = { x + w - r,  y - spread, q, q };
    SDL_Rect src_bl = { 0, q, q, q }, dst_bl = { x - spread, y + h - r,  q, q };
    SDL_Rect src_br = { q, q, q, q }, dst_br = { x + w - r,  y + h - r,  q, q };
    SDL_RenderCopy(ren, tex, &src_tl, &dst_tl);
    SDL_RenderCopy(ren, tex, &src_tr, &dst_tr);
    SDL_RenderCopy(ren, tex, &src_bl, &dst_bl);
    SDL_RenderCopy(ren, tex, &src_br, &dst_br);
    if (w > 2 * r) {
        SDL_Rect st = { q - 1, 0, 2, q }, dt = { x + r, y - spread, w - 2 * r, q };
        SDL_Rect sb = { q - 1, q, 2, q }, db = { x + r, y + h - r,  w - 2 * r, q };
        SDL_RenderCopy(ren, tex, &st, &dt);
        SDL_RenderCopy(ren, tex, &sb, &db);
    }
    if (h > 2 * r) {
        SDL_Rect sl = { 0, q - 1, q, 2 }, dl = { x - spread, y + r, q, h - 2 * r };
        SDL_Rect sr = { q, q - 1, q, 2 }, dr = { x + w - r,  y + r, q, h - 2 * r };
        SDL_RenderCopy(ren, tex, &sl, &dl);
        SDL_RenderCopy(ren, tex, &sr, &dr);
    }
}

static void round_gfx_prewarm(void) {
    get_round_fill_tex();
    get_round_outline_tex(S(10), 2);
    get_round_outline_tex(S(12), 2);
    get_round_outline_tex(S(16), 2);
    get_round_glow_tex(S(12), S(10));
}

static void gfx_shutdown(void) {
    tc_clear();
    round_cache_clear();
    if (th_tex) for (int i = 0; i < th_n; i++) {
        if (th_tex[i]) { SDL_DestroyTexture(th_tex[i]); th_tex[i] = NULL; }
        th_state[i] = 0;
    }
    th_loaded = 0;
    for (int i = 0; i < 2; i++) {
        if (glow_slots[i].tex) { SDL_DestroyTexture(glow_slots[i].tex); glow_slots[i].tex = NULL; }
        glow_slots[i].sz = 0; glow_slots[i].n = 0;
    }
    if (g_wifi_tex) { SDL_DestroyTexture(g_wifi_tex); g_wifi_tex = NULL; g_wifi_tex_sz = 0; }
    if (now_tex) { SDL_DestroyTexture(now_tex); now_tex = NULL; }
    if (blur_tex) { SDL_DestroyTexture(blur_tex); blur_tex = NULL; }
    now_wanted = -1; now_state = 0;
    for (int i = 0; i < NF; i++) if (fonts[i]) { TTF_CloseFont(fonts[i]); fonts[i] = NULL; }
    for (int j = 0; j < NFB; j++) for (int i = 0; i < NF; i++) if (fbf[j][i]) { TTF_CloseFont(fbf[j][i]); fbf[j][i] = NULL; }
    nfb = 0;
    if (ren) { SDL_DestroyRenderer(ren); ren = NULL; }
    if (win) { SDL_DestroyWindow(win); win = NULL; }
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK);
}

/* ============================ drawing ============================ */
static void fmt_time(double s, char *o) { int t = (int)s; snprintf(o, 16, "%d:%02d", t / 60, t % 60); }

static void fill_round(int x, int y, int w, int h, int r, int cr, int cg, int cb, int ca) {
    if (!ren || w <= 0 || h <= 0 || ca <= 0) return;
    if (r <= 0) { fill(x, y, w, h, cr, cg, cb, ca); return; }
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    SDL_Texture *tex = get_round_fill_tex();
    if (tex) {
        SDL_SetTextureColorMod(tex, (Uint8)cr, (Uint8)cg, (Uint8)cb);
        SDL_SetTextureAlphaMod(tex, (Uint8)ca);
        SDL_Rect src_tl = { 0, 0, R_FILL_RAD, R_FILL_RAD };
        SDL_Rect src_tr = { R_FILL_RAD, 0, R_FILL_RAD, R_FILL_RAD };
        SDL_Rect src_bl = { 0, R_FILL_RAD, R_FILL_RAD, R_FILL_RAD };
        SDL_Rect src_br = { R_FILL_RAD, R_FILL_RAD, R_FILL_RAD, R_FILL_RAD };
        SDL_Rect dst_tl = { x, y, r, r };
        SDL_Rect dst_tr = { x + w - r, y, r, r };
        SDL_Rect dst_bl = { x, y + h - r, r, r };
        SDL_Rect dst_br = { x + w - r, y + h - r, r, r };
        SDL_RenderCopy(ren, tex, &src_tl, &dst_tl);
        SDL_RenderCopy(ren, tex, &src_tr, &dst_tr);
        SDL_RenderCopy(ren, tex, &src_bl, &dst_bl);
        SDL_RenderCopy(ren, tex, &src_br, &dst_br);
        SDL_Rect rects[3]; int nr = 0;
        if (w > 2 * r) {
            rects[nr++] = (SDL_Rect){ x + r, y, w - 2 * r, r };
            rects[nr++] = (SDL_Rect){ x + r, y + h - r, w - 2 * r, r };
        }
        if (h > 2 * r) rects[nr++] = (SDL_Rect){ x, y + r, w, h - 2 * r };
        if (nr > 0) { SDL_SetRenderDrawColor(ren, cr, cg, cb, ca); SDL_RenderFillRects(ren, rects, nr); }
        return;
    }
    SDL_SetRenderDrawColor(ren, cr, cg, cb, ca);
    for (int i = 0; i < h; i++) {
        float off = i < r ? r - i - 0.5f : (i >= h - r ? i - (h - r) + 0.5f : 0.f);
        int inset = off > 0 ? r - (int)sqrtf((float)(r * r) - off * off) : 0;
        SDL_RenderDrawLine(ren, x + inset, y + i, x + w - 1 - inset, y + i);
    }
}

static void draw_round_outline(int x, int y, int w, int h, int r, int thick, int cr, int cg, int cb, int ca) {
    if (!ren || w <= 0 || h <= 0 || thick <= 0 || ca <= 0) return;
    if (r <= 0) {
        SDL_SetRenderDrawColor(ren, cr, cg, cb, ca);
        SDL_Rect rects[4] = {
            { x, y, w, thick }, { x, y + h - thick, w, thick },
            { x, y + thick, thick, h - 2 * thick }, { x + w - thick, y + thick, thick, h - 2 * thick }
        };
        SDL_RenderFillRects(ren, rects, 4);
        return;
    }
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (thick * 2 >= w || thick * 2 >= h) { fill_round(x, y, w, h, r, cr, cg, cb, ca); return; }
    SDL_Texture *tex = get_round_outline_tex(r, thick);
    if (!tex) return;
    SDL_SetTextureColorMod(tex, (Uint8)cr, (Uint8)cg, (Uint8)cb);
    SDL_SetTextureAlphaMod(tex, (Uint8)ca);
    SDL_Rect src_tl = { 0, 0, r, r }, src_tr = { r, 0, r, r }, src_bl = { 0, r, r, r }, src_br = { r, r, r, r };
    SDL_Rect dst_tl = { x, y, r, r }, dst_tr = { x + w - r, y, r, r }, dst_bl = { x, y + h - r, r, r }, dst_br = { x + w - r, y + h - r, r, r };
    SDL_RenderCopy(ren, tex, &src_tl, &dst_tl);
    SDL_RenderCopy(ren, tex, &src_tr, &dst_tr);
    SDL_RenderCopy(ren, tex, &src_bl, &dst_bl);
    SDL_RenderCopy(ren, tex, &src_br, &dst_br);
    SDL_Rect rects[4]; int nr = 0;
    if (w > 2 * r) {
        rects[nr++] = (SDL_Rect){ x + r, y, w - 2 * r, thick };
        rects[nr++] = (SDL_Rect){ x + r, y + h - thick, w - 2 * r, thick };
    }
    if (h > 2 * r) {
        rects[nr++] = (SDL_Rect){ x, y + r, thick, h - 2 * r };
        rects[nr++] = (SDL_Rect){ x + w - thick, y + r, thick, h - 2 * r };
    }
    if (nr > 0) { SDL_SetRenderDrawColor(ren, cr, cg, cb, ca); SDL_RenderFillRects(ren, rects, nr); }
}

static void draw_placeholder(int x, int y, int sz, int big) {
    fill_round(x, y, sz, sz, big ? S(16) : sz * 12 / 100, 44, 44, 54, 255);
    TC *t = text_get(big ? F_NOTE : F_L, "\xE2\x99\xAA", 0, DIM);
    if (t) { SDL_Rect d = { x + (sz - t->w) / 2, y + (sz - t->hgt) / 2, t->w, t->hgt }; SDL_RenderCopy(ren, t->t, NULL, &d); }
}

/* ---------- neon glow (color follows the highlighted album's art) ---------- */
static float gcol[3] = { 0, 220, 255 };
static int gtarget[3] = { 0, 220, 255 };
static uint32_t th_color(int song) {
    if (song < 0 || song >= th_n || !th_col) return 0x00DCFFu;
    uint32_t c = th_col[song];
    return c ? c : 0x00DCFFu;
}
static void glow_target(uint32_t c) { gtarget[0] = (c >> 16) & 255; gtarget[1] = (c >> 8) & 255; gtarget[2] = c & 255; }
static void glow_step(void) {
    for (int i = 0; i < 3; i++) {
        float d = gtarget[i] - gcol[i];
        if (fabsf(d) > 1.5f) { gcol[i] += d * 0.3f; anim = 1; } else gcol[i] = (float)gtarget[i];
    }
}
/* Gradient themes (a 4th color in themes.ini): the glow runs from the glow color (left) to color2 (right). */
static int grad_on(void) { return theme_cur > 0 && themes[theme_cur].has_c2; }
static void grad_rgb(float t, int *r, int *g, int *b) {
    *r = (int)gcol[0]; *g = (int)gcol[1]; *b = (int)gcol[2];
    if (!grad_on()) return;
    if (t < 0.f) t = 0.f; else if (t > 1.f) t = 1.f;
    uint32_t c = themes[theme_cur].color2;
    *r += (int)((((c >> 16) & 255) - *r) * t); *g += (int)((((c >> 8) & 255) - *g) * t); *b += (int)(((c & 255) - *b) * t);
}
static void glow_round(int x, int y, int w, int h, int r) {
    int cr, cg, cb;
    grad_rgb(0.5f, &cr, &cg, &cb);
    if (cr + cg + cb < 60) { cr = ACCENT.r; cg = ACCENT.g; cb = ACCENT.b; }
    draw_round_glow(x, y, w, h, r, S(10), cr, cg, cb, 150);
    draw_round_outline(x - 1, y - 1, w + 2, h + 2, r + 1, 2, cr, cg, cb, 240);
    draw_round_outline(x, y, w, h, r, 1, (cr + 255) / 2, (cg + 255) / 2, (cb + 255) / 2, 220);
}
static void glow_rect(int x, int y, int w, int h) {
    glow_round(x, y, w, h, S(12));
}

/* Thick rounded glow for the grid selection: 2-slot cache (Browse Grid + Search) to avoid rebuild thrashing. */
static GlowSlot *ensure_glow(int Ts) {
    for (int i = 0; i < 2; i++) {
        if (glow_slots[i].tex && glow_slots[i].sz == Ts) return &glow_slots[i];
    }
    int slot = glow_next_slot;
    glow_next_slot = (glow_next_slot + 1) & 1;
    if (glow_slots[slot].tex) { SDL_DestroyTexture(glow_slots[slot].tex); glow_slots[slot].tex = NULL; }
    int M = S(48), N = Ts + 2 * M, r = Ts * 12 / 100;
    uint8_t *px = malloc((size_t)N * N * 4);
    if (!px) return NULL;
    float hs = Ts / 2.f, core = S(6), sigma = S(20);
    for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {
        float fx = fabsf(x + 0.5f - N / 2.f) - (hs - r), fy = fabsf(y + 0.5f - N / 2.f) - (hs - r);
        float ox = fmaxf(fx, 0.f), oy = fmaxf(fy, 0.f);
        float d = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(fx, fy), 0.f) - r;     /* signed distance to the rounded tile */
        float a;
        if (d < -1.f) a = 0.f;
        else if (d < 0.f) a = 1.f + d;
        else if (d <= core) a = 1.f;
        else a = expf(-powf((d - core) / sigma, 1.25f));
        uint8_t *p = px + ((size_t)y * N + x) * 4;
        p[0] = p[1] = p[2] = 255; p[3] = (uint8_t)(a * 255);
    }
    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, N, N);
    if (tex) {
        SDL_UpdateTexture(tex, NULL, px, N * 4);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_ADD);
        glow_slots[slot].tex = tex;
        glow_slots[slot].sz = Ts;
        glow_slots[slot].n = N;
    }
    free(px);
    return glow_slots[slot].tex ? &glow_slots[slot] : NULL;
}
static void draw_big_glow(int cx, int cy, int Ts, float amt) {
    if (amt <= 0.01f) return;
    GlowSlot *gs = ensure_glow(Ts);
    if (!gs || !gs->tex) return;
    float f = (1.f + 0.12f * amt) / 1.12f;
    int dw = (int)(gs->n * f);
    SDL_Rect d = { cx - dw / 2, cy - dw / 2, dw, dw };
    int strips = grad_on() ? 8 : 1;                           /* gradient themes: draw the glow in vertical strips, each tinted along the gradient */
    for (int pass = 0; pass < 2; pass++) {
        SDL_SetTextureAlphaMod(gs->tex, (Uint8)((pass ? 100 : 255) * amt));     /* second, weaker pass: bleed onto neighbors */
        for (int i = 0; i < strips; i++) {
            int r, g, b; grad_rgb((i + 0.5f) / strips, &r, &g, &b);
            SDL_SetTextureColorMod(gs->tex, (Uint8)r, (Uint8)g, (Uint8)b);
            SDL_Rect sr = { gs->n * i / strips, 0, gs->n * (i + 1) / strips - gs->n * i / strips, gs->n };
            SDL_Rect dr = { d.x + dw * i / strips, d.y, d.x + dw * (i + 1) / strips - (d.x + dw * i / strips), dw };
            if (strips == 1) SDL_RenderCopy(ren, gs->tex, NULL, &d); else SDL_RenderCopy(ren, gs->tex, &sr, &dr);
        }
    }
}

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

static void vis_lut_init(void) {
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
        lv *= vis_tilt[b];                                          /* tilt: highs are naturally quieter */
        out[b] = lv < 0.f ? 0.f : lv > 1.f ? 1.f : lv;
    }
}
static void thick_line(int x0, int y0, int x1, int y1, float nx, float ny) {
    for (int o = -1; o <= 1; o++) SDL_RenderDrawLine(ren, x0 + (int)(nx * o), y0 + (int)(ny * o), x1 + (int)(nx * o), y1 + (int)(ny * o));
}
static void draw_visualizer(int cx, int cy, int A) {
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

/* ---------- playlists (playlists.cfg: a "#Name" line, then one song path per line) ---------- */
typedef struct { char name[64]; char **p; int n, cap; } Playlist;
static Playlist *pls; static int npl, plcap;
static char toast_msg[120]; static Uint32 toast_t;
static void ui_toast(const char *m) { snprintf(toast_msg, sizeof toast_msg, "%s", m); toast_t = SDL_GetTicks() | 1; }
static void pl_save(void) {
    FILE *f = fopen("playlists.cfg.tmp", "w"); if (!f) return;
    for (int i = 0; i < npl; i++) { fprintf(f, "#%s\n", pls[i].name); for (int j = 0; j < pls[i].n; j++) fprintf(f, "%s\n", pls[i].p[j]); }
    fflush(f);
    fclose(f);
    rename("playlists.cfg.tmp", "playlists.cfg");
}
static int pl_new(const char *name) {                         /* returns the new playlist's index, or -1 */
    if (npl == plcap) { int nc = plcap ? plcap * 2 : 8; Playlist *np = realloc(pls, (size_t)nc * sizeof *np); if (!np) return -1; pls = np; plcap = nc; }
    memset(&pls[npl], 0, sizeof pls[npl]); snprintf(pls[npl].name, sizeof pls[npl].name, "%s", name);
    return npl++;
}
static int pl_add_path(int pi, const char *path) {            /* 1 added, 0 already there, -1 error */
    Playlist *P = &pls[pi];
    for (int j = 0; j < P->n; j++) if (!strcmp(P->p[j], path)) return 0;
    if (P->n == P->cap) { int nc = P->cap ? P->cap * 2 : 16; char **np = realloc(P->p, (size_t)nc * sizeof *np); if (!np) return -1; P->p = np; P->cap = nc; }
    P->p[P->n] = strdup(path); if (!P->p[P->n]) return -1;
    P->n++; return 1;
}
static uint8_t *fav_flags = NULL;
static int      fav_flags_n = 0;
static int      fav_flags_dirty = 1;
static void fav_invalidate(void) { fav_flags_dirty = 1; }
static void pl_remove_at(int pi, int j) { Playlist *P = &pls[pi]; free(P->p[j]); memmove(&P->p[j], &P->p[j + 1], (size_t)(P->n - j - 1) * sizeof *P->p); P->n--; fav_invalidate(); }
static void pl_delete(int pi) {
    for (int j = 0; j < pls[pi].n; j++) free(pls[pi].p[j]);
    free(pls[pi].p);
    memmove(&pls[pi], &pls[pi + 1], (size_t)(npl - pi - 1) * sizeof *pls); npl--;
    fav_invalidate();
}
static void pl_load(void) {
    FILE *f = fopen("playlists.cfg", "r"); if (!f) return;
    char line[700]; int cur = -1;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0]) continue;
        if (line[0] == '#') cur = pl_new(line + 1); else if (cur >= 0) pl_add_path(cur, line);
    }
    fclose(f);
    fav_invalidate();
}
/* The open playlist's songs as library indices (songs that are no longer in the library are skipped); plv_pi = index in the playlist file. */
static int *plv_song, *plv_pi; static int plv_n, plv_cap;
static void plv_rebuild(int pi) {
    plv_n = 0;
    if (pi < 0 || pi >= npl) return;
    Playlist *P = &pls[pi];
    if (P->n > plv_cap) {
        int *a = realloc(plv_song, (size_t)P->n * sizeof(int)), *b = realloc(plv_pi, (size_t)P->n * sizeof(int));
        if (a) plv_song = a;
        if (b) plv_pi = b;
        if (!a || !b) return;
        plv_cap = P->n;
    }
    for (int j = 0; j < P->n; j++) {
        int i = browse_find_song_by_path(P->p[j]);
        if (i >= 0) { plv_song[plv_n] = i; plv_pi[plv_n] = j; plv_n++; }
    }
}

/* ---------- U7: Favorites helper ---------- */
static int fav_find_pl(void) {
    for (int i = 0; i < npl; i++) {
        if (!strcasecmp(pls[i].name, FAV_PL_NAME)) return i;
    }
    return -1;
}
static void fav_rebuild_flags(void) {
    fav_flags_dirty = 0;
    if (g_nsongs <= 0) {
        free(fav_flags); fav_flags = NULL; fav_flags_n = 0;
        return;
    }
    if (fav_flags_n != g_nsongs) {
        uint8_t *nf = realloc(fav_flags, (size_t)g_nsongs);
        if (!nf) return;
        fav_flags = nf;
        fav_flags_n = g_nsongs;
    }
    memset(fav_flags, 0, (size_t)fav_flags_n);
    int pi = fav_find_pl();
    if (pi < 0) return;
    for (int j = 0; j < pls[pi].n; j++) {
        int s = browse_find_song_by_path(pls[pi].p[j]);
        if (s >= 0 && s < fav_flags_n) fav_flags[s] = 1;
    }
}
static int fav_is_song(int song) {
    if (song < 0 || song >= g_nsongs) return 0;
    if (fav_flags_dirty || fav_flags_n != g_nsongs) fav_rebuild_flags();
    return (fav_flags && song < fav_flags_n) ? (int)fav_flags[song] : 0;
}
static int fav_toggle_song(int song) {
    if (song < 0 || song >= g_nsongs) return 0;
    int pi = fav_find_pl();
    if (pi < 0) {
        pi = pl_new(FAV_PL_NAME);
        if (pi < 0) return 0;
        /* Keep Favorites at index 0 for easy access */
        if (pi > 0) {
            Playlist fav = pls[pi];
            memmove(&pls[1], &pls[0], (size_t)pi * sizeof(Playlist));
            pls[0] = fav;
            pi = 0;
        }
    }
    const char *path = g_songs[song].path;
    for (int j = 0; j < pls[pi].n; j++) {
        if (!strcmp(pls[pi].p[j], path)) {
            pl_remove_at(pi, j);
            if (fav_flags && song < fav_flags_n) { fav_flags[song] = 0; fav_flags_dirty = 0; }
            pl_save();
            ui_toast(TR("已取消收藏", "Removed from Favorites"));
            return 0;
        }
    }
    if (pl_add_path(pi, path) > 0) {
        if (fav_flags && song < fav_flags_n) fav_flags[song] = 1;
        else fav_invalidate();
        pl_save();
        ui_toast(TR("已收藏到「我喜欢的音乐」", "Added to Favorites"));
        return 1;
    }
    return 0;
}

/* ---------- U1: Sleep Timer helpers ---------- */
static const char *sleep_mode_label(int m) {
    switch (m) {
    case SLEEP_15M:   return TR("15 分钟", "15 min");
    case SLEEP_30M:   return TR("30 分钟", "30 min");
    case SLEEP_45M:   return TR("45 分钟", "45 min");
    case SLEEP_60M:   return TR("60 分钟", "60 min");
    case SLEEP_TRACK: return TR("播完本曲", "End of Track");
    case SLEEP_ALBUM: return TR("播完本专辑", "End of Album");
    default:          return TR("关闭", "Off");
    }
}
static void sleep_set_mode(int m) {
    if (m < 0 || m >= SLEEP_COUNT) m = SLEEP_OFF;
    g_sleep_mode = m;
    g_sleep_end_ms = 0;
    engine_set_master_gain(1.0f);
    engine_set_stop_after(0, NULL);
    static const Uint32 MINS_MS[5] = { 0, 15u * 60000u, 30u * 60000u, 45u * 60000u, 60u * 60000u };
    if (m >= SLEEP_15M && m <= SLEEP_60M) {
        g_sleep_end_ms = SDL_GetTicks() + MINS_MS[m];
    } else if (m == SLEEP_TRACK) {
        engine_set_stop_after(1, NULL);
    } else if (m == SLEEP_ALBUM) {
        const char *alb = (sn.valid && sn.song >= 0 && sn.song < g_nsongs) ? g_songs[sn.song].album : "";
        engine_set_stop_after(2, alb);
    }
}
static void sleep_fmt_badge(Uint32 now, char *out, size_t n) {
    out[0] = '\0';
    if (g_sleep_mode == SLEEP_OFF) return;
    if (g_sleep_mode == SLEEP_TRACK) { snprintf(out, n, "%s", TR("定时: 本曲后", "Sleep: Track")); return; }
    if (g_sleep_mode == SLEEP_ALBUM) { snprintf(out, n, "%s", TR("定时: 本专后", "Sleep: Album")); return; }
    if (g_sleep_end_ms > now) {
        Uint32 rem = (g_sleep_end_ms - now + 999u) / 1000u;
        snprintf(out, n, "zzZ %u:%02u", (unsigned)(rem / 60u), (unsigned)(rem % 60u));
    }
}

/* ---------- U4: Lyrics helper ---------- */
static void lyrics_sync_for_song(int song) {
    if (song == g_lrc_song) return;
    lyrics_free(&g_lrc);
    g_lrc_song = song;
    g_lrc_scroll = 0;
    if (song >= 0 && song < g_nsongs) {
        lyrics_load_for_song(g_songs[song].path, &g_lrc);
    }
}

/* ---------- U6: Folder cache helper ---------- */
static void folder_invalidate(void) {
    free(g_fent);
    g_fent = NULL;
    g_nfent = 0;
    g_fent_dir[0] = '\x01';
    g_fent_dir[1] = '\0';
}
static void folder_ensure_loaded(const char *rel_dir) {
    const char *want = rel_dir ? rel_dir : "";
    if (strcmp(g_fent_dir, want) == 0) return;
    free(g_fent);
    g_fent = NULL;
    g_nfent = browse_list_dir(music_root, want, &g_fent);
    snprintf(g_fent_dir, sizeof(g_fent_dir), "%s", want);
}

/* ---------- U8: Sync built-in EQ bypass with UsbAudio global EQ ---------- */
static void sync_builtin_eq_bypass(void) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    int bypass = (g_usb_cfg.auto_bypass_builtin_eq &&
                  usbaudio_link_is_eq_ready(&g_usb_cfg) &&
                  ust.eq_enabled) ? 1 : 0;
    engine_set_eq_bypass(bypass);
}

/* ---------- browse model: tabs + drill-down views ---------- */
enum { VK_ALBUMS, VK_ARTISTS, VK_SONGS, VK_FOLDERS, VK_ARTIST_ALBUMS, VK_ALBUM_SONGS, VK_DOWNLOAD, VK_PLAYLISTS, VK_PL_SONGS };
#define NTABS 6                                            /* Albums, Artists, Songs, Folders, Playlists, Download */
typedef struct { int kind, param, sel, top; float fy, ox, oy; int has_o; int csel, psel; float camt, pamt; } View;   /* fy = animated scroll row, ox/oy = animated selection */
static View vs[8], saved_root[NTABS];
static void reset_roots(void) {
    saved_root[0] = (View){ VK_ALBUMS, 0, 0, 0 };
    saved_root[1] = (View){ VK_ARTISTS, 0, 0, 0 };
    saved_root[2] = (View){ VK_SONGS, 0, 0, 0 };
    saved_root[3] = (View){ VK_FOLDERS, 0, 0, 0 };
    saved_root[4] = (View){ VK_PLAYLISTS, 0, 0, 0 };
    saved_root[5] = (View){ VK_DOWNLOAD, 0, 0, 0 };
    memset(g_dir_stack, 0, sizeof(g_dir_stack));
    folder_invalidate();
}
static int vd, tab;
static int on_dl(void) { return scr == SCR_GRID && vd == 0 && vs[0].kind == VK_DOWNLOAD; }
static int mini_bar_active(void) { return scr == SCR_GRID && sn.valid && !(vd == 0 && vs[0].kind == VK_DOWNLOAD); }

static int is_grid(int kind) { return kind != VK_SONGS && kind != VK_ALBUM_SONGS && kind != VK_PL_SONGS && kind != VK_FOLDERS; }
static int view_n(const View *v) {
    switch (v->kind) {
    case VK_ALBUMS: return g_nalbums;
    case VK_ARTISTS: return g_nartists;
    case VK_SONGS: return g_nsongs;
    case VK_FOLDERS: folder_ensure_loaded(g_dir_stack[vd]); return g_nfent;
    case VK_DOWNLOAD: return 0;
    case VK_PLAYLISTS: return npl + 1;                 /* row 0 is "+ New Playlist" */
    case VK_PL_SONGS: return plv_n;
    case VK_ARTIST_ALBUMS: return (v->param >= 0 && v->param < g_nartists) ? g_artists[v->param].nalb : 0;
    default: return (v->param >= 0 && v->param < g_nalbums) ? g_albums[v->param].n : 0;
    }
}
static int album_of(const View *v, int i) { return v->kind == VK_ALBUMS ? i : g_artists[v->param].albums[i]; }
static int song_of(const View *v, int i) {
    if (v->kind == VK_SONGS) return g_sorted[i];
    if (v->kind == VK_PL_SONGS) return plv_song[i];
    if (v->kind == VK_FOLDERS) {
        folder_ensure_loaded(g_dir_stack[vd]);
        return (i >= 0 && i < g_nfent && !g_fent[i].is_dir) ? g_fent[i].song_idx : -1;
    }
    return g_albums[v->param].songs[i];
}
/* Album tile art = first track that actually has art. */
static int album_rep(int a) {
    if (a < 0 || a >= g_nalbums || g_albums[a].n <= 0) return -1;
    Album *A = &g_albums[a];
    while (A->rep + 1 < A->n && th_state[A->songs[A->rep]] == 3) A->rep++;
    return A->songs[A->rep];
}
static int item_rep(const View *v, int i) {
    switch (v->kind) {
    case VK_ARTISTS: return (i >= 0 && i < g_nartists && g_artists[i].nalb > 0) ? album_rep(g_artists[i].albums[0]) : -1;
    case VK_ALBUMS: case VK_ARTIST_ALBUMS: return album_rep(album_of(v, i));
    case VK_FOLDERS: folder_ensure_loaded(g_dir_stack[vd]); return (i >= 0 && i < g_nfent) ? g_fent[i].song_idx : -1;
    default: return song_of(v, i);
    }
}

static int bat_pct = -1, bat_chg; static Uint32 bat_t;
static char bat_cap_path[300], bat_st_path[300];
static int bat_probed = 0;
static void bat_update(void) {
    Uint32 now = SDL_GetTicks();
    if (bat_t && now - bat_t < 20000) return;
    bat_t = now | 1;
    if (!bat_probed) {
        bat_probed = 1;
        glob_t g;
        if (glob("/sys/class/power_supply/*/capacity", 0, NULL, &g) == 0) {
            for (size_t k = 0; k < g.gl_pathc; k++) {
                FILE *f = fopen(g.gl_pathv[k], "r"); int v = -1;
                if (f) { if (fscanf(f, "%d", &v) != 1) v = -1; fclose(f); }
                if (v < 0 || v > 100) continue;
                snprintf(bat_cap_path, sizeof bat_cap_path, "%s", g.gl_pathv[k]);
                snprintf(bat_st_path, sizeof bat_st_path, "%s", g.gl_pathv[k]);
                char *sl = strrchr(bat_st_path, '/');
                if (sl) snprintf(sl, sizeof bat_st_path - (size_t)(sl - bat_st_path), "/status");
                else bat_st_path[0] = '\0';
                break;
            }
            globfree(&g);
        }
    }
    bat_pct = -1;
    if (!bat_cap_path[0]) return;
    FILE *f = fopen(bat_cap_path, "r"); int v = -1;
    if (f) { if (fscanf(f, "%d", &v) != 1) v = -1; fclose(f); }
    if (v >= 0 && v <= 100) {
        bat_pct = v; bat_chg = 0;
        if (bat_st_path[0]) {
            f = fopen(bat_st_path, "r");
            if (f) { char st[24] = ""; if (fgets(st, sizeof st, f)) bat_chg = st[0] == 'C' || st[0] == 'F'; fclose(f); }
        }
    }
}
static int wifi_on, wifi_link, bt_on; static Uint32 radio_t;
static int sysread(const char *path, char *out, size_t n) {
    FILE *f = fopen(path, "r"); if (!f) return 0;
    if (!fgets(out, (int)n, f)) out[0] = 0;
    fclose(f); out[strcspn(out, " \r\n")] = 0;
    return 1;
}
/* Wi-Fi / Bluetooth state from rfkill (enabled) and the network interface (connected). Checked every few seconds. */
static void radio_update(void) {
    Uint32 now = SDL_GetTicks();
    if (radio_t && now - radio_t < 4000) return;
    radio_t = now | 1;
    int rk_wifi = 0, rk_bt = 0; glob_t g; char p[300], t[32], st[8];
    if (glob("/sys/class/rfkill/rfkill*", 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            snprintf(p, sizeof p, "%s/type", g.gl_pathv[i]);  if (!sysread(p, t, sizeof t)) continue;
            snprintf(p, sizeof p, "%s/state", g.gl_pathv[i]); if (!sysread(p, st, sizeof st)) continue;
            if (!strcmp(t, "wlan") && st[0] == '1') rk_wifi = 1;
            if (!strcmp(t, "bluetooth") && st[0] == '1') rk_bt = 1;
        }
        globfree(&g);
    }
    wifi_link = 0; int iface_up = 0;
    if (glob("/sys/class/net/wl*/operstate", 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) { if (sysread(g.gl_pathv[i], t, sizeof t)) { if (!strcmp(t, "up")) wifi_link = 1; if (strcmp(t, "down")) iface_up = 1; } }
        globfree(&g);
    }
    wifi_on = rk_wifi || wifi_link || iface_up;
    bt_on = rk_bt || access("/sys/class/bluetooth/hci0", F_OK) == 0;
}
static void icon_wifi(int cx, int cy, int sz, int r, int g, int b) {      /* P3: cached AA texture replaces 90 lines + 180 trig ops/frame */
    if (!ren || sz < 4) return;
    int tw = sz * 2 + S(6), th = sz + S(6);
    if (!g_wifi_tex || g_wifi_tex_sz != sz) {
        if (g_wifi_tex) { SDL_DestroyTexture(g_wifi_tex); g_wifi_tex = NULL; }
        uint8_t *px = calloc((size_t)tw * th, 4);
        if (px) {
            float ocx = tw * 0.5f, ocy = (float)(sz + S(2));
            float dot_r = (float)(S(2) + 1);
            for (int y = 0; y < th; y++) for (int x = 0; x < tw; x++) {
                float dx = (x + 0.5f) - ocx, dy = ocy - (y + 0.5f);
                float dist = sqrtf(dx * dx + dy * dy);
                float a = 0.f;
                if (dist <= dot_r + 0.5f) {
                    a = fminf(1.f, fmaxf(0.f, dot_r + 0.5f - dist));
                }
                if (dy > 0.f && fabsf(dx) <= dy) { /* within +/-45 deg cone */
                    for (int k = 1; k <= 3; k++) {
                        float rad = (float)sz * k / 3.f;
                        float ad = fabsf(dist - rad);
                        if (ad < 1.5f) {
                            float aa = fminf(1.f, fmaxf(0.f, 1.5f - ad));
                            if (aa > a) a = aa;
                        }
                    }
                }
                if (a > 0.f) {
                    uint8_t *p = px + ((size_t)y * tw + x) * 4;
                    p[0] = p[1] = p[2] = 255; p[3] = (uint8_t)(a * 255.f + 0.5f);
                }
            }
            g_wifi_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, tw, th);
            if (g_wifi_tex) {
                SDL_UpdateTexture(g_wifi_tex, NULL, px, tw * 4);
                SDL_SetTextureBlendMode(g_wifi_tex, SDL_BLENDMODE_BLEND);
                g_wifi_tex_sz = sz;
            }
            free(px);
        }
    }
    if (g_wifi_tex) {
        SDL_SetTextureColorMod(g_wifi_tex, (Uint8)r, (Uint8)g, (Uint8)b);
        SDL_SetTextureAlphaMod(g_wifi_tex, 255);
        SDL_Rect dst = { cx - tw / 2, cy - (sz + S(2)), tw, th };
        SDL_RenderCopy(ren, g_wifi_tex, NULL, &dst);
    }
}
static void icon_bt(int cx, int cy, int h, int r, int g, int b) {        /* the Bluetooth rune */
    int u = h / 2, hx = u / 2 + 1;
    SDL_SetRenderDrawColor(ren, r, g, b, 255);
    thick_line(cx, cy - u, cx, cy + u, 1.f, 0.f);
    thick_line(cx, cy - u, cx + hx, cy - u / 2, 0.f, 1.f); thick_line(cx + hx, cy - u / 2, cx - hx, cy + u / 2, 0.f, 1.f);
    thick_line(cx, cy + u, cx + hx, cy + u / 2, 0.f, 1.f); thick_line(cx + hx, cy + u / 2, cx - hx, cy - u / 2, 0.f, 1.f);
}

static int draw_clock_battery(void) {                       /* returns the x where the clock text starts */
    bat_update();
    time_t t = time(NULL); struct tm tmv; char cb[24];
    localtime_r(&t, &tmv);
    strftime(cb, sizeof cb, clock_12h ? "%I:%M %p" : "%H:%M", &tmv);
    const int bar_h = S(60);
    int left = W - S(24);                                   /* battery on the far right, clock just left of it */
    if (bat_pct >= 0) {
        char pb[16]; snprintf(pb, sizeof pb, "%d%%", bat_pct);
        int tw = draw_text_vcenter(F_S, pb, W - S(24), 0, bar_h, 0, 2, GRAY);
        int iw = S(30), ih = S(16), ix = W - S(24) - tw - S(12) - iw, iy = (bar_h - ih) / 2;
        draw_round_outline(ix, iy, iw, ih, S(4), 1, 200, 200, 210, 255);
        fill(ix + iw, iy + S(4), S(3), ih - S(8), 200, 200, 210, 255);
        int r = 110, g = 220, b = 140;
        if (bat_chg) { r = 90; g = 225; b = 175; }
        else if (bat_pct <= 15) { r = 255; g = 75; b = 75; }
        int fw = (iw - 4) * bat_pct / 100;
        if (fw > 0) fill_round(ix + 2, iy + 2, fw, ih - 4, S(2), r, g, b, 255);
        if (bat_chg) {
            /* Crisp miniature lightning bolt centered inside the battery icon */
            int bx0 = ix + iw / 2, by0 = iy + ih / 2;
            SDL_SetRenderDrawColor(ren, 255, 245, 160, 255);
            SDL_RenderDrawLine(ren, bx0 + 1, by0 - S(5), bx0 - S(3), by0);
            SDL_RenderDrawLine(ren, bx0 + 2, by0 - S(5), bx0 - S(2), by0);
            SDL_RenderDrawLine(ren, bx0 - S(3), by0, bx0 + S(2), by0);
            SDL_RenderDrawLine(ren, bx0 + S(2), by0, bx0 - 1, by0 + S(5));
            SDL_RenderDrawLine(ren, bx0 + S(1), by0, bx0 - 2, by0 + S(5));
        }
        left = ix - S(26);
    }
    int cw = draw_text_vcenter(F_M, cb, left, 0, bar_h, 0, 2, WHITE);
    int ix = left - cw - S(18);                                  /* Bluetooth and Wi-Fi icons just left of the clock */
    radio_update();
    if (bt_on) icon_bt(ix - S(6), bar_h / 2, S(18), 110, 185, 255);
    else       icon_bt(ix - S(6), bar_h / 2, S(18), 88, 92, 104);
    ix -= S(26);
    /* V4: Wi-Fi 3-state indicator: connected cyan / enabled light gray / off dark gray */
    if (wifi_link)    icon_wifi(ix - S(13), bar_h / 2 + S(7), S(16), 80, 225, 240);
    else if (wifi_on) icon_wifi(ix - S(13), bar_h / 2 + S(7), S(16), 195, 200, 210);
    else              icon_wifi(ix - S(13), bar_h / 2 + S(7), S(16), 85, 88, 98);
    ix -= S(34);
    return ix + S(14);
}

static void draw_header(const View *v, int n) {
    int hr, hg, hb;
    theme_rgb(1, 0, 0, 0, &hr, &hg, &hb);
    const int bar_h = S(60);
    fill(0, 0, W, bar_h, hr, hg, hb, 255);
    char b[200] = "";
    int tabs_end = S(24);
    if (vd == 0) {
        const char *tn[NTABS] = {
            TR("专辑", "Albums"), TR("艺人", "Artists"), TR("歌曲", "Songs"),
            TR("文件夹", "Folders"), TR("歌单", "Lists"), TR("下载", "DL")
        };
        int x = S(20);
        for (int i = 0; i < NTABS; i++) {
            int w = draw_text_vcenter(F_L, tn[i], x, 0, bar_h - S(4), 0, 0, i == tab ? WHITE : DIM);
            if (i == tab) {
                fill(x, S(50), w, S(8), (int)gcol[0], (int)gcol[1], (int)gcol[2], 70);
                fill(x, S(53), w, S(3), (int)gcol[0], (int)gcol[1], (int)gcol[2], 255);
            }
            x += w + S(22);
        }
        tabs_end = x - S(22);
        if (n > 0 && v->kind != VK_DOWNLOAD) {
            snprintf(b, sizeof b, "%d / %d", v->sel + 1, n);
        }
    } else if (v->kind == VK_FOLDERS) {
        const char *dtitle = g_dir_stack[vd][0] ? g_dir_stack[vd] : TR("文件夹", "Folders");
        tabs_end = S(24) + draw_text_vcenter(F_L, dtitle, S(24), 0, bar_h, W * 2 / 3, 0, WHITE);
        snprintf(b, sizeof b, TR("%d 项", "%d items"), n);
    } else if (v->kind == VK_ALBUM_SONGS) {
        tabs_end = S(24) + draw_text_vcenter(F_L, g_albums[v->param].name, S(24), 0, bar_h, W * 2 / 3, 0, WHITE);
        snprintf(b, sizeof b, TR("%s  \xC2\xB7  %d 首曲目", "%s  \xC2\xB7  %d tracks"), g_albums[v->param].artist, n);
    } else if (v->kind == VK_PL_SONGS) {
        tabs_end = S(24) + draw_text_vcenter(F_L, pls[v->param].name, S(24), 0, bar_h, W * 2 / 3, 0, WHITE);
        if (g_ui_lang == LANG_ZH) snprintf(b, sizeof b, "%d 首歌曲", n);
        else snprintf(b, sizeof b, "%d song%s", n, n == 1 ? "" : "s");
    } else {
        tabs_end = S(24) + draw_text_vcenter(F_L, g_artists[v->param].name, S(24), 0, bar_h, W * 2 / 3, 0, WHITE);
        snprintf(b, sizeof b, TR("%d 张专辑", "%d albums"), n);
    }
    int cl = draw_clock_battery();
    int gap = cl - S(24) - (tabs_end + S(24)), xr = cl - S(24);
    if (b[0] && gap > S(70)) draw_text_vcenter(F_S, b, xr, 0, bar_h, gap, 2, GRAY);
    fill(0, S(59), W, 1, (int)gcol[0], (int)gcol[1], (int)gcol[2], 110);
}

/* ---------- U2: Compact bottom mini player bar on browse screens ---------- */
static void draw_mini_player(void) {
    if (!mini_bar_active() || sn.song < 0 || sn.song >= g_nsongs) return;
    int mh = S(38), my = H - S(40) - mh;
    int br, bg_, bb;
    theme_rgb(1, 14, 16, 22, &br, &bg_, &bb);
    fill(0, my, W, mh, br, bg_, bb, 245);
    fill(0, my, W, S(2), 255, 255, 255, 35);
    double frac = (sn.dur > 0) ? (sn.elapsed / sn.dur) : 0.0;
    if (frac < 0.0) frac = 0.0; else if (frac > 1.0) frac = 1.0;
    fill(0, my, (int)(W * frac), S(2), (int)gcol[0], (int)gcol[1], (int)gcol[2], 255);

    int x = S(20), cy = my + mh / 2;
    /* Play / pause mini glyph */
    if (sn.paused) {
        fill(x, cy - S(6), S(4), S(12), (int)gcol[0], (int)gcol[1], (int)gcol[2], 255);
        fill(x + S(7), cy - S(6), S(4), S(12), (int)gcol[0], (int)gcol[1], (int)gcol[2], 255);
    } else {
        tri(x + S(6), cy, S(14), 1, (int)gcol[0], (int)gcol[1], (int)gcol[2]);
    }
    x += S(22);

    /* Mini cover art */
    int cs = S(28);
    if (th_state && sn.song < th_n && th_state[sn.song] == 2 && th_tex[sn.song]) {
        SDL_Rect cd = { x, my + (mh - cs) / 2, cs, cs };
        SDL_RenderCopy(ren, th_tex[sn.song], NULL, &cd);
        x += cs + S(12);
    }

    int fh_s = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
    int ty = my + (mh - fh_s) / 2;
    char t1[16], t2[16], rinfo[80];
    fmt_time(sn.elapsed, t1); fmt_time(sn.dur, t2);
    if (sn.dur > 0) snprintf(rinfo, sizeof(rinfo), "%s / %s   %s", t1, t2, TR("[Y] 播放页", "[Y] Now"));
    else snprintf(rinfo, sizeof(rinfo), "%s", TR("[Y] 播放页", "[Y] Now"));
    int rw = draw_text(F_S, rinfo, W - S(20), ty, S(260), 2, ACCENT);

    char info[300];
    const Song *sg = &g_songs[sn.song];
    if (sg->artist[0]) snprintf(info, sizeof(info), "%s  \xC2\xB7  %s", sg->title, sg->artist);
    else snprintf(info, sizeof(info), "%s", sg->title);
    int maxw = W - S(20) - rw - S(20) - x;
    if (maxw > S(80)) draw_text(F_S, info, x, ty, maxw, 0, WHITE);
}

static void draw_jump_bubble(void) {
    if (!g_jump_char[0]) return;
    if (SDL_GetTicks() - g_jump_t > 1100u) { g_jump_char[0] = '\0'; return; }
    int sz = S(96), bx = (W - sz) / 2, by = (H - sz) / 2;
    fill_round(bx, by, sz, sz, S(20), 20, 24, 34, 235);
    int fh = fonts[F_XL] ? TTF_FontHeight(fonts[F_XL]) : S(48);
    draw_text(F_XL, g_jump_char, W / 2, by + (sz - fh) / 2, sz - S(12), 1, ACCENT);
}

static void draw_dl(void);
static void draw_playlists(View *v, int n);
static void draw_footer(const char *hint);
static void draw_footer_pills_a(const char *hint, int y_bar, int bar_h, int draw_bg, int alpha);
static void draw_scrollbar(int x, int y, int h, float pos, int visible, int total);
static int browse_visible_rows(void) {
    int mini_h = mini_bar_active() ? S(38) : 0;
    int area_h = H - S(60) - S(40) - mini_h;
    int r = g_lrow > 0 ? area_h / g_lrow : 1;
    return r < 1 ? 1 : r;
}

static void draw_browse(void) {
    View *v = &vs[vd];
    int n = view_n(v);
    if (v->kind == VK_DOWNLOAD) { draw_dl(); return; }
    if (v->kind == VK_PLAYLISTS) { draw_playlists(v, n); return; }
    anim = 0;
    int bgr, bgg, bgb;
    theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    if (n > 0) {
        if (v->sel >= n) v->sel = n - 1;
        int rep0 = item_rep(v, v->sel);
        glow_target(pick_color(rep0 >= 0 ? th_color(rep0) : 0x00DCFFu));
    }
    glow_step();
    int mini_h = mini_bar_active() ? S(38) : 0;
    int top = S(60), area_h = H - top - S(40) - mini_h;
    int lvis_cur = browse_visible_rows();
    SDL_Rect area = { 0, top, W, area_h };
    SDL_RenderSetClipRect(ren, &area);
    if (n == 0) {
        SDL_RenderSetClipRect(ren, NULL);
    } else if (is_grid(v->kind)) {
        SDL_RenderSetClipRect(ren, NULL);              /* let the glow bleed; header/footer are drawn after */
        int sr = v->sel / g_cols;
        if (sr < v->top) v->top = sr;
        if (sr >= v->top + g_vis) v->top = sr - g_vis + 1;
        float dfy = (float)v->top - v->fy;
        if (fabsf(dfy) > 0.01f) { v->fy += dfy * 0.35f; anim = 1; } else v->fy = (float)v->top;
        /* selection "pop": the new tile grows/raises while the old one settles back; art never moves between tiles */
        if (!v->has_o) { v->csel = v->sel; v->camt = 1.f; v->psel = -1; v->pamt = 0.f; v->has_o = 1; }
        if (v->sel != v->csel) { v->psel = v->csel; v->pamt = v->camt; v->csel = v->sel; v->camt = 0.f; }
        if (v->camt < 1.f) { v->camt += (1.f - v->camt) * 0.4f; if (v->camt > 0.97f) v->camt = 1.f; anim = 1; }
        if (v->psel >= 0) { v->pamt -= v->pamt * 0.4f; if (v->pamt < 0.03f) { v->pamt = 0.f; v->psel = -1; } else anim = 1; }
        int raise = S(12), nr = 0;
        struct { int x, y, rep, sel; float amt; char l1[160], l2[160]; } rz[2];
        int rlo = (int)floorf(fminf(v->fy, (float)v->top)), rhi = (int)ceilf(fmaxf(v->fy, (float)v->top)) + g_vis;
        if (rlo < 0) rlo = 0;
        for (int r = rlo; r <= rhi; r++) for (int c = 0; c < g_cols; c++) {
            int i = r * g_cols + c;
            if (i >= n) break;
            int x = g_x0 + c * (g_T + g_gx), y = top + S(40) + (int)((r - v->fy) * g_rowh);
            if (y > H || y + g_rowh < 0) continue;
            int rep = item_rep(v, i);
            request_thumb(rep, g_T);
            const char *l1, *l2; char sub[48];
            if (v->kind == VK_ARTISTS) {
                l1 = g_artists[i].name;
                if (g_ui_lang == LANG_ZH) snprintf(sub, sizeof sub, "%d 张专辑", g_artists[i].nalb);
                else snprintf(sub, sizeof sub, "%d album%s", g_artists[i].nalb, g_artists[i].nalb == 1 ? "" : "s");
                l2 = sub;
            }
            else { int a = album_of(v, i); l1 = g_albums[a].name; l2 = g_albums[a].artist; }
            float amt = i == v->sel ? v->camt : (i == v->psel ? v->pamt : 0.f);
            if (amt >= 0.001f && nr < 2) {             /* drawn later, on top */
                rz[nr].x = x; rz[nr].y = y; rz[nr].rep = rep; rz[nr].sel = (i == v->sel); rz[nr].amt = amt;
                snprintf(rz[nr].l1, sizeof rz[nr].l1, "%s", l1); snprintf(rz[nr].l2, sizeof rz[nr].l2, "%s", l2);
                nr++; continue;
            }
            if (rep >= 0 && rep < th_n && th_state[rep] == 2) { th_used[rep] = frame_no; SDL_Rect d = { x, y, g_T, g_T }; SDL_RenderCopy(ren, th_tex[rep], NULL, &d); }
            else draw_placeholder(x, y, g_T, 0);
            draw_text(F_M, l1, x, y + g_T + S(6), g_T, 0, GRAY);
            draw_text(F_S, l2, x, y + g_T + S(38), g_T, 0, DIM);
        }
        if (nr == 2 && rz[0].sel) { __typeof__(rz[0]) t = rz[0]; rz[0] = rz[1]; rz[1] = t; }     /* selected tile on top */
        for (int k = 0; k < nr; k++) {
            float am = rz[k].amt;
            int cx = rz[k].x + g_T / 2, cy = rz[k].y + g_T / 2 - (int)(raise * am);
            int Tsi = (int)(g_T * (1.f + 0.12f * am) + 0.5f);
            draw_big_glow(cx, cy, g_T * 112 / 100, am);
            SDL_Rect d = { cx - Tsi / 2, cy - Tsi / 2, Tsi, Tsi };
            if (rz[k].rep >= 0 && rz[k].rep < th_n && th_state[rz[k].rep] == 2) { th_used[rz[k].rep] = frame_no; SDL_RenderCopy(ren, th_tex[rz[k].rep], NULL, &d); }
            else draw_placeholder(d.x, d.y, Tsi, 0);
            if (rz[k].sel) draw_text_marquee(F_M, rz[k].l1, rz[k].x, rz[k].y + g_T + S(6), g_T, WHITE);
            else draw_text(F_M, rz[k].l1, rz[k].x, rz[k].y + g_T + S(6), g_T, 0, GRAY);
            draw_text(F_S, rz[k].l2, rz[k].x, rz[k].y + g_T + S(38), g_T, 0, rz[k].sel ? GRAY : DIM);
        }
        {
            int tot_rows = (n + g_cols - 1) / g_cols;
            draw_scrollbar(W - S(10), top + S(12), area_h - S(24), v->fy, g_vis, tot_rows);
        }
    } else {
        int sr = v->sel;
        if (sr < v->top) v->top = sr;
        if (sr >= v->top + lvis_cur) v->top = sr - lvis_cur + 1;
        float dfy = (float)v->top - v->fy;
        if (fabsf(dfy) > 0.01f) { v->fy += dfy * 0.35f; anim = 1; } else v->fy = (float)v->top;
        int th = g_lrow - S(12), x = S(28), w = W - S(56);
        int ilo = (int)floorf(fminf(v->fy, (float)v->top)), ihi = (int)ceilf(fmaxf(v->fy, (float)v->top)) + lvis_cur;
        if (ilo < 0) ilo = 0;
        for (int i = ilo; i <= ihi && i < n; i++) {
            int isel = (i == v->sel);
            int y = top + (int)((i - v->fy) * g_lrow) + S(6);
            if (v->kind == VK_FOLDERS && i < g_nfent && g_fent[i].is_dir) {
                fill_round(x, y, th, th, S(12), 40, 48, 66, 255);
                draw_text(F_M, "DIR", x + th / 2, y + th / 2 - S(16), th - S(8), 1, ACCENT);
                char sub[64];
                if (g_ui_lang == LANG_ZH) snprintf(sub, sizeof sub, "文件夹  \xC2\xB7  %d 首歌曲", g_fent[i].song_count);
                else snprintf(sub, sizeof sub, "Folder  \xC2\xB7  %d track%s", g_fent[i].song_count, g_fent[i].song_count == 1 ? "" : "s");
                if (isel) draw_text_marquee(F_L, g_fent[i].name, x + th + S(18), y + S(4), w - th - S(80), WHITE);
                else draw_text(F_L, g_fent[i].name, x + th + S(18), y + S(4), w - th - S(80), 0, GRAY);
                draw_text(F_M, sub, x + th + S(18), y + S(54), w - th - S(80), 0, DIM);
                continue;
            }
            int song = song_of(v, i);
            if (song < 0 || song >= g_nsongs) continue;
            request_thumb(song, g_T);
            int tx = x + (v->kind == VK_ALBUM_SONGS ? S(44) : 0);
            if (v->kind == VK_ALBUM_SONGS) { char nb[16]; snprintf(nb, sizeof nb, "%d", i + 1); draw_text(F_M, nb, x + S(30), y + th / 2 - S(14), 0, 2, DIM); tx += S(8); }
            if (th_state[song] == 2) { th_used[song] = frame_no; SDL_Rect d = { tx, y, th, th }; SDL_RenderCopy(ren, th_tex[song], NULL, &d); }
            else draw_placeholder(tx, y, th, 0);
            int is_now = (sn.valid && sn.song == song);
            int is_fav = fav_is_song(song);
            char sub[300];
            snprintf(sub, sizeof sub, "%s%s%s", g_songs[song].artist, (g_songs[song].artist[0] && g_songs[song].album[0]) ? "  \xC2\xB7  " : "", g_songs[song].album);
            char tdisp[160];
            if (is_now) snprintf(tdisp, sizeof(tdisp), "\xE2\x96\xB6 %s", g_songs[song].title);
            else snprintf(tdisp, sizeof(tdisp), "%s", g_songs[song].title);
            if (isel) draw_text_marquee(F_L, tdisp, tx + th + S(18), y + S(4), w - th - S(110), is_now ? ACCENT : WHITE);
            else draw_text(F_L, tdisp, tx + th + S(18), y + S(4), w - th - S(110), 0, is_now ? ACCENT : GRAY);
            draw_text(F_M, sub, tx + th + S(18), y + S(54), w - th - S(110), 0, DIM);
            if (is_fav) draw_text(F_M, "\xE2\x99\xA5", x + w - S(14), y + th / 2 - S(14), 0, 2, (SDL_Color){ 255, 105, 135, 255 });
        }
        float ty = (float)(top + (int)((v->sel - v->fy) * g_lrow) + S(6));
        if (!v->has_o) { v->oy = ty; v->has_o = 1; }
        float dd = ty - v->oy;
        if (fabsf(dd) > 0.5f) { v->oy += dd * 0.4f; anim = 1; } else v->oy = ty;
        glow_rect(x - S(8), (int)v->oy - S(3), w + S(16), th + S(6));
        draw_scrollbar(W - S(10), top + S(10), area_h - S(20), v->fy, lvis_cur, n);
    }
    SDL_RenderSetClipRect(ren, NULL);
    if (n == 0) {
        if (v->kind == VK_PL_SONGS) {
            draw_text(F_M, TR("此歌单为空", "This playlist is empty."), W / 2, H / 2 - S(40), W - S(100), 1, GRAY);
            draw_text(F_S, TR("在歌曲列表或播放页按 MENU 选择「添加到歌单」即可添加",
                              "Press MENU on any song and choose Add to playlist."),
                      W / 2, H / 2, W - S(100), 1, DIM);
        } else if (g_nsongs == 0) {
            char em[560];
            snprintf(em, sizeof(em), TR("在 %s 中未找到音乐文件", "No music found in %s"), music_root);
            draw_text(F_L, em, W / 2, H / 2 - S(54), W - S(80), 1, WHITE);
            draw_text(F_M, TR("按 MENU 开启「USB 传歌模式」或按 R1 切到「下载」页导入音乐",
                              "Press MENU for USB Transfer or switch to Download tab to add music"),
                      W / 2, H / 2 + S(4), W - S(80), 1, ACCENT);
            draw_text(F_S, TR("支持格式: MP3 / FLAC / OPUS / OGG / M4A / WAV",
                              "Supported: MP3 / FLAC / OPUS / OGG / M4A / WAV"),
                      W / 2, H / 2 + S(52), W - S(80), 1, DIM);
        } else {
            draw_text(F_M, TR("此目录暂无音乐文件", "No music in this folder"), W / 2, H / 2 - S(20), W - S(100), 1, GRAY);
        }
    }
    draw_header(v, n);
    draw_mini_player();
    draw_jump_bubble();
    draw_footer(v->kind == VK_PL_SONGS
        ? (start_dim
           ? TR("A 播放   B 返回   START 暗屏   X 移除歌曲   Y 正在播放   SELECT 息屏   MENU 菜单",
                "A Play   B Back   START Dim   X Remove song   Y Now playing   SELECT Screen off   MENU Options")
           : TR("A 播放   B 返回   START 随机   X 移除歌曲   Y 正在播放   SELECT 息屏   MENU 菜单",
                "A Play   B Back   START Shuffle   X Remove song   Y Now playing   SELECT Screen off   MENU Options"))
        : vd == 0
        ? (start_dim
           ? TR("A 打开/播放   L1/R1 切页   START 暗屏   X 随机开关   Y 正在播放   SELECT 息屏   MENU 菜单",
                "A Open/Play   L1/R1 Tabs   START Dim   X Shuffle on/off   Y Now playing   SELECT Screen off   MENU Options")
           : TR("A 打开/播放   L1/R1 切页   START 全部随机   X 随机开关   Y 正在播放   SELECT 息屏   MENU 菜单",
                "A Open/Play   L1/R1 Tabs   START Shuffle all   X Shuffle on/off   Y Now playing   SELECT Screen off   MENU Options"))
        : (start_dim
           ? TR("A 打开/播放   B 返回   START 暗屏   X 随机开关   Y 正在播放   SELECT 息屏   MENU 菜单",
                "A Open/Play   B Back   START Dim   X Shuffle on/off   Y Now playing   SELECT Screen off   MENU Options")
           : TR("A 打开/播放   B 返回   START 全部随机   X 随机开关   Y 正在播放   SELECT 息屏   MENU 菜单",
                "A Open/Play   B Back   START Shuffle all   X Shuffle on/off   Y Now playing   SELECT Screen off   MENU Options")));
}

static int now_art_size(void) {
    int a = H - S(24) - S(190);
    if (a > W * 11 / 20) a = W * 11 / 20;
    return a;
}

static void update_now_art(int song) {
    if (song == now_wanted) return;
    if (now_tex) { SDL_DestroyTexture(now_tex); now_tex = NULL; }
    if (blur_tex) { SDL_DestroyTexture(blur_tex); blur_tex = NULL; }
    now_wanted = song; now_state = 0;
    if (song >= 0) { now_state = 1; request_now(song, now_art_size()); }
}

static void icon_halo_a(int x0, int y0, int w, int h, int r, int g, int b, int alpha) {
    int a = 22 * alpha / 255;
    if (a <= 0) return;
    for (int k = 3; k >= 1; k--) fill_round(x0 - S(5 * k), y0 - S(5 * k), w + S(10 * k), h + S(10 * k), S(8 + 4 * k), r, g, b, a);
}
static void icon_shuffle_a(int cx, int cy, int on, int alpha) {
    if (alpha <= 0) return;
    if (alpha > 255) alpha = 255;
    int r = on ? (int)gcol[0] : 120, g = on ? (int)gcol[1] : 120, b = on ? (int)gcol[2] : 132;
    int w = S(40), h = S(26), x0 = cx - w / 2, y0 = cy - h / 2;
    int ax = x0 + w * 28 / 100, bx2 = x0 + w * 62 / 100, xe = x0 + w - S(10);
    if (on) icon_halo_a(x0, y0, w, h, r, g, b, alpha);
    SDL_SetRenderDrawColor(ren, r, g, b, alpha);
    thick_line(x0, y0 + h, ax, y0 + h, 0.f, 1.f); thick_line(ax, y0 + h, bx2, y0, 0.f, 1.f); thick_line(bx2, y0, xe, y0, 0.f, 1.f);
    thick_line(x0, y0, ax, y0, 0.f, 1.f); thick_line(ax, y0, bx2, y0 + h, 0.f, 1.f); thick_line(bx2, y0 + h, xe, y0 + h, 0.f, 1.f);
    tri_a(xe, y0, S(12), 1, r, g, b, alpha);
    tri_a(xe, y0 + h, S(12), 1, r, g, b, alpha);
}
static void icon_repeat_a(int cx, int cy, int mode, int alpha) {
    if (alpha <= 0) return;
    if (alpha > 255) alpha = 255;
    int on = mode != 0;
    int r = on ? (int)gcol[0] : 120, g = on ? (int)gcol[1] : 120, b = on ? (int)gcol[2] : 132;
    int w = S(40), h = S(26), x0 = cx - w / 2, y0 = cy - h / 2, c4 = S(4), c8 = S(8);
    if (on) icon_halo_a(x0, y0, w, h, r, g, b, alpha);
    SDL_SetRenderDrawColor(ren, r, g, b, alpha);
    thick_line(x0 + c4, y0, x0 + w - c8, y0, 0.f, 1.f);
    thick_line(x0 + w, y0 + c4, x0 + w, y0 + h - c4, 1.f, 0.f);
    thick_line(x0 + c8, y0 + h, x0 + w - c4, y0 + h, 0.f, 1.f);
    thick_line(x0, y0 + c4, x0, y0 + h - c4, 1.f, 0.f);
    thick_line(x0 + w - c8, y0, x0 + w, y0 + c4, 0.f, 1.f);
    thick_line(x0 + w, y0 + h - c4, x0 + w - c4, y0 + h, 0.f, 1.f);
    thick_line(x0 + c8, y0 + h, x0, y0 + h - c4, 0.f, 1.f);
    thick_line(x0, y0 + c4, x0 + c4, y0, 0.f, 1.f);
    tri_a(x0 + w - c8, y0, S(12), 1, r, g, b, alpha);
    tri_a(x0 + c8, y0 + h, S(12), -1, r, g, b, alpha);
    if (mode == 2) draw_text_a(F_S, "1", cx, cy - S(13), 0, 1, (SDL_Color){ (Uint8)r, (Uint8)g, (Uint8)b, 255 }, alpha);
}

static void fmt_rate_khz(int hz, char *out, size_t n) {
    if (hz <= 0) { snprintf(out, n, "--"); return; }
    if ((hz % 1000) == 0) snprintf(out, n, "%d kHz", hz / 1000);
    else snprintf(out, n, "%.1f kHz", (double)hz / 1000.0);
}

static void draw_now_lyrics(int x, int y, int w, int h) {
    fill_round(x - S(12), y - S(8), w + S(24), h + S(16), S(14), 10, 12, 18, 165);
    if (g_lrc.count <= 0) {
        draw_text(F_M, TR("暂无歌词", "No lyrics found"), x + w / 2, y + h / 2 - S(28), w - S(20), 1, GRAY);
        draw_text(F_S, TR("支持同名 .lrc 文件或内嵌 LYRICS 标签", "Supports sidecar .lrc or embedded LYRICS tag"),
                  x + w / 2, y + h / 2 + S(10), w - S(20), 1, DIM);
        return;
    }

    int cur_idx = g_lrc.synced ? lyrics_find_index(&g_lrc, sn.elapsed + (double)g_lrc_offset) : g_lrc_scroll;
    if (cur_idx < 0) cur_idx = 0;
    if (cur_idx >= g_lrc.count) cur_idx = g_lrc.count - 1;

    SDL_Rect clip = { x - S(4), y, w + S(8), h };
    SDL_RenderSetClipRect(ren, &clip);

    int cy = y + h / 2 - S(22);
    /* Active line (centered) */
    int ch = draw_text_wrap(F_M, g_lrc.lines[cur_idx].text, x, cy, w, S(68), WHITE);
    int next_y = cy + ch + S(6);
    if (g_lrc.lines[cur_idx].trans) {
        int th = draw_text_wrap(F_S, g_lrc.lines[cur_idx].trans, x, next_y, w, S(54), ACCENT);
        next_y += th + S(10);
    } else {
        next_y += S(10);
    }

    /* Previous lines upward */
    int py = cy - S(12);
    for (int i = cur_idx - 1; i >= 0 && py > y - S(10); i--) {
        int lh = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
        py -= lh + S(10);
        if (py + lh < y) break;
        draw_text(F_S, g_lrc.lines[i].text, x, py, w, 0, DIM);
    }

    /* Upcoming lines downward */
    for (int i = cur_idx + 1; i < g_lrc.count && next_y < y + h - S(8); i++) {
        int lh = draw_text_wrap(F_S, g_lrc.lines[i].text, x, next_y, w, S(52), GRAY);
        next_y += lh + S(10);
    }

    SDL_RenderSetClipRect(ren, NULL);

    if (fabsf(g_lrc_offset) >= 0.05f) {
        char ob[48];
        snprintf(ob, sizeof(ob), TR("歌词偏移 %+.1fs", "Offset %+.1fs"), g_lrc_offset);
        draw_text(F_S, ob, x + w, y + h - S(22), S(180), 2, ACCENT);
    }
}

/* P3: 300ms UI seek debounce state */
static int    g_seek_pending = 0;
static int    g_seek_song = -1;
static double g_seek_target = 0.0;
static Uint32 g_seek_last_ms = 0;

static void seek_cancel(void) { g_seek_pending = 0; g_seek_song = -1; }
static void seek_queue_delta(double delta) {
    if (!sn.valid) return;
    if (!g_seek_pending || g_seek_song != sn.song) {
        g_seek_target = sn.elapsed;
        g_seek_song = sn.song;
        g_seek_pending = 1;
    }
    g_seek_target += delta;
    if (g_seek_target < 0.0) g_seek_target = 0.0;
    if (sn.dur > 1.0 && g_seek_target > sn.dur - 1.0) g_seek_target = sn.dur - 1.0;
    else if (sn.dur > 0.0 && g_seek_target > sn.dur) g_seek_target = sn.dur;
    g_seek_last_ms = SDL_GetTicks();
    dirty = 1;
}
static void seek_commit_if_due(Uint32 now, int force) {
    if (!g_seek_pending) return;
    if (!sn.valid || sn.song != g_seek_song) { g_seek_pending = 0; return; }
    if (!force && (now - g_seek_last_ms) < 300u) return;
    double delta = g_seek_target - sn.elapsed;
    g_seek_pending = 0;
    engine_seek(delta);
    dirty = 1;
}

/* V2: Now Playing capsule & VU helpers */
static int draw_pill_badge(int x, int y, int maxw, const char *txt, SDL_Color fg,
                           int bg_r, int bg_g, int bg_b, int bg_a,
                           int bd_r, int bd_g, int bd_b, int bd_a) {
    if (!txt || !txt[0] || maxw <= S(24)) return 0;
    int fh = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
    int ph = fh + S(8);
    if (ph < S(28)) ph = S(28);
    int tw = chain_width(F_S, txt);
    int pw = tw + S(20);
    if (pw > maxw) pw = maxw;
    int rad = ph / 2;
    fill_round(x, y, pw, ph, rad, bg_r, bg_g, bg_b, bg_a);
    draw_round_outline(x, y, pw, ph, rad, 1, bd_r, bd_g, bd_b, bd_a);
    draw_text_vcenter(F_S, txt, x + pw / 2, y, ph, pw - S(14), 1, fg);
    return pw;
}

static void draw_vu_bars_a(int cx, int cy, float vu_l, float vu_r, int active, int alpha) {
    if (alpha <= 0) return;
    if (alpha > 255) alpha = 255;
    static const float WTS[6] = { 1.00f, 0.88f, 0.74f, 0.58f, 0.42f, 0.28f };
    int r = (int)gcol[0], g = (int)gcol[1], b = (int)gcol[2];
    if (r + g + b < 80) { r = ACCENT.r; g = ACCENT.g; b = ACCENT.b; }
    if (vu_l < 0.f) vu_l = 0.f; else if (vu_l > 1.f) vu_l = 1.f;
    if (vu_r < 0.f) vu_r = 0.f; else if (vu_r > 1.f) vu_r = 1.f;
    for (int i = 0; i < 6; i++) {
        float lv = active ? (vu_l * WTS[i]) : 0.f;
        float rv = active ? (vu_r * WTS[i]) : 0.f;
        int hl = S(4) + (int)(lv * S(24) + 0.5f);
        int hr = S(4) + (int)(rv * S(24) + 0.5f);
        if (hl > S(28)) hl = S(28);
        if (hr > S(28)) hr = S(28);
        int lx = cx - S(168) - i * S(9);
        int rx = cx + S(164) + i * S(9);
        int la = ((active && lv > 0.04f) ? 215 : 55) * alpha / 255;
        int ra = ((active && rv > 0.04f) ? 215 : 55) * alpha / 255;
        fill_round(lx, cy - hl / 2, S(4), hl, S(2), r, g, b, la);
        fill_round(rx, cy - hr / 2, S(4), hr, S(2), r, g, b, ra);
    }
}

/* V5: Dedicated low-contrast eye-friendly dark bedside view for Now Playing */
static void draw_now_dim(int song) {
    fill(0, 0, W, H, 4, 5, 8, 255);
    anim = 0;

    SDL_Color c_clock = { 210, 202, 190, 255 };
    SDL_Color c_title = { 205, 200, 192, 255 };
    SDL_Color c_sub   = { 138, 136, 134, 255 };
    SDL_Color c_dim   = { 96,  98,  106, 255 };
    SDL_Color c_sleep = { 118, 158, 206, 255 };

    /* Left column: small muted cover (no neon glow) + large warm bedside clock + battery + sleep timer */
    int cov_sz = S(260), cov_x = S(84), cov_y = S(68);
    int cov_cx = cov_x + cov_sz / 2;

    fill_round(cov_x, cov_y, cov_sz, cov_sz, S(14), 16, 18, 24, 255);
    if (song >= 0 && song < g_nsongs) {
        if (now_tex) { SDL_Rect d = { cov_x, cov_y, cov_sz, cov_sz }; SDL_RenderCopy(ren, now_tex, NULL, &d); }
        else if (th_state && song < th_n && th_state[song] == 2 && th_tex[song]) {
            SDL_Rect d = { cov_x, cov_y, cov_sz, cov_sz }; SDL_RenderCopy(ren, th_tex[song], NULL, &d);
        } else {
            draw_placeholder(cov_x, cov_y, cov_sz, 0);
        }
    } else {
        draw_placeholder(cov_x, cov_y, cov_sz, 0);
    }
    /* Gentle cover dim veil so bright artwork never glares in a dark room */
    fill_round(cov_x, cov_y, cov_sz, cov_sz, S(14), 0, 0, 0, 90);
    draw_round_outline(cov_x, cov_y, cov_sz, cov_sz, S(14), 1, 56, 60, 72, 200);

    /* Large warm-gray bedside clock */
    bat_update();
    time_t t = time(NULL); struct tm tmv; char cb[24];
    localtime_r(&t, &tmv);
    strftime(cb, sizeof cb, clock_12h ? "%I:%M %p" : "%H:%M", &tmv);
    draw_text(F_XL, cb, cov_cx, cov_y + cov_sz + S(32), S(320), 1, c_clock);

    /* Battery + queue position */
    int q_cur = -1, q_tot = engine_get_queue(NULL, 0, &q_cur);
    char meta_l[96] = "";
    if (bat_pct >= 0 && q_tot > 0 && q_cur >= 0) {
        snprintf(meta_l, sizeof(meta_l), TR("%d / %d  \xC2\xB7  电量 %d%%%s", "%d / %d  \xC2\xB7  Bat %d%%%s"),
                 q_cur + 1, q_tot, bat_pct, bat_chg ? "+" : "");
    } else if (bat_pct >= 0) {
        snprintf(meta_l, sizeof(meta_l), TR("电量 %d%%%s", "Battery %d%%%s"), bat_pct, bat_chg ? "+" : "");
    } else if (q_tot > 0 && q_cur >= 0) {
        snprintf(meta_l, sizeof(meta_l), "%d / %d", q_cur + 1, q_tot);
    }
    if (meta_l[0]) draw_text(F_S, meta_l, cov_cx, cov_y + cov_sz + S(98), S(340), 1, c_sub);

    /* Sleep timer countdown */
    {
        char sbadge[64];
        sleep_fmt_badge(SDL_GetTicks(), sbadge, sizeof(sbadge));
        if (sbadge[0]) {
            char sl[80];
            snprintf(sl, sizeof(sl), "zzZ  %s", sbadge);
            draw_text(F_S, sl, cov_cx, cov_y + cov_sz + S(136), S(340), 1, c_sleep);
        }
    }

    /* Right column: soft track metadata */
    int rx = cov_x + cov_sz + S(56), rw = W - rx - S(56), ry = S(128);
    if (song >= 0 && song < g_nsongs) {
        int th = draw_text_wrap(F_L, g_songs[song].title, rx, ry, rw, S(140), c_title);
        const char *ar = g_songs[song].artist[0] ? g_songs[song].artist : TR("未知艺人", "Unknown artist");
        draw_text(F_M, ar, rx, ry + th + S(16), rw, 0, c_sub);
        if (g_songs[song].album[0]) {
            draw_text(F_S, g_songs[song].album, rx, ry + th + S(58), rw, 0, c_dim);
        }
        /* Subtle current synced lyric line if available */
        if (g_lrc.count > 0 && g_lrc.synced) {
            int li = lyrics_find_index(&g_lrc, sn.elapsed + (double)g_lrc_offset);
            if (li >= 0 && li < g_lrc.count && g_lrc.lines[li].text[0]) {
                draw_text_wrap(F_M, g_lrc.lines[li].text, rx, ry + th + S(112), rw, S(96), c_sub);
            }
        }
    } else {
        draw_text(F_L, TR("未在播放", "Idle"), rx, ry, rw, 0, c_sub);
    }

    /* Bottom ultra-thin progress bar & minimal bedside hint */
    int bx = S(64), bw = W - S(128), by = H - S(64), bh = S(4);
    char t1[16], t2[16];
    fmt_time(sn.elapsed, t1); fmt_time(sn.dur, t2);
    const char *hint = sn.paused
        ? TR("已暂停  \xC2\xB7  双击 A 继续  \xC2\xB7  B / START 退出暗屏", "Paused  \xC2\xB7  2xA Play  \xC2\xB7  B / START Exit")
        : TR("暗夜床头  \xC2\xB7  双击 A 暂停  \xC2\xB7  B / START 退出暗屏", "Bedside Mode  \xC2\xB7  2xA Pause  \xC2\xB7  B / START Exit");
    draw_text(F_S, t1, bx, by - S(36), S(120), 0, c_sub);
    draw_text(F_S, hint, W / 2, by - S(36), bw - S(220), 1, c_dim);
    if (sn.dur > 0) draw_text(F_S, t2, bx + bw, by - S(36), S(120), 2, c_sub);

    fill_round(bx, by, bw, bh, bh / 2, 34, 36, 44, 255);
    double frac = (sn.dur > 0) ? (sn.elapsed / sn.dur) : 0.0;
    if (frac < 0.0) frac = 0.0; else if (frac > 1.0) frac = 1.0;
    int pw = (int)(bw * frac);
    if (pw > 0) fill_round(bx, by, pw < bh ? bh : pw, bh, bh / 2, 132, 146, 168, 255);
}

static void draw_now(void) {
    int song = sn.valid ? sn.song : pending_song;
    update_now_art(song);
    if (g_lrc_view || platform_is_dim_mode()) lyrics_sync_for_song(song);
    if (platform_is_dim_mode()) {
        draw_now_dim(song);
        return;
    }
    { int r0, g0, b0; theme_rgb(0, 14, 14, 18, &r0, &g0, &b0); fill(0, 0, W, H, r0, g0, b0, 255); }
    if (blur_tex) {
        int side = W > H ? W : H;
        SDL_Rect d = { (W - side) / 2, (H - side) / 2, side, side };
        SDL_RenderCopy(ren, blur_tex, NULL, &d);
    }
    if (theme_cur > 0) fill(0, 0, W, H, (int)gcol[0] * 45 / 100, (int)gcol[1] * 45 / 100, (int)gcol[2] * 45 / 100, TINT_ALPHA);   /* other themes: veil in a darkened copy of the current glow color */
    else { int tr, tg, tb; theme_rgb(0, 0, 0, 0, &tr, &tg, &tb); fill(0, 0, W, H, tr, tg, tb, 120); }          /* default theme: plain dark veil */
    if (song < 0) { draw_text(F_L, TR("加载中...", "Loading..."), W / 2, H / 2, 0, 1, WHITE); return; }

    anim = 0;
    glow_target(pick_color(now_state == 2 ? now_col : th_color(song)));
    glow_step();

    /* 5s idle minimal Now Playing UI interpolation (0.0 = full, 1.0 = minimal) */
    float ce = g_clean_t * g_clean_t * (3.0f - 2.0f * g_clean_t);
    float cf = 1.0f - ce * 1.55f;
    if (cf < 0.0f) cf = 0.0f;
    int ctrl_a = (int)(cf * 255.0f + 0.5f);
    int ctrl_slide = (int)(S(30) * ce + 0.5f);

    int top = S(24) + (int)(S(28) * ce + 0.5f), A = now_art_size(), ax = S(40);
    int bw = S(640) + (int)(S(200) * ce + 0.5f);
    int bx = (W - bw) / 2;
    int by = (H - S(152)) + (int)(S(96) * ce + 0.5f);
    int bh = S(8);

    draw_visualizer(ax + A / 2, top + A / 2, A);       /* over the blur, behind the art */

    fill_round(ax + S(6), top + S(8), A, A, S(16), 0, 0, 0, 95);
    fill_round(ax, top, A, A, S(16), 18, 20, 26, 255); /* opaque rounded backing prevents visualizer corner bleed */
    if (now_tex) { SDL_Rect d = { ax, top, A, A }; SDL_RenderCopy(ren, now_tex, NULL, &d); }
    else if (th_state[song] == 2) { SDL_Rect d = { ax, top, A, A }; SDL_RenderCopy(ren, th_tex[song], NULL, &d); }
    else draw_placeholder(ax, top, A, 1);
    glow_round(ax - 2, top - 2, A + 4, A + 4, S(18));

    int tx = ax + A + S(40), tw = W - tx - S(36), ty = top + S(28);
    int is_fav = fav_is_song(song);
    char tline[160];
    if (is_fav) snprintf(tline, sizeof(tline), "%s  \xE2\x99\xA5", g_songs[song].title);
    else snprintf(tline, sizeof(tline), "%s", g_songs[song].title);

    if (g_lrc_view) {
        draw_text_marquee(F_M, tline, tx, ty, tw, WHITE);
        const char *ar = g_songs[song].artist[0] ? g_songs[song].artist : TR("未知艺人", "Unknown artist");
        draw_text(F_S, ar, tx, ty + S(34), tw, 0, GRAY);
        int lrc_h = (by - S(18)) - (ty + S(74));
        if (lrc_h > S(80)) draw_now_lyrics(tx, ty + S(74), tw, lrc_h);
    } else {
        int h = draw_text_wrap(F_L, tline, tx, ty + S(12), tw, S(150), WHITE);
        const char *ar = g_songs[song].artist[0] ? g_songs[song].artist : TR("未知艺人", "Unknown artist");
        draw_text_marquee(F_M, ar, tx, ty + S(12) + h + S(12), tw, GRAY);

        int q_cur = -1;
        int q_tot = engine_get_queue(NULL, 0, &q_cur);
        char alb_line[200] = "";
        if (g_songs[song].album[0] && q_tot > 0 && q_cur >= 0) {
            snprintf(alb_line, sizeof(alb_line), "%s  \xC2\xB7  %d / %d", g_songs[song].album, q_cur + 1, q_tot);
        } else if (g_songs[song].album[0]) {
            snprintf(alb_line, sizeof(alb_line), "%s", g_songs[song].album);
        } else if (q_tot > 0 && q_cur >= 0) {
            snprintf(alb_line, sizeof(alb_line), "%d / %d", q_cur + 1, q_tot);
        }
        if (alb_line[0]) draw_text(F_S, alb_line, tx, ty + S(12) + h + S(52), tw, 0, DIM);

        /* V2: Real translucent rounded capsule for audio chain + compact side-by-side status pills */
        EngineAudioInfo ainfo;
        engine_get_audio_info(&ainfo);
        int pill_y = ty + S(12) + h + S(90);
        int pill_h = (fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24)) + S(8);
        if (pill_h < S(28)) pill_h = S(28);
        if (ainfo.playing_valid) {
            char sr_s[24], badge[128];
            fmt_rate_khz(ainfo.sample_rate, sr_s, sizeof(sr_s));
            if (ainfo.using_usb) {
                snprintf(badge, sizeof(badge), "USB DAC \xC2\xB7 %s \xC2\xB7 %s",
                         ainfo.is_float ? "32-bit Float" : (ainfo.bit_depth == 32 ? "32-bit" : "16-bit"), sr_s);
                draw_pill_badge(tx, pill_y, tw, badge, ACCENT,
                                14, 42, 40, 210, ACCENT.r, ACCENT.g, ACCENT.b, 210);
            } else {
                const char *cd = ainfo.src_codec[0] ? ainfo.src_codec : "PCM";
                if (ainfo.src_bit_depth > 0) snprintf(badge, sizeof(badge), "%s %d-bit \xC2\xB7 %s", cd, ainfo.src_bit_depth, sr_s);
                else snprintf(badge, sizeof(badge), "%s \xC2\xB7 %s", cd, sr_s);
                draw_pill_badge(tx, pill_y, tw, badge, GRAY,
                                26, 30, 42, 200, 125, 135, 155, 165);
            }
            pill_y += pill_h + S(10);
        }

        /* Compact secondary status pills (source codec/bit-depth, EQ, ReplayGain, Sleep timer, Lyrics hint) */
        int px = tx, pmax = tx + tw, gap = S(8);
        if (ainfo.playing_valid && ainfo.using_usb && ainfo.src_codec[0]) {
            char sb[40];
            if (ainfo.src_bit_depth > 0) snprintf(sb, sizeof(sb), "%s %d-bit", ainfo.src_codec, ainfo.src_bit_depth);
            else if (ainfo.src_bitrate_kbps > 0) snprintf(sb, sizeof(sb), "%s %dk", ainfo.src_codec, ainfo.src_bitrate_kbps);
            else snprintf(sb, sizeof(sb), "%s", ainfo.src_codec);
            int pw = draw_pill_badge(px, pill_y, pmax - px, sb, GRAY, 26, 30, 42, 195, 115, 125, 145, 150);
            if (pw > 0) px += pw + gap;
        }
        {
            UsbLinkState ust;
            usbaudio_link_get_state(&ust);
            int usb_eq_on = (ainfo.using_usb && ust.daemon_alive && ust.eq_enabled);
            int loc_eq_on = (engine_has_active_eq() && !engine_get_eq_bypass());
            if (usb_eq_on || loc_eq_on) {
                const char *eq_lbl = usb_eq_on ? "USB EQ" : "EQ";
                int need = chain_width(F_S, eq_lbl) + S(20);
                if (px > tx && px + need > pmax) { px = tx; pill_y += pill_h + S(8); }
                int pw = draw_pill_badge(px, pill_y, pmax - px, eq_lbl,
                                         (SDL_Color){ 120, 205, 255, 255 }, 20, 38, 60, 205, 100, 175, 255, 190);
                if (pw > 0) px += pw + gap;
            }
        }
        if (engine_get_replaygain_mode() != RG_OFF) {
            const char *rg_lbl = engine_get_replaygain_mode() == RG_ALBUM ? "RG Album" : "RG Track";
            int need = chain_width(F_S, rg_lbl) + S(20);
            if (px > tx && px + need > pmax) { px = tx; pill_y += pill_h + S(8); }
            int pw = draw_pill_badge(px, pill_y, pmax - px, rg_lbl,
                                     (SDL_Color){ 210, 180, 255, 255 }, 38, 28, 58, 200, 170, 130, 235, 180);
            if (pw > 0) px += pw + gap;
        }
        {
            char sbadge[64];
            sleep_fmt_badge(SDL_GetTicks(), sbadge, sizeof(sbadge));
            if (sbadge[0]) {
                char zlbl[80];
                snprintf(zlbl, sizeof(zlbl), "zzZ %s", sbadge);
                int need = chain_width(F_S, zlbl) + S(20);
                if (px > tx && px + need > pmax) { px = tx; pill_y += pill_h + S(8); }
                int pw = draw_pill_badge(px, pill_y, pmax - px, zlbl,
                                         (SDL_Color){ 135, 195, 255, 255 }, 20, 34, 58, 210, 100, 175, 255, 200);
                if (pw > 0) px += pw + gap;
            }
        }
        if (g_lrc.count > 0 && ctrl_a > 12) {
            const char *ll = TR("\xE2\x86\x91 歌词", "Up Lyrics");
            int need = chain_width(F_S, ll) + S(20);
            if (px > tx && px + need > pmax) { px = tx; pill_y += pill_h + S(8); }
            int lw = need > (pmax - px) ? (pmax - px) : need;
            if (lw > S(24)) {
                int rad = pill_h / 2;
                fill_round(px, pill_y, lw, pill_h, rad, 16, 40, 38, 195 * ctrl_a / 255);
                draw_round_outline(px, pill_y, lw, pill_h, rad, 1, ACCENT.r, ACCENT.g, ACCENT.b, 175 * ctrl_a / 255);
                draw_text_vcenter_a(F_S, ll, px + lw / 2, pill_y, pill_h, lw - S(14), 1, ACCENT, ctrl_a);
            }
        }
    }

    int seeking_now = (g_seek_pending && sn.valid && g_seek_song == sn.song);
    double show_el = seeking_now ? g_seek_target : sn.elapsed;
    fill_round(bx, by, bw, bh, bh / 2, 255, 255, 255, 55);
    double frac = sn.dur > 0 ? show_el / sn.dur : 0; if (frac < 0) frac = 0; if (frac > 1) frac = 1;
    int pw = (int)(bw * frac);
    if (pw > 0) {
        if (!grad_on()) {
            int pr = (int)gcol[0], pg = (int)gcol[1], pb_ = (int)gcol[2];
            if (pr + pg + pb_ < 60) { pr = ACCENT.r; pg = ACCENT.g; pb_ = ACCENT.b; }
            fill_round(bx, by, pw < bh ? bh : pw, bh, bh / 2, pr, pg, pb_, 255);
        } else {
            int segs = 32;
            for (int i = 0; i < segs; i++) {
                int x0 = bx + bw * i / segs, x1 = bx + bw * (i + 1) / segs, r, g, b;
                if (x0 >= bx + pw) break;
                if (x1 > bx + pw) x1 = bx + pw;
                grad_rgb((i + 0.5f) / segs, &r, &g, &b);
                fill_round(x0, by, x1 - x0, bh, (i == 0 || x1 == bx + pw) ? bh / 2 : 0, r, g, b, 255);
            }
        }
    }
    char t1[16], t2[16];
    fmt_time(show_el, t1); fmt_time(sn.dur, t2);
    /* Glowing white circular slider thumb + enlarged target time bubble during seek preview */
    {
        int thumb_x = bx + pw;
        if (thumb_x < bx + S(4)) thumb_x = bx + S(4);
        if (thumb_x > bx + bw - S(4)) thumb_x = bx + bw - S(4);
        int thumb_y = by + bh / 2;
        int tr_out = seeking_now ? S(15) : S(11);
        int tr_in  = seeking_now ? S(10) : S(7);
        int gr = (int)gcol[0], gg = (int)gcol[1], gb = (int)gcol[2];
        if (gr + gg + gb < 60) { gr = ACCENT.r; gg = ACCENT.g; gb = ACCENT.b; }
        fill_round(thumb_x - tr_out, thumb_y - tr_out, tr_out * 2, tr_out * 2, tr_out, gr, gg, gb, seeking_now ? 125 : 80);
        circle(thumb_x, thumb_y, tr_in, 255, 255, 255);
        if (seeking_now) {
            char sbub[48];
            int dsec = (int)lround(g_seek_target - sn.elapsed);
            snprintf(sbub, sizeof(sbub), "\xE2\x86\x92 %s (%+ds)", t1, dsec);
            int pw_b = chain_width(F_S, sbub) + S(24);
            int ph_b = (fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24)) + S(8);
            int rx = thumb_x - pw_b / 2;
            if (rx < bx) rx = bx;
            if (rx + pw_b > bx + bw) rx = bx + bw - pw_b;
            int ry_b = by - ph_b - S(14);
            fill_round(rx, ry_b, pw_b, ph_b, S(10), 22, 26, 36, 238);
            draw_round_outline(rx, ry_b, pw_b, ph_b, S(10), 1, gr, gg, gb, 220);
            draw_text_vcenter(F_S, sbub, rx + pw_b / 2, ry_b, ph_b, pw_b - S(10), 1, WHITE);
        }
    }
    draw_text(F_S, t1, bx, by + S(14), 0, 0, seeking_now ? ACCENT : GRAY);
    if (sn.dur > 0) draw_text(F_S, t2, bx + bw, by + S(14), 0, 2, GRAY);

    if (ctrl_a > 4) {
        int cy = H - S(86) + ctrl_slide, cx = W / 2, R = S(30);
        {
            float vl = 0.f, vr = 0.f;
            engine_get_vu(&vl, &vr);
            draw_vu_bars_a(cx, cy, vl, vr, sn.valid && !sn.paused && !sn.ended, ctrl_a);
        }
        tri_a(cx - S(118), cy, S(34), -1, 255, 255, 255, ctrl_a);
        fill(cx - S(118) - S(24), cy - S(17), S(5), S(34), 255, 255, 255, ctrl_a);
        circle_a(cx, cy, R, 255, 255, 255, ctrl_a);
        if (sn.paused) tri_a(cx, cy, S(32), 1, 20, 20, 24, ctrl_a);
        else { fill(cx - S(11), cy - S(14), S(7), S(28), 20, 20, 24, ctrl_a); fill(cx + S(4), cy - S(14), S(7), S(28), 20, 20, 24, ctrl_a); }
        tri_a(cx + S(118), cy, S(34), 1, 255, 255, 255, ctrl_a);
        fill(cx + S(118) + S(19), cy - S(17), S(5), S(34), 255, 255, 255, ctrl_a);

        icon_shuffle_a(bx + S(30), cy, sn.shuffle, ctrl_a);
        icon_repeat_a(bx + bw - S(30), cy, sn.repeat, ctrl_a);

        const char *hint = g_lrc_view
            ? ((g_lrc.count > 0 && !g_lrc.synced)
                ? TR("A 暂停   \xE2\x86\x91 封面   \xE2\x86\x93 翻行   L1/R1 切歌   左右 快进   MENU 菜单/说明   B 返回",
                     "A Play   Up Cover   Dn Scroll   L1/R1 Track   L/R Seek   MENU Menu/Help   B Back")
                : TR("A 暂停   \xE2\x86\x91 封面   \xE2\x86\x93 收藏   L1/R1 切歌   左右 快进   MENU 菜单/说明   B 返回",
                     "A Play   Up Cover   Dn Fav   L1/R1 Track   L/R Seek   MENU Menu/Help   B Back"))
            : TR("A 暂停   \xE2\x86\x91 歌词   \xE2\x86\x93 收藏   L1/R1 切歌   左右 快进   MENU 菜单/说明   B 返回",
                 "A Play   Up Lyrics   Dn Fav   L1/R1 Track   L/R Seek   MENU Menu/Help   B Back");
        draw_footer_pills_a(hint, H - S(38) + ctrl_slide / 2, S(36), 0, ctrl_a);
    }
}

/* V3: 4px translucent rounded scrollbar for long lists and modals */
static void draw_scrollbar(int x, int y, int h, float pos, int visible, int total) {
    if (total <= visible || visible <= 0 || h <= S(20)) return;
    int w = S(4); if (w < 3) w = 3;
    int rad = w / 2; if (rad < 1) rad = 1;
    fill_round(x, y, w, h, rad, 255, 255, 255, 34);
    int thumb_h = h * visible / total;
    if (thumb_h < S(26)) thumb_h = S(26);
    if (thumb_h > h) thumb_h = h;
    float max_pos = (float)(total - visible);
    float frac = (max_pos > 0.f) ? (pos / max_pos) : 0.f;
    if (frac < 0.f) frac = 0.f; else if (frac > 1.f) frac = 1.f;
    int thumb_y = y + (int)((h - thumb_h) * frac + 0.5f);
    int r = (int)gcol[0], g = (int)gcol[1], b = (int)gcol[2];
    if (r + g + b < 70) { r = ACCENT.r; g = ACCENT.g; b = ACCENT.b; }
    fill_round(x, thumb_y, w, thumb_h, rad, r, g, b, 190);
}

/* V3: Footer key-cap pills ("[A]" + soft action text) */
static void draw_footer_pills_a(const char *hint, int y_bar, int bar_h, int draw_bg, int alpha) {
    if (alpha <= 0) return;
    if (alpha > 255) alpha = 255;
    if (draw_bg) {
        int br, bg_, bb; theme_rgb(1, 0, 0, 0, &br, &bg_, &bb);
        fill(0, y_bar, W, bar_h, br, bg_, bb, alpha);
        fill(0, y_bar, W, 1, (int)gcol[0], (int)gcol[1], (int)gcol[2], 110 * alpha / 255);
    }
    if (!hint || !hint[0]) return;

    typedef struct { char key[40]; char desc[64]; int kw, dw, has_key; } PillSeg;
    static PillSeg cached_segs[12];
    static int cached_nseg = 0, cached_total_w = 0, cached_w = -1;
    static uint32_t cached_hash = 0;
    const int gap_kd = S(6), gap_seg = S(16);
    uint32_t h_key = fnv1a_str(hint) ^ (uint32_t)(W * 131);
    if (h_key != cached_hash || cached_w != W) {
        cached_hash = h_key;
        cached_w = W;
        cached_nseg = 0;
        cached_total_w = 0;
        const char *p = hint;
        while (*p && cached_nseg < 12) {
            while (*p == ' ') p++;
            if (!*p) break;
            const char *sep = strstr(p, "  ");
            size_t slen = sep ? (size_t)(sep - p) : strlen(p);
            char raw[104];
            if (slen >= sizeof(raw)) slen = sizeof(raw) - 1;
            memcpy(raw, p, slen);
            raw[slen] = '\0';
            while (slen > 0 && raw[slen - 1] == ' ') raw[--slen] = '\0';

            char *sp = strchr(raw, ' ');
            if (sp && raw[0] != '(') {
                char *next = sp;
                while (*next == ' ') next++;
                if (next[0] == '/' && (next[1] == ' ' || next[1] == '\0')) {
                    char *after = next + 1;
                    while (*after == ' ') after++;
                    char *sp2 = strchr(after, ' ');
                    if (sp2) sp = sp2;
                }
                *sp = '\0';
                const char *desc = sp + 1;
                while (*desc == ' ') desc++;
                snprintf(cached_segs[cached_nseg].key, sizeof(cached_segs[0].key), "%s", raw);
                snprintf(cached_segs[cached_nseg].desc, sizeof(cached_segs[0].desc), "%s", desc);
                cached_segs[cached_nseg].has_key = 1;
                int kw = chain_width(F_S, cached_segs[cached_nseg].key) + S(14);
                if (kw < S(26)) kw = S(26);
                int dw = desc[0] ? chain_width(F_S, desc) : 0;
                cached_segs[cached_nseg].kw = kw;
                cached_segs[cached_nseg].dw = dw;
                int sw = kw + (dw > 0 ? gap_kd + dw : 0);
                if (cached_total_w + (cached_nseg ? gap_seg : 0) + sw > W - S(28)) break;
                cached_total_w += (cached_nseg ? gap_seg : 0) + sw;
                cached_nseg++;
            } else {
                cached_segs[cached_nseg].key[0] = '\0';
                snprintf(cached_segs[cached_nseg].desc, sizeof(cached_segs[0].desc), "%s", raw);
                cached_segs[cached_nseg].has_key = 0;
                cached_segs[cached_nseg].kw = 0;
                cached_segs[cached_nseg].dw = chain_width(F_S, raw);
                if (cached_total_w + (cached_nseg ? gap_seg : 0) + cached_segs[cached_nseg].dw > W - S(28)) break;
                cached_total_w += (cached_nseg ? gap_seg : 0) + cached_segs[cached_nseg].dw;
                cached_nseg++;
            }
            if (!sep) break;
            p = sep + 2;
        }
    }
    const PillSeg *segs = cached_segs;
    int nseg = cached_nseg, total_w = cached_total_w;

    int fh = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
    int ph = fh + S(4);
    if (ph < S(24)) ph = S(24);
    if (ph > bar_h - S(6)) ph = bar_h - S(6);
    int py = y_bar + (bar_h - ph) / 2;
    int x = (W - total_w) / 2;
    if (x < S(14)) x = S(14);

    int pill_bg_a = (draw_bg ? 240 : 210) * alpha / 255;
    int pill_bd_a = (draw_bg ? 225 : 195) * alpha / 255;
    for (int i = 0; i < nseg; i++) {
        if (segs[i].has_key) {
            fill_round(x, py, segs[i].kw, ph, S(6), 36, 42, 58, pill_bg_a);
            draw_round_outline(x, py, segs[i].kw, ph, S(6), 1, 82, 92, 122, pill_bd_a);
            draw_text_vcenter_a(F_S, segs[i].key, x + segs[i].kw / 2, py, ph, segs[i].kw - S(4), 1, WHITE, alpha);
            x += segs[i].kw;
            if (segs[i].dw > 0) {
                x += gap_kd;
                draw_text_vcenter_a(F_S, segs[i].desc, x, y_bar, bar_h, segs[i].dw + S(4), 0, GRAY, alpha);
                x += segs[i].dw;
            }
        } else {
            draw_text_vcenter_a(F_S, segs[i].desc, x, y_bar, bar_h, segs[i].dw + S(4), 0, DIM, alpha);
            x += segs[i].dw;
        }
        x += gap_seg;
    }
}

/* ---------- shared pieces: footer, title header, on-screen keyboard ---------- */
static void draw_footer(const char *hint) {
    draw_footer_pills_a(hint, H - S(40), S(40), 1, 255);
}
static void draw_toast(void) {
    if (!toast_msg[0]) return;
    Uint32 now = SDL_GetTicks();
    if (now - toast_t > 2600) { toast_msg[0] = 0; return; }
    int w = chain_width(F_M, toast_msg) + S(48); if (w > W - S(60)) w = W - S(60);
    int h = S(52), x = (W - w) / 2, y = H - S(124);
    fill_round(x, y, w, h, S(14), 24, 24, 30, 235);
    draw_round_outline(x, y, w, h, S(14), 1, ACCENT.r, ACCENT.g, ACCENT.b, 150);
    draw_text_vcenter(F_M, toast_msg, W / 2, y, h, w - S(30), 1, ACCENT);
}
static void draw_playlists(View *v, int n) {
    int bgr, bgg, bgb; theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    anim = 0; glow_target(pick_color(0x00DCFF)); glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    int mini_h = mini_bar_active() ? S(38) : 0;
    int y0 = S(60), rowh = S(78), x = S(28), w = W - S(56), vis = (H - y0 - S(40) - mini_h - S(10)) / rowh;
    if (vis < 1) vis = 1;
    if (v->sel >= n) v->sel = n - 1;
    if (v->sel < 0) v->sel = 0;
    if (v->sel < v->top) v->top = v->sel;
    if (v->sel >= v->top + vis) v->top = v->sel - vis + 1;
    for (int i = v->top; i < n && i < v->top + vis; i++) {
        int y = y0 + S(8) + (i - v->top) * rowh, sel = (i == v->sel);
        if (i == 0) draw_text(F_L, TR("+  新建歌单", "+  New Playlist"), x + S(20), y + S(18), w - S(40), 0, sel ? WHITE : ACCENT);
        else {
            char sub[48];
            if (g_ui_lang == LANG_ZH) snprintf(sub, sizeof sub, "%d 首歌曲", pls[i - 1].n);
            else snprintf(sub, sizeof sub, "%d song%s", pls[i - 1].n, pls[i - 1].n == 1 ? "" : "s");
            const char *pname = !strcasecmp(pls[i - 1].name, FAV_PL_NAME)
                                ? TR("\xE2\x99\xA5 我喜欢的音乐", "\xE2\x99\xA5 Favorites")
                                : pls[i - 1].name;
            if (sel) draw_text_marquee(F_L, pname, x + S(20), y + S(6), w - S(40), WHITE);
            else draw_text(F_L, pname, x + S(20), y + S(6), w - S(40), 0, GRAY);
            draw_text(F_S, sub, x + S(20), y + S(42), w - S(40), 0, DIM);
        }
        if (sel) glow_rect(x - S(8), y, w + S(16), rowh - S(10));
    }
    draw_scrollbar(W - S(10), y0 + S(10), H - y0 - S(40) - mini_h - S(20), (float)v->top, vis, n);
    draw_mini_player();
    draw_footer(v->sel == 0
        ? (start_dim
           ? TR("A 新建   L1/R1 切页   START 暗屏   Y 正在播放   SELECT 息屏   MENU 菜单",
                "A Create   L1/R1 Tabs   START Dim   Y Now playing   SELECT Screen off   MENU Options")
           : TR("A 新建   L1/R1 切页   START 全部随机   Y 正在播放   SELECT 息屏   MENU 菜单",
                "A Create   L1/R1 Tabs   START Shuffle all   Y Now playing   SELECT Screen off   MENU Options"))
        : (start_dim
           ? TR("A 打开   X 删除   L1/R1 切页   START 暗屏   Y 正在播放   SELECT 息屏   MENU 菜单",
                "A Open   X Delete   L1/R1 Tabs   START Dim   Y Now playing   SELECT Screen off   MENU Options")
           : TR("A 打开   X 删除   L1/R1 切页   START 全部随机   Y 正在播放   SELECT 息屏   MENU 菜单",
                "A Open   X Delete   L1/R1 Tabs   START Shuffle all   Y Now playing   SELECT Screen off   MENU Options")));
    draw_header(v, n);
}
static void draw_title_header(const char *title, const char *right) {
    int hr, hg, hb; theme_rgb(1, 0, 0, 0, &hr, &hg, &hb);
    const int bar_h = S(60);
    fill(0, 0, W, bar_h, hr, hg, hb, 255);
    int tw = draw_text_vcenter(F_L, title, S(24), 0, bar_h, W / 2, 0, WHITE);
    int cl = draw_clock_battery();                                   /* text goes in the gap between the title and the clock */
    int gap = cl - S(24) - (S(24) + tw + S(24));
    if (right && right[0] && gap > S(70)) draw_text_vcenter(F_S, right, cl - S(24), 0, bar_h, gap, 2, GRAY);
    fill(0, S(59), W, 1, (int)gcol[0], (int)gcol[1], (int)gcol[2], 110);
}

typedef struct { char text[200]; int layer, x, y, cur; } Kbd;       /* cur = byte offset of the typing cursor */
static const char *KB[3][4] = {
    { "1234567890", "qwertyuiop", "asdfghjkl-", "zxcvbnm._/" },
    { "1234567890", "QWERTYUIOP", "ASDFGHJKL-", "ZXCVBNM._/" },
    { "!@#$%^&*()", "[]{}<>|\\~`", ":;'\"?=+,.-", "/_:&%#@$()" } };
enum { KR_NONE, KR_CHANGED, KR_SUBMIT, KR_CANCEL, KR_LEFT, KR_RIGHT };

static void key_rgb(int *r, int *g, int *b) {
    int br, bg_, bb; theme_rgb(1, 0, 0, 0, &br, &bg_, &bb);
    *r = br + 30 > 255 ? 255 : br + 30; *g = bg_ + 30 > 255 ? 255 : bg_ + 30; *b = bb + 38 > 255 ? 255 : bb + 38;
}
static void kbd_box(const Kbd *k, int x, int y, int w, int h, int focused, const char *placeholder) {
    int r, g, b; key_rgb(&r, &g, &b);
    fill_round(x, y, w, h, S(10), r, g, b, 255);
    if (focused) draw_round_outline(x, y, w, h, S(10), S(2), (int)gcol[0], (int)gcol[1], (int)gcol[2], 210);
    int fh_l = fonts[F_L] ? TTF_FontHeight(fonts[F_L]) : S(36);
    int tx = x + S(14), ty = y + (h - fh_l) / 2, maxw = w - S(28);
    int len = (int)strlen(k->text), cur = k->cur < 0 ? 0 : k->cur > len ? len : k->cur;
    if (!len) {
        if (!focused) draw_text(F_L, placeholder, tx, ty, maxw, 0, DIM);
        else { draw_text(F_L, placeholder, tx + S(6), ty, maxw - S(6), 0, DIM); fill(tx, y + (h - S(34)) / 2, S(3), S(34), 255, 255, 255, 255); }
        return;
    }
    int st = 0; char pre[220];                       /* long text scrolls so the cursor stays inside the box */
    for (;;) {
        int n = cur - st; memcpy(pre, k->text + st, (size_t)n); pre[n] = 0;
        if (st >= cur || chain_width(F_L, pre) <= maxw - S(30)) break;
        st++; while (st < len && ((unsigned char)k->text[st] & 0xC0) == 0x80) st++;
    }
    draw_text(F_L, k->text + st, tx, ty, maxw, 0, WHITE);
    if (focused) fill(tx + chain_width(F_L, pre), y + (h - S(34)) / 2, S(3), S(34), 255, 255, 255, 255);
}
static void kbd_draw(const Kbd *k, int x0, int y0, int kw, int kh, int focused, const char *a3, const char *a4) {
    int r, g, b; key_rgb(&r, &g, &b);
    int f = kw >= S(70) ? F_L : F_M, rad = kw / 6;
    for (int ry = 0; ry < 4; ry++) for (int cx = 0; cx < 10; cx++) {
        int x = x0 + cx * kw, y = y0 + ry * kh, sel = focused && k->y == ry && k->x == cx;
        fill_round(x + 2, y + 2, kw - 4, kh - 4, rad, r, g, b, 255);
        char ch[2] = { KB[k->layer][ry][cx], 0 };
        draw_text_vcenter(f, ch, x + kw / 2, y + 2, kh - 4, 0, 1, sel ? WHITE : GRAY);
        if (sel) glow_round(x + 2, y + 2, kw - 4, kh - 4, rad);
    }
    static const char *lname[3] = { "abc", "ABC", "#+=" };
    char l0[32]; snprintf(l0, sizeof l0, TR("键盘: %s", "Layer: %s"), lname[k->layer]);
    const char *lab[5] = { l0, TR("空格", "Space"), TR("退格", "Delete"), a3, a4 };
    int aw = 2 * kw, ay = y0 + 4 * kh + S(6), af = kw >= S(70) ? F_M : F_S;
    for (int i = 0; i < 5; i++) {
        int x = x0 + i * aw, sel = focused && k->y == 4 && k->x == i;
        fill_round(x + 2, ay + 2, aw - 4, kh - 4, rad, r, g, b, 255);
        draw_text_vcenter(af, lab[i], x + aw / 2, ay + 2, kh - 4, aw - S(8), 1, sel ? WHITE : GRAY);
        if (sel) glow_round(x + 2, ay + 2, aw - 4, kh - 4, rad);
    }
}
/* edges: 1 = moving off the left/right edge reports KR_LEFT/KR_RIGHT (so a neighbor can take focus), 0 = wrap */
static void kbd_insert(Kbd *k, const char *str) {          /* inserts at the cursor */
    size_t len = strlen(k->text), n = strlen(str);
    if (len + n >= sizeof k->text - 1) return;
    memmove(k->text + k->cur + n, k->text + k->cur, len - (size_t)k->cur + 1);
    memcpy(k->text + k->cur, str, n); k->cur += (int)n;
}
static void kbd_backspace(Kbd *k) {                    /* removes the whole character before the cursor (Japanese etc. is several bytes) */
    int c = k->cur; if (c <= 0) return;
    int p = c - 1; while (p > 0 && ((unsigned char)k->text[p] & 0xC0) == 0x80) p--;
    memmove(k->text + p, k->text + c, strlen(k->text) - (size_t)c + 1); k->cur = p;
}
static void kbd_move(Kbd *k, int d) {
    int len = (int)strlen(k->text);
    if (d < 0) { if (k->cur > 0) { int p = k->cur - 1; while (p > 0 && ((unsigned char)k->text[p] & 0xC0) == 0x80) p--; k->cur = p; } }
    else if (k->cur < len) { int p = k->cur + 1; while (p < len && ((unsigned char)k->text[p] & 0xC0) == 0x80) p++; k->cur = p; }
}
static int kbd_press(Kbd *k, int bt, int edges) {
    int len = (int)strlen(k->text);
    if (k->cur > len) k->cur = len;
    if (k->cur < 0) k->cur = 0;
    int rowlen = k->y == 4 ? 5 : 10;
    switch (bt) {
    case BT_LEFT:  if (k->x > 0) k->x--; else if (edges) return KR_LEFT; else k->x = rowlen - 1; break;
    case BT_RIGHT: if (k->x < rowlen - 1) k->x++; else if (edges) return KR_RIGHT; else k->x = 0; break;
    case BT_UP:    if (k->y == 0) { k->y = 4; k->x /= 2; } else if (k->y == 4) { k->y = 3; k->x *= 2; } else k->y--; break;
    case BT_DOWN:  if (k->y == 3) { k->y = 4; k->x /= 2; } else if (k->y == 4) { k->y = 0; k->x *= 2; } else k->y++; break;
    case BT_L1:    kbd_move(k, -1); break;                      /* move the typing cursor */
    case BT_R1:    kbd_move(k, 1); break;
    case BT_Y:     k->layer = (k->layer + 1) % 3; break;
    case BT_START: return KR_SUBMIT;
    case BT_L2: case BT_R2: return KR_CANCEL;                 /* quick exit from any keyboard */
    case BT_B:     if (!len) return KR_CANCEL; if (k->cur > 0) { kbd_backspace(k); return KR_CHANGED; } break;
    case BT_X:     kbd_insert(k, " "); return KR_CHANGED;
    case BT_A:
        if (k->y < 4) { char ch[2] = { KB[k->layer][k->y][k->x], 0 }; kbd_insert(k, ch); return KR_CHANGED; }
        else if (k->x == 0) k->layer = (k->layer + 1) % 3;
        else if (k->x == 1) { kbd_insert(k, " "); return KR_CHANGED; }
        else if (k->x == 2) { if (k->cur > 0) { kbd_backspace(k); return KR_CHANGED; } }
        else if (k->x == 3) return KR_SUBMIT;
        else return KR_CANCEL;
        break;
    }
    return KR_NONE;
}

/* ---------- playlist name screen (SCR_PLNAME) ---------- */
static Kbd plkb; static int plname_song = -1, plname_ret = SCR_GRID;
static void plname_open(int song, int ret) { memset(&plkb, 0, sizeof plkb); plname_song = song; plname_ret = ret; scr = SCR_PLNAME; }
static void draw_footer(const char *hint);
static void draw_plname(void) {
    int bgr, bgg, bgb; theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    anim = 0; glow_target(pick_color(0x00DCFF)); glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    int top = S(60), kw = S(86), kh = S(74), x0 = (W - 10 * kw) / 2;
    kbd_box(&plkb, x0, top + S(24), 10 * kw, S(60), 1, TR("输入歌单名称", "Playlist name"));
    kbd_draw(&plkb, x0, top + S(110), kw, kh, 1, TR("创建", "Create"), TR("取消", "Cancel"));
    draw_footer(TR("A 输入   B 退格   X 空格   Y 切换键盘   L1/R1 光标   L2 退出   START 创建",
                   "A Type   B Delete   X Space   Y Layer   L1/R1 Cursor   L2 Exit   START Create"));
    draw_title_header(TR("新建歌单", "New playlist"), plname_song >= 0 ? TR("将自动加入当前歌曲", "the current song is added") : "");
}
static void plname_press(int bt) {
    int r = kbd_press(&plkb, bt, 0);
    if (r == KR_CANCEL) { scr = plname_ret; return; }
    if (r != KR_SUBMIT) return;
    char name[64]; const char *a = plkb.text; while (*a == ' ') a++;
    snprintf(name, sizeof name, "%s", a);
    size_t n = strlen(name);
    if (n > 0) {                                                       /* a 63-byte cut may have split the last character: drop it */
        size_t q = n - 1; while (q > 0 && ((unsigned char)name[q] & 0xC0) == 0x80) q--;
        unsigned char lead = (unsigned char)name[q]; size_t need = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
        if (q + need > n) { name[q] = 0; n = q; }
    }
    while (n > 0 && name[n - 1] == ' ') name[--n] = 0;
    if (!name[0]) { ui_toast(TR("请先输入歌单名称", "Type a name first")); return; }
    int pi = pl_new(name);
    if (pi < 0) { ui_toast(TR("创建歌单失败", "Couldn't create the playlist")); scr = plname_ret; return; }
    if (plname_song >= 0) pl_add_path(pi, g_songs[plname_song].path);
    pl_save();
    char m[160]; snprintf(m, sizeof m, plname_song >= 0 ? TR("已创建「%s」并加入当前歌曲", "Created \"%s\" and added the song") : TR("已创建「%s」", "Created \"%s\""), name); ui_toast(m);
    scr = plname_ret;
    if (plname_ret == SCR_GRID && vd == 0 && vs[0].kind == VK_PLAYLISTS) vs[0].sel = pi + 1;
}

/* ---------- download tab (yt-dlp) ---------- */
enum { DS_HOME, DS_KEYS, DS_SEARCH, DS_QUEUE };            /* DS_KEYS = type a URL; DS_SEARCH = keyboard + results */
static int ds = DS_HOME, ds_sel, ds_top, dfocus, dsel, drow, dprev_state;
static Kbd dlkb, urlkb;
static char dl_flash[120]; static Uint32 dl_flash_t;
static DlResult dres[DL_MAXRES]; static int dres_n, dres_state;
static DlJob djob[DL_MAXJOB]; static int djob_n;
#define DS_NITEMS 5

static void dl_flash_msg(const char *m) { snprintf(dl_flash, sizeof dl_flash, "%s", m); dl_flash_t = SDL_GetTicks(); }

static void draw_dl(void) {
    int bgr, bgg, bgb; theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    anim = 0; glow_target(pick_color(0x00DCFF)); glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    dres_n = dl_get_results(dres, DL_MAXRES, &dres_state);
    djob_n = dl_get_jobs(djob, DL_MAXJOB);
    if (dl_flash[0] && SDL_GetTicks() - dl_flash_t > 3500) dl_flash[0] = 0;
    int gr = (int)gcol[0], gg = (int)gcol[1], gb = (int)gcol[2];
    int top = S(60), rowh = S(78), x = S(28), w = W - S(56), vis = (H - top - S(40) - S(10)) / rowh;
    const char *title = "", *hint = ""; char rt[64] = "";
    if (ds == DS_HOME) {
        const char *ds_items[DS_NITEMS] = {
            TR("搜索 YouTube Music", "Search YouTube Music"),
            TR("输入链接或视频 ID", "Enter URL or video ID"),
            TR("导入 Music/Downloads/links.txt", "Import links.txt from Music/Downloads"),
            TR("下载队列", "Download queue"),
            TR("更新下载器 (yt-dlp)", "Update downloader (yt-dlp)")
        };
        int act = 0; for (int i = 0; i < djob_n; i++) if (djob[i].state < 2) act++;
        for (int i = 0; i < DS_NITEMS; i++) {
            int y = top + S(8) + i * rowh; char lb[128];
            if (i == 3) snprintf(lb, sizeof lb, TR("下载队列  (进行中 %d / 共 %d)", "Download queue  (%d active, %d total)"), act, djob_n);
            else snprintf(lb, sizeof lb, "%s", ds_items[i]);
            draw_text(F_L, lb, x + S(20), y + S(16), w - S(40), 0, i == ds_sel ? WHITE : GRAY);
            if (i == ds_sel) glow_rect(x - S(8), y, w + S(16), rowh - S(10));
        }
        char us[200]; int ust = 0; dl_update_status(us, sizeof us, &ust);
        int yb = top + S(8) + DS_NITEMS * rowh + S(6);
        draw_text(F_S, TR("下载为带标签与封面的 320 kbps MP3 \xE2\x86\x92 Music/Downloads（需开启 Wi-Fi）",
                          "MP3 320 kbps with tags and cover art \xE2\x86\x92 Music/Downloads.  Wi-Fi must be on."),
                  x + S(20), yb, w - S(40), 0, DIM);
        if (ust) draw_text(F_S, us, x + S(20), yb + S(30), w - S(40), 0, GRAY);
        if (!dl_available()) draw_text(F_S, TR("缺少下载组件: bin/yt-dlp、bin/ffmpeg、bin/qjs",
                                               "Downloader files missing: bin/yt-dlp, bin/ffmpeg, bin/qjs (rebuild the package)"),
                                       x + S(20), yb + S(60), w - S(40), 0, (SDL_Color){ 255, 110, 110, 255 });
        hint = TR("A 选择   L1/R1 切页   MENU 菜单", "A Select   L1/R1 Tabs   MENU Options");
    } else if (ds == DS_KEYS) {
        title = TR("输入链接或视频 ID", "Enter URL or video ID");
        int kw = S(86), kh = S(74), x0 = (W - 10 * kw) / 2;
        kbd_box(&urlkb, x0, top + S(24), 10 * kw, S(60), 1, "https://music.youtube.com/watch?v=...");
        kbd_draw(&urlkb, x0, top + S(110), kw, kh, 1, TR("确定", "OK"), TR("返回", "Back"));
        hint = TR("A 输入   B 退格   X 空格   Y 切换键盘   L1/R1 光标   L2 退出   START 确定",
                  "A Type   B Delete   X Space   Y Layer   L1/R1 Cursor   L2 Exit   START OK");
    } else if (ds == DS_SEARCH) {
        title = TR("搜索 YouTube Music", "Search YouTube Music");
        if (dres_n) snprintf(rt, sizeof rt, TR("%d 条结果", "%d results"), dres_n);
        if (dprev_state == 1 && dres_state == 2 && dres_n) { dfocus = 1; dsel = 0; drow = 0; }   /* results just arrived */
        dprev_state = dres_state;
        int lw = W / 2, bot = H - S(40);
        kbd_box(&dlkb, S(16), top + S(14), lw - S(32), S(56), dfocus == 0, TR("歌曲名或艺人", "Song or artist"));
        int kw = (lw - S(32)) / 10, kh = S(78);
        kbd_draw(&dlkb, S(16), top + S(86), kw, kh, dfocus == 0, TR("搜索", "Search"), TR("返回", "Back"));
        fill(lw, top + S(10), 1, bot - top - S(20), gr, gg, gb, 70);
        int gx0 = lw + S(10), gw = W - gx0 - S(16), gtop = top + S(10), rh = S(72), vr = (bot - gtop) / rh;
        int cx0 = gx0 + gw / 2;
        if (dres_state == 1) draw_text(F_M, TR("搜索中...", "Searching..."), cx0, H / 2 - S(20), 0, 1, WHITE);
        else if (dres_state == 3 && !dres_n) {
            draw_text(F_M, TR("无搜索结果", "No results"), cx0, H / 2 - S(40), 0, 1, WHITE);
            draw_text(F_S, TR("请检查 Wi-Fi 或尝试「更新下载器」", "Check Wi-Fi, or run \"Update downloader\""), cx0, H / 2, gw - S(20), 1, GRAY);
        }
        else if (!dres_n) draw_text(F_S, TR("输入歌名或艺人，按 START 开始搜索", "Type a song or artist, then press START"), cx0, H / 2 - S(10), gw - S(20), 1, DIM);
        else {
            if (dsel >= dres_n) dsel = dres_n - 1;
            if (dsel < drow) drow = dsel;
            if (dsel >= drow + vr) drow = dsel - vr + 1;
            for (int i = drow; i < dres_n && i < drow + vr; i++) {
                int y = gtop + (i - drow) * rh, sel = (i == dsel && dfocus == 1);
                const char *chn = dres[i].channel[0] ? dres[i].channel : dres[i].artist;
                char dur[16] = ""; if (dres[i].dur > 0) snprintf(dur, sizeof dur, "%d:%02d", dres[i].dur / 60, dres[i].dur % 60);
                if (dur[0]) draw_text(F_S, dur, gx0 + gw - S(14), y + S(12), 0, 2, sel ? GRAY : DIM);
                if (sel) draw_text_marquee(F_M, dres[i].title, gx0 + S(14), y + S(6), gw - S(34) - (dur[0] ? S(70) : 0), WHITE);
                else draw_text(F_M, dres[i].title, gx0 + S(14), y + S(6), gw - S(34) - (dur[0] ? S(70) : 0), 0, GRAY);
                draw_text(F_S, chn, gx0 + S(14), y + S(38), gw - S(34), 0, sel ? GRAY : DIM);
                if (sel) glow_rect(gx0, y, gw - S(6), rh - S(6));
            }
            draw_scrollbar(W - S(10), gtop + S(6), bot - gtop - S(12), (float)drow, vr, dres_n);
        }
        hint = dfocus == 0
            ? TR("A 输入   B 退格   X 空格   Y 切换键盘   L1/R1 光标   L2 退出   START 搜索",
                 "A Type   B Delete   X Space   Y Layer   L1/R1 Cursor   L2 Exit   START Search")
            : TR("A 下载   X 全部下载   Y 查看队列   B / 左 回到键盘",
                 "A Download   X Download all   Y Queue   B / Left Keyboard");
    } else {
        title = TR("下载队列", "Download queue"); snprintf(rt, sizeof rt, TR("共 %d 项", "%d total"), djob_n);
        if (djob_n == 0) draw_text(F_M, TR("暂无下载任务", "Nothing queued yet"), W / 2, H / 2 - S(20), 0, 1, GRAY);
        else {
            if (ds_sel < ds_top) ds_top = ds_sel;
            if (ds_sel >= ds_top + vis) ds_top = ds_sel - vis + 1;
            for (int i = ds_top; i < djob_n && i < ds_top + vis; i++) {
                int y = top + S(8) + (i - ds_top) * rowh; char sb[220];
                const char *sname[4] = { TR("排队中", "Queued"), "", TR("已完成", "Done"), TR("失败", "Failed") };
                if (djob[i].state == 1) snprintf(sb, sizeof sb, "%d%%  %s", djob[i].pct, djob[i].msg);
                else if (djob[i].state == 0) snprintf(sb, sizeof sb, "%s", sname[0]);
                else snprintf(sb, sizeof sb, "%s: %s", sname[djob[i].state], djob[i].msg);
                if (i == ds_sel) draw_text_marquee(F_L, djob[i].label, x + S(20), y + S(2), w - S(40), WHITE);
                else draw_text(F_L, djob[i].label, x + S(20), y + S(2), w - S(40), 0, GRAY);
                draw_text(F_S, sb, x + S(20), y + S(40), w - S(40), 0, djob[i].state == 3 ? (SDL_Color){ 255, 110, 110, 255 } : djob[i].state == 2 ? ACCENT : DIM);
                if (djob[i].state == 1) { fill(x + S(20), y + S(66), w - S(40), S(3), 255, 255, 255, 50); fill(x + S(20), y + S(66), (w - S(40)) * djob[i].pct / 100, S(3), gr, gg, gb, 255); }
                if (i == ds_sel) glow_rect(x - S(8), y - S(2), w + S(16), rowh - S(8));
            }
            draw_scrollbar(W - S(10), top + S(10), H - top - S(40) - S(20), (float)ds_top, vis, djob_n);
        }
        hint = TR("B 返回", "B Back");
    }
    if (dl_flash[0]) draw_text(F_M, dl_flash, W / 2, H - S(84), W - S(80), 1, ACCENT);
    draw_footer(hint);
    if (ds == DS_HOME) draw_header(&vs[0], 0); else draw_title_header(title, rt);
}

/* ---------- search screen (menu > Search songs) ---------- */
static Kbd skb;
static int sfocus, sres[400], snres, ssel, srow;

static void search_update(void) {
    snres = 0; ssel = 0; srow = 0;
    char buf[200]; snprintf(buf, sizeof buf, "%s", skb.text);
    char *tok[8]; int nt = 0;
    for (char *p = strtok(buf, " "); p && nt < 8; p = strtok(NULL, " ")) tok[nt++] = p;
    if (!nt) return;
    for (int q = 0; q < g_nsongs && snres < 400; q++) {
        int i = g_sorted[q]; const Song *s = &g_songs[i]; int ok = 1;
        for (int t = 0; t < nt && ok; t++)
            ok = strcasestr(s->title, tok[t]) || strcasestr(s->artist, tok[t]) || strcasestr(s->album, tok[t]) || strcasestr(s->albumartist, tok[t]);
        if (ok) sres[snres++] = i;
    }
}

static void draw_search(void) {
    int bgr, bgg, bgb; theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    anim = 0; glow_target(pick_color((sfocus == 1 && snres) ? th_color(sres[ssel]) : 0x00DCFF)); glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    int top = S(60), bot = H - S(40), lw = W / 2;
    kbd_box(&skb, S(16), top + S(14), lw - S(32), S(56), sfocus == 0, TR("搜索本地歌曲", "Search your songs"));
    int kw = (lw - S(32)) / 10, kh = S(78);
    kbd_draw(&skb, S(16), top + S(86), kw, kh, sfocus == 0, TR("清空", "Clear"), TR("关闭", "Close"));
    fill(lw, top + S(10), 1, bot - top - S(20), (int)gcol[0], (int)gcol[1], (int)gcol[2], 70);

    /* right half: results, 2 columns x 3 rows (3 rows fit the height; 4 would shrink the art too far) */
    int gx0 = lw + S(10), cw = (W - gx0 - S(10)) / 2, gtop = top + S(10), ch = (bot - gtop - S(6)) / 3;
    int T = ch - S(58) - S(10); if (T > cw - S(28)) T = cw - S(28);
    int Ts = T * 112 / 100;
    if (!skb.text[0]) draw_text(F_M, TR("输入关键词搜索曲库", "Type to search your library"), gx0 + (W - gx0) / 2, H / 2 - S(20), W - gx0 - S(30), 1, DIM);
    else if (snres == 0) draw_text(F_M, TR("无匹配歌曲", "No matches"), gx0 + (W - gx0) / 2, H / 2 - S(20), W - gx0 - S(30), 1, DIM);
    else {
        int sr = ssel / 2;
        if (sr < srow) srow = sr;
        if (sr >= srow + 3) srow = sr - 2;
        int sx = 0, sy = 0, ss = -1;
        for (int r = srow; r < srow + 3; r++) for (int c = 0; c < 2; c++) {
            int i = r * 2 + c;
            if (i >= snres) break;
            int song = sres[i], x = gx0 + c * cw + (cw - T) / 2, y = gtop + (r - srow) * ch + S(14);
            request_thumb(song, g_T);
            if (i == ssel && sfocus == 1) { sx = x; sy = y; ss = song; continue; }
            if (th_state[song] == 2) { th_used[song] = frame_no; SDL_Rect d = { x, y, T, T }; SDL_RenderCopy(ren, th_tex[song], NULL, &d); }
            else draw_placeholder(x, y, T, 0);
            draw_text(F_S, g_songs[song].title, x, y + T + S(6), T, 0, GRAY);
            draw_text(F_S, g_songs[song].artist, x, y + T + S(32), T, 0, DIM);
        }
        if (ss >= 0) {
            int cx = sx + T / 2, cy = sy + T / 2 - S(8);
            draw_big_glow(cx, cy, Ts, 1.f);
            SDL_Rect d = { cx - Ts / 2, cy - Ts / 2, Ts, Ts };
            if (th_state[ss] == 2) { th_used[ss] = frame_no; SDL_RenderCopy(ren, th_tex[ss], NULL, &d); }
            else draw_placeholder(d.x, d.y, Ts, 0);
            draw_text_marquee(F_S, g_songs[ss].title, sx, sy + T + S(6), T, WHITE);
            draw_text(F_S, g_songs[ss].artist, sx, sy + T + S(32), T, 0, GRAY);
        }
        draw_scrollbar(W - S(8), gtop + S(8), bot - gtop - S(16), (float)srow, 3, (snres + 1) / 2);
    }
    char rt[48] = "";
    if (skb.text[0]) {
        if (g_ui_lang == LANG_ZH) snprintf(rt, sizeof rt, "%d%s 条结果", snres, snres >= 400 ? "+" : "");
        else snprintf(rt, sizeof rt, "%d%s result%s", snres, snres >= 400 ? "+" : "", snres == 1 ? "" : "s");
    }
    draw_footer(sfocus == 0
        ? TR("A 输入   B 退格   X 空格   Y 切换键盘   L1/R1 光标   L2 退出   START 查看结果",
             "A Type   B Delete   X Space   Y Layer   L1/R1 Cursor   L2 Exit   START Results")
        : TR("A 播放   B / 左 回到键盘   MENU 菜单",
             "A Play   B / Left  Keyboard   MENU Options"));
    draw_title_header(TR("搜索本地歌曲", "Search songs"), rt);
}

static const SDL_Color COL_BLUE   = { 100, 175, 255, 255 };
static const SDL_Color COL_ERR    = { 255, 100, 100, 255 };

static void draw_card_frame(int x, int y, int w, int h, int rad, int sel,
                            int br, int bg_, int bb, int ar, int ag, int ab) {
    fill_round(x, y, w, h, rad, br, bg_, bb, 255);
    if (sel) {
        fill_round(x + S(3), y + S(6), S(5), h - S(12), S(2), ar, ag, ab, 255);
        draw_round_outline(x, y, w, h, rad, S(2), ar, ag, ab, 235);
    }
}

static void apply_usb_audio_route(int force_pause) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    EngineAudioConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    if (g_usb_cfg.enabled && ust.daemon_alive && ust.connected && ust.card_index >= 1) {
        cfg.use_usb = 1;
        cfg.card_index = ust.card_index;
        cfg.hi_res_32bit = g_usb_cfg.hi_res_32bit;
        cfg.native_rate = g_usb_cfg.native_rate;
        int nr = ust.num_supported_rates;
        if (nr > ENGINE_MAX_USB_RATES) nr = ENGINE_MAX_USB_RATES;
        cfg.num_supported_rates = nr;
        for (int i = 0; i < nr; i++) cfg.supported_rates[i] = ust.supported_rates[i];
    }
    engine_reconfigure_audio(&cfg, force_pause);
}

static void set_dim_mode_with_eq(int on) {
    int was_dim = platform_is_dim_mode();
    platform_set_dim_mode(on);
    if (on && !was_dim) {
        if (g_usb_cfg.dim_eq_preset != USB_DIM_EQ_NONE && usbaudio_link_is_eq_ready(&g_usb_cfg)) {
            const char *target_id = usbaudio_link_dim_eq_preset_id(g_usb_cfg.dim_eq_preset);
            if (target_id) {
                UsbLinkState ust;
                usbaudio_link_get_state(&ust);
                snprintf(g_dim_eq_saved_id, sizeof(g_dim_eq_saved_id), "%s", ust.active_preset_id);
                if (usbaudio_link_select_preset_by_id(target_id) != 0) {
                    g_dim_eq_saved_id[0] = '\0';
                }
            }
        }
    } else if (!on && was_dim) {
        if (usbaudio_link_daemon_alive() && g_dim_eq_saved_id[0]) {
            usbaudio_link_select_preset_by_id(g_dim_eq_saved_id);
        }
        g_dim_eq_saved_id[0] = '\0';
    }
}

static void draw_usb_audio(void) {
    int bgr, bgg, bgb, cr, cg, cb, sr_, sg_, sb_;
    theme_rgb(0, 12, 14, 20, &bgr, &bgg, &bgb);
    theme_rgb(1, 24, 28, 38, &cr, &cg, &cb);
    sr_ = cr + 26 > 255 ? 255 : cr + 26;
    sg_ = cg + 28 > 255 ? 255 : cg + 28;
    sb_ = cb + 36 > 255 ? 255 : cb + 36;
    int ar = (int)gcol[0], ag = (int)gcol[1], ab = (int)gcol[2];
    if (ar + ag + ab < 80) { ar = ACCENT.r; ag = ACCENT.g; ab = ACCENT.b; }

    anim = 0; glow_target(pick_color(0x00DCFF)); glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);

    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);

    /* Top overview card (y = 72..188) */
    fill_round(S(28), S(72), W - S(56), S(116), S(14), cr, cg, cb, 255);
    draw_round_outline(S(28), S(72), W - S(56), S(116), S(14), S(2),
                       (ust.daemon_alive && ust.connected) ? ar : 100,
                       (ust.daemon_alive && ust.connected) ? ag : 100,
                       (ust.daemon_alive && ust.connected) ? ab : 115, 220);

    char line1[200], line2[200], line3[200];
    if (ainfo.playing_valid) {
        char sr_s[24], bits_s[24] = "", ch_s[16] = "", br_s[32] = "";
        fmt_rate_khz(ainfo.src_sample_rate, sr_s, sizeof(sr_s));
        if (ainfo.src_bit_depth > 0) snprintf(bits_s, sizeof(bits_s), " \xC2\xB7 %d-bit", ainfo.src_bit_depth);
        if (ainfo.src_channels > 0)  snprintf(ch_s, sizeof(ch_s), " \xC2\xB7 %dch", ainfo.src_channels);
        if (ainfo.src_bitrate_kbps > 0) snprintf(br_s, sizeof(br_s), " \xC2\xB7 %d kbps", ainfo.src_bitrate_kbps);
        const char *codec = ainfo.src_codec[0] ? ainfo.src_codec : "AUDIO";
        snprintf(line1, sizeof(line1), TR("当前播放文件: %s \xC2\xB7 %s%s%s%s", "Source: %s \xC2\xB7 %s%s%s%s"),
                 codec, sr_s, bits_s, ch_s, br_s);
    } else {
        snprintf(line1, sizeof(line1), "%s", TR("当前播放文件: 未在播放", "Source: Idle"));
    }

    const char *fmt_s = ainfo.is_float ? "32-bit Float" : (ainfo.bit_depth == 32 ? "32-bit PCM" : "16-bit PCM");
    const char *eq_s = (ust.daemon_alive && ust.eq_enabled) ? ust.active_preset_name : TR("已旁路", "Bypass");
    char out_sr_s[24];
    fmt_rate_khz(ainfo.sample_rate, out_sr_s, sizeof(out_sr_s));
    if (ainfo.using_usb) {
        snprintf(line2, sizeof(line2), TR("输出链路: %s \xC2\xB7 %s %s \xC2\xB7 EQ: %s",
                                          "Output: %s \xC2\xB7 %s %s \xC2\xB7 EQ: %s"),
                 fmt_s, out_sr_s, g_usb_cfg.native_rate ? TR("原生直通", "Native") : TR("固定", "Fixed"), eq_s);
    } else {
        snprintf(line2, sizeof(line2), TR("输出链路: %s \xC2\xB7 %s \xC2\xB7 内置扬声器",
                                          "Output: %s \xC2\xB7 %s \xC2\xB7 Built-in Speaker"), fmt_s, out_sr_s);
    }

    if (ust.daemon_alive && ust.connected && ust.card_index >= 1) {
        if (ust.sw_vol_fallback) {
            snprintf(line3, sizeof(line3), TR("守护 PID %d \xC2\xB7 %s \xC2\xB7 card %d %.40s \xC2\xB7 软件音量",
                                              "Daemon PID %d \xC2\xB7 %s \xC2\xB7 card %d %.40s \xC2\xB7 SW Vol"),
                     ust.daemon_pid, (ust.eq_plugin_installed && ust.asound_hooked) ? TR("EQ已挂载", "EQ Ready") : TR("EQ未挂载", "No EQ"),
                     ust.card_index, ust.card_name[0] ? ust.card_name : "USB Audio");
        } else {
            snprintf(line3, sizeof(line3), TR("守护 PID %d \xC2\xB7 %s \xC2\xB7 card %d %.40s \xC2\xB7 %.1f dB",
                                              "Daemon PID %d \xC2\xB7 %s \xC2\xB7 card %d %.40s \xC2\xB7 %.1f dB"),
                     ust.daemon_pid, (ust.eq_plugin_installed && ust.asound_hooked) ? TR("EQ已挂载", "EQ Ready") : TR("EQ未挂载", "No EQ"),
                     ust.card_index, ust.card_name[0] ? ust.card_name : "USB Audio", ust.db_cur);
        }
    } else if (ust.daemon_alive) {
        snprintf(line3, sizeof(line3), TR("守护 PID %d \xC2\xB7 %s \xC2\xB7 等待插入 Type-C 音频设备",
                                          "Daemon PID %d \xC2\xB7 %s \xC2\xB7 Waiting for USB DAC"),
                 ust.daemon_pid, (ust.eq_plugin_installed && ust.asound_hooked) ? TR("EQ已挂载", "EQ Ready") : TR("EQ未挂载", "No EQ"));
    } else {
        snprintf(line3, sizeof(line3), "%s", TR("守护进程未运行 (按 A 立即启动 UsbAudio 后台服务)",
                                                "Daemon not running (Press A to launch UsbAudio)"));
    }

    draw_text(F_M, line1, S(48), S(80),  W - S(96), 0, ainfo.playing_valid ? ACCENT : GRAY);
    draw_text(F_S, line2, S(48), S(118), W - S(96), 0, ainfo.using_usb ? COL_BLUE : WHITE);
    draw_text(F_S, line3, S(48), S(150), W - S(96), 0, ust.daemon_alive ? GRAY : COL_ERR);

    const char *names[USB_OPT_COUNT] = {
        TR("USB DAC 硬件详情", "USB DAC Hardware Details"),
        TR("启用 USB 音频联动", "Enable USB Audio Link"),
        TR("高位深音频管线", "Hi-Res Audio Pipeline"),
        TR("USB 采样率策略", "USB Sample Rate Policy"),
        TR("热插拔自动响应", "Hotplug Auto Action"),
        TR("当前 USB EQ 开关", "Global USB EQ"),
        TR("当前 EQ 预设", "Active EQ Preset"),
        TR("暗夜模式自动切 EQ", "Dim Mode Auto EQ"),
        TR("USB EQ 开启时旁路内置 EQ", "Auto-Bypass Built-in EQ")
    };
    char vals[USB_OPT_COUNT][96];
    if (ust.daemon_alive && ust.connected && ust.card_index >= 1) {
        snprintf(vals[0], sizeof(vals[0]), TR("%.26s \xC2\xB7 查看位深与采样率 \xE2\x80\xBA", "%.26s \xC2\xB7 View Formats \xE2\x80\xBA"),
                 ust.card_name[0] ? ust.card_name : "USB DAC");
    } else {
        snprintf(vals[0], sizeof(vals[0]), "%s", TR("未接入外部 USB DAC", "No USB DAC Connected"));
    }
    snprintf(vals[1], sizeof(vals[1]), "%s", g_usb_cfg.enabled ? TR("开", "On") : TR("关", "Off"));
    snprintf(vals[2], sizeof(vals[2]), "%s", g_usb_cfg.hi_res_32bit ? TR("32-bit 浮点直通", "32-bit Float") : TR("标准 16-bit", "Standard 16-bit"));
    snprintf(vals[3], sizeof(vals[3]), "%s", g_usb_cfg.native_rate ? TR("原生自适应直通", "Native Adaptive") : TR("固定 44.1 kHz", "Fixed 44.1 kHz"));
    snprintf(vals[4], sizeof(vals[4]), "%s", usbaudio_link_hotplug_mode_label(g_usb_cfg.hotplug_mode));
    snprintf(vals[5], sizeof(vals[5]), "%s", ust.eq_enabled ? TR("开启", "On") : TR("直通关闭 (Bypass)", "Bypass"));
    snprintf(vals[6], sizeof(vals[6]), "%s", ust.active_preset_name[0] ? ust.active_preset_name : TR("平直原声 (Flat)", "Flat"));
    snprintf(vals[7], sizeof(vals[7]), "%s", usbaudio_link_dim_eq_label(g_usb_cfg.dim_eq_preset));
    snprintf(vals[8], sizeof(vals[8]), "%s", g_usb_cfg.auto_bypass_builtin_eq ? TR("自动旁路 (防叠加)", "Auto Bypass") : TR("允许双 EQ 叠加", "Allow Dual EQ"));

    int accent_flags[USB_OPT_COUNT] = {
        (ust.daemon_alive && ust.connected), g_usb_cfg.enabled, g_usb_cfg.hi_res_32bit,
        g_usb_cfg.native_rate, g_usb_cfg.hotplug_mode != USB_HOTPLUG_MODE_OFF,
        ust.eq_enabled, ust.active_preset_idx > 0, g_usb_cfg.dim_eq_preset != USB_DIM_EQ_NONE,
        g_usb_cfg.auto_bypass_builtin_eq
    };
    int fh_m = fonts[F_M] ? TTF_FontHeight(fonts[F_M]) : S(30);
    for (int i = 0; i < USB_OPT_COUNT; i++) {
        int ry = S(196) + i * S(58);
        int sel = (i == g_usb_sel);
        draw_card_frame(S(28), ry, W - S(56), S(50), S(10), sel,
                        sel ? sr_ : cr, sel ? sg_ : cg, sel ? sb_ : cb, ar, ag, ab);
        draw_text(F_M, names[i], S(52), ry + (S(50) - fh_m) / 2, S(380), 0, sel ? WHITE : GRAY);
        draw_text(F_M, vals[i], W - S(52), ry + (S(50) - fh_m) / 2, S(500), 2,
                  sel ? WHITE : (accent_flags[i] ? ACCENT : DIM));
    }

    draw_footer(TR("上下 选择   左右 / A 切换或查看详情   B 返回", "Up/Down Select   Left/Right/A Toggle   B Back"));
    draw_title_header(TR("USB 音频联动设置", "USB Audio Link"), "");
}

static void draw_usb_dac_detail(void) {
    int bgr, bgg, bgb, cr, cg, cb;
    theme_rgb(0, 12, 14, 20, &bgr, &bgg, &bgb);
    theme_rgb(1, 24, 28, 38, &cr, &cg, &cb);
    anim = 0; glow_target(pick_color(0x00DCFF)); glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);

    if (!g_dac_detail.valid) {
        fill_round(S(28), S(120), W - S(56), S(120), S(14), cr, cg, cb, 255);
        draw_text(F_L, TR("未检测到外部 USB DAC 设备", "No External USB DAC Detected"), W / 2, S(162), W - S(96), 1, GRAY);
        draw_footer(TR("B 返回", "B Back"));
        draw_title_header(TR("USB DAC 硬件详情", "USB DAC Details"), "");
        return;
    }

    fill_round(S(28), S(72), W - S(56), S(142), S(14), cr, cg, cb, 255);
    char h1[160], h1r[64], h2[180], h3[180];
    snprintf(h1, sizeof(h1), TR("设备: %s", "Device: %s"), g_dac_detail.card_name[0] ? g_dac_detail.card_name : "USB Audio DAC");
    if (g_dac_detail.usbid[0]) snprintf(h1r, sizeof(h1r), "card %d \xC2\xB7 USB %s", g_dac_detail.card_index, g_dac_detail.usbid);
    else snprintf(h1r, sizeof(h1r), "card %d", g_dac_detail.card_index);
    if (g_dac_detail.sw_vol_fallback) {
        snprintf(h2, sizeof(h2), TR("音量控制: 软件音量降级 (无硬件混音器) \xC2\xB7 当前 %.1f dB",
                                    "Volume: Software Fallback \xC2\xB7 %.1f dB"), g_dac_detail.db_cur);
    } else {
        snprintf(h2, sizeof(h2), TR("硬件混音器: %s \xC2\xB7 当前 %.1f dB (%.1f ~ %.1f dB)",
                                    "HW Mixer: %s \xC2\xB7 %.1f dB (%.1f ~ %.1f dB)"),
                 g_dac_detail.mixer_name[0] ? g_dac_detail.mixer_name : "PCM",
                 g_dac_detail.db_cur, g_dac_detail.db_min, g_dac_detail.db_max);
    }
    if (g_dac_detail.hw_active) {
        char hw_sr[24];
        fmt_rate_khz(g_dac_detail.hw_rate, hw_sr, sizeof(hw_sr));
        snprintf(h3, sizeof(h3), TR("当前实时硬件链路 (hw_params): %s \xC2\xB7 %s \xC2\xB7 %d 声道",
                                    "Live hw_params: %s \xC2\xB7 %s \xC2\xB7 %dch"),
                 g_dac_detail.hw_format[0] ? g_dac_detail.hw_format : "--", hw_sr, g_dac_detail.hw_channels);
    } else {
        snprintf(h3, sizeof(h3), "%s", TR("当前实时硬件链路 (hw_params): 空闲 (未在播放)", "Live hw_params: Idle"));
    }

    draw_text(F_M, h1,  S(48), S(82),  S(660), 0, WHITE);
    draw_text(F_S, h1r, W - S(48), S(86), S(240), 2, ACCENT);
    draw_text(F_S, h2,  S(48), S(120), W - S(96), 0, GRAY);
    draw_text(F_S, h3,  S(48), S(150), W - S(96), 0, g_dac_detail.hw_active ? COL_BLUE : DIM);

    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    char all_sr[220];
    snprintf(all_sr, sizeof(all_sr), "%s", TR("支持采样率汇总: ", "Supported Rates: "));
    if (ust.num_supported_rates > 0) {
        for (int i = 0; i < ust.num_supported_rates; i++) {
            char tk[24]; fmt_rate_khz(ust.supported_rates[i], tk, sizeof(tk));
            if (i > 0) strncat(all_sr, " / ", sizeof(all_sr) - strlen(all_sr) - 1);
            strncat(all_sr, tk, sizeof(all_sr) - strlen(all_sr) - 1);
        }
    } else {
        strncat(all_sr, TR("未上报", "N/A"), sizeof(all_sr) - strlen(all_sr) - 1);
    }
    draw_text(F_S, all_sr, S(48), S(180), W - S(96), 0, ACCENT);

    char sec[96];
    snprintf(sec, sizeof(sec), TR("支持的全部播放格式与采样率 (共 %d 组 Altset)", "Supported Playback Formats (%d Altsets)"),
             g_dac_detail.num_altsets);
    draw_text(F_S, sec, S(32), S(224), W - S(64), 0, GRAY);

    const int vis = 4;
    if (g_dac_detail.num_altsets == 0) {
        fill_round(S(28), S(258), W - S(56), S(80), S(12), cr, cg, cb, 255);
        draw_text(F_M, TR("未能从 /proc/asound/cardN/stream0 解析到 Altset 信息", "No Altset info in stream0"),
                  W / 2, S(284), W - S(96), 1, DIM);
    } else {
        for (int r = 0; r < vis; r++) {
            int idx = g_dac_detail_scroll + r;
            if (idx >= g_dac_detail.num_altsets) break;
            const UsbDacAltset *a = &g_dac_detail.altsets[idx];
            int cy = S(258) + r * S(112);
            fill_round(S(28), cy, W - S(56), S(102), S(12), cr, cg, cb, 255);
            char title[128], br_range[96] = "";
            int ch = (a->channels > 0) ? a->channels : 2;
            if (a->bit_depth > 0) {
                snprintf(title, sizeof(title), "Altset #%d  \xC2\xB7  %s (%d-bit)  \xC2\xB7  %dch",
                         a->altset_id, a->format[0] ? a->format : "PCM", a->bit_depth, ch);
            } else {
                snprintf(title, sizeof(title), "Altset #%d  \xC2\xB7  %s  \xC2\xB7  %dch",
                         a->altset_id, a->format[0] ? a->format : "PCM", ch);
            }
            if (a->bit_depth > 0 && a->num_rates > 0) {
                long lo_kbps = (long)a->rates[0] * a->bit_depth * ch / 1000;
                long hi_kbps = (long)a->rates[a->num_rates - 1] * a->bit_depth * ch / 1000;
                if (lo_kbps == hi_kbps) snprintf(br_range, sizeof(br_range), "PCM %ld kbps", hi_kbps);
                else snprintf(br_range, sizeof(br_range), "PCM %ld ~ %ld kbps", lo_kbps, hi_kbps);
            }
            char rates_line[220];
            snprintf(rates_line, sizeof(rates_line), "%s", TR("采样率: ", "Rates: "));
            for (int i = 0; i < a->num_rates; i++) {
                char tk[24]; fmt_rate_khz(a->rates[i], tk, sizeof(tk));
                if (i > 0) strncat(rates_line, ", ", sizeof(rates_line) - strlen(rates_line) - 1);
                strncat(rates_line, tk, sizeof(rates_line) - strlen(rates_line) - 1);
            }
            draw_text(F_M, title, S(46), cy + S(12), S(560), 0, WHITE);
            draw_text(F_S, br_range, W - S(46), cy + S(16), S(320), 2, ACCENT);
            draw_text(F_S, rates_line, S(46), cy + S(56), W - S(96), 0, COL_BLUE);
        }
        draw_scrollbar(W - S(12), S(258), vis * S(112) - S(10), (float)g_dac_detail_scroll, vis, g_dac_detail.num_altsets);
    }
    draw_footer(TR("上下 滚动   A 刷新硬件状态   B 返回", "Up/Down Scroll   A Refresh   B Back"));
    draw_title_header(TR("USB DAC 硬件详情", "USB DAC Details"), "");
}

static void draw_poweroff_modal(void) {
    fill(0, 0, W, H, 0, 0, 0, 185);
    int mw = S(640), mh = S(280), mx = (W - mw) / 2, my = (H - mh) / 2;
    int mr, mg, mb, cr, cg, cb;
    theme_rgb(1, 20, 22, 30, &mr, &mg, &mb);
    cr = mr + 16 > 255 ? 255 : mr + 16;
    cg = mg + 16 > 255 ? 255 : mg + 16;
    cb = mb + 22 > 255 ? 255 : mb + 22;
    fill_round(mx, my, mw, mh, S(16), mr, mg, mb, 250);
    draw_round_outline(mx, my, mw, mh, S(16), S(2), COL_ERR.r, COL_ERR.g, COL_ERR.b, 255);

    draw_text_vcenter(F_L, TR("确认关机", "Confirm Power Off"), W / 2, my + S(12), S(54), mw - S(48), 1, WHITE);
    draw_text_wrap(F_S, TR("长按电源键触发关机。确认后将保存当前续播进度并安全关闭设备。",
                           "Long-press power button detected. Save playback progress and power off?"),
                   mx + S(36), my + S(74), mw - S(72), S(60), GRAY);

    const char *btns[2] = { TR("取消", "Cancel"), TR("保存进度并关机", "Save & Power Off") };
    for (int i = 0; i < 2; i++) {
        int iy = my + S(146) + i * S(58);
        int sel = (i == g_poweroff_sel);
        int danger = (i == 1);
        draw_card_frame(mx + S(32), iy, mw - S(64), S(48), S(10), sel,
                        sel ? (danger ? 110 : cr + 28) : cr,
                        sel ? (danger ? 34  : cg + 28) : cg,
                        sel ? (danger ? 38  : cb + 36) : cb,
                        danger ? COL_ERR.r : (int)gcol[0],
                        danger ? COL_ERR.g : (int)gcol[1],
                        danger ? COL_ERR.b : (int)gcol[2]);
        draw_text_vcenter(F_M, btns[i], W / 2, iy, S(48), mw - S(96), 1,
                          danger ? (sel ? WHITE : COL_ERR) : (sel ? WHITE : GRAY));
    }
}

static void sub_build_items(int which) {
    sub_n = 0;
    if (which == 1) {
        /* Audio, EQ & Track submenu */
        sub_ids[sub_n++] = M_EQ;
        sub_ids[sub_n++] = M_RG;
        if (usbaudio_link_app_installed()) sub_ids[sub_n++] = M_USB_AUDIO;
        sub_ids[sub_n++] = M_LRC_OFFSET;
        if (menu_target_song >= 0 && scr != SCR_NOW) {
            sub_ids[sub_n++] = M_FAV;
            sub_ids[sub_n++] = M_ADDPL;
        }
        if (menu_target_song >= 0) sub_ids[sub_n++] = M_TAGS;
    } else if (which == 2) {
        /* Hardware & Power submenu */
        sub_ids[sub_n++] = M_DIM;
        sub_ids[sub_n++] = M_LED;
        sub_ids[sub_n++] = M_KEEP_AWAKE;
        sub_ids[sub_n++] = M_ECO;
        sub_ids[sub_n++] = M_CPU;
#ifndef NO_USB
        sub_ids[sub_n++] = M_USB_MTP;
#endif
    }
    if (sub_sel >= sub_n) sub_sel = sub_n > 0 ? sub_n - 1 : 0;
    if (sub_sel < 0) sub_sel = 0;
}

static void menu_format_item(int id, char *label, size_t n, int *accent_out, int *danger_out, const UsbLinkState *ust) {
    int accent = 0, danger = 0;
    label[0] = '\0';
    switch (id) {
    case M_RESUME:      snprintf(label, n, "%s", TR("继续浏览", "Resume")); break;
    case M_RESUME_LAST: snprintf(label, n, "%s", TR("继续上次播放", "Resume Last Played")); accent = 1; break;
    case M_BG:          snprintf(label, n, "%s", TR("后台继续播放", "Play in Background")); accent = 1; break;
    case M_QUEUE:       snprintf(label, n, "%s", TR("当前播放队列  \xE2\x80\xBA", "Play Queue  \xE2\x80\xBA")); break;
    case M_SLEEP:
        snprintf(label, n, TR("睡眠定时: %s", "Sleep Timer: %s"), sleep_mode_label(g_sleep_mode));
        accent = (g_sleep_mode != SLEEP_OFF);
        break;
    case M_FAV:
        snprintf(label, n, "%s",
                 (menu_target_song >= 0 && fav_is_song(menu_target_song))
                     ? TR("取消收藏 \xE2\x99\xA5", "Unfavorite \xE2\x99\xA5")
                     : TR("收藏此曲 \xE2\x99\xA5", "Favorite Song \xE2\x99\xA5"));
        accent = (menu_target_song >= 0 && fav_is_song(menu_target_song));
        break;
    case M_LYRICS:
        snprintf(label, n, "%s",
                 g_lrc_view ? TR("歌词显示: 开", "Lyrics View: On") : TR("歌词显示: 关", "Lyrics View: Off"));
        accent = g_lrc_view;
        break;
    case M_LRC_OFFSET:
        snprintf(label, n, TR("歌词时间偏移: %+.1fs", "Lyrics Offset: %+.1fs"), g_lrc_offset);
        accent = (fabsf(g_lrc_offset) >= 0.05f);
        break;
    case M_RG: {
        ReplayGainMode rgm = engine_get_replaygain_mode();
        const char *rgl = (rgm == RG_TRACK) ? TR("单曲", "Track") : (rgm == RG_ALBUM ? TR("专辑", "Album") : TR("关闭", "Off"));
        snprintf(label, n, TR("响度均衡: %s", "ReplayGain: %s"), rgl);
        accent = (rgm != RG_OFF);
        break;
    }
    case M_SORT:
        snprintf(label, n, TR("曲库排序: %s", "Sort By: %s"), browse_sort_label(browse_get_sort()));
        accent = (browse_get_sort() != SORT_NAME);
        break;
    case M_EQ: {
        int eq_on = engine_has_active_eq() && !engine_get_eq_bypass();
        snprintf(label, n, "%s", eq_on
                 ? TR("内置 10 段均衡器 (已开启)  \xE2\x80\xBA", "Built-in EQ (Active)  \xE2\x80\xBA")
                 : TR("内置 10 段均衡器 (EQ)  \xE2\x80\xBA", "Built-in Equalizer (EQ)  \xE2\x80\xBA"));
        accent = eq_on;
        break;
    }
    case M_ADDPL:  snprintf(label, n, "%s", TR("添加到歌单  \xE2\x80\xBA", "Add to Playlist  \xE2\x80\xBA")); break;
    case M_TAGS:   snprintf(label, n, "%s", TR("编辑歌曲标签  \xE2\x80\xBA", "Edit Song Tags  \xE2\x80\xBA")); break;
    case M_SEARCH: snprintf(label, n, "%s", TR("搜索本地歌曲  \xE2\x80\xBA", "Search Songs  \xE2\x80\xBA")); break;
    case M_RESCAN: snprintf(label, n, "%s", TR("重新扫描曲库", "Rescan Library")); accent = usb_dirty; break;
    case M_THEME: {
        const char *tn = (theme_cur == 0) ? TR("默认", "Default") : themes[theme_cur].name;
        snprintf(label, n, TR("主题配色: %s  \xE2\x80\xBA", "Theme: %s  \xE2\x80\xBA"), tn);
        break;
    }
    case M_USB_MTP:
        snprintf(label, n, "%s",
                 usb_on ? TR("USB 传歌 (MTP): 开 (A关闭)", "USB MTP: ON (A Stop)")
                        : TR("USB 传歌模式 (MTP)", "USB Transfer (MTP)"));
        accent = usb_on;
        break;
    case M_LANG:
        snprintf(label, n, TR("界面语言: %s", "Language: %s"),
                 g_ui_lang == LANG_ZH ? "简体中文" : "English");
        break;
    case M_KEEP_AWAKE:
        snprintf(label, n, "%s",
                 g_keep_awake_cfg ? TR("防休眠接管: 开", "Keep-Awake: On")
                                  : TR("防休眠接管: 关", "Keep-Awake: Off"));
        accent = g_keep_awake_cfg;
        break;
    case M_ECO:
        snprintf(label, n, TR("息屏省电: %s", "Screen-Off Eco: %s"),
                 platform_eco_mode_label(platform_eco_get_mode()));
        accent = (platform_eco_get_mode() != ECO_MODE_OFF);
        break;
    case M_CPU:
        snprintf(label, n, TR("亮屏 CPU: %s", "CPU Mode: %s"),
                 platform_cpu_mode_label(platform_cpu_get_mode()));
        accent = (platform_cpu_get_mode() != CPU_MODE_DEFAULT);
        break;
    case M_LED:
        snprintf(label, n, TR("氛围灯光: %s", "LED Mode: %s"),
                 platform_led_mode_label(platform_led_get_mode()));
        accent = (platform_led_get_mode() != LED_MODE_OFF);
        break;
    case M_DIM:
        snprintf(label, n, "%s",
                 platform_is_dim_mode() ? TR("暗夜模式: 开", "Dim Mode: On")
                                        : TR("暗夜模式: 关", "Dim Mode: Off"));
        accent = platform_is_dim_mode();
        break;
    case M_USB_AUDIO:
        if (ust && ust->daemon_alive) {
            if (ust->connected && ust->card_name[0]) {
                snprintf(label, n, TR("USB 音频: %.18s  \xE2\x80\xBA", "USB Audio: %.18s  \xE2\x80\xBA"), ust->card_name);
            } else {
                snprintf(label, n, "%s", TR("USB 音频联动: 待接入  \xE2\x80\xBA", "USB Audio: Waiting  \xE2\x80\xBA"));
            }
        } else {
            snprintf(label, n, "%s", TR("USB 音频: 未启动 (A启动)", "USB Audio: Stopped (A Start)"));
        }
        accent = (ust && ust->daemon_alive && ust->connected && g_usb_cfg.enabled);
        break;
    case M_SUB_AUDIO: {
        int eq_on = (engine_has_active_eq() && !engine_get_eq_bypass()) ||
                    (ust && ust->daemon_alive && ust->connected && ust->eq_enabled) ||
                    (engine_get_replaygain_mode() != RG_OFF);
        snprintf(label, n, "%s", TR("音效与均衡器 (EQ)  \xE2\x80\xBA", "Audio & Equalizer  \xE2\x80\xBA"));
        accent = eq_on;
        break;
    }
    case M_SUB_HW: {
        int hw_on = platform_is_dim_mode() || usb_on || platform_eco_get_mode() != ECO_MODE_OFF;
        snprintf(label, n, "%s", TR("硬件与电源设置  \xE2\x80\xBA", "Hardware & Power  \xE2\x80\xBA"));
        accent = hw_on;
        break;
    }
    case M_CONTROLS:
        snprintf(label, n, "%s", TR("按键操作说明  \xE2\x80\xBA", "Controls Guide  \xE2\x80\xBA"));
        break;
    case M_QUIT:
        snprintf(label, n, "%s", TR("退出 Sonata", "Quit Sonata"));
        danger = 1;
        break;
    default: break;
    }
    if (accent_out) *accent_out = accent;
    if (danger_out) *danger_out = danger;
}

typedef struct {
    int is_hdr;
    const char *key_zh;
    const char *key_en;
    const char *desc_zh;
    const char *desc_en;
} CtrlGuideRow;

static const CtrlGuideRow *controls_guide_rows(int *out_n) {
    static CtrlGuideRow rows[20];
    int n = 0;
    rows[n++] = (CtrlGuideRow){ 1, "播放界面操作", "Now Playing Controls", "", "" };
    rows[n++] = (CtrlGuideRow){ 0, "A", "A", "播放 / 暂停", "Play / Pause" };
    rows[n++] = (CtrlGuideRow){ 0, "B", "B", "返回曲库浏览界面", "Back to Library" };
    rows[n++] = (CtrlGuideRow){ 0, "\xE2\x86\x91 (上)", "Up", "切换 歌词视图 / 封面信息视图", "Toggle Lyrics / Cover Info View" };
    rows[n++] = (CtrlGuideRow){ 0, "\xE2\x86\x93 (下)", "Down", "收藏/取消收藏 (非同步歌词时向下翻行)", "Favorite / Scroll Unsynced Lyrics" };
    rows[n++] = (CtrlGuideRow){ 0, "\xE2\x86\x90 / \xE2\x86\x92", "Left / Right", "快退 / 快进 10 秒 (连续按叠加预览)", "Seek -10s / +10s (Accumulative)" };
    rows[n++] = (CtrlGuideRow){ 0, "L1 / R1", "L1 / R1", "上一曲 / 下一曲", "Previous / Next Track" };
    rows[n++] = (CtrlGuideRow){ 0, "L2 / R2", "L2 / R2", "切换频谱动效 (关 / 柱状 / 波形 / 圆环)", "Cycle Visualizer (Off / Bars / Wave / Circle)" };
    rows[n++] = (CtrlGuideRow){ 0, "X / Y", "X / Y", "切换随机播放 / 循环模式 (关/列表/单曲)", "Toggle Shuffle / Cycle Repeat Mode" };
    rows[n++] = (CtrlGuideRow){ 0, "START", "START",
        start_dim ? "进入暗夜护眼模式 (双击 A 暂停 / B 退出)" : "跳转到当前歌曲所属专辑",
        start_dim ? "Enter Dim Mode (2xA Pause / B Exit)" : "Jump to Current Song's Album" };
    rows[n++] = (CtrlGuideRow){ 0, "SELECT", "SELECT", "短按立即息屏 / 长按进入暗夜模式", "Short: Screen Off / Long: Dim Mode" };
    rows[n++] = (CtrlGuideRow){ 0, "MENU", "MENU", "打开功能设置与分类子菜单", "Open Settings & Submenus" };
    rows[n++] = (CtrlGuideRow){ 0, "5 秒静默", "5s Idle", "播放中无操作自动精简 UI，按任意键恢复", "Auto-minimal UI while playing; any key restores" };
    rows[n++] = (CtrlGuideRow){ 1, "曲库浏览与全局按键", "Library & Global Controls", "", "" };
    rows[n++] = (CtrlGuideRow){ 0, "L1 / R1", "L1 / R1", "顶层切换分类标签 / 列表内整页翻动", "Switch Top Tab / Page Up & Down" };
    rows[n++] = (CtrlGuideRow){ 0, "L2 / R2", "L2 / R2", "按首字母 / 汉字分组快速跳转", "Quick Letter / Bucket Jump" };
    rows[n++] = (CtrlGuideRow){ 0, "Y", "Y", "一键返回正在播放 / 继续上次播放", "Jump to Now Playing / Resume Last" };
    rows[n++] = (CtrlGuideRow){ 0, "电源键", "POWER", "短按息屏唤醒 / 长按弹出保存关机菜单", "Short: Screen Off/On / Long: Poweroff Modal" };
    if (out_n) *out_n = n;
    return rows;
}

static int menu_item_is_adjustable(int id);

static void draw_menu(void) {
    fill(0, 0, W, H, 0, 0, 0, 175);
    if (theme_open) {
        int rows = nthemes < 8 ? nthemes : 8;
        int bw = S(640), bh = S(110) + rows * S(52), bx = (W - bw) / 2, by = (H - bh) / 2;
        { int mr, mg, mb; theme_rgb(1, 20, 20, 26, &mr, &mg, &mb); fill_round(bx, by, bw, bh, S(14), mr, mg, mb, 250); }
        draw_round_outline(bx, by, bw, bh, S(14), S(2), (int)gcol[0], (int)gcol[1], (int)gcol[2], 240);
        draw_text_vcenter(F_L, TR("主题配色", "Theme"), W / 2, by + S(6), S(56), 0, 1, WHITE);
        for (int k = 0; k < rows; k++) {
            int i = theme_top + k, y = by + S(66) + k * S(52);
            if (i == theme_sel) {
                fill_round(bx + S(16), y, bw - S(36), S(46), S(8), 60, 60, 80, 255);
                draw_round_outline(bx + S(16), y, bw - S(36), S(46), S(8), 1, (int)gcol[0], (int)gcol[1], (int)gcol[2], 210);
            }
            uint32_t c = themes[i].color;
            if (c) { fill_round(bx + S(34), y + S(8), S(30), S(30), S(8), (c >> 16) & 255, (c >> 8) & 255, c & 255, 255);
                     if (themes[i].has_c2) { uint32_t c2 = themes[i].color2; fill_round(bx + S(46), y + S(20), S(18), S(18), S(6), (c2 >> 16) & 255, (c2 >> 8) & 255, c2 & 255, 255); } }
            else { draw_round_outline(bx + S(34), y + S(8), S(30), S(30), S(8), S(2), 200, 200, 210, 255); }
            const char *tname = (i == 0) ? TR("默认 (跟随封面)", "Default") : themes[i].name;
            draw_text_vcenter(F_M, tname, bx + S(84), y, S(46), bw - S(124), 0, i == theme_orig ? ACCENT : WHITE);
        }
        draw_scrollbar(bx + bw - S(10), by + S(66), rows * S(52) - S(6), (float)theme_top, rows, nthemes);
        draw_text_vcenter(F_S, TR("A 选择   B 取消   (绿色 = 当前)", "A Select   B Cancel   (green = current)"), W / 2, by + bh - S(42), S(36), 0, 1, GRAY);
        return;
    }
    if (pick_open) {
        int n = npl + 1, rows = n < 8 ? n : 8;
        int bw = S(640), bh = S(110) + rows * S(52), bx = (W - bw) / 2, by = (H - bh) / 2;
        { int mr, mg, mb; theme_rgb(1, 20, 20, 26, &mr, &mg, &mb); fill_round(bx, by, bw, bh, S(14), mr, mg, mb, 250); }
        draw_round_outline(bx, by, bw, bh, S(14), S(2), (int)gcol[0], (int)gcol[1], (int)gcol[2], 240);
        draw_text_vcenter(F_L, TR("添加到歌单", "Add to playlist"), W / 2, by + S(6), S(56), 0, 1, WHITE);
        for (int k = 0; k < rows; k++) {
            int i = pick_top + k, y = by + S(66) + k * S(52);
            if (i == pick_sel) {
                fill_round(bx + S(16), y, bw - S(36), S(46), S(8), 60, 60, 80, 255);
                draw_round_outline(bx + S(16), y, bw - S(36), S(46), S(8), 1, (int)gcol[0], (int)gcol[1], (int)gcol[2], 210);
            }
            if (i == 0) draw_text_vcenter(F_M, TR("+  新建歌单", "+  New Playlist"), bx + S(34), y, S(46), bw - S(74), 0, ACCENT);
            else { char lb[120]; snprintf(lb, sizeof lb, "%s  (%d)", pls[i - 1].name, pls[i - 1].n); draw_text_vcenter(F_M, lb, bx + S(34), y, S(46), bw - S(74), 0, WHITE); }
        }
        draw_scrollbar(bx + bw - S(10), by + S(66), rows * S(52) - S(6), (float)pick_top, rows, n);
        draw_text_vcenter(F_S, TR("A 添加   B 取消", "A Add   B Cancel"), W / 2, by + bh - S(42), S(36), 0, 1, GRAY);
        return;
    }

    if (queue_open) {
        int vis = 9;
        int rows = g_qbuf_n > 0 ? (g_qbuf_n < vis ? g_qbuf_n : vis) : 1;
        int bw = S(780), bh = S(116) + rows * S(52), bx = (W - bw) / 2, by = (H - bh) / 2;
        int mr, mg, mb; theme_rgb(1, 20, 20, 28, &mr, &mg, &mb);
        fill_round(bx, by, bw, bh, S(14), mr, mg, mb, 250);
        draw_round_outline(bx, by, bw, bh, S(14), S(2), (int)gcol[0], (int)gcol[1], (int)gcol[2], 240);
        char qhdr[96];
        snprintf(qhdr, sizeof(qhdr), TR("当前播放队列 (%d / %d)", "Play Queue (%d / %d)"),
                 g_qbuf_cur >= 0 ? g_qbuf_cur + 1 : 0, g_qbuf_n);
        draw_text_vcenter(F_L, qhdr, W / 2, by + S(6), S(56), bw - S(40), 1, WHITE);
        if (g_qbuf_n <= 0) {
            draw_text_vcenter(F_M, TR("当前队列为空", "Queue is empty"), W / 2, by + S(66), S(52), bw - S(40), 1, GRAY);
        } else {
            for (int k = 0; k < rows; k++) {
                int i = queue_top + k;
                if (i >= g_qbuf_n) break;
                int y = by + S(66) + k * S(52);
                int sg_idx = g_qbuf[i];
                int is_cur = (i == g_qbuf_cur);
                if (i == queue_sel) {
                    fill_round(bx + S(16), y, bw - S(36), S(46), S(8), 60, 64, 86, 255);
                    draw_round_outline(bx + S(16), y, bw - S(36), S(46), S(8), 1, (int)gcol[0], (int)gcol[1], (int)gcol[2], 210);
                }
                char lb[220];
                if (sg_idx >= 0 && sg_idx < g_nsongs) {
                    snprintf(lb, sizeof(lb), "%s%d. %s%s%s",
                             is_cur ? "\xE2\x96\xB6 " : "", i + 1, g_songs[sg_idx].title,
                             g_songs[sg_idx].artist[0] ? "  \xC2\xB7  " : "", g_songs[sg_idx].artist);
                } else {
                    snprintf(lb, sizeof(lb), "%d. ---", i + 1);
                }
                draw_text_vcenter(F_S, lb, bx + S(32), y, S(46), bw - S(68), 0, is_cur ? ACCENT : (i == queue_sel ? WHITE : GRAY));
            }
            draw_scrollbar(bx + bw - S(10), by + S(66), rows * S(52) - S(6), (float)queue_top, vis, g_qbuf_n);
        }
        draw_text_vcenter(F_S, TR("上下/L1R1 浏览   A 立即跳播   B 关闭", "Up/Down/L1R1 Scroll   A Jump   B Close"),
                          W / 2, by + bh - S(42), S(36), bw - S(40), 1, GRAY);
        return;
    }

    int ar = (int)gcol[0], ag = (int)gcol[1], ab = (int)gcol[2];
    if (ar + ag + ab < 80) { ar = ACCENT.r; ag = ACCENT.g; ab = ACCENT.b; }
    int mr, mg, mb, cr, cg, cb, sr_, sg_, sb_;
    theme_rgb(1, 18, 20, 28, &mr, &mg, &mb);
    cr = mr + 14 > 255 ? 255 : mr + 14;
    cg = mg + 16 > 255 ? 255 : mg + 16;
    cb = mb + 22 > 255 ? 255 : mb + 22;
    sr_ = cr + 26 > 255 ? 255 : cr + 26;
    sg_ = cg + 28 > 255 ? 255 : cg + 28;
    sb_ = cb + 36 > 255 ? 255 : cb + 36;

    if (controls_open) {
        int total_rows = 0;
        const CtrlGuideRow *rows = controls_guide_rows(&total_rows);
        int vis = 10;
        int max_sc = total_rows > vis ? total_rows - vis : 0;
        if (controls_scroll > max_sc) controls_scroll = max_sc;
        if (controls_scroll < 0) controls_scroll = 0;
        int rowh = S(46);
        int bw = S(840), bh = S(116) + vis * rowh, bx = (W - bw) / 2, by = (H - bh) / 2;
        fill_round(bx, by, bw, bh, S(16), mr, mg, mb, 250);
        draw_round_outline(bx, by, bw, bh, S(16), S(2), ar, ag, ab, 235);
        draw_text_vcenter(F_L, TR("按键操作说明", "Controls Guide"), W / 2, by + S(6), S(54), bw - S(48), 1, WHITE);
        int list_y = by + S(64);
        int key_w = S(150);
        for (int k = 0; k < vis; k++) {
            int i = controls_scroll + k;
            if (i >= total_rows) break;
            int y = list_y + k * rowh;
            const CtrlGuideRow *r = &rows[i];
            if (r->is_hdr) {
                const char *ht = (g_ui_lang == LANG_ZH) ? r->key_zh : r->key_en;
                draw_text_vcenter(F_S, ht, bx + S(28), y + S(4), rowh - S(8), bw - S(64), 0, ACCENT);
                fill(bx + S(28), y + rowh - S(4), bw - S(64), 1, ar, ag, ab, 90);
            } else {
                const char *kt = (g_ui_lang == LANG_ZH) ? r->key_zh : r->key_en;
                const char *dt = (g_ui_lang == LANG_ZH) ? r->desc_zh : r->desc_en;
                fill_round(bx + S(28), y + S(5), key_w, rowh - S(10), S(8), 38, 44, 62, 235);
                draw_round_outline(bx + S(28), y + S(5), key_w, rowh - S(10), S(8), 1, 90, 104, 138, 210);
                draw_text_vcenter(F_S, kt, bx + S(28) + key_w / 2, y + S(5), rowh - S(10), key_w - S(10), 1, WHITE);
                draw_text_vcenter(F_S, dt, bx + S(28) + key_w + S(18), y, rowh, bw - key_w - S(84), 0, GRAY);
            }
        }
        draw_scrollbar(bx + bw - S(12), list_y, vis * rowh - S(6), (float)controls_scroll, vis, total_rows);
        draw_text_vcenter(F_S, TR("上下 / L1 R1 滚动   A / B 返回菜单   MENU 关闭",
                                  "Up/Down/L1R1 Scroll   A / B Back   MENU Close"),
                          W / 2, by + bh - S(42), S(36), bw - S(40), 1, DIM);
        return;
    }

    UsbLinkState ust;
    usbaudio_link_get_state(&ust);

    if (sub_open) {
        sub_build_items(sub_open);
        int rows = sub_n > 0 ? sub_n : 1;
        int rowp = S(56), card_h = S(48);
        int bw = S(680), bh = S(124) + rows * rowp, bx = (W - bw) / 2, by = (H - bh) / 2;
        int bd_r = (sub_open == 1) ? ar : COL_BLUE.r;
        int bd_g = (sub_open == 1) ? ag : COL_BLUE.g;
        int bd_b = (sub_open == 1) ? ab : COL_BLUE.b;
        fill_round(bx, by, bw, bh, S(16), mr, mg, mb, 250);
        draw_round_outline(bx, by, bw, bh, S(16), S(2), bd_r, bd_g, bd_b, 235);
        const char *stitle = (sub_open == 1) ? TR("音效与均衡器 (EQ)", "Audio & Equalizer")
                                             : TR("硬件与电源设置", "Hardware & Power");
        draw_text_vcenter(F_L, stitle, W / 2, by + S(6), S(56), bw - S(48), 1, WHITE);
        int list_y = by + S(70);
        int card_w = bw - S(56), cx = bx + S(28);
        int fh_s = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
        for (int i = 0; i < sub_n; i++) {
            int iy = list_y + i * rowp;
            int id = sub_ids[i];
            int sel = (i == sub_sel);
            int accent = 0, danger = 0;
            char label[112];
            menu_format_item(id, label, sizeof(label), &accent, &danger, &ust);
            int bg_r = sel ? sr_ : cr, bg_g = sel ? sg_ : cg, bg_b = sel ? sb_ : cb;
            draw_card_frame(cx, iy, card_w, card_h, S(10), sel, bg_r, bg_g, bg_b, bd_r, bd_g, bd_b);
            SDL_Color tc = sel ? WHITE : (accent ? ACCENT : GRAY);
            draw_text(F_S, label, cx + card_w / 2, iy + (card_h - fh_s) / 2, card_w - S(56), 1, tc);
            if (sel && menu_item_is_adjustable(id)) {
                draw_text(F_S, "\xE2\x97\x82", cx + S(18), iy + (card_h - fh_s) / 2, 0, 0, ACCENT);
                draw_text(F_S, "\xE2\x96\xB8", cx + card_w - S(18), iy + (card_h - fh_s) / 2, 0, 2, ACCENT);
            }
        }
        draw_text_vcenter(F_S, TR("上下 选择   左右 / A 调节执行   B 返回主菜单",
                                  "Up/Down Select   Left/Right/A Adjust   B Back"),
                          W / 2, by + bh - S(40), S(34), bw - S(40), 1, DIM);
        return;
    }

    /* Streamlined two-column main menu panel */
    int max_rows = (menu_l_n > menu_r_n) ? menu_l_n : menu_r_n;
    int mw = S(920);
    int rowp = (max_rows > 7) ? S(50) : S(56);
    int card_h = (max_rows > 7) ? S(44) : S(48);
    int extra = usb_dirty ? S(26) : 0;
    int mh = S(146) + max_rows * rowp + extra;
    int mx = (W - mw) / 2, my = (H - mh) / 2;

    fill_round(mx, my, mw, mh, S(16), mr, mg, mb, 248);
    draw_round_outline(mx, my, mw, mh, S(16), S(2), ar, ag, ab, 235);
    draw_text_vcenter(F_L, TR("快捷菜单与设置", "Menu & Settings"), W / 2, my + S(6), S(54), S(420), 1, WHITE);

    int col_w = S(408), lx = mx + S(28), rx = mx + mw - S(28) - col_w;
    int hdr_y = my + S(64), list_y = my + S(100);
    draw_text(F_S, TR("常用功能", "Quick Actions"), lx + col_w / 2, hdr_y, col_w, 1,
              menu_col == 0 ? ACCENT : DIM);
    draw_text(F_S, TR("设置与说明", "Settings & Help"), rx + col_w / 2, hdr_y, col_w, 1,
              menu_col == 1 ? COL_BLUE : DIM);
    fill(mx + mw / 2, hdr_y + S(2), 1, max_rows * rowp + S(24), 56, 64, 84, 255);

    int fh_s = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
    for (int col = 0; col < 2; col++) {
        const int *ids = (col == 0) ? menu_l_ids : menu_r_ids;
        int cnt = (col == 0) ? menu_l_n : menu_r_n;
        int cx = (col == 0) ? lx : rx;
        for (int i = 0; i < cnt; i++) {
            int iy = list_y + i * rowp;
            int id = ids[i];
            int sel = (menu_col == col && i == menu_sel);
            int accent = 0, danger = 0;
            char label[112];
            menu_format_item(id, label, sizeof(label), &accent, &danger, &ust);
            int bd_r = danger ? COL_ERR.r : (col == 0 ? ar : COL_BLUE.r);
            int bd_g = danger ? COL_ERR.g : (col == 0 ? ag : COL_BLUE.g);
            int bd_b = danger ? COL_ERR.b : (col == 0 ? ab : COL_BLUE.b);
            int bg_r = sel ? (danger ? 110 : sr_) : cr;
            int bg_g = sel ? (danger ? 34  : sg_) : cg;
            int bg_b = sel ? (danger ? 38  : sb_) : cb;
            draw_card_frame(cx, iy, col_w, card_h, S(10), sel, bg_r, bg_g, bg_b, bd_r, bd_g, bd_b);
            SDL_Color tc = danger ? (sel ? WHITE : COL_ERR) : (sel ? WHITE : (accent ? ACCENT : GRAY));
            draw_text(F_S, label, cx + col_w / 2, iy + (card_h - fh_s) / 2, col_w - S(28), 1, tc);
        }
    }

    if (usb_dirty) {
        draw_text(F_S, TR("检测到新音乐文件，请执行「重新扫描曲库」", "New files detected — run Rescan Library"),
                  W / 2, my + mh - S(62), mw - S(48), 1, ACCENT);
    }
    draw_text(F_S, TR("上下 选择   L1/R1 切换列   左右 / A 调节打开   B 关闭",
                      "Up/Down Select   L1/R1 Switch Column   Left/Right/A Open   B Close"),
              W / 2, my + mh - S(36), mw - S(48), 1, DIM);
}

/* ============================ actions ============================ */
static void wake(void) {
    if (!platform_is_screen_off()) return;
    platform_screen_wake();
    g_now_active_ms = SDL_GetTicks();
    dirty = 1;
}
static void close_all_modals_safe(void) {
    if (theme_open) {
        theme_cur = theme_orig;
        theme_open = 0;
    }
    menu_open = 0;
    sub_open = 0;
    controls_open = 0;
    pick_open = 0;
    queue_open = 0;
}
static void screen_off_enter(void) {
    close_all_modals_safe();
    platform_screen_off(ren);
}

static void tags_open_song(int song);
static void open_menu(void) {
    /* Determine context song for quick Favorite / Add to Playlist / Edit Tags */
    menu_target_song = -1;
    if (scr == SCR_NOW && sn.valid) {
        menu_target_song = sn.song;
    } else if (scr == SCR_GRID) {
        View *v = &vs[vd];
        int n = view_n(v);
        if (n > 0 && v->sel >= 0 && v->sel < n) {
            if (v->kind == VK_SONGS || v->kind == VK_ALBUM_SONGS || v->kind == VK_PL_SONGS || v->kind == VK_FOLDERS) {
                menu_target_song = song_of(v, v->sel);
            }
        }
    } else if (scr == SCR_SEARCH && sfocus == 1 && snres > 0 && ssel >= 0 && ssel < snres) {
        menu_target_song = sres[ssel];
    }

    menu_l_n = 0;
    if (scr == SCR_NOW) {
        if (sn.valid) menu_l_ids[menu_l_n++] = M_QUEUE;
        menu_l_ids[menu_l_n++] = M_SLEEP;
        menu_l_ids[menu_l_n++] = M_LYRICS;
        if (sn.valid) {
            menu_l_ids[menu_l_n++] = M_FAV;
            menu_l_ids[menu_l_n++] = M_ADDPL;
        }
        if (sn.valid && !sn.ended) menu_l_ids[menu_l_n++] = M_BG;
    } else {
        if (sn.valid && !sn.ended) {
            menu_l_ids[menu_l_n++] = M_BG;
            menu_l_ids[menu_l_n++] = M_QUEUE;
        } else if (rs_valid && g_nsongs > 0) {
            menu_l_ids[menu_l_n++] = M_RESUME_LAST;
        } else {
            menu_l_ids[menu_l_n++] = M_RESUME;
        }
        menu_l_ids[menu_l_n++] = M_SLEEP;
        menu_l_ids[menu_l_n++] = M_SORT;
        menu_l_ids[menu_l_n++] = M_SEARCH;
        menu_l_ids[menu_l_n++] = M_RESCAN;
    }

    menu_r_n = 0;
    menu_r_ids[menu_r_n++] = M_SUB_AUDIO;
    menu_r_ids[menu_r_n++] = M_SUB_HW;
    menu_r_ids[menu_r_n++] = M_THEME;
    menu_r_ids[menu_r_n++] = M_LANG;
    menu_r_ids[menu_r_n++] = M_CONTROLS;
    menu_r_ids[menu_r_n++] = M_QUIT;

    menu_col = 0;
    menu_sel = 0;
    menu_open = 1;
    theme_open = 0;
    pick_open = 0;
    queue_open = 0;
    sub_open = 0;
    sub_sel = 0;
    controls_open = 0;
    controls_scroll = 0;
}

static void enter_bg(void) {
    menu_open = 0; bg = 1;
    if (platform_is_dim_mode()) set_dim_mode_with_eq(0);
    platform_leave_foreground();
    gfx_shutdown();
    unlink(UI_PATH);                       /* tells launch.sh to hand the screen back to the OS */
}
static void leave_bg(void) {
    if (!bg) return;
    if (gfx_init() < 0) { gfx_shutdown(); return; }
    bg = 0; dirty = 1; menu_open = 0;
    platform_enter_foreground();
    scr = sn.valid ? SCR_NOW : SCR_GRID;
}

static void usb_toggle(void) {
    int starting = !usb_on;
    FILE *bf = fopen("/tmp/vibe.usbbusy", "w"); if (bf) fclose(bf);
    char cmd[112];
    snprintf(cmd, sizeof cmd, "sh ./usbmusic.sh %s >> app.log 2>&1 &", starting ? "start" : "stop");
    if (system(cmd)) {}
    for (Uint32 t0 = SDL_GetTicks(); SDL_GetTicks() - t0 < 25000 && !want_quit; ) {   /* wait for the script, max 25 s */
        if (access("/tmp/vibe.usbbusy", F_OK) != 0) break;
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) want_quit = 1;
        }
        fill(0, 0, W, H, 0, 0, 0, 255);
        draw_text(F_L, starting ? TR("正在启动 USB 传歌模式...", "Starting USB Music mode...")
                                : TR("正在停止 USB 传歌模式...", "Stopping USB Music mode..."),
                  W / 2, H / 2 - S(20), 0, 1, WHITE);
        SDL_RenderPresent(ren);
        SDL_Delay(100);
    }
    int was = usb_on;
    usb_on = access("/tmp/vibe.usb", F_OK) == 0;
    if (was && !usb_on) usb_dirty = 1;
    dirty = 1;
}

static void switch_tab(int d);
static void kb_submit(void) {
    if (!urlkb.text[0]) return;
    if (dl_enqueue(urlkb.text, urlkb.text)) { dl_flash_msg(TR("已加入下载队列", "Queued")); ds = DS_QUEUE; ds_sel = ds_top = 0; }
    else dl_flash_msg(TR("链接或视频 ID 无效", "That isn't a valid URL or video id"));
}
static void dl_press(int bt) {
    dres_n = dl_get_results(dres, DL_MAXRES, &dres_state);
    djob_n = dl_get_jobs(djob, DL_MAXJOB);
    if (ds == DS_HOME) {
        switch (bt) {
        case BT_L1:   switch_tab(-1); break;
        case BT_R1:   switch_tab(1); break;
        case BT_UP:   ds_sel = ds_sel > 0 ? ds_sel - 1 : DS_NITEMS - 1; break;
        case BT_DOWN: ds_sel = ds_sel < DS_NITEMS - 1 ? ds_sel + 1 : 0; break;
        case BT_A:
            if (ds_sel == 0) { ds = DS_SEARCH; dfocus = 0; }
            else if (ds_sel == 1) { memset(&urlkb, 0, sizeof urlkb); ds = DS_KEYS; }
            else if (ds_sel == 2) { int n = dl_import_links(); char m[80]; if (n < 0) snprintf(m, sizeof m, "%s", TR("Music/Downloads 下未找到 links.txt", "No links.txt in Music/Downloads")); else snprintf(m, sizeof m, TR("已加入 %d 条链接", "Queued %d links"), n); dl_flash_msg(m); }
            else if (ds_sel == 3) { ds = DS_QUEUE; ds_sel = ds_top = 0; }
            else { dl_update_start(); dl_flash_msg(TR("正在更新 yt-dlp...", "Updating yt-dlp...")); }
            break;
        }
    } else if (ds == DS_KEYS) {
        int r = kbd_press(&urlkb, bt, 0);
        if (r == KR_SUBMIT) kb_submit(); else if (r == KR_CANCEL) { ds = DS_HOME; ds_sel = 0; }
    } else if (ds == DS_SEARCH) {
        if (dfocus == 0) {
            int r = kbd_press(&dlkb, bt, 1);
            if (r == KR_SUBMIT) { if (dlkb.text[0]) { dl_search_start(dlkb.text); dsel = drow = 0; } }
            else if (r == KR_CANCEL) { ds = DS_HOME; ds_sel = 0; }
            else if (r == KR_RIGHT && dres_n) dfocus = 1;
        } else {
            switch (bt) {
            case BT_UP:    if (dres_n) dsel = dsel > 0 ? dsel - 1 : dres_n - 1; break;
            case BT_DOWN:  if (dres_n) dsel = dsel < dres_n - 1 ? dsel + 1 : 0; break;
            case BT_L1:    dsel -= 6; if (dsel < 0) dsel = 0; break;
            case BT_R1:    dsel += 6; if (dsel >= dres_n) dsel = dres_n - 1; if (dsel < 0) dsel = 0; break;
            case BT_LEFT:  dfocus = 0; break;
            case BT_B:     dfocus = 0; break;
            case BT_Y:     ds = DS_QUEUE; ds_sel = ds_top = 0; break;
            case BT_A:     { char lb[300]; snprintf(lb, sizeof lb, "%s%s%s", dres[dsel].title, dres[dsel].artist[0] ? " - " : "", dres[dsel].artist);
                             dl_flash_msg(dl_enqueue(dres[dsel].id, lb) ? TR("已加入队列", "Queued") : TR("队列已满", "Queue full")); } break;
            case BT_X:     { int c = 0; for (int i = 0; i < dres_n; i++) { char lb[300]; snprintf(lb, sizeof lb, "%s - %s", dres[i].title, dres[i].artist); c += dl_enqueue(dres[i].id, lb); }
                             char m[48]; snprintf(m, sizeof m, TR("已加入 %d 首歌曲", "Queued %d songs"), c); dl_flash_msg(m); } break;
            }
        }
    } else {
        switch (bt) {
        case BT_UP:   if (djob_n) ds_sel = ds_sel > 0 ? ds_sel - 1 : djob_n - 1; break;
        case BT_DOWN: if (djob_n) ds_sel = ds_sel < djob_n - 1 ? ds_sel + 1 : 0; break;
        case BT_B:    ds = DS_HOME; ds_sel = 0; break;
        }
    }
}

static void search_press(int bt) {
    if (sfocus == 0) {
        if (bt == BT_START) { if (snres) sfocus = 1; return; }
        int r = kbd_press(&skb, bt, 1);
        if (r == KR_CHANGED) search_update();
        else if (r == KR_CANCEL) scr = SCR_GRID;
        else if (r == KR_SUBMIT) { skb.text[0] = 0; search_update(); }          /* the "Clear" button */
        else if (r == KR_RIGHT && snres) sfocus = 1;
    } else {
        switch (bt) {
        case BT_UP:    if (ssel >= 2) ssel -= 2; break;
        case BT_DOWN:  if (ssel + 2 < snres) ssel += 2; else if (ssel / 2 < (snres - 1) / 2) ssel = snres - 1; break;
        case BT_LEFT:  if (ssel % 2 == 0) sfocus = 0; else ssel--; break;
        case BT_RIGHT: if (ssel % 2 == 0 && ssel + 1 < snres) ssel++; break;
        case BT_B:     sfocus = 0; break;
        case BT_A: {
            int song = sres[ssel], p = 0;
            while (p < g_nsongs && g_sorted[p] != song) p++;
            pending_song = song; engine_start_queue(g_sorted, g_nsongs, p < g_nsongs ? p : 0); q_kind = 1; rs_valid = 0; scr = SCR_NOW;
            break; }
        }
    }
}

/* ---------- equalizer screen (MENU on Now Playing) ---------- */
static int eq_band;
static const char *EQ_LABELS[10] = { "31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k" };
static const struct { const char *name; float g[10]; } EQ_PRESETS[] = {
    { "Flat",         {  0,  0,  0,  0,  0,  0,  0,  0,  0,  0 } },
    { "Bass boost",   {  6,  5,  4,  2,  0,  0,  0,  0,  0,  0 } },
    { "Treble boost", {  0,  0,  0,  0,  0,  0,  2,  4,  5,  6 } },
    { "Vocal",        { -2, -2, -1,  1,  3,  4,  3,  1,  0, -1 } },
    { "Rock",         {  5,  4,  2, -1, -2, -1,  2,  4,  5,  5 } },
    { "Electronic",   {  5,  4,  1,  0, -2,  2,  1,  2,  4,  5 } },
    { "Acoustic",     {  4,  4,  3,  1,  1,  1,  2,  3,  3,  2 } },
};
#define EQ_NPRESETS 7
static char eq_flash[64]; static Uint32 eq_flash_t;
static int eq_preset_index(void) {
    for (int p = 0; p < EQ_NPRESETS; p++) { int same = 1; for (int k = 0; k < 10; k++) if (fabsf(engine_eq_get(k) - EQ_PRESETS[p].g[k]) > 0.05f) same = 0; if (same) return p; }
    return -1;
}
static void draw_eq(void) {
    int bgr, bgg, bgb; theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    anim = 0; glow_target(pick_color(0x00DCFF)); glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    int gr = (int)gcol[0], gg = (int)gcol[1], gb = (int)gcol[2];
    int top = S(60), bot = H - S(40), gx = S(40), cw = (W - 2 * gx) / 10, ty0 = top + S(80), ty1 = bot - S(170), mid = (ty0 + ty1) / 2;
    for (int k = 0; k < 10; k++) {
        int cx = gx + k * cw + cw / 2, sel = (k == eq_band); float g = engine_eq_get(k);
        int y = mid - (int)(g / 12.f * (ty1 - ty0) / 2.f);
        fill(cx - S(3), ty0, S(6), ty1 - ty0, 255, 255, 255, 40);
        fill(cx - S(16), mid - 1, S(32), 2, 255, 255, 255, 110);
        if (y < mid) fill(cx - S(3), y, S(6), mid - y, gr, gg, gb, 255); else fill(cx - S(3), mid, S(6), y - mid, gr, gg, gb, 255);
        fill_round(cx - S(16), y - S(9), S(32), S(18), S(7), sel ? 255 : gr, sel ? 255 : gg, sel ? 255 : gb, 255);
        char v[16]; snprintf(v, sizeof v, "%+d", (int)lroundf(g));
        draw_text(F_M, v, cx, ty0 - S(46), 0, 1, sel ? WHITE : GRAY);
        draw_text(F_S, EQ_LABELS[k], cx, ty1 + S(14), 0, 1, sel ? WHITE : DIM);
        if (sel) glow_rect(cx - cw / 2 + S(8), ty0 - S(52), cw - S(16), (ty1 - ty0) + S(104));
    }
    draw_text(F_S, "Hz", gx + S(2), ty1 + S(40), 0, 0, DIM);
    int pi = eq_preset_index(); char pl[96];
    const char *eq_zh[EQ_NPRESETS] = { "平直", "低音增强", "高音增强", "人声", "摇滚", "电子", "原声" };
    const char *pname = pi >= 0 ? (g_ui_lang == LANG_ZH ? eq_zh[pi] : EQ_PRESETS[pi].name) : TR("自定义", "Custom");
    snprintf(pl, sizeof pl, TR("L1/R1   预设: %s", "L1/R1   Preset: %s"), pname);
    const char *btn[3] = { TR("X   重置平直", "X   Reset to default"), pl, TR("B   完成", "B   Done") };
    int kr, kg, kb_; key_rgb(&kr, &kg, &kb_);
    int bw3 = (W - 2 * gx - 2 * S(20)) / 3, by = bot - S(104);
    for (int i = 0; i < 3; i++) {
        int x = gx + i * (bw3 + S(20));
        fill_round(x, by, bw3, S(64), S(12), kr, kg, kb_, 255);
        draw_text(F_M, btn[i], x + bw3 / 2, by + S(15), bw3 - S(20), 1, WHITE);
    }
    if (eq_flash[0] && SDL_GetTicks() - eq_flash_t > 2500) eq_flash[0] = 0;
    if (eq_flash[0]) draw_text(F_M, eq_flash, W / 2, by - S(40), 0, 1, ACCENT);
    draw_footer(TR("左右 选频段   上下 调增益   L1/R1 切预设   X 重置平直   B 完成",
                   "Left/Right Band   Up/Down Gain   L1/R1 Preset   X Reset to default   B Done"));
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    const char *eq_right = TR("应用于全部音乐", "applies to all music");
    if (engine_get_eq_bypass()) {
        eq_right = TR("已由 UsbAudio 全局 EQ 接管 (自动旁路)", "Bypassed (UsbAudio Global EQ active)");
    } else if (usbaudio_link_is_eq_ready(&g_usb_cfg) && ust.eq_enabled && engine_has_active_eq()) {
        eq_right = TR("注意: 与 UsbAudio EQ 双重叠加中!", "Warning: Stacked with UsbAudio EQ!");
    }
    draw_title_header(TR("内置均衡器", "Equalizer"), eq_right);
}
static void eq_press(int bt) {
    switch (bt) {
    case BT_LEFT:  eq_band = eq_band > 0 ? eq_band - 1 : 9; break;
    case BT_RIGHT: eq_band = eq_band < 9 ? eq_band + 1 : 0; break;
    case BT_UP:    engine_eq_set(eq_band, engine_eq_get(eq_band) + 1.f); break;
    case BT_DOWN:  engine_eq_set(eq_band, engine_eq_get(eq_band) - 1.f); break;
    case BT_L1: case BT_R1: {
        int p = eq_preset_index();
        p = bt == BT_R1 ? (p + 1) % EQ_NPRESETS : (p <= 0 ? EQ_NPRESETS - 1 : p - 1);
        for (int k = 0; k < 10; k++) engine_eq_set(k, EQ_PRESETS[p].g[k]);
        break; }
    case BT_X:     engine_eq_reset(); snprintf(eq_flash, sizeof eq_flash, "%s", TR("已重置为平直", "Reset to default")); eq_flash_t = SDL_GetTicks(); break;
    case BT_A: case BT_B: settings_save(); scr = eq_ret_scr; break;
    }
}

/* ---------- tag editor (MENU on Now Playing or song list) ---------- */
static Tags tg; static int tag_sel, tag_edit, tag_song = -1, tag_err, tag_ret_scr = SCR_NOW; static Kbd tagkb; static char tag_msg[200];
static char *tag_field(int i) {
    switch (i) { case 0: return tg.title; case 1: return tg.artist; case 2: return tg.album; case 3: return tg.albumartist; case 4: return tg.track; case 5: return tg.date; default: return tg.genre; }
}
static size_t tag_cap(int i) {
    switch (i) { case 0: return sizeof tg.title; case 1: return sizeof tg.artist; case 2: return sizeof tg.album; case 3: return sizeof tg.albumartist; case 4: return sizeof tg.track; case 5: return sizeof tg.date; default: return sizeof tg.genre; }
}
static void tags_open_song(int song) {
    if (song < 0 || song >= g_nsongs) return;
    tag_song = song; tag_sel = 0; tag_edit = 0; tag_msg[0] = 0; tag_err = 0;
    tag_ret_scr = (scr == SCR_TAGS) ? SCR_NOW : scr;
    if (tags_read(g_songs[tag_song].path, &tg) != 0) { memset(&tg, 0, sizeof tg); snprintf(tag_msg, sizeof tag_msg, "%s", TR("无法读取此文件的标签", "Couldn't read the tags of this file")); tag_err = 1; }
    scr = SCR_TAGS;
}
static void draw_tags(void) {
    int bgr, bgg, bgb; theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    anim = 0; glow_target(pick_color(th_color(tag_song >= 0 ? tag_song : 0))); glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    int top = S(60), rowh = S(62), x = S(28), w = W - S(56);
    const char *fname = tag_song >= 0 ? strrchr(g_songs[tag_song].path, '/') : NULL;
    const char *tlabels[7] = {
        TR("标题", "Title"), TR("艺人", "Artist"), TR("专辑", "Album"),
        TR("专辑艺人", "Album artist"), TR("音轨号", "Track number"), TR("年份", "Year"), TR("流派", "Genre")
    };
    if (tag_edit) {
        int kw = S(86), kh = S(74), x0 = (W - 10 * kw) / 2;
        kbd_box(&tagkb, x0, top + S(24), 10 * kw, S(60), 1, tlabels[tag_sel]);
        kbd_draw(&tagkb, x0, top + S(110), kw, kh, 1, TR("确定", "OK"), TR("取消", "Cancel"));
        draw_footer(TR("A 输入   B 退格   X 空格   Y 切换键盘   L1/R1 光标   L2 退出   START 确定",
                       "A Type   B Delete   X Space   Y Layer   L1/R1 Cursor   L2 Exit   START OK"));
        char t[64]; snprintf(t, sizeof t, TR("编辑: %s", "Edit: %s"), tlabels[tag_sel]);
        draw_title_header(t, "");
        return;
    }
    for (int i = 0; i < 9; i++) {
        int y = top + S(10) + i * rowh;
        if (i < 7) {
            draw_text(F_S, tlabels[i], x + S(20), y + S(18), S(200), 0, DIM);
            const char *v = tag_field(i);
            draw_text(F_M, v[0] ? v : TR("(空)", "(empty)"), x + S(240), y + S(12), w - S(260), 0, i == tag_sel ? (v[0] ? WHITE : GRAY) : (v[0] ? GRAY : DIM));
        } else draw_text(F_M, i == 7 ? TR("保存到文件", "Save to file") : TR("取消", "Cancel"), x + S(20), y + S(12), w - S(40), 0, i == 7 ? ACCENT : (i == tag_sel ? WHITE : GRAY));
        if (i == tag_sel) glow_rect(x - S(8), y, w + S(16), rowh - S(8));
    }
    if (tag_msg[0]) draw_text(F_M, tag_msg, W / 2, H - S(92), W - S(80), 1, tag_err ? (SDL_Color){ 255, 110, 110, 255 } : ACCENT);
    draw_footer(TR("A 编辑   上下 选择   B 返回   (将直接修改原音频文件)",
                   "A Edit   Up/Down Choose   B Back   (changes the song's file)"));
    draw_title_header(TR("编辑歌曲标签", "Edit tags"), fname ? fname + 1 : "");
}
static void *tags_save_worker(void *arg) {
    (void)arg;
    char err[160] = "";
    int rc = tags_write(g_songs[tag_song].path, &tg, err, sizeof(err));
    snprintf(g_tag_save_err, sizeof(g_tag_save_err), "%s", err);
    g_tag_save_rc = rc;
    g_tag_saving = 2;
    return NULL;
}
static void tags_save_finish(void) {
    if (g_tag_thr_active) {
        pthread_join(g_tag_thr, NULL);
        g_tag_thr_active = 0;
    }
    int rc = g_tag_save_rc;
    g_tag_saving = 0;
    if (rc == 0 && tag_song >= 0 && tag_song < g_nsongs) {
        Song *sg = &g_songs[tag_song];
        if (tg.title[0]) snprintf(sg->title, sizeof sg->title, "%s", tg.title);
        snprintf(sg->artist, sizeof sg->artist, "%s", tg.artist);
        snprintf(sg->album, sizeof sg->album, "%s", tg.album);
        snprintf(sg->albumartist, sizeof sg->albumartist, "%s", tg.albumartist);
        lib_cache_update_song("cache/library2.tsv", tag_song);
        browse_free(); browse_build();
        vd = 0;
        reset_roots();
        vs[0] = saved_root[tab];
        snres = 0; skb.text[0] = 0;
        snprintf(tag_msg, sizeof tag_msg, "%s", TR("已保存并同步曲库缓存", "Saved & synced cache"));
        tag_err = 0;
        ui_toast(TR("标签已保存", "Tags saved"));
    } else {
        snprintf(tag_msg, sizeof tag_msg, TR("保存失败: %s", "Not saved: %s"), g_tag_save_err);
        tag_err = 1;
    }
    dirty = 1;
}
static void tags_save(void) {
    if (g_tag_saving || tag_song < 0 || tag_song >= g_nsongs) return;
    g_tag_saving = 1;
    g_tag_save_rc = -1;
    g_tag_save_err[0] = '\0';
    snprintf(tag_msg, sizeof tag_msg, "%s", TR("正在后台写入标签，请稍候...", "Saving tags in background..."));
    tag_err = 0;
    if (pthread_create(&g_tag_thr, NULL, tags_save_worker, NULL) == 0) {
        g_tag_thr_active = 1;
    } else {
        g_tag_saving = 0;
        snprintf(tag_msg, sizeof tag_msg, "%s", TR("无法启动保存线程", "Failed to start save thread"));
        tag_err = 1;
    }
}
static void tags_press(int bt) {
    if (g_tag_saving == 1) return;
    if (tag_edit) {
        int r = kbd_press(&tagkb, bt, 0);
        if (r == KR_SUBMIT) { snprintf(tag_field(tag_sel), tag_cap(tag_sel), "%s", tagkb.text); tag_edit = 0; }
        else if (r == KR_CANCEL) tag_edit = 0;
        return;
    }
    switch (bt) {
    case BT_UP:   tag_sel = tag_sel > 0 ? tag_sel - 1 : 8; break;
    case BT_DOWN: tag_sel = tag_sel < 8 ? tag_sel + 1 : 0; break;
    case BT_B:    scr = tag_ret_scr; break;
    case BT_A:
        if (tag_sel < 7) { memset(&tagkb, 0, sizeof tagkb); snprintf(tagkb.text, sizeof tagkb.text, "%s", tag_field(tag_sel)); tagkb.cur = (int)strlen(tagkb.text); tag_edit = 1; tag_msg[0] = 0; }
        else if (tag_sel == 7) tags_save();
        else scr = tag_ret_scr;
        break;
    }
}

static void scan_cb(int n);
static void rescan_library(void) {
    snres = 0; skb.text[0] = 0;
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255); SDL_RenderClear(ren);
    draw_text(F_L, TR("正在扫描曲库...", "Rescanning..."), W / 2, H / 2 - S(20), 0, 1, WHITE);
    SDL_RenderPresent(ren);
    engine_reset();                                   /* playback stops: song indices are about to change */
    loader_quiesce();
    lib_scan(music_root, "cache/library2.tsv", scan_cb);
    browse_free(); browse_build();
    fav_invalidate();
    thumbs_realloc();
    engine_resize();
    vd = 0; pending_song = -1; scr = SCR_GRID; usb_dirty = 0;
    reset_roots();
    vs[0] = saved_root[tab];
    snres = 0; skb.text[0] = 0;
    dirty = 1;
}

static void theme_press(int bt) {
    switch (bt) {
    case BT_UP:   theme_sel = theme_sel > 0 ? theme_sel - 1 : nthemes - 1; theme_cur = theme_sel; break;          /* live preview, wraps */
    case BT_DOWN: theme_sel = theme_sel < nthemes - 1 ? theme_sel + 1 : 0; theme_cur = theme_sel; break;
    case BT_A:    theme_orig = theme_cur; settings_save(); theme_open = 0; break;
    case BT_B: case BT_MENU: theme_cur = theme_orig; theme_open = 0; break;
    }
    if (theme_sel < theme_top) theme_top = theme_sel;
    if (theme_sel >= theme_top + 8) theme_top = theme_sel - 7;
}

static void pick_press(int bt) {
    int n = npl + 1;
    switch (bt) {
    case BT_UP:   pick_sel = pick_sel > 0 ? pick_sel - 1 : n - 1; break;
    case BT_DOWN: pick_sel = pick_sel < n - 1 ? pick_sel + 1 : 0; break;
    case BT_B: case BT_MENU: pick_open = 0; break;
    case BT_A: {
        int tgt = (menu_target_song >= 0 && menu_target_song < g_nsongs) ? menu_target_song : (sn.valid ? sn.song : -1);
        pick_open = 0; sub_open = 0; menu_open = 0;
        if (tgt < 0) break;
        if (pick_sel == 0) plname_open(tgt, scr);
        else {
            int r = pl_add_path(pick_sel - 1, g_songs[tgt].path); char m[160];
            if (r > 0) { pl_save(); snprintf(m, sizeof m, TR("已添加到「%s」", "Added to \"%s\""), pls[pick_sel - 1].name); }
            else if (r == 0) snprintf(m, sizeof m, TR("已在「%s」中", "Already in \"%s\""), pls[pick_sel - 1].name);
            else snprintf(m, sizeof m, "%s", TR("添加歌曲失败", "Couldn't add the song"));
            ui_toast(m);
        }
        break; }
    }
    if (pick_sel < pick_top) pick_top = pick_sel;
    if (pick_sel >= pick_top + 8) pick_top = pick_sel - 7;
}

static void queue_open_modal(void) {
    int total = engine_get_queue(NULL, 0, &g_qbuf_cur);
    free(g_qbuf);
    g_qbuf = NULL;
    g_qbuf_n = 0;
    if (total > 0) {
        int cap = total > 2000 ? 2000 : total;
        g_qbuf = malloc((size_t)cap * sizeof(int));
        if (g_qbuf) {
            int got = engine_get_queue(g_qbuf, cap, &g_qbuf_cur);
            g_qbuf_n = got < cap ? got : cap;
        }
    }
    queue_sel = (g_qbuf_cur >= 0 && g_qbuf_cur < g_qbuf_n) ? g_qbuf_cur : 0;
    queue_top = queue_sel > 4 ? queue_sel - 4 : 0;
    if (g_qbuf_n > 9 && queue_top > g_qbuf_n - 9) queue_top = g_qbuf_n - 9;
    if (queue_top < 0) queue_top = 0;
    queue_open = 1;
}

static void queue_press(int bt) {
    int vis = 9;
    switch (bt) {
    case BT_UP:   if (g_qbuf_n > 0) queue_sel = queue_sel > 0 ? queue_sel - 1 : g_qbuf_n - 1; break;
    case BT_DOWN: if (g_qbuf_n > 0) queue_sel = queue_sel < g_qbuf_n - 1 ? queue_sel + 1 : 0; break;
    case BT_L1:   queue_sel -= vis; if (queue_sel < 0) queue_sel = 0; break;
    case BT_R1:   queue_sel += vis; if (queue_sel >= g_qbuf_n) queue_sel = g_qbuf_n > 0 ? g_qbuf_n - 1 : 0; break;
    case BT_B: case BT_MENU: queue_open = 0; break;
    case BT_A:
        if (g_qbuf_n > 0 && queue_sel >= 0 && queue_sel < g_qbuf_n) {
            pending_song = g_qbuf[queue_sel];
            engine_jump_queue(queue_sel);
            queue_open = 0;
            sub_open = 0;
            menu_open = 0;
            scr = SCR_NOW;
        }
        break;
    }
    if (queue_sel < queue_top) queue_top = queue_sel;
    if (queue_sel >= queue_top + vis) queue_top = queue_sel - vis + 1;
}

static void open_usb_dac_detail(void) {
    usbaudio_link_poll(SDL_GetTicks(), 0, 1, NULL);
    if (usbaudio_link_get_dac_detail(&g_dac_detail) != 0) {
        ui_toast(TR("当前未接入外部 USB DAC", "No USB DAC connected"));
        return;
    }
    g_dac_detail_scroll = 0;
    scr = SCR_USB_DAC_DETAIL;
}

static void step_usb_audio_option(int opt, int d) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    char msg[96];
    switch (opt) {
    case 0: open_usb_dac_detail(); break;
    case 1:
        g_usb_cfg.enabled = !g_usb_cfg.enabled;
        settings_save();
        apply_usb_audio_route(0);
        sync_builtin_eq_bypass();
        ui_toast(g_usb_cfg.enabled ? TR("USB 音频联动已开启", "USB Audio Link Enabled")
                                   : TR("USB 音频联动已关闭 (回退 44.1kHz S16)", "USB Audio Link Disabled"));
        break;
    case 2:
        g_usb_cfg.hi_res_32bit = !g_usb_cfg.hi_res_32bit;
        settings_save();
        if (g_usb_cfg.enabled && ust.connected) apply_usb_audio_route(0);
        ui_toast(g_usb_cfg.hi_res_32bit ? TR("高位深管线: 32-bit 浮点直通", "Pipeline: 32-bit Float")
                                        : TR("高位深管线: 标准 16-bit", "Pipeline: Standard 16-bit"));
        break;
    case 3:
        g_usb_cfg.native_rate = !g_usb_cfg.native_rate;
        settings_save();
        if (g_usb_cfg.enabled && ust.connected) apply_usb_audio_route(0);
        ui_toast(g_usb_cfg.native_rate ? TR("采样率策略: 原生自适应直通", "Sample Rate: Native Adaptive")
                                       : TR("采样率策略: 固定 44.1 kHz", "Sample Rate: Fixed 44.1 kHz"));
        break;
    case 4:
        g_usb_cfg.hotplug_mode = (g_usb_cfg.hotplug_mode + d + USB_HOTPLUG_MODE_COUNT) % USB_HOTPLUG_MODE_COUNT;
        settings_save();
        snprintf(msg, sizeof(msg), TR("热插拔响应: %s", "Hotplug: %s"), usbaudio_link_hotplug_mode_label(g_usb_cfg.hotplug_mode));
        ui_toast(msg);
        break;
    case 5:
        if (usbaudio_link_set_eq_enabled(!ust.eq_enabled) == 0) {
            sync_builtin_eq_bypass();
            ui_toast(!ust.eq_enabled ? TR("USB 全局 EQ 已开启", "USB Global EQ On")
                                     : TR("USB 全局 EQ 已旁路", "USB Global EQ Bypassed"));
        }
        break;
    case 6: {
        int n = usbaudio_link_preset_count();
        if (n > 0) {
            int next = (ust.active_preset_idx + d + n) % n;
            if (usbaudio_link_select_preset(next) == 0) {
                snprintf(msg, sizeof(msg), TR("EQ 预设: %s", "EQ Preset: %s"), usbaudio_link_preset_name(next));
                ui_toast(msg);
            }
        }
        break;
    }
    case 7:
        g_usb_cfg.dim_eq_preset = (g_usb_cfg.dim_eq_preset + d + USB_DIM_EQ_COUNT) % USB_DIM_EQ_COUNT;
        settings_save();
        snprintf(msg, sizeof(msg), TR("暗夜自动切 EQ: %s", "Dim Auto EQ: %s"), usbaudio_link_dim_eq_label(g_usb_cfg.dim_eq_preset));
        ui_toast(msg);
        break;
    case 8:
        g_usb_cfg.auto_bypass_builtin_eq = !g_usb_cfg.auto_bypass_builtin_eq;
        settings_save();
        sync_builtin_eq_bypass();
        ui_toast(g_usb_cfg.auto_bypass_builtin_eq
                 ? TR("已开启: USB EQ 运行时自动旁路内置 EQ", "Auto-bypass built-in EQ when USB EQ active")
                 : TR("已关闭: 允许两套 EQ 同时叠加", "Dual EQ stacking allowed"));
        break;
    }
}

static void usb_audio_press(int bt) {
    switch (bt) {
    case BT_UP:   g_usb_sel = (g_usb_sel + USB_OPT_COUNT - 1) % USB_OPT_COUNT; break;
    case BT_DOWN: g_usb_sel = (g_usb_sel + 1) % USB_OPT_COUNT; break;
    case BT_LEFT:
        if (g_usb_sel > 0 && usbaudio_link_daemon_alive()) step_usb_audio_option(g_usb_sel, -1);
        break;
    case BT_RIGHT:
        if (g_usb_sel > 0 && usbaudio_link_daemon_alive()) step_usb_audio_option(g_usb_sel, 1);
        break;
    case BT_A:
        if (!usbaudio_link_daemon_alive()) {
            if (!g_usb_launching) {
                g_usb_launching = 1;
                g_usb_launch_enter_scr = 0;
                usbaudio_link_launch_daemon_async();
                ui_toast(TR("正在后台启动 UsbAudio 服务...", "Starting UsbAudio daemon..."));
            }
        } else {
            step_usb_audio_option(g_usb_sel, 1);
        }
        break;
    case BT_B:
        scr = (g_usb_prev_scr == SCR_USB_AUDIO || g_usb_prev_scr == SCR_USB_DAC_DETAIL) ? SCR_GRID : g_usb_prev_scr;
        break;
    }
}

static void usb_dac_detail_press(int bt) {
    int max_scroll = g_dac_detail.num_altsets > 4 ? g_dac_detail.num_altsets - 4 : 0;
    switch (bt) {
    case BT_UP:   if (g_dac_detail_scroll > 0) g_dac_detail_scroll--; break;
    case BT_DOWN: if (g_dac_detail_scroll < max_scroll) g_dac_detail_scroll++; break;
    case BT_A:
        usbaudio_link_poll(SDL_GetTicks(), 0, 1, NULL);
        if (usbaudio_link_get_dac_detail(&g_dac_detail) == 0) ui_toast(TR("已刷新 DAC 硬件状态", "DAC status refreshed"));
        else { ui_toast(TR("USB DAC 已断开", "USB DAC disconnected")); scr = SCR_USB_AUDIO; }
        break;
    case BT_B: scr = SCR_USB_AUDIO; break;
    }
}

static void resume_save(void);
static void cleanup(void);

static void poweroff_modal_press(int bt) {
    switch (bt) {
    case BT_UP: case BT_DOWN: case BT_LEFT: case BT_RIGHT:
        g_poweroff_sel = 1 - g_poweroff_sel;
        break;
    case BT_B: case BT_MENU:
        g_poweroff_modal = 0;
        break;
    case BT_A:
        if (g_poweroff_sel == 0) {
            g_poweroff_modal = 0;
        } else {
            g_poweroff_modal = 0;
            resume_save();
            settings_save();
            cleanup();
            platform_poweroff();
            want_quit = 1;
        }
        break;
    }
}

static void resume_playback(void);
static void menu_step_item(int id, int d, int is_a) {
    char msg[128];
    switch (id) {
    case M_RESUME: if (is_a) menu_open = 0; break;
    case M_RESUME_LAST: if (is_a) { menu_open = 0; resume_playback(); } break;
    case M_BG:     if (is_a) enter_bg(); break;
    case M_QUEUE:  if (is_a) queue_open_modal(); break;
    case M_SLEEP: {
        int next = (g_sleep_mode + (d >= 0 ? 1 : SLEEP_COUNT - 1)) % SLEEP_COUNT;
        sleep_set_mode(next);
        snprintf(msg, sizeof(msg), TR("睡眠定时: %s", "Sleep Timer: %s"), sleep_mode_label(next));
        ui_toast(msg);
        break;
    }
    case M_FAV:
        if (is_a && menu_target_song >= 0) {
            fav_toggle_song(menu_target_song);
        }
        break;
    case M_LYRICS:
        g_lrc_view = !g_lrc_view;
        settings_save();
        ui_toast(g_lrc_view ? TR("已开启歌词显示", "Lyrics View On") : TR("已关闭歌词显示", "Lyrics View Off"));
        break;
    case M_LRC_OFFSET: {
        g_lrc_offset += (d >= 0) ? 0.5f : -0.5f;
        if (g_lrc_offset < -15.0f) g_lrc_offset = -15.0f;
        if (g_lrc_offset > 15.0f) g_lrc_offset = 15.0f;
        snprintf(msg, sizeof(msg), TR("歌词偏移: %+.1f 秒", "Lyrics Offset: %+.1fs"), g_lrc_offset);
        ui_toast(msg);
        break;
    }
    case M_RG: {
        int next = ((int)engine_get_replaygain_mode() + (d >= 0 ? 1 : RG_COUNT - 1)) % RG_COUNT;
        engine_set_replaygain_mode((ReplayGainMode)next);
        settings_save();
        const char *rgl = (next == RG_TRACK) ? TR("单曲", "Track") : (next == RG_ALBUM ? TR("专辑", "Album") : TR("关闭", "Off"));
        snprintf(msg, sizeof(msg), TR("响度均衡 (ReplayGain): %s", "ReplayGain: %s"), rgl);
        ui_toast(msg);
        break;
    }
    case M_SORT: {
        int next = ((int)browse_get_sort() + (d >= 0 ? 1 : SORT_MODE_COUNT - 1)) % SORT_MODE_COUNT;
        browse_set_sort((BrowseSortMode)next);
        browse_apply_sort();
        vd = 0;
        reset_roots();
        vs[0] = saved_root[tab];
        settings_save();
        snprintf(msg, sizeof(msg), TR("曲库排序: %s", "Sort By: %s"), browse_sort_label((BrowseSortMode)next));
        ui_toast(msg);
        break;
    }
    case M_EQ:
        if (is_a) { eq_ret_scr = scr; menu_open = 0; sub_open = 0; scr = SCR_EQ; }
        break;
    case M_TAGS:
        if (is_a && menu_target_song >= 0) { menu_open = 0; sub_open = 0; tags_open_song(menu_target_song); }
        break;
    case M_ADDPL:  if (is_a && menu_target_song >= 0) { pick_open = 1; pick_sel = 0; pick_top = 0; } break;
    case M_SEARCH: if (is_a) { menu_open = 0; sub_open = 0; scr = SCR_SEARCH; sfocus = 0; } break;
    case M_RESCAN: if (is_a) { menu_open = 0; sub_open = 0; rescan_library(); } break;
    case M_SUB_AUDIO:
        if (is_a) { sub_open = 1; sub_sel = 0; sub_build_items(1); }
        break;
    case M_SUB_HW:
        if (is_a) { sub_open = 2; sub_sel = 0; sub_build_items(2); }
        break;
    case M_CONTROLS:
        if (is_a) { controls_open = 1; controls_scroll = 0; }
        break;
    case M_USB_MTP: if (is_a) usb_toggle(); break;
    case M_THEME:
        if (is_a) { theme_open = 1; theme_sel = theme_orig = theme_cur; theme_top = theme_sel > 7 ? theme_sel - 7 : 0; }
        break;
    case M_LANG:
        g_ui_lang = (UiLang)((g_ui_lang + (d >= 0 ? 1 : LANG_COUNT - 1)) % LANG_COUNT);
        settings_save();
        ui_toast(g_ui_lang == LANG_ZH ? "已切换为简体中文" : "Switched to English");
        break;
    case M_KEEP_AWAKE:
        g_keep_awake_cfg = !g_keep_awake_cfg;
        platform_keep_awake_set(g_keep_awake_cfg);
        settings_save();
        ui_toast(g_keep_awake_cfg
                 ? TR("防休眠接管已开启 (短按电源黑屏 / 长按关机)", "Keep-Awake On (Power: Short=ScreenOff, Long=PowerOff)")
                 : TR("防休眠接管已关闭 (恢复原厂电源键休眠)", "Keep-Awake Off (Stock sleep restored)"));
        break;
    case M_ECO: {
        int next = ((int)platform_eco_get_mode() + d + ECO_MODE_COUNT) % ECO_MODE_COUNT;
        platform_eco_set_mode((EcoMode)next);
        settings_save();
        snprintf(msg, sizeof(msg), TR("息屏省电: %s", "Screen-Off Eco: %s"), platform_eco_mode_label((EcoMode)next));
        ui_toast(msg);
        break;
    }
    case M_CPU: {
        int next = ((int)platform_cpu_get_mode() + d + CPU_MODE_COUNT) % CPU_MODE_COUNT;
        platform_cpu_set_mode((CpuMode)next);
        settings_save();
        int mhz = platform_cpu_applied_mhz();
        if (mhz > 0) snprintf(msg, sizeof(msg), TR("亮屏 CPU: %s (%dMHz)", "CPU Mode: %s (%dMHz)"), platform_cpu_mode_label((CpuMode)next), mhz);
        else snprintf(msg, sizeof(msg), TR("亮屏 CPU: %s", "CPU Mode: %s"), platform_cpu_mode_label((CpuMode)next));
        ui_toast(msg);
        break;
    }
    case M_LED: {
        int next = ((int)platform_led_get_mode() + d + LED_MODE_COUNT) % LED_MODE_COUNT;
        platform_led_set_mode((LedMode)next);
        engine_set_vu_enabled(next == LED_MODE_VU);
        settings_save();
        snprintf(msg, sizeof(msg), TR("氛围灯光: %s", "LED Mode: %s"), platform_led_mode_label((LedMode)next));
        ui_toast(msg);
        break;
    }
    case M_DIM: {
        int next = !platform_is_dim_mode();
        set_dim_mode_with_eq(next);
        if (next) { menu_open = 0; sub_open = 0; }
        ui_toast(next ? TR("暗夜模式已开启 (双击 A 暂停 / B 退出)", "Dim Mode On (2xA Pause / B Exit)")
                      : TR("暗夜模式已关闭", "Dim Mode Off"));
        break;
    }
    case M_USB_AUDIO:
        if (is_a) {
            if (!usbaudio_link_daemon_alive()) {
                if (!g_usb_launching) {
                    g_usb_launching = 1;
                    g_usb_launch_enter_scr = 1;
                    g_usb_prev_scr = scr;
                    usbaudio_link_launch_daemon_async();
                    ui_toast(TR("正在后台启动 UsbAudio 服务...", "Starting UsbAudio daemon..."));
                }
                menu_open = 0; sub_open = 0;
                break;
            }
            menu_open = 0; sub_open = 0;
            g_usb_prev_scr = scr;
            g_usb_sel = 0;
            scr = SCR_USB_AUDIO;
        }
        break;
    case M_QUIT:
        if (is_a) want_quit = 1;
        break;
    }
}

static int menu_item_is_adjustable(int id) {
    return id == M_LANG || id == M_KEEP_AWAKE || id == M_ECO || id == M_CPU || id == M_LED || id == M_DIM ||
           id == M_SLEEP || id == M_LYRICS || id == M_LRC_OFFSET || id == M_RG || id == M_SORT;
}

static void controls_press(int bt) {
    int total_rows = 0;
    controls_guide_rows(&total_rows);
    int vis = 10;
    int max_sc = total_rows > vis ? total_rows - vis : 0;
    switch (bt) {
    case BT_UP:   if (controls_scroll > 0) controls_scroll--; break;
    case BT_DOWN: if (controls_scroll < max_sc) controls_scroll++; break;
    case BT_L1: case BT_LEFT:
        controls_scroll -= 5;
        if (controls_scroll < 0) controls_scroll = 0;
        break;
    case BT_R1: case BT_RIGHT:
        controls_scroll += 5;
        if (controls_scroll > max_sc) controls_scroll = max_sc;
        break;
    case BT_A: case BT_B:
        controls_open = 0;
        break;
    case BT_MENU:
        controls_open = 0;
        sub_open = 0;
        menu_open = 0;
        break;
    }
}

static void sub_press(int bt) {
    sub_build_items(sub_open);
    if (sub_n <= 0) { sub_open = 0; return; }
    if (sub_sel >= sub_n) sub_sel = sub_n - 1;
    int id = sub_ids[sub_sel];
    switch (bt) {
    case BT_UP:   sub_sel = sub_sel > 0 ? sub_sel - 1 : sub_n - 1; break;
    case BT_DOWN: sub_sel = sub_sel < sub_n - 1 ? sub_sel + 1 : 0; break;
    case BT_LEFT: case BT_RIGHT:
        if (menu_item_is_adjustable(id)) {
            menu_step_item(id, bt == BT_RIGHT ? 1 : -1, 0);
        }
        break;
    case BT_A:
        menu_step_item(id, 1, 1);
        break;
    case BT_B:
        sub_open = 0;
        break;
    case BT_MENU:
        sub_open = 0;
        menu_open = 0;
        break;
    }
}

static void menu_press(int bt) {
    int cnt = (menu_col == 0) ? menu_l_n : menu_r_n;
    const int *ids = (menu_col == 0) ? menu_l_ids : menu_r_ids;
    if (menu_sel >= cnt) menu_sel = cnt - 1;
    switch (bt) {
    case BT_UP:   menu_sel = menu_sel > 0 ? menu_sel - 1 : cnt - 1; break;
    case BT_DOWN: menu_sel = menu_sel < cnt - 1 ? menu_sel + 1 : 0; break;
    case BT_L1: case BT_R1:
        menu_col = 1 - menu_col;
        cnt = (menu_col == 0) ? menu_l_n : menu_r_n;
        if (menu_sel >= cnt) menu_sel = cnt - 1;
        break;
    case BT_LEFT: case BT_RIGHT: {
        int id = ids[menu_sel];
        if (menu_item_is_adjustable(id)) {
            menu_step_item(id, bt == BT_RIGHT ? 1 : -1, 0);
        } else {
            menu_col = 1 - menu_col;
            cnt = (menu_col == 0) ? menu_l_n : menu_r_n;
            if (menu_sel >= cnt) menu_sel = cnt - 1;
        }
        break;
    }
    case BT_B: case BT_MENU: menu_open = 0; sub_open = 0; controls_open = 0; break;
    case BT_A:
        menu_step_item(ids[menu_sel], 1, 1);
        break;
    }
}

/* Play an album from track `startpos`; the queue then continues through the rest of the
   library (next albums...), and shuffle draws from the whole library. */
static void play_album_seek(int a, int startpos, double seek) {
    if (g_nalbums <= 0 || g_nsongs <= 0 || a < 0 || a >= g_nalbums) return;
    if (g_albums[a].n <= 0) return;
    if (startpos < 0 || startpos >= g_albums[a].n) startpos = 0;
    int *q = malloc((size_t)g_nsongs * sizeof(int));
    if (!q) return;
    int k = 0;
    for (int t = 0; t < g_nalbums; t++) {
        Album *A = &g_albums[(a + t) % g_nalbums];
        for (int j = 0; j < A->n; j++) q[k++] = A->songs[j];
    }
    pending_song = g_albums[a].songs[startpos];
    engine_start_queue_seek(q, k, startpos, seek);
    free(q);
    q_kind = 2; rs_valid = 0;
    scr = SCR_NOW;
}
static void play_album(int a, int startpos) { play_album_seek(a, startpos, 0.0); }

/* Resume what was playing when the Brick was switched off (Y on the browse screens, before playing anything else). */
static void resume_playback(void) {
    if (g_nsongs <= 0) return;
    int song = browse_find_song_by_path(rs_path);
    rs_valid = 0;
    if (song < 0) return;
    engine_set_modes(rs_shuffle, rs_repeat);
    pending_song = song;
    if (rs_kind == 4 && rs_pl_name[0]) {
        for (int pi = 0; pi < npl; pi++) {
            if (!strcmp(pls[pi].name, rs_pl_name)) {
                plv_rebuild(pi);
                if (plv_n > 0) {
                    int p = 0;
                    for (int j = 0; j < plv_n; j++) if (plv_song[j] == song) { p = j; break; }
                    engine_start_queue_seek(plv_song, plv_n, p, rs_pos);
                    q_kind = 4;
                    snprintf(q_pl_name, sizeof(q_pl_name), "%s", pls[pi].name);
                    scr = SCR_NOW;
                    return;
                }
            }
        }
    }
    if (rs_kind == 5) {
        int *dir_songs = NULL;
        int dn = browse_collect_dir_songs(music_root, rs_folder_dir, &dir_songs);
        if (dn > 0 && dir_songs) {
            int p = 0;
            for (int j = 0; j < dn; j++) if (dir_songs[j] == song) { p = j; break; }
            engine_start_queue_seek(dir_songs, dn, p, rs_pos);
            free(dir_songs);
            q_kind = 5;
            snprintf(q_folder_dir, sizeof(q_folder_dir), "%s", rs_folder_dir);
            scr = SCR_NOW;
            return;
        }
        free(dir_songs);
    }
    if (rs_kind == 2) {
        for (int a = 0; a < g_nalbums; a++) for (int t = 0; t < g_albums[a].n; t++)
            if (g_albums[a].songs[t] == song) { play_album_seek(a, t, rs_pos); return; }
    }
    if (rs_kind == 3) { engine_start_queue_seek(NULL, 0, song, rs_pos); q_kind = 3; }
    else {
        int p = 0; while (p < g_nsongs && g_sorted[p] != song) p++;
        engine_start_queue_seek(g_sorted, g_nsongs, p < g_nsongs ? p : 0, rs_pos); q_kind = 1;
    }
    scr = SCR_NOW;
}
static void push_view(int kind, int param) {
    if (vd >= 7) return;
    loader_clear_thumbs();
    vd++; vs[vd] = (View){ kind, param, 0, 0 };
}
static void switch_tab(int d) {
    loader_clear_thumbs();
    saved_root[tab] = vs[0];
    tab = (tab + d + NTABS) % NTABS;
    vs[0] = saved_root[tab];
}
static int pl_confirm = -1;
static void pl_press(int bt) {                               /* the Playlists tab: row 0 = + New Playlist */
    View *v = &vs[0]; int n = npl + 1, conf = pl_confirm; pl_confirm = -1;
    switch (bt) {
    case BT_L1:   switch_tab(-1); break;
    case BT_R1:   switch_tab(1); break;
    case BT_UP:   v->sel = v->sel > 0 ? v->sel - 1 : n - 1; break;
    case BT_DOWN: v->sel = v->sel < n - 1 ? v->sel + 1 : 0; break;
    case BT_LEFT: v->sel -= 6; if (v->sel < 0) v->sel = 0; break;
    case BT_RIGHT: v->sel += 6; if (v->sel >= n) v->sel = n - 1; break;
    case BT_A:
        if (v->sel == 0) plname_open(-1, SCR_GRID);
        else { plv_rebuild(v->sel - 1); push_view(VK_PL_SONGS, v->sel - 1); }
        break;
    case BT_X:
        if (v->sel > 0) {
            if (conf == v->sel) { pl_delete(v->sel - 1); pl_save(); if (v->sel > npl) v->sel = npl; ui_toast(TR("歌单已删除", "Playlist deleted")); }
            else { pl_confirm = v->sel; ui_toast(TR("再按一次 X 确认删除此歌单", "Press X again to delete this playlist")); }
        }
        break;
    case BT_Y: if (sn.valid || pending_song >= 0) scr = SCR_NOW; else if (rs_valid) resume_playback(); break;
    case BT_START:
        if (g_nsongs > 0) { pending_song = engine_shuffle_queue(NULL, 0); q_kind = 3; rs_valid = 0; scr = SCR_NOW; }
        break;
    }
}

/* U6: Quick letter / bucket jump on L2/R2 in Albums / Artists / Songs / Folders */
static void browse_jump_letter(View *v, int n, int dir) {
    if (n <= 1) return;
    const char *cur_name = "";
    if (v->kind == VK_ALBUMS) cur_name = g_albums[v->sel].name;
    else if (v->kind == VK_ARTISTS) cur_name = g_artists[v->sel].name;
    else if (v->kind == VK_SONGS) cur_name = g_songs[g_sorted[v->sel]].title;
    else if (v->kind == VK_FOLDERS && v->sel < g_nfent) cur_name = g_fent[v->sel].name;
    else return;

    char cur_b = browse_letter_bucket(cur_name);
    int target = -1;
    if (dir > 0) {
        for (int i = v->sel + 1; i < n; i++) {
            const char *nm = (v->kind == VK_ALBUMS) ? g_albums[i].name
                           : (v->kind == VK_ARTISTS) ? g_artists[i].name
                           : (v->kind == VK_SONGS) ? g_songs[g_sorted[i]].title : g_fent[i].name;
            if (browse_letter_bucket(nm) != cur_b) { target = i; break; }
        }
        if (target < 0) target = 0;
    } else {
        int i = v->sel - 1;
        char prev_b = cur_b;
        while (i >= 0) {
            const char *nm = (v->kind == VK_ALBUMS) ? g_albums[i].name
                           : (v->kind == VK_ARTISTS) ? g_artists[i].name
                           : (v->kind == VK_SONGS) ? g_songs[g_sorted[i]].title : g_fent[i].name;
            char b = browse_letter_bucket(nm);
            if (b != cur_b) { prev_b = b; break; }
            i--;
        }
        if (i < 0) {
            target = n - 1;
        } else {
            while (i > 0) {
                const char *nm = (v->kind == VK_ALBUMS) ? g_albums[i - 1].name
                               : (v->kind == VK_ARTISTS) ? g_artists[i - 1].name
                               : (v->kind == VK_SONGS) ? g_songs[g_sorted[i - 1]].title : g_fent[i - 1].name;
                if (browse_letter_bucket(nm) != prev_b) break;
                i--;
            }
            target = i;
        }
    }
    if (target >= 0 && target < n) {
        v->sel = target;
        const char *nm = (v->kind == VK_ALBUMS) ? g_albums[target].name
                       : (v->kind == VK_ARTISTS) ? g_artists[target].name
                       : (v->kind == VK_SONGS) ? g_songs[g_sorted[target]].title : g_fent[target].name;
        char b = browse_letter_bucket(nm);
        if (b == '*') snprintf(g_jump_char, sizeof(g_jump_char), "%s", TR("中", "CJK"));
        else { g_jump_char[0] = b; g_jump_char[1] = '\0'; }
        g_jump_t = SDL_GetTicks() | 1u;
    }
}

static void browse_press(int bt) {
    View *v = &vs[vd];
    int n = view_n(v), grid = is_grid(v->kind);
    if (v->kind == VK_DOWNLOAD) { dl_press(bt); return; }
    if (v->kind == VK_PLAYLISTS) { pl_press(bt); return; }
    if (n <= 0 && bt != BT_B && bt != BT_L1 && bt != BT_R1) return;
    int lvis_cur = browse_visible_rows();
    switch (bt) {
    case BT_LEFT:  if (grid) { if (v->sel > 0) v->sel--; } else { loader_clear_thumbs(); v->sel -= lvis_cur; if (v->sel < 0) v->sel = 0; } break;
    case BT_RIGHT: if (grid) { if (v->sel < n - 1) v->sel++; } else { loader_clear_thumbs(); v->sel += lvis_cur; if (v->sel >= n) v->sel = n - 1; } break;
    case BT_UP:    if (grid) { if (v->sel >= g_cols) v->sel -= g_cols; } else if (v->sel > 0) v->sel--; break;
    case BT_DOWN:  if (grid) v->sel = v->sel + g_cols < n ? v->sel + g_cols : n - 1;
                   else if (v->sel < n - 1) v->sel++;
                   break;
    case BT_L1: case BT_R1: {
        int d = bt == BT_R1 ? 1 : -1;
        if (vd == 0) switch_tab(d);
        else { loader_clear_thumbs(); v->sel += d * (grid ? g_cols * g_vis : lvis_cur); if (v->sel < 0) v->sel = 0; if (v->sel >= n) v->sel = n - 1; }
        break; }
    case BT_L2: loader_clear_thumbs(); browse_jump_letter(v, n, -1); break;
    case BT_R2: loader_clear_thumbs(); browse_jump_letter(v, n, 1); break;
    case BT_B: if (vd > 0) { loader_clear_thumbs(); vd--; } break;
    case BT_A:
        switch (v->kind) {
        case VK_ALBUMS: case VK_ARTIST_ALBUMS: push_view(VK_ALBUM_SONGS, album_of(v, v->sel)); break;
        case VK_ARTISTS: push_view(VK_ARTIST_ALBUMS, v->sel); break;
        case VK_SONGS: pending_song = g_sorted[v->sel]; engine_start_queue(g_sorted, g_nsongs, v->sel); q_kind = 1; rs_valid = 0; scr = SCR_NOW; break;
        case VK_ALBUM_SONGS: play_album(v->param, v->sel); break;
        case VK_PL_SONGS:
            pending_song = plv_song[v->sel];
            engine_start_queue(plv_song, plv_n, v->sel);
            q_kind = 4;
            if (v->param >= 0 && v->param < npl) snprintf(q_pl_name, sizeof(q_pl_name), "%s", pls[v->param].name);
            rs_valid = 0; scr = SCR_NOW;
            break;
        case VK_FOLDERS:
            folder_ensure_loaded(g_dir_stack[vd]);
            if (v->sel >= 0 && v->sel < g_nfent) {
                if (g_fent[v->sel].is_dir) {
                    if (vd < 7) {
                        char next_dir[512];
                        snprintf(next_dir, sizeof(next_dir), "%s", g_fent[v->sel].rel_path);
                        push_view(VK_FOLDERS, 0);
                        snprintf(g_dir_stack[vd], sizeof(g_dir_stack[vd]), "%s", next_dir);
                    }
                } else {
                    int *dir_songs = NULL;
                    int dn = browse_collect_dir_songs(music_root, g_dir_stack[vd], &dir_songs);
                    if (dn > 0 && dir_songs) {
                        int tgt = g_fent[v->sel].song_idx, start_i = 0;
                        for (int k = 0; k < dn; k++) if (dir_songs[k] == tgt) { start_i = k; break; }
                        pending_song = tgt;
                        engine_start_queue(dir_songs, dn, start_i);
                        free(dir_songs);
                        q_kind = 5; snprintf(q_folder_dir, sizeof(q_folder_dir), "%s", g_dir_stack[vd]); rs_valid = 0; scr = SCR_NOW;
                    }
                }
            }
            break;
        }
        break;
    case BT_START:
        if (v->kind == VK_PL_SONGS) {
            if (plv_n > 0) {
                pending_song = engine_shuffle_queue(plv_song, plv_n);
                q_kind = 4;
                if (v->param >= 0 && v->param < npl) snprintf(q_pl_name, sizeof(q_pl_name), "%s", pls[v->param].name);
                rs_valid = 0; scr = SCR_NOW;
            }
        } else if (v->kind == VK_FOLDERS) {
            int *dir_songs = NULL;
            int dn = browse_collect_dir_songs(music_root, g_dir_stack[vd], &dir_songs);
            if (dn > 0 && dir_songs) {
                pending_song = engine_shuffle_queue(dir_songs, dn);
                free(dir_songs);
                q_kind = 5; snprintf(q_folder_dir, sizeof(q_folder_dir), "%s", g_dir_stack[vd]); rs_valid = 0; scr = SCR_NOW;
            }
        } else if (g_nsongs > 0) {
            pending_song = engine_shuffle_queue(NULL, 0);
            q_kind = 3; rs_valid = 0; scr = SCR_NOW;
        }
        break;
    case BT_X:
        if (v->kind == VK_PL_SONGS) {
            pl_remove_at(v->param, plv_pi[v->sel]); pl_save(); plv_rebuild(v->param);
            if (v->sel >= plv_n && v->sel > 0) v->sel = plv_n - 1;
            ui_toast(TR("已从歌单移除", "Removed from the playlist"));
        } else engine_toggle_shuffle();
        break;
    case BT_Y: if (sn.valid || pending_song >= 0) scr = SCR_NOW; else if (rs_valid) resume_playback(); break;
    }
}
/* Opens the album that contains `song` in the Albums tab (as if you had drilled into it). */
static void open_album_of(int song) {
    for (int a = 0; a < g_nalbums; a++)
        for (int t = 0; t < g_albums[a].n; t++)
            if (g_albums[a].songs[t] == song) {
                saved_root[tab] = vs[0];
                tab = 0; vs[0] = saved_root[0];
                vs[0].kind = VK_ALBUMS; vs[0].sel = a;
                vd = 1; vs[1] = (View){ VK_ALBUM_SONGS, a, t, 0 };
                scr = SCR_GRID;
                return;
            }
}

static void now_press(int bt) {
    switch (bt) {
    case BT_A:     engine_toggle_pause(); break;
    case BT_B:     scr = SCR_GRID; break;
    case BT_L1:    seek_cancel(); engine_prev(); break;
    case BT_R1:    seek_cancel(); engine_next(); break;
    case BT_LEFT:  seek_queue_delta(-10.0); break;
    case BT_RIGHT: seek_queue_delta(10.0); break;
    case BT_X:     engine_toggle_shuffle(); break;
    case BT_Y:     engine_cycle_repeat(); break;
    case BT_START: if (sn.valid) open_album_of(sn.song); break;
    case BT_UP:
        g_lrc_view = !g_lrc_view;
        settings_save();
        if (g_lrc_view) {
            if (g_lrc.count <= 0)
                ui_toast(TR("\xE2\x86\x91 歌词视图 (当前曲目暂无歌词)", "Up: Lyrics View (No lyrics)"));
            else if (g_lrc.synced)
                ui_toast(TR("\xE2\x86\x91 同步歌词视图 (再按上键返回封面)", "Up: Synced Lyrics (Up for Cover)"));
            else
                ui_toast(TR("\xE2\x86\x91 歌词视图 (下键向下翻行)", "Up: Lyrics View (Down to Scroll)"));
        } else {
            ui_toast(TR("\xE2\x86\x91 封面信息视图", "Up: Cover Info View"));
        }
        break;
    case BT_DOWN:
        if (g_lrc_view && g_lrc.count > 0 && !g_lrc.synced) {
            char msg[64];
            g_lrc_scroll = (g_lrc_scroll + 1) % g_lrc.count;
            snprintf(msg, sizeof(msg), TR("\xE2\x86\x93 歌词翻行 (%d / %d)", "Down: Lyrics Line %d / %d"),
                     g_lrc_scroll + 1, g_lrc.count);
            ui_toast(msg);
        } else if (sn.valid) {
            fav_toggle_song(sn.song);
        } else {
            ui_toast(TR("\xE2\x86\x93 暂无可收藏曲目", "Down: No active track"));
        }
        break;
    case BT_L2:    vis_mode = (vis_mode + 3) % 4; settings_save(); break;
    case BT_R2:    vis_mode = (vis_mode + 1) % 4; settings_save(); break;
    }
}
static void press(int bt) {
    dirty = 1;
    g_now_active_ms = SDL_GetTicks();
    if (platform_is_screen_off()) { if (bt == BT_SELECT) wake(); return; }
    if (g_poweroff_modal) { poweroff_modal_press(bt); return; }
    if (platform_is_dim_mode()) {
        if (bt == BT_SELECT) { screen_off_enter(); return; }
        if (bt == BT_B || bt == BT_MENU || bt == BT_START) {
            g_dim_last_a_ms = 0;
            set_dim_mode_with_eq(0);
            ui_toast(TR("已退出暗屏模式", "Dim Mode Off"));
        } else if (bt == BT_A) {
            Uint32 now = SDL_GetTicks();
            if (g_dim_last_a_ms != 0 && (now - g_dim_last_a_ms) <= 450u) {
                g_dim_last_a_ms = 0;
                engine_toggle_pause();
                Snap s; engine_snapshot(&s);
                ui_toast(s.paused ? TR("已暂停", "Paused") : TR("继续播放", "Playing"));
            } else {
                g_dim_last_a_ms = now;
                ui_toast(TR("再按一次 A 暂停/继续 (START 退出暗屏)", "Press A again to pause/play (START exit dim)"));
            }
        }
        return;
    }
    if (menu_open) {
        if (theme_open) theme_press(bt);
        else if (pick_open) pick_press(bt);
        else if (queue_open) queue_press(bt);
        else if (controls_open) controls_press(bt);
        else if (sub_open) sub_press(bt);
        else menu_press(bt);
        return;
    }
    if (bt == BT_MENU && scr != SCR_USB_AUDIO && scr != SCR_USB_DAC_DETAIL) { open_menu(); return; }
    if (bt == BT_SELECT) { screen_off_enter(); return; }
    if (start_dim && bt == BT_START && (scr == SCR_NOW || (scr == SCR_GRID && !(vd == 0 && vs[0].kind == VK_DOWNLOAD && ds != DS_HOME)))) {
        set_dim_mode_with_eq(1);
        ui_toast(TR("已进入暗屏模式 (双击 A 暂停 / B 或 START 退出)", "Dim Mode On (2xA Pause / B or START Exit)"));
        return;
    }
    if (scr == SCR_GRID) browse_press(bt);
    else if (scr == SCR_SEARCH) search_press(bt);
    else if (scr == SCR_EQ) eq_press(bt);
    else if (scr == SCR_TAGS) tags_press(bt);
    else if (scr == SCR_PLNAME) plname_press(bt);
    else if (scr == SCR_USB_AUDIO) usb_audio_press(bt);
    else if (scr == SCR_USB_DAC_DETAIL) usb_dac_detail_press(bt);
    else now_press(bt);
}

/* ---------- hold-to-repeat for the d-pad ---------- */
static int held[4]; static Uint32 nextfire[4];
static void dir_press(int d) { if (!held[d]) { held[d] = 1; nextfire[d] = SDL_GetTicks() + 350; press(d); } }
static void dir_release(int d) { held[d] = 0; }
static int any_held(void) { return held[0] || held[1] || held[2] || held[3]; }

static void handle_cmd(int code) {
    switch (code) {
    case 1: engine_toggle_pause(); break;
    case 2: engine_set_pause(0); break;
    case 3: engine_set_pause(1); break;
    case 4: engine_next(); break;
    case 5: engine_prev(); break;
    case 6: leave_bg(); break;
    case 7: want_quit = 1; break;
    }
    dirty = 1;
}

static int sel_down = 0, sel_long_fired = 0;
static Uint32 sel_down_ms = 0;

static void process_event(SDL_Event *e) {
    static int hat_prev, ax_prev[2], trig[2];
    if (e->type == SDL_QUIT) { want_quit = 1; return; }
    if (e->type == ev_base) { handle_cmd(e->user.code); return; }
    if (bg) return;
    last_input = SDL_GetTicks();
    if (dbg) {
        FILE *f = fopen("input.log", "a");
        if (f) { fprintf(f, "type=0x%x btn=%d hat=%d axis=%d/%d key=%d\n", e->type, e->jbutton.button, e->jhat.value,
                         e->jaxis.axis, e->jaxis.value, e->key.keysym.sym); fclose(f); }
    }
    switch (e->type) {
    case SDL_KEYDOWN: {
        if (e->key.repeat) break;
        if (platform_is_screen_off()) { if (e->key.keysym.sym == SDLK_TAB) wake(); break; }
        int k = e->key.keysym.sym;
        if (k == SDLK_UP) dir_press(BT_UP); else if (k == SDLK_DOWN) dir_press(BT_DOWN);
        else if (k == SDLK_LEFT) dir_press(BT_LEFT); else if (k == SDLK_RIGHT) dir_press(BT_RIGHT);
        else if (k == SDLK_RETURN || k == SDLK_SPACE) press(BT_A);
        else if (k == SDLK_BACKSPACE) press(BT_B);
        else if (k == SDLK_ESCAPE || k == SDLK_AC_BACK || k == SDLK_m) press(BT_MENU);
        else if (k == SDLK_x) press(BT_X); else if (k == SDLK_y) press(BT_Y);
        else if (k == SDLK_l) press(BT_L1); else if (k == SDLK_r) press(BT_R1);
        else if (k == SDLK_PAGEUP) press(BT_L2); else if (k == SDLK_PAGEDOWN) press(BT_R2);
        else if (k == SDLK_s) press(BT_START);
        else if (k == SDLK_TAB) {
            if (!platform_is_dim_mode() && !g_poweroff_modal) {
                sel_down = 1; sel_long_fired = 0; sel_down_ms = SDL_GetTicks();
            } else press(BT_SELECT);
        }
        break; }
    case SDL_KEYUP: {
        int k = e->key.keysym.sym;
        if (k == SDLK_UP) dir_release(BT_UP); else if (k == SDLK_DOWN) dir_release(BT_DOWN);
        else if (k == SDLK_LEFT) dir_release(BT_LEFT); else if (k == SDLK_RIGHT) dir_release(BT_RIGHT);
        else if (k == SDLK_TAB) { if (sel_down && !sel_long_fired) press(BT_SELECT); sel_down = 0; }
        break; }
    case SDL_JOYBUTTONDOWN:
        if (platform_is_screen_off()) { if (jmap[BT_SELECT] == e->jbutton.button) wake(); break; }
        if (jmap[BT_SELECT] == e->jbutton.button && !platform_is_dim_mode() && !g_poweroff_modal) {
            sel_down = 1; sel_long_fired = 0; sel_down_ms = SDL_GetTicks();
            break;
        }
        for (int i = BT_A; i < BT_COUNT; i++) if (jmap[i] == e->jbutton.button) { press(i); break; }
        break;
    case SDL_JOYBUTTONUP:
        if (jmap[BT_SELECT] == e->jbutton.button) {
            if (sel_down && !sel_long_fired && !platform_is_screen_off()) press(BT_SELECT);
            sel_down = 0;
        }
        break;
    case SDL_JOYHATMOTION: {
        int v = e->jhat.value;
        if (platform_is_screen_off()) { hat_prev = v; break; }
        static const int bits[4] = { SDL_HAT_UP, SDL_HAT_DOWN, SDL_HAT_LEFT, SDL_HAT_RIGHT };
        for (int d = 0; d < 4; d++) {
            if ((v & bits[d]) && !(hat_prev & bits[d])) dir_press(d);
            if (!(v & bits[d]) && (hat_prev & bits[d])) dir_release(d);
        }
        hat_prev = v; break; }
    case SDL_JOYAXISMOTION: {
        int a = e->jaxis.axis;
        if (a == axis_l2 || a == axis_r2) {
            int *st = &trig[a == axis_r2], pr = e->jaxis.value > 16000;
            if (pr && !*st) { *st = 1; if (!platform_is_screen_off()) press(a == axis_l2 ? BT_L2 : BT_R2); }
            else if (!pr) *st = 0;
            break;
        }
        if (a > 1) break;
        int v = e->jaxis.value, s = v > 16000 ? 1 : v < -16000 ? -1 : 0;
        if (platform_is_screen_off()) { ax_prev[a] = s; break; }
        int neg = a == 0 ? BT_LEFT : BT_UP, pos = a == 0 ? BT_RIGHT : BT_DOWN;
        if (s != ax_prev[a]) {
            if (ax_prev[a] == -1) dir_release(neg);
            if (ax_prev[a] == 1) dir_release(pos);
            if (s == -1) dir_press(neg);
            if (s == 1) dir_press(pos);
            ax_prev[a] = s;
        }
        break; }
    }
}

/* ============================ control FIFO ============================ */
static volatile int bg_thr_quit = 0;
static pthread_t ctl_thr, hk_thr;
static int ctl_thr_ok = 0, hk_thr_ok = 0;

static void *ctl_main(void *a) {
    (void)a;
    int fd = open(CTL_PATH, O_RDWR | O_CLOEXEC);
    if (fd < 0) return NULL;
    char buf[256];
    while (!bg_thr_quit) {
        struct pollfd p = { fd, POLLIN, 0 };
        int pr = poll(&p, 1, 200);
        if (pr <= 0) continue;
        ssize_t n = read(fd, buf, sizeof buf - 1);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        buf[n] = 0;
        for (char *l = strtok(buf, "\r\n"); l; l = strtok(NULL, "\r\n")) {
            int code = !strcmp(l, "toggle") ? 1 : !strcmp(l, "play") ? 2 : !strcmp(l, "pause") ? 3 :
                       !strcmp(l, "next") ? 4 : !strcmp(l, "prev") ? 5 : !strcmp(l, "show") ? 6 :
                       !strcmp(l, "quit") ? 7 : 0;
            if (code && !bg_thr_quit) { SDL_Event ev; SDL_zero(ev); ev.type = ev_base; ev.user.code = code; SDL_PushEvent(&ev); }
        }
    }
    close(fd);
    return NULL;
}

static void alog(const char *fmt, ...) {            /* appends to audio.log in the app folder */
    if (!audio_log) return;
    struct stat st;
    if (stat("audio.log", &st) == 0 && st.st_size > 262144) {
        rename("audio.log", "audio.log.old");
    }
    FILE *f = fopen("audio.log", "a");
    if (!f) return;
    fprintf(f, "[%6u s] ", (unsigned)(SDL_GetTicks() / 1000));
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f); fclose(f);
}
static void cpu_state(char *out, size_t n) {
    char fq[32] = "?", gv[32] = "?"; FILE *f;
    if ((f = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "r"))) { if (fscanf(f, "%31s", fq) != 1) {} fclose(f); }
    if ((f = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", "r"))) { if (fscanf(f, "%31s", gv) != 1) {} fclose(f); }
    snprintf(out, n, "cpu0 %s kHz, governor %s", fq, gv);
}

/* ============================ LEDs (delegated to platform.c 23-slot stereo VU) ============================ */
static void led_tick(void) {
    float vl = 0.0f, vr = 0.0f;
    engine_get_vu(&vl, &vr);
    SDL_Color accent = {
        (Uint8)((int)gcol[0] & 255),
        (Uint8)((int)gcol[1] & 255),
        (Uint8)((int)gcol[2] & 255),
        255
    };
    int playing = sn.valid && !sn.paused && !sn.ended;
    platform_led_update(accent, vl, vr, playing, platform_is_dim_mode(), bat_pct, bat_chg, bg);
}

/* ---- resume.cfg ---- */
static void resume_save(void) {
    if (!sn.valid || sn.ended || sn.song < 0 || sn.song >= g_nsongs) return;
    FILE *f = fopen("resume.cfg.tmp", "w");
    if (!f) return;
    double pos = sn.dur > 0 && sn.elapsed > sn.dur - 3.0 ? 0.0 : sn.elapsed;      /* nearly finished: start that song over */
    fprintf(f, "kind=%d\nshuffle=%d\nrepeat=%d\npos=%.1f\npath=%s\nplaylist=%s\nfolder=%s\n",
            q_kind ? q_kind : 1, sn.shuffle, sn.repeat, pos, g_songs[sn.song].path,
            (q_kind == 4) ? q_pl_name : "",
            (q_kind == 5) ? q_folder_dir : "");
    fclose(f);
    rename("resume.cfg.tmp", "resume.cfg");
}
static void resume_load(void) {
    FILE *f = fopen("resume.cfg", "r");
    if (!f) return;
    char line[600]; int got = 0;
    rs_pl_name[0] = '\0';
    rs_folder_dir[0] = '\0';
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "kind=", 5)) rs_kind = atoi(line + 5);
        else if (!strncmp(line, "shuffle=", 8)) rs_shuffle = atoi(line + 8);
        else if (!strncmp(line, "repeat=", 7)) rs_repeat = atoi(line + 7);
        else if (!strncmp(line, "pos=", 4)) rs_pos = atof(line + 4);
        else if (!strncmp(line, "playlist=", 9)) snprintf(rs_pl_name, sizeof rs_pl_name, "%s", line + 9);
        else if (!strncmp(line, "folder=", 7)) snprintf(rs_folder_dir, sizeof rs_folder_dir, "%s", line + 7);
        else if (!strncmp(line, "path=", 5)) { snprintf(rs_path, sizeof rs_path, "%s", line + 5); got = 1; }
    }
    fclose(f);
    rs_valid = got;
}
static void resume_tick(void) {                       /* save on song/pause changes, and every 45s while playing to reduce flash wear */
    static Uint32 last_ms; static int last_song = -1, last_paused = -1; static double last_pos = -100;
    if (!sn.valid) return;
    Uint32 now = SDL_GetTicks();
    int forced = sn.song != last_song || sn.paused != last_paused;
    if (!forced && (now - last_ms < 45000u || fabs(sn.elapsed - last_pos) < 1.0)) return;
    last_ms = now; last_song = sn.song; last_paused = sn.paused; last_pos = sn.elapsed;
    resume_save();
}

static void on_sig(int s) { (void)s; want_quit = 1; }

static void on_crash_sig(int sig) {
    char buf[48] = "[VIBE] FATAL SIGNAL ";
    int n = 20;
    if (sig >= 10) buf[n++] = (char)('0' + (sig / 10) % 10);
    buf[n++] = (char)('0' + (sig % 10));
    buf[n++] = '\n';
    if (write(2, buf, (size_t)n) < 0) {}
    _exit(128 + sig);
}

static void scan_cb(int n) {
    static Uint32 last_ms = 0;
    Uint32 now = SDL_GetTicks();
    if (last_ms && now - last_ms < 120u) return;
    last_ms = now | 1;
    SDL_PumpEvents();
    SDL_SetRenderDrawColor(ren, 18, 18, 22, 255); SDL_RenderClear(ren);
    char b[64]; snprintf(b, sizeof b, TR("正在扫描曲库... %d", "Scanning library... %d"), n);
    draw_text(F_L, b, W / 2, H / 2 - S(20), 0, 1, WHITE);
    SDL_RenderPresent(ren);
}

/* ---------- hotkey thread: reads the controller's /dev/input/js0 without grabbing it ---------- */
struct jsev { uint32_t time; int16_t value; uint8_t type, number; };

static void osd_toast(const char *text) {
    if (!toast_on || !text) return;
    char clean[80]; size_t n = 0;
    for (const char *p = text; *p && n < 60; p++) {
        if (*p == '\n' || *p == '\r') continue;
        clean[n++] = *p;
    }
    if (n > 0 && (((unsigned char)clean[n - 1]) & 0x80) != 0) {
        size_t s = n - 1;
        while (s > 0 && (((unsigned char)clean[s]) & 0xC0) == 0x80) s--;
        unsigned char lead = (unsigned char)clean[s];
        size_t want = (lead >= 0xF0) ? 4 : (lead >= 0xE0) ? 3 : (lead >= 0xC0) ? 2 : 1;
        if (n - s < want) n = s;
    }
    clean[n] = '\0';
    const char *script = n <= 12 ? "short" : n <= 30 ? "" : n <= 45 ? "long" : "extra_long";
    char script_path[128];
    snprintf(script_path, sizeof script_path, "/usr/trimui/osd/show_default_msg%s%s.sh",
             script[0] ? "_" : "", script);
    pid_t pid = fork();
    if (pid == 0) {
        pid_t gc = fork();
        if (gc == 0) {
            setsid();
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, 0); dup2(dn, 1); dup2(dn, 2);
                if (dn > 2) close(dn);
            }
            execl("/bin/sh", "sh", script_path, clean, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (pid > 0) {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    }
}

static void fire_hotkey(int action) {
    if (!bg) return;                          /* while the UI is visible, normal buttons apply */
    Snap s;
    if (action == HK_PAUSE) { engine_toggle_pause(); engine_snapshot(&s); osd_toast(s.paused ? TR("已暂停", "Paused") : TR("继续播放", "Playing")); }
    else {
        if (action == HK_NEXT) engine_next(); else engine_prev();
        int tgt = engine_get_target_song();
        if (tgt >= 0 && tgt < g_nsongs) {
            osd_toast(g_songs[tgt].title);
        } else {
            engine_snapshot(&s);
            if (s.valid && s.song >= 0 && s.song < g_nsongs) osd_toast(g_songs[s.song].title);
        }
    }
}

static void *hotkey_main(void *a) {
    (void)a;
    int fd = open("/dev/input/js0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    unsigned down = 0;
    while (!bg_thr_quit) {
        struct pollfd p = { fd, POLLIN, 0 };
        if (poll(&p, 1, 50) > 0) {
            struct jsev e;
            while (!bg_thr_quit && read(fd, &e, sizeof e) == (ssize_t)sizeof e) {
                if ((e.type & 0x7f) != 1) continue;                     /* buttons only */
                if (dbg) { FILE *f = fopen("input.log", "a"); if (f) { fprintf(f, "js button=%d value=%d\n", e.number, e.value); fclose(f); } }
                for (int i = BT_A; i < BT_COUNT; i++)
                    if (jsmap[i] == e.number) { if (e.value) down |= 1u << i; else down &= ~(1u << i); }
                for (int k = 0; k < HK_N; k++) {
                    Hotkey *h = &hks[k];
                    if (h->mask && down == h->mask) {
                        if (!h->armed) { h->armed = 1; h->fired = 0; h->t0 = SDL_GetTicks();
                                         if (h->hold == 0) { h->fired = 1; fire_hotkey(k); } }
                    } else h->armed = h->fired = 0;
                }
            }
        }
        if (bg_thr_quit) break;
        for (int k = 0; k < HK_N; k++) {                                 /* long-press hotkeys */
            Hotkey *h = &hks[k];
            if (h->armed && !h->fired && h->hold > 0 && SDL_GetTicks() - h->t0 >= (Uint32)h->hold) { h->fired = 1; fire_hotkey(k); }
        }
    }
    close(fd);
    return NULL;
}

static int g_cleaned_up = 0;
static void cleanup(void) {
    if (g_cleaned_up) return;
    g_cleaned_up = 1;
    bg_thr_quit = 1;
    if (ctl_thr_ok) { pthread_join(ctl_thr, NULL); ctl_thr_ok = 0; }
    if (hk_thr_ok)  { pthread_join(hk_thr, NULL);  hk_thr_ok = 0; }
    dl_shutdown();
    resume_save();
    if (platform_is_dim_mode()) set_dim_mode_with_eq(0);
    if (usb_on) { if (system("sh ./usbmusic.sh stop >> app.log 2>&1")) {} }
    platform_leave_foreground();
    platform_keep_awake_shutdown();
    platform_cpu_shutdown();
    platform_led_shutdown();
    platform_restore_brightness();
    pthread_mutex_lock(&lmu); lquit = 1; pthread_cond_signal(&lcv); pthread_mutex_unlock(&lmu);
    if (g_tag_thr_active) { pthread_join(g_tag_thr, NULL); g_tag_thr_active = 0; }
    lyrics_free(&g_lrc);
    folder_invalidate();
    free(g_qbuf); g_qbuf = NULL;
    engine_shutdown();
    if (loader_thr) pthread_join(loader_thr, NULL);
    gfx_shutdown();
    free(th_tex); th_tex = NULL;
    free(th_state); th_state = NULL;
    free(th_used); th_used = NULL;
    free(th_col); th_col = NULL;
    th_n = 0;
    free(fav_flags); fav_flags = NULL; fav_flags_n = 0;
    free(plv_song); plv_song = NULL;
    free(plv_pi); plv_pi = NULL; plv_n = 0; plv_cap = 0;
    for (int i = 0; i < npl; i++) {
        for (int j = 0; j < pls[i].n; j++) free(pls[i].p[j]);
        free(pls[i].p);
    }
    free(pls); pls = NULL; npl = 0; plcap = 0;
    browse_free();
    free(g_songs); g_songs = NULL; g_nsongs = 0;
    TTF_Quit(); SDL_Quit();
    unlink(PID_PATH); unlink(CTL_PATH); unlink(UI_PATH);
}

/* U1: Sleep timer tick (15s linear fade-out, pause, LED/screen off) */
static void sleep_tick(Uint32 now) {
    if (engine_consume_sleep_stop()) {
        g_sleep_mode = SLEEP_OFF;
        g_sleep_end_ms = 0;
        engine_set_pause(1);
        engine_set_master_gain(1.0f);
        resume_save();
        if (!bg) {
            ui_toast(TR("睡眠定时已到，已暂停播放", "Sleep timer ended — paused"));
            if (!platform_is_screen_off()) screen_off_enter();
            dirty = 1;
        }
        return;
    }
    if (g_sleep_mode >= SLEEP_15M && g_sleep_mode <= SLEEP_60M && g_sleep_end_ms != 0) {
        if ((int32_t)(g_sleep_end_ms - now) <= 0) {
            g_sleep_mode = SLEEP_OFF;
            g_sleep_end_ms = 0;
            engine_set_pause(1);
            engine_set_master_gain(1.0f);
            resume_save();
            if (!bg) {
                ui_toast(TR("睡眠定时已到，已暂停播放", "Sleep timer ended — paused"));
                if (!platform_is_screen_off()) screen_off_enter();
                dirty = 1;
            }
        } else {
            Uint32 rem = g_sleep_end_ms - now;
            if (rem <= 15000u) {
                engine_set_master_gain((float)rem / 15000.0f);
            } else {
                engine_set_master_gain(1.0f);
            }
        }
    }
}

/* ============================ main ============================ */
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--screentest")) {
        load_buttons();
        setvbuf(stdout, NULL, _IONBF, 0);
        printf("Testing /dev/disp safe screen-off (4 s)...\n");
        int v = platform_disp_get_brightness();
        printf("  current brightness: %d\n", v);
        platform_disp_set_brightness(0);
        sleep(4);
        platform_disp_set_brightness(v > 0 ? v : bl_default);
        printf("done\n");
        return 0;
    }
    signal(SIGTERM, on_sig); signal(SIGINT, on_sig); signal(SIGPIPE, SIG_IGN);
    signal(SIGSEGV, on_crash_sig); signal(SIGABRT, on_crash_sig);
    signal(SIGBUS, on_crash_sig);  signal(SIGFPE, on_crash_sig);
    dbg = getenv("MP_DEBUG") != NULL || access("debug", F_OK) == 0;
    lib_init();
    load_buttons();
    themes_init(); settings_load();
    platform_keep_awake_set(g_keep_awake_cfg);
    engine_set_vu_enabled(platform_led_get_mode() == LED_MODE_VU);
    if (SDL_Init(SDL_INIT_AUDIO | SDL_INIT_EVENTS | SDL_INIT_TIMER) < 0) return 1;
    TTF_Init();
    ev_base = SDL_RegisterEvents(1);

    FILE *pf = fopen(PID_PATH, "w"); if (pf) { fprintf(pf, "%d\n", (int)getpid()); fclose(pf); }
    unlink(CTL_PATH); mkfifo(CTL_PATH, 0666);
    if (pthread_create(&ctl_thr, NULL, ctl_main, NULL) == 0) ctl_thr_ok = 1;
    if (pthread_create(&hk_thr, NULL, hotkey_main, NULL) == 0) hk_thr_ok = 1;

    if (gfx_init() < 0) { fprintf(stderr, "video init failed: %s\n", SDL_GetError()); unlink(PID_PATH); unlink(UI_PATH); return 1; }
    platform_enter_foreground();

    mkdir("cache", 0755);
    const char *root = getenv("MUSIC_DIR"); if (!root) root = DEFAULT_MUSIC;
    music_root = root;
    { char cwd[400]; if (getcwd(cwd, sizeof cwd)) dl_init(cwd, music_root); }
    lib_scan(root, "cache/library2.tsv", scan_cb);
    resume_load();
    pl_load();

    thumbs_realloc();
    browse_build();
    reset_roots();
    vs[0] = saved_root[0];
    if (engine_init() < 0) fprintf(stderr, "audio init failed: %s\n", SDL_GetError());
    usbaudio_link_init();
    if (usbaudio_link_daemon_alive() && g_usb_cfg.enabled) {
        UsbLinkState ust;
        usbaudio_link_get_state(&ust);
        if (ust.connected && ust.card_index >= 1) {
            apply_usb_audio_route(1);
        }
    }
    sync_builtin_eq_bypass();
    alog("==== start: %s", engine_audio_info());
    pthread_create(&loader_thr, NULL, loader_main, NULL);

    Uint32 last_draw = 0;
    while (!want_quit) {
        int scr_off = platform_is_screen_off();
        Uint32 loop_now = SDL_GetTicks();
        int mq_wait = 1000;
        if (g_marquee_next_ms && !platform_is_dim_mode()) {
            int32_t d = (int32_t)(g_marquee_next_ms - loop_now);
            mq_wait = d <= 0 ? 1 : (d < 1000 ? (int)d : 1000);
        }
        int sleep_fading = (g_sleep_mode >= SLEEP_15M && g_sleep_mode <= SLEEP_60M &&
                            g_sleep_end_ms != 0 && (int32_t)(g_sleep_end_ms - loop_now) <= 16000);
        int to = bg ? (sleep_fading ? 100 : 2000)
               : scr_off ? ((platform_keep_awake_get() || sleep_fading) ? 60 : 250)
               : (any_held() || anim || sel_down || g_seek_pending || g_clean_animating) ? 16
               : (inflight > 0 || jq_n > 0) ? 20
               : (g_usb_launching || g_tag_saving || sleep_fading) ? 100
               : (on_dl() && dl_busy()) ? 200
               : (scr == SCR_NOW && !sn.paused) ? ((vis_mode && !platform_is_dim_mode()) ? vis_ms / 2 : (g_lrc_view ? 150 : 250))
               : (mini_bar_active() && !sn.paused) ? 250
               : (platform_keep_awake_get() ? 80 : 1000);
        if (!bg && !scr_off && g_marquee_next_ms && !platform_is_dim_mode() && mq_wait < to) to = mq_wait;
        SDL_Event e;
        int got = SDL_WaitEventTimeout(&e, to);
        while (got) { process_event(&e); got = SDL_PollEvent(&e); }
        Uint32 now = SDL_GetTicks();

        /* Exclusively-grabbed hardware power key (short = screen off/wake, long = confirm poweroff) */
        if (!bg) {
            PowerKeyEvent pkev = platform_powerkey_poll(now);
            if (pkev == PWRKEY_SHORT_PRESS) {
                if (platform_is_screen_off()) wake();
                else screen_off_enter();
            } else if (pkev == PWRKEY_LONG_PRESS) {
                if (platform_is_screen_off()) wake();
                if (platform_is_dim_mode()) set_dim_mode_with_eq(0);
                close_all_modals_safe();
                g_poweroff_sel = 0;
                g_poweroff_modal = 1;
                dirty = 1;
            }
        }

        /* Long-press SELECT (>= 600ms) enters Dim/Night mode; short-press SELECT enters screen-off */
        if (!bg && sel_down && !sel_long_fired && !platform_is_screen_off() && !platform_is_dim_mode() &&
            (now - sel_down_ms) >= 600u) {
            sel_long_fired = 1;
            set_dim_mode_with_eq(1);
            ui_toast(TR("已进入暗屏模式 (双击 A 暂停 / B 或 START 退出)", "Dim Mode On (2xA Pause / B or START Exit)"));
            dirty = 1;
        }

        for (int d = 0; d < 4; d++) if (held[d] && !platform_is_screen_off() && !platform_is_dim_mode() && now >= nextfire[d]) { nextfire[d] = now + 70; press(d); }
        if (loader_poll() && !bg) dirty = 1;
        { static time_t lm; time_t nm = time(NULL) / 60; if (nm != lm) { lm = nm; dirty = 1; } }

        /* UsbAudioBrick daemon & DAC hotplug polling */
        UsbHotplugEvent usb_ev = USB_HOTPLUG_NONE;
        usbaudio_link_poll(now, platform_is_screen_off(), 0, &usb_ev);
        if (usb_ev != USB_HOTPLUG_NONE) {
            UsbLinkState ust;
            usbaudio_link_get_state(&ust);
            if (usb_ev == USB_HOTPLUG_CONNECTED) {
                if (g_usb_cfg.enabled && g_usb_cfg.hotplug_mode >= USB_HOTPLUG_MODE_CONNECT_ONLY) {
                    apply_usb_audio_route(0);
                    char msg[128];
                    snprintf(msg, sizeof(msg), TR("已切换至 USB DAC: %.48s", "Switched to USB DAC: %.48s"),
                             ust.card_name[0] ? ust.card_name : "USB Audio");
                    ui_toast(msg);
                }
            } else if (usb_ev == USB_HOTPLUG_DISCONNECTED) {
                if (g_usb_cfg.enabled) {
                    int pause_on_unplug = (g_usb_cfg.hotplug_mode == USB_HOTPLUG_MODE_FULL);
                    if (pause_on_unplug) resume_save();
                    apply_usb_audio_route(pause_on_unplug);
                    ui_toast(pause_on_unplug
                             ? TR("USB 音频已拔出，已自动暂停", "USB DAC unplugged — paused")
                             : TR("USB 音频已拔出，已切回内置扬声器", "USB DAC unplugged — built-in speaker"));
                }
                if (scr == SCR_USB_DAC_DETAIL) scr = SCR_USB_AUDIO;
            } else if (usb_ev == USB_HOTPLUG_DAEMON_LOST) {
                EngineAudioInfo ainfo;
                engine_get_audio_info(&ainfo);
                if (ainfo.using_usb) apply_usb_audio_route(0);
                if (scr == SCR_USB_AUDIO || scr == SCR_USB_DAC_DETAIL) {
                    scr = (g_usb_prev_scr == SCR_USB_AUDIO || g_usb_prev_scr == SCR_USB_DAC_DETAIL) ? SCR_GRID : g_usb_prev_scr;
                }
            }
            sync_builtin_eq_bypass();
            dirty = 1;
        }

        /* U5: Poll async UsbAudio daemon launch completion */
        if (g_usb_launching) {
            int lst = usbaudio_link_launch_status(1);
            if (lst == 2) {
                g_usb_launching = 0;
                usbaudio_link_poll(now, 0, 1, NULL);
                apply_usb_audio_route(0);
                sync_builtin_eq_bypass();
                ui_toast(TR("UsbAudio 后台服务已启动", "UsbAudio daemon started"));
                if (g_usb_launch_enter_scr) {
                    g_usb_launch_enter_scr = 0;
                    g_usb_sel = 0;
                    scr = SCR_USB_AUDIO;
                }
                dirty = 1;
            } else if (lst == 3) {
                g_usb_launching = 0;
                g_usb_launch_enter_scr = 0;
                ui_toast(TR("启动 UsbAudio 服务失败", "Failed to start UsbAudio"));
                dirty = 1;
            }
        }

        /* U5: Poll async tag save completion */
        if (g_tag_saving == 2) {
            tags_save_finish();
        }

        engine_snapshot(&sn);
        sleep_tick(now);
        seek_commit_if_due(now, 0);
        { static Uint32 last_diag; char dl[200], cs[96];
          if (audio_log && now - last_diag >= 1000) { last_diag = now;
              if (engine_diag(dl, sizeof dl)) { cpu_state(cs, sizeof cs); alog("%s | screen=%s ui=%s idle=%us | %s", dl, platform_is_screen_off() ? "off" : "on", bg ? "background" : scr == SCR_NOW ? "now-playing" : "browse", (unsigned)((now - last_input) / 1000), cs); } } }
        led_tick();
        if (sn.valid) rs_valid = 0;                    /* something else is playing now: the old resume point no longer applies */
        resume_tick();
        if (bg) { if (sn.ended) break; continue; }   /* playlist finished while hidden: free the CPU */
        if (g_track_changed) { g_track_changed = 0; dirty = 1; if (sn.valid) alog("track: %s", g_songs[sn.song].path); }
        {
            static int last_scr_clean = -1;
            if (scr != last_scr_clean) {
                if (scr == SCR_NOW) {
                    g_now_active_ms = now;
                    g_clean_t = 0.0f;
                    g_clean_last_ms = now;
                    g_clean_animating = 0;
                }
                last_scr_clean = scr;
            }
            int can_clean = (!bg && scr == SCR_NOW && sn.valid && !sn.paused && !sn.ended &&
                             !menu_open && !g_poweroff_modal && !platform_is_dim_mode() &&
                             !platform_is_screen_off() && !g_seek_pending);
            if (!can_clean) g_now_active_ms = now;
            float clean_target = (can_clean && (now - g_now_active_ms) >= 5000u) ? 1.0f : 0.0f;
            if (fabsf(g_clean_t - clean_target) > 0.001f) {
                Uint32 dt = g_clean_last_ms ? (now - g_clean_last_ms) : 16u;
                if (dt > 50u) dt = 50u;
                float dur = (clean_target > g_clean_t) ? 380.0f : 220.0f;
                float step = (float)dt / dur;
                if (clean_target > g_clean_t) {
                    g_clean_t += step;
                    if (g_clean_t > 1.0f) g_clean_t = 1.0f;
                } else {
                    g_clean_t -= step;
                    if (g_clean_t < 0.0f) g_clean_t = 0.0f;
                }
                g_clean_last_ms = now;
                g_clean_animating = (fabsf(g_clean_t - clean_target) > 0.001f);
                dirty = 1;
            } else {
                g_clean_t = clean_target;
                g_clean_last_ms = now;
                g_clean_animating = 0;
            }
        }
        {
            int want_vu = (platform_led_get_mode() == LED_MODE_VU) ||
                          (!bg && !platform_is_screen_off() && !platform_is_dim_mode() && scr == SCR_NOW && g_clean_t < 0.99f);
            static int last_want_vu = -1;
            if (want_vu != last_want_vu) { last_want_vu = want_vu; engine_set_vu_enabled(want_vu); }
        }
        { static int last_now_sec = -1;
          static int last_lrc_idx = -2;
          int dim_now = platform_is_dim_mode();
          if ((scr == SCR_NOW || mini_bar_active()) && !sn.paused) {
              if (scr == SCR_NOW && vis_mode && !dim_now) {
                  if (now - last_draw >= (Uint32)vis_ms) dirty = 1;
              } else {
                  int cur_sec = (int)sn.elapsed;
                  if (cur_sec != last_now_sec) { last_now_sec = cur_sec; dirty = 1; }
                  if (scr == SCR_NOW && (g_lrc_view || dim_now) && g_lrc.count > 0 && g_lrc.synced) {
                      int li = lyrics_find_index(&g_lrc, sn.elapsed + (double)g_lrc_offset);
                      if (li != last_lrc_idx) { last_lrc_idx = li; dirty = 1; }
                  }
              }
          } else {
              last_now_sec = -1;
              last_lrc_idx = -2;
          } }
        if (g_marquee_next_ms && !platform_is_screen_off() && !platform_is_dim_mode() && (int32_t)(now - g_marquee_next_ms) >= 0) dirty = 1;
        if (dl_new_files) { dl_new_files = 0; usb_dirty = 1; }
        if (toast_msg[0] && now - toast_t > 2600) { toast_msg[0] = 0; dirty = 1; }
        if (g_jump_char[0] && now - g_jump_t > 1100) { g_jump_char[0] = '\0'; dirty = 1; }
        if (on_dl() && now - last_draw >= 250 && (dl_busy() || dl_flash[0])) dirty = 1;
        if (!platform_is_screen_off() && dirty && ren) {
            frame_no++;
            g_marquee_next_ms = 0;
            if (scr == SCR_GRID) draw_browse();
            else if (scr == SCR_SEARCH) draw_search();
            else if (scr == SCR_EQ) draw_eq();
            else if (scr == SCR_TAGS) draw_tags();
            else if (scr == SCR_PLNAME) draw_plname();
            else if (scr == SCR_USB_AUDIO) draw_usb_audio();
            else if (scr == SCR_USB_DAC_DETAIL) draw_usb_dac_detail();
            else draw_now();
            if (platform_is_dim_mode()) {
                int da = platform_dim_overlay_alpha();
                if (scr == SCR_NOW) da = da / 2;
                if (da > 0) fill(0, 0, W, H, 0, 0, 0, da);
            }
            if (menu_open) draw_menu();
            if (g_poweroff_modal) draw_poweroff_modal();
            draw_toast();
            SDL_RenderPresent(ren);
            last_draw = now; dirty = 0;
            if (anim) dirty = 1;
        }
    }
    cleanup();
    return 0;
}
