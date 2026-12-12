#define _GNU_SOURCE
#include "../app_state.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* P3: 300ms UI seek debounce state */
int           g_seek_pending = 0;
int           g_seek_song = -1;
double        g_seek_target = 0.0;
static Uint32 g_seek_last_ms = 0;

void seek_cancel(void) {
    g_seek_pending = 0;
    g_seek_song = -1;
}

void seek_queue_delta(double delta) {
    if (!sn.valid) return;
    if (!g_seek_pending || g_seek_song != sn.song) {
        g_seek_target = sn.elapsed;
        g_seek_song = sn.song;
        g_seek_pending = 1;
    }
    g_seek_target += delta;
    if (g_seek_target < 0.0) g_seek_target = 0.0;
    if (sn.dur > 1.0 && g_seek_target > sn.dur - 1.0) g_seek_target = sn.dur - 1.0;
    else if (sn.dur > 0.0 && g_seek_target > sn.dur) g_seek_target = sn.dur;
    g_seek_last_ms = SDL_GetTicks();
    dirty = 1;
}

void seek_commit_if_due(Uint32 now) {
    if (!g_seek_pending) return;
    if (!sn.valid || sn.song != g_seek_song) { g_seek_pending = 0; return; }
    if ((now - g_seek_last_ms) < 300u) return;
    double delta = g_seek_target - sn.elapsed;
    g_seek_pending = 0;
    engine_seek(delta);
    dirty = 1;
}

static void icon_halo_a(int x0, int y0, int w, int h, int r, int g, int b, int alpha) {
    int a = 22 * alpha / 255;
    if (a <= 0) return;
    for (int k = 3; k >= 1; k--) fill_round(x0 - S(5 * k), y0 - S(5 * k), w + S(10 * k), h + S(10 * k), S(8 + 4 * k), r, g, b, a);
}

static void icon_shuffle_a(int cx, int cy, int on, int alpha) {
    if (alpha <= 0) return;
    if (alpha > 255) alpha = 255;
    int r = on ? (int)gcol[0] : 120, g = on ? (int)gcol[1] : 120, b = on ? (int)gcol[2] : 132;
    int w = S(40), h = S(26), x0 = cx - w / 2, y0 = cy - h / 2;
    int ax = x0 + w * 28 / 100, bx2 = x0 + w * 62 / 100, xe = x0 + w - S(10);
    if (on) icon_halo_a(x0, y0, w, h, r, g, b, alpha);
    SDL_SetRenderDrawColor(ren, r, g, b, alpha);
    thick_line(x0, y0 + h, ax, y0 + h, 0.f, 1.f); thick_line(ax, y0 + h, bx2, y0, 0.f, 1.f); thick_line(bx2, y0, xe, y0, 0.f, 1.f);
    thick_line(x0, y0, ax, y0, 0.f, 1.f); thick_line(ax, y0, bx2, y0 + h, 0.f, 1.f); thick_line(bx2, y0 + h, xe, y0 + h, 0.f, 1.f);
    tri_a(xe, y0, S(12), 1, r, g, b, alpha);
    tri_a(xe, y0 + h, S(12), 1, r, g, b, alpha);
}

static void icon_repeat_a(int cx, int cy, int mode, int alpha) {
    if (alpha <= 0) return;
    if (alpha > 255) alpha = 255;
    int on = mode != 0;
    int r = on ? (int)gcol[0] : 120, g = on ? (int)gcol[1] : 120, b = on ? (int)gcol[2] : 132;
    int w = S(40), h = S(26), x0 = cx - w / 2, y0 = cy - h / 2, c4 = S(4), c8 = S(8);
    if (on) icon_halo_a(x0, y0, w, h, r, g, b, alpha);
    SDL_SetRenderDrawColor(ren, r, g, b, alpha);
    thick_line(x0 + c4, y0, x0 + w - c8, y0, 0.f, 1.f);
    thick_line(x0 + w, y0 + c4, x0 + w, y0 + h - c4, 1.f, 0.f);
    thick_line(x0 + c8, y0 + h, x0 + w - c4, y0 + h, 0.f, 1.f);
    thick_line(x0, y0 + c4, x0, y0 + h - c4, 1.f, 0.f);
    thick_line(x0 + w - c8, y0, x0 + w, y0 + c4, 0.f, 1.f);
    thick_line(x0 + w, y0 + h - c4, x0 + w - c4, y0 + h, 0.f, 1.f);
    thick_line(x0 + c8, y0 + h, x0, y0 + h - c4, 0.f, 1.f);
    thick_line(x0, y0 + c4, x0 + c4, y0, 0.f, 1.f);
    tri_a(x0 + w - c8, y0, S(12), 1, r, g, b, alpha);
    tri_a(x0 + c8, y0 + h, S(12), -1, r, g, b, alpha);
    if (mode == 2) draw_text_a(F_S, "1", cx, cy - S(13), 0, 1, (SDL_Color){ (Uint8)r, (Uint8)g, (Uint8)b, 255 }, alpha);
}

static void fmt_rate_khz(int hz, char *out, size_t n) {
    if (hz <= 0) { snprintf(out, n, "--"); return; }
    if ((hz % 1000) == 0) snprintf(out, n, "%d kHz", hz / 1000);
    else snprintf(out, n, "%.1f kHz", (double)hz / 1000.0);
}

static void draw_now_lyrics(int x, int y, int w, int h) {
    fill_round(x - S(12), y - S(8), w + S(24), h + S(16), S(14), 10, 12, 18, 165);
    if (g_lrc.count <= 0) {
        draw_text(F_M, TR("暂无歌词", "No lyrics found"), x + w / 2, y + h / 2 - S(28), w - S(20), 1, GRAY);
        draw_text(F_S, TR("支持同名 .lrc 文件或内嵌 LYRICS 标签", "Supports sidecar .lrc or embedded LYRICS tag"),
                  x + w / 2, y + h / 2 + S(10), w - S(20), 1, DIM);
        return;
    }

    int cur_idx = g_lrc.synced ? lyrics_find_index(&g_lrc, sn.elapsed + (double)g_lrc_offset) : g_lrc_scroll;
    if (cur_idx < 0) cur_idx = 0;
    if (cur_idx >= g_lrc.count) cur_idx = g_lrc.count - 1;

    SDL_Rect clip = { x - S(4), y, w + S(8), h };
    SDL_RenderSetClipRect(ren, &clip);

    int cy = y + h / 2 - S(22);
    /* Active line (centered) */
    int ch = draw_text_wrap(F_M, g_lrc.lines[cur_idx].text, x, cy, w, S(68), WHITE);
    int next_y = cy + ch + S(6);
    if (g_lrc.lines[cur_idx].trans) {
        int th = draw_text_wrap(F_S, g_lrc.lines[cur_idx].trans, x, next_y, w, S(54), ACCENT);
        next_y += th + S(10);
    } else {
        next_y += S(10);
    }

    /* Previous lines upward */
    int py = cy - S(12);
    for (int i = cur_idx - 1; i >= 0 && py > y - S(10); i--) {
        int lh = fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24);
        py -= lh + S(10);
        if (py + lh < y) break;
        draw_text(F_S, g_lrc.lines[i].text, x, py, w, 0, DIM);
    }

    /* Upcoming lines downward */
    for (int i = cur_idx + 1; i < g_lrc.count && next_y < y + h - S(8); i++) {
        int lh = draw_text_wrap(F_S, g_lrc.lines[i].text, x, next_y, w, S(52), GRAY);
        next_y += lh + S(10);
    }

    SDL_RenderSetClipRect(ren, NULL);

    if (fabsf(g_lrc_offset) >= 0.05f) {
        char ob[48];
        snprintf(ob, sizeof(ob), TR("歌词偏移 %+.1fs", "Offset %+.1fs"), g_lrc_offset);
        draw_text(F_S, ob, x + w, y + h - S(22), S(180), 2, ACCENT);
    }
}

static void draw_vu_bars_a(int cx, int cy, float vu_l, float vu_r, int active, int alpha) {
    if (alpha <= 0) return;
    if (alpha > 255) alpha = 255;
    static const float WTS[6] = { 1.00f, 0.88f, 0.74f, 0.58f, 0.42f, 0.28f };
    int r = (int)gcol[0], g = (int)gcol[1], b = (int)gcol[2];
    if (r + g + b < 80) { r = ACCENT.r; g = ACCENT.g; b = ACCENT.b; }
    if (vu_l < 0.f) vu_l = 0.f; else if (vu_l > 1.f) vu_l = 1.f;
    if (vu_r < 0.f) vu_r = 0.f; else if (vu_r > 1.f) vu_r = 1.f;
    for (int i = 0; i < 6; i++) {
        float lv = active ? (vu_l * WTS[i]) : 0.f;
        float rv = active ? (vu_r * WTS[i]) : 0.f;
        int hl = S(4) + (int)(lv * S(24) + 0.5f);
        int hr = S(4) + (int)(rv * S(24) + 0.5f);
        if (hl > S(28)) hl = S(28);
        if (hr > S(28)) hr = S(28);
        int lx = cx - S(168) - i * S(9);
        int rx = cx + S(164) + i * S(9);
        int la = ((active && lv > 0.04f) ? 215 : 55) * alpha / 255;
        int ra = ((active && rv > 0.04f) ? 215 : 55) * alpha / 255;
        fill_round(lx, cy - hl / 2, S(4), hl, S(2), r, g, b, la);
        fill_round(rx, cy - hr / 2, S(4), hr, S(2), r, g, b, ra);
    }
}

/* V5: Dedicated low-contrast eye-friendly dark bedside view for Now Playing */
static void draw_now_dim(int song) {
    fill(0, 0, W, H, 4, 5, 8, 255);
    anim = 0;

    SDL_Color c_clock = { 210, 202, 190, 255 };
    SDL_Color c_title = { 205, 200, 192, 255 };
    SDL_Color c_sub   = { 138, 136, 134, 255 };
    SDL_Color c_dim   = { 96,  98,  106, 255 };
    SDL_Color c_sleep = { 118, 158, 206, 255 };

    /* Left column: small muted cover (no neon glow) + large warm bedside clock + battery + sleep timer */
    int cov_sz = S(260), cov_x = S(84), cov_y = S(68);
    int cov_cx = cov_x + cov_sz / 2;

    fill_round(cov_x, cov_y, cov_sz, cov_sz, S(14), 16, 18, 24, 255);
    if (song >= 0 && song < g_nsongs) {
        if (now_tex) { SDL_Rect d = { cov_x, cov_y, cov_sz, cov_sz }; SDL_RenderCopy(ren, now_tex, NULL, &d); }
        else if (th_state && song < th_n && th_state[song] == 2 && th_tex[song]) {
            SDL_Rect d = { cov_x, cov_y, cov_sz, cov_sz }; SDL_RenderCopy(ren, th_tex[song], NULL, &d);
        } else {
            draw_placeholder(cov_x, cov_y, cov_sz, 0);
        }
    } else {
        draw_placeholder(cov_x, cov_y, cov_sz, 0);
    }
    /* Gentle cover dim veil so bright artwork never glares in a dark room */
    fill_round(cov_x, cov_y, cov_sz, cov_sz, S(14), 0, 0, 0, 90);
    draw_round_outline(cov_x, cov_y, cov_sz, cov_sz, S(14), 1, 56, 60, 72, 200);

    /* Large warm-gray bedside clock */
    bat_update();
    time_t t = time(NULL); struct tm tmv; char cb[24];
    localtime_r(&t, &tmv);
    strftime(cb, sizeof cb, clock_12h ? "%I:%M %p" : "%H:%M", &tmv);
    draw_text(F_XL, cb, cov_cx, cov_y + cov_sz + S(32), S(320), 1, c_clock);

    /* Battery + queue position */
    int q_cur = -1, q_tot = engine_get_queue(NULL, 0, &q_cur);
    char meta_l[96] = "";
    if (bat_pct >= 0 && q_tot > 0 && q_cur >= 0) {
        snprintf(meta_l, sizeof(meta_l), TR("%d / %d  \xC2\xB7  电量 %d%%%s", "%d / %d  \xC2\xB7  Bat %d%%%s"),
                 q_cur + 1, q_tot, bat_pct, bat_chg ? "+" : "");
    } else if (bat_pct >= 0) {
        snprintf(meta_l, sizeof(meta_l), TR("电量 %d%%%s", "Battery %d%%%s"), bat_pct, bat_chg ? "+" : "");
    } else if (q_tot > 0 && q_cur >= 0) {
        snprintf(meta_l, sizeof(meta_l), "%d / %d", q_cur + 1, q_tot);
    }
    if (meta_l[0]) draw_text(F_S, meta_l, cov_cx, cov_y + cov_sz + S(98), S(340), 1, c_sub);

    /* Sleep timer countdown */
    {
        char sbadge[64];
        sleep_fmt_badge(SDL_GetTicks(), sbadge, sizeof(sbadge));
        if (sbadge[0]) {
            char sl[80];
            snprintf(sl, sizeof(sl), "zzZ  %s", sbadge);
            draw_text(F_S, sl, cov_cx, cov_y + cov_sz + S(136), S(340), 1, c_sleep);
        }
    }

    /* Right column: soft track metadata */
    int rx = cov_x + cov_sz + S(56), rw = W - rx - S(56), ry = S(128);
    if (song >= 0 && song < g_nsongs) {
        int th = draw_text_wrap(F_L, g_songs[song].title, rx, ry, rw, S(140), c_title);
        const char *ar = g_songs[song].artist[0] ? g_songs[song].artist : TR("未知艺人", "Unknown artist");
        draw_text(F_M, ar, rx, ry + th + S(16), rw, 0, c_sub);
        if (g_songs[song].album[0]) {
            draw_text(F_S, g_songs[song].album, rx, ry + th + S(58), rw, 0, c_dim);
        }
        /* Subtle current synced lyric line if available */
        if (g_lrc.count > 0 && g_lrc.synced) {
            int li = lyrics_find_index(&g_lrc, sn.elapsed + (double)g_lrc_offset);
            if (li >= 0 && li < g_lrc.count && g_lrc.lines[li].text[0]) {
                draw_text_wrap(F_M, g_lrc.lines[li].text, rx, ry + th + S(112), rw, S(96), c_sub);
            }
        }
    } else {
        draw_text(F_L, TR("未在播放", "Idle"), rx, ry, rw, 0, c_sub);
    }

    /* Bottom ultra-thin progress bar & minimal bedside hint */
    int bx = S(64), bw = W - S(128), by = H - S(64), bh = S(4);
    char t1[16], t2[16];
    fmt_time(sn.elapsed, t1); fmt_time(sn.dur, t2);
    const char *hint = sn.paused
        ? TR("已暂停  \xC2\xB7  双击 A 继续  \xC2\xB7  SELECT / B 退出暗屏", "Paused  \xC2\xB7  2xA Play  \xC2\xB7  SELECT / B Exit")
        : TR("暗夜床头  \xC2\xB7  双击 A 暂停  \xC2\xB7  SELECT / B 退出暗屏", "Bedside Mode  \xC2\xB7  2xA Pause  \xC2\xB7  SELECT / B Exit");
    draw_text(F_S, t1, bx, by - S(36), S(120), 0, c_sub);
    draw_text(F_S, hint, W / 2, by - S(36), bw - S(220), 1, c_dim);
    if (sn.dur > 0) draw_text(F_S, t2, bx + bw, by - S(36), S(120), 2, c_sub);

    fill_round(bx, by, bw, bh, bh / 2, 34, 36, 44, 255);
    double frac = (sn.dur > 0) ? (sn.elapsed / sn.dur) : 0.0;
    if (frac < 0.0) frac = 0.0; else if (frac > 1.0) frac = 1.0;
    int pw = (int)(bw * frac);
    if (pw > 0) fill_round(bx, by, pw < bh ? bh : pw, bh, bh / 2, 132, 146, 168, 255);
}

void draw_now(void) {
    int song = sn.valid ? sn.song : pending_song;
    update_now_art(song);
    if (g_lrc_view || platform_is_dim_mode()) lyrics_sync_for_song(song);
    if (platform_is_dim_mode()) {
        draw_now_dim(song);
        return;
    }
    { int r0, g0, b0; theme_rgb(0, 14, 14, 18, &r0, &g0, &b0); fill(0, 0, W, H, r0, g0, b0, 255); }
    if (blur_tex) {
        int side = W > H ? W : H;
        SDL_Rect d = { (W - side) / 2, (H - side) / 2, side, side };
        SDL_RenderCopy(ren, blur_tex, NULL, &d);
    }
    if (theme_cur > 0) fill(0, 0, W, H, (int)gcol[0] * 45 / 100, (int)gcol[1] * 45 / 100, (int)gcol[2] * 45 / 100, TINT_ALPHA);   /* other themes: veil in a darkened copy of the current glow color */
    else { int tr, tg, tb; theme_rgb(0, 0, 0, 0, &tr, &tg, &tb); fill(0, 0, W, H, tr, tg, tb, 120); }          /* default theme: plain dark veil */
    if (song < 0) { draw_text(F_L, TR("加载中...", "Loading..."), W / 2, H / 2, 0, 1, WHITE); return; }

    anim = 0;
    glow_target(pick_color(now_tex ? now_col : th_color(song)));
    glow_step();

    /* 5s idle minimal Now Playing UI interpolation (0.0 = full, 1.0 = minimal) */
    float ce = g_clean_t * g_clean_t * (3.0f - 2.0f * g_clean_t);
    float cf = 1.0f - ce * 1.55f;
    if (cf < 0.0f) cf = 0.0f;
    int ctrl_a = (int)(cf * 255.0f + 0.5f);
    int ctrl_slide = (int)(S(30) * ce + 0.5f);

    int top = S(24) + (int)(S(28) * ce + 0.5f), A = now_art_size(), ax = S(40);
    int bw = S(640) + (int)(S(200) * ce + 0.5f);
    int bx = (W - bw) / 2;
    int by = (H - S(152)) + (int)(S(96) * ce + 0.5f);
    int bh = S(8);

    draw_visualizer(ax + A / 2, top + A / 2, A);       /* over the blur, behind the art */

    fill_round(ax + S(6), top + S(8), A, A, S(16), 0, 0, 0, 95);
    fill_round(ax, top, A, A, S(16), 18, 20, 26, 255); /* opaque rounded backing prevents visualizer corner bleed */
    if (now_tex) { SDL_Rect d = { ax, top, A, A }; SDL_RenderCopy(ren, now_tex, NULL, &d); }
    else if (th_state[song] == 2) { SDL_Rect d = { ax, top, A, A }; SDL_RenderCopy(ren, th_tex[song], NULL, &d); }
    else draw_placeholder(ax, top, A, 1);
    glow_round(ax - 2, top - 2, A + 4, A + 4, S(18));

    int tx = ax + A + S(40), tw = W - tx - S(36), ty = top + S(28);
    int is_fav = fav_is_song(song);
    char tline[160];
    if (is_fav) snprintf(tline, sizeof(tline), "%s  \xE2\x99\xA5", g_songs[song].title);
    else snprintf(tline, sizeof(tline), "%s", g_songs[song].title);

    if (g_lrc_view) {
        draw_text_marquee(F_M, tline, tx, ty, tw, WHITE);
        const char *ar = g_songs[song].artist[0] ? g_songs[song].artist : TR("未知艺人", "Unknown artist");
        draw_text(F_S, ar, tx, ty + S(34), tw, 0, GRAY);
        int lrc_h = (by - S(18)) - (ty + S(74));
        if (lrc_h > S(80)) draw_now_lyrics(tx, ty + S(74), tw, lrc_h);
    } else {
        int h = draw_text_wrap(F_L, tline, tx, ty + S(12), tw, S(150), WHITE);
        const char *ar = g_songs[song].artist[0] ? g_songs[song].artist : TR("未知艺人", "Unknown artist");
        draw_text_marquee(F_M, ar, tx, ty + S(12) + h + S(12), tw, GRAY);

        int q_cur = -1;
        int q_tot = engine_get_queue(NULL, 0, &q_cur);
        char alb_line[200] = "";
        if (g_songs[song].album[0] && q_tot > 0 && q_cur >= 0) {
            snprintf(alb_line, sizeof(alb_line), "%s  \xC2\xB7  %d / %d", g_songs[song].album, q_cur + 1, q_tot);
        } else if (g_songs[song].album[0]) {
            snprintf(alb_line, sizeof(alb_line), "%s", g_songs[song].album);
        } else if (q_tot > 0 && q_cur >= 0) {
            snprintf(alb_line, sizeof(alb_line), "%d / %d", q_cur + 1, q_tot);
        }
        if (alb_line[0]) draw_text(F_S, alb_line, tx, ty + S(12) + h + S(52), tw, 0, DIM);

        /* V2: Real translucent rounded capsule for audio chain + compact side-by-side status pills */
        EngineAudioInfo ainfo;
        engine_get_audio_info(&ainfo);
        int pill_y = ty + S(12) + h + S(90);
        int pill_h = (fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24)) + S(8);
        if (pill_h < S(28)) pill_h = S(28);
        if (ainfo.playing_valid) {
            char sr_s[24], badge[128];
            fmt_rate_khz(ainfo.sample_rate, sr_s, sizeof(sr_s));
            if (ainfo.using_usb) {
                if (ainfo.os_is_native_dsd) {
                    char cb[48];
                    os_combo_badge(ainfo.os_out_mode, ainfo.os_filter, cb, sizeof(cb));
                    snprintf(badge, sizeof(badge), "USB DAC \xC2\xB7 Native %s \xC2\xB7 %s", cb, sr_s);
                    draw_pill_badge(tx, pill_y, tw, badge, (SDL_Color){ 205, 165, 255, 255 },
                                    34, 22, 58, 220, 180, 130, 255, 225);
                } else if (ainfo.os_is_dop) {
                    char cb[48];
                    os_combo_badge(ainfo.os_out_mode, ainfo.os_filter, cb, sizeof(cb));
                    snprintf(badge, sizeof(badge), "USB DAC \xC2\xB7 DoP %s \xC2\xB7 %s", cb, sr_s);
                    draw_pill_badge(tx, pill_y, tw, badge, (SDL_Color){ 115, 195, 255, 255 },
                                    16, 36, 58, 215, 100, 175, 255, 220);
                } else if (ainfo.os_out_mode != OS_OUT_OFF && ainfo.os_factor > 1) {
                    const OsFilterMeta *fm = os_filter_meta(ainfo.os_filter);
                    const char *bd_s = (ainfo.hw_bit_depth == 32 ? "32-bit" : (ainfo.hw_bit_depth == 24 ? "24-bit" : "16-bit"));
                    snprintf(badge, sizeof(badge), "USB DAC \xC2\xB7 %s%s \xC2\xB7 %s (%dx %s)",
                             bd_s, ainfo.direct_hw ? " hw" : "", sr_s, ainfo.os_factor, fm->short_badge);
                    draw_pill_badge(tx, pill_y, tw, badge, ACCENT,
                                    14, 42, 40, 210, ACCENT.r, ACCENT.g, ACCENT.b, 210);
                } else {
                    const char *bd_s = ainfo.is_float ? "32-bit Float"
                                     : (ainfo.hw_bit_depth == 32 ? "32-bit"
                                     : (ainfo.hw_bit_depth == 24 ? "24-bit" : "16-bit"));
                    snprintf(badge, sizeof(badge), "USB DAC \xC2\xB7 %s%s \xC2\xB7 %s",
                             bd_s, ainfo.direct_hw ? " hw" : "", sr_s);
                    draw_pill_badge(tx, pill_y, tw, badge, ACCENT,
                                    14, 42, 40, 210, ACCENT.r, ACCENT.g, ACCENT.b, 210);
                }
            } else {
                const char *cd = ainfo.src_codec[0] ? ainfo.src_codec : "PCM";
                if (ainfo.src_bit_depth > 0) snprintf(badge, sizeof(badge), "%s %d-bit \xC2\xB7 %s", cd, ainfo.src_bit_depth, sr_s);
                else snprintf(badge, sizeof(badge), "%s \xC2\xB7 %s", cd, sr_s);
                draw_pill_badge(tx, pill_y, tw, badge, GRAY,
                                26, 30, 42, 200, 125, 135, 155, 165);
            }
            pill_y += pill_h + S(10);
        }

        /* Compact secondary status pills (source codec/bit-depth, EQ, ReplayGain, Sleep timer, Lyrics hint) */
        int px = tx, pmax = tx + tw, gap = S(8);
        if (ainfo.playing_valid && ainfo.using_usb && ainfo.src_codec[0]) {
            char sb[40];
            if (ainfo.src_bit_depth > 0) snprintf(sb, sizeof(sb), "%s %d-bit", ainfo.src_codec, ainfo.src_bit_depth);
            else if (ainfo.src_bitrate_kbps > 0) snprintf(sb, sizeof(sb), "%s %dk", ainfo.src_codec, ainfo.src_bitrate_kbps);
            else snprintf(sb, sizeof(sb), "%s", ainfo.src_codec);
            int pw = draw_pill_badge(px, pill_y, pmax - px, sb, GRAY, 26, 30, 42, 195, 115, 125, 145, 150);
            if (pw > 0) px += pw + gap;
        }
        {
            UsbLinkState ust;
            usbaudio_link_get_state(&ust);
            int usb_eq_on = (ainfo.using_usb && ust.daemon_alive && ust.eq_enabled);
            int loc_eq_on = (engine_has_active_eq() && !engine_get_eq_bypass());
            if (usb_eq_on || loc_eq_on) {
                const char *eq_lbl = usb_eq_on ? "USB EQ" : "EQ";
                int need = chain_width(F_S, eq_lbl) + S(20);
                if (px > tx && px + need > pmax) { px = tx; pill_y += pill_h + S(8); }
                int pw = draw_pill_badge(px, pill_y, pmax - px, eq_lbl,
                                         (SDL_Color){ 120, 205, 255, 255 }, 20, 38, 60, 205, 100, 175, 255, 190);
                if (pw > 0) px += pw + gap;
            }
        }
        if (engine_get_replaygain_mode() != RG_OFF) {
            const char *rg_lbl = engine_get_replaygain_mode() == RG_ALBUM ? "RG Album" : "RG Track";
            int need = chain_width(F_S, rg_lbl) + S(20);
            if (px > tx && px + need > pmax) { px = tx; pill_y += pill_h + S(8); }
            int pw = draw_pill_badge(px, pill_y, pmax - px, rg_lbl,
                                     (SDL_Color){ 210, 180, 255, 255 }, 38, 28, 58, 200, 170, 130, 235, 180);
            if (pw > 0) px += pw + gap;
        }
        {
            char sbadge[64];
            sleep_fmt_badge(SDL_GetTicks(), sbadge, sizeof(sbadge));
            if (sbadge[0]) {
                char zlbl[80];
                snprintf(zlbl, sizeof(zlbl), "zzZ %s", sbadge);
                int need = chain_width(F_S, zlbl) + S(20);
                if (px > tx && px + need > pmax) { px = tx; pill_y += pill_h + S(8); }
                int pw = draw_pill_badge(px, pill_y, pmax - px, zlbl,
                                         (SDL_Color){ 135, 195, 255, 255 }, 20, 34, 58, 210, 100, 175, 255, 200);
                if (pw > 0) px += pw + gap;
            }
        }
        if (g_lrc.count > 0 && ctrl_a > 12) {
            const char *ll = TR("\xE2\x86\x91 歌词", "Up Lyrics");
            int need = chain_width(F_S, ll) + S(20);
            if (px > tx && px + need > pmax) { px = tx; pill_y += pill_h + S(8); }
            int lw = need > (pmax - px) ? (pmax - px) : need;
            if (lw > S(24)) {
                int rad = pill_h / 2;
                fill_round(px, pill_y, lw, pill_h, rad, 16, 40, 38, 195 * ctrl_a / 255);
                draw_round_outline(px, pill_y, lw, pill_h, rad, 1, ACCENT.r, ACCENT.g, ACCENT.b, 175 * ctrl_a / 255);
                draw_text_vcenter_a(F_S, ll, px + lw / 2, pill_y, pill_h, lw - S(14), 1, ACCENT, ctrl_a);
            }
        }
    }

    int seeking_now = (g_seek_pending && sn.valid && g_seek_song == sn.song);
    double show_el = seeking_now ? g_seek_target : sn.elapsed;
    fill_round(bx, by, bw, bh, bh / 2, 255, 255, 255, 55);
    double frac = sn.dur > 0 ? show_el / sn.dur : 0; if (frac < 0) frac = 0; if (frac > 1) frac = 1;
    int pw = (int)(bw * frac);
    if (pw > 0) {
        if (!grad_on()) {
            int pr = (int)gcol[0], pg = (int)gcol[1], pb_ = (int)gcol[2];
            if (pr + pg + pb_ < 60) { pr = ACCENT.r; pg = ACCENT.g; pb_ = ACCENT.b; }
            fill_round(bx, by, pw < bh ? bh : pw, bh, bh / 2, pr, pg, pb_, 255);
        } else {
            int segs = 32;
            for (int i = 0; i < segs; i++) {
                int x0 = bx + bw * i / segs, x1 = bx + bw * (i + 1) / segs, r, g, b;
                if (x0 >= bx + pw) break;
                if (x1 > bx + pw) x1 = bx + pw;
                grad_rgb((i + 0.5f) / segs, &r, &g, &b);
                fill_round(x0, by, x1 - x0, bh, (i == 0 || x1 == bx + pw) ? bh / 2 : 0, r, g, b, 255);
            }
        }
    }
    char t1[16], t2[16];
    fmt_time(show_el, t1); fmt_time(sn.dur, t2);
    /* Glowing white circular slider thumb + enlarged target time bubble during seek preview */
    {
        int thumb_x = bx + pw;
        if (thumb_x < bx + S(4)) thumb_x = bx + S(4);
        if (thumb_x > bx + bw - S(4)) thumb_x = bx + bw - S(4);
        int thumb_y = by + bh / 2;
        int tr_out = seeking_now ? S(15) : S(11);
        int tr_in  = seeking_now ? S(10) : S(7);
        int gr = (int)gcol[0], gg = (int)gcol[1], gb = (int)gcol[2];
        if (gr + gg + gb < 60) { gr = ACCENT.r; gg = ACCENT.g; gb = ACCENT.b; }
        fill_round(thumb_x - tr_out, thumb_y - tr_out, tr_out * 2, tr_out * 2, tr_out, gr, gg, gb, seeking_now ? 125 : 80);
        circle(thumb_x, thumb_y, tr_in, 255, 255, 255);
        if (seeking_now) {
            char sbub[48];
            int dsec = (int)lround(g_seek_target - sn.elapsed);
            snprintf(sbub, sizeof(sbub), "\xE2\x86\x92 %s (%+ds)", t1, dsec);
            int pw_b = chain_width(F_S, sbub) + S(24);
            int ph_b = (fonts[F_S] ? TTF_FontHeight(fonts[F_S]) : S(24)) + S(8);
            int rx = thumb_x - pw_b / 2;
            if (rx < bx) rx = bx;
            if (rx + pw_b > bx + bw) rx = bx + bw - pw_b;
            int ry_b = by - ph_b - S(14);
            fill_round(rx, ry_b, pw_b, ph_b, S(10), 22, 26, 36, 238);
            draw_round_outline(rx, ry_b, pw_b, ph_b, S(10), 1, gr, gg, gb, 220);
            draw_text_vcenter(F_S, sbub, rx + pw_b / 2, ry_b, ph_b, pw_b - S(10), 1, WHITE);
        }
    }
    draw_text(F_S, t1, bx, by + S(14), 0, 0, seeking_now ? ACCENT : GRAY);
    if (sn.dur > 0) draw_text(F_S, t2, bx + bw, by + S(14), 0, 2, GRAY);

    if (ctrl_a > 4) {
        int cy = H - S(86) + ctrl_slide, cx = W / 2, R = S(30);
        {
            float vl = 0.f, vr = 0.f;
            engine_get_vu(&vl, &vr);
            draw_vu_bars_a(cx, cy, vl, vr, sn.valid && !sn.paused && !sn.ended, ctrl_a);
        }
        tri_a(cx - S(118), cy, S(34), -1, 255, 255, 255, ctrl_a);
        fill(cx - S(118) - S(24), cy - S(17), S(5), S(34), 255, 255, 255, ctrl_a);
        circle_a(cx, cy, R, 255, 255, 255, ctrl_a);
        if (sn.paused) tri_a(cx, cy, S(32), 1, 20, 20, 24, ctrl_a);
        else { fill(cx - S(11), cy - S(14), S(7), S(28), 20, 20, 24, ctrl_a); fill(cx + S(4), cy - S(14), S(7), S(28), 20, 20, 24, ctrl_a); }
        tri_a(cx + S(118), cy, S(34), 1, 255, 255, 255, ctrl_a);
        fill(cx + S(118) + S(19), cy - S(17), S(5), S(34), 255, 255, 255, ctrl_a);

        icon_shuffle_a(bx + S(30), cy, sn.shuffle, ctrl_a);
        icon_repeat_a(bx + bw - S(30), cy, sn.repeat, ctrl_a);

        const char *hint = g_lrc_view
            ? ((g_lrc.count > 0 && !g_lrc.synced)
                ? TR("A 暂停   \xE2\x86\x91 封面   \xE2\x86\x93 翻行   L1/R1 切歌   左右 快进   MENU 菜单/说明   B 返回",
                     "A Play   Up Cover   Dn Scroll   L1/R1 Track   L/R Seek   MENU Menu/Help   B Back")
                : TR("A 暂停   \xE2\x86\x91 封面   \xE2\x86\x93 收藏   L1/R1 切歌   左右 快进   MENU 菜单/说明   B 返回",
                     "A Play   Up Cover   Dn Fav   L1/R1 Track   L/R Seek   MENU Menu/Help   B Back"))
            : TR("A 暂停   \xE2\x86\x91 歌词   \xE2\x86\x93 收藏   L1/R1 切歌   左右 快进   MENU 菜单/说明   B 返回",
                 "A Play   Up Lyrics   Dn Fav   L1/R1 Track   L/R Seek   MENU Menu/Help   B Back");
        draw_footer_pills_a(hint, H - S(38) + ctrl_slide / 2, S(36), 0, ctrl_a);
    }
}

void now_press(int bt) {
    switch (bt) {
    case BT_A:     engine_toggle_pause(); break;
    case BT_B:     scr = SCR_GRID; break;
    case BT_L1:    seek_cancel(); engine_prev(); break;
    case BT_R1:    seek_cancel(); engine_next(); break;
    case BT_LEFT:  seek_queue_delta(-10.0); break;
    case BT_RIGHT: seek_queue_delta(10.0); break;
    case BT_X:     engine_toggle_shuffle(); break;
    case BT_Y:     engine_cycle_repeat(); break;
    case BT_START: if (sn.valid) open_album_of(sn.song); break;
    case BT_UP:
        g_lrc_view = !g_lrc_view;
        settings_save();
        if (g_lrc_view) {
            if (g_lrc.count <= 0)
                ui_toast(TR("\xE2\x86\x91 歌词视图 (当前曲目暂无歌词)", "Up: Lyrics View (No lyrics)"));
            else if (g_lrc.synced)
                ui_toast(TR("\xE2\x86\x91 同步歌词视图 (再按上键返回封面)", "Up: Synced Lyrics (Up for Cover)"));
            else
                ui_toast(TR("\xE2\x86\x91 歌词视图 (下键向下翻行)", "Up: Lyrics View (Down to Scroll)"));
        } else {
            ui_toast(TR("\xE2\x86\x91 封面信息视图", "Up: Cover Info View"));
        }
        break;
    case BT_DOWN:
        if (g_lrc_view && g_lrc.count > 0 && !g_lrc.synced) {
            char msg[64];
            g_lrc_scroll = (g_lrc_scroll + 1) % g_lrc.count;
            snprintf(msg, sizeof(msg), TR("\xE2\x86\x93 歌词翻行 (%d / %d)", "Down: Lyrics Line %d / %d"),
                     g_lrc_scroll + 1, g_lrc.count);
            ui_toast(msg);
        } else if (sn.valid) {
            fav_toggle_song(sn.song);
        } else {
            ui_toast(TR("\xE2\x86\x93 暂无可收藏曲目", "Down: No active track"));
        }
        break;
    case BT_L2:    vis_mode = (vis_mode + 3) % 4; settings_save(); break;
    case BT_R2:    vis_mode = (vis_mode + 1) % 4; settings_save(); break;
    }
}
