#include "../app_state.h"

#include <math.h>
#include <stdio.h>

/* ---------- equalizer screen (MENU on Now Playing) ---------- */
static int eq_sel;
static const char *EQ_LABELS[10] = { "31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k" };
static const struct { const char *name; float g[10]; } EQ_PRESETS[] = {
    { "Flat",         {  0,  0,  0,  0,  0,  0,  0,  0,  0,  0 } },
    { "Bass boost",   {  6,  5,  4,  2,  0,  0,  0,  0,  0,  0 } },
    { "Treble boost", {  0,  0,  0,  0,  0,  0,  2,  4,  5,  6 } },
    { "Vocal",        { -2, -2, -1,  1,  3,  4,  3,  1,  0, -1 } },
    { "Rock",         {  5,  4,  2, -1, -2, -1,  2,  4,  5,  5 } },
    { "Electronic",   {  5,  4,  1,  0, -2,  2,  1,  2,  4,  5 } },
    { "Acoustic",     {  4,  4,  3,  1,  1,  1,  2,  3,  3,  2 } },
};
#define EQ_NPRESETS 7
static char eq_flash[64];
static Uint32 eq_flash_t;

static void eq_key_rgb(int *r, int *g, int *b) {
    int br, bg_, bb;
    theme_rgb(1, 0, 0, 0, &br, &bg_, &bb);
    *r = br + 30 > 255 ? 255 : br + 30;
    *g = bg_ + 30 > 255 ? 255 : bg_ + 30;
    *b = bb + 38 > 255 ? 255 : bb + 38;
}

static int eq_preset_index(void) {
    for (int p = 0; p < EQ_NPRESETS; p++) {
        int same = 1;
        for (int k = 0; k < 10; k++) {
            if (fabsf(engine_eq_get(k) - EQ_PRESETS[p].g[k]) > 0.05f) same = 0;
        }
        if (same) return p;
    }
    return -1;
}

void draw_eq(void) {
    int bgr, bgg, bgb;
    theme_rgb(0, 0, 0, 0, &bgr, &bgg, &bgb);
    anim = 0;
    glow_target(pick_color(0x00DCFF));
    glow_step();
    fill(0, 0, W, H, bgr, bgg, bgb, 255);
    int gr = (int)gcol[0], gg = (int)gcol[1], gb = (int)gcol[2];
    int top = S(60), bot = H - S(40), gx = S(40), cw = (W - 2 * gx) / 10;
    int ty0 = top + S(80), ty1 = bot - S(170), mid = (ty0 + ty1) / 2;
    for (int k = 0; k < 10; k++) {
        int cx = gx + k * cw + cw / 2, sel = (k == eq_sel);
        float g = engine_eq_get(k);
        int y = mid - (int)(g / 12.f * (ty1 - ty0) / 2.f);
        fill(cx - S(3), ty0, S(6), ty1 - ty0, 255, 255, 255, 40);
        fill(cx - S(16), mid - 1, S(32), 2, 255, 255, 255, 110);
        if (y < mid) fill(cx - S(3), y, S(6), mid - y, gr, gg, gb, 255);
        else fill(cx - S(3), mid, S(6), y - mid, gr, gg, gb, 255);
        fill_round(cx - S(16), y - S(9), S(32), S(18), S(7),
                   sel ? 255 : gr, sel ? 255 : gg, sel ? 255 : gb, 255);
        char v[16];
        snprintf(v, sizeof v, "%+d", (int)lroundf(g));
        draw_text(F_M, v, cx, ty0 - S(46), 0, 1, sel ? WHITE : GRAY);
        draw_text(F_S, EQ_LABELS[k], cx, ty1 + S(14), 0, 1, sel ? WHITE : DIM);
        if (sel) glow_rect(cx - cw / 2 + S(8), ty0 - S(52), cw - S(16), (ty1 - ty0) + S(104));
    }
    draw_text(F_S, "Hz", gx + S(2), ty1 + S(40), 0, 0, DIM);
    int pi = eq_preset_index();
    char pl[96];
    const char *eq_zh[EQ_NPRESETS] = { "平直", "低音增强", "高音增强", "人声", "摇滚", "电子", "原声" };
    const char *pname = pi >= 0 ? (g_ui_lang == LANG_ZH ? eq_zh[pi] : EQ_PRESETS[pi].name) : TR("自定义", "Custom");
    snprintf(pl, sizeof pl, TR("L1/R1   预设: %s", "L1/R1   Preset: %s"), pname);
    const char *btn[3] = { TR("X   重置平直", "X   Reset to default"), pl, TR("B   完成", "B   Done") };
    int kr, kg, kb_;
    eq_key_rgb(&kr, &kg, &kb_);
    int bw3 = (W - 2 * gx - 2 * S(20)) / 3, by = bot - S(104);
    for (int i = 0; i < 3; i++) {
        int x = gx + i * (bw3 + S(20));
        fill_round(x, by, bw3, S(64), S(12), kr, kg, kb_, 255);
        draw_text(F_M, btn[i], x + bw3 / 2, by + S(15), bw3 - S(20), 1, WHITE);
    }
    if (eq_flash[0] && SDL_GetTicks() - eq_flash_t > 2500) eq_flash[0] = 0;
    if (eq_flash[0]) draw_text(F_M, eq_flash, W / 2, by - S(40), 0, 1, ACCENT);
    draw_footer(TR("左右 选频段   上下 调增益   L1/R1 切预设   X 重置平直   B 完成",
                   "Left/Right Band   Up/Down Gain   L1/R1 Preset   X Reset to default   B Done"));
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    int active_global_eq = ust.connected ? ust.eq_enabled : ust.builtin_eq_enabled;
    const char *eq_right = TR("应用于全部音乐", "applies to all music");
    if (engine_get_eq_bypass()) {
        eq_right = TR("已由 UsbAudio 全局 EQ 接管 (自动旁路)", "Bypassed (UsbAudio Global EQ active)");
    } else if (usbaudio_link_is_eq_ready(&g_usb_cfg) && active_global_eq && engine_has_active_eq()) {
        eq_right = TR("注意: 与 UsbAudio 全局 EQ 双重叠加中!", "Warning: Stacked with UsbAudio Global EQ!");
    }
    draw_title_header(TR("内置均衡器", "Equalizer"), eq_right);
}

void eq_press(int bt) {
    switch (bt) {
    case BT_LEFT:  eq_sel = eq_sel > 0 ? eq_sel - 1 : 9; break;
    case BT_RIGHT: eq_sel = eq_sel < 9 ? eq_sel + 1 : 0; break;
    case BT_UP:    engine_eq_set(eq_sel, engine_eq_get(eq_sel) + 1.f); break;
    case BT_DOWN:  engine_eq_set(eq_sel, engine_eq_get(eq_sel) - 1.f); break;
    case BT_L1: case BT_R1: {
        int p = eq_preset_index();
        p = bt == BT_R1 ? (p + 1) % EQ_NPRESETS : (p <= 0 ? EQ_NPRESETS - 1 : p - 1);
        for (int k = 0; k < 10; k++) engine_eq_set(k, EQ_PRESETS[p].g[k]);
        break;
    }
    case BT_X:
        engine_eq_reset();
        snprintf(eq_flash, sizeof eq_flash, "%s", TR("已重置为平直", "Reset to default"));
        eq_flash_t = SDL_GetTicks();
        break;
    case BT_A: case BT_B:
        settings_save();
        scr = eq_ret_scr;
        break;
    }
}
