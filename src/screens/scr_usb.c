#include "../app_state.h"

#include <stdio.h>
#include <string.h>

static const SDL_Color COL_BLUE = { 100, 175, 255, 255 };
static const SDL_Color COL_ERR  = { 255, 100, 100, 255 };

enum {
    USBPOP_HOTPLUG = 201,
    USBPOP_PRESET  = 202,
    USBPOP_DIM_EQ  = 203
};

static void fmt_rate_khz(int hz, char *out, size_t n) {
    if (hz <= 0) { snprintf(out, n, "--"); return; }
    if ((hz % 1000) == 0) snprintf(out, n, "%d kHz", hz / 1000);
    else snprintf(out, n, "%.1f kHz", (double)hz / 1000.0);
}

static void draw_card_box(int x, int y, int w, int h, int rad, int sel,
                          int br, int bg_, int bb, int ar, int ag, int ab) {
    fill_round(x, y, w, h, rad, br, bg_, bb, 255);
    if (sel) {
        fill_round(x + S(3), y + S(6), S(5), h - S(12), S(2), ar, ag, ab, 255);
        draw_round_outline(x, y, w, h, rad, S(2), ar, ag, ab, 235);
    }
}

void draw_usb_audio(void) {
    int bgr, bgg, bgb, cr, cg, cb, sr_, sg_, sb_;
    theme_rgb(0, 12, 14, 20, &bgr, &bgg, &bgb);
    theme_rgb(1, 24, 28, 38, &cr, &cg, &cb);
    sr_ = cr + 26 > 255 ? 255 : cr + 26;
    sg_ = cg + 28 > 255 ? 255 : cg + 28;
    sb_ = cb + 36 > 255 ? 255 : cb + 36;
    int ar = (int)gcol[0], ag = (int)gcol[1], ab = (int)gcol[2];
    if (ar + ag + ab < 80) { ar = ACCENT.r; ag = ACCENT.g; ab = ACCENT.b; }

    anim = 0;
    glow_target(pick_color(0x00DCFF));
    glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);

    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);

    /* Top overview card (y = 72..188) */
    fill_round(S(28), S(72), W - S(56), S(116), S(14), cr, cg, cb, 255);
    draw_round_outline(S(28), S(72), W - S(56), S(116), S(14), S(2),
                       (ust.daemon_alive && ust.connected) ? ar : 100,
                       (ust.daemon_alive && ust.connected) ? ag : 100,
                       (ust.daemon_alive && ust.connected) ? ab : 115, 220);

    char line1[200], line2[200], line3[200];
    if (ainfo.playing_valid) {
        char sr_s[24], bits_s[24] = "", ch_s[16] = "", br_s[32] = "";
        fmt_rate_khz(ainfo.src_sample_rate, sr_s, sizeof(sr_s));
        if (ainfo.src_bit_depth > 0) snprintf(bits_s, sizeof(bits_s), " \xC2\xB7 %d-bit", ainfo.src_bit_depth);
        if (ainfo.src_channels > 0)  snprintf(ch_s, sizeof(ch_s), " \xC2\xB7 %dch", ainfo.src_channels);
        if (ainfo.src_bitrate_kbps > 0) snprintf(br_s, sizeof(br_s), " \xC2\xB7 %d kbps", ainfo.src_bitrate_kbps);
        const char *codec = ainfo.src_codec[0] ? ainfo.src_codec : "AUDIO";
        snprintf(line1, sizeof(line1), TR("当前播放文件: %s \xC2\xB7 %s%s%s%s", "Source: %s \xC2\xB7 %s%s%s%s"),
                 codec, sr_s, bits_s, ch_s, br_s);
    } else {
        snprintf(line1, sizeof(line1), "%s", TR("当前播放文件: 未在播放", "Source: Idle"));
    }

    const char *fmt_s = ainfo.is_float ? "32-bit Float"
                      : (ainfo.hw_bit_depth == 32 ? "32-bit PCM"
                      : (ainfo.hw_bit_depth == 24 ? "24-bit PCM" : "16-bit PCM"));
    const char *eq_s = (ust.daemon_alive && ust.eq_enabled) ? ust.active_preset_name : TR("已旁路", "Bypass");
    char out_sr_s[24];
    fmt_rate_khz(ainfo.sample_rate, out_sr_s, sizeof(out_sr_s));
    if (ainfo.using_usb) {
        snprintf(line2, sizeof(line2), TR("输出链路: %s%s \xC2\xB7 %s %s \xC2\xB7 EQ: %s",
                                          "Output: %s%s \xC2\xB7 %s %s \xC2\xB7 EQ: %s"),
                 fmt_s, ainfo.direct_hw ? TR(" (hw直通)", " (hw)") : "",
                 out_sr_s, g_usb_cfg.native_rate ? TR("原生", "Native") : TR("固定", "Fixed"), eq_s);
    } else {
        snprintf(line2, sizeof(line2), TR("输出链路: %s \xC2\xB7 %s \xC2\xB7 内置扬声器",
                                          "Output: %s \xC2\xB7 %s \xC2\xB7 Built-in Speaker"), fmt_s, out_sr_s);
    }

    if (ust.daemon_alive && ust.connected && ust.card_index >= 1) {
        if (ust.sw_vol_fallback) {
            snprintf(line3, sizeof(line3), TR("守护 PID %d \xC2\xB7 %s \xC2\xB7 card %d %.40s \xC2\xB7 软件音量",
                                              "Daemon PID %d \xC2\xB7 %s \xC2\xB7 card %d %.40s \xC2\xB7 SW Vol"),
                     ust.daemon_pid, (ust.eq_plugin_installed && ust.asound_hooked) ? TR("EQ已挂载", "EQ Ready") : TR("EQ未挂载", "No EQ"),
                     ust.card_index, ust.card_name[0] ? ust.card_name : "USB Audio");
        } else {
            snprintf(line3, sizeof(line3), TR("守护 PID %d \xC2\xB7 %s \xC2\xB7 card %d %.40s \xC2\xB7 %.1f dB",
                                              "Daemon PID %d \xC2\xB7 %s \xC2\xB7 card %d %.40s \xC2\xB7 %.1f dB"),
                     ust.daemon_pid, (ust.eq_plugin_installed && ust.asound_hooked) ? TR("EQ已挂载", "EQ Ready") : TR("EQ未挂载", "No EQ"),
                     ust.card_index, ust.card_name[0] ? ust.card_name : "USB Audio", ust.db_cur);
        }
    } else if (ust.daemon_alive) {
        snprintf(line3, sizeof(line3), TR("守护 PID %d \xC2\xB7 %s \xC2\xB7 等待插入 Type-C 音频设备",
                                          "Daemon PID %d \xC2\xB7 %s \xC2\xB7 Waiting for USB DAC"),
                 ust.daemon_pid, (ust.eq_plugin_installed && ust.asound_hooked) ? TR("EQ已挂载", "EQ Ready") : TR("EQ未挂载", "No EQ"));
    } else {
        snprintf(line3, sizeof(line3), "%s", TR("守护进程未运行 (按 A 立即启动 UsbAudio 后台服务)",
                                                "Daemon not running (Press A to launch UsbAudio)"));
    }

    draw_text(F_M, line1, S(48), S(80),  W - S(96), 0, ainfo.playing_valid ? ACCENT : GRAY);
    draw_text(F_S, line2, S(48), S(118), W - S(96), 0, ainfo.using_usb ? COL_BLUE : WHITE);
    draw_text(F_S, line3, S(48), S(150), W - S(96), 0, ust.daemon_alive ? GRAY : COL_ERR);

    const char *names[USB_OPT_COUNT] = {
        TR("USB DAC 硬件详情", "USB DAC Hardware Details"),
        TR("启用 USB 音频联动", "Enable USB Audio Link"),
        TR("高位深音频管线", "Hi-Res Audio Pipeline"),
        TR("USB 采样率策略", "USB Sample Rate Policy"),
        TR("热插拔自动响应", "Hotplug Auto Action"),
        TR("当前 USB EQ 开关", "Global USB EQ"),
        TR("当前 EQ 预设", "Active EQ Preset"),
        TR("暗夜模式自动切 EQ", "Dim Mode Auto EQ"),
        TR("USB EQ 开启时旁路内置 EQ", "Auto-Bypass Built-in EQ")
    };
    char vals[USB_OPT_COUNT][96];
    if (ust.daemon_alive && ust.connected && ust.card_index >= 1) {
        snprintf(vals[0], sizeof(vals[0]), TR("%.26s \xC2\xB7 查看位深与采样率 \xE2\x80\xBA", "%.26s \xC2\xB7 View Formats \xE2\x80\xBA"),
                 ust.card_name[0] ? ust.card_name : "USB DAC");
    } else {
        snprintf(vals[0], sizeof(vals[0]), "%s", TR("未接入外部 USB DAC", "No USB DAC Connected"));
    }
    snprintf(vals[1], sizeof(vals[1]), "%s", g_usb_cfg.enabled ? TR("开", "On") : TR("关", "Off"));
    snprintf(vals[2], sizeof(vals[2]), "%s", g_usb_cfg.hi_res_32bit ? TR("高位深直通 (32/24-bit)", "Hi-Res (32/24-bit)") : TR("标准 16-bit", "Standard 16-bit"));
    snprintf(vals[3], sizeof(vals[3]), "%s", g_usb_cfg.native_rate ? TR("原生自适应直通", "Native Adaptive") : TR("固定 48 kHz", "Fixed 48 kHz"));
    snprintf(vals[4], sizeof(vals[4]), "%s  \xE2\x80\xBA", usbaudio_link_hotplug_mode_label(g_usb_cfg.hotplug_mode));
    snprintf(vals[5], sizeof(vals[5]), "%s", ust.eq_enabled ? TR("开启", "On") : TR("直通关闭 (Bypass)", "Bypass"));
    snprintf(vals[6], sizeof(vals[6]), "%s  \xE2\x80\xBA", ust.active_preset_name[0] ? ust.active_preset_name : TR("平直原声 (Flat)", "Flat"));
    snprintf(vals[7], sizeof(vals[7]), "%s  \xE2\x80\xBA", usbaudio_link_dim_eq_label(g_usb_cfg.dim_eq_preset));
    snprintf(vals[8], sizeof(vals[8]), "%s", g_usb_cfg.auto_bypass_builtin_eq ? TR("自动旁路 (防叠加)", "Auto Bypass") : TR("允许双 EQ 叠加", "Allow Dual EQ"));

    int accent_flags[USB_OPT_COUNT] = {
        (ust.daemon_alive && ust.connected), g_usb_cfg.enabled, g_usb_cfg.hi_res_32bit,
        g_usb_cfg.native_rate, g_usb_cfg.hotplug_mode != USB_HOTPLUG_MODE_OFF,
        ust.eq_enabled, ust.active_preset_idx > 0, g_usb_cfg.dim_eq_preset != USB_DIM_EQ_NONE,
        g_usb_cfg.auto_bypass_builtin_eq
    };
    int fh_m = fonts[F_M] ? TTF_FontHeight(fonts[F_M]) : S(30);
    for (int i = 0; i < USB_OPT_COUNT; i++) {
        int ry = S(196) + i * S(58);
        int sel = (i == g_usb_sel);
        draw_card_box(S(28), ry, W - S(56), S(50), S(10), sel,
                      sel ? sr_ : cr, sel ? sg_ : cg, sel ? sb_ : cb, ar, ag, ab);
        draw_text(F_M, names[i], S(52), ry + (S(50) - fh_m) / 2, S(380), 0, sel ? WHITE : GRAY);
        draw_text(F_M, vals[i], W - S(52), ry + (S(50) - fh_m) / 2, S(500), 2,
                  sel ? WHITE : (accent_flags[i] ? ACCENT : DIM));
    }

    draw_footer(TR("上下 选择   A 弹出选择/开关   左右 快捷微调   B 返回",
                   "Up/Down Select   A Open/Toggle   Left/Right Step   B Back"));
    draw_title_header(TR("USB 音频联动设置", "USB Audio Link"), "");
    if (opt_popup_is_open()) opt_popup_draw();
}

void draw_usb_dac_detail(void) {
    int bgr, bgg, bgb, cr, cg, cb;
    theme_rgb(0, 12, 14, 20, &bgr, &bgg, &bgb);
    theme_rgb(1, 24, 28, 38, &cr, &cg, &cb);
    anim = 0;
    glow_target(pick_color(0x00DCFF));
    glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);

    if (!g_dac_detail.valid) {
        fill_round(S(28), S(120), W - S(56), S(120), S(14), cr, cg, cb, 255);
        draw_text(F_L, TR("未检测到外部 USB DAC 设备", "No External USB DAC Detected"), W / 2, S(162), W - S(96), 1, GRAY);
        draw_footer(TR("B 返回", "B Back"));
        draw_title_header(TR("USB DAC 硬件详情", "USB DAC Details"), "");
        return;
    }

    fill_round(S(28), S(72), W - S(56), S(168), S(14), cr, cg, cb, 255);
    char h1[160], h1r[64], h2[180], h3[180];
    snprintf(h1, sizeof(h1), TR("设备: %s", "Device: %s"), g_dac_detail.card_name[0] ? g_dac_detail.card_name : "USB Audio DAC");
    if (g_dac_detail.usbid[0]) snprintf(h1r, sizeof(h1r), "card %d \xC2\xB7 USB %s", g_dac_detail.card_index, g_dac_detail.usbid);
    else snprintf(h1r, sizeof(h1r), "card %d", g_dac_detail.card_index);
    if (g_dac_detail.sw_vol_fallback) {
        snprintf(h2, sizeof(h2), TR("音量控制: 软件音量降级 (无硬件混音器) \xC2\xB7 当前 %.1f dB",
                                    "Volume: Software Fallback \xC2\xB7 %.1f dB"), g_dac_detail.db_cur);
    } else {
        snprintf(h2, sizeof(h2), TR("硬件混音器: %s \xC2\xB7 当前 %.1f dB (%.1f ~ %.1f dB)",
                                    "HW Mixer: %s \xC2\xB7 %.1f dB (%.1f ~ %.1f dB)"),
                 g_dac_detail.mixer_name[0] ? g_dac_detail.mixer_name : "PCM",
                 g_dac_detail.db_cur, g_dac_detail.db_min, g_dac_detail.db_max);
    }
    if (g_dac_detail.hw_active) {
        char hw_sr[24];
        fmt_rate_khz(g_dac_detail.hw_rate, hw_sr, sizeof(hw_sr));
        snprintf(h3, sizeof(h3), TR("当前实时硬件链路 (hw_params): %s \xC2\xB7 %s \xC2\xB7 %d 声道",
                                    "Live hw_params: %s \xC2\xB7 %s \xC2\xB7 %dch"),
                 g_dac_detail.hw_format[0] ? g_dac_detail.hw_format : "--", hw_sr, g_dac_detail.hw_channels);
    } else {
        snprintf(h3, sizeof(h3), "%s", TR("当前实时硬件链路 (hw_params): 空闲 (未在播放)", "Live hw_params: Idle"));
    }

    draw_text(F_M, h1,  S(48), S(82),  S(660), 0, WHITE);
    draw_text(F_S, h1r, W - S(48), S(86), S(240), 2, ACCENT);
    draw_text(F_S, h2,  S(48), S(120), W - S(96), 0, GRAY);
    draw_text(F_S, h3,  S(48), S(150), W - S(96), 0, g_dac_detail.hw_active ? COL_BLUE : DIM);

    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    char all_sr[220];
    snprintf(all_sr, sizeof(all_sr), "%s", TR("支持采样率汇总: ", "Supported Rates: "));
    if (ust.num_supported_rates > 0) {
        for (int i = 0; i < ust.num_supported_rates; i++) {
            char tk[24];
            fmt_rate_khz(ust.supported_rates[i], tk, sizeof(tk));
            if (i > 0) strncat(all_sr, " / ", sizeof(all_sr) - strlen(all_sr) - 1);
            strncat(all_sr, tk, sizeof(all_sr) - strlen(all_sr) - 1);
        }
    } else {
        strncat(all_sr, TR("未上报", "N/A"), sizeof(all_sr) - strlen(all_sr) - 1);
    }
    draw_text(F_S, all_sr, S(48), S(180), W - S(96), 0, ACCENT);

    char hid_line[320];
    if (ust.hid_connected) {
        if (ust.hid_last_key[0]) {
            snprintf(hid_line, sizeof(hid_line),
                     TR("HID 按键: 已连接 (%s \xC2\xB7 %s) \xC2\xB7 最近: %s",
                        "HID Buttons: %s (%s) \xC2\xB7 Last: %s"),
                     ust.hid_name[0] ? ust.hid_name : "USB HID",
                     ust.hid_dev[0] ? ust.hid_dev : "event",
                     ust.hid_last_key);
        } else {
            snprintf(hid_line, sizeof(hid_line),
                     TR("HID 按键: 已连接 (%s \xC2\xB7 %s) \xC2\xB7 音量 / 1x暂停 2x下一曲 3x上一曲",
                        "HID Buttons: %s (%s) \xC2\xB7 Vol / 1xPlay 2xNext 3xPrev"),
                     ust.hid_name[0] ? ust.hid_name : "USB HID",
                     ust.hid_dev[0] ? ust.hid_dev : "event");
        }
    } else {
        snprintf(hid_line, sizeof(hid_line), "%s",
                 TR("HID 按键: 未检测到 USB HID 按键接口", "HID Buttons: None detected"));
    }
    draw_text(F_S, hid_line, S(48), S(208), W - S(96), 0, ust.hid_connected ? COL_BLUE : DIM);

    char sec[96];
    snprintf(sec, sizeof(sec), TR("支持的全部播放格式与采样率 (共 %d 组 Altset)", "Supported Playback Formats (%d Altsets)"),
             g_dac_detail.num_altsets);
    draw_text(F_S, sec, S(32), S(248), W - S(64), 0, GRAY);

    const int vis = 4;
    if (g_dac_detail.num_altsets == 0) {
        fill_round(S(28), S(278), W - S(56), S(80), S(12), cr, cg, cb, 255);
        draw_text(F_M, TR("未能从 /proc/asound/cardN/stream0 解析到 Altset 信息", "No Altset info in stream0"),
                  W / 2, S(304), W - S(96), 1, DIM);
    } else {
        for (int r = 0; r < vis; r++) {
            int idx = g_dac_detail_scroll + r;
            if (idx >= g_dac_detail.num_altsets) break;
            const UsbDacAltset *a = &g_dac_detail.altsets[idx];
            int cy = S(278) + r * S(106);
            fill_round(S(28), cy, W - S(56), S(98), S(12), cr, cg, cb, 255);
            char title[128], br_range[96] = "";
            int ch = (a->channels > 0) ? a->channels : 2;
            if (a->bit_depth > 0) {
                snprintf(title, sizeof(title), "Altset #%d  \xC2\xB7  %s (%d-bit)  \xC2\xB7  %dch",
                         a->altset_id, a->format[0] ? a->format : "PCM", a->bit_depth, ch);
            } else {
                snprintf(title, sizeof(title), "Altset #%d  \xC2\xB7  %s  \xC2\xB7  %dch",
                         a->altset_id, a->format[0] ? a->format : "PCM", ch);
            }
            if (a->bit_depth > 0 && a->num_rates > 0) {
                long lo_kbps = (long)a->rates[0] * a->bit_depth * ch / 1000;
                long hi_kbps = (long)a->rates[a->num_rates - 1] * a->bit_depth * ch / 1000;
                if (lo_kbps == hi_kbps) snprintf(br_range, sizeof(br_range), "PCM %ld kbps", hi_kbps);
                else snprintf(br_range, sizeof(br_range), "PCM %ld ~ %ld kbps", lo_kbps, hi_kbps);
            }
            char rates_line[220];
            snprintf(rates_line, sizeof(rates_line), "%s", TR("采样率: ", "Rates: "));
            for (int i = 0; i < a->num_rates; i++) {
                char tk[24];
                fmt_rate_khz(a->rates[i], tk, sizeof(tk));
                if (i > 0) strncat(rates_line, ", ", sizeof(rates_line) - strlen(rates_line) - 1);
                strncat(rates_line, tk, sizeof(rates_line) - strlen(rates_line) - 1);
            }
            draw_text(F_M, title, S(46), cy + S(12), S(560), 0, WHITE);
            draw_text(F_S, br_range, W - S(46), cy + S(16), S(320), 2, ACCENT);
            draw_text(F_S, rates_line, S(46), cy + S(56), W - S(96), 0, COL_BLUE);
        }
        draw_scrollbar(W - S(12), S(278), vis * S(106) - S(8), (float)g_dac_detail_scroll, vis, g_dac_detail.num_altsets);
    }
    draw_footer(TR("上下 滚动   A 刷新硬件状态   B 返回", "Up/Down Scroll   A Refresh   B Back"));
    draw_title_header(TR("USB DAC 硬件详情", "USB DAC Details"), "");
}

void open_usb_dac_detail(void) {
    usbaudio_link_poll(SDL_GetTicks(), 0, 1, NULL);
    if (usbaudio_link_get_dac_detail(&g_dac_detail) != 0) {
        ui_toast(TR("当前未接入外部 USB DAC", "No USB DAC connected"));
        return;
    }
    g_dac_detail_scroll = 0;
    scr = SCR_USB_DAC_DETAIL;
}

static void apply_usb_hotplug(int mode) {
    char msg[96];
    g_usb_cfg.hotplug_mode = mode;
    settings_save();
    snprintf(msg, sizeof(msg), TR("热插拔响应: %s", "Hotplug: %s"), usbaudio_link_hotplug_mode_label(mode));
    ui_toast(msg);
}

static void apply_usb_preset(int idx) {
    char msg[96];
    if (usbaudio_link_select_preset(idx) == 0) {
        snprintf(msg, sizeof(msg), TR("EQ 预设: %s", "EQ Preset: %s"), usbaudio_link_preset_name(idx));
        ui_toast(msg);
    }
}

static void apply_usb_dim_eq(int idx) {
    char msg[96];
    g_usb_cfg.dim_eq_preset = idx;
    settings_save();
    snprintf(msg, sizeof(msg), TR("暗夜自动切 EQ: %s", "Dim Auto EQ: %s"), usbaudio_link_dim_eq_label(idx));
    ui_toast(msg);
}

static void step_usb_audio_option(int opt, int d, int is_a_press) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    switch (opt) {
    case 0: open_usb_dac_detail(); break;
    case 1:
        g_usb_cfg.enabled = !g_usb_cfg.enabled;
        settings_save();
        apply_usb_audio_route(0);
        sync_builtin_eq_bypass();
        ui_toast(g_usb_cfg.enabled ? TR("USB 音频联动已开启", "USB Audio Link Enabled")
                                   : TR("USB 音频联动已关闭 (回退 48kHz S16)", "USB Audio Link Disabled"));
        break;
    case 2:
        g_usb_cfg.hi_res_32bit = !g_usb_cfg.hi_res_32bit;
        settings_save();
        if (g_usb_cfg.enabled && ust.connected) apply_usb_audio_route(0);
        ui_toast(g_usb_cfg.hi_res_32bit ? TR("高位深管线: 32/24-bit 原生直通", "Pipeline: Hi-Res 32/24-bit")
                                        : TR("高位深管线: 标准 16-bit", "Pipeline: Standard 16-bit"));
        break;
    case 3:
        g_usb_cfg.native_rate = !g_usb_cfg.native_rate;
        settings_save();
        if (g_usb_cfg.enabled && ust.connected) apply_usb_audio_route(0);
        ui_toast(g_usb_cfg.native_rate ? TR("采样率策略: 原生自适应直通", "Sample Rate: Native Adaptive")
                                       : TR("采样率策略: 固定 48 kHz", "Sample Rate: Fixed 48 kHz"));
        break;
    case 4:
        if (is_a_press) {
            const char *opts[USB_HOTPLUG_MODE_COUNT];
            for (int i = 0; i < USB_HOTPLUG_MODE_COUNT; i++) opts[i] = usbaudio_link_hotplug_mode_label(i);
            opt_popup_open(USBPOP_HOTPLUG, TR("热插拔自动响应", "Hotplug Auto Action"),
                           opts, USB_HOTPLUG_MODE_COUNT, g_usb_cfg.hotplug_mode);
        } else {
            apply_usb_hotplug((g_usb_cfg.hotplug_mode + d + USB_HOTPLUG_MODE_COUNT) % USB_HOTPLUG_MODE_COUNT);
        }
        break;
    case 5:
        if (!ust.eq_enabled && os_algo_meta(g_os_algo)->is_dsd) {
            ui_toast(TR("DoP DSD 模式不支持叠加 USB EQ（请先切回 PCM）",
                        "USB EQ blocked during DoP DSD (switch to PCM first)"));
            break;
        }
        if (usbaudio_link_set_eq_enabled(!ust.eq_enabled) == 0) {
            sync_builtin_eq_bypass();
            ui_toast(!ust.eq_enabled ? TR("USB 全局 EQ 已开启", "USB Global EQ On")
                                     : TR("USB 全局 EQ 已旁路", "USB Global EQ Bypassed"));
        }
        break;
    case 6: {
        int n = usbaudio_link_preset_count();
        if (n > 0) {
            if (is_a_press) {
                const char *opts[OPT_POPUP_MAX];
                int cnt = (n < OPT_POPUP_MAX) ? n : OPT_POPUP_MAX;
                for (int i = 0; i < cnt; i++) opts[i] = usbaudio_link_preset_name(i);
                opt_popup_open(USBPOP_PRESET, TR("选择 USB EQ 预设", "Select USB EQ Preset"),
                               opts, cnt, ust.active_preset_idx);
            } else {
                apply_usb_preset((ust.active_preset_idx + d + n) % n);
            }
        }
        break;
    }
    case 7:
        if (is_a_press) {
            const char *opts[USB_DIM_EQ_COUNT];
            for (int i = 0; i < USB_DIM_EQ_COUNT; i++) opts[i] = usbaudio_link_dim_eq_label(i);
            opt_popup_open(USBPOP_DIM_EQ, TR("暗夜模式自动切 EQ", "Dim Mode Auto EQ"),
                           opts, USB_DIM_EQ_COUNT, g_usb_cfg.dim_eq_preset);
        } else {
            apply_usb_dim_eq((g_usb_cfg.dim_eq_preset + d + USB_DIM_EQ_COUNT) % USB_DIM_EQ_COUNT);
        }
        break;
    case 8:
        g_usb_cfg.auto_bypass_builtin_eq = !g_usb_cfg.auto_bypass_builtin_eq;
        settings_save();
        sync_builtin_eq_bypass();
        ui_toast(g_usb_cfg.auto_bypass_builtin_eq
                 ? TR("已开启: USB EQ 运行时自动旁路内置 EQ", "Auto-bypass built-in EQ when USB EQ active")
                 : TR("已关闭: 允许两套 EQ 同时叠加", "Dual EQ stacking allowed"));
        break;
    }
}

void usb_audio_press(int bt) {
    if (opt_popup_is_open()) {
        int tag = opt_popup_tag();
        int chosen = -1;
        if (opt_popup_press(bt, &chosen) == 1 && chosen >= 0) {
            if (tag == USBPOP_HOTPLUG)     apply_usb_hotplug(chosen);
            else if (tag == USBPOP_PRESET) apply_usb_preset(chosen);
            else if (tag == USBPOP_DIM_EQ) apply_usb_dim_eq(chosen);
        }
        return;
    }
    switch (bt) {
    case BT_UP:   g_usb_sel = (g_usb_sel + USB_OPT_COUNT - 1) % USB_OPT_COUNT; break;
    case BT_DOWN: g_usb_sel = (g_usb_sel + 1) % USB_OPT_COUNT; break;
    case BT_LEFT:
        if (g_usb_sel > 0 && usbaudio_link_daemon_alive()) step_usb_audio_option(g_usb_sel, -1, 0);
        break;
    case BT_RIGHT:
        if (g_usb_sel > 0 && usbaudio_link_daemon_alive()) step_usb_audio_option(g_usb_sel, 1, 0);
        break;
    case BT_A:
        if (!usbaudio_link_daemon_alive()) {
            if (!g_usb_launching) {
                g_usb_launching = 1;
                g_usb_launch_enter_scr = 0;
                usbaudio_link_launch_daemon_async();
                ui_toast(TR("正在后台启动 UsbAudio 服务...", "Starting UsbAudio daemon..."));
            }
        } else {
            step_usb_audio_option(g_usb_sel, 1, 1);
        }
        break;
    case BT_B:
        scr = (g_usb_prev_scr == SCR_USB_AUDIO || g_usb_prev_scr == SCR_USB_DAC_DETAIL) ? SCR_GRID : g_usb_prev_scr;
        break;
    }
}

void usb_dac_detail_press(int bt) {
    int max_scroll = g_dac_detail.num_altsets > 4 ? g_dac_detail.num_altsets - 4 : 0;
    switch (bt) {
    case BT_UP:   if (g_dac_detail_scroll > 0) g_dac_detail_scroll--; break;
    case BT_DOWN: if (g_dac_detail_scroll < max_scroll) g_dac_detail_scroll++; break;
    case BT_A:
        usbaudio_link_poll(SDL_GetTicks(), 0, 1, NULL);
        if (usbaudio_link_get_dac_detail(&g_dac_detail) == 0) ui_toast(TR("已刷新 DAC 硬件状态", "DAC status refreshed"));
        else { ui_toast(TR("USB DAC 已断开", "USB DAC disconnected")); scr = SCR_USB_AUDIO; }
        break;
    case BT_B: scr = SCR_USB_AUDIO; break;
    }
}
