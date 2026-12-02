#define _GNU_SOURCE
#include "../app_state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <math.h>
#include <glob.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

/* ============================ battery & radio status ============================ */
int bat_pct = -1;
int bat_chg = 0;

static Uint32 bat_t = 0;
static char bat_cap_path[300], bat_st_path[300];
static int bat_probed = 0;

static int wifi_on = 0, wifi_link = 0, bt_on = 0;
static Uint32 radio_t = 0;

static SDL_Texture *g_wifi_tex = NULL;
static int g_wifi_tex_sz = 0;

static int sysread(const char *path, char *out, size_t n) {
    return sysfs_read_str(path, out, n);
}

void bat_update(void) {
    Uint32 now = SDL_GetTicks();
    if (bat_t && now - bat_t < 20000) return;
    bat_t = now | 1;
    if (!bat_probed) {
        bat_probed = 1;
        glob_t g;
        if (glob("/sys/class/power_supply/*/capacity", 0, NULL, &g) == 0) {
            for (size_t k = 0; k < g.gl_pathc; k++) {
                FILE *f = fopen(g.gl_pathv[k], "r");
                int v = -1;
                if (f) { if (fscanf(f, "%d", &v) != 1) v = -1; fclose(f); }
                if (v < 0 || v > 100) continue;
                snprintf(bat_cap_path, sizeof bat_cap_path, "%s", g.gl_pathv[k]);
                snprintf(bat_st_path, sizeof bat_st_path, "%s", g.gl_pathv[k]);
                char *sl = strrchr(bat_st_path, '/');
                if (sl) snprintf(sl, sizeof bat_st_path - (size_t)(sl - bat_st_path), "/status");
                else bat_st_path[0] = '\0';
                break;
            }
            globfree(&g);
        }
    }
    bat_pct = -1;
    if (!bat_cap_path[0]) return;
    FILE *f = fopen(bat_cap_path, "r");
    int v = -1;
    if (f) { if (fscanf(f, "%d", &v) != 1) v = -1; fclose(f); }
    if (v >= 0 && v <= 100) {
        bat_pct = v;
        bat_chg = 0;
        if (bat_st_path[0]) {
            f = fopen(bat_st_path, "r");
            if (f) {
                char st[24] = "";
                if (fgets(st, sizeof st, f)) bat_chg = st[0] == 'C' || st[0] == 'F';
                fclose(f);
            }
        }
    }
}

/* Wi-Fi / Bluetooth state from rfkill (enabled) and the network interface (connected). Checked every few seconds. */
void radio_update(void) {
    Uint32 now = SDL_GetTicks();
    if (radio_t && now - radio_t < 4000) return;
    radio_t = now | 1;
    int rk_wifi = 0, rk_bt = 0;
    glob_t g;
    char p[300], t[32], st[8];
    if (glob("/sys/class/rfkill/rfkill*", 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            snprintf(p, sizeof p, "%s/type", g.gl_pathv[i]);  if (!sysread(p, t, sizeof t)) continue;
            snprintf(p, sizeof p, "%s/state", g.gl_pathv[i]); if (!sysread(p, st, sizeof st)) continue;
            if (!strcmp(t, "wlan") && st[0] == '1') rk_wifi = 1;
            if (!strcmp(t, "bluetooth") && st[0] == '1') rk_bt = 1;
        }
        globfree(&g);
    }
    wifi_link = 0;
    int iface_up = 0;
    if (glob("/sys/class/net/wl*/operstate", 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            if (sysread(g.gl_pathv[i], t, sizeof t)) {
                if (!strcmp(t, "up")) wifi_link = 1;
                if (strcmp(t, "down")) iface_up = 1;
            }
        }
        globfree(&g);
    }
    wifi_on = rk_wifi || wifi_link || iface_up;
    bt_on = rk_bt || access("/sys/class/bluetooth/hci0", F_OK) == 0;
}

static void icon_wifi(int cx, int cy, int sz, int r, int g, int b) {      /* P3: cached AA texture replaces 90 lines + 180 trig ops/frame */
    if (!ren || sz < 4) return;
    int tw = sz * 2 + S(6), th = sz + S(6);
    if (!g_wifi_tex || g_wifi_tex_sz != sz) {
        if (g_wifi_tex) { SDL_DestroyTexture(g_wifi_tex); g_wifi_tex = NULL; }
        uint8_t *px = calloc((size_t)tw * th, 4);
        if (px) {
            float ocx = tw * 0.5f, ocy = (float)(sz + S(2));
            float dot_r = (float)(S(2) + 1);
            for (int y = 0; y < th; y++) for (int x = 0; x < tw; x++) {
                float dx = (x + 0.5f) - ocx, dy = ocy - (y + 0.5f);
                float dist = sqrtf(dx * dx + dy * dy);
                float a = 0.f;
                if (dist <= dot_r + 0.5f) {
                    a = fminf(1.f, fmaxf(0.f, dot_r + 0.5f - dist));
                }
                if (dy > 0.f && fabsf(dx) <= dy) { /* within +/-45 deg cone */
                    for (int k = 1; k <= 3; k++) {
                        float rad = (float)sz * k / 3.f;
                        float ad = fabsf(dist - rad);
                        if (ad < 1.5f) {
                            float aa = fminf(1.f, fmaxf(0.f, 1.5f - ad));
                            if (aa > a) a = aa;
                        }
                    }
                }
                if (a > 0.f) {
                    uint8_t *p = px + ((size_t)y * tw + x) * 4;
                    p[0] = p[1] = p[2] = 255;
                    p[3] = (uint8_t)(a * 255.f + 0.5f);
                }
            }
            g_wifi_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, tw, th);
            if (g_wifi_tex) {
                SDL_UpdateTexture(g_wifi_tex, NULL, px, tw * 4);
                SDL_SetTextureBlendMode(g_wifi_tex, SDL_BLENDMODE_BLEND);
                g_wifi_tex_sz = sz;
            }
            free(px);
        }
    }
    if (g_wifi_tex) {
        SDL_SetTextureColorMod(g_wifi_tex, (Uint8)r, (Uint8)g, (Uint8)b);
        SDL_SetTextureAlphaMod(g_wifi_tex, 255);
        SDL_Rect dst = { cx - tw / 2, cy - (sz + S(2)), tw, th };
        SDL_RenderCopy(ren, g_wifi_tex, NULL, &dst);
    }
}

static void icon_bt(int cx, int cy, int h, int r, int g, int b) {        /* the Bluetooth rune */
    int u = h / 2, hx = u / 2 + 1;
    SDL_SetRenderDrawColor(ren, r, g, b, 255);
    thick_line(cx, cy - u, cx, cy + u, 1.f, 0.f);
    thick_line(cx, cy - u, cx + hx, cy - u / 2, 0.f, 1.f); thick_line(cx + hx, cy - u / 2, cx - hx, cy + u / 2, 0.f, 1.f);
    thick_line(cx, cy + u, cx + hx, cy + u / 2, 0.f, 1.f); thick_line(cx + hx, cy + u / 2, cx - hx, cy - u / 2, 0.f, 1.f);
}

int draw_clock_battery(void) {                       /* returns the x where the clock text starts */
    bat_update();
    time_t t = time(NULL);
    struct tm tmv;
    char cb[24];
    localtime_r(&t, &tmv);
    strftime(cb, sizeof cb, clock_12h ? "%I:%M %p" : "%H:%M", &tmv);
    const int bar_h = S(60);
    int left = W - S(24);                            /* battery on the far right, clock just left of it */
    if (bat_pct >= 0) {
        char pb[16];
        snprintf(pb, sizeof pb, "%d%%", bat_pct);
        int tw = draw_text_vcenter(F_S, pb, W - S(24), 0, bar_h, 0, 2, GRAY);
        int iw = S(30), ih = S(16), ix = W - S(24) - tw - S(12) - iw, iy = (bar_h - ih) / 2;
        draw_round_outline(ix, iy, iw, ih, S(4), 1, 200, 200, 210, 255);
        fill(ix + iw, iy + S(4), S(3), ih - S(8), 200, 200, 210, 255);
        int r = 110, g = 220, b = 140;
        if (bat_chg) { r = 90; g = 225; b = 175; }
        else if (bat_pct <= 15) { r = 255; g = 75; b = 75; }
        int fw = (iw - 4) * bat_pct / 100;
        if (fw > 0) fill_round(ix + 2, iy + 2, fw, ih - 4, S(2), r, g, b, 255);
        if (bat_chg) {
            /* Crisp miniature lightning bolt centered inside the battery icon */
            int bx0 = ix + iw / 2, by0 = iy + ih / 2;
            SDL_SetRenderDrawColor(ren, 255, 245, 160, 255);
            SDL_RenderDrawLine(ren, bx0 + 1, by0 - S(5), bx0 - S(3), by0);
            SDL_RenderDrawLine(ren, bx0 + 2, by0 - S(5), bx0 - S(2), by0);
            SDL_RenderDrawLine(ren, bx0 - S(3), by0, bx0 + S(2), by0);
            SDL_RenderDrawLine(ren, bx0 + S(2), by0, bx0 - 1, by0 + S(5));
            SDL_RenderDrawLine(ren, bx0 + S(1), by0, bx0 - 2, by0 + S(5));
        }
        left = ix - S(26);
    }
    int cw = draw_text_vcenter(F_M, cb, left, 0, bar_h, 0, 2, WHITE);
    int ix = left - cw - S(18);                      /* Bluetooth and Wi-Fi icons just left of the clock */
    radio_update();
    if (bt_on) icon_bt(ix - S(6), bar_h / 2, S(18), 110, 185, 255);
    else       icon_bt(ix - S(6), bar_h / 2, S(18), 88, 92, 104);
    ix -= S(26);
    /* V4: Wi-Fi 3-state indicator: connected cyan / enabled light gray / off dark gray */
    if (wifi_link)    icon_wifi(ix - S(13), bar_h / 2 + S(7), S(16), 80, 225, 240);
    else if (wifi_on) icon_wifi(ix - S(13), bar_h / 2 + S(7), S(16), 195, 200, 210);
    else              icon_wifi(ix - S(13), bar_h / 2 + S(7), S(16), 85, 88, 98);
    ix -= S(34);
    return ix + S(14);
}

void sys_status_gfx_shutdown(void) {
    if (g_wifi_tex) {
        SDL_DestroyTexture(g_wifi_tex);
        g_wifi_tex = NULL;
    }
    g_wifi_tex_sz = 0;
}

/* ============================ diagnostics & LEDs ============================ */
void alog(const char *fmt, ...) {            /* appends to audio.log in the app folder */
    if (!audio_log) return;
    struct stat st;
    if (stat("audio.log", &st) == 0 && st.st_size > 262144) {
        rename("audio.log", "audio.log.old");
    }
    FILE *f = fopen("audio.log", "a");
    if (!f) return;
    fprintf(f, "[%6u s] ", (unsigned)(SDL_GetTicks() / 1000));
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

void cpu_state(char *out, size_t n) {
    char fq[32] = "?", gv[32] = "?";
    FILE *f;
    if ((f = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "r"))) {
        if (fscanf(f, "%31s", fq) != 1) {}
        fclose(f);
    }
    if ((f = fopen("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", "r"))) {
        if (fscanf(f, "%31s", gv) != 1) {}
        fclose(f);
    }
    snprintf(out, n, "cpu0 %s kHz, governor %s", fq, gv);
}

void led_tick(void) {
    float vl = 0.0f, vr = 0.0f;
    engine_get_vu(&vl, &vr);
    SDL_Color accent = {
        (Uint8)((int)gcol[0] & 255),
        (Uint8)((int)gcol[1] & 255),
        (Uint8)((int)gcol[2] & 255),
        255
    };
    int playing = sn.valid && !sn.paused && !sn.ended;
    platform_led_update(accent, vl, vr, playing, platform_is_dim_mode(), bat_pct, bat_chg, bg);
}
