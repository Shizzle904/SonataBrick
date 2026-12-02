#define _GNU_SOURCE
#include "../app_state.h"
#include <stdio.h>
#include <string.h>

extern void switch_tab(int d);

/* ---------- download tab (yt-dlp) ---------- */
int ds = DS_HOME;
static int ds_sel, ds_top, dfocus, dsel, drow, dprev_state;
static Kbd dlkb, urlkb;
static char dl_flash[120];
static Uint32 dl_flash_t;
static DlResult dres[DL_MAXRES];
static int dres_n, dres_state;
static DlJob djob[DL_MAXJOB];
static int djob_n;
#define DS_NITEMS 5

void dl_flash_msg(const char *m) {
    snprintf(dl_flash, sizeof dl_flash, "%s", m);
    dl_flash_t = SDL_GetTicks();
}

int dl_has_flash(void) {
    return dl_flash[0] != 0;
}

void draw_dl(void) {
    int bgr, bgg, bgb; theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    anim = 0; glow_target(pick_color(0x00DCFF)); glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    dres_n = dl_get_results(dres, DL_MAXRES, &dres_state);
    djob_n = dl_get_jobs(djob, DL_MAXJOB);
    if (dl_flash[0] && SDL_GetTicks() - dl_flash_t > 3500) dl_flash[0] = 0;
    int gr = (int)gcol[0], gg = (int)gcol[1], gb = (int)gcol[2];
    int top = S(60), rowh = S(78), x = S(28), w = W - S(56), vis = (H - top - S(40) - S(10)) / rowh;
    const char *title = "", *hint = ""; char rt[64] = "";
    if (ds == DS_HOME) {
        const char *ds_items[DS_NITEMS] = {
            TR("搜索 YouTube Music", "Search YouTube Music"),
            TR("输入链接或视频 ID", "Enter URL or video ID"),
            TR("导入 Music/Downloads/links.txt", "Import links.txt from Music/Downloads"),
            TR("下载队列", "Download queue"),
            TR("更新下载器 (yt-dlp)", "Update downloader (yt-dlp)")
        };
        int act = 0; for (int i = 0; i < djob_n; i++) if (djob[i].state < 2) act++;
        for (int i = 0; i < DS_NITEMS; i++) {
            int y = top + S(8) + i * rowh; char lb[128];
            if (i == 3) snprintf(lb, sizeof lb, TR("下载队列  (进行中 %d / 共 %d)", "Download queue  (%d active, %d total)"), act, djob_n);
            else snprintf(lb, sizeof lb, "%s", ds_items[i]);
            draw_text(F_L, lb, x + S(20), y + S(16), w - S(40), 0, i == ds_sel ? WHITE : GRAY);
            if (i == ds_sel) glow_rect(x - S(8), y, w + S(16), rowh - S(10));
        }
        char us[200]; int ust = 0; dl_update_status(us, sizeof us, &ust);
        int yb = top + S(8) + DS_NITEMS * rowh + S(6);
        draw_text(F_S, TR("下载为带标签与封面的 320 kbps MP3 \xE2\x86\x92 Music/Downloads（需开启 Wi-Fi）",
                          "MP3 320 kbps with tags and cover art \xE2\x86\x92 Music/Downloads.  Wi-Fi must be on."),
                  x + S(20), yb, w - S(40), 0, DIM);
        if (ust) draw_text(F_S, us, x + S(20), yb + S(30), w - S(40), 0, GRAY);
        if (!dl_available()) draw_text(F_S, TR("缺少下载组件: bin/yt-dlp、bin/ffmpeg、bin/qjs",
                                               "Downloader files missing: bin/yt-dlp, bin/ffmpeg, bin/qjs (rebuild the package)"),
                                       x + S(20), yb + S(60), w - S(40), 0, (SDL_Color){ 255, 110, 110, 255 });
        hint = TR("A 选择   L1/R1 切页   MENU 菜单", "A Select   L1/R1 Tabs   MENU Options");
    } else if (ds == DS_KEYS) {
        title = TR("输入链接或视频 ID", "Enter URL or video ID");
        int kw = S(86), kh = S(74), x0 = (W - 10 * kw) / 2;
        kbd_box(&urlkb, x0, top + S(24), 10 * kw, S(60), 1, "https://music.youtube.com/watch?v=...");
        kbd_draw(&urlkb, x0, top + S(110), kw, kh, 1, TR("确定", "OK"), TR("返回", "Back"));
        hint = TR("A 输入   B 退格   X 空格   Y 切换键盘   L1/R1 光标   L2 退出   START 确定",
                  "A Type   B Delete   X Space   Y Layer   L1/R1 Cursor   L2 Exit   START OK");
    } else if (ds == DS_SEARCH) {
        title = TR("搜索 YouTube Music", "Search YouTube Music");
        if (dres_n) snprintf(rt, sizeof rt, TR("%d 条结果", "%d results"), dres_n);
        if (dprev_state == 1 && dres_state == 2 && dres_n) { dfocus = 1; dsel = 0; drow = 0; }   /* results just arrived */
        dprev_state = dres_state;
        int lw = W / 2, bot = H - S(40);
        kbd_box(&dlkb, S(16), top + S(14), lw - S(32), S(56), dfocus == 0, TR("歌曲名或艺人", "Song or artist"));
        int kw = (lw - S(32)) / 10, kh = S(78);
        kbd_draw(&dlkb, S(16), top + S(86), kw, kh, dfocus == 0, TR("搜索", "Search"), TR("返回", "Back"));
        fill(lw, top + S(10), 1, bot - top - S(20), gr, gg, gb, 70);
        int gx0 = lw + S(10), gw = W - gx0 - S(16), gtop = top + S(10), rh = S(72), vr = (bot - gtop) / rh;
        int cx0 = gx0 + gw / 2;
        if (dres_state == 1) draw_text(F_M, TR("搜索中...", "Searching..."), cx0, H / 2 - S(20), 0, 1, WHITE);
        else if (dres_state == 3 && !dres_n) {
            draw_text(F_M, TR("无搜索结果", "No results"), cx0, H / 2 - S(40), 0, 1, WHITE);
            draw_text(F_S, TR("请检查 Wi-Fi 或尝试「更新下载器」", "Check Wi-Fi, or run \"Update downloader\""), cx0, H / 2, gw - S(20), 1, GRAY);
        }
        else if (!dres_n) draw_text(F_S, TR("输入歌名或艺人，按 START 开始搜索", "Type a song or artist, then press START"), cx0, H / 2 - S(10), gw - S(20), 1, DIM);
        else {
            if (dsel >= dres_n) dsel = dres_n - 1;
            if (dsel < drow) drow = dsel;
            if (dsel >= drow + vr) drow = dsel - vr + 1;
            for (int i = drow; i < dres_n && i < drow + vr; i++) {
                int y = gtop + (i - drow) * rh, sel = (i == dsel && dfocus == 1);
                const char *chn = dres[i].channel[0] ? dres[i].channel : dres[i].artist;
                char dur[16] = ""; if (dres[i].dur > 0) snprintf(dur, sizeof dur, "%d:%02d", dres[i].dur / 60, dres[i].dur % 60);
                if (dur[0]) draw_text(F_S, dur, gx0 + gw - S(14), y + S(12), 0, 2, sel ? GRAY : DIM);
                if (sel) draw_text_marquee(F_M, dres[i].title, gx0 + S(14), y + S(6), gw - S(34) - (dur[0] ? S(70) : 0), WHITE);
                else draw_text(F_M, dres[i].title, gx0 + S(14), y + S(6), gw - S(34) - (dur[0] ? S(70) : 0), 0, GRAY);
                draw_text(F_S, chn, gx0 + S(14), y + S(38), gw - S(34), 0, sel ? GRAY : DIM);
                if (sel) glow_rect(gx0, y, gw - S(6), rh - S(6));
            }
            draw_scrollbar(W - S(10), gtop + S(6), bot - gtop - S(12), (float)drow, vr, dres_n);
        }
        hint = dfocus == 0
            ? TR("A 输入   B 退格   X 空格   Y 切换键盘   L1/R1 光标   L2 退出   START 搜索",
                 "A Type   B Delete   X Space   Y Layer   L1/R1 Cursor   L2 Exit   START Search")
            : TR("A 下载   X 全部下载   Y 查看队列   B / 左 回到键盘",
                 "A Download   X Download all   Y Queue   B / Left Keyboard");
    } else {
        title = TR("下载队列", "Download queue"); snprintf(rt, sizeof rt, TR("共 %d 项", "%d total"), djob_n);
        if (djob_n == 0) draw_text(F_M, TR("暂无下载任务", "Nothing queued yet"), W / 2, H / 2 - S(20), 0, 1, GRAY);
        else {
            if (ds_sel < ds_top) ds_top = ds_sel;
            if (ds_sel >= ds_top + vis) ds_top = ds_sel - vis + 1;
            for (int i = ds_top; i < djob_n && i < ds_top + vis; i++) {
                int y = top + S(8) + (i - ds_top) * rowh; char sb[220];
                const char *sname[4] = { TR("排队中", "Queued"), "", TR("已完成", "Done"), TR("失败", "Failed") };
                if (djob[i].state == 1) snprintf(sb, sizeof sb, "%d%%  %s", djob[i].pct, djob[i].msg);
                else if (djob[i].state == 0) snprintf(sb, sizeof sb, "%s", sname[0]);
                else snprintf(sb, sizeof sb, "%s: %s", sname[djob[i].state], djob[i].msg);
                if (i == ds_sel) draw_text_marquee(F_L, djob[i].label, x + S(20), y + S(2), w - S(40), WHITE);
                else draw_text(F_L, djob[i].label, x + S(20), y + S(2), w - S(40), 0, GRAY);
                draw_text(F_S, sb, x + S(20), y + S(40), w - S(40), 0, djob[i].state == 3 ? (SDL_Color){ 255, 110, 110, 255 } : djob[i].state == 2 ? ACCENT : DIM);
                if (djob[i].state == 1) { fill(x + S(20), y + S(66), w - S(40), S(3), 255, 255, 255, 50); fill(x + S(20), y + S(66), (w - S(40)) * djob[i].pct / 100, S(3), gr, gg, gb, 255); }
                if (i == ds_sel) glow_rect(x - S(8), y - S(2), w + S(16), rowh - S(8));
            }
            draw_scrollbar(W - S(10), top + S(10), H - top - S(40) - S(20), (float)ds_top, vis, djob_n);
        }
        hint = TR("B 返回", "B Back");
    }
    if (dl_flash[0]) draw_text(F_M, dl_flash, W / 2, H - S(84), W - S(80), 1, ACCENT);
    draw_footer(hint);
    if (ds == DS_HOME) draw_header(&vs[0], 0); else draw_title_header(title, rt);
}

static void kb_submit(void) {
    if (!urlkb.text[0]) return;
    if (dl_enqueue(urlkb.text, urlkb.text)) { dl_flash_msg(TR("已加入下载队列", "Queued")); ds = DS_QUEUE; ds_sel = ds_top = 0; }
    else dl_flash_msg(TR("链接或视频 ID 无效", "That isn't a valid URL or video id"));
}

void dl_press(int bt) {
    dres_n = dl_get_results(dres, DL_MAXRES, &dres_state);
    djob_n = dl_get_jobs(djob, DL_MAXJOB);
    if (ds == DS_HOME) {
        switch (bt) {
        case BT_L1:   switch_tab(-1); break;
        case BT_R1:   switch_tab(1); break;
        case BT_UP:   ds_sel = ds_sel > 0 ? ds_sel - 1 : DS_NITEMS - 1; break;
        case BT_DOWN: ds_sel = ds_sel < DS_NITEMS - 1 ? ds_sel + 1 : 0; break;
        case BT_A:
            if (ds_sel == 0) { ds = DS_SEARCH; dfocus = 0; }
            else if (ds_sel == 1) { memset(&urlkb, 0, sizeof urlkb); ds = DS_KEYS; }
            else if (ds_sel == 2) { int n = dl_import_links(); char m[80]; if (n < 0) snprintf(m, sizeof m, "%s", TR("Music/Downloads 下未找到 links.txt", "No links.txt in Music/Downloads")); else snprintf(m, sizeof m, TR("已加入 %d 条链接", "Queued %d links"), n); dl_flash_msg(m); }
            else if (ds_sel == 3) { ds = DS_QUEUE; ds_sel = ds_top = 0; }
            else { dl_update_start(); dl_flash_msg(TR("正在更新 yt-dlp...", "Updating yt-dlp...")); }
            break;
        }
    } else if (ds == DS_KEYS) {
        int r = kbd_press(&urlkb, bt, 0);
        if (r == KR_SUBMIT) kb_submit(); else if (r == KR_CANCEL) { ds = DS_HOME; ds_sel = 0; }
    } else if (ds == DS_SEARCH) {
        if (dfocus == 0) {
            int r = kbd_press(&dlkb, bt, 1);
            if (r == KR_SUBMIT) { if (dlkb.text[0]) { dl_search_start(dlkb.text); dsel = drow = 0; } }
            else if (r == KR_CANCEL) { ds = DS_HOME; ds_sel = 0; }
            else if (r == KR_RIGHT && dres_n) dfocus = 1;
        } else {
            switch (bt) {
            case BT_UP:    if (dres_n) dsel = dsel > 0 ? dsel - 1 : dres_n - 1; break;
            case BT_DOWN:  if (dres_n) dsel = dsel < dres_n - 1 ? dsel + 1 : 0; break;
            case BT_L1:    dsel -= 6; if (dsel < 0) dsel = 0; break;
            case BT_R1:    dsel += 6; if (dsel >= dres_n) dsel = dres_n - 1; if (dsel < 0) dsel = 0; break;
            case BT_LEFT:  dfocus = 0; break;
            case BT_B:     dfocus = 0; break;
            case BT_Y:     ds = DS_QUEUE; ds_sel = ds_top = 0; break;
            case BT_A:     { char lb[300]; snprintf(lb, sizeof lb, "%s%s%s", dres[dsel].title, dres[dsel].artist[0] ? " - " : "", dres[dsel].artist);
                             dl_flash_msg(dl_enqueue(dres[dsel].id, lb) ? TR("已加入队列", "Queued") : TR("队列已满", "Queue full")); } break;
            case BT_X:     { int c = 0; for (int i = 0; i < dres_n; i++) { char lb[300]; snprintf(lb, sizeof lb, "%s - %s", dres[i].title, dres[i].artist); c += dl_enqueue(dres[i].id, lb); }
                             char m[48]; snprintf(m, sizeof m, TR("已加入 %d 首歌曲", "Queued %d songs"), c); dl_flash_msg(m); } break;
            }
        }
    } else {
        switch (bt) {
        case BT_UP:   if (djob_n) ds_sel = ds_sel > 0 ? ds_sel - 1 : djob_n - 1; break;
        case BT_DOWN: if (djob_n) ds_sel = ds_sel < djob_n - 1 ? ds_sel + 1 : 0; break;
        case BT_B:    ds = DS_HOME; ds_sel = 0; break;
        }
    }
}
