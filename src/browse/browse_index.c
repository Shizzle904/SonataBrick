#define _GNU_SOURCE
#include "browse.h"
#include "browse_internal.h"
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

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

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

static int cmp_album_idx(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    int r = cmp_album_sort(&g_albums[x], &g_albums[y]);
    return r ? r : x - y;
}

static int cmp_by_path(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return strcmp(g_songs[x].path, g_songs[y].path);
}

static int cmp_path_key(const void *key, const void *elem) {
    return strcmp((const char *)key, g_songs[*(const int *)elem].path);
}

int browse_find_song_by_path(const char *path) {
    if (!path || !path[0] || !g_by_path || g_nsongs <= 0) return -1;
    const int *hit = bsearch(path, g_by_path, (size_t)g_nsongs, sizeof(int), cmp_path_key);
    return hit ? *hit : -1;
}

void browse_build(void) {
    g_sorted = malloc((g_nsongs ? (size_t)g_nsongs : 1) * sizeof(int));
    g_by_path = malloc((g_nsongs ? (size_t)g_nsongs : 1) * sizeof(int));
    for (int i = 0; i < g_nsongs; i++) {
        if (g_sorted) g_sorted[i] = i;
        if (g_by_path) g_by_path[i] = i;
    }
    if (g_nsongs > 1) {
        if (g_sorted) {
            if (g_sort_mode == SORT_ARTIST)
                qsort(g_sorted, (size_t)g_nsongs, sizeof(int), cmp_song_artist);
            else if (g_sort_mode != SORT_PATH_OR_N)
                qsort(g_sorted, (size_t)g_nsongs, sizeof(int), cmp_title);
            /* SORT_PATH_OR_N is already 0..g_nsongs-1 (natural path order) */
        }
        if (g_by_path) qsort(g_by_path, (size_t)g_nsongs, sizeof(int), cmp_by_path);
    }

    int n = g_nsongs;
    K *k = malloc((n ? (size_t)n : 1) * sizeof(K));
    if (k) {
        for (int i = 0; i < n; i++) {
            k[i].idx = i;
            album_name(&g_songs[i], k[i].album, sizeof k[i].album);
            album_group_key(&g_songs[i], k[i].group, sizeof k[i].group);
        }
        if (n > 1) qsort(k, (size_t)n, sizeof(K), cmpk);
    }

    g_albums = calloc(n ? (size_t)n : 1, sizeof(Album));
    g_nalbums = 0;
    if (g_albums && k) {
        for (int i = 0; i < n;) {
            int j = i;
            while (j < n && !strcasecmp(k[j].album, k[i].album) && !strcasecmp(k[j].group, k[i].group)) j++;
            Album *a = &g_albums[g_nalbums++];
            snprintf(a->name, sizeof a->name, "%s", k[i].album);
            a->n = j - i;
            a->songs = malloc((size_t)a->n * sizeof(int));
            if (a->songs) {
                for (int t = 0; t < a->n; t++) a->songs[t] = k[i + t].idx;
                const Song *s0 = &g_songs[a->songs[0]];
                if (s0->albumartist[0]) snprintf(a->artist, sizeof a->artist, "%s", s0->albumartist);
                else {
                    int various = 0;
                    for (int t = 1; t < a->n; t++) if (strcasecmp(g_songs[a->songs[t]].artist, s0->artist)) { various = 1; break; }
                    snprintf(a->artist, sizeof a->artist, "%s", various ? TR("群星合辑", "Various artists") : s0->artist);
                }
            } else {
                a->n = 0;
            }
            if (!a->artist[0]) snprintf(a->artist, sizeof a->artist, "%s", TR("未知艺人", "Unknown artist"));
            i = j;
        }
    }
    free(k);

    /* artists: every name credited on an album's songs gets the album. A credit such as "A x B" or "A feat. B"
       is split into its names, and names that differ only in word order ("Kiara Takanashi" / "Takanashi Kiara")
       are one artist. */
    if (g_nalbums > 1 && g_sort_mode != SORT_NAME) {
        qsort(g_albums, (size_t)g_nalbums, sizeof(Album), cmp_album_sort);
    }
    browse_build_artists();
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
        if (g_sort_mode == SORT_ARTIST) {
            if (g_nsongs > 1) qsort(g_sorted, (size_t)g_nsongs, sizeof(int), cmp_song_artist);
        } else if (g_sort_mode == SORT_PATH_OR_N) {
            for (int i = 0; i < g_nsongs; i++) g_sorted[i] = i;
        } else {
            if (g_nsongs > 1) qsort(g_sorted, (size_t)g_nsongs, sizeof(int), cmp_title);
        }
    }
    if (g_nalbums > 1 && g_albums) {
        int *order = malloc((size_t)g_nalbums * sizeof(int));
        int *old_to_new = malloc((size_t)g_nalbums * sizeof(int));
        Album *new_albums = malloc((size_t)g_nalbums * sizeof(Album));
        if (order && old_to_new && new_albums) {
            for (int i = 0; i < g_nalbums; i++) order[i] = i;
            qsort(order, (size_t)g_nalbums, sizeof(int), cmp_album_idx);
            for (int i = 0; i < g_nalbums; i++) {
                old_to_new[order[i]] = i;
                new_albums[i] = g_albums[order[i]];
            }
            free(g_albums);
            g_albums = new_albums;
            /* Remap old_album_idx -> new_album_idx in g_artists in O(nalbums + sum(nalb)) */
            for (int a = 0; a < g_nartists; a++) {
                Artist *ar = &g_artists[a];
                for (int j = 0; j < ar->nalb; j++) {
                    ar->albums[j] = old_to_new[ar->albums[j]];
                }
                if (ar->nalb > 1) qsort(ar->albums, (size_t)ar->nalb, sizeof(int), cmp_int);
            }
            free(order);
            free(old_to_new);
        } else {
            free(order);
            free(old_to_new);
            free(new_albums);
            qsort(g_albums, (size_t)g_nalbums, sizeof(Album), cmp_album_sort);
            for (int i = 0; i < g_nartists; i++) free(g_artists[i].albums);
            free(g_artists);
            g_artists = NULL;
            g_nartists = 0;
            browse_build_artists();
        }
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

/* First index in g_by_path whose path is >= prefix (by prefix length plen). */
static int lower_bound_prefix(const char *prefix, size_t plen) {
    int lo = 0, hi = g_nsongs;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (strncmp(g_songs[g_by_path[mid]].path, prefix, plen) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

int browse_list_dir(const char *music_root, const char *rel_dir, FolderEntry **out_entries) {
    *out_entries = NULL;
    if (g_nsongs <= 0 || !g_by_path) return 0;

    char prefix[600];
    size_t plen = build_dir_prefix(music_root, rel_dir, prefix, sizeof(prefix));
    int lo = lower_bound_prefix(prefix, plen);

    FolderEntry *arr = NULL;
    int n = 0, cap = 0;
    int last_dir_idx = -1;

    for (int idx = lo; idx < g_nsongs; idx++) {
        int i = g_by_path[idx];
        const char *p = g_songs[i].path;
        if (strncmp(p, prefix, plen) != 0) break;
        const char *rest = p + plen;
        const char *sl = strchr(rest, '/');
        if (sl) {
            /* Subdirectory: in g_by_path lexicographical order, all songs under <prefix><dname>/ are contiguous */
            size_t dlen = (size_t)(sl - rest);
            if (dlen == 0) continue;
            char dname[160];
            if (dlen >= sizeof(dname)) dlen = sizeof(dname) - 1;
            memcpy(dname, rest, dlen);
            dname[dlen] = '\0';

            if (last_dir_idx >= 0 && strcmp(arr[last_dir_idx].name, dname) == 0) {
                arr[last_dir_idx].song_count++;
                if (i < arr[last_dir_idx].song_idx) arr[last_dir_idx].song_idx = i;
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
                last_dir_idx = n - 1;
            }
        } else {
            /* Direct audio file in this directory */
            last_dir_idx = -1;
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
    if (g_nsongs <= 0 || !g_by_path) return 0;
    char prefix[600];
    size_t plen = build_dir_prefix(music_root, rel_dir, prefix, sizeof(prefix));
    int lo = lower_bound_prefix(prefix, plen);
    int *arr = NULL, n = 0, cap = 0;
    for (int idx = lo; idx < g_nsongs; idx++) {
        int i = g_by_path[idx];
        if (strncmp(g_songs[i].path, prefix, plen) != 0) break;
        if (n == cap) {
            int ncap = cap ? cap * 2 : 64;
            int *na = realloc(arr, (size_t)ncap * sizeof(int));
            if (!na) break;
            arr = na;
            cap = ncap;
        }
        arr[n++] = i;
    }
    if (n > 1) qsort(arr, (size_t)n, sizeof(int), cmp_int);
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
