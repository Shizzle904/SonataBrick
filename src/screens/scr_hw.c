/*
 * Tabbed Hardware, Power & SoC Oversampling Screen (SCR_HW):
 *   Tab 0: Power & CPU (Dim, LED, Keep-Awake, Eco, CPU Freq, CPU UV, USB MTP)
 *   Tab 1: SoC Oversampling (Decoupled multi-tier FIR / FFT / libsoxr / r8brain / DoP DSD)
 *   Tab 2: USB Audio Hub (Quick status + jump to USB Audio / DAC Hardware Details)
 * Includes:
 *   - Categorized scrollable popup filter picker modal grouped by CPU/Eco performance tier
 *   - Non-blocking CPU/Eco tier-exceeded confirmation modal with Boost or Cancel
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

/* Categorized filter picker popup modal state */
typedef struct {
    int    is_header;
    OsTier tier;
    OsAlgo algo;
} PickerRow;

#define PICKER_MAX_ROWS (OS_TIER_COUNT + OS_ALGO_COUNT)
static int       g_os_picker_open   = 0;
static PickerRow g_os_picker_rows[PICKER_MAX_ROWS];
static int       g_os_picker_nrows  = 0;
static int       g_os_picker_sel    = 0; /* always points to a non-header row */
static int       g_os_picker_scroll = 0;

/* Performance-tier exceeded warning modal state */
static int     g_os_warn_open = 0;
static int     g_os_warn_sel  = 0; /* 0 = Boost & Enable, 1 = Enable Anyway (Keep Tier), 2 = Cancel */
static OsAlgo  g_os_warn_algo = OS_ALGO_OFF;
static CpuMode g_os_warn_want_cpu = CPU_MODE_DEFAULT;
static EcoMode g_os_warn_want_eco = ECO_MODE_BALANCED;
static int     g_os_warn_need_cpu = 0;
static int     g_os_warn_need_eco = 0;

/* OptPopup tags for SCR_HW multi-option rows */
enum {
    HWPOP_LED  = 101,
    HWPOP_ECO  = 102,
    HWPOP_CPU  = 103,
    HWPOP_UV   = 104,
    HWPOP_MULT = 105,
    HWPOP_HR   = 106,
    HWPOP_DSD  = 107
};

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

/* Returns 1 if selected algorithm exceeds current bright-screen CPU or screen-off Eco tier. */
static int os_check_tier_deficit(OsAlgo algo, CpuMode *out_cpu, EcoMode *out_eco,
                                 int *need_cpu_out, int *need_eco_out) {
    const OsAlgoMeta *m = os_algo_meta(algo);
    CpuMode cur_cpu = platform_cpu_get_mode();
    EcoMode cur_eco = platform_eco_get_mode();
    CpuMode want_cpu = cur_cpu;
    EcoMode want_eco = cur_eco;
    int need_cpu = 0, need_eco = 0;

    if (algo != OS_ALGO_OFF && m->min_cpu_mhz > 0) {
        int eff_mhz = cpu_mode_effective_mhz(cur_cpu);
        if (eff_mhz < m->min_cpu_mhz) {
            CpuMode rec = (CpuMode)m->rec_cpu_mode;
            if ((int)rec >= 0 && rec < CPU_MODE_COUNT) {
                want_cpu = rec;
                need_cpu = 1;
            }
        }
        /* Lower EcoMode enum = higher screen-off performance (0=Off, 1=816M·4C, 2=600M·3C, 3=408M·2C) */
        if ((int)cur_eco > m->max_eco_mode) {
            want_eco = (EcoMode)m->max_eco_mode;
            need_eco = 1;
        }
    }

    if (out_cpu) *out_cpu = want_cpu;
    if (out_eco) *out_eco = want_eco;
    if (need_cpu_out) *need_cpu_out = need_cpu;
    if (need_eco_out) *need_eco_out = need_eco;
    return (need_cpu || need_eco) ? 1 : 0;
}

static SDL_Color tier_accent_color(OsTier tier) {
    switch (tier) {
    case OS_TIER_PCM_FAST:  return ACCENT;
    case OS_TIER_PCM_ULTRA: return COL_BLUE;
    case OS_TIER_DSD:       return COL_PURP;
    default:                return GRAY;
    }
}

/* ---- Categorized Filter Picker Helpers ---- */

#define PICKER_VISIBLE_ROWS 8

static void picker_ensure_visible(void) {
    if (g_os_picker_nrows <= PICKER_VISIBLE_ROWS) {
        g_os_picker_scroll = 0;
        return;
    }
    /* Keep the group header immediately above the first item of a tier visible too */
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

static void picker_open_for_current(void) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    g_os_picker_nrows = 0;
    int cur_row = -1;
    for (int t = 0; t < OS_TIER_COUNT; t++) {
        int has_any = 0;
        for (int a = 0; a < OS_ALGO_COUNT; a++) {
            if (os_algo_meta((OsAlgo)a)->tier == (OsTier)t &&
                os_algo_available_for_dac((OsAlgo)a, ust.dac_fmt_mask, ust.max_native_dsd_osr)) {
                has_any = 1;
                break;
            }
        }
        if (!has_any) continue;
        if (g_os_picker_nrows < PICKER_MAX_ROWS) {
            g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 1, (OsTier)t, OS_ALGO_OFF };
        }
        for (int a = 0; a < OS_ALGO_COUNT; a++) {
            if (os_algo_meta((OsAlgo)a)->tier != (OsTier)t) continue;
            if (!os_algo_available_for_dac((OsAlgo)a, ust.dac_fmt_mask, ust.max_native_dsd_osr)) continue;
            if (g_os_picker_nrows < PICKER_MAX_ROWS) {
                if ((OsAlgo)a == g_os_algo) cur_row = g_os_picker_nrows;
                g_os_picker_rows[g_os_picker_nrows++] = (PickerRow){ 0, (OsTier)t, (OsAlgo)a };
            }
        }
    }
    if (cur_row < 0) {
        cur_row = 0;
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

static void picker_jump_tier(int dir) {
    if (g_os_picker_nrows <= 0) return;
    OsTier cur_t = g_os_picker_rows[g_os_picker_sel].tier;
    for (int step = 1; step <= OS_TIER_COUNT; step++) {
        OsTier want_t = (OsTier)(((int)cur_t + dir * step + OS_TIER_COUNT * 2) % OS_TIER_COUNT);
        for (int i = 0; i < g_os_picker_nrows; i++) {
            if (!g_os_picker_rows[i].is_header && g_os_picker_rows[i].tier == want_t) {
                g_os_picker_sel = i;
                picker_ensure_visible();
                return;
            }
        }
    }
}

static void apply_oversample_algo_now(OsAlgo algo) {
    g_os_algo = algo;
    settings_save();
    apply_usb_audio_route(0);
    const OsAlgoMeta *m = os_algo_meta(algo);
    char msg[120];
    snprintf(msg, sizeof(msg), TR("超采样: %s", "Oversampling: %s"),
             g_ui_lang == LANG_ZH ? m->name_zh : m->name_en);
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
        TR("USB 音频", "USB Audio")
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
    const OsAlgoMeta *om = os_algo_meta(g_os_algo);
    int def = os_check_tier_deficit(g_os_algo, NULL, NULL, NULL, NULL);
    snprintf(st2, sizeof(st2), TR("当前超采样: %s · 息屏: %s%s",
                                  "Oversampling: %s · Eco: %s%s"),
             g_ui_lang == LANG_ZH ? om->name_zh : om->name_en,
             platform_eco_mode_label(platform_eco_get_mode()),
             def ? TR("  [⚠ 低于推荐档位]", "  [⚠ Below Rec Tier]") : "");
    draw_text(F_S, st1, S(48), S(132), W - S(96), 0, WHITE);
    draw_text(F_S, st2, S(48), S(162), W - S(96), 0, def ? COL_WARN : (g_os_algo != OS_ALGO_OFF ? ACCENT : GRAY));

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
    const OsAlgoMeta *m = os_algo_meta(g_os_algo);

    /* Live Oversampling Pipeline Card (y = 122..224) */
    int deficit = os_check_tier_deficit(g_os_algo, NULL, NULL, NULL, NULL);
    fill_round(S(28), S(122), W - S(56), S(102), S(12), cr, cg, cb, 255);
    draw_round_outline(S(28), S(122), W - S(56), S(102), S(12), S(2),
                       deficit ? COL_WARN.r : (g_os_algo != OS_ALGO_OFF ? ar : 90),
                       deficit ? COL_WARN.g : (g_os_algo != OS_ALGO_OFF ? ag : 95),
                       deficit ? COL_WARN.b : (g_os_algo != OS_ALGO_OFF ? ab : 110), 220);

    char l1[200], l2[200], l3[200];
    if (ainfo.using_usb && ainfo.playing_valid) {
        char sr_in[24], sr_out[24];
        fmt_rate_khz(ainfo.src_sample_rate, sr_in, sizeof(sr_in));
        fmt_rate_khz(ainfo.sample_rate, sr_out, sizeof(sr_out));
        if (ainfo.os_is_native_dsd) {
            const char *dsd_tag = (ainfo.os_factor >= 256) ? "DSD256"
                                : (ainfo.os_factor >= 128) ? "DSD128" : "DSD64";
            snprintf(l1, sizeof(l1), TR("实时链路: %s %s  \xE2\x86\x92  Native %s (%s hw 直驱)",
                                        "Live Chain: %s %s  \xE2\x86\x92  Native %s (%s hw direct)"),
                     ainfo.src_codec[0] ? ainfo.src_codec : "PCM", sr_in, dsd_tag, sr_out);
        } else if (ainfo.os_is_dop) {
            snprintf(l1, sizeof(l1), TR("实时链路: %s %s  \xE2\x86\x92  DoP %s (%s %d-bit%s)",
                                        "Live Chain: %s %s  \xE2\x86\x92  DoP %s (%s %d-bit%s)"),
                     ainfo.src_codec[0] ? ainfo.src_codec : "PCM", sr_in,
                     ainfo.os_factor == 128 ? "DSD128" : "DSD64", sr_out,
                     ainfo.hw_bit_depth, ainfo.direct_hw ? " hw" : "");
        } else if (ainfo.os_algo != OS_ALGO_OFF && ainfo.os_factor > 1) {
            const OsAlgoMeta *am = os_algo_meta(ainfo.os_algo);
            snprintf(l1, sizeof(l1), TR("实时链路: %s %s  \xE2\x86\x92  %s (%dx %s · %d-bit%s)",
                                        "Live Chain: %s %s  \xE2\x86\x92  %s (%dx %s · %d-bit%s)"),
                     ainfo.src_codec[0] ? ainfo.src_codec : "PCM", sr_in, sr_out,
                     ainfo.os_factor, am->short_badge, ainfo.hw_bit_depth,
                     ainfo.direct_hw ? " hw" : "");
        } else {
            snprintf(l1, sizeof(l1), TR("实时链路: %s %s  \xE2\x86\x92  %s 原生直通 (%d-bit%s)",
                                        "Live Chain: %s %s  \xE2\x86\x92  %s Native (%d-bit%s)"),
                     ainfo.src_codec[0] ? ainfo.src_codec : "PCM", sr_in, sr_out,
                     ainfo.hw_bit_depth, ainfo.direct_hw ? " hw" : "");
        }
    } else if (!ust.connected) {
        snprintf(l1, sizeof(l1), "%s", TR("实时链路: 未接入 USB DAC（超采样仅对外接 USB DAC 生效）",
                                          "Live Chain: No USB DAC (Oversampling applies to USB DAC)"));
    } else {
        snprintf(l1, sizeof(l1), TR("实时链路: USB DAC 就绪 (card %d · %s)",
                                    "Live Chain: USB DAC Ready (card %d · %s)"),
                 ust.card_index, ust.card_name[0] ? ust.card_name : "USB Audio");
    }

    if (ust.connected && ust.max_native_dsd_osr > 0) {
        snprintf(l2, sizeof(l2), TR("性能: 亮屏 %s · 息屏 %s · 小尾巴支持 Native DSD%d",
                                    "Power: CPU %s · Eco %s · DAC Native DSD%d"),
                 platform_cpu_mode_label(platform_cpu_get_mode()),
                 platform_eco_mode_label(platform_eco_get_mode()),
                 ust.max_native_dsd_osr);
    } else {
        snprintf(l2, sizeof(l2), TR("当前性能: 亮屏 %s · 息屏 %s · 小尾巴 DSD: DoP",
                                    "Current Power: CPU %s · Eco %s · DAC DSD: DoP"),
                 platform_cpu_mode_label(platform_cpu_get_mode()),
                 platform_eco_mode_label(platform_eco_get_mode()));
    }

    if (m->is_dsd && ust.sw_vol_fallback && ust.max_native_dsd_osr < m->dsd_osr) {
        snprintf(l3, sizeof(l3), "%s", TR("⚠ 当前 DAC 为软件音量模式，已自动回退 PCM 以保护 DoP 信号",
                                          "⚠ SW volume DAC detected; DoP auto-falls back to PCM"));
    } else if (m->is_dsd && !ainfo.os_is_native_dsd && ainfo.using_usb && ainfo.hw_bit_depth > 0 && ainfo.hw_bit_depth < 24) {
        snprintf(l3, sizeof(l3), "%s", TR("⚠ DAC 实际硬件位深不足 24-bit，已安全拦截 DoP 输出",
                                          "⚠ DAC hardware <24-bit; DoP safely blocked"));
    } else if (deficit) {
        snprintf(l3, sizeof(l3), TR("⚠ 实测建议 >= %d MHz / 息屏 <= %s，按下方提升档位防爆音",
                                    "⚠ Verified min >= %d MHz / Eco <= %s to avoid dropouts"),
                 m->min_cpu_mhz, platform_eco_mode_label((EcoMode)m->max_eco_mode));
    } else if (m->min_cpu_mhz > 0) {
        snprintf(l3, sizeof(l3), TR("档位状态: 满足实测最低算力 (>= %d MHz · 息屏 <= %s)",
                                    "Compute Margin: OK (Verified >= %d MHz · Eco <= %s)"),
                 m->min_cpu_mhz, platform_eco_mode_label((EcoMode)m->max_eco_mode));
    } else if (g_os_algo != OS_ALGO_OFF) {
        snprintf(l3, sizeof(l3), "%s", TR("档位状态: 实测 408M·2C 极省全兼容，任意频率/息屏档位零爆音",
                                          "Compute Margin: Verified 408M·2C Eco OK — unrestricted"));
    } else {
        snprintf(l3, sizeof(l3), "%s", TR("档位状态: 原生直通模式，零额外算力开销",
                                          "Compute Margin: Native bit-exact — zero CPU overhead"));
    }

    draw_text(F_M, l1, S(48), S(130), W - S(96), 0, (ainfo.os_is_dop || ainfo.os_is_native_dsd) ? COL_PURP : (ainfo.using_usb ? ACCENT : GRAY));
    draw_text(F_S, l2, S(48), S(166), W - S(96), 0, WHITE);
    draw_text(F_S, l3, S(48), S(192), W - S(96), 0, (deficit || (m->is_dsd && ust.sw_vol_fallback)) ? COL_WARN : GRAY);

    /* 4 Configurable Rows (y = 234..494) */
    const char *names[4] = {
        TR("超采样滤波算法 (按 A 列表选择)", "Oversampling Filter (A: List)"),
        m->is_dsd ? TR("DSD 传输模式 (原生 / DoP)", "DSD Transport Mode (Native / DoP)")
                  : TR("PCM 目标超采样倍率", "PCM Target Multiplier"),
        TR("ISP 样本间防削波裕量", "ISP Clipping Headroom"),
        TR("当前算法算力要求与调频", "CPU & Eco Tier Status")
    };
    char vals[4][128];
    snprintf(vals[0], sizeof(vals[0]), "[%s] %s  \xE2\x80\xBA",
             g_ui_lang == LANG_ZH ? m->tier_zh : m->tier_en,
             g_ui_lang == LANG_ZH ? m->name_zh : m->name_en);
    if (m->is_dsd) {
        int is_usbraw = ((ust.dac_fmt_mask & USBLINK_FMT_DSD_USBRAW) != 0u);
        int dac_has_nat = (ust.max_native_dsd_osr >= m->dsd_osr);
        if (m->requires_native) {
            snprintf(vals[1], sizeof(vals[1]),
                     is_usbraw ? TR("原生 Native DSD%d (USB 直通 · 必选)", "Native DSD%d (USB Raw · Required)")
                               : TR("原生 Native DSD%d (hw 直驱 · 必选)", "Native DSD%d (hw · Required)"),
                     m->dsd_osr);
        } else if (dac_has_nat) {
            if (g_os_dsd_mode == OS_DSD_MODE_DOP) {
                snprintf(vals[1], sizeof(vals[1]), TR("DoP v1.1 (DSD%d · ALSA)  \xE2\x80\xBA", "DoP v1.1 (DSD%d · ALSA)  \xE2\x80\xBA"),
                         m->dsd_osr);
            } else {
                snprintf(vals[1], sizeof(vals[1]),
                         is_usbraw ? TR("原生 Native DSD%d (USB 直通)  \xE2\x80\xBA", "Native DSD%d (USB Raw)  \xE2\x80\xBA")
                                   : TR("原生 Native DSD%d (hw 直驱)  \xE2\x80\xBA", "Native DSD%d (hw Direct)  \xE2\x80\xBA"),
                         m->dsd_osr);
            }
        } else {
            snprintf(vals[1], sizeof(vals[1]), "%s", TR("DoP v1.1 (当前 DAC 无原生 DSD)", "DoP v1.1 (No Native DSD)"));
        }
        snprintf(vals[2], sizeof(vals[2]), "%s", TR("固定 SACD -6.0 dB (SDM安全)", "Fixed SACD -6.0 dB"));
    } else if (g_os_algo == OS_ALGO_OFF) {
        snprintf(vals[1], sizeof(vals[1]), "%s", TR("原生 1x (未开启)", "Native 1x (Off)"));
        snprintf(vals[2], sizeof(vals[2]), "%s  \xE2\x80\xBA",
                 os_headroom_label((OsHeadroomMode)g_os_headroom, g_ui_lang == LANG_ZH));
    } else {
        snprintf(vals[1], sizeof(vals[1]), "%s  \xE2\x80\xBA", os_mult_label(g_os_mult, g_ui_lang == LANG_ZH));
        snprintf(vals[2], sizeof(vals[2]), "%s  \xE2\x80\xBA",
                 os_headroom_label((OsHeadroomMode)g_os_headroom, g_ui_lang == LANG_ZH));
    }
    snprintf(vals[3], sizeof(vals[3]), "%s",
             deficit ? TR("按 A 一键提升至推荐档位 \xE2\x80\xBA", "Press A to Boost CPU/Eco \xE2\x80\xBA")
                     : TR("按 A 前往「电源与性能」细调 \xE2\x80\xBA", "Press A for Power & CPU \xE2\x80\xBA"));

    int accent[4] = {
        g_os_algo != OS_ALGO_OFF,
        g_os_algo != OS_ALGO_OFF,
        g_os_headroom != 0,
        deficit
    };
    int fh = fonts[F_M] ? TTF_FontHeight(fonts[F_M]) : S(30);
    for (int i = 0; i < 4; i++) {
        int ry = S(234) + i * S(66);
        int sel = (i == g_hw_sel[HW_TAB_OS]);
        draw_card_box(S(28), ry, W - S(56), S(56), S(10), sel,
                      sel ? sr_ : cr, sel ? sg_ : cg, sel ? sb_ : cb, ar, ag, ab);
        draw_text(F_M, names[i], S(52), ry + (S(56) - fh) / 2, S(410), 0, sel ? WHITE : GRAY);
        SDL_Color vc = sel ? WHITE
                           : ((i == 3 && deficit) ? COL_WARN
                              : (accent[i] ? (i == 0 ? tier_accent_color(m->tier) : ACCENT) : DIM));
        draw_text(F_M, vals[i], W - S(52), ry + (S(56) - fh) / 2, S(500), 2, vc);
    }

    /* Bottom Algorithm Tech Spec Card (y = 504..692) */
    fill_round(S(28), S(504), W - S(56), S(186), S(12), cr, cg, cb, 235);
    draw_round_outline(S(28), S(504), W - S(56), S(186), S(12), 1, 70, 78, 96, 180);
    char hdr[160];
    snprintf(hdr, sizeof(hdr), TR("算法规格 · %s (%s)", "Algorithm Spec · %s (%s)"),
             g_ui_lang == LANG_ZH ? m->name_zh : m->name_en,
             g_ui_lang == LANG_ZH ? m->tier_zh : m->tier_en);
    draw_text(F_M, hdr, S(48), S(518), W - S(96), 0, tier_accent_color(m->tier));
    draw_text(F_S, g_ui_lang == LANG_ZH ? m->spec_zh : m->spec_en, S(48), S(558), W - S(96), 0, WHITE);
    draw_text_wrap(F_S, g_ui_lang == LANG_ZH ? m->desc_zh : m->desc_en,
                   S(48), S(594), W - S(96), S(88), GRAY);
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
    } else if (ust.daemon_alive) {
        snprintf(u1, sizeof(u1), "%s", TR("UsbAudio 守护运行中 · 等待插入 Type-C DAC", "UsbAudio running · Waiting for USB DAC"));
        snprintf(u2, sizeof(u2), "%s", TR("当前走内置 48 kHz S16 扬声器/3.5mm 链路", "Currently on built-in 48 kHz S16 output"));
        u3[0] = '\0';
    } else {
        snprintf(u1, sizeof(u1), "%s", TR("UsbAudio 后台守护未运行", "UsbAudio daemon is not running"));
        snprintf(u2, sizeof(u2), "%s",
                 usbaudio_link_app_installed()
                     ? TR("按下方入口一键拉起 UsbAudio 守护服务", "Select below to launch UsbAudio daemon")
                     : TR("未检测到 UsbAudioBrick 安装目录", "UsbAudioBrick not installed"));
        u3[0] = '\0';
    }
    draw_text(F_M, u1, S(48), S(136), W - S(96), 0, (ust.daemon_alive && ust.connected) ? ACCENT : WHITE);
    draw_text(F_S, u2, S(48), S(176), W - S(96), 0, GRAY);
    if (u3[0]) draw_text(F_S, u3, S(48), S(208), W - S(96), 0, COL_BLUE);

    const char *items[3] = {
        TR("打开完整 USB 音频联动设置  \xE2\x80\xBA", "Open Full USB Audio Settings  \xE2\x80\xBA"),
        TR("查看 USB DAC 硬件格式与实时 hw_params  \xE2\x80\xBA", "View USB DAC Formats & Live hw_params  \xE2\x80\xBA"),
        TR("切换至「SoC 超采样」标签  \xE2\x80\xBA", "Jump to SoC Oversampling Tab  \xE2\x80\xBA")
    };
    int fh = fonts[F_M] ? TTF_FontHeight(fonts[F_M]) : S(30);
    for (int i = 0; i < 3; i++) {
        int ry = S(274) + i * S(70);
        int sel = (i == g_hw_sel[HW_TAB_USB]);
        draw_card_box(S(28), ry, W - S(56), S(60), S(10), sel,
                      sel ? sr_ : cr, sel ? sg_ : cg, sel ? sb_ : cb, ar, ag, ab);
        draw_text(F_M, items[i], S(52), ry + (S(60) - fh) / 2, W - S(104), 0, sel ? WHITE : GRAY);
    }
}

/* ---- Categorized Scrollable Filter Picker Popup Modal ---- */

static void draw_os_picker_modal(int ar, int ag, int ab) {
    fill(0, 0, W, H, 0, 0, 0, 195);
    int mw = S(900), mh = S(668), mx = (W - mw) / 2, my = (H - mh) / 2;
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
    draw_text(F_L, TR("选择超采样滤波算法", "Select Oversampling Filter"),
              mx + S(28), my + S(16), mw - S(260), 0, WHITE);
    draw_text(F_S, TR("按性能要求分类 · L1/R1 切分组", "Grouped by CPU Tier · L1/R1 Jump"),
              mx + mw - S(28), my + S(24), S(340), 2, GRAY);

    /* Scrollable Categorized List (y = my+68 .. my+460, 8 rows * 48px) */
    int list_x = mx + S(24);
    int list_y = my + S(66);
    int list_w = mw - S(58);
    int row_h  = S(48);
    int vis    = PICKER_VISIBLE_ROWS;
    int fh_m   = fonts[F_M] ? TTF_FontHeight(fonts[F_M]) : S(26);
    int fh_s   = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(20);

    for (int vi = 0; vi < vis; vi++) {
        int ri = g_os_picker_scroll + vi;
        if (ri >= g_os_picker_nrows) break;
        int ry = list_y + vi * row_h;
        const PickerRow *row = &g_os_picker_rows[ri];

        if (row->is_header) {
            SDL_Color tc = tier_accent_color(row->tier);
            fill_round(list_x, ry + S(8), list_w, row_h - S(12), S(6),
                       tc.r / 7 + 14, tc.g / 7 + 16, tc.b / 7 + 20, 230);
            fill_round(list_x, ry + S(11), S(4), row_h - S(18), S(2), tc.r, tc.g, tc.b, 255);
            draw_text(F_S, os_tier_label(row->tier, g_ui_lang == LANG_ZH),
                      list_x + S(16), ry + S(8) + (row_h - S(12) - fh_s) / 2, list_w - S(32), 0, tc);
        } else {
            const OsAlgoMeta *am = os_algo_meta(row->algo);
            int sel = (ri == g_os_picker_sel);
            int is_cur = (row->algo == g_os_algo);
            int def = os_check_tier_deficit(row->algo, NULL, NULL, NULL, NULL);
            SDL_Color tc = tier_accent_color(am->tier);

            draw_card_box(list_x, ry + S(2), list_w, row_h - S(4), S(8), sel,
                          sel ? sr_ : cr, sel ? sg_ : cg, sel ? sb_ : cb,
                          sel ? tc.r : ar, sel ? tc.g : ag, sel ? tc.b : ab);

            char title[128];
            snprintf(title, sizeof(title), "%s%s",
                     is_cur ? "\xE2\x9C\x93 " : "   ",
                     g_ui_lang == LANG_ZH ? am->name_zh : am->name_en);
            draw_text(F_M, title, list_x + S(16), ry + (row_h - fh_m) / 2, S(480), 0,
                      sel ? WHITE : (is_cur ? tc : GRAY));

            char req[64];
            if (am->id == OS_ALGO_OFF) {
                snprintf(req, sizeof(req), "%s", TR("零算力", "Zero CPU"));
            } else if (am->min_cpu_mhz == 0) {
                snprintf(req, sizeof(req), "%s", TR("408M 极省全兼容", "408M Eco OK"));
            } else {
                snprintf(req, sizeof(req), "%s%s %dM", def ? "\xE2\x9A\xA0 " : "",
                         TR("实测>=", "Min>="), am->min_cpu_mhz);
            }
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

    /* Bottom Highlighted Algorithm Spec & Description Preview Card */
    const OsAlgoMeta *hm = os_algo_meta(g_os_picker_rows[g_os_picker_sel].algo);
    SDL_Color hcol = tier_accent_color(hm->tier);
    int py = list_y + vis * row_h + S(12);
    int ph = my + mh - py - S(42);
    fill_round(mx + S(24), py, mw - S(48), ph, S(10), cr, cg, cb, 245);
    draw_round_outline(mx + S(24), py, mw - S(48), ph, S(10), 1, hcol.r, hcol.g, hcol.b, 200);

    char spec_line[220];
    snprintf(spec_line, sizeof(spec_line), "[%s] %s",
             g_ui_lang == LANG_ZH ? hm->tier_zh : hm->tier_en,
             g_ui_lang == LANG_ZH ? hm->spec_zh : hm->spec_en);
    draw_text(F_S, spec_line, mx + S(40), py + S(12), mw - S(80), 0, hcol);
    draw_text_wrap(F_S, g_ui_lang == LANG_ZH ? hm->desc_zh : hm->desc_en,
                   mx + S(40), py + S(44), mw - S(80), ph - S(52), WHITE);

    /* Modal Footer Hint */
    draw_text_vcenter(F_S, TR("上下 选算法   L1/R1 切算力分组   A 确认启用   B 取消",
                              "Up/Down Select   L1/R1 Jump Group   A Apply   B Cancel"),
                      W / 2, my + mh - S(36), S(28), mw - S(48), 1, GRAY);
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

    const OsAlgoMeta *m = os_algo_meta(g_os_warn_algo);
    draw_text_vcenter(F_L, TR("算力档位超出提示", "CPU Tier Warning"), W / 2, my + S(14), S(48), mw - S(48), 1, COL_WARN);

    char body[380];
    snprintf(body, sizeof(body),
             TR("「%s」属于%s，可能需要更高 CPU 频率或更多核心（将增加耗电与发热）。\n"
                "当前档位: 亮屏 %s · 息屏 %s\n"
                "推荐档位: 亮屏 %s · 息屏 %s",
                "\"%s\" (%s) needs higher CPU clock/cores (higher power & heat).\n"
                "Current: CPU %s · Eco %s\n"
                "Recommended: CPU %s · Eco %s"),
             g_ui_lang == LANG_ZH ? m->name_zh : m->name_en,
             g_ui_lang == LANG_ZH ? m->tier_zh : m->tier_en,
             platform_cpu_mode_label(platform_cpu_get_mode()),
             platform_eco_mode_label(platform_eco_get_mode()),
             platform_cpu_mode_label(g_os_warn_want_cpu),
             platform_eco_mode_label(g_os_warn_want_eco));
    draw_text_wrap(F_S, body, mx + S(36), my + S(70), mw - S(72), S(124), WHITE);

    const char *btns[3] = {
        TR("提升性能档位并启用算法", "Boost CPU/Eco Tier & Enable"),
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

    if (g_hw_tab == HW_TAB_OS && g_hw_sel[HW_TAB_OS] == 0) {
        draw_footer(TR("L1/R1 切标签   A 打开滤波分类列表   左右 快速切换   B 返回",
                       "L1/R1 Tabs   A Open Filter List   Left/Right Quick Step   B Back"));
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

static void trigger_algo_change(OsAlgo next) {
    CpuMode want_cpu;
    EcoMode want_eco;
    int need_cpu = 0, need_eco = 0;
    if (os_check_tier_deficit(next, &want_cpu, &want_eco, &need_cpu, &need_eco)) {
        g_os_warn_algo = next;
        g_os_warn_want_cpu = want_cpu;
        g_os_warn_want_eco = want_eco;
        g_os_warn_need_cpu = need_cpu;
        g_os_warn_need_eco = need_eco;
        g_os_warn_sel = 0;
        g_os_warn_open = 1;
        return;
    }
    apply_oversample_algo_now(next);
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
    if (os_check_tier_deficit(g_os_algo, NULL, NULL, NULL, NULL)) {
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
    if (os_check_tier_deficit(g_os_algo, NULL, NULL, NULL, NULL)) {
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
    if (g_os_algo != OS_ALGO_OFF) apply_usb_audio_route(0);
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
    if (g_os_algo != OS_ALGO_OFF) apply_usb_audio_route(0);
    snprintf(msg, sizeof(msg), TR("ISP 防削波: %s", "ISP Headroom: %s"),
             os_headroom_label(next, g_ui_lang == LANG_ZH));
    ui_toast(msg);
}

static void apply_os_dsd_mode(OsDsdMode next) {
    char msg[120];
    g_os_dsd_mode = next;
    settings_save();
    if (os_algo_meta(g_os_algo)->is_dsd) apply_usb_audio_route(0);
    snprintf(msg, sizeof(msg), TR("DSD 传输模式: %s", "DSD Mode: %s"),
             os_dsd_mode_label(next, g_ui_lang == LANG_ZH));
    ui_toast(msg);
}

static void step_os_item(int idx, int d, int is_a_press) {
    const OsAlgoMeta *m = os_algo_meta(g_os_algo);
    switch (idx) {
    case 0:
        if (is_a_press) {
            picker_open_for_current();
        } else {
            UsbLinkState ust;
            usbaudio_link_get_state(&ust);
            int cur = (int)g_os_algo;
            for (int step = 0; step < OS_ALGO_COUNT; step++) {
                cur = (cur + d + OS_ALGO_COUNT) % OS_ALGO_COUNT;
                if (os_algo_available_for_dac((OsAlgo)cur, ust.dac_fmt_mask, ust.max_native_dsd_osr)) {
                    trigger_algo_change((OsAlgo)cur);
                    break;
                }
            }
        }
        break;
    case 1:
        if (m->is_dsd) {
            if (m->requires_native) {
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
    case 2:
        if (m->is_dsd) {
            ui_toast(TR("DSD 模式固定使用 SACD -6.0 dB 调制裕量", "DSD uses fixed SACD -6.0 dB"));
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
    case 3: {
        CpuMode wc; EcoMode we; int nc = 0, ne = 0;
        if (os_check_tier_deficit(g_os_algo, &wc, &we, &nc, &ne)) {
            trigger_algo_change(g_os_algo);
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
            else if (tag == HWPOP_MULT) apply_os_mult((OsMult)chosen);
            else if (tag == HWPOP_HR)   apply_os_headroom((OsHeadroomMode)chosen);
            else if (tag == HWPOP_DSD)  apply_os_dsd_mode((OsDsdMode)chosen);
        }
        return;
    }

    /* Second modal: CPU/Eco Tier Warning (Boost / Enable Anyway / Cancel) */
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
                apply_oversample_algo_now(g_os_warn_algo);
                ui_toast(TR("已提升性能档位并启用超采样", "Tier boosted & oversampling enabled"));
            } else if (g_os_warn_sel == 1) {
                apply_oversample_algo_now(g_os_warn_algo);
                ui_toast(TR("保持当前频率档位直接启用超采样", "Oversampling enabled (tier unchanged)"));
            }
            break;
        }
        return;
    }

    /* Second modal: Categorized Oversampling Filter Picker */
    if (g_os_picker_open) {
        switch (bt) {
        case BT_UP:
            picker_move(-1);
            break;
        case BT_DOWN:
            picker_move(1);
            break;
        case BT_L1: case BT_LEFT:
            picker_jump_tier(-1);
            break;
        case BT_R1: case BT_RIGHT:
            picker_jump_tier(1);
            break;
        case BT_B: case BT_MENU:
            g_os_picker_open = 0;
            break;
        case BT_A: {
            OsAlgo chosen = g_os_picker_rows[g_os_picker_sel].algo;
            g_os_picker_open = 0;
            if (chosen != g_os_algo) {
                trigger_algo_change(chosen);
            }
            break;
        }
        }
        return;
    }

    static const int TAB_COUNTS[HW_TAB_COUNT] = { 7, 4, 3 };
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
        break;
    case BT_RIGHT:
        if (g_hw_tab == HW_TAB_POWER) step_power_item(g_hw_sel[HW_TAB_POWER], 1, 0);
        else if (g_hw_tab == HW_TAB_OS) step_os_item(g_hw_sel[HW_TAB_OS], 1, 0);
        break;
    case BT_A:
        if (g_hw_tab == HW_TAB_POWER) {
            step_power_item(g_hw_sel[HW_TAB_POWER], 1, 1);
        } else if (g_hw_tab == HW_TAB_OS) {
            step_os_item(g_hw_sel[HW_TAB_OS], 1, 1);
        } else {
            int s = g_hw_sel[HW_TAB_USB];
            if (s == 0) {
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
            } else if (s == 1) {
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
