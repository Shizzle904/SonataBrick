#define _GNU_SOURCE
#include "browse.h"
#include "library.h"
#include "i18n.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <ctype.h>

int *g_sorted;
static int *g_by_path;
Album *g_albums;   int g_nalbums;
Artist *g_artists; int g_nartists;
static BrowseSortMode g_sort_mode = SORT_NAME;

typedef struct { int idx; char album[128]; char group[256]; } K;
static int cmpk(const void *a, const void *b) {
    const K *x = a, *y = b;
    int c = strcasecmp(x->album, y->album);
    if (c) return c;
    c = strcasecmp(x->group, y->group);
    return c ? c : x->idx - y->idx;
}

static void album_group_key(const Song *s, char *out, size_t n) {
    if (s->albumartist[0]) {
        snprintf(out, n, "AA:%s", s->albumartist);
        return;
    }
    const char *sl = strrchr(s->path, '/');
    if (sl && sl > s->path) {
        size_t len = (size_t)(sl - s->path);
        if (len >= n - 4) len = n - 5;
        snprintf(out, n, "DIR:%.*s", (int)len, s->path);
        return;
    }
    snprintf(out, n, "DIR:");
}

/* Album tag, or the song's parent folder name when untagged. */
static void album_name(const Song *s, char *out, size_t n) {
    if (s->album[0]) { snprintf(out, n, "%s", s->album); return; }
    const char *e = strrchr(s->path, '/');
    if (!e) { snprintf(out, n, "%s", TR("未知专辑", "Unknown album")); return; }
    const char *q = e;
    while (q > s->path && q[-1] != '/') q--;
    snprintf(out, n, "%.*s", (int)(e - q), q);
    if (!out[0]) snprintf(out, n, "%s", TR("未知专辑", "Unknown album"));
}

static int cmp_title(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    int r = strcasecmp(g_songs[x].title, g_songs[y].title);
    return r ? r : x - y;
}

static int cmp_song_artist(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    int r = strcasecmp(g_songs[x].artist, g_songs[y].artist);
    if (r) return r;
    r = strcasecmp(g_songs[x].title, g_songs[y].title);
    return r ? r : x - y;
}

static int cmp_song_path(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return x - y; /* g_songs is already sorted in natural path order */
}

static int cmp_album_sort(const void *a, const void *b) {
    const Album *x = (const Album *)a, *y = (const Album *)b;
    if (g_sort_mode == SORT_ARTIST) {
        int r = strcasecmp(x->artist, y->artist);
        if (r) return r;
    } else if (g_sort_mode == SORT_PATH_OR_N) {
        if (x->n != y->n) return (y->n > x->n) - (y->n < x->n);
    }
    int r = strcasecmp(x->name, y->name);
    return r ? r : strcasecmp(x->artist, y->artist);
}
static int cmp_by_path(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return strcmp(g_songs[x].path, g_songs[y].path);
}
static int cmp_path_key(const void *key, const void *elem) {
    return strcmp((const char *)key, g_songs[*(const int *)elem].path);
}

/* ---------------- artist credits ---------------- */
typedef struct { char key[160]; char disp[128]; int album; } Pair;
static Pair *pairs; static int npairs, cappairs;
static char (*known)[160]; static int nknown, capknown;

static int cmp_str160(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }
static int cmp_pair(const void *a, const void *b) {
    const Pair *x = a, *y = b; int c = strcmp(x->key, y->key);
    if (c) return c;
    c = strcmp(x->disp, y->disp);
    return c ? c : x->album - y->album;
}
static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
static int cmp_artist(const void *a, const void *b) { return strcasecmp(((const Artist *)a)->name, ((const Artist *)b)->name); }

/* Lower-cases, drops punctuation and sorts the words, so word order and punctuation don't matter. */
static void norm_key(const char *s, char *key, size_t n) {
    char buf[256]; size_t k = 0;
    for (; *s && k < sizeof buf - 1; s++) {
        unsigned char c = (unsigned char)*s;
        if (c >= 0x80 || isalnum(c)) buf[k++] = (char)tolower(c);
        else if (c == '+') buf[k++] = '+';
        else buf[k++] = ' ';
    }
    buf[k] = 0;
    char *tok[24]; int nt = 0;
    for (char *p = strtok(buf, " "); p && nt < 24; p = strtok(NULL, " ")) tok[nt++] = p;
    for (int i = 1; i < nt; i++) for (int j = i; j > 0 && strcmp(tok[j - 1], tok[j]) > 0; j--) { char *t = tok[j]; tok[j] = tok[j - 1]; tok[j - 1] = t; }
    key[0] = 0;
    for (int i = 0; i < nt; i++) { if (i) strncat(key, " ", n - strlen(key) - 1); strncat(key, tok[i], n - strlen(key) - 1); }
}

/* Splits s at the separators in `seps` (matched case-insensitively), writing trimmed names. Returns the count. */
static int split_at(const char *s, const char *const *seps, char names[][128], int max) {
    char tmp[256]; size_t k = 0; int prev_space = 0;
    for (; *s && k < sizeof tmp - 1; s++) {                       /* brackets become spaces; runs of spaces collapse */
        char c = (*s == '(' || *s == ')' || *s == '[' || *s == ']') ? ' ' : *s;
        if (c == ' ') { if (prev_space) continue; prev_space = 1; } else prev_space = 0;
        tmp[k++] = c;
    }
    tmp[k] = 0;
    int n = 0; size_t start = 0;
    for (size_t i = 0; i <= k; i++) {
        size_t sl = 0;
        if (i < k) for (int q = 0; seps[q]; q++) { size_t l = strlen(seps[q]); if (!strncasecmp(tmp + i, seps[q], l)) { sl = l; break; } }
        if (i == k || sl) {
            size_t a = start, e = i;
            while (a < e && tmp[a] == ' ') a++;
            while (e > a && tmp[e - 1] == ' ') e--;
            if (e > a && n < max) { snprintf(names[n], 128, "%.*s", (int)(e - a), tmp + a); n++; }
            if (sl) { i += sl - 1; start = i + 1; }
        }
    }
    return n;
}

static const char *const STRONG[] = { " x ", " \xC3\x97 ", " feat. ", " feat ", " ft. ", " ft ", " featuring ", ";", NULL };
static const char *const WEAK[]   = { " & ", ", ", ",", " and ", "/", NULL };
static const char *const ALLSEP[] = { " x ", " \xC3\x97 ", " feat. ", " feat ", " ft. ", " ft ", " featuring ", ";", " & ", ", ", ",", " and ", "/", "(", ")", NULL };

static int is_known(const char *name) {
    char key[160]; norm_key(name, key, sizeof key);
    return nknown && bsearch(key, known, (size_t)nknown, 160, cmp_str160) != NULL;
}

/* The artists credited by one credit string. Words like "A x B" always split; "A & B", "A, B", "A/B" only when
   one of the names is an artist that appears alone elsewhere in the library (so "Simon & Garfunkel" stays whole). */
static int credit_names(const char *credit, char names[][128], int max) {
    char part[8][128]; int np = split_at(credit, STRONG, part, 8), n = 0;
    for (int i = 0; i < np; i++) {
        char sub[8][128]; int ns = split_at(part[i], WEAK, sub, 8), any = 0;
        for (int j = 0; j < ns && ns > 1; j++) if (is_known(sub[j])) any = 1;
        if (ns > 1 && any) for (int j = 0; j < ns && n < max; j++) snprintf(names[n++], 128, "%s", sub[j]);
        else if (n < max) snprintf(names[n++], 128, "%s", part[i]);
    }
    return n;
}

static void add_pair(const char *name, int album) {
    char key[160]; norm_key(name, key, sizeof key);
    if (!key[0]) return;
    for (int i = npairs - 1; i >= 0 && pairs[i].album == album; i--) if (!strcmp(pairs[i].key, key)) return;   /* once per album */
    if (npairs == cappairs) { cappairs = cappairs ? cappairs * 2 : 1024; pairs = realloc(pairs, (size_t)cappairs * sizeof(Pair)); }
    Pair *p = &pairs[npairs++];
    snprintf(p->key, sizeof p->key, "%s", key); snprintf(p->disp, sizeof p->disp, "%s", name); p->album = album;
}

static void collect_known(const char *s) {
    char tmp[2][128];
    if (!s[0] || split_at(s, ALLSEP, tmp, 2) != 1) return;           /* only credits with no separator at all */
    char key[160]; norm_key(s, key, sizeof key);
    if (!key[0]) return;
    if (nknown == capknown) {
        int nc = capknown ? capknown * 2 : 256;
        char (*nk)[160] = realloc(known, (size_t)nc * 160);
        if (!nk) return;
        known = nk;
        capknown = nc;
    }
    snprintf(known[nknown++], 160, "%s", key);
}

static void build_artists(void) {
    npairs = 0; nknown = 0; capknown = 0;
    for (int i = 0; i < g_nsongs; i++) { collect_known(g_songs[i].artist); collect_known(g_songs[i].albumartist); }
    if (nknown > 1) qsort(known, (size_t)nknown, 160, cmp_str160);
    for (int a = 0; a < g_nalbums; a++) {
        char names[16][128]; int nn;
        nn = credit_names(g_albums[a].artist, names, 16);
        for (int i = 0; i < nn; i++) add_pair(names[i], a);
        for (int t = 0; t < g_albums[a].n; t++) {
            nn = credit_names(g_songs[g_albums[a].songs[t]].artist, names, 16);
            for (int i = 0; i < nn; i++) add_pair(names[i], a);
        }
    }
    qsort(pairs, (size_t)npairs, sizeof(Pair), cmp_pair);
    g_artists = calloc(npairs ? (size_t)npairs : 1, sizeof(Artist)); g_nartists = 0;
    for (int i = 0; i < npairs;) {
        int j = i; while (j < npairs && !strcmp(pairs[j].key, pairs[i].key)) j++;
        /* the name used most often becomes the display name */
        int best = i, bestn = 0;
        for (int x = i; x < j;) { int y = x; while (y < j && !strcmp(pairs[y].disp, pairs[x].disp)) y++; if (y - x > bestn) { bestn = y - x; best = x; } x = y; }
        Artist *r = &g_artists[g_nartists++];
        snprintf(r->name, sizeof r->name, "%s", pairs[best].disp);
        r->albums = malloc((size_t)(j - i) * sizeof(int)); r->nalb = 0;
        for (int x = i; x < j; x++) r->albums[r->nalb++] = pairs[x].album;
        qsort(r->albums, (size_t)r->nalb, sizeof(int), cmp_int);
        int w = 0; for (int x = 0; x < r->nalb; x++) if (x == 0 || r->albums[x] != r->albums[x - 1]) r->albums[w++] = r->albums[x];
        r->nalb = w;
        for (int x = 0; x < r->nalb; x++) r->nsongs += g_albums[r->albums[x]].n;
        i = j;
    }
    qsort(g_artists, (size_t)g_nartists, sizeof(Artist), cmp_artist);
    free(pairs); pairs = NULL; npairs = cappairs = 0;
    free(known); known = NULL; nknown = capknown = 0;
}

int browse_find_song_by_path(const char *path) {
    if (!path || !path[0] || !g_by_path || g_nsongs <= 0) return -1;
    const int *hit = bsearch(path, g_by_path, (size_t)g_nsongs, sizeof(int), cmp_path_key);
    return hit ? *hit : -1;
}

void browse_build(void) {
    g_sorted = malloc((g_nsongs ? g_nsongs : 1) * sizeof(int));
    g_by_path = malloc((g_nsongs ? g_nsongs : 1) * sizeof(int));
    for (int i = 0; i < g_nsongs; i++) { g_sorted[i] = i; if (g_by_path) g_by_path[i] = i; }
    if (g_nsongs > 1) {
        qsort(g_sorted, (size_t)g_nsongs, sizeof(int), cmp_title);
        if (g_by_path) qsort(g_by_path, (size_t)g_nsongs, sizeof(int), cmp_by_path);
    }

    int n = g_nsongs;
    K *k = malloc((n ? n : 1) * sizeof(K));
    for (int i = 0; i < n; i++) {
        k[i].idx = i;
        album_name(&g_songs[i], k[i].album, sizeof k[i].album);
        album_group_key(&g_songs[i], k[i].group, sizeof k[i].group);
    }
    qsort(k, n, sizeof(K), cmpk);

    g_albums = calloc(n ? n : 1, sizeof(Album));
    for (int i = 0; i < n;) {
        int j = i;
        while (j < n && !strcasecmp(k[j].album, k[i].album) && !strcasecmp(k[j].group, k[i].group)) j++;
        Album *a = &g_albums[g_nalbums++];
        snprintf(a->name, sizeof a->name, "%s", k[i].album);
        a->n = j - i; a->songs = malloc((size_t)a->n * sizeof(int));
        for (int t = 0; t < a->n; t++) a->songs[t] = k[i + t].idx;
        const Song *s0 = &g_songs[a->songs[0]];
        if (s0->albumartist[0]) snprintf(a->artist, sizeof a->artist, "%s", s0->albumartist);
        else {
            int various = 0;
            for (int t = 1; t < a->n; t++) if (strcasecmp(g_songs[a->songs[t]].artist, s0->artist)) { various = 1; break; }
            snprintf(a->artist, sizeof a->artist, "%s", various ? TR("群星合辑", "Various artists") : s0->artist);
        }
        if (!a->artist[0]) snprintf(a->artist, sizeof a->artist, "%s", TR("未知艺人", "Unknown artist"));
        i = j;
    }
    free(k);

    /* artists: every name credited on an album's songs gets the album. A credit such as "A x B" or "A feat. B"
       is split into its names, and names that differ only in word order ("Kiara Takanashi" / "Takanashi Kiara")
       are one artist. */
    if (g_sort_mode != SORT_NAME) {
        qsort(g_albums, (size_t)g_nalbums, sizeof(Album), cmp_album_sort);
        if (g_sort_mode == SORT_ARTIST) qsort(g_sorted, (size_t)g_nsongs, sizeof(int), cmp_song_artist);
        else if (g_sort_mode == SORT_PATH_OR_N) qsort(g_sorted, (size_t)g_nsongs, sizeof(int), cmp_song_path);
    }
    build_artists();
}

void browse_set_sort(BrowseSortMode mode) {
    if ((int)mode < 0 || mode >= SORT_MODE_COUNT) mode = SORT_NAME;
    g_sort_mode = mode;
}

BrowseSortMode browse_get_sort(void) { return g_sort_mode; }

const char *browse_sort_label(BrowseSortMode mode) {
    switch (mode) {
    case SORT_ARTIST:    return TR("按艺人", "Artist");
    case SORT_PATH_OR_N: return TR("按曲数 / 路径", "Tracks / Path");
    default:             return TR("按名称", "Name");
    }
}

void browse_apply_sort(void) {
    if (g_nsongs > 0 && g_sorted) {
        if (g_sort_mode == SORT_ARTIST) qsort(g_sorted, (size_t)g_nsongs, sizeof(int), cmp_song_artist);
        else if (g_sort_mode == SORT_PATH_OR_N) qsort(g_sorted, (size_t)g_nsongs, sizeof(int), cmp_song_path);
        else qsort(g_sorted, (size_t)g_nsongs, sizeof(int), cmp_title);
    }
    if (g_nalbums > 0 && g_albums) {
        qsort(g_albums, (size_t)g_nalbums, sizeof(Album), cmp_album_sort);
        /* Rebuild artist->album indices after albums array reordered */
        for (int i = 0; i < g_nartists; i++) free(g_artists[i].albums);
        free(g_artists);
        g_artists = NULL;
        g_nartists = 0;
        build_artists();
    }
}

static int cmp_folder_entry(const void *a, const void *b) {
    const FolderEntry *x = (const FolderEntry *)a;
    const FolderEntry *y = (const FolderEntry *)b;
    if (x->is_dir != y->is_dir) return y->is_dir - x->is_dir; /* dirs first */
    return strcasecmp(x->name, y->name);
}

static size_t build_dir_prefix(const char *music_root, const char *rel_dir, char *out, size_t out_sz) {
    char root[512];
    snprintf(root, sizeof(root), "%s", music_root ? music_root : "");
    size_t rlen = strlen(root);
    while (rlen > 1 && root[rlen - 1] == '/') root[--rlen] = '\0';
    if (rel_dir && rel_dir[0]) {
        snprintf(out, out_sz, "%s/%s/", root, rel_dir);
    } else {
        snprintf(out, out_sz, "%s/", root);
    }
    return strlen(out);
}

int browse_list_dir(const char *music_root, const char *rel_dir, FolderEntry **out_entries) {
    *out_entries = NULL;
    if (g_nsongs <= 0) return 0;

    char prefix[600];
    size_t plen = build_dir_prefix(music_root, rel_dir, prefix, sizeof(prefix));

    FolderEntry *arr = NULL;
    int n = 0, cap = 0;

    for (int i = 0; i < g_nsongs; i++) {
        const char *p = g_songs[i].path;
        if (strncmp(p, prefix, plen) != 0) continue;
        const char *rest = p + plen;
        const char *sl = strchr(rest, '/');
        if (sl) {
            /* Subdirectory */
            size_t dlen = (size_t)(sl - rest);
            if (dlen == 0) continue;
            char dname[160];
            if (dlen >= sizeof(dname)) dlen = sizeof(dname) - 1;
            memcpy(dname, rest, dlen);
            dname[dlen] = '\0';

            int found = -1;
            for (int k = 0; k < n; k++) {
                if (arr[k].is_dir && strcmp(arr[k].name, dname) == 0) {
                    found = k;
                    break;
                }
            }
            if (found >= 0) {
                arr[found].song_count++;
            } else {
                if (n == cap) {
                    int ncap = cap ? cap * 2 : 32;
                    FolderEntry *na = realloc(arr, (size_t)ncap * sizeof(FolderEntry));
                    if (!na) break;
                    arr = na;
                    cap = ncap;
                }
                FolderEntry *e = &arr[n++];
                memset(e, 0, sizeof(*e));
                e->is_dir = 1;
                snprintf(e->name, sizeof(e->name), "%s", dname);
                if (rel_dir && rel_dir[0]) snprintf(e->rel_path, sizeof(e->rel_path), "%s/%s", rel_dir, dname);
                else snprintf(e->rel_path, sizeof(e->rel_path), "%s", dname);
                e->song_idx = i;
                e->song_count = 1;
            }
        } else {
            /* Direct audio file in this directory */
            if (n == cap) {
                int ncap = cap ? cap * 2 : 32;
                FolderEntry *na = realloc(arr, (size_t)ncap * sizeof(FolderEntry));
                if (!na) break;
                arr = na;
                cap = ncap;
            }
            FolderEntry *e = &arr[n++];
            memset(e, 0, sizeof(*e));
            e->is_dir = 0;
            snprintf(e->name, sizeof(e->name), "%s", g_songs[i].title[0] ? g_songs[i].title : rest);
            e->song_idx = i;
            e->song_count = 1;
        }
    }

    if (n > 1) qsort(arr, (size_t)n, sizeof(FolderEntry), cmp_folder_entry);
    *out_entries = arr;
    return n;
}

int browse_collect_dir_songs(const char *music_root, const char *rel_dir, int **out_songs) {
    *out_songs = NULL;
    if (g_nsongs <= 0) return 0;
    char prefix[600];
    size_t plen = build_dir_prefix(music_root, rel_dir, prefix, sizeof(prefix));
    int *arr = NULL, n = 0, cap = 0;
    for (int i = 0; i < g_nsongs; i++) {
        if (strncmp(g_songs[i].path, prefix, plen) == 0) {
            if (n == cap) {
                int ncap = cap ? cap * 2 : 64;
                int *na = realloc(arr, (size_t)ncap * sizeof(int));
                if (!na) break;
                arr = na;
                cap = ncap;
            }
            arr[n++] = i;
        }
    }
    *out_songs = arr;
    return n;
}

char browse_letter_bucket(const char *s) {
    if (!s || !s[0]) return '#';
    while (*s == ' ' || *s == '\t' || *s == '[' || *s == '(' || *s == '"') s++;
    unsigned char c = (unsigned char)*s;
    if (c == 0) return '#';
    if (c >= 'a' && c <= 'z') return (char)(c - 'a' + 'A');
    if (c >= 'A' && c <= 'Z') return (char)c;
    if (c >= 0x80) return '*'; /* CJK / non-ASCII bucket */
    return '#';
}

void browse_free(void) {
    for (int i = 0; i < g_nalbums; i++) free(g_albums[i].songs);
    for (int i = 0; i < g_nartists; i++) free(g_artists[i].albums);
    free(g_albums); free(g_artists); free(g_sorted); free(g_by_path);
    g_albums = NULL; g_artists = NULL; g_sorted = NULL; g_by_path = NULL; g_nalbums = g_nartists = 0;
}
