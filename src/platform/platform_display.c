#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "platform_internal.h"

#include <fcntl.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* ============================ Backlight & Display ============================ */
static int bl_saved = -1;
static int bl_default = 128;
static int bl_via_ioctl = 0;

/* screen_blank MUST NEVER be used: writing /sys/class/graphics/fb0/blank hides Stock OS overlays. */
static int screen_ioctl = 1;
static int screen_backlight = 0;
int g_screen_off = 0;
int g_dim_mode = 0;
int dim_brightness = 2;
static int dim_overlay_alpha = 165;
int led_dim_scale = 15;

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
    int fd = open("/dev/disp", O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    unsigned long args[4] = { 0, (unsigned long)v, 0, 0 };
    int r = ioctl(fd, 0x102UL, args);
    close(fd);
    return r;
}

static void panel_power(int on) {
    if (screen_backlight) disp_backlight(on);
}

void platform_set_display_opts(int use_ioctl, int use_backlight, int default_bl) {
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
    platform_eco_on_screen_off();
}

void platform_screen_wake(void) {
    if (!g_screen_off) return;
    platform_eco_restore_screen_on();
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
