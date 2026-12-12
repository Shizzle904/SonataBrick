#include "../app_state.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

extern void cleanup(void);

static const SDL_Color COL_BLUE = { 100, 175, 255, 255 };
static const SDL_Color COL_ERR  = { 255, 100, 100, 255 };

static void draw_card_box(int x, int y, int w, int h, int rad, int sel,
                          int br, int bg_, int bb, int ar, int ag, int ab) {
    fill_round(x, y, w, h, rad, br, bg_, bb, 255);
    if (sel) {
        fill_round(x + S(3), y + S(6), S(5), h - S(12), S(2), ar, ag, ab, 255);
        draw_round_outline(x, y, w, h, rad, S(2), ar, ag, ab, 235);
    }
}

/* ============================ ScreenOps Dispatch Table ============================ */
static const ScreenOps OPS_GRID   = { draw_browse,         browse_press };
static const ScreenOps OPS_NOW    = { draw_now,            now_press };
static const ScreenOps OPS_SEARCH = { draw_search,         search_press };
static const ScreenOps OPS_EQ     = { draw_eq,             eq_press };
static const ScreenOps OPS_TAGS   = { draw_tags,           tags_press };
static const ScreenOps OPS_PLNAME = { draw_plname,         plname_press };
static const ScreenOps OPS_USB    = { draw_usb_audio,      usb_audio_press };
static const ScreenOps OPS_DAC    = { draw_usb_dac_detail, usb_dac_detail_press };
static const ScreenOps OPS_HW     = { draw_hw_screen,      hw_screen_press };

const ScreenOps *const g_screens[SCR_COUNT] = {
    &OPS_GRID, &OPS_NOW, &OPS_SEARCH, &OPS_EQ,
    &OPS_TAGS, &OPS_PLNAME, &OPS_USB, &OPS_DAC, &OPS_HW
};

/* ============================ Poweroff Modal ============================ */
void draw_poweroff_modal(void) {
    fill(0, 0, W, H, 0, 0, 0, 185);
    int mw = S(640), mh = S(280), mx = (W - mw) / 2, my = (H - mh) / 2;
    int mr, mg, mb, cr, cg, cb;
    theme_rgb(1, 20, 22, 30, &mr, &mg, &mb);
    cr = mr + 16 > 255 ? 255 : mr + 16;
    cg = mg + 16 > 255 ? 255 : mg + 16;
    cb = mb + 22 > 255 ? 255 : mb + 22;
    fill_round(mx, my, mw, mh, S(16), mr, mg, mb, 250);
    draw_round_outline(mx, my, mw, mh, S(16), S(2), COL_ERR.r, COL_ERR.g, COL_ERR.b, 255);

    draw_text_vcenter(F_L, TR("确认关机", "Confirm Power Off"), W / 2, my + S(12), S(54), mw - S(48), 1, WHITE);
    draw_text_wrap(F_S, TR("长按电源键触发关机。确认后将保存当前续播进度并安全关闭设备。",
                           "Long-press power button detected. Save playback progress and power off?"),
                   mx + S(36), my + S(74), mw - S(72), S(60), GRAY);

    const char *btns[2] = { TR("取消", "Cancel"), TR("保存进度并关机", "Save & Power Off") };
    for (int i = 0; i < 2; i++) {
        int iy = my + S(146) + i * S(58);
        int sel = (i == g_poweroff_sel);
        int danger = (i == 1);
        draw_card_box(mx + S(32), iy, mw - S(64), S(48), S(10), sel,
                      sel ? (danger ? 110 : cr + 28) : cr,
                      sel ? (danger ? 34  : cg + 28) : cg,
                      sel ? (danger ? 38  : cb + 36) : cb,
                      danger ? COL_ERR.r : (int)gcol[0],
                      danger ? COL_ERR.g : (int)gcol[1],
                      danger ? COL_ERR.b : (int)gcol[2]);
        draw_text_vcenter(F_M, btns[i], W / 2, iy, S(48), mw - S(96), 1,
                          danger ? (sel ? WHITE : COL_ERR) : (sel ? WHITE : GRAY));
    }
}

void poweroff_modal_press(int bt) {
    switch (bt) {
    case BT_UP: case BT_DOWN: case BT_LEFT: case BT_RIGHT:
        g_poweroff_sel = 1 - g_poweroff_sel;
        break;
    case BT_B: case BT_MENU:
        g_poweroff_modal = 0;
        break;
    case BT_A:
        if (g_poweroff_sel == 0) {
            g_poweroff_modal = 0;
        } else {
            g_poweroff_modal = 0;
            resume_save();
            settings_save();
            cleanup();
            platform_poweroff();
            want_quit = 1;
        }
        break;
    }
}

/* ============================ Menu & Submenu Helpers ============================ */
static void sub_build_items(int which) {
    sub_n = 0;
    if (which == 1) {
        /* Audio, EQ & Track submenu */
        sub_ids[sub_n++] = M_EQ;
        sub_ids[sub_n++] = M_RG;
        if (usbaudio_link_app_installed()) sub_ids[sub_n++] = M_USB_AUDIO;
        sub_ids[sub_n++] = M_OS_ENGINE;
        sub_ids[sub_n++] = M_LRC_OFFSET;
        if (menu_target_song >= 0 && scr != SCR_NOW) {
            sub_ids[sub_n++] = M_FAV;
            sub_ids[sub_n++] = M_ADDPL;
        }
        if (menu_target_song >= 0) sub_ids[sub_n++] = M_TAGS;
    } else if (which == 2) {
        /* Hardware & Power submenu */
        sub_ids[sub_n++] = M_DIM;
        sub_ids[sub_n++] = M_LED;
        sub_ids[sub_n++] = M_KEEP_AWAKE;
        sub_ids[sub_n++] = M_ECO;
        sub_ids[sub_n++] = M_CPU;
        sub_ids[sub_n++] = M_CPU_UV;
        sub_ids[sub_n++] = M_USB_MTP;
    }
    if (sub_sel >= sub_n) sub_sel = sub_n > 0 ? sub_n - 1 : 0;
    if (sub_sel < 0) sub_sel = 0;
}

static void fmt_mv_x10(int mv_x10, char *out, size_t n) {
    if ((mv_x10 % 10) == 0) snprintf(out, n, "%d", mv_x10 / 10);
    else                    snprintf(out, n, "%d.%d", mv_x10 / 10, mv_x10 % 10);
}

static void menu_format_item(int id, char *label, size_t n, int *accent_out, int *danger_out, const UsbLinkState *ust) {
    int accent = 0, danger = 0;
    label[0] = '\0';
    switch (id) {
    case M_RESUME:      snprintf(label, n, "%s", TR("继续浏览", "Resume")); break;
    case M_RESUME_LAST: snprintf(label, n, "%s", TR("继续上次播放", "Resume Last Played")); accent = 1; break;
    case M_BG:          snprintf(label, n, "%s", TR("后台继续播放", "Play in Background")); accent = 1; break;
    case M_QUEUE:       snprintf(label, n, "%s", TR("当前播放队列  \xE2\x80\xBA", "Play Queue  \xE2\x80\xBA")); break;
    case M_SLEEP:
        snprintf(label, n, TR("睡眠定时: %s  \xE2\x80\xBA", "Sleep Timer: %s  \xE2\x80\xBA"), sleep_mode_label(g_sleep_mode));
        accent = (g_sleep_mode != SLEEP_OFF);
        break;
    case M_FAV:
        snprintf(label, n, "%s",
                 (menu_target_song >= 0 && fav_is_song(menu_target_song))
                     ? TR("取消收藏 \xE2\x99\xA5", "Unfavorite \xE2\x99\xA5")
                     : TR("收藏此曲 \xE2\x99\xA5", "Favorite Song \xE2\x99\xA5"));
        accent = (menu_target_song >= 0 && fav_is_song(menu_target_song));
        break;
    case M_LYRICS:
        snprintf(label, n, "%s",
                 g_lrc_view ? TR("歌词显示: 开", "Lyrics View: On") : TR("歌词显示: 关", "Lyrics View: Off"));
        accent = g_lrc_view;
        break;
    case M_LRC_OFFSET:
        snprintf(label, n, TR("歌词时间偏移: %+.1fs", "Lyrics Offset: %+.1fs"), g_lrc_offset);
        accent = (fabsf(g_lrc_offset) >= 0.05f);
        break;
    case M_RG: {
        ReplayGainMode rgm = engine_get_replaygain_mode();
        const char *rgl = (rgm == RG_TRACK) ? TR("单曲", "Track") : (rgm == RG_ALBUM ? TR("专辑", "Album") : TR("关闭", "Off"));
        snprintf(label, n, TR("响度均衡: %s  \xE2\x80\xBA", "ReplayGain: %s  \xE2\x80\xBA"), rgl);
        accent = (rgm != RG_OFF);
        break;
    }
    case M_SORT:
        snprintf(label, n, TR("曲库排序: %s  \xE2\x80\xBA", "Sort By: %s  \xE2\x80\xBA"), browse_sort_label(browse_get_sort()));
        accent = (browse_get_sort() != SORT_NAME);
        break;
    case M_EQ: {
        int eq_on = engine_has_active_eq() && !engine_get_eq_bypass();
        snprintf(label, n, "%s", eq_on
                 ? TR("内置 10 段均衡器 (已开启)  \xE2\x80\xBA", "Built-in EQ (Active)  \xE2\x80\xBA")
                 : TR("内置 10 段均衡器 (EQ)  \xE2\x80\xBA", "Built-in Equalizer (EQ)  \xE2\x80\xBA"));
        accent = eq_on;
        break;
    }
    case M_ADDPL:  snprintf(label, n, "%s", TR("添加到歌单  \xE2\x80\xBA", "Add to Playlist  \xE2\x80\xBA")); break;
    case M_TAGS:   snprintf(label, n, "%s", TR("编辑歌曲标签  \xE2\x80\xBA", "Edit Song Tags  \xE2\x80\xBA")); break;
    case M_SEARCH: snprintf(label, n, "%s", TR("搜索本地歌曲  \xE2\x80\xBA", "Search Songs  \xE2\x80\xBA")); break;
    case M_RESCAN: snprintf(label, n, "%s", TR("重新扫描曲库", "Rescan Library")); accent = usb_dirty; break;
    case M_THEME: {
        const char *tn = (theme_cur == 0) ? TR("默认", "Default") : themes[theme_cur].name;
        snprintf(label, n, TR("主题配色: %s  \xE2\x80\xBA", "Theme: %s  \xE2\x80\xBA"), tn);
        break;
    }
    case M_USB_MTP:
        if (g_usb_toggling) {
            snprintf(label, n, "%s", TR("USB 传歌 (MTP): 正在切换...", "USB MTP: Switching..."));
            accent = 1;
        } else if (usb_on) {
            snprintf(label, n, "%s", TR("\xE2\x97\x8F USB 传歌 (MTP): 已开启 · 连接电脑 (A关闭)",
                                        "\xE2\x97\x8F USB MTP: ON · Connect PC (A Stop)"));
            accent = 1;
        } else {
            snprintf(label, n, "%s", TR("USB 传歌模式 (MTP): 关闭 (A开启)", "USB Transfer (MTP): Off (A Start)"));
            accent = 0;
        }
        break;
    case M_LANG:
        snprintf(label, n, TR("界面语言: %s", "Language: %s"),
                 g_ui_lang == LANG_ZH ? "简体中文" : "English");
        break;
    case M_KEEP_AWAKE:
        snprintf(label, n, "%s",
                 g_keep_awake_cfg ? TR("防休眠接管: 开", "Keep-Awake: On")
                                  : TR("防休眠接管: 关", "Keep-Awake: Off"));
        accent = g_keep_awake_cfg;
        break;
    case M_ECO:
        snprintf(label, n, TR("息屏省电: %s  \xE2\x80\xBA", "Screen-Off Eco: %s  \xE2\x80\xBA"),
                 platform_eco_mode_label(platform_eco_get_mode()));
        accent = (platform_eco_get_mode() != ECO_MODE_OFF);
        break;
    case M_CPU:
        snprintf(label, n, TR("亮屏 CPU: %s  \xE2\x80\xBA", "CPU Mode: %s  \xE2\x80\xBA"),
                 platform_cpu_mode_label(platform_cpu_get_mode()));
        accent = (platform_cpu_get_mode() != CPU_MODE_DEFAULT);
        break;
    case M_CPU_UV:
        if (!platform_cpu_uv_available()) {
            snprintf(label, n, "%s", TR("CPU 降压: 不可用", "CPU Undervolt: N/A"));
            accent = 0;
        } else {
            CpuUvMode uvm = platform_cpu_uv_get_mode();
            int uv_mv = platform_cpu_uv_applied_mv_x10();
            int vcpu  = platform_cpu_vcpu_mv_x10();
            if (uvm == CPU_UV_OFF) {
                snprintf(label, n, "%s", TR("CPU 降压: 关闭 (0mV)", "CPU Undervolt: Off (0mV)"));
                accent = 0;
            } else if (uv_mv > 0 && vcpu > 0) {
                char uvs[16], vcs[16];
                fmt_mv_x10(uv_mv, uvs, sizeof(uvs));
                fmt_mv_x10(vcpu, vcs, sizeof(vcs));
                const char *lvl = (uvm == CPU_UV_CONSERVATIVE) ? TR("保守", "Safe") : TR("推荐", "Rec");
                snprintf(label, n, TR("CPU 降压: %s (-%smV·%smV)", "CPU UV: %s (-%smV·%smV)"),
                         lvl, uvs, vcs);
                accent = 1;
            } else {
                const char *lvl = (uvm == CPU_UV_CONSERVATIVE) ? TR("保守", "Safe") : TR("推荐", "Rec");
                snprintf(label, n, TR("CPU 降压: %s (锁频/息屏生效)", "CPU UV: %s (Locked/Eco)"), lvl);
                accent = 1;
            }
        }
        break;
    case M_LED:
        snprintf(label, n, TR("氛围灯光: %s  \xE2\x80\xBA", "LED Mode: %s  \xE2\x80\xBA"),
                 platform_led_mode_label(platform_led_get_mode()));
        accent = (platform_led_get_mode() != LED_MODE_OFF);
        break;
    case M_DIM:
        snprintf(label, n, "%s",
                 platform_is_dim_mode() ? TR("暗夜模式: 开", "Dim Mode: On")
                                        : TR("暗夜模式: 关", "Dim Mode: Off"));
        accent = platform_is_dim_mode();
        break;
    case M_USB_AUDIO:
        if (ust && ust->daemon_alive) {
            if (ust->connected && ust->card_name[0]) {
                snprintf(label, n, TR("USB 音频: %.18s  \xE2\x80\xBA", "USB Audio: %.18s  \xE2\x80\xBA"), ust->card_name);
            } else {
                snprintf(label, n, "%s", TR("USB 音频联动: 待接入  \xE2\x80\xBA", "USB Audio: Waiting  \xE2\x80\xBA"));
            }
        } else {
            snprintf(label, n, "%s", TR("USB 音频: 未启动 (A启动)", "USB Audio: Stopped (A Start)"));
        }
        accent = (ust && ust->daemon_alive && ust->connected && g_usb_cfg.enabled);
        break;
    case M_OS_ENGINE: {
        if (g_os_out_mode != OS_OUT_OFF) {
            char cb[48];
            os_combo_badge(g_os_out_mode, g_os_filter, cb, sizeof(cb));
            snprintf(label, n, TR("SoC 超采样: %s  \xE2\x80\xBA", "SoC Oversample: %s  \xE2\x80\xBA"), cb);
            accent = 1;
        } else {
            snprintf(label, n, "%s", TR("SoC 超采样引擎 (关闭)  \xE2\x80\xBA", "SoC Oversampling (Off)  \xE2\x80\xBA"));
        }
        break;
    }
    case M_SUB_AUDIO: {
        int eq_on = (engine_has_active_eq() && !engine_get_eq_bypass()) ||
                    (ust && ust->daemon_alive && ust->connected && ust->eq_enabled) ||
                    (engine_get_replaygain_mode() != RG_OFF) ||
                    (g_os_out_mode != OS_OUT_OFF);
        snprintf(label, n, "%s", TR("音效与均衡器 (EQ)  \xE2\x80\xBA", "Audio & Equalizer  \xE2\x80\xBA"));
        accent = eq_on;
        break;
    }
    case M_SUB_HW: {
        int hw_on = platform_is_dim_mode() || usb_on || g_usb_toggling ||
                    platform_eco_get_mode() != ECO_MODE_OFF || g_os_out_mode != OS_OUT_OFF;
        if (usb_on) {
            snprintf(label, n, "%s", TR("硬件与超采样 [\xE2\x97\x8F MTP 已开]  \xE2\x80\xBA", "Hardware & OS [\xE2\x97\x8F MTP ON]  \xE2\x80\xBA"));
        } else if (g_os_out_mode != OS_OUT_OFF) {
            char cb[48];
            os_combo_badge(g_os_out_mode, g_os_filter, cb, sizeof(cb));
            snprintf(label, n, TR("硬件与超采样 [%s]  \xE2\x80\xBA", "Hardware & OS [%s]  \xE2\x80\xBA"), cb);
        } else {
            snprintf(label, n, "%s", TR("硬件与超采样设置  \xE2\x80\xBA", "Hardware & Oversampling  \xE2\x80\xBA"));
        }
        accent = hw_on;
        break;
    }
    case M_CONTROLS:
        snprintf(label, n, "%s", TR("按键操作说明  \xE2\x80\xBA", "Controls Guide  \xE2\x80\xBA"));
        break;
    case M_QUIT:
        snprintf(label, n, "%s", TR("退出 Sonata", "Quit Sonata"));
        danger = 1;
        break;
    default: break;
    }
    if (accent_out) *accent_out = accent;
    if (danger_out) *danger_out = danger;
}

typedef struct {
    int is_hdr;
    const char *key_zh;
    const char *key_en;
    const char *desc_zh;
    const char *desc_en;
} CtrlGuideRow;

static const CtrlGuideRow *controls_guide_rows(int *out_n) {
    static CtrlGuideRow rows[20];
    int n = 0;
    rows[n++] = (CtrlGuideRow){ 1, "播放界面操作", "Now Playing Controls", "", "" };
    rows[n++] = (CtrlGuideRow){ 0, "A", "A", "播放 / 暂停", "Play / Pause" };
    rows[n++] = (CtrlGuideRow){ 0, "B", "B", "返回曲库浏览界面", "Back to Library" };
    rows[n++] = (CtrlGuideRow){ 0, "\xE2\x86\x91 (上)", "Up", "切换 歌词视图 / 封面信息视图", "Toggle Lyrics / Cover Info View" };
    rows[n++] = (CtrlGuideRow){ 0, "\xE2\x86\x93 (下)", "Down", "收藏/取消收藏 (非同步歌词时向下翻行)", "Favorite / Scroll Unsynced Lyrics" };
    rows[n++] = (CtrlGuideRow){ 0, "\xE2\x86\x90 / \xE2\x86\x92", "Left / Right", "快退 / 快进 10 秒 (连续按叠加预览)", "Seek -10s / +10s (Accumulative)" };
    rows[n++] = (CtrlGuideRow){ 0, "L1 / R1", "L1 / R1", "上一曲 / 下一曲", "Previous / Next Track" };
    rows[n++] = (CtrlGuideRow){ 0, "L2 / R2", "L2 / R2", "切换频谱动效 (关 / 柱状 / 波形 / 圆环)", "Cycle Visualizer (Off / Bars / Wave / Circle)" };
    rows[n++] = (CtrlGuideRow){ 0, "X / Y", "X / Y", "切换随机播放 / 循环模式 (关/列表/单曲)", "Toggle Shuffle / Cycle Repeat Mode" };
    rows[n++] = (CtrlGuideRow){ 0, "START", "START",
        start_dim ? "进入暗夜护眼模式 (双击 A 暂停 / B 退出)" : "跳转到当前歌曲所属专辑",
        start_dim ? "Enter Dim Mode (2xA Pause / B Exit)" : "Jump to Current Song's Album" };
    rows[n++] = (CtrlGuideRow){ 0, "SELECT", "SELECT", "进入 / 退出暗屏模式 (双击 A 暂停)", "Toggle Dim Mode (2xA Pause)" };
    rows[n++] = (CtrlGuideRow){ 0, "MENU", "MENU", "打开功能设置与分类子菜单", "Open Settings & Submenus" };
    rows[n++] = (CtrlGuideRow){ 0, "5 秒静默", "5s Idle", "播放中无操作自动精简 UI，按任意键恢复", "Auto-minimal UI while playing; any key restores" };
    rows[n++] = (CtrlGuideRow){ 1, "曲库浏览与全局按键", "Library & Global Controls", "", "" };
    rows[n++] = (CtrlGuideRow){ 0, "L1 / R1", "L1 / R1", "顶层切换分类标签 / 列表内整页翻动", "Switch Top Tab / Page Up & Down" };
    rows[n++] = (CtrlGuideRow){ 0, "L2 / R2", "L2 / R2", "按首字母 / 汉字分组快速跳转", "Quick Letter / Bucket Jump" };
    rows[n++] = (CtrlGuideRow){ 0, "Y", "Y", "一键返回正在播放 / 继续上次播放", "Jump to Now Playing / Resume Last" };
    rows[n++] = (CtrlGuideRow){ 0, "电源键", "POWER", "短按息屏唤醒 / 长按弹出保存关机菜单", "Short: Screen Off/On / Long: Poweroff Modal" };
    if (out_n) *out_n = n;
    return rows;
}

static int menu_item_is_adjustable(int id) {
    return id == M_LANG || id == M_KEEP_AWAKE || id == M_ECO || id == M_CPU || id == M_CPU_UV || id == M_LED || id == M_DIM ||
           id == M_SLEEP || id == M_LYRICS || id == M_LRC_OFFSET || id == M_RG || id == M_SORT;
}

/* ============================ Menu Rendering ============================ */
void draw_menu(void) {
    fill(0, 0, W, H, 0, 0, 0, 175);
    if (theme_open) {
        int rows = nthemes < 8 ? nthemes : 8;
        int bw = S(640), bh = S(110) + rows * S(52), bx = (W - bw) / 2, by = (H - bh) / 2;
        { int mr, mg, mb; theme_rgb(1, 20, 20, 26, &mr, &mg, &mb); fill_round(bx, by, bw, bh, S(14), mr, mg, mb, 250); }
        draw_round_outline(bx, by, bw, bh, S(14), S(2), (int)gcol[0], (int)gcol[1], (int)gcol[2], 240);
        draw_text_vcenter(F_L, TR("主题配色", "Theme"), W / 2, by + S(6), S(56), 0, 1, WHITE);
        for (int k = 0; k < rows; k++) {
            int i = theme_top + k, y = by + S(66) + k * S(52);
            if (i == theme_sel) {
                fill_round(bx + S(16), y, bw - S(36), S(46), S(8), 60, 60, 80, 255);
                draw_round_outline(bx + S(16), y, bw - S(36), S(46), S(8), 1, (int)gcol[0], (int)gcol[1], (int)gcol[2], 210);
            }
            uint32_t c = themes[i].color;
            if (c) {
                fill_round(bx + S(34), y + S(8), S(30), S(30), S(8), (c >> 16) & 255, (c >> 8) & 255, c & 255, 255);
                if (themes[i].has_c2) {
                    uint32_t c2 = themes[i].color2;
                    fill_round(bx + S(46), y + S(20), S(18), S(18), S(6), (c2 >> 16) & 255, (c2 >> 8) & 255, c2 & 255, 255);
                }
            } else {
                draw_round_outline(bx + S(34), y + S(8), S(30), S(30), S(8), S(2), 200, 200, 210, 255);
            }
            const char *tname = (i == 0) ? TR("默认 (跟随封面)", "Default") : themes[i].name;
            draw_text_vcenter(F_M, tname, bx + S(84), y, S(46), bw - S(124), 0, i == theme_orig ? ACCENT : WHITE);
        }
        draw_scrollbar(bx + bw - S(10), by + S(66), rows * S(52) - S(6), (float)theme_top, rows, nthemes);
        draw_text_vcenter(F_S, TR("A 选择   B 取消   (绿色 = 当前)", "A Select   B Cancel   (green = current)"), W / 2, by + bh - S(42), S(36), 0, 1, GRAY);
        return;
    }
    if (pick_open) {
        int n = npl + 1, rows = n < 8 ? n : 8;
        int bw = S(640), bh = S(110) + rows * S(52), bx = (W - bw) / 2, by = (H - bh) / 2;
        { int mr, mg, mb; theme_rgb(1, 20, 20, 26, &mr, &mg, &mb); fill_round(bx, by, bw, bh, S(14), mr, mg, mb, 250); }
        draw_round_outline(bx, by, bw, bh, S(14), S(2), (int)gcol[0], (int)gcol[1], (int)gcol[2], 240);
        draw_text_vcenter(F_L, TR("添加到歌单", "Add to playlist"), W / 2, by + S(6), S(56), 0, 1, WHITE);
        for (int k = 0; k < rows; k++) {
            int i = pick_top + k, y = by + S(66) + k * S(52);
            if (i == pick_sel) {
                fill_round(bx + S(16), y, bw - S(36), S(46), S(8), 60, 60, 80, 255);
                draw_round_outline(bx + S(16), y, bw - S(36), S(46), S(8), 1, (int)gcol[0], (int)gcol[1], (int)gcol[2], 210);
            }
            if (i == 0) {
                draw_text_vcenter(F_M, TR("+  新建歌单", "+  New Playlist"), bx + S(34), y, S(46), bw - S(74), 0, ACCENT);
            } else {
                char lb[120];
                snprintf(lb, sizeof lb, "%s  (%d)", pls[i - 1].name, pls[i - 1].n);
                draw_text_vcenter(F_M, lb, bx + S(34), y, S(46), bw - S(74), 0, WHITE);
            }
        }
        draw_scrollbar(bx + bw - S(10), by + S(66), rows * S(52) - S(6), (float)pick_top, rows, n);
        draw_text_vcenter(F_S, TR("A 添加   B 取消", "A Add   B Cancel"), W / 2, by + bh - S(42), S(36), 0, 1, GRAY);
        return;
    }

    if (queue_open) {
        int vis = 9;
        int rows = g_qbuf_n > 0 ? (g_qbuf_n < vis ? g_qbuf_n : vis) : 1;
        int bw = S(780), bh = S(116) + rows * S(52), bx = (W - bw) / 2, by = (H - bh) / 2;
        int mr, mg, mb;
        theme_rgb(1, 20, 20, 28, &mr, &mg, &mb);
        fill_round(bx, by, bw, bh, S(14), mr, mg, mb, 250);
        draw_round_outline(bx, by, bw, bh, S(14), S(2), (int)gcol[0], (int)gcol[1], (int)gcol[2], 240);
        char qhdr[96];
        snprintf(qhdr, sizeof(qhdr), TR("当前播放队列 (%d / %d)", "Play Queue (%d / %d)"),
                 g_qbuf_cur >= 0 ? g_qbuf_cur + 1 : 0, g_qbuf_n);
        draw_text_vcenter(F_L, qhdr, W / 2, by + S(6), S(56), bw - S(40), 1, WHITE);
        if (g_qbuf_n <= 0) {
            draw_text_vcenter(F_M, TR("当前队列为空", "Queue is empty"), W / 2, by + S(66), S(52), bw - S(40), 1, GRAY);
        } else {
            for (int k = 0; k < rows; k++) {
                int i = queue_top + k;
                if (i >= g_qbuf_n) break;
                int y = by + S(66) + k * S(52);
                int sg_idx = g_qbuf[i];
                int is_cur = (i == g_qbuf_cur);
                if (i == queue_sel) {
                    fill_round(bx + S(16), y, bw - S(36), S(46), S(8), 60, 64, 86, 255);
                    draw_round_outline(bx + S(16), y, bw - S(36), S(46), S(8), 1, (int)gcol[0], (int)gcol[1], (int)gcol[2], 210);
                }
                char lb[220];
                if (sg_idx >= 0 && sg_idx < g_nsongs) {
                    snprintf(lb, sizeof(lb), "%s%d. %s%s%s",
                             is_cur ? "\xE2\x96\xB6 " : "", i + 1, g_songs[sg_idx].title,
                             g_songs[sg_idx].artist[0] ? "  \xC2\xB7  " : "", g_songs[sg_idx].artist);
                } else {
                    snprintf(lb, sizeof(lb), "%d. ---", i + 1);
                }
                draw_text_vcenter(F_S, lb, bx + S(32), y, S(46), bw - S(68), 0, is_cur ? ACCENT : (i == queue_sel ? WHITE : GRAY));
            }
            draw_scrollbar(bx + bw - S(10), by + S(66), rows * S(52) - S(6), (float)queue_top, vis, g_qbuf_n);
        }
        draw_text_vcenter(F_S, TR("上下/L1R1 浏览   A 立即跳播   B 关闭", "Up/Down/L1R1 Scroll   A Jump   B Close"),
                          W / 2, by + bh - S(42), S(36), bw - S(40), 1, GRAY);
        return;
    }

    int ar = (int)gcol[0], ag = (int)gcol[1], ab = (int)gcol[2];
    if (ar + ag + ab < 80) { ar = ACCENT.r; ag = ACCENT.g; ab = ACCENT.b; }
    int mr, mg, mb, cr, cg, cb, sr_, sg_, sb_;
    theme_rgb(1, 18, 20, 28, &mr, &mg, &mb);
    cr = mr + 14 > 255 ? 255 : mr + 14;
    cg = mg + 16 > 255 ? 255 : mg + 16;
    cb = mb + 22 > 255 ? 255 : mb + 22;
    sr_ = cr + 26 > 255 ? 255 : cr + 26;
    sg_ = cg + 28 > 255 ? 255 : cg + 28;
    sb_ = cb + 36 > 255 ? 255 : cb + 36;

    if (controls_open) {
        int total_rows = 0;
        const CtrlGuideRow *rows = controls_guide_rows(&total_rows);
        int vis = 10;
        int max_sc = total_rows > vis ? total_rows - vis : 0;
        if (controls_scroll > max_sc) controls_scroll = max_sc;
        if (controls_scroll < 0) controls_scroll = 0;
        int rowh = S(46);
        int bw = S(840), bh = S(116) + vis * rowh, bx = (W - bw) / 2, by = (H - bh) / 2;
        fill_round(bx, by, bw, bh, S(16), mr, mg, mb, 250);
        draw_round_outline(bx, by, bw, bh, S(16), S(2), ar, ag, ab, 235);
        draw_text_vcenter(F_L, TR("按键操作说明", "Controls Guide"), W / 2, by + S(6), S(54), bw - S(48), 1, WHITE);
        int list_y = by + S(64);
        int key_w = S(150);
        for (int k = 0; k < vis; k++) {
            int i = controls_scroll + k;
            if (i >= total_rows) break;
            int y = list_y + k * rowh;
            const CtrlGuideRow *r = &rows[i];
            if (r->is_hdr) {
                const char *ht = (g_ui_lang == LANG_ZH) ? r->key_zh : r->key_en;
                draw_text_vcenter(F_S, ht, bx + S(28), y + S(4), rowh - S(8), bw - S(64), 0, ACCENT);
                fill(bx + S(28), y + rowh - S(4), bw - S(64), 1, ar, ag, ab, 90);
            } else {
                const char *kt = (g_ui_lang == LANG_ZH) ? r->key_zh : r->key_en;
                const char *dt = (g_ui_lang == LANG_ZH) ? r->desc_zh : r->desc_en;
                fill_round(bx + S(28), y + S(5), key_w, rowh - S(10), S(8), 38, 44, 62, 235);
                draw_round_outline(bx + S(28), y + S(5), key_w, rowh - S(10), S(8), 1, 90, 104, 138, 210);
                draw_text_vcenter(F_S, kt, bx + S(28) + key_w / 2, y + S(5), rowh - S(10), key_w - S(10), 1, WHITE);
                draw_text_vcenter(F_S, dt, bx + S(28) + key_w + S(18), y, rowh, bw - key_w - S(84), 0, GRAY);
            }
        }
        draw_scrollbar(bx + bw - S(12), list_y, vis * rowh - S(6), (float)controls_scroll, vis, total_rows);
        draw_text_vcenter(F_S, TR("上下 / L1 R1 滚动   A / B 返回菜单   MENU 关闭",
                                  "Up/Down/L1R1 Scroll   A / B Back   MENU Close"),
                          W / 2, by + bh - S(42), S(36), bw - S(40), 1, DIM);
        return;
    }

    UsbLinkState ust;
    usbaudio_link_get_state(&ust);

    if (sub_open) {
        sub_build_items(sub_open);
        int rows = sub_n > 0 ? sub_n : 1;
        int rowp = S(56), card_h = S(48);
        int bw = S(680), bh = S(124) + rows * rowp, bx = (W - bw) / 2, by = (H - bh) / 2;
        int bd_r = (sub_open == 1) ? ar : COL_BLUE.r;
        int bd_g = (sub_open == 1) ? ag : COL_BLUE.g;
        int bd_b = (sub_open == 1) ? ab : COL_BLUE.b;
        fill_round(bx, by, bw, bh, S(16), mr, mg, mb, 250);
        draw_round_outline(bx, by, bw, bh, S(16), S(2), bd_r, bd_g, bd_b, 235);
        const char *stitle = (sub_open == 1) ? TR("音效与均衡器 (EQ)", "Audio & Equalizer")
                                             : TR("硬件与电源设置", "Hardware & Power");
        draw_text_vcenter(F_L, stitle, W / 2, by + S(6), S(56), bw - S(48), 1, WHITE);
        int list_y = by + S(70);
        int card_w = bw - S(56), cx = bx + S(28);
        int fh_s = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
        for (int i = 0; i < sub_n; i++) {
            int iy = list_y + i * rowp;
            int id = sub_ids[i];
            int sel = (i == sub_sel);
            int accent = 0, danger = 0;
            char label[112];
            menu_format_item(id, label, sizeof(label), &accent, &danger, &ust);
            int mtp_active = (id == M_USB_MTP && (usb_on || g_usb_toggling));
            int bg_r = mtp_active ? (sel ? 34 : 24) : (sel ? sr_ : cr);
            int bg_g = mtp_active ? (sel ? 86 : 62) : (sel ? sg_ : cg);
            int bg_b = mtp_active ? (sel ? 66 : 48) : (sel ? sb_ : cb);
            int c_bd_r = mtp_active ? ACCENT.r : bd_r;
            int c_bd_g = mtp_active ? ACCENT.g : bd_g;
            int c_bd_b = mtp_active ? ACCENT.b : bd_b;
            draw_card_box(cx, iy, card_w, card_h, S(10), sel || mtp_active, bg_r, bg_g, bg_b, c_bd_r, c_bd_g, c_bd_b);
            SDL_Color tc = sel ? WHITE : (accent ? ACCENT : GRAY);
            draw_text(F_S, label, cx + card_w / 2, iy + (card_h - fh_s) / 2, card_w - S(56), 1, tc);
            if (sel && menu_item_is_adjustable(id)) {
                draw_text(F_S, "\xE2\x97\x82", cx + S(18), iy + (card_h - fh_s) / 2, 0, 0, ACCENT);
                draw_text(F_S, "\xE2\x96\xB8", cx + card_w - S(18), iy + (card_h - fh_s) / 2, 0, 2, ACCENT);
            }
        }
        draw_text_vcenter(F_S, TR("上下 选择   A 弹出选择/执行   左右 快捷微调   B 返回",
                                  "Up/Down Select   A Open/Apply   Left/Right Step   B Back"),
                          W / 2, by + bh - S(40), S(34), bw - S(40), 1, DIM);
        if (opt_popup_is_open()) opt_popup_draw();
        return;
    }

    /* Streamlined two-column main menu panel */
    int max_rows = (menu_l_n > menu_r_n) ? menu_l_n : menu_r_n;
    int mw = S(920);
    int rowp = (max_rows > 7) ? S(50) : S(56);
    int card_h = (max_rows > 7) ? S(44) : S(48);
    int extra = (usb_dirty || usb_on) ? S(26) : 0;
    int mh = S(146) + max_rows * rowp + extra;
    int mx = (W - mw) / 2, my = (H - mh) / 2;

    fill_round(mx, my, mw, mh, S(16), mr, mg, mb, 248);
    draw_round_outline(mx, my, mw, mh, S(16), S(2), ar, ag, ab, 235);
    draw_text_vcenter(F_L, TR("快捷菜单与设置", "Menu & Settings"), W / 2, my + S(6), S(54), S(420), 1, WHITE);

    int col_w = S(408), lx = mx + S(28), rx = mx + mw - S(28) - col_w;
    int hdr_y = my + S(64), list_y = my + S(100);
    draw_text(F_S, TR("常用功能", "Quick Actions"), lx + col_w / 2, hdr_y, col_w, 1,
              menu_col == 0 ? ACCENT : DIM);
    draw_text(F_S, TR("设置与说明", "Settings & Help"), rx + col_w / 2, hdr_y, col_w, 1,
              menu_col == 1 ? COL_BLUE : DIM);
    fill(mx + mw / 2, hdr_y + S(2), 1, max_rows * rowp + S(24), 56, 64, 84, 255);

    int fh_s = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
    for (int col = 0; col < 2; col++) {
        const int *ids = (col == 0) ? menu_l_ids : menu_r_ids;
        int cnt = (col == 0) ? menu_l_n : menu_r_n;
        int cx = (col == 0) ? lx : rx;
        for (int i = 0; i < cnt; i++) {
            int iy = list_y + i * rowp;
            int id = ids[i];
            int sel = (menu_col == col && i == menu_sel);
            int accent = 0, danger = 0;
            char label[112];
            menu_format_item(id, label, sizeof(label), &accent, &danger, &ust);
            int bd_r = danger ? COL_ERR.r : (col == 0 ? ar : COL_BLUE.r);
            int bd_g = danger ? COL_ERR.g : (col == 0 ? ag : COL_BLUE.g);
            int bd_b = danger ? COL_ERR.b : (col == 0 ? ab : COL_BLUE.b);
            int bg_r = sel ? (danger ? 110 : sr_) : cr;
            int bg_g = sel ? (danger ? 34  : sg_) : cg;
            int bg_b = sel ? (danger ? 38  : sb_) : cb;
            draw_card_box(cx, iy, col_w, card_h, S(10), sel, bg_r, bg_g, bg_b, bd_r, bd_g, bd_b);
            SDL_Color tc = danger ? (sel ? WHITE : COL_ERR) : (sel ? WHITE : (accent ? ACCENT : GRAY));
            draw_text(F_S, label, cx + col_w / 2, iy + (card_h - fh_s) / 2, col_w - S(44), 1, tc);
            if (sel && menu_item_is_adjustable(id)) {
                draw_text(F_S, "\xE2\x97\x82", cx + S(14), iy + (card_h - fh_s) / 2, 0, 0, ACCENT);
                draw_text(F_S, "\xE2\x96\xB8", cx + col_w - S(14), iy + (card_h - fh_s) / 2, 0, 2, ACCENT);
            }
        }
    }

    if (usb_on) {
        draw_text(F_S, TR("\xE2\x97\x8F USB 传歌模式 (MTP) 已开启：连接电脑即可向 /Music 传歌",
                          "\xE2\x97\x8F USB MTP Active: Connect PC to transfer music to /Music"),
                  W / 2, my + mh - S(62), mw - S(48), 1, ACCENT);
    } else if (usb_dirty) {
        draw_text(F_S, TR("检测到新音乐文件，请执行「重新扫描曲库」", "New files detected — run Rescan Library"),
                  W / 2, my + mh - S(62), mw - S(48), 1, ACCENT);
    }
    draw_text(F_S, TR("方向键 导航   A 弹窗/执行   L1/R1 快切选项   B 关闭",
                      "D-Pad Navigate   A Open/Select   L1/R1 Step Option   B Close"),
              W / 2, my + mh - S(36), mw - S(48), 1, DIM);
    if (opt_popup_is_open()) opt_popup_draw();
}

/* ============================ Open Menu & Modal Input ============================ */
void open_menu(void) {
    /* Determine context song for quick Favorite / Add to Playlist / Edit Tags */
    menu_target_song = -1;
    if (scr == SCR_NOW && sn.valid) {
        menu_target_song = sn.song;
    } else if (scr == SCR_GRID) {
        View *v = &vs[vd];
        int n = view_n(v);
        if (n > 0 && v->sel >= 0 && v->sel < n) {
            if (v->kind == VK_SONGS || v->kind == VK_ALBUM_SONGS || v->kind == VK_PL_SONGS || v->kind == VK_FOLDERS) {
                menu_target_song = song_of(v, v->sel);
            }
        }
    } else if (scr == SCR_SEARCH) {
        menu_target_song = search_selected_song();
    }

    menu_l_n = 0;
    if (scr == SCR_NOW) {
        if (sn.valid) menu_l_ids[menu_l_n++] = M_QUEUE;
        menu_l_ids[menu_l_n++] = M_SLEEP;
        menu_l_ids[menu_l_n++] = M_LYRICS;
        if (sn.valid) {
            menu_l_ids[menu_l_n++] = M_FAV;
            menu_l_ids[menu_l_n++] = M_ADDPL;
        }
        if (sn.valid && !sn.ended) menu_l_ids[menu_l_n++] = M_BG;
    } else {
        if (sn.valid && !sn.ended) {
            menu_l_ids[menu_l_n++] = M_BG;
            menu_l_ids[menu_l_n++] = M_QUEUE;
        } else if (rs_valid && g_nsongs > 0) {
            menu_l_ids[menu_l_n++] = M_RESUME_LAST;
        } else {
            menu_l_ids[menu_l_n++] = M_RESUME;
        }
        menu_l_ids[menu_l_n++] = M_SLEEP;
        menu_l_ids[menu_l_n++] = M_SORT;
        menu_l_ids[menu_l_n++] = M_SEARCH;
        menu_l_ids[menu_l_n++] = M_RESCAN;
    }

    menu_r_n = 0;
    menu_r_ids[menu_r_n++] = M_SUB_AUDIO;
    menu_r_ids[menu_r_n++] = M_SUB_HW;
    menu_r_ids[menu_r_n++] = M_THEME;
    menu_r_ids[menu_r_n++] = M_LANG;
    menu_r_ids[menu_r_n++] = M_CONTROLS;
    menu_r_ids[menu_r_n++] = M_QUIT;

    menu_col = 0;
    menu_sel = 0;
    menu_open = 1;
    theme_open = 0;
    pick_open = 0;
    queue_open = 0;
    sub_open = 0;
    sub_sel = 0;
    controls_open = 0;
    controls_scroll = 0;
    opt_popup_close();
}

static void theme_press(int bt) {
    switch (bt) {
    case BT_UP:   theme_sel = theme_sel > 0 ? theme_sel - 1 : nthemes - 1; theme_cur = theme_sel; break;
    case BT_DOWN: theme_sel = theme_sel < nthemes - 1 ? theme_sel + 1 : 0; theme_cur = theme_sel; break;
    case BT_A:    theme_orig = theme_cur; settings_save(); theme_open = 0; break;
    case BT_B: case BT_MENU: theme_cur = theme_orig; theme_open = 0; break;
    }
    if (theme_sel < theme_top) theme_top = theme_sel;
    if (theme_sel >= theme_top + 8) theme_top = theme_sel - 7;
}

static void pick_press(int bt) {
    int n = npl + 1;
    switch (bt) {
    case BT_UP:   pick_sel = pick_sel > 0 ? pick_sel - 1 : n - 1; break;
    case BT_DOWN: pick_sel = pick_sel < n - 1 ? pick_sel + 1 : 0; break;
    case BT_B: case BT_MENU: pick_open = 0; break;
    case BT_A: {
        int tgt = (menu_target_song >= 0 && menu_target_song < g_nsongs) ? menu_target_song : (sn.valid ? sn.song : -1);
        pick_open = 0;
        sub_open = 0;
        menu_open = 0;
        if (tgt < 0) break;
        if (pick_sel == 0) {
            plname_open(tgt, scr);
        } else {
            int r = pl_add_path(pick_sel - 1, g_songs[tgt].path);
            char m[160];
            if (r > 0) {
                pl_save();
                snprintf(m, sizeof m, TR("已添加到「%s」", "Added to \"%s\""), pls[pick_sel - 1].name);
            } else if (r == 0) {
                snprintf(m, sizeof m, TR("已在「%s」中", "Already in \"%s\""), pls[pick_sel - 1].name);
            } else {
                snprintf(m, sizeof m, "%s", TR("添加歌曲失败", "Couldn't add the song"));
            }
            ui_toast(m);
        }
        break;
    }
    }
    if (pick_sel < pick_top) pick_top = pick_sel;
    if (pick_sel >= pick_top + 8) pick_top = pick_sel - 7;
}

static void queue_open_modal(void) {
    int total = engine_get_queue(NULL, 0, &g_qbuf_cur);
    free(g_qbuf);
    g_qbuf = NULL;
    g_qbuf_n = 0;
    if (total > 0) {
        int cap = total > 2000 ? 2000 : total;
        g_qbuf = malloc((size_t)cap * sizeof(int));
        if (g_qbuf) {
            int got = engine_get_queue(g_qbuf, cap, &g_qbuf_cur);
            g_qbuf_n = got < cap ? got : cap;
        }
    }
    queue_sel = (g_qbuf_cur >= 0 && g_qbuf_cur < g_qbuf_n) ? g_qbuf_cur : 0;
    queue_top = queue_sel > 4 ? queue_sel - 4 : 0;
    if (g_qbuf_n > 9 && queue_top > g_qbuf_n - 9) queue_top = g_qbuf_n - 9;
    if (queue_top < 0) queue_top = 0;
    queue_open = 1;
}

static void queue_press(int bt) {
    int vis = 9;
    switch (bt) {
    case BT_UP:   if (g_qbuf_n > 0) queue_sel = queue_sel > 0 ? queue_sel - 1 : g_qbuf_n - 1; break;
    case BT_DOWN: if (g_qbuf_n > 0) queue_sel = queue_sel < g_qbuf_n - 1 ? queue_sel + 1 : 0; break;
    case BT_L1:   queue_sel -= vis; if (queue_sel < 0) queue_sel = 0; break;
    case BT_R1:   queue_sel += vis; if (queue_sel >= g_qbuf_n) queue_sel = g_qbuf_n > 0 ? g_qbuf_n - 1 : 0; break;
    case BT_B: case BT_MENU: queue_open = 0; break;
    case BT_A:
        if (g_qbuf_n > 0 && queue_sel >= 0 && queue_sel < g_qbuf_n) {
            pending_song = g_qbuf[queue_sel];
            engine_jump_queue(queue_sel);
            queue_open = 0;
            sub_open = 0;
            menu_open = 0;
            scr = SCR_NOW;
        }
        break;
    }
    if (queue_sel < queue_top) queue_top = queue_sel;
    if (queue_sel >= queue_top + vis) queue_top = queue_sel - vis + 1;
}

static void menu_apply_choice(int id, int val) {
    char msg[128];
    switch (id) {
    case M_SLEEP:
        sleep_set_mode(val);
        snprintf(msg, sizeof(msg), TR("睡眠定时: %s", "Sleep Timer: %s"), sleep_mode_label(val));
        ui_toast(msg);
        break;
    case M_RG: {
        engine_set_replaygain_mode((ReplayGainMode)val);
        settings_save();
        const char *rgl = (val == RG_TRACK) ? TR("单曲", "Track") : (val == RG_ALBUM ? TR("专辑", "Album") : TR("关闭", "Off"));
        snprintf(msg, sizeof(msg), TR("响度均衡 (ReplayGain): %s", "ReplayGain: %s"), rgl);
        ui_toast(msg);
        break;
    }
    case M_SORT:
        browse_set_sort((BrowseSortMode)val);
        browse_apply_sort();
        vd = 0;
        reset_roots();
        vs[0] = saved_root[tab];
        settings_save();
        snprintf(msg, sizeof(msg), TR("曲库排序: %s", "Sort By: %s"), browse_sort_label((BrowseSortMode)val));
        ui_toast(msg);
        break;
    case M_ECO: {
        platform_eco_set_mode((EcoMode)val);
        settings_save();
        int eco_khz = (val == ECO_MODE_LIGHT) ? 816000 : ((val == ECO_MODE_BALANCED) ? 600000 : ((val == ECO_MODE_EXTREME) ? 408000 : 0));
        int steps = (platform_cpu_uv_available() && eco_khz > 0)
                    ? platform_cpu_uv_steps_for_khz(eco_khz, platform_cpu_uv_get_mode()) : 0;
        if (steps > 0) {
            char uvs[16];
            fmt_mv_x10(steps * 125, uvs, sizeof(uvs));
            snprintf(msg, sizeof(msg), TR("息屏省电: %s (降压 -%smV)", "Screen-Off Eco: %s (UV -%smV)"),
                     platform_eco_mode_label((EcoMode)val), uvs);
        } else {
            snprintf(msg, sizeof(msg), TR("息屏省电: %s", "Screen-Off Eco: %s"), platform_eco_mode_label((EcoMode)val));
        }
        ui_toast(msg);
        break;
    }
    case M_CPU: {
        platform_cpu_set_mode((CpuMode)val);
        settings_save();
        int mhz = platform_cpu_applied_mhz();
        int uv_mv = platform_cpu_uv_applied_mv_x10();
        int vcpu  = platform_cpu_vcpu_mv_x10();
        if (mhz > 0 && uv_mv > 0 && vcpu > 0) {
            char uvs[16], vcs[16];
            fmt_mv_x10(uv_mv, uvs, sizeof(uvs));
            fmt_mv_x10(vcpu, vcs, sizeof(vcs));
            snprintf(msg, sizeof(msg), TR("亮屏 CPU: %s (%dMHz · -%smV → %smV)", "CPU: %s (%dMHz · -%smV -> %smV)"),
                     platform_cpu_mode_label((CpuMode)val), mhz, uvs, vcs);
        } else if (mhz > 0) {
            snprintf(msg, sizeof(msg), TR("亮屏 CPU: %s (%dMHz)", "CPU Mode: %s (%dMHz)"), platform_cpu_mode_label((CpuMode)val), mhz);
        } else {
            snprintf(msg, sizeof(msg), TR("亮屏 CPU: %s", "CPU Mode: %s"), platform_cpu_mode_label((CpuMode)val));
        }
        ui_toast(msg);
        break;
    }
    case M_CPU_UV: {
        platform_cpu_uv_set_mode((CpuUvMode)val);
        settings_save();
        int uv_mv = platform_cpu_uv_applied_mv_x10();
        int vcpu  = platform_cpu_vcpu_mv_x10();
        if (val == CPU_UV_OFF) {
            snprintf(msg, sizeof(msg), TR("CPU 降压: %s", "CPU UV: %s"), platform_cpu_uv_mode_label((CpuUvMode)val));
        } else if (uv_mv > 0 && vcpu > 0) {
            char uvs[16], vcs[16];
            fmt_mv_x10(uv_mv, uvs, sizeof(uvs));
            fmt_mv_x10(vcpu, vcs, sizeof(vcs));
            snprintf(msg, sizeof(msg), TR("CPU 降压: %s (-%smV → %smV)", "CPU UV: %s (-%smV -> %smV)"),
                     platform_cpu_uv_mode_label((CpuUvMode)val), uvs, vcs);
        } else {
            snprintf(msg, sizeof(msg), TR("CPU 降压: %s (锁频/息屏时生效)", "CPU UV: %s (Active on Locked/Eco)"),
                     platform_cpu_uv_mode_label((CpuUvMode)val));
        }
        ui_toast(msg);
        break;
    }
    case M_LED:
        platform_led_set_mode((LedMode)val);
        engine_set_vu_enabled(val == LED_MODE_VU);
        settings_save();
        snprintf(msg, sizeof(msg), TR("氛围灯光: %s", "LED Mode: %s"), platform_led_mode_label((LedMode)val));
        ui_toast(msg);
        break;
    }
}

static void menu_step_item(int id, int d, int is_a) {
    char msg[128];
    switch (id) {
    case M_RESUME: if (is_a) menu_open = 0; break;
    case M_RESUME_LAST: if (is_a) { menu_open = 0; resume_playback(); } break;
    case M_BG:     if (is_a) enter_bg(); break;
    case M_QUEUE:  if (is_a) queue_open_modal(); break;
    case M_SLEEP:
        if (is_a) {
            const char *opts[SLEEP_COUNT];
            for (int i = 0; i < SLEEP_COUNT; i++) opts[i] = sleep_mode_label(i);
            opt_popup_open(M_SLEEP, TR("睡眠定时", "Sleep Timer"), opts, SLEEP_COUNT, g_sleep_mode);
        } else {
            menu_apply_choice(M_SLEEP, (g_sleep_mode + (d >= 0 ? 1 : SLEEP_COUNT - 1)) % SLEEP_COUNT);
        }
        break;
    case M_FAV:
        if (is_a && menu_target_song >= 0) {
            fav_toggle_song(menu_target_song);
        }
        break;
    case M_LYRICS:
        g_lrc_view = !g_lrc_view;
        settings_save();
        ui_toast(g_lrc_view ? TR("已开启歌词显示", "Lyrics View On") : TR("已关闭歌词显示", "Lyrics View Off"));
        break;
    case M_LRC_OFFSET: {
        g_lrc_offset += (d >= 0) ? 0.5f : -0.5f;
        if (g_lrc_offset < -15.0f) g_lrc_offset = -15.0f;
        if (g_lrc_offset > 15.0f) g_lrc_offset = 15.0f;
        snprintf(msg, sizeof(msg), TR("歌词偏移: %+.1f 秒", "Lyrics Offset: %+.1fs"), g_lrc_offset);
        ui_toast(msg);
        break;
    }
    case M_RG:
        if (is_a) {
            const char *opts[RG_COUNT] = { TR("关闭", "Off"), TR("单曲 (Track)", "Track"), TR("专辑 (Album)", "Album") };
            opt_popup_open(M_RG, TR("响度均衡 (ReplayGain)", "ReplayGain"), opts, RG_COUNT, (int)engine_get_replaygain_mode());
        } else {
            menu_apply_choice(M_RG, ((int)engine_get_replaygain_mode() + (d >= 0 ? 1 : RG_COUNT - 1)) % RG_COUNT);
        }
        break;
    case M_SORT:
        if (is_a) {
            const char *opts[SORT_MODE_COUNT];
            for (int i = 0; i < SORT_MODE_COUNT; i++) opts[i] = browse_sort_label((BrowseSortMode)i);
            opt_popup_open(M_SORT, TR("曲库排序方式", "Library Sort By"), opts, SORT_MODE_COUNT, (int)browse_get_sort());
        } else {
            menu_apply_choice(M_SORT, ((int)browse_get_sort() + (d >= 0 ? 1 : SORT_MODE_COUNT - 1)) % SORT_MODE_COUNT);
        }
        break;
    case M_EQ:
        if (is_a) { eq_ret_scr = scr; menu_open = 0; sub_open = 0; scr = SCR_EQ; }
        break;
    case M_TAGS:
        if (is_a && menu_target_song >= 0) { menu_open = 0; sub_open = 0; tags_open_song(menu_target_song); }
        break;
    case M_ADDPL:  if (is_a && menu_target_song >= 0) { pick_open = 1; pick_sel = 0; pick_top = 0; } break;
    case M_SEARCH: if (is_a) { menu_open = 0; sub_open = 0; search_open(); } break;
    case M_RESCAN: if (is_a) { menu_open = 0; sub_open = 0; rescan_library(); } break;
    case M_SUB_AUDIO:
        if (is_a) { sub_open = 1; sub_sel = 0; sub_build_items(1); }
        break;
    case M_SUB_HW:
        if (is_a) { menu_open = 0; sub_open = 0; hw_screen_open(0); }
        break;
    case M_OS_ENGINE:
        if (is_a) { menu_open = 0; sub_open = 0; hw_screen_open(1); }
        break;
    case M_CONTROLS:
        if (is_a) { controls_open = 1; controls_scroll = 0; }
        break;
    case M_USB_MTP: if (is_a) usb_toggle(); break;
    case M_THEME:
        if (is_a) { theme_open = 1; theme_sel = theme_orig = theme_cur; theme_top = theme_sel > 7 ? theme_sel - 7 : 0; }
        break;
    case M_LANG:
        g_ui_lang = (UiLang)((g_ui_lang + (d >= 0 ? 1 : LANG_COUNT - 1)) % LANG_COUNT);
        settings_save();
        ui_toast(g_ui_lang == LANG_ZH ? "已切换为简体中文" : "Switched to English");
        break;
    case M_KEEP_AWAKE:
        g_keep_awake_cfg = !g_keep_awake_cfg;
        platform_keep_awake_set(g_keep_awake_cfg);
        settings_save();
        ui_toast(g_keep_awake_cfg
                 ? TR("防休眠接管已开启 (短按电源黑屏 / 长按关机)", "Keep-Awake On (Power: Short=ScreenOff, Long=PowerOff)")
                 : TR("防休眠接管已关闭 (恢复原厂电源键休眠)", "Keep-Awake Off (Stock sleep restored)"));
        break;
    case M_ECO:
        if (is_a) {
            const char *opts[ECO_MODE_COUNT];
            for (int i = 0; i < ECO_MODE_COUNT; i++) opts[i] = platform_eco_mode_label((EcoMode)i);
            opt_popup_open(M_ECO, TR("息屏省电策略", "Screen-Off Eco Mode"), opts, ECO_MODE_COUNT, (int)platform_eco_get_mode());
        } else {
            menu_apply_choice(M_ECO, ((int)platform_eco_get_mode() + d + ECO_MODE_COUNT) % ECO_MODE_COUNT);
        }
        break;
    case M_CPU:
        if (is_a) {
            const char *opts[CPU_MODE_COUNT];
            for (int i = 0; i < CPU_MODE_COUNT; i++) opts[i] = platform_cpu_mode_label((CpuMode)i);
            opt_popup_open(M_CPU, TR("亮屏 CPU 性能档位", "Bright-Screen CPU Mode"), opts, CPU_MODE_COUNT, (int)platform_cpu_get_mode());
        } else {
            menu_apply_choice(M_CPU, ((int)platform_cpu_get_mode() + d + CPU_MODE_COUNT) % CPU_MODE_COUNT);
        }
        break;
    case M_CPU_UV:
        if (!platform_cpu_uv_available()) {
            ui_toast(TR("未检测到 tcs4838 降压芯片", "tcs4838 regulator not detected"));
            break;
        }
        if (is_a) {
            const char *opts[CPU_UV_COUNT];
            for (int i = 0; i < CPU_UV_COUNT; i++) opts[i] = platform_cpu_uv_mode_label((CpuUvMode)i);
            opt_popup_open(M_CPU_UV, TR("CPU 独立降压 (tcs4838)", "CPU Undervolt (tcs4838)"), opts, CPU_UV_COUNT, (int)platform_cpu_uv_get_mode());
        } else {
            menu_apply_choice(M_CPU_UV, ((int)platform_cpu_uv_get_mode() + d + CPU_UV_COUNT) % CPU_UV_COUNT);
        }
        break;
    case M_LED:
        if (is_a) {
            const char *opts[LED_MODE_COUNT];
            for (int i = 0; i < LED_MODE_COUNT; i++) opts[i] = platform_led_mode_label((LedMode)i);
            opt_popup_open(M_LED, TR("氛围灯光效果", "RGB LED Mode"), opts, LED_MODE_COUNT, (int)platform_led_get_mode());
        } else {
            menu_apply_choice(M_LED, ((int)platform_led_get_mode() + d + LED_MODE_COUNT) % LED_MODE_COUNT);
        }
        break;
    case M_DIM: {
        int next = !platform_is_dim_mode();
        set_dim_mode_with_eq(next);
        if (next) { menu_open = 0; sub_open = 0; }
        ui_toast(next ? TR("暗夜模式已开启 (双击 A 暂停 / SELECT 或 B 退出)", "Dim Mode On (2xA Pause / SELECT or B Exit)")
                      : TR("暗夜模式已关闭", "Dim Mode Off"));
        break;
    }
    case M_USB_AUDIO:
        if (is_a) {
            if (!usbaudio_link_daemon_alive()) {
                if (!g_usb_launching) {
                    g_usb_launching = 1;
                    g_usb_launch_enter_scr = 1;
                    g_usb_prev_scr = scr;
                    usbaudio_link_launch_daemon_async();
                    ui_toast(TR("正在后台启动 UsbAudio 服务...", "Starting UsbAudio daemon..."));
                }
                menu_open = 0;
                sub_open = 0;
                break;
            }
            menu_open = 0;
            sub_open = 0;
            g_usb_prev_scr = scr;
            g_usb_sel = 0;
            scr = SCR_USB_AUDIO;
        }
        break;
    case M_QUIT:
        if (is_a) want_quit = 1;
        break;
    }
}

static void controls_press(int bt) {
    int total_rows = 0;
    controls_guide_rows(&total_rows);
    int vis = 10;
    int max_sc = total_rows > vis ? total_rows - vis : 0;
    switch (bt) {
    case BT_UP:   if (controls_scroll > 0) controls_scroll--; break;
    case BT_DOWN: if (controls_scroll < max_sc) controls_scroll++; break;
    case BT_L1: case BT_LEFT:
        controls_scroll -= 5;
        if (controls_scroll < 0) controls_scroll = 0;
        break;
    case BT_R1: case BT_RIGHT:
        controls_scroll += 5;
        if (controls_scroll > max_sc) controls_scroll = max_sc;
        break;
    case BT_A: case BT_B:
        controls_open = 0;
        break;
    case BT_MENU:
        controls_open = 0;
        sub_open = 0;
        menu_open = 0;
        break;
    }
}

static void sub_press(int bt) {
    sub_build_items(sub_open);
    if (sub_n <= 0) { sub_open = 0; return; }
    if (sub_sel >= sub_n) sub_sel = sub_n - 1;
    int id = sub_ids[sub_sel];
    switch (bt) {
    case BT_UP:   sub_sel = sub_sel > 0 ? sub_sel - 1 : sub_n - 1; break;
    case BT_DOWN: sub_sel = sub_sel < sub_n - 1 ? sub_sel + 1 : 0; break;
    case BT_LEFT: case BT_RIGHT:
    case BT_L1:   case BT_R1:
        if (menu_item_is_adjustable(id)) {
            menu_step_item(id, (bt == BT_RIGHT || bt == BT_R1) ? 1 : -1, 0);
        }
        break;
    case BT_A:
        menu_step_item(id, 1, 1);
        break;
    case BT_B:
        sub_open = 0;
        break;
    case BT_MENU:
        sub_open = 0;
        menu_open = 0;
        break;
    }
}

void menu_press(int bt) {
    if (opt_popup_is_open()) {
        int tag = opt_popup_tag();
        int chosen = -1;
        if (opt_popup_press(bt, &chosen) == 1 && chosen >= 0) {
            menu_apply_choice(tag, chosen);
        }
        return;
    }
    if (theme_open)    { theme_press(bt);    return; }
    if (pick_open)     { pick_press(bt);     return; }
    if (queue_open)    { queue_press(bt);    return; }
    if (controls_open) { controls_press(bt); return; }
    if (sub_open)      { sub_press(bt);      return; }

    int cnt = (menu_col == 0) ? menu_l_n : menu_r_n;
    const int *ids = (menu_col == 0) ? menu_l_ids : menu_r_ids;
    if (menu_sel >= cnt) menu_sel = cnt - 1;
    switch (bt) {
    case BT_UP:   menu_sel = menu_sel > 0 ? menu_sel - 1 : cnt - 1; break;
    case BT_DOWN: menu_sel = menu_sel < cnt - 1 ? menu_sel + 1 : 0; break;
    case BT_LEFT: case BT_RIGHT:
        /* Pure D-pad navigation: Left/Right switches columns cleanly */
        menu_col = 1 - menu_col;
        cnt = (menu_col == 0) ? menu_l_n : menu_r_n;
        if (menu_sel >= cnt) menu_sel = cnt - 1;
        break;
    case BT_L1: case BT_R1: {
        /* Quick-step focused adjustable option without leaving navigation mode */
        int id = ids[menu_sel];
        if (menu_item_is_adjustable(id)) {
            menu_step_item(id, bt == BT_R1 ? 1 : -1, 0);
        }
        break;
    }
    case BT_B: case BT_MENU: menu_open = 0; sub_open = 0; controls_open = 0; break;
    case BT_A:
        menu_step_item(ids[menu_sel], 1, 1);
        break;
    }
}
