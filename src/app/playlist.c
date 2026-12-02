#define _GNU_SOURCE
#include "../app_state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---------- playlists (playlists.cfg: a "#Name" line, then one song path per line) ---------- */
Playlist *pls = NULL;
int       npl = 0;
static int plcap = 0;

/* The open playlist's songs as library indices (songs no longer in the library are skipped);
   plv_pi = index in the playlist file. */
int *plv_song = NULL;
int *plv_pi = NULL;
int  plv_n = 0;
static int plv_cap = 0;

static uint8_t *fav_flags = NULL;
static int      fav_flags_n = 0;
static int      fav_flags_dirty = 1;

void fav_invalidate(void) {
    fav_flags_dirty = 1;
}

void pl_save(void) {
    FILE *f = fopen("playlists.cfg.tmp", "w");
    if (!f) return;
    for (int i = 0; i < npl; i++) {
        fprintf(f, "#%s\n", pls[i].name);
        for (int j = 0; j < pls[i].n; j++) fprintf(f, "%s\n", pls[i].p[j]);
    }
    fflush(f);
    fclose(f);
    rename("playlists.cfg.tmp", "playlists.cfg");
}

int pl_new(const char *name) {                         /* returns the new playlist's index, or -1 */
    if (npl == plcap) {
        int nc = plcap ? plcap * 2 : 8;
        Playlist *np = realloc(pls, (size_t)nc * sizeof *np);
        if (!np) return -1;
        pls = np;
        plcap = nc;
    }
    memset(&pls[npl], 0, sizeof pls[npl]);
    snprintf(pls[npl].name, sizeof pls[npl].name, "%s", name);
    return npl++;
}

int pl_add_path(int pi, const char *path) {            /* 1 added, 0 already there, -1 error */
    Playlist *P = &pls[pi];
    for (int j = 0; j < P->n; j++) if (!strcmp(P->p[j], path)) return 0;
    if (P->n == P->cap) {
        int nc = P->cap ? P->cap * 2 : 16;
        char **np = realloc(P->p, (size_t)nc * sizeof *np);
        if (!np) return -1;
        P->p = np;
        P->cap = nc;
    }
    P->p[P->n] = strdup(path);
    if (!P->p[P->n]) return -1;
    P->n++;
    return 1;
}

void pl_remove_at(int pi, int j) {
    Playlist *P = &pls[pi];
    free(P->p[j]);
    memmove(&P->p[j], &P->p[j + 1], (size_t)(P->n - j - 1) * sizeof *P->p);
    P->n--;
    fav_invalidate();
}

void pl_delete(int pi) {
    for (int j = 0; j < pls[pi].n; j++) free(pls[pi].p[j]);
    free(pls[pi].p);
    memmove(&pls[pi], &pls[pi + 1], (size_t)(npl - pi - 1) * sizeof *pls);
    npl--;
    fav_invalidate();
}

void pl_free_all(void) {
    free(fav_flags); fav_flags = NULL; fav_flags_n = 0; fav_flags_dirty = 1;
    free(plv_song); plv_song = NULL;
    free(plv_pi); plv_pi = NULL; plv_n = 0; plv_cap = 0;
    for (int i = 0; i < npl; i++) {
        for (int j = 0; j < pls[i].n; j++) free(pls[i].p[j]);
        free(pls[i].p);
    }
    free(pls); pls = NULL; npl = 0; plcap = 0;
}

void pl_load(void) {
    FILE *f = fopen("playlists.cfg", "r");
    if (!f) return;
    char line[700];
    int cur = -1;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0]) continue;
        if (line[0] == '#') cur = pl_new(line + 1);
        else if (cur >= 0) pl_add_path(cur, line);
    }
    fclose(f);
    fav_invalidate();
}

void plv_rebuild(int pi) {
    plv_n = 0;
    if (pi < 0 || pi >= npl) return;
    Playlist *P = &pls[pi];
    if (P->n > plv_cap) {
        int *a = realloc(plv_song, (size_t)P->n * sizeof(int));
        int *b = realloc(plv_pi, (size_t)P->n * sizeof(int));
        if (a) plv_song = a;
        if (b) plv_pi = b;
        if (!a || !b) return;
        plv_cap = P->n;
    }
    for (int j = 0; j < P->n; j++) {
        int i = browse_find_song_by_path(P->p[j]);
        if (i >= 0) {
            plv_song[plv_n] = i;
            plv_pi[plv_n] = j;
            plv_n++;
        }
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

int fav_is_song(int song) {
    if (song < 0 || song >= g_nsongs) return 0;
    if (fav_flags_dirty || fav_flags_n != g_nsongs) fav_rebuild_flags();
    return (fav_flags && song < fav_flags_n) ? (int)fav_flags[song] : 0;
}

int fav_toggle_song(int song) {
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
