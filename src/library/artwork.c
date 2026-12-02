#define _GNU_SOURCE
#include "library.h"
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libavutil/avutil.h>
#include <pthread.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---------- embedded art + P4 directory cover & decoded external image cache ---------- */
#define DIR_COVER_CAP 256
#define EXT_IMG_CAP   8

typedef struct {
    char     dir[512];
    char     cover[780];
    uint8_t  used;
    uint8_t  has_cover;
    uint32_t last_use;
} DirCoverSlot;

typedef struct {
    char     path[780];
    int      size;
    uint8_t *px;
    uint32_t last_use;
} ExtImgSlot;

static pthread_mutex_t g_art_mu = PTHREAD_MUTEX_INITIALIZER;
static DirCoverSlot    g_dir_covers[DIR_COVER_CAP];
static uint32_t        g_dir_cover_clk = 0;
static ExtImgSlot      g_ext_imgs[EXT_IMG_CAP];
static uint32_t        g_ext_img_clk = 0;

void artwork_cache_clear(void) {
    pthread_mutex_lock(&g_art_mu);
    for (int i = 0; i < EXT_IMG_CAP; i++) {
        free(g_ext_imgs[i].px);
        g_ext_imgs[i].px = NULL;
    }
    memset(g_ext_imgs, 0, sizeof(g_ext_imgs));
    g_ext_img_clk = 0;
    memset(g_dir_covers, 0, sizeof(g_dir_covers));
    g_dir_cover_clk = 0;
    pthread_mutex_unlock(&g_art_mu);
}

static int is_ogg_or_opus(const char *path) {
    const char *d = strrchr(path, '.');
    if (!d) return 0;
    d++;
    return (!strcasecmp(d, "ogg") || !strcasecmp(d, "opus") || !strcasecmp(d, "oga"));
}

static int frame_to_square(AVFrame *fr, int size, Img *out) {
    int w = fr->width, h = fr->height, m = w < h ? w : h;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || size <= 0 || size > 2048) return -1;
    double k = (double)size / m;
    int tw = (int)(w * k + 0.5), th = (int)(h * k + 0.5);
    if (tw < size) tw = size;
    if (th < size) th = size;
    if (tw <= 0 || th <= 0 || (int64_t)tw * (int64_t)th > 16777216LL) return -1;
    struct SwsContext *sws = sws_getContext(w, h, (enum AVPixelFormat)fr->format, tw, th, AV_PIX_FMT_RGBA, SWS_AREA, NULL, NULL, NULL);
    if (!sws) return -1;
    uint8_t *tmp = malloc((size_t)tw * th * 4), *px = malloc((size_t)size * size * 4);
    if (!tmp || !px) { free(tmp); free(px); sws_freeContext(sws); return -1; }
    uint8_t *dst[4] = { tmp, NULL, NULL, NULL };
    int ls[4] = { tw * 4, 0, 0, 0 };
    sws_scale(sws, (const uint8_t *const *)fr->data, fr->linesize, 0, h, dst, ls);
    int x0 = (tw - size) / 2, y0 = (th - size) / 2;
    for (int y = 0; y < size; y++) {
        uint8_t *row = px + (size_t)y * size * 4;
        memcpy(row, tmp + ((size_t)(y + y0) * tw + x0) * 4, (size_t)size * 4);
        for (int x = 0; x < size; x++) row[x * 4 + 3] = 255;
    }
    free(tmp); sws_freeContext(sws);
    out->px = px; out->size = size;
    return 0;
}

static int img_load_file(const char *path, int size, Img *out) {
    AVFormatContext *fc = NULL; AVCodecContext *cc = NULL; AVFrame *fr = NULL; AVPacket *pk = NULL;
    const AVCodec *c = NULL; int ret = -1, got = 0, si;
    if (avformat_open_input(&fc, path, NULL, NULL) < 0) return -1;
    if (avformat_find_stream_info(fc, NULL) < 0) goto done;
    si = av_find_best_stream(fc, AVMEDIA_TYPE_VIDEO, -1, -1, &c, 0);
    if (si < 0 || !c) goto done;
    if (fc->streams[si]->codecpar->width > 4096 || fc->streams[si]->codecpar->height > 4096) goto done;
    cc = avcodec_alloc_context3(c);
    if (!cc) goto done;
    avcodec_parameters_to_context(cc, fc->streams[si]->codecpar);
    if (avcodec_open2(cc, c, NULL) < 0) goto done;
    pk = av_packet_alloc(); fr = av_frame_alloc();
    if (!pk || !fr) goto done;
    while (!got && av_read_frame(fc, pk) >= 0) {
        if (pk->stream_index == si && avcodec_send_packet(cc, pk) >= 0 && avcodec_receive_frame(cc, fr) >= 0) got = 1;
        av_packet_unref(pk);
    }
    if (!got) { avcodec_send_packet(cc, NULL); got = avcodec_receive_frame(cc, fr) >= 0; }
    if (got) ret = frame_to_square(fr, size, out);
done:
    if (pk) av_packet_free(&pk);
    if (fr) av_frame_free(&fr);
    if (cc) avcodec_free_context(&cc);
    if (fc) avformat_close_input(&fc);
    return ret;
}

static int find_dir_cover_cached(const char *dir, char *out_cover, size_t out_n) {
    pthread_mutex_lock(&g_art_mu);
    for (int i = 0; i < DIR_COVER_CAP; i++) {
        if (g_dir_covers[i].used && !strcmp(g_dir_covers[i].dir, dir)) {
            g_dir_covers[i].last_use = ++g_dir_cover_clk;
            int has = g_dir_covers[i].has_cover;
            if (has) snprintf(out_cover, out_n, "%s", g_dir_covers[i].cover);
            pthread_mutex_unlock(&g_art_mu);
            return has;
        }
    }
    pthread_mutex_unlock(&g_art_mu);

    char best_name[256] = "";
    int best_score = 9999;
    DIR *dp = opendir(dir);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            const char *nm = de->d_name;
            if (nm[0] == '.') continue;
            const char *dot = strrchr(nm, '.');
            if (!dot || dot == nm) continue;
            const char *ext = dot + 1;
            int ext_rank = -1;
            if (!strcasecmp(ext, "jpg") || !strcasecmp(ext, "jpeg")) ext_rank = 0;
            else if (!strcasecmp(ext, "png"))  ext_rank = 1;
            else if (!strcasecmp(ext, "webp")) ext_rank = 2;
            else if (!strcasecmp(ext, "bmp"))  ext_rank = 3;
            if (ext_rank < 0) continue;

            char stem[192];
            size_t slen = (size_t)(dot - nm);
            if (slen >= sizeof(stem)) slen = sizeof(stem) - 1;
            memcpy(stem, nm, slen);
            stem[slen] = '\0';

            int name_rank = 6;
            if (!strcasecmp(stem, "cover")) name_rank = 0;
            else if (!strcasecmp(stem, "folder")) name_rank = 1;
            else if (!strcasecmp(stem, "front")) name_rank = 2;
            else if (!strcasecmp(stem, "album") || !strcasecmp(stem, "albumart") ||
                     !strcasecmp(stem, "albumartsmall") || !strcasecmp(stem, "artwork")) name_rank = 3;
            else if (!strcasecmp(stem, "thumb") || !strcasecmp(stem, "thumbnail") ||
                     !strcasecmp(stem, "disc") || !strcasecmp(stem, "cd") ||
                     !strcasecmp(stem, "jacket")) name_rank = 4;
            else if (!strncasecmp(stem, "cover", 5) || !strncasecmp(stem, "front", 5) ||
                     !strncasecmp(stem, "folder", 6) || !strncasecmp(stem, "album", 5)) name_rank = 5;

            int score = name_rank * 10 + ext_rank;
            if (score < best_score) {
                best_score = score;
                snprintf(best_name, sizeof(best_name), "%s", nm);
            }
        }
        closedir(dp);
    }

    char found[780] = "";
    int has = 0;
    if (best_name[0]) {
        snprintf(found, sizeof(found), "%s/%s", dir, best_name);
        has = 1;
    }

    pthread_mutex_lock(&g_art_mu);
    int evict = 0;
    uint32_t oldest = 0xFFFFFFFFu;
    for (int i = 0; i < DIR_COVER_CAP; i++) {
        if (!g_dir_covers[i].used) { evict = i; break; }
        if (!strcmp(g_dir_covers[i].dir, dir)) { evict = i; break; }
        if (g_dir_covers[i].last_use < oldest) { oldest = g_dir_covers[i].last_use; evict = i; }
    }
    g_dir_covers[evict].used = 1;
    g_dir_covers[evict].has_cover = (uint8_t)has;
    g_dir_covers[evict].last_use = ++g_dir_cover_clk;
    snprintf(g_dir_covers[evict].dir, sizeof(g_dir_covers[evict].dir), "%s", dir);
    snprintf(g_dir_covers[evict].cover, sizeof(g_dir_covers[evict].cover), "%s", found);
    pthread_mutex_unlock(&g_art_mu);

    if (has) snprintf(out_cover, out_n, "%s", found);
    return has;
}

static int img_load_file_cached(const char *cover_path, int size, Img *out) {
    int cacheable = (size > 0 && size <= 512);
    size_t bytes = cacheable ? (size_t)size * (size_t)size * 4 : 0;
    uint8_t *cp = cacheable ? malloc(bytes) : NULL;

    if (cp) {
        pthread_mutex_lock(&g_art_mu);
        for (int i = 0; i < EXT_IMG_CAP; i++) {
            if (g_ext_imgs[i].px && g_ext_imgs[i].size == size && !strcmp(g_ext_imgs[i].path, cover_path)) {
                memcpy(cp, g_ext_imgs[i].px, bytes);
                g_ext_imgs[i].last_use = ++g_ext_img_clk;
                pthread_mutex_unlock(&g_art_mu);
                out->px = cp;
                out->size = size;
                return 0;
            }
        }
        pthread_mutex_unlock(&g_art_mu);
    }

    int rc = img_load_file(cover_path, size, out);
    if (rc == 0 && cp && out->px) {
        memcpy(cp, out->px, bytes);
        pthread_mutex_lock(&g_art_mu);
        int evict = 0;
        uint32_t oldest = 0xFFFFFFFFu;
        for (int i = 0; i < EXT_IMG_CAP; i++) {
            if (!g_ext_imgs[i].px) { evict = i; break; }
            if (g_ext_imgs[i].size == size && !strcmp(g_ext_imgs[i].path, cover_path)) { evict = i; break; }
            if (g_ext_imgs[i].last_use < oldest) { oldest = g_ext_imgs[i].last_use; evict = i; }
        }
        uint8_t *old_px = g_ext_imgs[evict].px;
        g_ext_imgs[evict].px = cp;
        g_ext_imgs[evict].size = size;
        g_ext_imgs[evict].last_use = ++g_ext_img_clk;
        snprintf(g_ext_imgs[evict].path, sizeof(g_ext_imgs[evict].path), "%s", cover_path);
        pthread_mutex_unlock(&g_art_mu);
        free(old_px);
        cp = NULL;
    }
    free(cp);
    return rc;
}

static AVStream *find_pic(AVFormatContext *fc) {
    for (unsigned i = 0; i < fc->nb_streams; i++) {
        AVStream *st = fc->streams[i];
        if ((st->disposition & AV_DISPOSITION_ATTACHED_PIC) && st->attached_pic.size > 0) return st;
    }
    return NULL;
}

int art_extract(const char *path, int size, Img *out) {
    AVFormatContext *fc = NULL;
    AVCodecContext *cc = NULL;
    AVFrame *fr = NULL;
    int ret = -1, got = 0;

    if (avformat_open_input(&fc, path, NULL, NULL) < 0) return -1;
    AVStream *st = find_pic(fc);
    if (!st && (fc->nb_streams == 0 || is_ogg_or_opus(path))) {
        avformat_find_stream_info(fc, NULL);
        st = find_pic(fc);
    }
    if (!st) goto done;
    if (st->codecpar->width > 4096 || st->codecpar->height > 4096) goto done;
    const AVCodec *c = avcodec_find_decoder(st->codecpar->codec_id);
    if (!c) goto done;
    cc = avcodec_alloc_context3(c);
    if (!cc) goto done;
    avcodec_parameters_to_context(cc, st->codecpar);
    if (avcodec_open2(cc, c, NULL) < 0) goto done;
    fr = av_frame_alloc();
    if (!fr) goto done;
    if (avcodec_send_packet(cc, &st->attached_pic) >= 0) {
        got = avcodec_receive_frame(cc, fr) >= 0;
        if (!got) { avcodec_send_packet(cc, NULL); got = avcodec_receive_frame(cc, fr) >= 0; }
    }
    if (!got) goto done;
    ret = frame_to_square(fr, size, out);
done:
    if (fr) av_frame_free(&fr);
    if (cc) avcodec_free_context(&cc);
    if (fc) avformat_close_input(&fc);
    if (ret != 0) {
        /* Fallback: directory-cached external cover image + decoded RGBA cache */
        const char *sl = strrchr(path, '/');
        if (sl && sl > path) {
            char dir[512];
            size_t dlen = (size_t)(sl - path);
            if (dlen < sizeof(dir)) {
                memcpy(dir, path, dlen);
                dir[dlen] = '\0';
                char cover_path[780];
                if (find_dir_cover_cached(dir, cover_path, sizeof(cover_path))) {
                    ret = img_load_file_cached(cover_path, size, out);
                }
            }
        }
    }
    return ret;
}
