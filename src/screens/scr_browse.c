#define _GNU_SOURCE
#include "../app_state.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---------- browse model: tabs + drill-down views ---------- */
View vs[8], saved_root[NTABS];
int  vd, tab;

void grid_layout(void) {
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

void reset_roots(void) {
    saved_root[0] = (View){ VK_ALBUMS, 0, 0, 0 };
    saved_root[1] = (View){ VK_ARTISTS, 0, 0, 0 };
    saved_root[2] = (View){ VK_SONGS, 0, 0, 0 };
    saved_root[3] = (View){ VK_FOLDERS, 0, 0, 0 };
    saved_root[4] = (View){ VK_PLAYLISTS, 0, 0, 0 };
    saved_root[5] = (View){ VK_DOWNLOAD, 0, 0, 0 };
    memset(g_dir_stack, 0, sizeof(g_dir_stack));
    folder_invalidate();
}

int on_dl(void) {
    return scr == SCR_GRID && vd == 0 && vs[0].kind == VK_DOWNLOAD;
}

int mini_bar_active(void) {
    return scr == SCR_GRID && sn.valid && !(vd == 0 && vs[0].kind == VK_DOWNLOAD);
}

static int is_grid(int kind) {
    return kind != VK_SONGS && kind != VK_ALBUM_SONGS && kind != VK_PL_SONGS && kind != VK_FOLDERS;
}

int view_n(const View *v) {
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

int album_of(const View *v, int i) {
    return v->kind == VK_ALBUMS ? i : g_artists[v->param].albums[i];
}

int song_of(const View *v, int i) {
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

int browse_visible_rows(void) {
    int mini_h = mini_bar_active() ? S(38) : 0;
    int area_h = H - S(60) - S(40) - mini_h;
    int r = g_lrow > 0 ? area_h / g_lrow : 1;
    return r < 1 ? 1 : r;
}

void draw_header(const View *v, int n) {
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

void draw_browse(void) {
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

static void push_view(int kind, int param) {
    if (vd >= 7) return;
    art_loader_clear_thumbs();
    vd++; vs[vd] = (View){ kind, param, 0, 0 };
}

void switch_tab(int d) {
    art_loader_clear_thumbs();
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

void browse_press(int bt) {
    View *v = &vs[vd];
    int n = view_n(v), grid = is_grid(v->kind);
    if (v->kind == VK_DOWNLOAD) { dl_press(bt); return; }
    if (v->kind == VK_PLAYLISTS) { pl_press(bt); return; }
    if (n <= 0 && bt != BT_B && bt != BT_L1 && bt != BT_R1) return;
    int lvis_cur = browse_visible_rows();
    switch (bt) {
    case BT_LEFT:  if (grid) { if (v->sel > 0) v->sel--; } else { art_loader_clear_thumbs(); v->sel -= lvis_cur; if (v->sel < 0) v->sel = 0; } break;
    case BT_RIGHT: if (grid) { if (v->sel < n - 1) v->sel++; } else { art_loader_clear_thumbs(); v->sel += lvis_cur; if (v->sel >= n) v->sel = n - 1; } break;
    case BT_UP:    if (grid) { if (v->sel >= g_cols) v->sel -= g_cols; } else if (v->sel > 0) v->sel--; break;
    case BT_DOWN:  if (grid) v->sel = v->sel + g_cols < n ? v->sel + g_cols : n - 1;
                   else if (v->sel < n - 1) v->sel++;
                   break;
    case BT_L1: case BT_R1: {
        int d = bt == BT_R1 ? 1 : -1;
        if (vd == 0) switch_tab(d);
        else { art_loader_clear_thumbs(); v->sel += d * (grid ? g_cols * g_vis : lvis_cur); if (v->sel < 0) v->sel = 0; if (v->sel >= n) v->sel = n - 1; }
        break; }
    case BT_L2: art_loader_clear_thumbs(); browse_jump_letter(v, n, -1); break;
    case BT_R2: art_loader_clear_thumbs(); browse_jump_letter(v, n, 1); break;
    case BT_B: if (vd > 0) { art_loader_clear_thumbs(); vd--; } break;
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

/* ---------- playlist name screen (SCR_PLNAME) ---------- */
static Kbd plkb;
static int plname_song = -1, plname_ret = SCR_GRID;

void plname_open(int song, int ret) {
    memset(&plkb, 0, sizeof plkb);
    plname_song = song;
    plname_ret = ret;
    scr = SCR_PLNAME;
}

void draw_plname(void) {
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

void plname_press(int bt) {
    int r = kbd_press(&plkb, bt, 0);
    if (r == KR_CANCEL) { scr = plname_ret; return; }
    if (r != KR_SUBMIT) return;
    char name[64]; const char *a = plkb.text; while (*a == ' ') a++;
    snprintf(name, sizeof name, "%s", a);
    size_t n = utf8_trim_incomplete(name, strlen(name));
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
