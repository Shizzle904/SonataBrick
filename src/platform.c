#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "platform.h"
#include "i18n.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/input.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define STOPPED_PIDS_FILE "/tmp/vibe_stopped_pids"
#define STAY_AWAKE_FILE   "/tmp/stay_awake"
#define STAY_ALIVE_FILE   "/tmp/stay_alive"
#define KEEP_AWAKE_MARKER "/tmp/vibe_keep_awake"

static int sysread(const char *path, char *out, size_t n) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    if (!fgets(out, (int)n, f)) out[0] = '\0';
    fclose(f);
    out[strcspn(out, " \r\n")] = '\0';
    return 1;
}

/* ============================ System Daemon Pause / Resume ============================ */
static pid_t g_stopped_pids[32];
static int   g_stopped_n = 0;
static int   g_daemons_paused = 0;

static void system_daemons_pause(void) {
    if (g_daemons_paused) return;
    g_stopped_n = 0;
    DIR *dir = opendir("/proc");
    if (dir) {
        pid_t self = getpid();
        struct dirent *de;
        while ((de = readdir(dir)) != NULL) {
            if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
            pid_t pid = (pid_t)atoi(de->d_name);
            if (pid <= 1 || pid == self) continue;
            char path[64];
            snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
            FILE *f = fopen(path, "r");
            if (!f) continue;
            char cmd[512];
            size_t nr = fread(cmd, 1, sizeof(cmd) - 1, f);
            fclose(f);
            if (nr == 0) continue;
            for (size_t i = 0; i < nr; i++) {
                if (cmd[i] == '\0') cmd[i] = ' ';
            }
            cmd[nr] = '\0';
            if (strstr(cmd, "led_daemon.sh") != NULL || strstr(cmd, "cpumax_boot.sh") != NULL) {
                if (kill(pid, SIGSTOP) == 0 && g_stopped_n < 32) {
                    g_stopped_pids[g_stopped_n++] = pid;
                }
            }
        }
        closedir(dir);
    }
    FILE *f = fopen(STOPPED_PIDS_FILE, "w");
    if (f) {
        for (int i = 0; i < g_stopped_n; i++) {
            fprintf(f, "%d\n", (int)g_stopped_pids[i]);
        }
        fclose(f);
    }
    g_daemons_paused = 1;
}

static void system_daemons_resume(void) {
    if (!g_daemons_paused) return;
    for (int i = 0; i < g_stopped_n; i++) {
        if (g_stopped_pids[i] > 1) {
            kill(g_stopped_pids[i], SIGCONT);
        }
    }
    g_stopped_n = 0;
    unlink(STOPPED_PIDS_FILE);
    g_daemons_paused = 0;
}

/* ============================ Backlight & Display ============================ */
static int  bl_saved = -1;
static int  bl_default = 128;
static int  bl_via_ioctl = 0;
static int  g_in_foreground = 0;

/* screen_blank MUST NEVER be used: writing /sys/class/graphics/fb0/blank hides Stock OS overlays. */
static int screen_ioctl = 1;
static int screen_backlight = 0;
static int g_screen_off = 0;
static int g_dim_mode = 0;
static int dim_brightness = 2;
static int dim_overlay_alpha = 165;
static int led_dim_scale = 15;

static char bl_sysfs_path[160] = "";
static int  bl_sysfs_probed = 0;

static const char *bl_get_sysfs_path(void) {
    if (!bl_sysfs_probed) {
        bl_sysfs_probed = 1;
        glob_t g;
        if (glob("/sys/class/backlight/*/brightness", 0, NULL, &g) == 0) {
            if (g.gl_pathc > 0) {
                snprintf(bl_sysfs_path, sizeof(bl_sysfs_path), "%s", g.gl_pathv[0]);
            }
            globfree(&g);
        }
    }
    return bl_sysfs_path[0] ? bl_sysfs_path : NULL;
}

static int bl_read(void) {
    int v = -1;
    const char *bp = bl_get_sysfs_path();
    if (bp) {
        FILE *f = fopen(bp, "r");
        if (f) {
            if (fscanf(f, "%d", &v) != 1) v = -1;
            fclose(f);
        }
        return v;
    }
    FILE *f = fopen("/sys/class/disp/disp/attr/lcdbl", "r");
    if (f) {
        char b[256];
        size_t n = fread(b, 1, sizeof(b) - 1, f);
        b[n] = '\0';
        fclose(f);
        char *p = b, *end = NULL;
        long last = -1;
        while (*p) {
            long x = strtol(p, &end, 10);
            if (end != p) { last = x; p = end; }
            else p++;
        }
        if (last > 0 && last <= 255) v = (int)last;
    }
    return v;
}

static void bl_write(int v) {
    const char *bp = bl_get_sysfs_path();
    if (bp) {
        FILE *f = fopen(bp, "w");
        if (f) { fprintf(f, "%d", v); fclose(f); }
        return;
    }
    FILE *f = fopen("/sys/class/disp/disp/attr/lcdbl", "w");
    if (f) { fprintf(f, "lcd0 1 %d", v); fclose(f); }
}

static void disp_backlight(int on) { /* DISP_LCD_BACKLIGHT_ENABLE=0x104, DISABLE=0x105 */
    int fd = open("/dev/disp", O_RDWR | O_CLOEXEC);
    if (fd < 0) return;
    unsigned long args[4] = { 0, 0, 0, 0 };
    if (ioctl(fd, on ? 0x104UL : 0x105UL, args)) {}
    close(fd);
}

static int disp_get_brightness(void) { /* DISP_LCD_GET_BRIGHTNESS=0x103 */
    int fd = open("/dev/disp", O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    unsigned long args[4] = { 0, 0, 0, 0 };
    int v = ioctl(fd, 0x103UL, args);
    close(fd);
    return v;
}

static int disp_set_brightness(int v) { /* DISP_LCD_SET_BRIGHTNESS=0x102 */
    int fd = open("/dev/disp", O_RDWR);
    if (fd < 0) return -1;
    unsigned long args[4] = { 0, (unsigned long)v, 0, 0 };
    int r = ioctl(fd, 0x102UL, args);
    close(fd);
    return r;
}

static void panel_power(int on) {
    if (screen_backlight) disp_backlight(on);
}

void platform_set_display_opts(int use_ioctl, int use_backlight, int default_bl,
                               const char *off_cmd, const char *on_cmd) {
    (void)off_cmd;
    (void)on_cmd;
    screen_ioctl = use_ioctl != 0;
    screen_backlight = use_backlight != 0;
    if (default_bl > 0 && default_bl <= 255) bl_default = default_bl;
}

void platform_set_dim_opts(int dim_bl, int overlay_alpha, int led_dim_pct) {
    if (dim_bl >= 1 && dim_bl <= 40) dim_brightness = dim_bl;
    if (overlay_alpha >= 0 && overlay_alpha <= 235) dim_overlay_alpha = overlay_alpha;
    if (led_dim_pct >= 5 && led_dim_pct <= 40) led_dim_scale = led_dim_pct;
}

int platform_disp_get_brightness(void) {
    int v = screen_ioctl ? disp_get_brightness() : -1;
    if (v >= 0 && v <= 255) return v;
    return bl_read();
}

void platform_disp_set_brightness(int v) {
    if (v < 0) v = 0;
    if (v > 255) v = 255;
    if (screen_ioctl && disp_set_brightness(v) >= 0) return;
    bl_write(v);
}

static void capture_saved_brightness(void) {
    if (bl_saved > 0) return;
    int dv = screen_ioctl ? disp_get_brightness() : -1;
    bl_via_ioctl = (dv >= 0 && dv <= 255);
    if (bl_via_ioctl) {
        bl_saved = (dv > 0) ? dv : bl_default;
    } else {
        int v = bl_read();
        bl_saved = (v > 0) ? v : bl_default;
    }
}

static void eco_apply_screen_off(void);
static void eco_restore_screen_on(void);

void platform_screen_off(SDL_Renderer *ren) {
    if (g_screen_off) return;
    if (!g_dim_mode) capture_saved_brightness();
    g_screen_off = 1;
    if (ren) {
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
        SDL_RenderClear(ren);
        SDL_RenderPresent(ren);
    }
    if (bl_via_ioctl) disp_set_brightness(0);
    else bl_write(0);
    panel_power(0);
    eco_apply_screen_off();
}

void platform_screen_wake(void) {
    if (!g_screen_off) return;
    eco_restore_screen_on();
    g_screen_off = 0;
    panel_power(1);
    int target = g_dim_mode ? dim_brightness : (bl_saved > 0 ? bl_saved : bl_default);
    if (bl_via_ioctl) disp_set_brightness(target);
    else bl_write(target);
    if (!g_dim_mode) bl_saved = -1;
}

int platform_is_screen_off(void) { return g_screen_off; }

void platform_set_dim_mode(int on) {
    int want = (on != 0);
    if (want == g_dim_mode) return;
    if (want) {
        if (!g_screen_off) capture_saved_brightness();
        g_dim_mode = 1;
        if (!g_screen_off) platform_disp_set_brightness(dim_brightness);
    } else {
        g_dim_mode = 0;
        if (!g_screen_off) {
            int target = (bl_saved > 0) ? bl_saved : bl_default;
            platform_disp_set_brightness(target);
            bl_saved = -1;
        }
    }
}

int platform_is_dim_mode(void) { return g_dim_mode; }
int platform_dim_overlay_alpha(void) { return dim_overlay_alpha; }

void platform_restore_brightness(void) {
    if (g_screen_off) {
        g_dim_mode = 0;
        platform_screen_wake();
    } else if (g_dim_mode) {
        platform_set_dim_mode(0);
    }
}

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
    FILE *f = fopen("/sys/class/led_anim/frame_hex", "w");
    if (f) { fputs(frame, f); fclose(f); }
}

static void led_put(const char *path, const char *val) {
    FILE *f = fopen(path, "w");
    if (f) { fputs(val, f); fclose(f); }
}

static void led_zone(int z, const char *hex, int fx) {
    char p[96], v[16];
    if (hex) {
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_rgb_hex_%s", LED_ZONES[z]);
        led_put(p, hex);
    }
    snprintf(p, sizeof(p), "/sys/class/led_anim/effect_%s", LED_ZONES[z]);
    snprintf(v, sizeof(v), "%d", fx);
    led_put(p, v);
}

static void led_disable_effects(void) {
    led_put("/sys/class/led_anim/anim_frames_enable", "0");
    led_put("/sys/class/led_anim/effect_enable", "0");
    led_put("/sys/class/led_anim/enable", "1");
    for (int z = 0; z < 6; z++) {
        char p[96];
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_%s", LED_ALL_ZONES[z]);
        led_put(p, "0");
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_cycles_%s", LED_ALL_ZONES[z]);
        led_put(p, "0");
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_duration_%s", LED_ALL_ZONES[z]);
        led_put(p, "0");
    }
}

static void led_ensure_scales(void) {
    for (int i = 0; i < 3; i++) {
        char p[96], t[16] = "";
        snprintf(p, sizeof(p), "/sys/class/led_anim/%s", LED_SCALES[i]);
        if (sysread(p, t, sizeof(t))) {
            int v = atoi(t);
            if (v <= 0) led_put(p, "128");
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
        led_put("/sys/class/led_anim/frame_hex", OFF_FRAME);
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
        if (!sysread(p, led_saved_hex[z], sizeof(led_saved_hex[z]))) {
            snprintf(led_saved_hex[z], sizeof(led_saved_hex[z]), "FFFFFF");
        }
        snprintf(p, sizeof(p), "/sys/class/led_anim/effect_%s", LED_ZONES[z]);
        led_saved_fx[z] = sysread(p, t, sizeof(t)) ? atoi(t) : 4;
    }
    for (int i = 0; i < 3; i++) {
        char p[96], t[16] = "";
        snprintf(p, sizeof(p), "/sys/class/led_anim/%s", LED_SCALES[i]);
        led_saved_scale[i] = sysread(p, t, sizeof(t)) ? atoi(t) : -1;
    }
    led_saved_anim_en = sysread("/sys/class/led_anim/anim_frames_enable", anim_buf, sizeof(anim_buf))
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
                led_put(p, v);
            }
        }
        if (led_saved_anim_en >= 0) {
            char v[16];
            snprintf(v, sizeof(v), "%d", led_saved_anim_en);
            led_put("/sys/class/led_anim/anim_frames_enable", v);
        }
        led_put("/sys/class/led_anim/effect_enable", "1");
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
                   (g_screen_off && (led_screen_off_dark || platform_eco_get_mode() == ECO_MODE_EXTREME));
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
            if (sysread("/sys/class/led_anim/effect_enable", fx_en, sizeof(fx_en)) && fx_en[0] != '0') drifted = 1;
            if (sysread("/sys/class/led_anim/anim_frames_enable", anim_en, sizeof(anim_en)) && anim_en[0] != '0') drifted = 1;
            if (sysread("/sys/class/led_anim/enable", led_en, sizeof(led_en)) && led_en[0] != '1') drifted = 1;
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

/* ============================ CPU Frequency & Eco Mode ============================ */
#define CPU_MAX_FREQS 32

static int     cpu_inited = 0;
static CpuMode cpu_mode = CPU_MODE_DEFAULT;
static int     cpu_avail[CPU_MAX_FREQS];
static int     cpu_navail = 0;
static char    cpu_avail_govs[256] = "";
static char    cpu_saved_gov[64] = "";
static int     cpu_saved_min = 0;
static int     cpu_saved_max = 0;
static int     cpu_applied_khz = 0;

static const char *CPU_GOV_PATHS[2] = {
    "/sys/devices/system/cpu/cpufreq/policy0/scaling_governor",
    "/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor"
};

static int cpu_read_str(const char *path, char *out, size_t n) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t nr = fread(out, 1, n - 1, f);
    fclose(f);
    out[nr] = '\0';
    while (nr > 0 && (out[nr - 1] == '\n' || out[nr - 1] == '\r' || out[nr - 1] == ' ')) {
        out[--nr] = '\0';
    }
    return nr > 0;
}

static int cpu_read_int(const char *path) {
    char b[32];
    if (!cpu_read_str(path, b, sizeof(b))) return 0;
    return atoi(b);
}

static void cpu_write_str(const char *path, const char *val) {
    FILE *f = fopen(path, "w");
    if (f) { fputs(val, f); fclose(f); }
}

static void cpu_write_int(const char *path, int v) {
    char b[32];
    snprintf(b, sizeof(b), "%d", v);
    cpu_write_str(path, b);
}

static int cmp_int_asc(const void *a, const void *b) {
    int va = *(const int *)a, vb = *(const int *)b;
    return (va > vb) - (va < vb);
}

static void cpu_parse_avail_freqs(void) {
    static const int FALLBACK_FREQS[] = {
        408000, 600000, 816000, 1008000, 1200000, 1416000, 1608000, 1800000, 2000000
    };
    char buf[512] = "";
    cpu_navail = 0;
    if (cpu_read_str("/sys/devices/system/cpu/cpufreq/policy0/scaling_available_frequencies", buf, sizeof(buf)) ||
        cpu_read_str("/sys/devices/system/cpu/cpu0/cpufreq/scaling_available_frequencies", buf, sizeof(buf))) {
        char *p = buf;
        while (*p && cpu_navail < CPU_MAX_FREQS) {
            char *end = NULL;
            long v = strtol(p, &end, 10);
            if (end != p) {
                if (v > 0) cpu_avail[cpu_navail++] = (int)v;
                p = end;
            } else p++;
        }
    }
    if (cpu_navail <= 0) {
        cpu_navail = (int)(sizeof(FALLBACK_FREQS) / sizeof(FALLBACK_FREQS[0]));
        for (int i = 0; i < cpu_navail; i++) cpu_avail[i] = FALLBACK_FREQS[i];
    } else {
        qsort(cpu_avail, (size_t)cpu_navail, sizeof(int), cmp_int_asc);
    }
}

static int cpu_pick_nearest_freq(int target_khz) {
    if (cpu_navail <= 0) return target_khz;
    int best = cpu_avail[0], best_diff = abs(best - target_khz);
    for (int i = 1; i < cpu_navail; i++) {
        int d = abs(cpu_avail[i] - target_khz);
        if (d < best_diff) { best_diff = d; best = cpu_avail[i]; }
    }
    return best;
}

static int cpu_gov_supported(const char *gov) {
    if (!cpu_avail_govs[0]) return 1;
    size_t glen = strlen(gov);
    const char *p = cpu_avail_govs;
    while ((p = strstr(p, gov)) != NULL) {
        int left_ok = (p == cpu_avail_govs || p[-1] == ' ' || p[-1] == '\t');
        int right_ok = (p[glen] == '\0' || p[glen] == ' ' || p[glen] == '\t' || p[glen] == '\n');
        if (left_ok && right_ok) return 1;
        p += glen;
    }
    return 0;
}

static const char *cpu_pick_gov(int want_perf) {
    if (want_perf) {
        if (cpu_gov_supported("performance")) return "performance";
    } else {
        static const char *CANDS[] = { "ondemand", "schedutil", "conservative", "interactive", "powersave", NULL };
        for (int i = 0; CANDS[i]; i++) {
            if (cpu_gov_supported(CANDS[i])) return CANDS[i];
        }
    }
    return cpu_saved_gov[0] ? cpu_saved_gov : "ondemand";
}

static int cpu_write_str_checked(const char *path, const char *val) {
    FILE *f = fopen(path, "w");
    if (!f) return 0;
    int ok = (fputs(val, f) != EOF);
    fclose(f);
    return ok;
}

static int cpu_write_int_checked(const char *path, int val) {
    char b[32];
    snprintf(b, sizeof(b), "%d", val);
    return cpu_write_str_checked(path, b);
}

static void cpu_write_gov(const char *gov) {
    if (!gov || !gov[0]) return;
    if (cpu_write_str_checked(CPU_GOV_PATHS[0], gov)) return;
    for (int i = 0; i < 4; i++) {
        char p[96];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor", i);
        cpu_write_str(p, gov);
    }
}

static void cpu_write_freq_range(int min_khz, int max_khz) {
    if (min_khz <= 0 || max_khz <= 0) return;
    if (min_khz > max_khz) min_khz = max_khz;
    int floor_khz = (cpu_navail > 0 && cpu_avail[0] < min_khz) ? cpu_avail[0] : min_khz;

    if (!cpu_write_int_checked("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", floor_khz)) {
        for (int i = 0; i < 4; i++) {
            char p[96];
            snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_min_freq", i);
            cpu_write_int(p, floor_khz);
        }
    }
    if (!cpu_write_int_checked("/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq", max_khz)) {
        for (int i = 0; i < 4; i++) {
            char p[96];
            snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", i);
            cpu_write_int(p, max_khz);
        }
    }
    if (min_khz != floor_khz) {
        if (!cpu_write_int_checked("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", min_khz)) {
            for (int i = 0; i < 4; i++) {
                char p[96];
                snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_min_freq", i);
                cpu_write_int(p, min_khz);
            }
        }
    }
}

void platform_cpu_init(void) {
    if (cpu_inited) return;
    cpu_inited = 1;
    cpu_parse_avail_freqs();
    if (!cpu_read_str("/sys/devices/system/cpu/cpufreq/policy0/scaling_available_governors",
                      cpu_avail_govs, sizeof(cpu_avail_govs))) {
        cpu_read_str("/sys/devices/system/cpu/cpu0/cpufreq/scaling_available_governors",
                     cpu_avail_govs, sizeof(cpu_avail_govs));
    }
    if (!cpu_read_str(CPU_GOV_PATHS[0], cpu_saved_gov, sizeof(cpu_saved_gov))) {
        cpu_read_str(CPU_GOV_PATHS[1], cpu_saved_gov, sizeof(cpu_saved_gov));
    }
    cpu_saved_min = cpu_read_int("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq");
    if (cpu_saved_min <= 0) cpu_saved_min = cpu_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_min_freq");
    cpu_saved_max = cpu_read_int("/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq");
    if (cpu_saved_max <= 0) cpu_saved_max = cpu_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq");
    cpu_applied_khz = cpu_saved_max;
}

static int cpu_hw_restored = 0;

static void cpu_restore_stock_only(void) {
    if (!cpu_inited) return;
    if (cpu_saved_min > 0 && cpu_saved_max > 0) {
        cpu_write_freq_range(cpu_saved_min, cpu_saved_max);
    }
    if (cpu_saved_gov[0]) cpu_write_gov(cpu_saved_gov);
    cpu_hw_restored = 1;
}

void platform_cpu_shutdown(void) {
    eco_restore_screen_on();
    if (!cpu_inited) return;
    if (cpu_mode != CPU_MODE_DEFAULT && !cpu_hw_restored) {
        cpu_restore_stock_only();
    }
    cpu_mode = CPU_MODE_DEFAULT;
}

static void cpu_apply_current_mode(void) {
    if (!cpu_inited) platform_cpu_init();
    if (cpu_mode == CPU_MODE_DEFAULT) {
        cpu_restore_stock_only();
        cpu_applied_khz = cpu_saved_max;
        return;
    }
    cpu_hw_restored = 0;
    int min_khz = (cpu_navail > 0) ? cpu_avail[0] : 408000;
    int max_khz = (cpu_navail > 0) ? cpu_avail[cpu_navail - 1] : 2000000;
    const char *gov = NULL;
    if (cpu_mode == CPU_MODE_ULTRA_LOW) {
        max_khz = cpu_pick_nearest_freq(600000);
        gov = cpu_pick_gov(0);
    } else if (cpu_mode == CPU_MODE_LOW) {
        max_khz = cpu_pick_nearest_freq(816000);
        gov = cpu_pick_gov(0);
    } else if (cpu_mode == CPU_MODE_BALANCED) {
        max_khz = cpu_pick_nearest_freq(1200000);
        gov = cpu_pick_gov(0);
    } else if (cpu_mode == CPU_MODE_PERF) {
        min_khz = max_khz;
        gov = cpu_pick_gov(1);
    }
    cpu_write_gov(gov);
    cpu_write_freq_range(min_khz, max_khz);
    cpu_applied_khz = max_khz;
}

void platform_cpu_set_mode(CpuMode mode) {
    if ((int)mode < 0 || mode >= CPU_MODE_COUNT) mode = CPU_MODE_DEFAULT;
    cpu_mode = mode;
    if (!g_screen_off) cpu_apply_current_mode();
}

CpuMode platform_cpu_get_mode(void) { return cpu_mode; }

const char *platform_cpu_mode_label(CpuMode mode) {
    switch (mode) {
    case CPU_MODE_DEFAULT:   return TR("系统默认", "System Default");
    case CPU_MODE_ULTRA_LOW: return TR("极度省电 600M", "Ultra Low 600M");
    case CPU_MODE_LOW:       return TR("省电降温 816M", "Low Power 816M");
    case CPU_MODE_BALANCED:  return TR("均衡模式 1.2G", "Balanced 1.2G");
    case CPU_MODE_PERF:      return TR("高性能 (最高频)", "Performance (Max)");
    default:                 return TR("系统默认", "System Default");
    }
}

int platform_cpu_applied_mhz(void) {
    return (cpu_applied_khz > 0) ? (cpu_applied_khz / 1000) : 0;
}

/* ============================ Screen-off Eco Mode ============================ */
static EcoMode eco_mode = ECO_MODE_BALANCED;
static int     eco_active = 0;

static void cpu_set_online_cores(int count) {
    if (count < 1) count = 1;
    if (count > 4) count = 4;
    for (int i = 1; i < 4; i++) {
        char p[64];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/online", i);
        cpu_write_str(p, (i < count) ? "1" : "0");
    }
}

static void eco_apply_screen_off(void) {
    if (eco_mode == ECO_MODE_OFF) return;
    if (!cpu_inited) platform_cpu_init();
    eco_active = 1;

    int min_khz = (cpu_navail > 0) ? cpu_avail[0] : 408000;
    int max_khz = 600000;
    int cores = 4;
    const char *gov = cpu_pick_gov(0);

    if (eco_mode == ECO_MODE_LIGHT) {
        max_khz = cpu_pick_nearest_freq(816000);
        cores = 4;
    } else if (eco_mode == ECO_MODE_BALANCED) {
        max_khz = cpu_pick_nearest_freq(600000);
        cores = 3;
    } else if (eco_mode == ECO_MODE_EXTREME) {
        max_khz = cpu_pick_nearest_freq(408000);
        cores = 2;
        if (cpu_gov_supported("powersave")) gov = "powersave";
    }

    cpu_write_gov(gov);
    cpu_write_freq_range(min_khz, max_khz);
    cpu_set_online_cores(cores);
}

static void eco_restore_screen_on(void) {
    if (!eco_active) return;
    eco_active = 0;
    cpu_set_online_cores(4);
    cpu_apply_current_mode();
}

void platform_eco_set_mode(EcoMode mode) {
    if ((int)mode < 0 || mode >= ECO_MODE_COUNT) mode = ECO_MODE_BALANCED;
    eco_mode = mode;
    if (g_screen_off) {
        if (eco_mode == ECO_MODE_OFF) eco_restore_screen_on();
        else eco_apply_screen_off();
    }
}

EcoMode platform_eco_get_mode(void) { return eco_mode; }

const char *platform_eco_mode_label(EcoMode mode) {
    switch (mode) {
    case ECO_MODE_OFF:      return TR("关闭", "Off");
    case ECO_MODE_LIGHT:    return TR("轻度 (816M·4核)", "Light (816M·4C)");
    case ECO_MODE_BALANCED: return TR("均衡 (600M·3核)", "Balanced (600M·3C)");
    case ECO_MODE_EXTREME:  return TR("极致 (408M·双核·关灯)", "Extreme (408M·2C·NoLED)");
    default:                return TR("均衡 (600M·3核)", "Balanced (600M·3C)");
    }
}

/* ============================ Keep-Awake & Power Key Grab ============================ */
static int          g_keep_awake_desired = 0;
static int          g_keep_awake_active = 0;
static int          g_stay_awake_owned = 0;
static int          g_stay_alive_owned = 0;
static int          g_pwr_fd = -1;
static int          g_pwr_down = 0;
static unsigned int g_pwr_down_ms = 0;
static int          g_pwr_long_fired = 0;

static int open_powerkey_evdev(void) {
    for (int i = 0; i < 8; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        char name[128] = "";
        if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) >= 0) {
            if (strstr(name, "pek") || strstr(name, "power") || strstr(name, "Power")) {
                if (ioctl(fd, EVIOCGRAB, 1) == 0) {
                    struct input_event ev;
                    while (read(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {}
                    return fd;
                }
            }
        }
        close(fd);
    }
    return -1;
}

static int touch_file_if_absent(const char *path) {
    if (access(path, F_OK) == 0) return 0;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { close(fd); return 1; }
    return 0;
}

static void keep_awake_apply_hw(int on) {
    if (on == g_keep_awake_active) return;
    if (on) {
        g_stay_awake_owned = touch_file_if_absent(STAY_AWAKE_FILE);
        g_stay_alive_owned = touch_file_if_absent(STAY_ALIVE_FILE);
        if (g_stay_awake_owned || g_stay_alive_owned) {
            int mfd = open(KEEP_AWAKE_MARKER, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (mfd >= 0) close(mfd);
        }
        g_pwr_fd = open_powerkey_evdev();
        g_pwr_down = 0;
        g_pwr_down_ms = 0;
        g_pwr_long_fired = 0;
        g_keep_awake_active = 1;
    } else {
        if (g_pwr_fd >= 0) {
            ioctl(g_pwr_fd, EVIOCGRAB, 0);
            close(g_pwr_fd);
            g_pwr_fd = -1;
        }
        if (g_stay_awake_owned) { unlink(STAY_AWAKE_FILE); g_stay_awake_owned = 0; }
        if (g_stay_alive_owned) { unlink(STAY_ALIVE_FILE); g_stay_alive_owned = 0; }
        unlink(KEEP_AWAKE_MARKER);
        g_pwr_down = 0;
        g_pwr_down_ms = 0;
        g_pwr_long_fired = 0;
        g_keep_awake_active = 0;
    }
}

void platform_keep_awake_set(int enabled) {
    g_keep_awake_desired = (enabled != 0);
    if (g_in_foreground) {
        keep_awake_apply_hw(g_keep_awake_desired);
    }
}

int platform_keep_awake_get(void) { return g_keep_awake_desired; }

void platform_keep_awake_shutdown(void) {
    g_keep_awake_desired = 0;
    keep_awake_apply_hw(0);
}

PowerKeyEvent platform_powerkey_poll(unsigned int now_ms) {
    if (g_pwr_fd < 0) return PWRKEY_NONE;
    PowerKeyEvent ret = PWRKEY_NONE;
    struct input_event ev;
    for (;;) {
        ssize_t n = read(g_pwr_fd, &ev, sizeof(ev));
        if (n != (ssize_t)sizeof(ev)) break;
        if (ev.type == EV_KEY && ev.code == KEY_POWER) {
            if (ev.value == 1) {
                g_pwr_down = 1;
                g_pwr_down_ms = now_ms;
                g_pwr_long_fired = 0;
            } else if (ev.value == 0) {
                if (g_pwr_down) {
                    g_pwr_down = 0;
                    if (!g_pwr_long_fired) ret = PWRKEY_SHORT_PRESS;
                }
            }
        }
    }
    if (ret == PWRKEY_NONE && g_pwr_down && !g_pwr_long_fired &&
        (now_ms - g_pwr_down_ms) >= 1500u) {
        g_pwr_long_fired = 1;
        ret = PWRKEY_LONG_PRESS;
    }
    return ret;
}

/* ============================ Foreground / Background Handoff ============================ */
void platform_enter_foreground(void) {
    if (g_in_foreground) return;
    g_in_foreground = 1;
    system_daemons_pause();
    platform_cpu_init();
    platform_led_init();
    cpu_apply_current_mode();
    keep_awake_apply_hw(g_keep_awake_desired);
}

void platform_leave_foreground(void) {
    if (!g_in_foreground) return;
    g_in_foreground = 0;
    platform_restore_brightness();
    keep_awake_apply_hw(0);
    eco_restore_screen_on();
    cpu_restore_stock_only();
    platform_led_shutdown();
    if (led_frame_fd >= 0) { close(led_frame_fd); led_frame_fd = -1; }
    system_daemons_resume();
}

void platform_poweroff(void) {
    sync();
    execl("/sbin/poweroff", "poweroff", (char *)NULL);
    execl("/usr/sbin/poweroff", "poweroff", (char *)NULL);
}
