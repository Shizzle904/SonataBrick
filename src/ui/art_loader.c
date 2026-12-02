#define _GNU_SOURCE
#include <SDL.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include <zlib.h>
#include "app_state.h"

/* ============================ shared art state ============================ */
SDL_Texture **th_tex;
uint8_t      *th_state;
uint32_t     *th_used;
uint32_t     *th_col;
int           th_n;
uint32_t      frame_no;
SDL_Texture  *now_tex;
SDL_Texture  *blur_tex;
uint32_t      now_col;

/* ============================ internal loader state ============================ */
#define QN 64
#define BLUR_N 64
#define ART_UPLOAD_CAP_PER_FRAME 4

typedef struct {
    int song, kind, size;
    float corner_r;
    char path[512];
} Job;

typedef struct {
    int song, kind, ok;
    Img img;
    uint32_t col;
    uint8_t *blur_px; /* P7: 64x64 RGBA buffer precomputed on worker thread */
} Res;

static int th_loaded, inflight, lbusy;
static int now_wanted = -1, now_state;      /* 0 none, 1 pending, 2 loaded, 3 no art */
static int th_lru[THUMB_CAP];               /* P7: compact loaded-thumbnail list for O(THUMB_CAP) eviction */
static int th_lru_n = 0;

static Job jq[QN]; static int jq_n;
static Res rq[QN]; static int rq_n;
static pthread_mutex_t lmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  lcv = PTHREAD_COND_INITIALIZER;
static pthread_cond_t  lcv_idle = PTHREAD_COND_INITIALIZER;
static int lquit = 0;
static int loader_started = 0;
static pthread_t loader_thr;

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

/* ---------- worker-side pixel processing (P7) ---------- */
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

/* Gaussian-style blur: shrink to 64x64, then three box-blur passes (returns malloc'd 64x64 RGBA). */
static uint8_t *make_blur(const Img *im) {
    enum { N = BLUR_N, R = 4 };
    uint8_t *a = malloc((size_t)N * N * 4);
    uint8_t *b = malloc((size_t)N * N * 4);
    if (!a || !b) { free(a); free(b); return NULL; }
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
        o[0] = (uint8_t)(s[0] / cnt); o[1] = (uint8_t)(s[1] / cnt); o[2] = (uint8_t)(s[2] / cnt); o[3] = 255;
    }
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {      /* horizontal a -> b */
            int s[3] = { 0, 0, 0 };
            for (int k = -R; k <= R; k++) { int xx = x + k; xx = xx < 0 ? 0 : xx >= N ? N - 1 : xx;
                const uint8_t *p = a + (y * N + xx) * 4; s[0] += p[0]; s[1] += p[1]; s[2] += p[2]; }
            uint8_t *o = b + (y * N + x) * 4;
            o[0] = (uint8_t)(s[0] / (2 * R + 1)); o[1] = (uint8_t)(s[1] / (2 * R + 1)); o[2] = (uint8_t)(s[2] / (2 * R + 1)); o[3] = 255;
        }
        for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {      /* vertical b -> a */
            int s[3] = { 0, 0, 0 };
            for (int k = -R; k <= R; k++) { int yy = y + k; yy = yy < 0 ? 0 : yy >= N ? N - 1 : yy;
                const uint8_t *p = b + (yy * N + x) * 4; s[0] += p[0]; s[1] += p[1]; s[2] += p[2]; }
            uint8_t *o = a + (y * N + x) * 4;
            o[0] = (uint8_t)(s[0] / (2 * R + 1)); o[1] = (uint8_t)(s[1] / (2 * R + 1)); o[2] = (uint8_t)(s[2] / (2 * R + 1)); o[3] = 255;
        }
    }
    free(b);
    return a;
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
                if (r.ok) {
                    r.col = neon_color(&r.img);
                    round_corners(&r.img);
                }
            } else {
                r.ok = art_extract(j.path, j.size, &r.img) == 0;
                if (r.ok) {
                    r.blur_px = make_blur(&r.img);
                    r.col = neon_color(&r.img);
                    float nr = j.corner_r;
                    if (nr > r.img.size * 0.12f) nr = r.img.size * 0.12f;
                    round_corners_r(&r.img, nr);
                }
            }
        }
        pthread_mutex_lock(&lmu);
        if (rq_n < QN) {
            rq[rq_n++] = r;
        } else {
            if (r.ok) free(r.img.px);
            free(r.blur_px);
        }
        lbusy = 0;
        pthread_cond_broadcast(&lcv_idle);
        pthread_mutex_unlock(&lmu);
    }
    return NULL;
}

static SDL_Texture *tex_from_px(const Img *im) {
    SDL_Texture *t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, im->size, im->size);
    if (t) { SDL_UpdateTexture(t, NULL, im->px, im->size * 4); SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND); }
    return t;
}

/* ============================ public API ============================ */
void art_loader_start(void) {
    pthread_mutex_lock(&lmu);
    lquit = 0;
    pthread_mutex_unlock(&lmu);
    if (!loader_started) {
        if (pthread_create(&loader_thr, NULL, loader_main, NULL) == 0)
            loader_started = 1;
    }
}

void art_loader_stop(void) {
    pthread_mutex_lock(&lmu);
    lquit = 1;
    pthread_cond_signal(&lcv);
    pthread_mutex_unlock(&lmu);
    if (loader_started) {
        pthread_join(loader_thr, NULL);
        loader_started = 0;
    }
}

/* Drop queued art jobs and wait for the loader to go idle (before the song list is replaced). */
void art_loader_quiesce(void) {
    pthread_mutex_lock(&lmu);
    jq_n = 0;
    while (lbusy) pthread_cond_wait(&lcv_idle, &lmu);
    for (int i = 0; i < rq_n; i++) {
        if (rq[i].ok) free(rq[i].img.px);
        free(rq[i].blur_px);
    }
    rq_n = 0;
    pthread_mutex_unlock(&lmu);
    inflight = 0;
}

void art_loader_clear_thumbs(void) {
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

/* (Re)allocate the per-song texture/state arrays for the current g_nsongs. */
void art_loader_thumbs_realloc(void) {
    if (th_tex) for (int i = 0; i < th_n; i++) if (th_tex[i]) SDL_DestroyTexture(th_tex[i]);
    free(th_tex); free(th_state); free(th_used); free(th_col);
    th_n = g_nsongs;
    th_tex = calloc(th_n ? th_n : 1, sizeof(SDL_Texture *));
    th_state = calloc(th_n ? th_n : 1, 1);
    th_used = calloc(th_n ? th_n : 1, sizeof(uint32_t));
    th_col = calloc(th_n ? th_n : 1, sizeof(uint32_t));
    th_loaded = 0;
    th_lru_n = 0;
    if (now_tex) { SDL_DestroyTexture(now_tex); now_tex = NULL; }
    if (blur_tex) { SDL_DestroyTexture(blur_tex); blur_tex = NULL; }
    now_wanted = -1; now_state = 0;
}

void art_loader_gfx_shutdown(void) {
    if (th_tex) {
        for (int i = 0; i < th_n; i++) {
            if (th_tex[i]) { SDL_DestroyTexture(th_tex[i]); th_tex[i] = NULL; }
            if (th_state) th_state[i] = 0;
        }
    }
    th_loaded = 0;
    th_lru_n = 0;
    if (now_tex) { SDL_DestroyTexture(now_tex); now_tex = NULL; }
    if (blur_tex) { SDL_DestroyTexture(blur_tex); blur_tex = NULL; }
    now_wanted = -1; now_state = 0;
}

void art_loader_free_all(void) {
    pthread_mutex_lock(&lmu);
    for (int i = 0; i < rq_n; i++) {
        if (rq[i].ok) free(rq[i].img.px);
        free(rq[i].blur_px);
    }
    rq_n = 0;
    jq_n = 0;
    pthread_mutex_unlock(&lmu);
    free(th_tex);   th_tex = NULL;
    free(th_state); th_state = NULL;
    free(th_used);  th_used = NULL;
    free(th_col);   th_col = NULL;
    th_n = 0;
    th_loaded = 0;
    th_lru_n = 0;
    inflight = 0;
}

int art_loader_poll(void) {
    int got = 0;
    int uploads = 0;
    while (uploads < ART_UPLOAD_CAP_PER_FRAME) {
        Res r;
        pthread_mutex_lock(&lmu);
        if (!rq_n) { pthread_mutex_unlock(&lmu); break; }
        r = rq[0]; memmove(&rq[0], &rq[1], (size_t)(rq_n - 1) * sizeof(Res)); rq_n--;
        pthread_mutex_unlock(&lmu);
        got = 1;
        if (r.song < 0 || r.song >= th_n) {
            if (r.ok) free(r.img.px);
            free(r.blur_px);
            continue;
        }
        if (r.kind == 0) {
            if (inflight > 0) inflight--;
            if (ren && th_state[r.song] == 1) {
                if (r.ok) {
                    if (th_loaded >= THUMB_CAP) {          /* P7: O(THUMB_CAP) LRU eviction */
                        int best_idx = -1, best_s = -1;
                        uint32_t bu = 0xffffffffu;
                        for (int i = 0; i < th_lru_n; i++) {
                            int s = th_lru[i];
                            if (s >= 0 && s < th_n && th_state[s] == 2 && th_used[s] < bu && th_used[s] + 2 < frame_no) {
                                best_idx = i;
                                best_s = s;
                                bu = th_used[s];
                            }
                        }
                        if (best_idx >= 0) {
                            SDL_DestroyTexture(th_tex[best_s]);
                            th_tex[best_s] = NULL;
                            th_state[best_s] = 0;
                            th_loaded--;
                            th_lru[best_idx] = th_lru[--th_lru_n];
                        }
                    }
                    th_tex[r.song] = tex_from_px(&r.img);
                    th_state[r.song] = th_tex[r.song] ? 2 : 3;
                    th_used[r.song] = frame_no;
                    th_col[r.song] = r.col;
                    if (th_tex[r.song]) {
                        th_loaded++;
                        if (th_lru_n < THUMB_CAP) th_lru[th_lru_n++] = r.song;
                        uploads++;
                    }
                } else {
                    th_state[r.song] = 3;
                }
            }
        } else if (ren && r.song == now_wanted && now_state == 1) {
            if (r.ok) {
                if (blur_tex) { SDL_DestroyTexture(blur_tex); blur_tex = NULL; }
                if (r.blur_px) {
                    blur_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, BLUR_N, BLUR_N);
                    if (blur_tex) {
                        SDL_UpdateTexture(blur_tex, NULL, r.blur_px, BLUR_N * 4);
                        uploads++;
                    }
                }
                now_col = r.col;
                if (now_tex) { SDL_DestroyTexture(now_tex); now_tex = NULL; }
                now_tex = tex_from_px(&r.img);
                if (now_tex) uploads++;
                now_state = 2;
            } else {
                now_state = 3;
            }
        }
        if (r.ok) free(r.img.px);
        free(r.blur_px);
    }
    return got;
}

int art_loader_busy(void) {
    pthread_mutex_lock(&lmu);
    int busy = (inflight > 0 || jq_n > 0 || rq_n > 0 || lbusy);
    pthread_mutex_unlock(&lmu);
    return busy;
}

void request_thumb(int song, int size) {
    if (song < 0 || song >= g_nsongs || song >= th_n || !th_state || th_state[song] != 0 || inflight >= 24) return;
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
        j->song = song; j->kind = 0; j->size = size; j->corner_r = 0.f;
        snprintf(j->path, sizeof j->path, "%s", g_songs[song].path);
        jq_n++;
        th_state[song] = 1; inflight++;
        pthread_cond_signal(&lcv);
    }
    pthread_mutex_unlock(&lmu);
}

void request_now(int song, int size) {
    if (song < 0 || song >= g_nsongs) return;
    pthread_mutex_lock(&lmu);
    if (jq_n < QN) {
        memmove(&jq[1], &jq[0], (size_t)jq_n * sizeof(Job));
        jq[0].song = song; jq[0].kind = 1; jq[0].size = size; jq[0].corner_r = (float)S(16);
        snprintf(jq[0].path, sizeof jq[0].path, "%s", g_songs[song].path);
        jq_n++;
        pthread_cond_signal(&lcv);
    }
    pthread_mutex_unlock(&lmu);
}

int now_art_size(void) {
    int a = H - S(24) - S(190);
    if (a > W * 11 / 20) a = W * 11 / 20;
    return a;
}

void update_now_art(int song) {
    if (song == now_wanted) return;
    if (now_tex) { SDL_DestroyTexture(now_tex); now_tex = NULL; }
    if (blur_tex) { SDL_DestroyTexture(blur_tex); blur_tex = NULL; }
    now_wanted = song; now_state = 0;
    if (song >= 0) { now_state = 1; request_now(song, now_art_size()); }
}

uint32_t th_color(int song) {
    if (song < 0 || song >= th_n || !th_col) return 0x00DCFFu;
    uint32_t c = th_col[song];
    return c ? c : 0x00DCFFu;
}
