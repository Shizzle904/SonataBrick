/*
 * Tabbed Hardware, Power & HQPlayer-Style SoC Oversampling Screen (SCR_HW):
 *   Tab 0: Power & CPU (Dim, LED, Keep-Awake, Eco, CPU Freq, CPU UV, USB MTP)
 *   Tab 1: SoC Oversampling (Two-Stage Decoupled: Output Engine x Pre-Filter)
 *   Tab 2: USB Audio Hub (Quick status + jump to USB Audio / DAC Hardware Details)
 * Includes:
 *   - Output Engine picker modal (Off / PCM / DSD64~256 & Trellis EC)
 *   - Categorized Pre-Filter picker modal (Character Styles / High-Prec Reference / DSD Direct)
 *     with concise Objective Spec + Listening Impression preview card
 *   - Non-blocking CPU/Eco tier-exceeded confirmation modal (Boost / Keep / Cancel)
 */
#include "../app_state.h"

#include <stdio.h>
#include <string.h>

enum {
    HW_TAB_POWER = 0,
    HW_TAB_OS    = 1,
    HW_TAB_USB   = 2,
    HW_TAB_COUNT = 3
};

static const SDL_Color COL_BLUE = { 100, 175, 255, 255 };
static const SDL_Color COL_WARN = { 245, 190, 90, 255 };
static const SDL_Color COL_ERR  = { 255, 105, 105, 255 };
static const SDL_Color COL_PURP = { 188, 138, 255, 255 };

static int    g_hw_tab = HW_TAB_POWER;
static int    g_hw_prev_scr = SCR_GRID;
static int    g_hw_sel[HW_TAB_COUNT] = { 0, 0, 0 };

/* Unified Picker Modal: kind 0 = Output Engine, kind 1 = Categorized Pre-Filter */
typedef struct {
    int is_header;
    int group;      /* OsFilterGroup (kind==1) or 0=Off/PCM, 1=DSD (kind==0) */
    int value;      /* OsOutMode (kind==0) or OsFilter (kind==1) */
} PickerRow;

#define PICKER_MAX_ROWS 32
static int       g_os_picker_open   = 0;
static int       g_os_picker_kind   = 0; /* 0 = Output Engine, 1 = Pre-Filter */
static PickerRow g_os_picker_rows[PICKER_MAX_ROWS];
static int       g_os_picker_nrows  = 0;
static int       g_os_picker_sel    = 0; /* always points to a non-header row */
static int       g_os_picker_scroll = 0;

/* Performance-tier exceeded warning modal state */
static int       g_os_warn_open     = 0;
static int       g_os_warn_sel      = 0; /* 0 = Boost & Enable, 1 = Keep Tier, 2 = Cancel */
static OsOutMode g_os_warn_out      = OS_OUT_OFF;
static OsFilter  g_os_warn_flt      = OS_FLT_SOXR_LIN;
static CpuMode   g_os_warn_want_cpu = CPU_MODE_DEFAULT;
static EcoMode   g_os_warn_want_eco = ECO_MODE_BALANCED;
static int       g_os_warn_need_cpu = 0;
static int       g_os_warn_need_eco = 0;

/* OptPopup tags for SCR_HW multi-option rows */
enum {
    HWPOP_LED     = 101,
    HWPOP_ECO     = 102,
    HWPOP_CPU     = 103,
    HWPOP_UV      = 104,
    HWPOP_MULT    = 105,
    HWPOP_HR      = 106,
    HWPOP_DSD     = 107,
    HWPOP_BT_GAIN = 108
};

static const char *bt_gain_mode_label(int m) {
    switch (m) {
    case 1:  return TR("+3 dB (动态响度 · 轻度)", "+3 dB (Dyn Loudness · Mild)");
    case 2:  return TR("+6 dB (动态响度 · 推荐)", "+6 dB (Dyn Loudness · Boost)");
    case 3:  return TR("+9 dB (动态响度 · 强力)", "+9 dB (Dyn Loudness · Strong)");
    default: return TR("关闭 (1.0x 原生直出)", "Off (1.0x Bit-Exact)");
    }
}

static void apply_bt_gain_mode(int next) {
    if (next < 0) next = 0;
    if (next > 3) next = 3;
    g_bt_gain_mode = next;
    settings_save();
    sync_bt_master_gain();
    char msg[120];
    snprintf(msg, sizeof(msg), TR("蓝牙动态响度: %s", "BT Dynamic Loudness: %s"), bt_gain_mode_label(next));
    ui_toast(msg);
}

static void fmt_rate_khz(int hz, char *out, size_t n) {
    if (hz <= 0) { snprintf(out, n, "--"); return; }
    if ((hz % 1000) == 0) snprintf(out, n, "%d kHz", hz / 1000);
    else snprintf(out, n, "%.1f kHz", (double)hz / 1000.0);
}

static void fmt_mv_x10(int mv_x10, char *out, size_t n) {
    if ((mv_x10 % 10) == 0) snprintf(out, n, "%d", mv_x10 / 10);
    else snprintf(out, n, "%d.%d", mv_x10 / 10, mv_x10 % 10);
}

static int cpu_mode_effective_mhz(CpuMode m) {
    switch (m) {
    case CPU_MODE_ULTRA_LOW: return 600;
    case CPU_MODE_LOW:       return 816;
    case CPU_MODE_BALANCED:  return 1200;
    case CPU_MODE_PERF:      return 2000;
    default:                 return 1800; /* ondemand scales dynamically */
    }
}

/* Returns 1 if selected (out_mode, filter) combo exceeds current CPU or screen-off Eco tier. */
static int os_check_tier_deficit(OsOutMode out_mode, OsFilter filter,
                                 CpuMode *out_cpu, EcoMode *out_eco,
                                 int *need_cpu_out, int *need_eco_out) {
    int min_mhz = 0, rec_cpu = 0, max_eco = 3;
    os_combo_power_req(out_mode, filter, &min_mhz, &rec_cpu, &max_eco);

    CpuMode cur_cpu = platform_cpu_get_mode();
    EcoMode cur_eco = platform_eco_get_mode();
    CpuMode want_cpu = cur_cpu;
    EcoMode want_eco = cur_eco;
    int need_cpu = 0, need_eco = 0;

    if (out_mode != OS_OUT_OFF && min_mhz > 0) {
        if (cpu_mode_effective_mhz(cur_cpu) < min_mhz) {
            if (rec_cpu >= 0 && rec_cpu < CPU_MODE_COUNT) {
                want_cpu = (CpuMode)rec_cpu;
                need_cpu = 1;
            }
        }
        if ((int)cur_eco > max_eco) {
            want_eco = (EcoMode)max_eco;
            need_eco = 1;
        }
    }

    if (out_cpu) *out_cpu = want_cpu;
    if (out_eco) *out_eco = want_eco;
    if (need_cpu_out) *need_cpu_out = need_cpu;
    if (need_eco_out) *need_eco_out = need_eco;
    return (need_cpu || need_eco) ? 1 : 0;
}

static SDL_Color out_accent_color(OsOutMode mode) {
    if (mode == OS_OUT_OFF) return GRAY;
    return os_out_meta(mode)->is_dsd ? COL_PURP : ACCENT;
}

static SDL_Color filter_group_color(OsFilterGroup grp) {
    switch (grp) {
    case OS_FGRP_CHAR:       return COL_WARN;
    case OS_FGRP_REF:        return COL_BLUE;
    case OS_FGRP_DSD_BYPASS: return COL_PURP;
    default:                 return GRAY;
    }
}

/* ---- Unified Picker Modal Helpers ---- */

#define PICKER_VISIBLE_ROWS 8

static void picker_ensure_visible(void) {
    if (g_os_picker_nrows <= PICKER_VISIBLE_ROWS) {
        g_os_picker_scroll = 0;
        return;
    }
    int want_top = g_os_picker_sel;
    if (want_top > 0 && g_os_picker_rows[want_top - 1].is_header) {
        want_top--;
    }
    if (want_top < g_os_picker_scroll) {
        g_os_picker_scroll = want_top;
    } else if (g_os_picker_sel >= g_os_picker_scroll + PICKER_VISIBLE_ROWS) {
        g_os_picker_scroll = g_os_picker_sel - PICKER_VISIBLE_ROWS + 1;
    }
    int max_sc = g_os_picker_nrows - PICKER_VISIBLE_ROWS;
    if (g_os_picker_scroll < 0) g_os_picker_scroll = 0;
    if (g_os_picker_scroll > max_sc) g_os_picker_scroll = max_sc;
}

static void picker_open_output_engine(void) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    g_os_picker_kind = 0;
    g_os_picker_nrows = 0;
    int cur_row = -1;

    /* Group 0: Native / PCM */
    g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 1, 0, 0 };
    for (int m = 0; m < OS_OUT_COUNT; m++) {
        if (os_out_meta((OsOutMode)m)->is_dsd) continue;
        if (g_os_picker_nrows < PICKER_MAX_ROWS) {
            if ((OsOutMode)m == g_os_out_mode) cur_row = g_os_picker_nrows;
            g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 0, 0, m };
        }
    }
    /* Group 1: 1-bit DSD Modulators */
    g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 1, 1, 0 };
    for (int m = 0; m < OS_OUT_COUNT; m++) {
        if (!os_out_meta((OsOutMode)m)->is_dsd) continue;
        if (!os_out_available_for_dac((OsOutMode)m, ust.dac_fmt_mask, ust.max_native_dsd_osr)) continue;
        if (g_os_picker_nrows < PICKER_MAX_ROWS) {
            if ((OsOutMode)m == g_os_out_mode) cur_row = g_os_picker_nrows;
            g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 0, 1, m };
        }
    }
    if (cur_row < 0) {
        for (int i = 0; i < g_os_picker_nrows; i++) {
            if (!g_os_picker_rows[i].is_header) { cur_row = i; break; }
        }
    }
    g_os_picker_sel = cur_row;
    g_os_picker_scroll = 0;
    picker_ensure_visible();
    g_os_picker_open = 1;
}

static void picker_open_prefilter(void) {
    g_os_picker_kind = 1;
    g_os_picker_nrows = 0;
    int cur_row = -1;
    OsOutMode eff_out = (g_os_out_mode == OS_OUT_OFF) ? OS_OUT_PCM : g_os_out_mode;
    OsFilter cur_flt = os_normalize_filter_for_out(g_os_filter, eff_out);

    for (int g = 0; g < OS_FGRP_COUNT; g++) {
        int has_any = 0;
        for (int f = 0; f < OS_FLT_COUNT; f++) {
            if (os_filter_meta((OsFilter)f)->group == (OsFilterGroup)g &&
                os_filter_available_for_out((OsFilter)f, eff_out)) {
                has_any = 1;
                break;
            }
        }
        if (!has_any) continue;
        if (g_os_picker_nrows < PICKER_MAX_ROWS) {
            g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 1, g, 0 };
        }
        for (int f = 0; f < OS_FLT_COUNT; f++) {
            if (os_filter_meta((OsFilter)f)->group != (OsFilterGroup)g) continue;
            if (!os_filter_available_for_out((OsFilter)f, eff_out)) continue;
            if (g_os_picker_nrows < PICKER_MAX_ROWS) {
                if ((OsFilter)f == cur_flt) cur_row = g_os_picker_nrows;
                g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 0, g, f };
            }
        }
    }
    if (cur_row < 0) {
        for (int i = 0; i < g_os_picker_nrows; i++) {
            if (!g_os_picker_rows[i].is_header) { cur_row = i; break; }
        }
    }
    g_os_picker_sel = cur_row;
    g_os_picker_scroll = 0;
    picker_ensure_visible();
    g_os_picker_open = 1;
}

static void picker_move(int dir) {
    if (g_os_picker_nrows <= 0) return;
    int idx = g_os_picker_sel;
    for (int step = 0; step < g_os_picker_nrows; step++) {
        idx = (idx + dir + g_os_picker_nrows) % g_os_picker_nrows;
        if (!g_os_picker_rows[idx].is_header) {
            g_os_picker_sel = idx;
            picker_ensure_visible();
            return;
        }
    }
}

static void picker_jump_group(int dir) {
    if (g_os_picker_nrows <= 0) return;
    int max_grp = (g_os_picker_kind == 0) ? 2 : OS_FGRP_COUNT;
    int cur_g = g_os_picker_rows[g_os_picker_sel].group;
    for (int step = 1; step <= max_grp; step++) {
        int want_g = (cur_g + dir * step + max_grp * 2) % max_grp;
        for (int i = 0; i < g_os_picker_nrows; i++) {
            if (!g_os_picker_rows[i].is_header && g_os_picker_rows[i].group == want_g) {
                g_os_picker_sel = i;
                picker_ensure_visible();
                return;
            }
        }
    }
}

static void apply_oversample_combo_now(OsOutMode out_mode, OsFilter filter) {
    g_os_out_mode = out_mode;
    g_os_filter = os_normalize_filter_for_out(filter, out_mode);
    settings_save();
    apply_usb_audio_route(0);

    char msg[128];
    if (out_mode == OS_OUT_OFF) {
        snprintf(msg, sizeof(msg), "%s", TR("超采样: 关闭 (原生直通)", "Oversampling: Off (Bit-Exact)"));
    } else {
        char cb[48];
        os_combo_badge(g_os_out_mode, g_os_filter, cb, sizeof(cb));
        snprintf(msg, sizeof(msg), TR("超采样已切换: %s", "Oversampling: %s"), cb);
    }
    ui_toast(msg);
}

void hw_screen_open(int initial_tab) {
    if (scr != SCR_HW && scr != SCR_USB_AUDIO && scr != SCR_USB_DAC_DETAIL) {
        g_hw_prev_scr = scr;
    }
    if (initial_tab >= 0 && initial_tab < HW_TAB_COUNT) {
        g_hw_tab = initial_tab;
    }
    g_os_picker_open = 0;
    g_os_warn_open = 0;
    opt_popup_close();
    scr = SCR_HW;
    dirty = 1;
}

static void draw_card_box(int x, int y, int w, int h, int rad, int sel,
                          int br, int bg_, int bb, int ar, int ag, int ab) {
    fill_round(x, y, w, h, rad, br, bg_, bb, 255);
    if (sel) {
        fill_round(x + S(3), y + S(6), S(5), h - S(12), S(2), ar, ag, ab, 255);
        draw_round_outline(x, y, w, h, rad, S(2), ar, ag, ab, 235);
    }
}

static void draw_hw_tabs(int cr, int cg, int cb, int ar, int ag, int ab) {
    const char *labels[HW_TAB_COUNT] = {
        TR("电源与性能", "Power & CPU"),
        TR("SoC 超采样", "SoC Oversample"),
        TR("USB / 蓝牙", "USB / BT")
    };
    int bar_x = S(28), bar_y = S(68), bar_w = W - S(56), bar_h = S(44);
    fill_round(bar_x, bar_y, bar_w, bar_h, S(10), cr, cg, cb, 220);
    int tw = bar_w / HW_TAB_COUNT;
    for (int i = 0; i < HW_TAB_COUNT; i++) {
        int tx = bar_x + i * tw;
        int active = (i == g_hw_tab);
        if (active) {
            fill_round(tx + S(4), bar_y + S(4), tw - S(8), bar_h - S(8), S(8),
                       ar / 3 + 18, ag / 3 + 22, ab / 3 + 26, 255);
            draw_round_outline(tx + S(4), bar_y + S(4), tw - S(8), bar_h - S(8), S(8),
                               S(2), ar, ag, ab, 235);
        }
        draw_text_vcenter(F_M, labels[i], tx + tw / 2, bar_y, bar_h, tw - S(16), 1,
                          active ? WHITE : GRAY);
    }
}

static void draw_tab_power(int cr, int cg, int cb, int sr_, int sg_, int sb_, int ar, int ag, int ab) {
    fill_round(S(28), S(122), W - S(56), S(74), S(12), cr, cg, cb, 255);
    char cs[96], st1[180], st2[180];
    cpu_state(cs, sizeof(cs));
    int vcpu = platform_cpu_vcpu_mv_x10();
    int uvmv = platform_cpu_uv_applied_mv_x10();
    if (vcpu > 0) {
        char vs[16], us[16];
        fmt_mv_x10(vcpu, vs, sizeof(vs));
        fmt_mv_x10(uvmv, us, sizeof(us));
        snprintf(st1, sizeof(st1), TR("SoC 实时状态: %s · 核压 %smV (-%smV)",
                                      "SoC Live: %s · Vcpu %smV (-%smV)"), cs, vs, us);
    } else {
        snprintf(st1, sizeof(st1), TR("SoC 实时状态: %s", "SoC Live: %s"), cs);
    }
    char cbadge[48];
    os_combo_badge(g_os_out_mode, g_os_filter, cbadge, sizeof(cbadge));
    int def = os_check_tier_deficit(g_os_out_mode, g_os_filter, NULL, NULL, NULL, NULL);
    snprintf(st2, sizeof(st2), TR("当前超采样: %s · 息屏: %s%s",
                                  "Oversampling: %s · Eco: %s%s"),
             cbadge[0] ? cbadge : TR("关闭 (原生直通)", "Off (Bit-Exact)"),
             platform_eco_mode_label(platform_eco_get_mode()),
             def ? TR("  [⚠ 低于推荐档位]", "  [⚠ Below Rec Tier]") : "");
    draw_text(F_S, st1, S(48), S(132), W - S(96), 0, WHITE);
    draw_text(F_S, st2, S(48), S(162), W - S(96), 0, def ? COL_WARN : (g_os_out_mode != OS_OUT_OFF ? ACCENT : GRAY));

    const char *names[7] = {
        TR("暗夜护眼模式", "Dim Night Mode"),
        TR("氛围灯光效果", "RGB LED Mode"),
        TR("防休眠电源键接管", "Keep-Awake Power Grab"),
        TR("息屏省电策略", "Screen-Off Eco Mode"),
        TR("亮屏 CPU 性能档位", "Bright-Screen CPU Mode"),
        TR("CPU 独立降压 (tcs4838)", "CPU Undervolt (tcs4838)"),
        TR("USB 传歌模式 (MTP)", "USB File Transfer (MTP)")
    };
    char vals[7][96];
    snprintf(vals[0], sizeof(vals[0]), "%s", platform_is_dim_mode() ? TR("开启", "On") : TR("关闭", "Off"));
    snprintf(vals[1], sizeof(vals[1]), "%s  \xE2\x80\xBA", platform_led_mode_label(platform_led_get_mode()));
    snprintf(vals[2], sizeof(vals[2]), "%s", g_keep_awake_cfg ? TR("开启", "On") : TR("关闭", "Off"));
    snprintf(vals[3], sizeof(vals[3]), "%s  \xE2\x80\xBA", platform_eco_mode_label(platform_eco_get_mode()));
    snprintf(vals[4], sizeof(vals[4]), "%s  \xE2\x80\xBA", platform_cpu_mode_label(platform_cpu_get_mode()));
    if (!platform_cpu_uv_available()) {
        snprintf(vals[5], sizeof(vals[5]), "%s", TR("硬件不支持", "Unavailable"));
    } else {
        snprintf(vals[5], sizeof(vals[5]), "%s  \xE2\x80\xBA", platform_cpu_uv_mode_label(platform_cpu_uv_get_mode()));
    }
    snprintf(vals[6], sizeof(vals[6]), "%s",
             g_usb_toggling ? TR("切换中...", "Switching...") : (usb_on ? TR("已开启 (连接电脑)", "ON (Connected)") : TR("关闭", "Off")));

    int accent[7] = {
        platform_is_dim_mode(), platform_led_get_mode() != LED_MODE_OFF,
        g_keep_awake_cfg, platform_eco_get_mode() != ECO_MODE_OFF,
        platform_cpu_get_mode() != CPU_MODE_DEFAULT,
        platform_cpu_uv_available() && platform_cpu_uv_get_mode() != CPU_UV_OFF,
        usb_on || g_usb_toggling
    };
    int fh = fonts[F_M] ? TTF_FontHeight(fonts[F_M]) : S(30);
    for (int i = 0; i < 7; i++) {
        int ry = S(206) + i * S(68);
        int sel = (i == g_hw_sel[HW_TAB_POWER]);
        draw_card_box(S(28), ry, W - S(56), S(58), S(10), sel,
                      sel ? sr_ : cr, sel ? sg_ : cg, sel ? sb_ : cb, ar, ag, ab);
        draw_text(F_M, names[i], S(52), ry + (S(58) - fh) / 2, S(400), 0, sel ? WHITE : GRAY);
        draw_text(F_M, vals[i], W - S(52), ry + (S(58) - fh) / 2, S(460), 2,
                  sel ? WHITE : (accent[i] ? ACCENT : DIM));
    }
}

static void draw_tab_oversample(int cr, int cg, int cb, int sr_, int sg_, int sb_, int ar, int ag, int ab) {
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);

    OsFilter eff_flt = os_normalize_filter_for_out(g_os_filter, g_os_out_mode);
    const OsOutMeta *om = os_out_meta(g_os_out_mode);
    const OsFilterMeta *fm = os_filter_meta(eff_flt);

    int min_mhz = 0, rec_cpu = 0, max_eco = 3;
    os_combo_power_req(g_os_out_mode, eff_flt, &min_mhz, &rec_cpu, &max_eco);
    int deficit = os_check_tier_deficit(g_os_out_mode, eff_flt, NULL, NULL, NULL, NULL);

    /* Live Oversampling Pipeline Card (y = 120..216, h = 96) */
    fill_round(S(28), S(120), W - S(56), S(96), S(12), cr, cg, cb, 255);
    draw_round_outline(S(28), S(120), W - S(56), S(96), S(12), S(2),
                       deficit ? COL_WARN.r : (g_os_out_mode != OS_OUT_OFF ? ar : 90),
                       deficit ? COL_WARN.g : (g_os_out_mode != OS_OUT_OFF ? ag : 95),
                       deficit ? COL_WARN.b : (g_os_out_mode != OS_OUT_OFF ? ab : 110), 220);

    char l1[200], l2[200], l3[200];
    if (ainfo.out_route != ENGINE_ROUTE_DMIX && ainfo.playing_valid) {
        char sr_in[24], sr_out[24], cb_live[48];
        fmt_rate_khz(ainfo.src_sample_rate, sr_in, sizeof(sr_in));
        fmt_rate_khz(ainfo.sample_rate, sr_out, sizeof(sr_out));
        os_combo_badge(ainfo.os_out_mode, ainfo.os_filter, cb_live, sizeof(cb_live));
        const char *dev_tag = (ainfo.out_route == ENGINE_ROUTE_USB) ? "USB"
                            : (ainfo.out_route == ENGINE_ROUTE_BT ? (ainfo.bt_codec[0] ? ainfo.bt_codec : "BT")
                                                                  : TR("内置", "Built-in"));
        if (ainfo.os_is_native_dsd) {
            snprintf(l1, sizeof(l1), TR("实时链路: %s %s  \xE2\x86\x92  Native %s (%s hw 直驱)",
                                        "Live Chain: %s %s  \xE2\x86\x92  Native %s (%s hw)"),
                     ainfo.src_codec[0] ? ainfo.src_codec : "PCM", sr_in, cb_live, sr_out);
        } else if (ainfo.os_is_dop) {
            snprintf(l1, sizeof(l1), TR("实时链路: %s %s  \xE2\x86\x92  DoP %s (%s %d-bit%s)",
                                        "Live Chain: %s %s  \xE2\x86\x92  DoP %s (%s %d-bit%s)"),
                     ainfo.src_codec[0] ? ainfo.src_codec : "PCM", sr_in, cb_live, sr_out,
                     ainfo.hw_bit_depth, ainfo.direct_hw ? " hw" : "");
        } else if (ainfo.os_out_mode != OS_OUT_OFF && ainfo.os_factor > 1) {
            int cross_44_48 = ((ainfo.out_route == ENGINE_ROUTE_BUILTIN_DIRECT || ainfo.out_route == ENGINE_ROUTE_BT) &&
                               ainfo.src_sample_rate > 0 && (ainfo.src_sample_rate % 44100) == 0 &&
                               (ainfo.sample_rate % 48000) == 0);
            if (cross_44_48) {
                snprintf(l1, sizeof(l1), TR("实时链路 (%s): %s %s \xE2\x86\x92 48k\xC3\x97%d \xE2\x86\x92 %s (%s · %d-bit)",
                                            "Live (%s): %s %s \xE2\x86\x92 48k\xC3\x97%d \xE2\x86\x92 %s (%s · %d-bit)"),
                         dev_tag, ainfo.src_codec[0] ? ainfo.src_codec : "PCM", sr_in,
                         ainfo.os_factor, sr_out, cb_live, ainfo.hw_bit_depth);
            } else {
                snprintf(l1, sizeof(l1), TR("实时链路 (%s): %s %s  \xE2\x86\x92  %s (%dx %s · %d-bit)",
                                            "Live (%s): %s %s  \xE2\x86\x92  %s (%dx %s · %d-bit)"),
                         dev_tag, ainfo.src_codec[0] ? ainfo.src_codec : "PCM", sr_in, sr_out,
                         ainfo.os_factor, cb_live, ainfo.hw_bit_depth);
            }
        } else {
            snprintf(l1, sizeof(l1), TR("实时链路 (%s): %s %s  \xE2\x86\x92  %s 原生直通 (%d-bit)",
                                        "Live (%s): %s %s  \xE2\x86\x92  %s Native (%d-bit)"),
                     dev_tag, ainfo.src_codec[0] ? ainfo.src_codec : "PCM", sr_in, sr_out,
                     ainfo.hw_bit_depth);
        }
    } else if (!ust.connected && ust.bt_connected) {
        char sr_bt[24];
        fmt_rate_khz(ust.bt_sample_rate > 0 ? ust.bt_sample_rate : 48000, sr_bt, sizeof(sr_bt));
        snprintf(l1, sizeof(l1), TR("实时链路: 蓝牙 %s 就绪 (%.24s · %d-bit %s · 支持 PCM 超采样)",
                                    "Live Chain: BT %s Ready (%.24s · %d-bit %s · PCM OS)"),
                 ust.bt_codec[0] ? ust.bt_codec : "A2DP",
                 ust.bt_dev_name[0] ? ust.bt_dev_name : "Bluetooth",
                 ust.bt_bit_depth > 0 ? ust.bt_bit_depth : 16, sr_bt);
    } else if (!ust.connected) {
        snprintf(l1, sizeof(l1), TR("实时链路: 内置声卡独占就绪 (%s · 24-bit 44.1~192k · 无 DSD)",
                                    "Live Chain: Built-in Direct Ready (%s · 24-bit 44.1-192k · PCM only)"),
                 ust.hp_plugged ? "3.5mm" : TR("扬声器", "Speaker"));
    } else {
        snprintf(l1, sizeof(l1), TR("实时链路: USB DAC 就绪 (card %d · %s)",
                                    "Live Chain: USB DAC Ready (card %d · %s)"),
                 ust.card_index, ust.card_name[0] ? ust.card_name : "USB Audio");
    }

    if (ust.connected && ust.max_native_dsd_osr > 0) {
        snprintf(l2, sizeof(l2), TR("性能: 亮屏 %s · 息屏 %s · DAC 原生 DSD%d",
                                    "Power: CPU %s · Eco %s · DAC Native DSD%d"),
                 platform_cpu_mode_label(platform_cpu_get_mode()),
                 platform_eco_mode_label(platform_eco_get_mode()),
                 ust.max_native_dsd_osr);
    } else if (ust.connected) {
        snprintf(l2, sizeof(l2), TR("当前性能: 亮屏 %s · 息屏 %s · DAC DSD: DoP",
                                    "Current Power: CPU %s · Eco %s · DAC DSD: DoP"),
                 platform_cpu_mode_label(platform_cpu_get_mode()),
                 platform_eco_mode_label(platform_eco_get_mode()));
    } else if (ust.bt_connected) {
        snprintf(l2, sizeof(l2), TR("性能: 亮屏 %s · 息屏 %s · 蓝牙 %s %d-bit/%d Hz",
                                    "Power: CPU %s · Eco %s · BT %s %d-bit/%d Hz"),
                 platform_cpu_mode_label(platform_cpu_get_mode()),
                 platform_eco_mode_label(platform_eco_get_mode()),
                 ust.bt_codec[0] ? ust.bt_codec : "A2DP",
                 ust.bt_bit_depth > 0 ? ust.bt_bit_depth : 16,
                 ust.bt_sample_rate > 0 ? ust.bt_sample_rate : 48000);
    } else {
        snprintf(l2, sizeof(l2), TR("性能: 亮屏 %s · 息屏 %s · 内置支持 44.1/48/96/192k (无 DSD)",
                                    "Power: CPU %s · Eco %s · Built-in 44.1/48/96/192k (No DSD)"),
                 platform_cpu_mode_label(platform_cpu_get_mode()),
                 platform_eco_mode_label(platform_eco_get_mode()));
    }

    if (om->is_dsd && !ust.connected && ust.bt_connected) {
        snprintf(l3, sizeof(l3), "%s", TR("⚠ 蓝牙无 DSD，已安全回退 PCM 超采样 (DSD 偏好保留供 USB DAC)",
                                          "⚠ BT has no DSD -> PCM oversample (DSD kept for USB DAC)"));
    } else if (!ust.connected && ust.bt_connected && g_os_out_mode == OS_OUT_PCM && !deficit) {
        snprintf(l3, sizeof(l3), TR("提示: 蓝牙 %s 目标 %d Hz/%d-bit，已启用前置滤波超采样输出",
                                    "Note: BT %s target %d Hz/%d-bit; pre-filter oversampling active"),
                 ust.bt_codec[0] ? ust.bt_codec : "A2DP",
                 ust.bt_sample_rate > 0 ? ust.bt_sample_rate : 48000,
                 ust.bt_bit_depth > 0 ? ust.bt_bit_depth : 16);
    } else if (om->is_dsd && !ust.connected) {
        snprintf(l3, sizeof(l3), "%s", TR("⚠ 内置无 DSD，已安全回退 PCM 192k (DSD 偏好保留供 USB DAC)",
                                          "⚠ Built-in has no DSD -> PCM 192k (DSD kept for USB DAC)"));
    } else if (!ust.connected && g_os_out_mode == OS_OUT_PCM && !deficit) {
        snprintf(l3, sizeof(l3), "%s", TR("提示: 内置 44.1k 超采样经高精度 48k 族升频 192k；关闭即 44.1k 0ppm 直通",
                                          "Note: Built-in 44.1k OS resamples via 48k->192k; Off = 44.1k native"));
    } else if (om->is_dsd && ust.sw_vol_fallback && ust.max_native_dsd_osr < om->dsd_osr) {
        snprintf(l3, sizeof(l3), "%s", TR("⚠ 当前 DAC 为软件音量模式，已自动回退 PCM 以保护 DoP 信号",
                                          "⚠ SW volume DAC detected; DoP auto-falls back to PCM"));
    } else if (om->is_dsd && !ainfo.os_is_native_dsd && ainfo.using_usb && ainfo.hw_bit_depth > 0 && ainfo.hw_bit_depth < 24) {
        snprintf(l3, sizeof(l3), "%s", TR("⚠ DAC 实际硬件位深不足 24-bit，已安全拦截 DoP 输出",
                                          "⚠ DAC hardware <24-bit; DoP safely blocked"));
    } else if (deficit) {
        snprintf(l3, sizeof(l3), TR("⚠ 当前组合建议 >= %d MHz / 息屏 <= %s，按下方提升防爆音",
                                    "⚠ Combo recommends >= %d MHz / Eco <= %s to avoid dropouts"),
                 min_mhz, platform_eco_mode_label((EcoMode)max_eco));
    } else if (min_mhz > 0) {
        snprintf(l3, sizeof(l3), TR("档位状态: 满足当前组合算力要求 (>= %d MHz · 息屏 <= %s)",
                                    "Compute Margin: OK (>= %d MHz · Eco <= %s)"),
                 min_mhz, platform_eco_mode_label((EcoMode)max_eco));
    } else if (g_os_out_mode != OS_OUT_OFF) {
        snprintf(l3, sizeof(l3), "%s", TR("档位状态: 轻载高精组合，408M·2C 极省全兼容零爆音",
                                          "Compute Margin: Low-load combo — 408M·2C Eco OK"));
    } else {
        snprintf(l3, sizeof(l3), "%s", TR("档位状态: 100% 绕过 DSP 原生直通，零额外算力开销",
                                          "Compute Margin: 100% DSP Bypass — zero CPU overhead"));
    }

    draw_text(F_M, l1, S(48), S(127), W - S(96), 0, (ainfo.os_is_dop || ainfo.os_is_native_dsd) ? COL_PURP : (ainfo.out_route != ENGINE_ROUTE_DMIX ? ACCENT : GRAY));
    draw_text(F_S, l2, S(48), S(161), W - S(96), 0, WHITE);
    draw_text(F_S, l3, S(48), S(186), W - S(96), 0, (deficit || (om->is_dsd && (!ust.connected || ust.sw_vol_fallback))) ? COL_WARN : GRAY);

    /* 5 HQPlayer-Style Decoupled Rows (y = 224..490, h = 48, step = 54) */
    const char *names[5] = {
        TR("输出引擎 (PCM / DSD · A选)", "Output Engine (PCM / DSD)"),
        TR("前置滤波器 (风格 · A列表)", "Pre-Filter (Style · A List)"),
        om->is_dsd ? TR("DSD 传输模式 (原生 / DoP)", "DSD Transport (Native / DoP)")
                   : TR("PCM 目标超采样倍率", "PCM Target Multiplier"),
        TR("ISP 样本间防削波裕量", "ISP Clipping Headroom"),
        TR("当前组合算力要求与调频", "Combo CPU & Eco Status")
    };

    char vals[5][128];
    if (om->is_dsd && !ust.connected) {
        snprintf(vals[0], sizeof(vals[0]), "%s [%s]  \xE2\x80\xBA",
                 g_ui_lang == LANG_ZH ? om->name_zh : om->name_en,
                 TR("内置→PCM", "Built-in->PCM"));
    } else {
        snprintf(vals[0], sizeof(vals[0]), "%s  \xE2\x80\xBA",
                 g_ui_lang == LANG_ZH ? om->name_zh : om->name_en);
    }

    if (g_os_out_mode == OS_OUT_OFF) {
        snprintf(vals[1], sizeof(vals[1]), "%s  \xE2\x80\xBA",
                 TR("已绕过 (开启引擎后生效)", "Bypassed (Enable Engine)"));
    } else {
        const char *gbadge = (fm->group == OS_FGRP_CHAR) ? TR("风格", "Style")
                           : (fm->group == OS_FGRP_DSD_BYPASS) ? TR("直连", "Direct")
                           : TR("透明", "Ref");
        snprintf(vals[1], sizeof(vals[1]), "[%s] %s  \xE2\x80\xBA",
                 gbadge, g_ui_lang == LANG_ZH ? fm->name_zh : fm->name_en);
    }

    if (om->is_dsd) {
        int is_usbraw = ((ust.dac_fmt_mask & USBLINK_FMT_DSD_USBRAW) != 0u);
        int dac_has_nat = (ust.connected && ust.max_native_dsd_osr >= om->dsd_osr);
        if (!ust.connected) {
            snprintf(vals[2], sizeof(vals[2]), "%s", TR("内置无 DSD · 自动回退 PCM 192k", "Built-in: No DSD -> PCM 192k"));
        } else if (om->requires_native) {
            snprintf(vals[2], sizeof(vals[2]),
                     is_usbraw ? TR("原生 Native DSD%d (USB 直通 · 必选)", "Native DSD%d (USB Raw · Req)")
                               : TR("原生 Native DSD%d (hw 直驱 · 必选)", "Native DSD%d (hw · Req)"),
                     om->dsd_osr);
        } else if (dac_has_nat) {
            if (g_os_dsd_mode == OS_DSD_MODE_DOP) {
                snprintf(vals[2], sizeof(vals[2]), TR("DoP v1.1 (DSD%d · ALSA)  \xE2\x80\xBA", "DoP v1.1 (DSD%d · ALSA)  \xE2\x80\xBA"),
                         om->dsd_osr);
            } else {
                snprintf(vals[2], sizeof(vals[2]),
                         is_usbraw ? TR("原生 Native DSD%d (USB 直通)  \xE2\x80\xBA", "Native DSD%d (USB Raw)  \xE2\x80\xBA")
                                   : TR("原生 Native DSD%d (hw 直驱)  \xE2\x80\xBA", "Native DSD%d (hw Direct)  \xE2\x80\xBA"),
                         om->dsd_osr);
            }
        } else {
            snprintf(vals[2], sizeof(vals[2]), "%s", TR("DoP v1.1 (当前 DAC 无原生 DSD)", "DoP v1.1 (No Native DSD)"));
        }
        if (fm->dsd_extra_gain < 0.99) {
            snprintf(vals[3], sizeof(vals[3]), "%s", TR("SACD -6dB + 防镜像过载保护", "SACD -6dB + Anti-Overload"));
        } else {
            snprintf(vals[3], sizeof(vals[3]), "%s", TR("固定 SACD -6.0 dB (SDM 安全)", "Fixed SACD -6.0 dB"));
        }
    } else if (g_os_out_mode == OS_OUT_OFF) {
        snprintf(vals[2], sizeof(vals[2]), "%s", TR("原生 1x (未开启)", "Native 1x (Off)"));
        snprintf(vals[3], sizeof(vals[3]), "%s  \xE2\x80\xBA",
                 os_headroom_label((OsHeadroomMode)g_os_headroom, g_ui_lang == LANG_ZH));
    } else {
        snprintf(vals[2], sizeof(vals[2]), "%s  \xE2\x80\xBA", os_mult_label(g_os_mult, g_ui_lang == LANG_ZH));
        snprintf(vals[3], sizeof(vals[3]), "%s  \xE2\x80\xBA",
                 os_headroom_label((OsHeadroomMode)g_os_headroom, g_ui_lang == LANG_ZH));
    }

    snprintf(vals[4], sizeof(vals[4]), "%s",
             deficit ? TR("按 A 一键提升至推荐档位 \xE2\x80\xBA", "Press A to Boost CPU/Eco \xE2\x80\xBA")
                     : TR("按 A 前往「电源与性能」细调 \xE2\x80\xBA", "Press A for Power & CPU \xE2\x80\xBA"));

    int fh = fonts[F_M] ? TTF_FontHeight(fonts[F_M]) : S(26);
    for (int i = 0; i < 5; i++) {
        int ry = S(224) + i * S(54);
        int sel = (i == g_hw_sel[HW_TAB_OS]);
        draw_card_box(S(28), ry, W - S(56), S(48), S(10), sel,
                      sel ? sr_ : cr, sel ? sg_ : cg, sel ? sb_ : cb, ar, ag, ab);
        draw_text(F_M, names[i], S(50), ry + (S(48) - fh) / 2, S(380), 0, sel ? WHITE : GRAY);

        SDL_Color vc = sel ? WHITE : DIM;
        if (!sel) {
            if (i == 0 && g_os_out_mode != OS_OUT_OFF) vc = out_accent_color(g_os_out_mode);
            else if (i == 1 && g_os_out_mode != OS_OUT_OFF) vc = filter_group_color(fm->group);
            else if (i == 2 && g_os_out_mode != OS_OUT_OFF) vc = ACCENT;
            else if (i == 3 && (g_os_headroom != 0 || om->is_dsd)) vc = ACCENT;
            else if (i == 4 && deficit) vc = COL_WARN;
        }
        draw_text(F_M, vals[i], W - S(50), ry + (S(48) - fh) / 2, S(530), 2, vc);
    }

    /* Bottom Objective Spec & Listening Impression Card (y = 498..690, h = 192) */
    int show_engine_card = (g_hw_sel[HW_TAB_OS] == 0 || g_os_out_mode == OS_OUT_OFF);
    SDL_Color ccol = show_engine_card ? out_accent_color(g_os_out_mode) : filter_group_color(fm->group);
    fill_round(S(28), S(498), W - S(56), S(192), S(12), cr, cg, cb, 238);
    draw_round_outline(S(28), S(498), W - S(56), S(192), S(12), 1, ccol.r, ccol.g, ccol.b, 195);

    char hdr[180];
    const char *spec_s;
    const char *desc_s;
    if (show_engine_card) {
        snprintf(hdr, sizeof(hdr), TR("输出引擎 · %s", "Output Engine · %s"),
                 g_ui_lang == LANG_ZH ? om->name_zh : om->name_en);
        spec_s = g_ui_lang == LANG_ZH ? om->spec_zh : om->spec_en;
        desc_s = g_ui_lang == LANG_ZH ? om->desc_zh : om->desc_en;
    } else {
        const char *glabel = (fm->group == OS_FGRP_CHAR) ? TR("鲜明风格", "Character")
                           : (fm->group == OS_FGRP_DSD_BYPASS) ? TR("DSD 直连", "DSD Direct")
                           : TR("高精透明", "Reference");
        snprintf(hdr, sizeof(hdr), TR("前置滤波 [%s] · %s", "Pre-Filter [%s] · %s"),
                 glabel, g_ui_lang == LANG_ZH ? fm->name_zh : fm->name_en);
        spec_s = g_ui_lang == LANG_ZH ? fm->spec_zh : fm->spec_en;
        desc_s = g_ui_lang == LANG_ZH ? fm->desc_zh : fm->desc_en;
    }
    draw_text(F_M, hdr, S(48), S(512), W - S(96), 0, ccol);
    draw_text(F_S, spec_s, S(48), S(552), W - S(96), 0, WHITE);
    draw_text_wrap(F_S, desc_s, S(48), S(588), W - S(96), S(94), GRAY);
}

static void draw_tab_usb(int cr, int cg, int cb, int sr_, int sg_, int sb_, int ar, int ag, int ab) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);

    fill_round(S(28), S(122), W - S(56), S(130), S(12), cr, cg, cb, 255);
    char u1[180], u2[180], u3[180];
    if (ust.daemon_alive && ust.connected) {
        snprintf(u1, sizeof(u1), TR("已连接 USB DAC: %s (card %d)", "Connected USB DAC: %s (card %d)"),
                 ust.card_name[0] ? ust.card_name : "USB Audio", ust.card_index);
        snprintf(u2, sizeof(u2), TR("音频输出: %d-bit%s · %d Hz · 音量 %.1f dB (%s)",
                                    "Output: %d-bit%s · %d Hz · Vol %.1f dB (%s)"),
                 ainfo.hw_bit_depth, ainfo.direct_hw ? " hw" : "", ainfo.sample_rate,
                 ust.db_cur, ust.sw_vol_fallback ? TR("软件音量", "SW Vol") : TR("硬件混音器", "HW Mixer"));
        snprintf(u3, sizeof(u3), TR("全局 USB EQ: %s · 联动开关: %s",
                                    "Global USB EQ: %s · Link: %s"),
                 ust.eq_enabled ? ust.active_preset_name : TR("已旁路 (Bit-Exact)", "Bypass"),
                 g_usb_cfg.enabled ? TR("开启", "On") : TR("关闭", "Off"));
    } else if (ust.bt_connected) {
        char sr_s[24];
        fmt_rate_khz(ainfo.sample_rate > 0 ? ainfo.sample_rate : (ust.bt_sample_rate > 0 ? ust.bt_sample_rate : 48000), sr_s, sizeof(sr_s));
        snprintf(u1, sizeof(u1), TR("已连接蓝牙音频: %s (%s)", "Connected BT Audio: %s (%s)"),
                 ust.bt_dev_name[0] ? ust.bt_dev_name : "Bluetooth",
                 ust.bt_codec[0] ? ust.bt_codec : "A2DP");
        snprintf(u2, sizeof(u2), TR("蓝牙通路: BlueALSA · %d-bit · %s · 同步支持 PCM 超采样",
                                    "BT Path: BlueALSA · %d-bit · %s · PCM Oversampling Ready"),
                 ainfo.hw_bit_depth > 0 ? ainfo.hw_bit_depth : (ust.bt_bit_depth > 0 ? ust.bt_bit_depth : 16), sr_s);
        snprintf(u3, sizeof(u3), "%s", TR("播放器内置 10 段 EQ 生效 · 插入 USB DAC 自动优先切换 USB",
                                          "Player 10-band EQ active · USB DAC takes priority when plugged"));
    } else if (ust.daemon_alive) {
        char sr_s[24];
        fmt_rate_khz(ainfo.sample_rate > 0 ? ainfo.sample_rate : 44100, sr_s, sizeof(sr_s));
        snprintf(u1, sizeof(u1), TR("UsbAudio 守护运行中 · 内置声卡独占就绪 (%s)",
                                    "UsbAudio running · Built-in Direct (%s)"),
                 ust.hp_plugged ? "3.5mm" : TR("扬声器", "Speaker"));
        if (ainfo.out_route == ENGINE_ROUTE_BUILTIN_DIRECT) {
            snprintf(u2, sizeof(u2), TR("当前输出: 内置独占 %d-bit · %s · 独立内置 EQ",
                                        "Active: Built-in Direct %d-bit · %s · Independent EQ"),
                     ainfo.hw_bit_depth > 0 ? ainfo.hw_bit_depth : 24, sr_s);
        } else {
            snprintf(u2, sizeof(u2), TR("当前输出: 系统混音 16-bit · %s (等待 Type-C DAC)",
                                        "Active: System Mix 16-bit · %s (Waiting USB DAC)"), sr_s);
        }
        snprintf(u3, sizeof(u3), TR("全局内置 EQ: %s · 插入 USB DAC 自动切换 USB 独立 EQ",
                                    "Built-in EQ: %s · Auto-switches to USB EQ on DAC plug"),
                 ust.builtin_eq_enabled
                     ? (ust.builtin_active_preset_name[0] ? ust.builtin_active_preset_name : TR("已开启", "On"))
                     : TR("已旁路 (Bit-Exact)", "Bypass"));
    } else {
        snprintf(u1, sizeof(u1), "%s", TR("UsbAudio 后台守护未运行", "UsbAudio daemon is not running"));
        snprintf(u2, sizeof(u2), "%s",
                 usbaudio_link_app_installed()
                     ? TR("按下方入口一键拉起 UsbAudio 守护服务", "Select below to launch UsbAudio daemon")
                     : TR("未检测到 UsbAudioBrick 安装目录", "UsbAudioBrick not installed"));
        u3[0] = '\0';
    }
    draw_text(F_M, u1, S(48), S(136), W - S(96), 0, ((ust.daemon_alive && ust.connected) || ust.bt_connected) ? ACCENT : WHITE);
    draw_text(F_S, u2, S(48), S(176), W - S(96), 0, GRAY);
    if (u3[0]) draw_text(F_S, u3, S(48), S(208), W - S(96), 0, COL_BLUE);

    const char *items[4] = {
        TR("蓝牙动态响度补偿 (无削波)", "BT Dynamic Loudness (No-Clip)"),
        TR("打开完整 USB 音频联动设置  \xE2\x80\xBA", "Open Full USB Audio Settings  \xE2\x80\xBA"),
        TR("查看 USB DAC 硬件格式与实时 hw_params  \xE2\x80\xBA", "View USB DAC Formats & Live hw_params  \xE2\x80\xBA"),
        TR("切换至「SoC 超采样」标签  \xE2\x80\xBA", "Jump to SoC Oversampling Tab  \xE2\x80\xBA")
    };
    int fh = fonts[F_M] ? TTF_FontHeight(fonts[F_M]) : S(30);
    for (int i = 0; i < 4; i++) {
        int ry = S(274) + i * S(70);
        int sel = (i == g_hw_sel[HW_TAB_USB]);
        draw_card_box(S(28), ry, W - S(56), S(60), S(10), sel,
                      sel ? sr_ : cr, sel ? sg_ : cg, sel ? sb_ : cb, ar, ag, ab);
        if (i == 0) {
            char gv[96];
            snprintf(gv, sizeof(gv), "%s  \xE2\x80\xBA", bt_gain_mode_label(g_bt_gain_mode));
            draw_text(F_M, items[i], S(52), ry + (S(60) - fh) / 2, S(430), 0, sel ? WHITE : GRAY);
            draw_text(F_M, gv, W - S(52), ry + (S(60) - fh) / 2, S(440), 2,
                      sel ? WHITE : (g_bt_gain_mode > 0 ? ACCENT : DIM));
        } else {
            draw_text(F_M, items[i], S(52), ry + (S(60) - fh) / 2, W - S(104), 0, sel ? WHITE : GRAY);
        }
    }
}

/* ---- Unified Scrollable Picker Modal (Output Engine OR Pre-Filter) ---- */

static void draw_os_picker_modal(int ar, int ag, int ab) {
    fill(0, 0, W, H, 0, 0, 0, 195);
    int mw = S(920), mh = S(676), mx = (W - mw) / 2, my = (H - mh) / 2;
    int mr, mg, mb, cr, cg, cb, sr_, sg_, sb_;
    theme_rgb(1, 18, 22, 30, &mr, &mg, &mb);
    cr = mr + 14 > 255 ? 255 : mr + 14;
    cg = mg + 15 > 255 ? 255 : mg + 15;
    cb = mb + 20 > 255 ? 255 : mb + 20;
    sr_ = cr + 24 > 255 ? 255 : cr + 24;
    sg_ = cg + 26 > 255 ? 255 : cg + 26;
    sb_ = cb + 34 > 255 ? 255 : cb + 34;

    fill_round(mx, my, mw, mh, S(16), mr, mg, mb, 252);
    draw_round_outline(mx, my, mw, mh, S(16), S(2), ar, ag, ab, 235);

    /* Modal Header */
    if (g_os_picker_kind == 0) {
        draw_text(F_L, TR("选择输出引擎 (Stage 2)", "Select Output Engine (Stage 2)"),
                  mx + S(28), my + S(16), mw - S(260), 0, WHITE);
        draw_text(F_S, TR("PCM / 1-bit DSD · L1/R1 切分组", "PCM / 1-bit DSD · L1/R1 Jump"),
                  mx + mw - S(28), my + S(24), S(340), 2, GRAY);
    } else {
        draw_text(F_L, TR("选择前置滤波器 (Stage 1)", "Select Pre-Filter (Stage 1)"),
                  mx + S(28), my + S(16), mw - S(260), 0, WHITE);
        draw_text(F_S, TR("风格 / 透明分类 · L1/R1 切分组", "Styles / Reference · L1/R1 Jump"),
                  mx + mw - S(28), my + S(24), S(340), 2, GRAY);
    }

    /* Scrollable Categorized List (8 rows * 46px) */
    int list_x = mx + S(24);
    int list_y = my + S(66);
    int list_w = mw - S(58);
    int row_h  = S(46);
    int vis    = PICKER_VISIBLE_ROWS;
    int fh_m   = fonts[F_M] ? TTF_FontHeight(fonts[F_M]) : S(26);
    int fh_s   = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(20);
    OsOutMode eff_out = (g_os_out_mode == OS_OUT_OFF) ? OS_OUT_PCM : g_os_out_mode;
    UsbLinkState p_ust;
    usbaudio_link_get_state(&p_ust);

    for (int vi = 0; vi < vis; vi++) {
        int ri = g_os_picker_scroll + vi;
        if (ri >= g_os_picker_nrows) break;
        int ry = list_y + vi * row_h;
        const PickerRow *row = &g_os_picker_rows[ri];

        if (row->is_header) {
            SDL_Color tc;
            const char *gtitle;
            if (g_os_picker_kind == 0) {
                tc = (row->group == 1) ? COL_PURP : ACCENT;
                gtitle = (row->group == 1)
                    ? (p_ust.connected
                        ? TR("1-bit DSD 调制引擎 · 绕过 DAC 内部 PCM 滤波", "1-bit DSD Modulators · Bypasses DAC PCM Filter")
                        : TR("1-bit DSD 调制引擎 · 仅 USB DAC (内置自动回退 PCM)", "1-bit DSD Modulators · USB DAC Only (Built-in -> PCM)"))
                    : TR("直通与 PCM 高倍超采样 · 全小尾巴与内置声卡通用", "Bit-Exact Bypass & PCM Oversampling (USB & Built-in)");
            } else {
                tc = filter_group_color((OsFilterGroup)row->group);
                gtitle = os_filter_group_label((OsFilterGroup)row->group, g_ui_lang == LANG_ZH);
            }
            fill_round(list_x, ry + S(7), list_w, row_h - S(11), S(6),
                       tc.r / 7 + 14, tc.g / 7 + 16, tc.b / 7 + 20, 230);
            fill_round(list_x, ry + S(10), S(4), row_h - S(17), S(2), tc.r, tc.g, tc.b, 255);
            draw_text(F_S, gtitle, list_x + S(16), ry + S(7) + (row_h - S(11) - fh_s) / 2,
                      list_w - S(32), 0, tc);
        } else {
            int sel = (ri == g_os_picker_sel);
            char title[128], req[64];
            SDL_Color tc;
            int is_cur = 0, def = 0;

            if (g_os_picker_kind == 0) {
                OsOutMode m = (OsOutMode)row->value;
                const OsOutMeta *om = os_out_meta(m);
                OsFilter f_chk = os_normalize_filter_for_out(g_os_filter, m);
                int min_mhz = 0;
                os_combo_power_req(m, f_chk, &min_mhz, NULL, NULL);
                is_cur = (m == g_os_out_mode);
                def = os_check_tier_deficit(m, f_chk, NULL, NULL, NULL, NULL);
                tc = out_accent_color(m);
                snprintf(title, sizeof(title), "%s%s",
                         is_cur ? "\xE2\x9C\x93 " : "   ",
                         g_ui_lang == LANG_ZH ? om->name_zh : om->name_en);
                if (m == OS_OUT_OFF) snprintf(req, sizeof(req), "%s", TR("0 LSB 直通", "0 LSB Bypass"));
                else if (om->is_dsd && !p_ust.connected) { snprintf(req, sizeof(req), "%s", TR("仅USB·内置回退PCM", "USB only->PCM")); def = 1; }
                else if (min_mhz == 0) snprintf(req, sizeof(req), "%s", TR("408M 极省兼容", "408M Eco OK"));
                else snprintf(req, sizeof(req), "%s>=%dM", def ? "\xE2\x9A\xA0 " : "", min_mhz);
            } else {
                OsFilter f = (OsFilter)row->value;
                const OsFilterMeta *fm = os_filter_meta(f);
                int min_mhz = 0;
                os_combo_power_req(eff_out, f, &min_mhz, NULL, NULL);
                is_cur = (f == os_normalize_filter_for_out(g_os_filter, eff_out));
                def = os_check_tier_deficit(eff_out, f, NULL, NULL, NULL, NULL);
                tc = filter_group_color(fm->group);
                snprintf(title, sizeof(title), "%s%s",
                         is_cur ? "\xE2\x9C\x93 " : "   ",
                         g_ui_lang == LANG_ZH ? fm->name_zh : fm->name_en);
                if (fm->cpu_pct <= 4) snprintf(req, sizeof(req), "~%d%% CPU", fm->cpu_pct);
                else if (min_mhz == 0) snprintf(req, sizeof(req), "%d%% CPU", fm->cpu_pct);
                else snprintf(req, sizeof(req), "%s%d%% · >=%dM", def ? "\xE2\x9A\xA0 " : "", fm->cpu_pct, min_mhz);
            }

            draw_card_box(list_x, ry + S(2), list_w, row_h - S(4), S(8), sel,
                          sel ? sr_ : cr, sel ? sg_ : cg, sel ? sb_ : cb,
                          sel ? tc.r : ar, sel ? tc.g : ag, sel ? tc.b : ab);
            draw_text(F_M, title, list_x + S(16), ry + (row_h - fh_m) / 2, S(540), 0,
                      sel ? WHITE : (is_cur ? tc : GRAY));
            draw_text(F_S, req, list_x + list_w - S(16), ry + (row_h - fh_s) / 2, S(240), 2,
                      def ? COL_WARN : (sel ? WHITE : DIM));
        }
    }

    /* Scrollbar */
    if (g_os_picker_nrows > vis) {
        int sb_x = mx + mw - S(22);
        int sb_y = list_y + S(4);
        int sb_h = vis * row_h - S(8);
        fill_round(sb_x, sb_y, S(6), sb_h, S(3), 50, 56, 70, 180);
        int thumb_h = sb_h * vis / g_os_picker_nrows;
        if (thumb_h < S(28)) thumb_h = S(28);
        int max_sc = g_os_picker_nrows - vis;
        int thumb_y = sb_y + (sb_h - thumb_h) * g_os_picker_scroll / (max_sc > 0 ? max_sc : 1);
        fill_round(sb_x, thumb_y, S(6), thumb_h, S(3), ar, ag, ab, 235);
    }

    /* Bottom Highlighted Objective Spec & Listening Impression Preview Card */
    int py = list_y + vis * row_h + S(10);
    int ph = my + mh - py - S(38);
    SDL_Color hcol;
    const char *spec_s;
    const char *desc_s;
    if (g_os_picker_kind == 0) {
        OsOutMode m = (OsOutMode)g_os_picker_rows[g_os_picker_sel].value;
        const OsOutMeta *om = os_out_meta(m);
        hcol = out_accent_color(m);
        spec_s = g_ui_lang == LANG_ZH ? om->spec_zh : om->spec_en;
        desc_s = g_ui_lang == LANG_ZH ? om->desc_zh : om->desc_en;
    } else {
        OsFilter f = (OsFilter)g_os_picker_rows[g_os_picker_sel].value;
        const OsFilterMeta *fm = os_filter_meta(f);
        hcol = filter_group_color(fm->group);
        spec_s = g_ui_lang == LANG_ZH ? fm->spec_zh : fm->spec_en;
        desc_s = g_ui_lang == LANG_ZH ? fm->desc_zh : fm->desc_en;
    }

    fill_round(mx + S(24), py, mw - S(48), ph, S(10), cr, cg, cb, 245);
    draw_round_outline(mx + S(24), py, mw - S(48), ph, S(10), 1, hcol.r, hcol.g, hcol.b, 200);
    draw_text(F_S, spec_s, mx + S(40), py + S(14), mw - S(80), 0, hcol);
    draw_text_wrap(F_S, desc_s, mx + S(40), py + S(48), mw - S(80), ph - S(56), WHITE);

    draw_text_vcenter(F_S, TR("上下 选择   L1/R1 切分组   A 确认启用   B 取消",
                              "Up/Down Select   L1/R1 Jump Group   A Apply   B Cancel"),
                      W / 2, my + mh - S(34), S(28), mw - S(48), 1, GRAY);
}

static void draw_os_warn_modal(int ar, int ag, int ab) {
    fill(0, 0, W, H, 0, 0, 0, 190);
    int mw = S(780), mh = S(424), mx = (W - mw) / 2, my = (H - mh) / 2;
    int mr, mg, mb, cr, cg, cb;
    theme_rgb(1, 20, 22, 30, &mr, &mg, &mb);
    cr = mr + 16 > 255 ? 255 : mr + 16;
    cg = mg + 16 > 255 ? 255 : mg + 16;
    cb = mb + 22 > 255 ? 255 : mb + 22;

    fill_round(mx, my, mw, mh, S(16), mr, mg, mb, 252);
    draw_round_outline(mx, my, mw, mh, S(16), S(2), COL_WARN.r, COL_WARN.g, COL_WARN.b, 255);

    char cb_warn[48];
    os_combo_badge(g_os_warn_out, g_os_warn_flt, cb_warn, sizeof(cb_warn));
    draw_text_vcenter(F_L, TR("算力档位超出提示", "CPU Tier Warning"), W / 2, my + S(14), S(48), mw - S(48), 1, COL_WARN);

    char body[380];
    snprintf(body, sizeof(body),
             TR("组合「%s」需要更高 CPU 频率或更多核心（将增加耗电与发热）。\n"
                "当前档位: 亮屏 %s · 息屏 %s\n"
                "推荐档位: 亮屏 %s · 息屏 %s",
                "Combo \"%s\" needs higher CPU clock/cores (higher power & heat).\n"
                "Current: CPU %s · Eco %s\n"
                "Recommended: CPU %s · Eco %s"),
             cb_warn[0] ? cb_warn : "Oversample",
             platform_cpu_mode_label(platform_cpu_get_mode()),
             platform_eco_mode_label(platform_eco_get_mode()),
             platform_cpu_mode_label(g_os_warn_want_cpu),
             platform_eco_mode_label(g_os_warn_want_eco));
    draw_text_wrap(F_S, body, mx + S(36), my + S(70), mw - S(72), S(124), WHITE);

    const char *btns[3] = {
        TR("提升性能档位并启用组合", "Boost CPU/Eco Tier & Enable"),
        TR("不修改频率档位直接开启", "Enable Anyway (Keep Current Tier)"),
        TR("取消 (保持当前设置)", "Cancel (Keep Current)")
    };
    for (int i = 0; i < 3; i++) {
        int iy = my + S(208) + i * S(62);
        int sel = (i == g_os_warn_sel);
        int br = sel ? (i == 0 ? 34 : (i == 1 ? 66 : cr + 26)) : cr;
        int bg_ = sel ? (i == 0 ? 78 : (i == 1 ? 56 : cg + 26)) : cg;
        int bb = sel ? (i == 0 ? 58 : (i == 1 ? 26 : cb + 34)) : cb;
        int bdr = (i == 0) ? ar : (i == 1 ? COL_WARN.r : COL_ERR.r);
        int bdg = (i == 0) ? ag : (i == 1 ? COL_WARN.g : COL_ERR.g);
        int bdb = (i == 0) ? ab : (i == 1 ? COL_WARN.b : COL_ERR.b);
        draw_card_box(mx + S(36), iy, mw - S(72), S(52), S(10), sel, br, bg_, bb, bdr, bdg, bdb);
        SDL_Color tc = sel ? WHITE : (i == 0 ? ACCENT : (i == 1 ? COL_WARN : GRAY));
        draw_text_vcenter(F_M, btns[i], W / 2, iy, S(52), mw - S(108), 1, tc);
    }
}

void draw_hw_screen(void) {
    int bgr, bgg, bgb, cr, cg, cb, sr_, sg_, sb_;
    theme_rgb(0, 12, 14, 20, &bgr, &bgg, &bgb);
    theme_rgb(1, 24, 28, 38, &cr, &cg, &cb);
    sr_ = cr + 26 > 255 ? 255 : cr + 26;
    sg_ = cg + 28 > 255 ? 255 : cg + 28;
    sb_ = cb + 36 > 255 ? 255 : cb + 36;
    int ar = (int)gcol[0], ag = (int)gcol[1], ab = (int)gcol[2];
    if (ar + ag + ab < 80) { ar = ACCENT.r; ag = ACCENT.g; ab = ACCENT.b; }

    anim = 0;
    glow_target(pick_color(g_hw_tab == HW_TAB_OS ? 0x00DCFF : 0x64D296));
    glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);

    draw_hw_tabs(cr, cg, cb, ar, ag, ab);
    if (g_hw_tab == HW_TAB_POWER)      draw_tab_power(cr, cg, cb, sr_, sg_, sb_, ar, ag, ab);
    else if (g_hw_tab == HW_TAB_OS)    draw_tab_oversample(cr, cg, cb, sr_, sg_, sb_, ar, ag, ab);
    else                               draw_tab_usb(cr, cg, cb, sr_, sg_, sb_, ar, ag, ab);

    if (g_hw_tab == HW_TAB_OS && (g_hw_sel[HW_TAB_OS] == 0 || g_hw_sel[HW_TAB_OS] == 1)) {
        draw_footer(TR("L1/R1 切标签   A 打开列表(含听感说明)   左右 速切   B 返回",
                       "L1/R1 Tabs   A Open List (Specs & Sound)   Left/Right Step   B Back"));
    } else {
        draw_footer(TR("L1/R1 切标签   上下 选择   左右/A 调节   B 返回",
                       "L1/R1 Tabs   Up/Down Select   Left/Right/A Adjust   B Back"));
    }
    draw_title_header(TR("硬件与超采样中心", "Hardware & Oversampling"), "");

    if (g_os_picker_open) {
        draw_os_picker_modal(ar, ag, ab);
    }
    if (g_os_warn_open) {
        draw_os_warn_modal(ar, ag, ab);
    }
    if (opt_popup_is_open()) {
        opt_popup_draw();
    }
}

static void trigger_combo_change(OsOutMode next_out, OsFilter next_flt) {
    next_flt = os_normalize_filter_for_out(next_flt, next_out);
    CpuMode want_cpu;
    EcoMode want_eco;
    int need_cpu = 0, need_eco = 0;
    if (os_check_tier_deficit(next_out, next_flt, &want_cpu, &want_eco, &need_cpu, &need_eco)) {
        g_os_warn_out = next_out;
        g_os_warn_flt = next_flt;
        g_os_warn_want_cpu = want_cpu;
        g_os_warn_want_eco = want_eco;
        g_os_warn_need_cpu = need_cpu;
        g_os_warn_need_eco = need_eco;
        g_os_warn_sel = 0;
        g_os_warn_open = 1;
        return;
    }
    apply_oversample_combo_now(next_out, next_flt);
}

static void apply_power_led(LedMode next) {
    char msg[120];
    platform_led_set_mode(next);
    engine_set_vu_enabled(next == LED_MODE_VU);
    settings_save();
    snprintf(msg, sizeof(msg), TR("氛围灯: %s", "LED: %s"), platform_led_mode_label(next));
    ui_toast(msg);
}

static void apply_power_eco(EcoMode next) {
    char msg[120];
    platform_eco_set_mode(next);
    settings_save();
    if (os_check_tier_deficit(g_os_out_mode, g_os_filter, NULL, NULL, NULL, NULL)) {
        ui_toast(TR("⚠ 当前息屏档位低于超采样推荐值，息屏可能爆音",
                    "⚠ Eco tier below oversampling recommendation"));
    } else {
        snprintf(msg, sizeof(msg), TR("息屏省电: %s", "Screen-Off Eco: %s"), platform_eco_mode_label(next));
        ui_toast(msg);
    }
}

static void apply_power_cpu(CpuMode next) {
    char msg[120];
    platform_cpu_set_mode(next);
    settings_save();
    if (os_check_tier_deficit(g_os_out_mode, g_os_filter, NULL, NULL, NULL, NULL)) {
        ui_toast(TR("⚠ 当前 CPU 档位低于超采样推荐值，可能掉帧",
                    "⚠ CPU tier below oversampling recommendation"));
    } else {
        snprintf(msg, sizeof(msg), TR("亮屏 CPU: %s", "CPU Mode: %s"), platform_cpu_mode_label(next));
        ui_toast(msg);
    }
}

static void apply_power_uv(CpuUvMode next) {
    char msg[120];
    platform_cpu_uv_set_mode(next);
    settings_save();
    snprintf(msg, sizeof(msg), TR("CPU 降压: %s", "CPU UV: %s"), platform_cpu_uv_mode_label(next));
    ui_toast(msg);
}

static void apply_os_mult(OsMult next) {
    char msg[120];
    g_os_mult = next;
    settings_save();
    if (g_os_out_mode == OS_OUT_PCM) apply_usb_audio_route(0);
    snprintf(msg, sizeof(msg), TR("PCM 超采样倍率: %s", "PCM Multiplier: %s"),
             os_mult_label(g_os_mult, g_ui_lang == LANG_ZH));
    ui_toast(msg);
}

static void step_power_item(int idx, int d, int is_a_press) {
    switch (idx) {
    case 0:
        set_dim_mode_with_eq(!platform_is_dim_mode());
        ui_toast(platform_is_dim_mode() ? TR("暗夜护眼模式已开启", "Dim mode enabled")
                                        : TR("暗夜护眼模式已关闭", "Dim mode disabled"));
        break;
    case 1:
        if (is_a_press) {
            const char *opts[LED_MODE_COUNT];
            for (int i = 0; i < LED_MODE_COUNT; i++) opts[i] = platform_led_mode_label((LedMode)i);
            opt_popup_open(HWPOP_LED, TR("氛围灯光效果", "RGB LED Mode"),
                           opts, LED_MODE_COUNT, (int)platform_led_get_mode());
        } else {
            LedMode next = (LedMode)(((int)platform_led_get_mode() + d + LED_MODE_COUNT) % LED_MODE_COUNT);
            apply_power_led(next);
        }
        break;
    case 2:
        g_keep_awake_cfg = !g_keep_awake_cfg;
        platform_keep_awake_set(g_keep_awake_cfg);
        settings_save();
        ui_toast(g_keep_awake_cfg ? TR("防休眠电源键接管已开启", "Keep-Awake enabled")
                                  : TR("防休眠电源键接管已关闭", "Keep-Awake disabled"));
        break;
    case 3:
        if (is_a_press) {
            const char *opts[ECO_MODE_COUNT];
            for (int i = 0; i < ECO_MODE_COUNT; i++) opts[i] = platform_eco_mode_label((EcoMode)i);
            opt_popup_open(HWPOP_ECO, TR("息屏省电策略", "Screen-Off Eco Mode"),
                           opts, ECO_MODE_COUNT, (int)platform_eco_get_mode());
        } else {
            EcoMode next = (EcoMode)(((int)platform_eco_get_mode() + d + ECO_MODE_COUNT) % ECO_MODE_COUNT);
            apply_power_eco(next);
        }
        break;
    case 4:
        if (is_a_press) {
            const char *opts[CPU_MODE_COUNT];
            for (int i = 0; i < CPU_MODE_COUNT; i++) opts[i] = platform_cpu_mode_label((CpuMode)i);
            opt_popup_open(HWPOP_CPU, TR("亮屏 CPU 性能档位", "Bright-Screen CPU Mode"),
                           opts, CPU_MODE_COUNT, (int)platform_cpu_get_mode());
        } else {
            CpuMode next = (CpuMode)(((int)platform_cpu_get_mode() + d + CPU_MODE_COUNT) % CPU_MODE_COUNT);
            apply_power_cpu(next);
        }
        break;
    case 5:
        if (!platform_cpu_uv_available()) {
            ui_toast(TR("未检测到 tcs4838 降压接口", "tcs4838 undervolt unavailable"));
            break;
        }
        if (is_a_press) {
            const char *opts[CPU_UV_COUNT];
            for (int i = 0; i < CPU_UV_COUNT; i++) opts[i] = platform_cpu_uv_mode_label((CpuUvMode)i);
            opt_popup_open(HWPOP_UV, TR("CPU 独立降压 (tcs4838)", "CPU Undervolt (tcs4838)"),
                           opts, CPU_UV_COUNT, (int)platform_cpu_uv_get_mode());
        } else {
            CpuUvMode next = (CpuUvMode)(((int)platform_cpu_uv_get_mode() + d + CPU_UV_COUNT) % CPU_UV_COUNT);
            apply_power_uv(next);
        }
        break;
    case 6:
        usb_toggle();
        break;
    }
}

static void apply_os_headroom(OsHeadroomMode next) {
    char msg[120];
    g_os_headroom = (int)next;
    settings_save();
    if (g_os_out_mode == OS_OUT_PCM) apply_usb_audio_route(0);
    snprintf(msg, sizeof(msg), TR("ISP 防削波: %s", "ISP Headroom: %s"),
             os_headroom_label(next, g_ui_lang == LANG_ZH));
    ui_toast(msg);
}

static void apply_os_dsd_mode(OsDsdMode next) {
    char msg[120];
    g_os_dsd_mode = next;
    settings_save();
    if (os_out_meta(g_os_out_mode)->is_dsd) apply_usb_audio_route(0);
    snprintf(msg, sizeof(msg), TR("DSD 传输模式: %s", "DSD Mode: %s"),
             os_dsd_mode_label(next, g_ui_lang == LANG_ZH));
    ui_toast(msg);
}

static void step_os_item(int idx, int d, int is_a_press) {
    const OsOutMeta *om = os_out_meta(g_os_out_mode);
    switch (idx) {
    case 0: /* Output Engine */
        if (is_a_press) {
            picker_open_output_engine();
        } else {
            UsbLinkState ust;
            usbaudio_link_get_state(&ust);
            int cur = (int)g_os_out_mode;
            for (int step = 0; step < OS_OUT_COUNT; step++) {
                cur = (cur + d + OS_OUT_COUNT) % OS_OUT_COUNT;
                if (os_out_available_for_dac((OsOutMode)cur, ust.dac_fmt_mask, ust.max_native_dsd_osr)) {
                    trigger_combo_change((OsOutMode)cur, g_os_filter);
                    break;
                }
            }
        }
        break;
    case 1: /* Pre-Filter */
        if (is_a_press) {
            picker_open_prefilter();
        } else {
            OsOutMode eff_out = (g_os_out_mode == OS_OUT_OFF) ? OS_OUT_PCM : g_os_out_mode;
            int cur = (int)os_normalize_filter_for_out(g_os_filter, eff_out);
            for (int step = 0; step < OS_FLT_COUNT; step++) {
                cur = (cur + d + OS_FLT_COUNT) % OS_FLT_COUNT;
                if (os_filter_available_for_out((OsFilter)cur, eff_out)) {
                    trigger_combo_change(eff_out, (OsFilter)cur);
                    break;
                }
            }
        }
        break;
    case 2: /* PCM Multiplier or DSD Transport Mode */
        if (om->is_dsd) {
            if (om->requires_native) {
                ui_toast(TR("DSD256 仅支持原生 Native 直通 (DoP 需 705.6kHz)", "DSD256 requires Native DSD (DoP needs 705.6k)"));
                break;
            }
            if (is_a_press) {
                const char *opts[OS_DSD_MODE_COUNT];
                for (int i = 0; i < OS_DSD_MODE_COUNT; i++) opts[i] = os_dsd_mode_label((OsDsdMode)i, g_ui_lang == LANG_ZH);
                opt_popup_open(HWPOP_DSD, TR("DSD 传输模式", "DSD Transport Mode"),
                               opts, OS_DSD_MODE_COUNT, (int)g_os_dsd_mode);
            } else {
                OsDsdMode next = (OsDsdMode)(((int)g_os_dsd_mode + d + OS_DSD_MODE_COUNT) % OS_DSD_MODE_COUNT);
                apply_os_dsd_mode(next);
            }
            break;
        }
        if (is_a_press) {
            const char *opts[OS_MULT_COUNT];
            for (int i = 0; i < OS_MULT_COUNT; i++) opts[i] = os_mult_label((OsMult)i, g_ui_lang == LANG_ZH);
            opt_popup_open(HWPOP_MULT, TR("PCM 目标超采样倍率", "PCM Target Multiplier"),
                           opts, OS_MULT_COUNT, (int)g_os_mult);
        } else {
            OsMult next = (OsMult)(((int)g_os_mult + d + OS_MULT_COUNT) % OS_MULT_COUNT);
            apply_os_mult(next);
        }
        break;
    case 3: /* ISP Headroom */
        if (om->is_dsd) {
            ui_toast(TR("DSD 模式固定使用 SACD -6 dB 调制裕量", "DSD uses fixed SACD -6 dB headroom"));
            break;
        }
        if (is_a_press) {
            const char *opts[OS_HR_COUNT];
            for (int i = 0; i < OS_HR_COUNT; i++) opts[i] = os_headroom_label((OsHeadroomMode)i, g_ui_lang == LANG_ZH);
            opt_popup_open(HWPOP_HR, TR("ISP 样本间防削波模式", "ISP Clipping Protection"),
                           opts, OS_HR_COUNT, g_os_headroom);
        } else {
            OsHeadroomMode next = (OsHeadroomMode)((g_os_headroom + d + OS_HR_COUNT) % OS_HR_COUNT);
            apply_os_headroom(next);
        }
        break;
    case 4: { /* Power Tier Boost / Jump */
        CpuMode wc; EcoMode we; int nc = 0, ne = 0;
        if (os_check_tier_deficit(g_os_out_mode, g_os_filter, &wc, &we, &nc, &ne)) {
            trigger_combo_change(g_os_out_mode, g_os_filter);
        } else {
            g_hw_tab = HW_TAB_POWER;
        }
        break;
    }
    }
}

void hw_screen_press(int bt) {
    /* Top-most modal: Generic multi-option popup */
    if (opt_popup_is_open()) {
        int tag = opt_popup_tag();
        int chosen = -1;
        if (opt_popup_press(bt, &chosen) == 1 && chosen >= 0) {
            if (tag == HWPOP_LED)       apply_power_led((LedMode)chosen);
            else if (tag == HWPOP_ECO)  apply_power_eco((EcoMode)chosen);
            else if (tag == HWPOP_CPU)  apply_power_cpu((CpuMode)chosen);
            else if (tag == HWPOP_UV)   apply_power_uv((CpuUvMode)chosen);
            else if (tag == HWPOP_MULT)    apply_os_mult((OsMult)chosen);
            else if (tag == HWPOP_HR)      apply_os_headroom((OsHeadroomMode)chosen);
            else if (tag == HWPOP_DSD)     apply_os_dsd_mode((OsDsdMode)chosen);
            else if (tag == HWPOP_BT_GAIN) apply_bt_gain_mode(chosen);
        }
        return;
    }

    /* Second modal: CPU/Eco Tier Warning (Boost / Keep Tier / Cancel) */
    if (g_os_warn_open) {
        switch (bt) {
        case BT_UP: case BT_LEFT:
            g_os_warn_sel = (g_os_warn_sel + 2) % 3;
            break;
        case BT_DOWN: case BT_RIGHT:
            g_os_warn_sel = (g_os_warn_sel + 1) % 3;
            break;
        case BT_B: case BT_MENU:
            g_os_warn_open = 0;
            break;
        case BT_A:
            g_os_warn_open = 0;
            if (g_os_warn_sel == 0) {
                if (g_os_warn_need_cpu) platform_cpu_set_mode(g_os_warn_want_cpu);
                if (g_os_warn_need_eco) platform_eco_set_mode(g_os_warn_want_eco);
                apply_oversample_combo_now(g_os_warn_out, g_os_warn_flt);
                ui_toast(TR("已提升性能档位并启用超采样", "Tier boosted & oversampling enabled"));
            } else if (g_os_warn_sel == 1) {
                apply_oversample_combo_now(g_os_warn_out, g_os_warn_flt);
                ui_toast(TR("保持当前频率档位直接启用超采样", "Oversampling enabled (tier unchanged)"));
            }
            break;
        }
        return;
    }

    /* Third modal: Output Engine / Pre-Filter Categorized Picker */
    if (g_os_picker_open) {
        switch (bt) {
        case BT_UP:
            picker_move(-1);
            break;
        case BT_DOWN:
            picker_move(1);
            break;
        case BT_L1: case BT_LEFT:
            picker_jump_group(-1);
            break;
        case BT_R1: case BT_RIGHT:
            picker_jump_group(1);
            break;
        case BT_B: case BT_MENU:
            g_os_picker_open = 0;
            break;
        case BT_A: {
            int val = g_os_picker_rows[g_os_picker_sel].value;
            int kind = g_os_picker_kind;
            g_os_picker_open = 0;
            if (kind == 0) {
                OsOutMode chosen_out = (OsOutMode)val;
                if (chosen_out != g_os_out_mode) {
                    trigger_combo_change(chosen_out, g_os_filter);
                }
            } else {
                OsFilter chosen_flt = (OsFilter)val;
                OsOutMode target_out = (g_os_out_mode == OS_OUT_OFF) ? OS_OUT_PCM : g_os_out_mode;
                if (chosen_flt != g_os_filter || target_out != g_os_out_mode) {
                    trigger_combo_change(target_out, chosen_flt);
                }
            }
            break;
        }
        }
        return;
    }

    static const int TAB_COUNTS[HW_TAB_COUNT] = { 7, 5, 4 };
    int cnt = TAB_COUNTS[g_hw_tab];

    switch (bt) {
    case BT_L1:
        g_hw_tab = (g_hw_tab + HW_TAB_COUNT - 1) % HW_TAB_COUNT;
        break;
    case BT_R1:
        g_hw_tab = (g_hw_tab + 1) % HW_TAB_COUNT;
        break;
    case BT_UP:
        g_hw_sel[g_hw_tab] = (g_hw_sel[g_hw_tab] + cnt - 1) % cnt;
        break;
    case BT_DOWN:
        g_hw_sel[g_hw_tab] = (g_hw_sel[g_hw_tab] + 1) % cnt;
        break;
    case BT_LEFT:
        if (g_hw_tab == HW_TAB_POWER) step_power_item(g_hw_sel[HW_TAB_POWER], -1, 0);
        else if (g_hw_tab == HW_TAB_OS) step_os_item(g_hw_sel[HW_TAB_OS], -1, 0);
        else if (g_hw_tab == HW_TAB_USB && g_hw_sel[HW_TAB_USB] == 0) apply_bt_gain_mode((g_bt_gain_mode + 3) % 4);
        break;
    case BT_RIGHT:
        if (g_hw_tab == HW_TAB_POWER) step_power_item(g_hw_sel[HW_TAB_POWER], 1, 0);
        else if (g_hw_tab == HW_TAB_OS) step_os_item(g_hw_sel[HW_TAB_OS], 1, 0);
        else if (g_hw_tab == HW_TAB_USB && g_hw_sel[HW_TAB_USB] == 0) apply_bt_gain_mode((g_bt_gain_mode + 1) % 4);
        break;
    case BT_A:
        if (g_hw_tab == HW_TAB_POWER) {
            step_power_item(g_hw_sel[HW_TAB_POWER], 1, 1);
        } else if (g_hw_tab == HW_TAB_OS) {
            step_os_item(g_hw_sel[HW_TAB_OS], 1, 1);
        } else {
            int s = g_hw_sel[HW_TAB_USB];
            if (s == 0) {
                const char *opts[4];
                for (int i = 0; i < 4; i++) opts[i] = bt_gain_mode_label(i);
                opt_popup_open(HWPOP_BT_GAIN, TR("蓝牙动态响度补偿 (无削波)", "BT Dynamic Loudness (No-Clip)"),
                               opts, 4, g_bt_gain_mode);
            } else if (s == 1) {
                if (usbaudio_link_daemon_alive()) {
                    g_usb_prev_scr = SCR_HW;
                    g_usb_sel = 0;
                    scr = SCR_USB_AUDIO;
                } else if (usbaudio_link_app_installed() && !g_usb_launching) {
                    g_usb_launching = 1;
                    g_usb_launch_enter_scr = 1;
                    usbaudio_link_launch_daemon_async();
                    ui_toast(TR("正在后台启动 UsbAudio 服务...", "Starting UsbAudio daemon..."));
                } else {
                    ui_toast(TR("未安装 UsbAudioBrick", "UsbAudioBrick not installed"));
                }
            } else if (s == 2) {
                g_usb_prev_scr = SCR_HW;
                open_usb_dac_detail();
            } else {
                g_hw_tab = HW_TAB_OS;
            }
        }
        break;
    case BT_B:
        scr = (g_hw_prev_scr == SCR_HW || g_hw_prev_scr == SCR_USB_AUDIO || g_hw_prev_scr == SCR_USB_DAC_DETAIL)
                  ? SCR_GRID : g_hw_prev_scr;
        break;
    }
}
