#include "../app_state.h"

#include <stdio.h>
#include <string.h>

/* ---------- tag editor (MENU on Now Playing or song list) ---------- */
static Tags tg;
static int tag_sel, tag_edit, tag_song = -1, tag_err, tag_ret_scr = SCR_NOW;
static Kbd tagkb;
static char tag_msg[200];

static char *tag_field(int i) {
    switch (i) {
    case 0: return tg.title;
    case 1: return tg.artist;
    case 2: return tg.album;
    case 3: return tg.albumartist;
    case 4: return tg.track;
    case 5: return tg.date;
    default: return tg.genre;
    }
}

static size_t tag_cap(int i) {
    switch (i) {
    case 0: return sizeof tg.title;
    case 1: return sizeof tg.artist;
    case 2: return sizeof tg.album;
    case 3: return sizeof tg.albumartist;
    case 4: return sizeof tg.track;
    case 5: return sizeof tg.date;
    default: return sizeof tg.genre;
    }
}

void tags_open_song(int song) {
    if (song < 0 || song >= g_nsongs) return;
    tag_song = song;
    tag_sel = 0;
    tag_edit = 0;
    tag_msg[0] = 0;
    tag_err = 0;
    tag_ret_scr = (scr == SCR_TAGS) ? SCR_NOW : scr;
    if (tags_read(g_songs[tag_song].path, &tg) != 0) {
        memset(&tg, 0, sizeof tg);
        snprintf(tag_msg, sizeof tag_msg, "%s", TR("无法读取此文件的标签", "Couldn't read the tags of this file"));
        tag_err = 1;
    }
    scr = SCR_TAGS;
}

void draw_tags(void) {
    int bgr, bgg, bgb;
    theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    anim = 0;
    glow_target(pick_color(th_color(tag_song >= 0 ? tag_song : 0)));
    glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    int top = S(60), rowh = S(62), x = S(28), w = W - S(56);
    const char *fname = tag_song >= 0 ? strrchr(g_songs[tag_song].path, '/') : NULL;
    const char *tlabels[7] = {
        TR("标题", "Title"), TR("艺人", "Artist"), TR("专辑", "Album"),
        TR("专辑艺人", "Album artist"), TR("音轨号", "Track number"), TR("年份", "Year"), TR("流派", "Genre")
    };
    if (tag_edit) {
        int kw = S(86), kh = S(74), x0 = (W - 10 * kw) / 2;
        kbd_box(&tagkb, x0, top + S(24), 10 * kw, S(60), 1, tlabels[tag_sel]);
        kbd_draw(&tagkb, x0, top + S(110), kw, kh, 1, TR("确定", "OK"), TR("取消", "Cancel"));
        draw_footer(TR("A 输入   B 退格   X 空格   Y 切换键盘   L1/R1 光标   L2 退出   START 确定",
                       "A Type   B Delete   X Space   Y Layer   L1/R1 Cursor   L2 Exit   START OK"));
        char t[64];
        snprintf(t, sizeof t, TR("编辑: %s", "Edit: %s"), tlabels[tag_sel]);
        draw_title_header(t, "");
        return;
    }
    for (int i = 0; i < 9; i++) {
        int y = top + S(10) + i * rowh;
        if (i < 7) {
            draw_text(F_S, tlabels[i], x + S(20), y + S(18), S(200), 0, DIM);
            const char *v = tag_field(i);
            draw_text(F_M, v[0] ? v : TR("(空)", "(empty)"), x + S(240), y + S(12), w - S(260), 0,
                      i == tag_sel ? (v[0] ? WHITE : GRAY) : (v[0] ? GRAY : DIM));
        } else {
            draw_text(F_M, i == 7 ? TR("保存到文件", "Save to file") : TR("取消", "Cancel"),
                      x + S(20), y + S(12), w - S(40), 0,
                      i == 7 ? ACCENT : (i == tag_sel ? WHITE : GRAY));
        }
        if (i == tag_sel) glow_rect(x - S(8), y, w + S(16), rowh - S(8));
    }
    if (tag_msg[0]) {
        draw_text(F_M, tag_msg, W / 2, H - S(92), W - S(80), 1,
                  tag_err ? (SDL_Color){ 255, 110, 110, 255 } : ACCENT);
    }
    draw_footer(TR("A 编辑   上下 选择   B 返回   (将直接修改原音频文件)",
                   "A Edit   Up/Down Choose   B Back   (changes the song's file)"));
    draw_title_header(TR("编辑歌曲标签", "Edit tags"), fname ? fname + 1 : "");
}

static void *tags_save_worker(void *arg) {
    (void)arg;
    char err[160] = "";
    int rc = tags_write(g_songs[tag_song].path, &tg, err, sizeof(err));
    snprintf(g_tag_save_err, sizeof(g_tag_save_err), "%s", err);
    g_tag_save_rc = rc;
    __atomic_store_n(&g_tag_saving, 2, __ATOMIC_RELEASE);
    return NULL;
}

void tags_save_finish(void) {
    if (g_tag_thr_active) {
        pthread_join(g_tag_thr, NULL);
        g_tag_thr_active = 0;
    }
    int rc = g_tag_save_rc;
    g_tag_saving = 0;
    if (rc == 0 && tag_song >= 0 && tag_song < g_nsongs) {
        Song *sg = &g_songs[tag_song];
        if (tg.title[0]) snprintf(sg->title, sizeof sg->title, "%s", tg.title);
        snprintf(sg->artist, sizeof sg->artist, "%s", tg.artist);
        snprintf(sg->album, sizeof sg->album, "%s", tg.album);
        snprintf(sg->albumartist, sizeof sg->albumartist, "%s", tg.albumartist);
        lib_cache_update_song("cache/library2.tsv", tag_song);
        browse_free();
        browse_build();
        vd = 0;
        reset_roots();
        vs[0] = saved_root[tab];
        search_reset();
        snprintf(tag_msg, sizeof tag_msg, "%s", TR("已保存并同步曲库缓存", "Saved & synced cache"));
        tag_err = 0;
        ui_toast(TR("标签已保存", "Tags saved"));
    } else {
        snprintf(tag_msg, sizeof tag_msg, TR("保存失败: %s", "Not saved: %s"), g_tag_save_err);
        tag_err = 1;
    }
    dirty = 1;
}

static void tags_save(void) {
    if (g_tag_saving || tag_song < 0 || tag_song >= g_nsongs) return;
    g_tag_saving = 1;
    g_tag_save_rc = -1;
    g_tag_save_err[0] = '\0';
    snprintf(tag_msg, sizeof tag_msg, "%s", TR("正在后台写入标签，请稍候...", "Saving tags in background..."));
    tag_err = 0;
    if (pthread_create(&g_tag_thr, NULL, tags_save_worker, NULL) == 0) {
        g_tag_thr_active = 1;
    } else {
        g_tag_saving = 0;
        snprintf(tag_msg, sizeof tag_msg, "%s", TR("无法启动保存线程", "Failed to start save thread"));
        tag_err = 1;
    }
}

void tags_press(int bt) {
    if (g_tag_saving == 1) return;
    if (tag_edit) {
        int r = kbd_press(&tagkb, bt, 0);
        if (r == KR_SUBMIT) {
            snprintf(tag_field(tag_sel), tag_cap(tag_sel), "%s", tagkb.text);
            tag_edit = 0;
        } else if (r == KR_CANCEL) {
            tag_edit = 0;
        }
        return;
    }
    switch (bt) {
    case BT_UP:   tag_sel = tag_sel > 0 ? tag_sel - 1 : 8; break;
    case BT_DOWN: tag_sel = tag_sel < 8 ? tag_sel + 1 : 0; break;
    case BT_B:    scr = tag_ret_scr; break;
    case BT_A:
        if (tag_sel < 7) {
            memset(&tagkb, 0, sizeof tagkb);
            snprintf(tagkb.text, sizeof tagkb.text, "%s", tag_field(tag_sel));
            tagkb.cur = (int)strlen(tagkb.text);
            tag_edit = 1;
            tag_msg[0] = 0;
        } else if (tag_sel == 7) {
            tags_save();
        } else {
            scr = tag_ret_scr;
        }
        break;
    }
}
