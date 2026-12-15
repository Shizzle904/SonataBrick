#define _GNU_SOURCE
#include "../app_state.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

/* ---------- search screen (menu > Search songs) ---------- */
static Kbd    skb;
static int    sfocus, sres[400], snres, ssel, srow;
static int    search_dirty = 0;
static Uint32 search_dirty_ms = 0;
#define SEARCH_DEBOUNCE_MS 80u

static void search_update(void) {
    search_dirty = 0;
    snres = 0; ssel = 0; srow = 0;
    char buf[200]; snprintf(buf, sizeof buf, "%s", skb.text);
    char *tok[8]; int nt = 0;
    char *saveptr = NULL;
    for (char *p = strtok_r(buf, " ", &saveptr); p && nt < 8; p = strtok_r(NULL, " ", &saveptr)) tok[nt++] = p;
    if (!nt) return;
    for (int q = 0; q < g_nsongs && snres < 400; q++) {
        int i = g_sorted[q]; const Song *s = &g_songs[i]; int ok = 1;
        for (int t = 0; t < nt && ok; t++)
            ok = strcasestr(s->title, tok[t]) || strcasestr(s->artist, tok[t]) || strcasestr(s->album, tok[t]) || strcasestr(s->albumartist, tok[t]);
        if (ok) sres[snres++] = i;
    }
}

void search_reset(void) {
    snres = 0;
    ssel = 0;
    srow = 0;
    skb.text[0] = 0;
    skb.cur = 0;
    search_dirty = 0;
}

void search_open(void) {
    sfocus = 0;
    scr = SCR_SEARCH;
}

int search_selected_song(void) {
    return (sfocus == 1 && snres > 0 && ssel >= 0 && ssel < snres) ? sres[ssel] : -1;
}

/* P8: 80ms search debounce — runs strcasestr scan once typing settles */
void search_poll_debounce(Uint32 now) {
    if (!search_dirty) return;
    if ((Uint32)(now - search_dirty_ms) < SEARCH_DEBOUNCE_MS) return;
    search_update();
    dirty = 1;
}

void draw_search(void) {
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

void search_press(int bt) {
    if (sfocus == 0) {
        if (bt == BT_START) {
            if (search_dirty) search_update();
            if (snres) sfocus = 1;
            return;
        }
        int r = kbd_press(&skb, bt, 1);
        if (r == KR_CHANGED) {
            search_dirty = 1;
            search_dirty_ms = SDL_GetTicks();
        }
        else if (r == KR_CANCEL) { search_dirty = 0; scr = SCR_GRID; }
        else if (r == KR_SUBMIT) { skb.text[0] = 0; skb.cur = 0; search_update(); }          /* the "Clear" button */
        else if (r == KR_RIGHT) {
            if (search_dirty) search_update();
            if (snres) sfocus = 1;
        }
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
