#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "platform_internal.h"
#include "i18n.h"
#include "sysfs_util.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ============================ RGB LED Sync & Stereo VU ============================ */
static const char *LED_ZONES[4]     = { "m", "f1", "f2", "lr" };
static const char *LED_ALL_ZONES[6] = { "m", "f1", "f2", "lr", "l", "r" };
static const char *LED_SCALES[3]    = { "max_scale", "max_scale_f1f2", "max_scale_lr" };
static char    led_saved_hex[4][16];
static int     led_saved_fx[4];
static int     led_saved_scale[3] = { -1, -1, -1 };
static int     led_saved_anim_en = -1;
static int     led_saved_valid = 0;
static LedMode led_cfg_mode = LED_MODE_VU;
static int     led_screen_off_dark = 0;
static int     led_hw_state = 0; /* 0 = stock, 1 = active frame/sync, 2 = forced off */
static int     led_has_frame = -1;
static int     led_frame_fd = -1;
static char    led_last_frame[256] = "";
static Uint32  led_last_ms = 0;
static Uint32  led_last_drift_ms = 0;
static Uint32  led_json_ms = 0;
static int     led_stock_on = 1;

void platform_led_close_frame_fd(void) {
    if (led_frame_fd >= 0) {
        close(led_frame_fd);
        led_frame_fd = -1;
    }
}

static void led_frame_write(const char *frame) {
    if (led_frame_fd < 0) {
        led_frame_fd = open("/sys/class/led_anim/frame_hex", O_WRONLY | O_CLOEXEC);
    }
    if (led_frame_fd >= 0) {
        size_t len = strlen(frame);
        if (pwrite(led_frame_fd, frame, len, 0) < 0) {
            close(led_frame_fd);
            led_frame_fd = -1;
        } else {
            return;
        }
    }
    sysfs_write_str("/sys/class/led_anim/frame_hex", frame);
}

static void led_zone(int z, const char *hex, int fx) {
    char p[96], v[16];
    if (hex) {
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_rgb_hex_%s", LED_ZONES[z]);
        sysfs_write_str(p, hex);
    }
    snprintf(p, sizeof(p), "/sys/class/led_anim/effect_%s", LED_ZONES[z]);
    snprintf(v, sizeof(v), "%d", fx);
    sysfs_write_str(p, v);
}

static void led_disable_effects(void) {
    sysfs_write_str("/sys/class/led_anim/anim_frames_enable", "0");
    sysfs_write_str("/sys/class/led_anim/effect_enable", "0");
    sysfs_write_str("/sys/class/led_anim/enable", "1");
    for (int z = 0; z < 6; z++) {
        char p[96];
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_%s", LED_ALL_ZONES[z]);
        sysfs_write_str(p, "0");
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_cycles_%s", LED_ALL_ZONES[z]);
        sysfs_write_str(p, "0");
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_duration_%s", LED_ALL_ZONES[z]);
        sysfs_write_str(p, "0");
    }
}

static void led_ensure_scales(void) {
    for (int i = 0; i < 3; i++) {
        char p[96], t[16] = "";
        snprintf(p, sizeof(p), "/sys/class/led_anim/%s", LED_SCALES[i]);
        if (sysfs_read_str(p, t, sizeof(t))) {
            int v = atoi(t);
            if (v <= 0) sysfs_write_str(p, "128");
        }
    }
}

static void led_write_all_off(void) {
    led_disable_effects();
    if (led_has_frame > 0) {
        static const char *OFF_FRAME =
            "000000 000000 000000 000000 000000 000000 000000 000000 "
            "000000 000000 000000 000000 000000 000000 000000 000000 "
            "000000 000000 000000 000000 000000 000000 000000 ";
        sysfs_write_str("/sys/class/led_anim/frame_hex", OFF_FRAME);
    } else {
        for (int z = 0; z < 4; z++) led_zone(z, "000000", 0);
    }
}

static int led_read_stock_switch(void) {
    static time_t last_mtime = 0;
    static off_t  last_size = -1;
    static int    cached_val = 1;
    struct stat st;
    if (stat("/mnt/UDISK/system.json", &st) != 0) return 1;
    if (last_size >= 0 && st.st_mtime == last_mtime && st.st_size == last_size) {
        return cached_val;
    }
    FILE *f = fopen("/mnt/UDISK/system.json", "r");
    if (!f) return cached_val;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    last_mtime = st.st_mtime;
    last_size = st.st_size;
    char *p = strstr(buf, "\"ledswitch\"");
    if (!p) { cached_val = 1; return 1; }
    p = strchr(p, ':');
    cached_val = p ? (atoi(p + 1) != 0) : 1;
    return cached_val;
}

void platform_led_init(void) {
    char anim_buf[16] = "";
    led_has_frame = (access("/sys/class/led_anim/frame_hex", W_OK) == 0) ? 1 : 0;
    for (int z = 0; z < 4; z++) {
        char p[96], t[16] = "";
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_rgb_hex_%s", LED_ZONES[z]);
        if (!sysfs_read_str(p, led_saved_hex[z], sizeof(led_saved_hex[z]))) {
            snprintf(led_saved_hex[z], sizeof(led_saved_hex[z]), "FFFFFF");
        }
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_%s", LED_ZONES[z]);
        led_saved_fx[z] = sysfs_read_str(p, t, sizeof(t)) ? atoi(t) : 4;
    }
    for (int i = 0; i < 3; i++) {
        char p[96], t[16] = "";
        snprintf(p, sizeof(p), "/sys/class/led_anim/%s", LED_SCALES[i]);
        led_saved_scale[i] = sysfs_read_str(p, t, sizeof(t)) ? atoi(t) : -1;
    }
    led_saved_anim_en = sysfs_read_str("/sys/class/led_anim/anim_frames_enable", anim_buf, sizeof(anim_buf))
                            ? atoi(anim_buf) : -1;
    led_saved_valid = 1;
    led_hw_state = 0;
    led_last_frame[0] = '\0';
}

void platform_led_shutdown(void) {
    if (!led_saved_valid) return;
    if (led_hw_state != 0) {
        for (int i = 0; i < 3; i++) {
            if (led_saved_scale[i] >= 0) {
                char p[96], v[16];
                snprintf(p, sizeof(p), "/sys/class/led_anim/%s", LED_SCALES[i]);
                snprintf(v, sizeof(v), "%d", led_saved_scale[i]);
                sysfs_write_str(p, v);
            }
        }
        if (led_saved_anim_en >= 0) {
            char v[16];
            snprintf(v, sizeof(v), "%d", led_saved_anim_en);
            sysfs_write_str("/sys/class/led_anim/anim_frames_enable", v);
        }
        sysfs_write_str("/sys/class/led_anim/effect_enable", "1");
        for (int z = 0; z < 4; z++) {
            led_zone(z, led_saved_hex[z], led_saved_fx[z]);
        }
        led_hw_state = 0;
        led_last_frame[0] = '\0';
    }
}

void platform_led_set_mode(LedMode mode) {
    if ((int)mode < 0 || mode >= LED_MODE_COUNT) mode = LED_MODE_VU;
    if (mode == led_cfg_mode) return;
    led_cfg_mode = mode;
    led_last_frame[0] = '\0';
    led_last_ms = 0;
    if (led_cfg_mode == LED_MODE_OFF && g_in_foreground && led_saved_valid) {
        led_hw_state = 2;
        led_write_all_off();
    }
}

LedMode platform_led_get_mode(void) { return led_cfg_mode; }

const char *platform_led_mode_label(LedMode mode) {
    switch (mode) {
    case LED_MODE_OFF:    return TR("关闭", "Off");
    case LED_MODE_STATIC: return TR("静态跟随", "Static");
    case LED_MODE_VU:     return TR("音频律动", "Audio VU");
    default:              return TR("音频律动", "Audio VU");
    }
}

void platform_led_set_screen_off_dark(int dark_on_screen_off) {
    led_screen_off_dark = (dark_on_screen_off != 0);
}

static void fmt_scaled_rgb(SDL_Color base, float scale, int dim_clamp, char out[8]) {
    int r = (int)((float)base.r * scale + 0.5f);
    int g = (int)((float)base.g * scale + 0.5f);
    int b = (int)((float)base.b * scale + 0.5f);
    if (dim_clamp) {
        if (r > 38) r = 38;
        if (g > 38) g = 38;
        if (b > 38) b = 38;
        if (r == 0 && g == 0 && b == 0 && (base.r | base.g | base.b)) {
            if (base.r >= base.g && base.r >= base.b) r = 2;
            else if (base.g >= base.r && base.g >= base.b) g = 2;
            else b = 2;
        }
    }
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    snprintf(out, 8, "%02X%02X%02X", r, g, b);
}

void platform_led_update(SDL_Color accent, float vu_l, float vu_r, int playing,
                         int low_power_dim, int bat_pct, int charging, int in_bg) {
    if (led_has_frame < 0) platform_led_init();
    Uint32 now = SDL_GetTicks();

    int low_bat = (bat_pct >= 0 && bat_pct <= 10 && !charging);
    if (in_bg || low_bat) {
        if (led_hw_state != 0) platform_led_shutdown();
        return;
    }

    int want_off = (led_cfg_mode == LED_MODE_OFF) ||
                   (g_screen_off && (led_screen_off_dark || platform_eco_is_extreme()));
    if (want_off) {
        if (led_hw_state != 2) {
            led_hw_state = 2;
            led_write_all_off();
        }
        return;
    }

    if (!led_json_ms || (now - led_json_ms) >= 5000u) {
        led_json_ms = now | 1u;
        led_stock_on = led_read_stock_switch();
    }
    if (!led_stock_on) {
        if (led_hw_state != 0) platform_led_shutdown();
        return;
    }

    if (led_hw_state != 1) {
        led_hw_state = 1;
        led_last_frame[0] = '\0';
        led_ensure_scales();
        if (led_has_frame > 0) led_disable_effects();
    }

    Uint32 min_interval = (led_cfg_mode == LED_MODE_STATIC || (low_power_dim && !playing)) ? 120u : 40u;
    if (led_last_ms && (now - led_last_ms) < min_interval) return;
    led_last_ms = now;

    if (vu_l < 0.0f) vu_l = 0.0f; else if (vu_l > 1.0f) vu_l = 1.0f;
    if (vu_r < 0.0f) vu_r = 0.0f; else if (vu_r > 1.0f) vu_r = 1.0f;

    float sl, sr, sm;
    if (led_cfg_mode == LED_MODE_STATIC) {
        sl = sr = sm = 1.0f;
    } else if (playing) {
        /* Perceptual gamma curve (vu^2) gives a wide, punchy brightness swing on Brick RGB LEDs */
        float gl = vu_l * vu_l;
        float gr = vu_r * vu_r;
        sl = 0.05f + 0.95f * gl;
        sr = 0.05f + 0.95f * gr;
        sm = 0.5f * (sl + sr);
    } else {
        sl = sr = sm = 0.22f;
    }

    if (low_power_dim) {
        float k = (float)led_dim_scale / 100.0f;
        sl *= k; sr *= k; sm *= k;
    }

    char hl[8], hr[8], hm[8], hml[8], hmr[8];
    fmt_scaled_rgb(accent, sl, low_power_dim, hl);
    fmt_scaled_rgb(accent, sr, low_power_dim, hr);
    fmt_scaled_rgb(accent, sm, low_power_dim, hm);
    fmt_scaled_rgb(accent, sl * 0.7f + sr * 0.3f, low_power_dim, hml);
    fmt_scaled_rgb(accent, sr * 0.7f + sl * 0.3f, low_power_dim, hmr);

    if (led_has_frame > 0) {
        if (!led_last_drift_ms || (now - led_last_drift_ms) >= 2000u) {
            led_last_drift_ms = now;
            char fx_en[8] = "", anim_en[8] = "", led_en[8] = "";
            int drifted = 0;
            if (sysfs_read_str("/sys/class/led_anim/effect_enable", fx_en, sizeof(fx_en)) && fx_en[0] != '0') drifted = 1;
            if (sysfs_read_str("/sys/class/led_anim/anim_frames_enable", anim_en, sizeof(anim_en)) && anim_en[0] != '0') drifted = 1;
            if (sysfs_read_str("/sys/class/led_anim/enable", led_en, sizeof(led_en)) && led_en[0] != '1') drifted = 1;
            if (drifted) {
                led_ensure_scales();
                led_disable_effects();
                led_last_frame[0] = '\0';
            }
        }
        char frame[256];
        snprintf(frame, sizeof(frame),
                 "%s %s %s %s %s %s %s %s %s %s %s %s %s %s %s %s %s %s %s %s %s %s %s ",
                 hl, hl, hl, hml, hmr, hr, hr, hr,
                 hr, hl, hl, hl, hr, hr,
                 hm, hm, hm, hm, hm, hm, hm, hm, hm);
        if (strcmp(frame, led_last_frame) != 0) {
            snprintf(led_last_frame, sizeof(led_last_frame), "%s", frame);
            led_frame_write(frame);
        }
    } else {
        char key[32];
        snprintf(key, sizeof(key), "%s|%s|%s", hm, hl, hr);
        if (strcmp(key, led_last_frame) != 0) {
            snprintf(led_last_frame, sizeof(led_last_frame), "%s", key);
            led_zone(0, hm, 4);
            led_zone(1, hl, 4);
            led_zone(2, hr, 4);
            led_zone(3, hm, 4);
        }
    }
}
