#define _GNU_SOURCE
#include "browse.h"
#include "browse_internal.h"
#include "library.h"
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <ctype.h>

typedef struct { char key[160]; char disp[128]; int album; } Pair;
static Pair *pairs; static int npairs, cappairs;
static char (*known)[160]; static int nknown, capknown;

typedef struct { const char *str; size_t len; } Sep;
#define SEP(s) { s, sizeof(s) - 1 }

static const Sep STRONG[] = {
    SEP(" x "), SEP(" \xC3\x97 "), SEP(" feat. "), SEP(" feat "),
    SEP(" ft. "), SEP(" ft "), SEP(" featuring "), SEP(";"), { NULL, 0 }
};
static const Sep WEAK[] = {
    SEP(" & "), SEP(", "), SEP(","), SEP(" and "), SEP("/"), { NULL, 0 }
};
static const Sep ALLSEP[] = {
    SEP(" x "), SEP(" \xC3\x97 "), SEP(" feat. "), SEP(" feat "),
    SEP(" ft. "), SEP(" ft "), SEP(" featuring "), SEP(";"),
    SEP(" & "), SEP(", "), SEP(","), SEP(" and "), SEP("/"),
    SEP("("), SEP(")"), { NULL, 0 }
};

static int cmp_str160(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

static int cmp_pair(const void *a, const void *b) {
    const Pair *x = a, *y = b;
    int c = strcmp(x->key, y->key);
    if (c) return c;
    c = strcmp(x->disp, y->disp);
    return c ? c : x->album - y->album;
}

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

static int cmp_artist(const void *a, const void *b) {
    return strcasecmp(((const Artist *)a)->name, ((const Artist *)b)->name);
}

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
    char *sv = NULL;
    for (char *p = strtok_r(buf, " ", &sv); p && nt < 24; p = strtok_r(NULL, " ", &sv)) tok[nt++] = p;
    for (int i = 1; i < nt; i++) {
        for (int j = i; j > 0 && strcmp(tok[j - 1], tok[j]) > 0; j--) {
            char *t = tok[j]; tok[j] = tok[j - 1]; tok[j - 1] = t;
        }
    }
    if (n == 0) return;
    size_t pos = 0;
    key[0] = 0;
    for (int i = 0; i < nt && pos + 1 < n; i++) {
        if (i && pos + 1 < n) key[pos++] = ' ';
        size_t tl = strlen(tok[i]);
        if (pos + tl >= n) tl = n - 1 - pos;
        memcpy(key + pos, tok[i], tl);
        pos += tl;
    }
    key[pos] = 0;
}

/* Splits s at the separators in `seps` (matched case-insensitively), writing trimmed names. Returns the count. */
static int split_at(const char *s, const Sep *seps, char names[][128], int max) {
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
        if (i < k) {
            for (int q = 0; seps[q].str; q++) {
                size_t l = seps[q].len;
                if (i + l <= k && !strncasecmp(tmp + i, seps[q].str, l)) { sl = l; break; }
            }
        }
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
        for (int j = 0; j < ns && ns > 1; j++) if (is_known(sub[j])) { any = 1; break; }
        if (ns > 1 && any) for (int j = 0; j < ns && n < max; j++) snprintf(names[n++], 128, "%s", sub[j]);
        else if (n < max) snprintf(names[n++], 128, "%s", part[i]);
    }
    return n;
}

static void add_pair(const char *name, int album) {
    char key[160]; norm_key(name, key, sizeof key);
    if (!key[0]) return;
    for (int i = npairs - 1; i >= 0 && pairs[i].album == album; i--) if (!strcmp(pairs[i].key, key)) return;   /* once per album */
    if (npairs == cappairs) {
        int nc = cappairs ? cappairs * 2 : 1024;
        Pair *np = realloc(pairs, (size_t)nc * sizeof(Pair));
        if (!np) return;
        pairs = np;
        cappairs = nc;
    }
    Pair *p = &pairs[npairs++];
    snprintf(p->key, sizeof p->key, "%s", key);
    snprintf(p->disp, sizeof p->disp, "%s", name);
    p->album = album;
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

void browse_build_artists(void) {
    npairs = 0; nknown = 0; capknown = 0;
    for (int i = 0; i < g_nsongs; i++) {
        collect_known(g_songs[i].artist);
        collect_known(g_songs[i].albumartist);
    }
    if (nknown > 1) {
        qsort(known, (size_t)nknown, 160, cmp_str160);
        int w = 1;
        for (int i = 1; i < nknown; i++) {
            if (strcmp(known[i], known[w - 1]) != 0) {
                if (w != i) memcpy(known[w], known[i], 160);
                w++;
            }
        }
        nknown = w;
    }
    for (int a = 0; a < g_nalbums; a++) {
        char names[16][128]; int nn;
        nn = credit_names(g_albums[a].artist, names, 16);
        for (int i = 0; i < nn; i++) add_pair(names[i], a);
        for (int t = 0; t < g_albums[a].n; t++) {
            nn = credit_names(g_songs[g_albums[a].songs[t]].artist, names, 16);
            for (int i = 0; i < nn; i++) add_pair(names[i], a);
        }
    }
    if (npairs > 1) qsort(pairs, (size_t)npairs, sizeof(Pair), cmp_pair);
    g_artists = calloc(npairs ? (size_t)npairs : 1, sizeof(Artist));
    g_nartists = 0;
    if (g_artists) {
        for (int i = 0; i < npairs;) {
            int j = i;
            while (j < npairs && !strcmp(pairs[j].key, pairs[i].key)) j++;
            /* the name used most often becomes the display name */
            int best = i, bestn = 0;
            for (int x = i; x < j;) {
                int y = x;
                while (y < j && !strcmp(pairs[y].disp, pairs[x].disp)) y++;
                if (y - x > bestn) { bestn = y - x; best = x; }
                x = y;
            }
            Artist *r = &g_artists[g_nartists++];
            snprintf(r->name, sizeof r->name, "%s", pairs[best].disp);
            r->albums = malloc((size_t)(j - i) * sizeof(int));
            r->nalb = 0;
            if (r->albums) {
                for (int x = i; x < j; x++) r->albums[r->nalb++] = pairs[x].album;
                if (r->nalb > 1) qsort(r->albums, (size_t)r->nalb, sizeof(int), cmp_int);
                int w = 0;
                for (int x = 0; x < r->nalb; x++) if (x == 0 || r->albums[x] != r->albums[x - 1]) r->albums[w++] = r->albums[x];
                r->nalb = w;
                for (int x = 0; x < r->nalb; x++) r->nsongs += g_albums[r->albums[x]].n;
            }
            i = j;
        }
        if (g_nartists > 1) qsort(g_artists, (size_t)g_nartists, sizeof(Artist), cmp_artist);
    }
    free(pairs); pairs = NULL; npairs = cappairs = 0;
    free(known); known = NULL; nknown = capknown = 0;
}
