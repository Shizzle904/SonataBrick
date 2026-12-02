#define _GNU_SOURCE
#include "lyrics.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <libavformat/avformat.h>
#include <libavutil/dict.h>

#define LRC_MAX_FILE_BYTES (512 * 1024)
#define LRC_MAX_LINES      4096

void lyrics_free(Lyrics *l) {
    if (!l) return;
    if (l->lines) {
        for (int i = 0; i < l->count; i++) {
            free(l->lines[i].text);
            free(l->lines[i].trans);
        }
        free(l->lines);
    }
    memset(l, 0, sizeof(*l));
}

static void trim_ws(char *s) {
    if (!s) return;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == '\n' || s[n - 1] == ' ' || s[n - 1] == '\t')) {
        s[--n] = '\0';
    }
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

typedef struct {
    double time_sec;
    int    order;
    char  *text;
} RawLine;

static int cmp_raw_line(const void *a, const void *b) {
    const RawLine *x = (const RawLine *)a;
    const RawLine *y = (const RawLine *)b;
    if (x->time_sec < y->time_sec) return -1;
    if (x->time_sec > y->time_sec) return 1;
    return (x->order > y->order) - (x->order < y->order);
}

/* Parses "[mm:ss]" or "[mm:ss.xx]" or "[mm:ss.xxx]" or "[mm:ss:xx]". Returns chars consumed or 0. */
static int parse_timestamp(const char *p, double *out_sec) {
    if (!p || *p != '[') return 0;
    const char *q = p + 1;
    if (!isdigit((unsigned char)*q)) return 0;
    char *end = NULL;
    long mins = strtol(q, &end, 10);
    if (!end || end == q || *end != ':' || mins < 0 || mins > 9999) return 0;
    q = end + 1;
    if (!isdigit((unsigned char)*q)) return 0;
    long secs = strtol(q, &end, 10);
    if (!end || end == q || secs < 0 || secs > 59) return 0;
    q = end;
    double frac = 0.0;
    if (*q == '.' || *q == ':') {
        q++;
        if (!isdigit((unsigned char)*q)) return 0;
        long f = 0;
        double div = 1.0;
        while (isdigit((unsigned char)*q)) {
            if (div < 1000000.0) {
                f = f * 10 + (*q - '0');
                div *= 10.0;
            }
            q++;
        }
        frac = (double)f / div;
    }
    if (*q != ']') return 0;
    *out_sec = (double)mins * 60.0 + (double)secs + frac;
    return (int)((q + 1) - p);
}

static int parse_lrc_text(const char *raw_text, const char *source, Lyrics *out) {
    lyrics_free(out);
    if (!raw_text || !raw_text[0]) return -1;

    /* Skip UTF-8 BOM if present */
    if ((unsigned char)raw_text[0] == 0xEF &&
        (unsigned char)raw_text[1] == 0xBB &&
        (unsigned char)raw_text[2] == 0xBF) {
        raw_text += 3;
    }

    RawLine *raw = NULL;
    int nraw = 0, cap = 0;
    int synced_count = 0;
    double offset_sec = 0.0;

    char **plain_lines = NULL;
    int nplain = 0, plain_cap = 0;

    const char *p = raw_text;
    while (*p) {
        const char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') eol++;
        size_t llen = (size_t)(eol - p);
        char line[1024];
        if (llen >= sizeof(line)) llen = sizeof(line) - 1;
        memcpy(line, p, llen);
        line[llen] = '\0';

        p = eol;
        if (*p == '\r') p++;
        if (*p == '\n') p++;

        trim_ws(line);
        if (!line[0]) continue;

        /* Check [offset:+/-ms] */
        if (!strncasecmp(line, "[offset:", 8)) {
            long ms = strtol(line + 8, NULL, 10);
            offset_sec = (double)ms / 1000.0;
            continue;
        }

        double ts[16];
        int nts = 0;
        const char *q = line;
        while (*q == '[' && nts < 16) {
            double t = 0.0;
            int used = parse_timestamp(q, &t);
            if (used > 0) {
                ts[nts++] = t;
                q += used;
                while (*q == ' ' || *q == '\t') q++;
            } else {
                break;
            }
        }

        if (nts > 0) {
            synced_count += nts;
            char body[1024];
            /* Copy body while stripping enhanced-LRC inline <mm:ss.xx> tags */
            size_t bi = 0;
            for (const char *s = q; *s && bi + 1 < sizeof(body); ) {
                if (*s == '<' && isdigit((unsigned char)s[1])) {
                    const char *gt = strchr(s + 1, '>');
                    if (gt && (gt - s) <= 14) { s = gt + 1; continue; }
                }
                body[bi++] = *s++;
            }
            body[bi] = '\0';
            trim_ws(body);
            /* Preserve empty timestamp lines as instrumental interlude clear markers */
            for (int i = 0; i < nts && nraw < LRC_MAX_LINES; i++) {
                if (nraw == cap) {
                    int ncap = cap ? cap * 2 : 128;
                    RawLine *nr = realloc(raw, (size_t)ncap * sizeof(RawLine));
                    if (!nr) break;
                    raw = nr;
                    cap = ncap;
                }
                raw[nraw].time_sec = ts[i];
                raw[nraw].order = nraw;
                raw[nraw].text = strdup(body);
                if (raw[nraw].text) nraw++;
            }
        } else {
            /* Skip metadata tags like [ti:...], [ar:...], [al:...], [by:...] */
            if (line[0] == '[' && strchr(line, ':') && line[strlen(line) - 1] == ']') {
                continue;
            }
            if (nplain < LRC_MAX_LINES) {
                if (nplain == plain_cap) {
                    int ncap = plain_cap ? plain_cap * 2 : 128;
                    char **np = realloc(plain_lines, (size_t)ncap * sizeof(char *));
                    if (!np) continue;
                    plain_lines = np;
                    plain_cap = ncap;
                }
                char *dup = strdup(line);
                if (dup) plain_lines[nplain++] = dup;
            }
        }
    }

    if (synced_count > 0 && nraw > 0) {
        for (int i = 0; i < nplain; i++) free(plain_lines[i]);
        free(plain_lines);
        for (int i = 0; i < nraw; i++) {
            raw[i].time_sec -= offset_sec;
            if (raw[i].time_sec < 0.0) raw[i].time_sec = 0.0;
        }
        qsort(raw, (size_t)nraw, sizeof(RawLine), cmp_raw_line);

        out->lines = calloc((size_t)nraw, sizeof(LyricLine));
        if (!out->lines) {
            for (int i = 0; i < nraw; i++) free(raw[i].text);
            free(raw);
            return -1;
        }

        int out_n = 0;
        for (int i = 0; i < nraw; i++) {
            if (out_n > 0 && !out->lines[out_n - 1].trans &&
                out->lines[out_n - 1].text[0] && raw[i].text[0] &&
                fabs(raw[i].time_sec - out->lines[out_n - 1].time_sec) < 0.06 &&
                strcmp(raw[i].text, out->lines[out_n - 1].text) != 0) {
                /* Bilingual line sharing identical timestamp */
                out->lines[out_n - 1].trans = raw[i].text;
            } else {
                out->lines[out_n].time_sec = raw[i].time_sec;
                out->lines[out_n].text = raw[i].text;
                out->lines[out_n].trans = NULL;
                out_n++;
            }
        }
        free(raw);
        out->count = out_n;
        out->synced = 1;
        snprintf(out->source, sizeof(out->source), "%s", source ? source : "LRC");
        return 0;
    }

    for (int i = 0; i < nraw; i++) free(raw[i].text);
    free(raw);

    if (nplain > 0) {
        out->lines = calloc((size_t)nplain, sizeof(LyricLine));
        if (!out->lines) {
            for (int i = 0; i < nplain; i++) free(plain_lines[i]);
            free(plain_lines);
            return -1;
        }
        for (int i = 0; i < nplain; i++) {
            out->lines[i].time_sec = 0.0;
            out->lines[i].text = plain_lines[i];
            out->lines[i].trans = NULL;
        }
        free(plain_lines);
        out->count = nplain;
        out->synced = 0;
        snprintf(out->source, sizeof(out->source), "%s", source ? source : "TAG");
        return 0;
    }

    free(plain_lines);
    return -1;
}

static char *utf16_to_utf8(const unsigned char *raw, size_t len, int be) {
    /* Worst-case 3 UTF-8 bytes per UTF-16 code unit + NUL */
    size_t cap = (len / 2) * 3 + 4;
    char *out = malloc(cap);
    if (!out) return NULL;
    size_t oi = 0;
    for (size_t i = 2; i + 1 < len; i += 2) {
        unsigned int u = be ? (((unsigned int)raw[i] << 8) | raw[i + 1])
                            : (((unsigned int)raw[i + 1] << 8) | raw[i]);
        if (u >= 0xD800 && u <= 0xDBFF && i + 3 < len) {
            unsigned int u2 = be ? (((unsigned int)raw[i + 2] << 8) | raw[i + 3])
                                 : (((unsigned int)raw[i + 3] << 8) | raw[i + 2]);
            if (u2 >= 0xDC00 && u2 <= 0xDFFF) {
                u = 0x10000u + (((u - 0xD800u) << 10) | (u2 - 0xDC00u));
                i += 2;
            }
        }
        if (oi + 5 >= cap) break;
        if (u < 0x80) {
            out[oi++] = (char)u;
        } else if (u < 0x800) {
            out[oi++] = (char)(0xC0 | (u >> 6));
            out[oi++] = (char)(0x80 | (u & 0x3F));
        } else if (u < 0x10000) {
            out[oi++] = (char)(0xE0 | (u >> 12));
            out[oi++] = (char)(0x80 | ((u >> 6) & 0x3F));
            out[oi++] = (char)(0x80 | (u & 0x3F));
        } else {
            out[oi++] = (char)(0xF0 | (u >> 18));
            out[oi++] = (char)(0x80 | ((u >> 12) & 0x3F));
            out[oi++] = (char)(0x80 | ((u >> 6) & 0x3F));
            out[oi++] = (char)(0x80 | (u & 0x3F));
        }
    }
    out[oi] = '\0';
    return out;
}

static char *read_text_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || sz > LRC_MAX_FILE_BYTES) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t nr = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[nr] = '\0';
    if (nr >= 2 && (((unsigned char)buf[0] == 0xFF && (unsigned char)buf[1] == 0xFE) ||
                    ((unsigned char)buf[0] == 0xFE && (unsigned char)buf[1] == 0xFF))) {
        int be = ((unsigned char)buf[0] == 0xFE);
        char *conv = utf16_to_utf8((const unsigned char *)buf, nr, be);
        free(buf);
        return conv;
    }
    return buf;
}

static const char *find_lyrics_in_dict(AVDictionary *dict) {
    if (!dict) return NULL;
    AVDictionaryEntry *e = NULL;
    while ((e = av_dict_get(dict, "", e, AV_DICT_IGNORE_SUFFIX)) != NULL) {
        if (!e->key || !e->value || !e->value[0]) continue;
        if (strcasestr(e->key, "lyric") || strcasestr(e->key, "uslt") || !strcasecmp(e->key, "\xC2\xA9lyr")) {
            return e->value;
        }
    }
    return NULL;
}

int lyrics_load_for_song(const char *audio_path, Lyrics *out) {
    lyrics_free(out);
    if (!audio_path || !audio_path[0]) return -1;

    /* 1. Sidecar .lrc / .LRC file next to audio file */
    const char *dot = strrchr(audio_path, '.');
    const char *sl = strrchr(audio_path, '/');
    if (dot && (!sl || dot > sl)) {
        size_t base_len = (size_t)(dot - audio_path);
        if (base_len + 6 < 560) {
            static const char *const EXTS[2] = { ".lrc", ".LRC" };
            for (int i = 0; i < 2; i++) {
                char lrc_path[560];
                snprintf(lrc_path, sizeof(lrc_path), "%.*s%s", (int)base_len, audio_path, EXTS[i]);
                char *txt = read_text_file(lrc_path);
                if (txt) {
                    int rc = parse_lrc_text(txt, "LRC", out);
                    free(txt);
                    if (rc == 0) return 0;
                }
            }
        }
    }

    /* 2. Fallback: embedded LYRICS / USLT metadata tag */
    AVFormatContext *fc = NULL;
    if (avformat_open_input(&fc, audio_path, NULL, NULL) == 0) {
        const char *tag = find_lyrics_in_dict(fc->metadata);
        if (!tag) {
            for (unsigned i = 0; i < fc->nb_streams && !tag; i++) {
                tag = find_lyrics_in_dict(fc->streams[i]->metadata);
            }
        }
        int rc = -1;
        if (tag) rc = parse_lrc_text(tag, "TAG", out);
        avformat_close_input(&fc);
        if (rc == 0) return 0;
    }

    return -1;
}

int lyrics_find_index(const Lyrics *l, double t_sec) {
    if (!l || !l->lines || l->count <= 0) return -1;
    if (!l->synced) return 0;
    if (t_sec < l->lines[0].time_sec) return -1;
    int lo = 0, hi = l->count - 1, ans = 0;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (l->lines[mid].time_sec <= t_sec) {
            ans = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return ans;
}
