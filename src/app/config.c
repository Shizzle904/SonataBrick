#define _GNU_SOURCE
#include "../app_state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <unistd.h>

/* ============================ input & config state ============================ */
int bl_default = 128;

/* Joystick button indices (TrimUI Brick stock mapping). Override in buttons.ini. */
int jmap[BT_COUNT]  = { -1, -1, -1, -1, 1, 0, 3, 2, 4, 5, 6, 7, 8, -1, -1 };
int jsmap[BT_COUNT] = { -1, -1, -1, -1, 1, 0, 3, 2, 4, 5, 6, 7, 8, -1, -1 };   /* /dev/input/js0 button numbers */
static const char *bt_names[BT_COUNT] = {
    "UP", "DOWN", "LEFT", "RIGHT", "A", "B", "X", "Y", "L1", "R1", "SELECT", "START", "MENU", "L2", "R2"
};

Hotkey hks[HK_N];
int audio_log = 0;
int start_dim = 0;         /* 1 = START also enters Dim/Night mode; 0 = Shuffle/Album (SELECT or MENU toggles Dim) */
int toast_on  = 1;
int clock_12h = 0;
int vis_ms    = 33;        /* vis_ms: milliseconds per visualizer frame */
int axis_l2   = 2;         /* L2/R2 triggers are analog axes on the Brick */
int axis_r2   = 5;

static int bt_from_name(const char *n) {
    for (int i = 0; i < BT_COUNT; i++) if (!strcasecmp(n, bt_names[i])) return i;
    return -1;
}

static void parse_hk(Hotkey *h, const char *v) {      /* "MENU+R1" or "MENU+SELECT@800" (hold ms) */
    char b[64];
    snprintf(b, sizeof b, "%s", v);
    b[strcspn(b, "\r\n")] = 0;
    h->mask = 0; h->hold = 0; h->armed = h->fired = 0;
    char *at = strchr(b, '@');
    if (at) { *at = 0; h->hold = atoi(at + 1); }
    char *saveptr = NULL;
    for (char *t = strtok_r(b, "+ \t", &saveptr); t; t = strtok_r(NULL, "+ \t", &saveptr)) {
        int i = bt_from_name(t);
        if (i >= BT_A) h->mask |= 1u << i;
    }
}

void load_buttons(void) {
    int screen_ioctl = 1, screen_backlight = 0;
    int dim_brightness_cfg = 2, dim_overlay_alpha_cfg = 165, led_dim_scale_cfg = 15;
    int led_screen_off = 0;
    parse_hk(&hks[HK_PAUSE], "MENU+START");
    parse_hk(&hks[HK_NEXT],  "MENU+R1");
    parse_hk(&hks[HK_PREV],  "MENU+L1");
    FILE *f = fopen("buttons.ini", "r");
    if (!f) return;
    char line[300];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        *eq = 0;
        const char *val = eq + 1;
        int v = atoi(val);
        line[strcspn(line, " \t")] = 0;
        if (!strcasecmp(line, "screen_ioctl")) { screen_ioctl = v; continue; }
        if (!strcasecmp(line, "screen_backlight")) { screen_backlight = v; continue; }
        if (!strcasecmp(line, "dim_brightness")) { dim_brightness_cfg = v; continue; }
        if (!strcasecmp(line, "dim_overlay_alpha")) { dim_overlay_alpha_cfg = v; continue; }
        if (!strcasecmp(line, "led_dim_scale")) { led_dim_scale_cfg = v; continue; }
        if (!strcasecmp(line, "start_dim")) { start_dim = v != 0; continue; }
        if (!strcasecmp(line, "audio_log")) { audio_log = v; continue; }
        if (!strcasecmp(line, "led_screen_off")) { led_screen_off = v; continue; }
        if (!strcasecmp(line, "vis_sync_ms")) { engine_set_vis_sync(v); continue; }
        if (!strcasecmp(line, "vis_ms")) { vis_ms = v < 16 ? 16 : v > 200 ? 200 : v; continue; }
        if (!strcasecmp(line, "clock_12h")) { clock_12h = v; continue; }
        if (!strncasecmp(line, "js_", 3)) { int i = bt_from_name(line + 3); if (i >= BT_A) jsmap[i] = v; continue; }
        if (!strcasecmp(line, "hk_pause")) { parse_hk(&hks[HK_PAUSE], val); continue; }
        if (!strcasecmp(line, "hk_next"))  { parse_hk(&hks[HK_NEXT], val);  continue; }
        if (!strcasecmp(line, "hk_prev"))  { parse_hk(&hks[HK_PREV], val);  continue; }
        if (!strcasecmp(line, "toast"))    { toast_on = v; continue; }
        if (!strcasecmp(line, "axis_l2"))  { axis_l2 = v; continue; }
        if (!strcasecmp(line, "axis_r2"))  { axis_r2 = v; continue; }
        if (!strcasecmp(line, "brightness")) { bl_default = v; continue; }
        int i = bt_from_name(line);
        if (i >= BT_A) jmap[i] = v;
    }
    fclose(f);
    platform_set_display_opts(screen_ioctl, screen_backlight, bl_default);
    platform_set_dim_opts(dim_brightness_cfg, dim_overlay_alpha_cfg, led_dim_scale_cfg);
    platform_led_set_screen_off_dark(led_screen_off);
}

/* ============================ settings.cfg ============================ */
void settings_save(void) {
    FILE *f = fopen("settings.cfg.tmp", "w");
    if (!f) return;
    fprintf(f, "theme=%s\nvis=%d\nled=%d\nled_mode=%d\nlang=%s\nkeep_awake=%d\neco_mode=%d\ncpu_uv_mode=%d\ncpu_mode=%d\n",
            themes[theme_cur].name, vis_mode, platform_led_get_mode() != LED_MODE_OFF ? 1 : 0,
            (int)platform_led_get_mode(), g_ui_lang == LANG_ZH ? "zh" : "en",
            g_keep_awake_cfg, (int)platform_eco_get_mode(), (int)platform_cpu_uv_get_mode(), (int)platform_cpu_get_mode());
    fprintf(f, "usb_link_enabled=%d\nusb_hi_res_32bit=%d\nusb_native_rate=%d\nusb_hotplug_mode=%d\nusb_dim_eq_preset=%d\nusb_bypass_builtin_eq=%d\nos_out_mode=%d\nos_filter=%d\nos_mult=%d\nos_dsd_mode=%d\nos_headroom=%d\nbt_gain=%d\nreplaygain=%d\nsort_mode=%d\nlrc_view=%d\neq=",
            g_usb_cfg.enabled, g_usb_cfg.hi_res_32bit, g_usb_cfg.native_rate,
            g_usb_cfg.hotplug_mode, g_usb_cfg.dim_eq_preset, g_usb_cfg.auto_bypass_builtin_eq,
            (int)g_os_out_mode, (int)g_os_filter, (int)g_os_mult, (int)g_os_dsd_mode, g_os_headroom,
            g_bt_gain_mode,
            (int)engine_get_replaygain_mode(), (int)browse_get_sort(), g_lrc_view);
    for (int k = 0; k < 10; k++) fprintf(f, "%d%s", (int)lroundf(engine_eq_get(k)), k < 9 ? "," : "\n");
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    rename("settings.cfg.tmp", "settings.cfg");
}

void settings_load(void) {
    FILE *f = fopen("settings.cfg", "r");
    if (!f) return;
    char line[128];
    int has_led_mode = 0;
    int has_os_v2 = 0;
    int legacy_os_algo = -1;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "vis=", 4)) vis_mode = atoi(line + 4) & 3;
        else if (!strncmp(line, "led_mode=", 9)) {
            int m = atoi(line + 9);
            if (m >= 0 && m < LED_MODE_COUNT) { platform_led_set_mode((LedMode)m); has_led_mode = 1; }
        }
        else if (!strncmp(line, "led=", 4)) {
            if (!has_led_mode) platform_led_set_mode(atoi(line + 4) ? LED_MODE_VU : LED_MODE_OFF);
        }
        else if (!strncmp(line, "lang=", 5)) {
            g_ui_lang = (!strcasecmp(line + 5, "en")) ? LANG_EN : LANG_ZH;
        }
        else if (!strncmp(line, "keep_awake=", 11)) g_keep_awake_cfg = atoi(line + 11) != 0;
        else if (!strncmp(line, "eco_mode=", 9)) {
            int m = atoi(line + 9);
            if (m >= 0 && m < ECO_MODE_COUNT) platform_eco_set_mode((EcoMode)m);
        }
        else if (!strncmp(line, "cpu_uv_mode=", 12)) {
            int m = atoi(line + 12);
            if (m >= 0 && m < CPU_UV_COUNT) platform_cpu_uv_set_mode((CpuUvMode)m);
        }
        else if (!strncmp(line, "cpu_mode=", 9)) {
            int m = atoi(line + 9);
            if (m >= 0 && m < CPU_MODE_COUNT) platform_cpu_set_mode((CpuMode)m);
        }
        else if (!strncmp(line, "usb_link_enabled=", 17)) g_usb_cfg.enabled = atoi(line + 17) != 0;
        else if (!strncmp(line, "usb_hi_res_32bit=", 17)) g_usb_cfg.hi_res_32bit = atoi(line + 17) != 0;
        else if (!strncmp(line, "usb_native_rate=", 16))  g_usb_cfg.native_rate = atoi(line + 16) != 0;
        else if (!strncmp(line, "usb_hotplug_mode=", 17)) {
            int m = atoi(line + 17);
            if (m >= 0 && m < USB_HOTPLUG_MODE_COUNT) g_usb_cfg.hotplug_mode = m;
        }
        else if (!strncmp(line, "usb_dim_eq_preset=", 18)) {
            int m = atoi(line + 18);
            if (m >= 0 && m < USB_DIM_EQ_COUNT) g_usb_cfg.dim_eq_preset = m;
        }
        else if (!strncmp(line, "usb_bypass_builtin_eq=", 22)) g_usb_cfg.auto_bypass_builtin_eq = atoi(line + 22) != 0;
        else if (!strncmp(line, "os_out_mode=", 12)) {
            int m = atoi(line + 12);
            if (m >= 0 && m < OS_OUT_COUNT) { g_os_out_mode = (OsOutMode)m; has_os_v2 = 1; }
        }
        else if (!strncmp(line, "os_filter=", 10)) {
            int m = atoi(line + 10);
            if (m >= 0 && m < OS_FLT_COUNT) { g_os_filter = (OsFilter)m; has_os_v2 = 1; }
        }
        else if (!strncmp(line, "os_algo=", 8)) {
            legacy_os_algo = atoi(line + 8);
        }
        else if (!strncmp(line, "os_mult=", 8)) {
            int m = atoi(line + 8);
            if (m >= 0 && m < OS_MULT_COUNT) g_os_mult = (OsMult)m;
        }
        else if (!strncmp(line, "os_dsd_mode=", 12)) {
            int m = atoi(line + 12);
            if (m >= 0 && m < OS_DSD_MODE_COUNT) g_os_dsd_mode = (OsDsdMode)m;
        }
        else if (!strncmp(line, "os_headroom=", 12)) {
            int m = atoi(line + 12);
            if (m >= 0 && m < OS_HR_COUNT) g_os_headroom = m;
        }
        else if (!strncmp(line, "bt_gain=", 8)) {
            int m = atoi(line + 8);
            if (m < 0) m = 0;
            if (m > 3) m = 3;
            g_bt_gain_mode = m;
        }
        else if (!strncmp(line, "replaygain=", 11)) {
            int m = atoi(line + 11);
            if (m >= 0 && m < RG_COUNT) engine_set_replaygain_mode((ReplayGainMode)m);
        }
        else if (!strncmp(line, "sort_mode=", 10)) {
            int m = atoi(line + 10);
            if (m >= 0 && m < SORT_MODE_COUNT) browse_set_sort((BrowseSortMode)m);
        }
        else if (!strncmp(line, "lrc_view=", 9)) g_lrc_view = atoi(line + 9) != 0;
        else if (!strncmp(line, "eq=", 3)) {
            char *p = line + 3;
            for (int k = 0; k < 10 && *p; k++) {
                engine_eq_set(k, (float)atoi(p));
                char *c = strchr(p, ',');
                if (!c) break;
                p = c + 1;
            }
        }
        else if (!strncmp(line, "theme=", 6)) {
            const char *tn = theme_alias(line + 6);
            for (int i = 0; i < nthemes; i++) if (!strcasecmp(themes[i].name, tn)) theme_cur = i;
        }
    }
    fclose(f);
    if (!has_os_v2 && legacy_os_algo >= 0) {
        os_migrate_legacy_algo(legacy_os_algo, &g_os_out_mode, &g_os_filter);
    }
    g_os_filter = os_normalize_filter_for_out(g_os_filter, g_os_out_mode);
}

/* ============================ resume.cfg ============================ */
void resume_save(void) {
    if (!sn.valid || sn.ended || sn.song < 0 || sn.song >= g_nsongs) return;
    FILE *f = fopen("resume.cfg.tmp", "w");
    if (!f) return;
    double pos = sn.dur > 0 && sn.elapsed > sn.dur - 3.0 ? 0.0 : sn.elapsed;      /* nearly finished: start that song over */
    fprintf(f, "kind=%d\nshuffle=%d\nrepeat=%d\npos=%.1f\npath=%s\nplaylist=%s\nfolder=%s\n",
            q_kind ? q_kind : 1, sn.shuffle, sn.repeat, pos, g_songs[sn.song].path,
            (q_kind == 4) ? q_pl_name : "",
            (q_kind == 5) ? q_folder_dir : "");
    fflush(f);
    fsync(fileno(f));
    fclose(f);
    rename("resume.cfg.tmp", "resume.cfg");
}

void resume_load(void) {
    FILE *f = fopen("resume.cfg", "r");
    if (!f) return;
    char line[600];
    int got = 0;
    rs_pl_name[0] = '\0';
    rs_folder_dir[0] = '\0';
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "kind=", 5)) rs_kind = atoi(line + 5);
        else if (!strncmp(line, "shuffle=", 8)) rs_shuffle = atoi(line + 8);
        else if (!strncmp(line, "repeat=", 7)) rs_repeat = atoi(line + 7);
        else if (!strncmp(line, "pos=", 4)) rs_pos = atof(line + 4);
        else if (!strncmp(line, "playlist=", 9)) snprintf(rs_pl_name, sizeof rs_pl_name, "%s", line + 9);
        else if (!strncmp(line, "folder=", 7)) snprintf(rs_folder_dir, sizeof rs_folder_dir, "%s", line + 7);
        else if (!strncmp(line, "path=", 5)) { snprintf(rs_path, sizeof rs_path, "%s", line + 5); got = 1; }
    }
    fclose(f);
    rs_valid = got;
}

void resume_tick(void) {                       /* save on song/pause changes, and every 45s while playing to reduce flash wear */
    static Uint32 last_ms;
    static int last_song = -1, last_paused = -1;
    static double last_pos = -100;
    if (!sn.valid) return;
    Uint32 now = SDL_GetTicks();
    int forced = sn.song != last_song || sn.paused != last_paused;
    if (!forced && (now - last_ms < 45000u || fabs(sn.elapsed - last_pos) < 1.0)) return;
    last_ms = now;
    last_song = sn.song;
    last_paused = sn.paused;
    last_pos = sn.elapsed;
    resume_save();
}
