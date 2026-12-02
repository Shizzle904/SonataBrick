#define _GNU_SOURCE
#include "library.h"
#include <libavformat/avformat.h>
#include <libavutil/dict.h>
#include <libavutil/log.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

Song *g_songs;
int   g_nsongs;

typedef struct { Song s; long long mt, sz; } Rec;
static Rec *recs;  static int nrecs, caprecs;
static Rec *cache; static int ncache;
static int s_dirty;
static ScanCB s_cb;
static size_t rootlen;

void lib_init(void) { av_log_set_level(AV_LOG_QUIET); }

/* ---------- helpers ---------- */
static void cpy(char *d, size_t n, const char *s) {
    snprintf(d, n, "%s", s ? s : "");
    for (; *d; d++) if (*d == '\t' || *d == '\n' || *d == '\r') *d = ' ';
}

static const char *tagget(AVFormatContext *fc, const char *k) {
    AVDictionaryEntry *e = av_dict_get(fc->metadata, k, NULL, 0);
    if (e && e->value[0]) return e->value;
    for (unsigned i = 0; i < fc->nb_streams; i++) {   /* ogg/opus keep tags per stream */
        e = av_dict_get(fc->streams[i]->metadata, k, NULL, 0);
        if (e && e->value[0]) return e->value;
    }
    return NULL;
}

static void read_tags(const char *path, Song *s) {
    AVFormatContext *fc = NULL;
    snprintf(s->path, sizeof s->path, "%s", path);
    s->title[0] = s->artist[0] = s->album[0] = s->albumartist[0] = 0;
    if (avformat_open_input(&fc, path, NULL, NULL) == 0) {
        const char *aa = tagget(fc, "album_artist");
        if (!aa) aa = tagget(fc, "albumartist");
        const char *a = tagget(fc, "artist");
        if (!a) a = aa;
        cpy(s->albumartist, sizeof s->albumartist, aa);
        cpy(s->title,  sizeof s->title,  tagget(fc, "title"));
        cpy(s->artist, sizeof s->artist, a);
        cpy(s->album,  sizeof s->album,  tagget(fc, "album"));
        avformat_close_input(&fc);
    }
    if (!s->title[0]) {
        const char *b = strrchr(path, '/'); b = b ? b + 1 : path;
        cpy(s->title, sizeof s->title, b);
        char *d = strrchr(s->title, '.'); if (d) *d = 0;
    }
}

/* Natural, case-insensitive compare; '/' sorts lowest so folders group together. */
static int natcmp(const char *a, const char *b) {
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            while (*a == '0' && isdigit((unsigned char)a[1])) a++;
            while (*b == '0' && isdigit((unsigned char)b[1])) b++;
            const char *pa = a, *pb = b;
            while (isdigit((unsigned char)*pa)) pa++;
            while (isdigit((unsigned char)*pb)) pb++;
            long la = pa - a, lb = pb - b;
            if (la != lb) return la < lb ? -1 : 1;
            int c = strncmp(a, b, (size_t)la);
            if (c) return c < 0 ? -1 : 1;
            a = pa; b = pb;
        } else {
            int ca = *a == '/' ? 1 : tolower((unsigned char)*a);
            int cb = *b == '/' ? 1 : tolower((unsigned char)*b);
            if (ca != cb) return ca < cb ? -1 : 1;
            a++; b++;
        }
    }
    return (*a ? 1 : 0) - (*b ? 1 : 0);
}

static int cmp_nat(const void *a, const void *b) {
    return natcmp(((const Rec *)a)->s.path + rootlen, ((const Rec *)b)->s.path + rootlen);
}

static int cmp_path(const void *a, const void *b) {
    return strcmp(((const Rec *)a)->s.path, ((const Rec *)b)->s.path);
}

static int ext_ok(const char *name) {
    static const char *const e[] = { "mp3", "flac", "opus", "ogg", "oga", "m4a", "wav", NULL };
    const char *d = strrchr(name, '.');
    if (!d) return 0;
    for (int i = 0; e[i]; i++) if (!strcasecmp(d + 1, e[i])) return 1;
    return 0;
}

/* ---------- cache ---------- */
static void cache_load(const char *file) {
    FILE *fp = fopen(file, "r");
    if (!fp) return;
    char line[2048];
    int cap = 0;
    while (fgets(line, sizeof line, fp)) {
        char *fld[7], *p = line; int n = 0;
        line[strcspn(line, "\r\n")] = 0;
        while (n < 7) {
            fld[n++] = p;
            char *t = strchr(p, '\t');
            if (!t) break;
            *t = 0; p = t + 1;
        }
        if (n < 7) continue;
        if (ncache == cap) {
            int ncap = cap ? cap * 2 : 1024;
            Rec *nc = realloc(cache, (size_t)ncap * sizeof(Rec));
            if (!nc) break;
            cache = nc;
            cap = ncap;
        }
        Rec *c = &cache[ncache++];
        memset(c, 0, sizeof *c);
        snprintf(c->s.path,        sizeof c->s.path,        "%s", fld[0]);
        c->mt = atoll(fld[1]); c->sz = atoll(fld[2]);
        snprintf(c->s.title,       sizeof c->s.title,       "%s", fld[3]);
        snprintf(c->s.artist,      sizeof c->s.artist,      "%s", fld[4]);
        snprintf(c->s.album,       sizeof c->s.album,       "%s", fld[5]);
        snprintf(c->s.albumartist, sizeof c->s.albumartist, "%s", fld[6]);
    }
    fclose(fp);
    if (ncache > 1) qsort(cache, (size_t)ncache, sizeof(Rec), cmp_path);
}

static void cache_save(const char *file) {
    char tmp[600]; snprintf(tmp, sizeof tmp, "%s.tmp", file);
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    for (int i = 0; i < nrecs; i++) {
        Rec *r = &recs[i];
        fprintf(fp, "%s\t%lld\t%lld\t%s\t%s\t%s\t%s\n", r->s.path, r->mt, r->sz,
                r->s.title, r->s.artist, r->s.album, r->s.albumartist);
    }
    fclose(fp);
    rename(tmp, file);
}

/* ---------- scan ---------- */
static void add_rec(const char *path, const struct stat *st) {
    if (nrecs == caprecs) {
        int ncap = caprecs ? caprecs * 2 : 1024;
        Rec *nr = realloc(recs, (size_t)ncap * sizeof(Rec));
        if (!nr) return;
        recs = nr;
        caprecs = ncap;
    }
    Rec *r = &recs[nrecs];
    memset(r, 0, sizeof *r);
    r->mt = st->st_mtime; r->sz = st->st_size;
    Rec *hit = NULL;
    if (ncache) {
        Rec key;
        snprintf(key.s.path, sizeof key.s.path, "%s", path);
        hit = bsearch(&key, cache, (size_t)ncache, sizeof(Rec), cmp_path);
    }
    if (hit && hit->mt == r->mt && hit->sz == r->sz) r->s = hit->s;
    else { read_tags(path, &r->s); s_dirty = 1; }
    nrecs++;
    if (s_cb) s_cb(nrecs);
}

static void scan_dir(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;           /* skips ._AppleDouble junk too */
#ifdef DT_REG
        if (e->d_type == DT_REG && !ext_ok(e->d_name)) continue;
#endif
        char p[512];
        if (snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p) continue;
        struct stat st;
        if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) scan_dir(p);
        else if (S_ISREG(st.st_mode) && ext_ok(e->d_name)) add_rec(p, &st);
    }
    closedir(d);
}

int lib_scan(const char *root, const char *cache_file, ScanCB cb) {
    artwork_cache_clear();
    s_cb = cb;
    nrecs = 0; caprecs = 0; ncache = 0; s_dirty = 0;     /* allow rescans */
    cache_load(cache_file);
    char r[512]; snprintf(r, sizeof r, "%s", root);
    size_t n = strlen(r); while (n > 1 && r[n - 1] == '/') r[--n] = 0;
    rootlen = n + 1;
    scan_dir(r);
    if (nrecs > 1) qsort(recs, (size_t)nrecs, sizeof(Rec), cmp_nat);
    if (s_dirty || nrecs != ncache) cache_save(cache_file);
    Song *ns = malloc((nrecs ? (size_t)nrecs : 1) * sizeof(Song));
    if (ns) {
        for (int i = 0; i < nrecs; i++) ns[i] = recs[i].s;
        free(g_songs);
        g_songs = ns;
        g_nsongs = nrecs;
    }
    free(recs); recs = NULL; caprecs = 0;
    free(cache); cache = NULL; ncache = 0;
    return g_nsongs;
}

int lib_cache_update_song(const char *cache_file, int song_idx) {
    if (!cache_file || song_idx < 0 || song_idx >= g_nsongs) return -1;
    const Song *sg = &g_songs[song_idx];
    struct stat st;
    if (stat(sg->path, &st) != 0) return -1;

    char s_title[128], s_artist[128], s_album[128], s_aa[128];
    cpy(s_title, sizeof(s_title), sg->title);
    cpy(s_artist, sizeof(s_artist), sg->artist);
    cpy(s_album, sizeof(s_album), sg->album);
    cpy(s_aa, sizeof(s_aa), sg->albumartist);
    size_t path_len = strlen(sg->path);

    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", cache_file);
    FILE *in = fopen(cache_file, "r");
    FILE *out = fopen(tmp, "w");
    if (!out) {
        if (in) fclose(in);
        return -1;
    }

    int replaced = 0;
    if (in) {
        char line[2048];
        while (fgets(line, sizeof(line), in)) {
            char *tab = strchr(line, '\t');
            if (tab && (size_t)(tab - line) == path_len &&
                strncmp(line, sg->path, path_len) == 0) {
                fprintf(out, "%s\t%lld\t%lld\t%s\t%s\t%s\t%s\n",
                        sg->path, (long long)st.st_mtime, (long long)st.st_size,
                        s_title, s_artist, s_album, s_aa);
                replaced = 1;
            } else {
                fputs(line, out);
            }
        }
        fclose(in);
    }
    if (!replaced) {
        fprintf(out, "%s\t%lld\t%lld\t%s\t%s\t%s\t%s\n",
                sg->path, (long long)st.st_mtime, (long long)st.st_size,
                s_title, s_artist, s_album, s_aa);
    }
    int err = fflush(out);
    if (err == 0) fsync(fileno(out));
    fclose(out);
    if (err != 0 || rename(tmp, cache_file) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}
