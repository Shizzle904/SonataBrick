#define _GNU_SOURCE
#include "../app_state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ============================ screen & background lifecycle ============================ */
void wake(void) {
    if (!platform_is_screen_off()) return;
    platform_screen_wake();
    g_now_active_ms = SDL_GetTicks();
    dirty = 1;
}

void close_all_modals_safe(void) {
    if (theme_open) {
        theme_cur = theme_orig;
        theme_open = 0;
    }
    menu_open = 0;
    sub_open = 0;
    controls_open = 0;
    pick_open = 0;
    queue_open = 0;
    opt_popup_close();
}

void screen_off_enter(void) {
    close_all_modals_safe();
    platform_screen_off(ren);
}

/* In-place swap of bind-mounted /tmp/btaudio_rt/20-bluealsa.conf (MUST preserve inode!).
 * enable=1: pcm.bluealsa -> type null while SonataBrick streams LDAC on pcm.bluealsa_direct,
 *           so MainUI never deadlocks/crash-loops opening pcm.bluealsa on return to desktop.
 * enable=0: restore normal pcm.bluealsa -> bluealsa for MainUI/emulators. */
void set_bluealsa_bg_yield(int enable) {
    const char *src = enable ? "/tmp/btaudio_rt/20-bluealsa.bg.conf"
                             : "/tmp/btaudio_rt/20-bluealsa.normal.conf";
    const char *dst = "/tmp/btaudio_rt/20-bluealsa.conf";
    FILE *in = fopen(src, "rb");
    if (!in) return;
    char buf[16384];
    size_t n = fread(buf, 1, sizeof(buf), in);
    fclose(in);
    if (n == 0 || n >= sizeof(buf)) return;
    FILE *out = fopen(dst, "wb");
    if (!out) return;
    (void)fwrite(buf, 1, n, out);
    fflush(out);
    fclose(out);
}

void enter_bg(void) {
    close_all_modals_safe();
    g_poweroff_modal = 0;
    __atomic_store_n(&bg, 1, __ATOMIC_RELEASE);
    input_reset_state();
    if (platform_is_dim_mode()) set_dim_mode_with_eq(0);
    /* Release exclusive built-in audiocodec lock BEFORE MainUI restarts so desktop/games keep audio.
     * For Bluetooth background playback, switch pcm.bluealsa in-place to type null so MainUI opens
     * pcm.bluealsa cleanly in 0.1ms while SonataBrick continues streaming LDAC on pcm.bluealsa_direct! */
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);
    if (ainfo.out_route == ENGINE_ROUTE_BUILTIN_DIRECT) {
        apply_usb_audio_route(0);
    } else if (ainfo.out_route == ENGINE_ROUTE_BT) {
        set_bluealsa_bg_yield(1);
    }
    platform_leave_foreground();
    gfx_shutdown();
    artwork_cache_clear();
    unlink(UI_PATH);                       /* tells launch.sh to hand the screen back to the OS */
}

void leave_bg(void) {
    if (!__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) return;
    if (gfx_init() < 0) {
        gfx_shutdown();
        usleep(80000);
        if (gfx_init() < 0) {
            gfx_shutdown();
            unlink(UI_PATH);               /* never strand launch.sh waiting on a black screen */
            return;
        }
    }
    input_reset_state();
    __atomic_store_n(&bg, 0, __ATOMIC_RELEASE);
    dirty = 1;
    menu_open = 0;
    platform_enter_foreground();
    set_bluealsa_bg_yield(0);
    /* MainUI has exited before launch.sh ran: reclaim built-in exclusive direct route if not on USB DAC */
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);
    if (ainfo.out_route == ENGINE_ROUTE_DMIX) {
        apply_usb_audio_route(0);
    }
    scr = sn.valid ? SCR_NOW : SCR_GRID;
}

/* ============================ P8: non-blocking USB Music (MTP) toggle ============================ */
static Uint32 g_usb_toggle_t0 = 0;
static int    g_usb_toggle_starting = 0;
static int    g_usb_toggle_was_on = 0;

void usb_toggle(void) {
    if (g_usb_toggling) {
        ui_toast(g_usb_toggle_starting
                 ? TR("正在启动 USB 传歌模式...", "Starting USB Music mode...")
                 : TR("正在停止 USB 传歌模式...", "Stopping USB Music mode..."));
        return;
    }
    int starting = !usb_on;
    g_usb_toggle_was_on = usb_on;
    g_usb_toggle_starting = starting;
    g_usb_toggle_t0 = SDL_GetTicks();
    g_usb_toggling = 1;

    FILE *bf = fopen("/tmp/vibe.usbbusy", "w");
    if (bf) fclose(bf);
    char cmd[112];
    snprintf(cmd, sizeof cmd, "sh ./usbmusic.sh %s >> app.log 2>&1 &", starting ? "start" : "stop");
    if (system(cmd)) {}

    ui_toast(starting ? TR("正在启动 USB 传歌模式...", "Starting USB Music mode...")
                      : TR("正在停止 USB 传歌模式...", "Stopping USB Music mode..."));
    dirty = 1;
}

void usb_toggle_poll(Uint32 now) {
    if (!g_usb_toggling) return;
    int busy = (access("/tmp/vibe.usbbusy", F_OK) == 0);
    int timed_out = ((Uint32)(now - g_usb_toggle_t0) >= 25000u);
    if (busy && !timed_out) return;

    g_usb_toggling = 0;
    if (timed_out && busy) unlink("/tmp/vibe.usbbusy");
    usb_on = (access("/tmp/vibe.usb", F_OK) == 0);
    if (g_usb_toggle_was_on && !usb_on) usb_dirty = 1;

    if (timed_out && busy) {
        ui_toast(TR("USB 传歌模式切换超时", "USB Music mode timed out"));
    } else if (usb_on) {
        ui_toast(TR("USB 传歌模式已开启", "USB Music mode enabled"));
    } else {
        ui_toast(TR("USB 传歌模式已关闭", "USB Music mode stopped"));
    }
    dirty = 1;
}

/* ============================ library scan & playback actions ============================ */
void scan_cb(int n) {
    static Uint32 last_ms = 0;
    Uint32 now = SDL_GetTicks();
    if (last_ms && now - last_ms < 120u) return;
    last_ms = now | 1;
    SDL_PumpEvents();
    SDL_SetRenderDrawColor(ren, 18, 18, 22, 255);
    SDL_RenderClear(ren);
    char b[64];
    snprintf(b, sizeof b, TR("正在扫描曲库... %d", "Scanning library... %d"), n);
    draw_text(F_L, b, W / 2, H / 2 - S(20), 0, 1, WHITE);
    SDL_RenderPresent(ren);
}

void rescan_library(void) {
    search_reset();
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderClear(ren);
    draw_text(F_L, TR("正在扫描曲库...", "Rescanning..."), W / 2, H / 2 - S(20), 0, 1, WHITE);
    SDL_RenderPresent(ren);
    engine_reset();                                   /* playback stops: song indices are about to change */
    art_loader_quiesce();
    lib_scan(music_root, "cache/library2.tsv", scan_cb);
    browse_free();
    browse_build();
    fav_invalidate();
    folder_invalidate();
    lyrics_free(&g_lrc);
    g_lrc_song = -1;
    g_lrc_scroll = 0;
    seek_cancel();
    art_loader_thumbs_realloc();
    engine_resize();
    vd = 0;
    pending_song = -1;
    scr = SCR_GRID;
    usb_dirty = 0;
    reset_roots();
    vs[0] = saved_root[tab];
    search_reset();
    dirty = 1;
}

/* Play an album from track `startpos`; the queue then continues through the rest of the
   library (next albums...), and shuffle draws from the whole library. */
void play_album_seek(int album, int track, double seek) {
    if (g_nalbums <= 0 || g_nsongs <= 0 || album < 0 || album >= g_nalbums) return;
    if (g_albums[album].n <= 0) return;
    if (track < 0 || track >= g_albums[album].n) track = 0;
    int *q = malloc((size_t)g_nsongs * sizeof(int));
    if (!q) return;
    int k = 0;
    for (int t = 0; t < g_nalbums; t++) {
        Album *A = &g_albums[(album + t) % g_nalbums];
        for (int j = 0; j < A->n; j++) q[k++] = A->songs[j];
    }
    pending_song = g_albums[album].songs[track];
    engine_start_queue_seek(q, k, track, seek);
    free(q);
    q_kind = 2;
    rs_valid = 0;
    scr = SCR_NOW;
}

void play_album(int album, int track) {
    play_album_seek(album, track, 0.0);
}

/* Resume what was playing when the Brick was switched off (Y on the browse screens, before playing anything else). */
void resume_playback(void) {
    if (g_nsongs <= 0) return;
    int song = browse_find_song_by_path(rs_path);
    rs_valid = 0;
    if (song < 0) return;
    engine_set_modes(rs_shuffle, rs_repeat);
    pending_song = song;
    if (rs_kind == 4 && rs_pl_name[0]) {
        for (int pi = 0; pi < npl; pi++) {
            if (!strcmp(pls[pi].name, rs_pl_name)) {
                plv_rebuild(pi);
                if (plv_n > 0) {
                    int p = 0;
                    for (int j = 0; j < plv_n; j++) if (plv_song[j] == song) { p = j; break; }
                    engine_start_queue_seek(plv_song, plv_n, p, rs_pos);
                    q_kind = 4;
                    snprintf(q_pl_name, sizeof(q_pl_name), "%s", pls[pi].name);
                    scr = SCR_NOW;
                    return;
                }
            }
        }
    }
    if (rs_kind == 5) {
        int *dir_songs = NULL;
        int dn = browse_collect_dir_songs(music_root, rs_folder_dir, &dir_songs);
        if (dn > 0 && dir_songs) {
            int p = 0;
            for (int j = 0; j < dn; j++) if (dir_songs[j] == song) { p = j; break; }
            engine_start_queue_seek(dir_songs, dn, p, rs_pos);
            free(dir_songs);
            q_kind = 5;
            snprintf(q_folder_dir, sizeof(q_folder_dir), "%s", rs_folder_dir);
            scr = SCR_NOW;
            return;
        }
        free(dir_songs);
    }
    if (rs_kind == 2) {
        for (int a = 0; a < g_nalbums; a++)
            for (int t = 0; t < g_albums[a].n; t++)
                if (g_albums[a].songs[t] == song) { play_album_seek(a, t, rs_pos); return; }
    }
    if (rs_kind == 3) {
        engine_start_queue_seek(NULL, 0, song, rs_pos);
        q_kind = 3;
    } else {
        int p = 0;
        while (p < g_nsongs && g_sorted[p] != song) p++;
        engine_start_queue_seek(g_sorted, g_nsongs, p < g_nsongs ? p : 0, rs_pos);
        q_kind = 1;
    }
    scr = SCR_NOW;
}

/* Opens the album that contains `song` in the Albums tab (as if you had drilled into it). */
void open_album_of(int song) {
    for (int a = 0; a < g_nalbums; a++)
        for (int t = 0; t < g_albums[a].n; t++)
            if (g_albums[a].songs[t] == song) {
                saved_root[tab] = vs[0];
                tab = 0;
                vs[0] = saved_root[0];
                vs[0].kind = VK_ALBUMS;
                vs[0].sel = a;
                vd = 1;
                vs[1] = (View){ VK_ALBUM_SONGS, a, t, 0 };
                scr = SCR_GRID;
                return;
            }
}

/* ============================ U1: Sleep Timer ============================ */
const char *sleep_mode_label(int m) {
    switch (m) {
    case SLEEP_15M:   return TR("15 分钟", "15 min");
    case SLEEP_30M:   return TR("30 分钟", "30 min");
    case SLEEP_45M:   return TR("45 分钟", "45 min");
    case SLEEP_60M:   return TR("60 分钟", "60 min");
    case SLEEP_TRACK: return TR("播完本曲", "End of Track");
    case SLEEP_ALBUM: return TR("播完本专辑", "End of Album");
    default:          return TR("关闭", "Off");
    }
}

void sleep_set_mode(int m) {
    if (m < 0 || m >= SLEEP_COUNT) m = SLEEP_OFF;
    g_sleep_mode = m;
    g_sleep_end_ms = 0;
    engine_set_master_gain(app_base_master_gain());
    engine_set_stop_after(0, NULL);
    static const Uint32 MINS_MS[5] = { 0, 15u * 60000u, 30u * 60000u, 45u * 60000u, 60u * 60000u };
    if (m >= SLEEP_15M && m <= SLEEP_60M) {
        g_sleep_end_ms = SDL_GetTicks() + MINS_MS[m];
    } else if (m == SLEEP_TRACK) {
        engine_set_stop_after(1, NULL);
    } else if (m == SLEEP_ALBUM) {
        const char *alb = (sn.valid && sn.song >= 0 && sn.song < g_nsongs) ? g_songs[sn.song].album : "";
        engine_set_stop_after(2, alb);
    }
}

void sleep_fmt_badge(Uint32 now, char *out, size_t n) {
    out[0] = '\0';
    if (g_sleep_mode == SLEEP_OFF) return;
    if (g_sleep_mode == SLEEP_TRACK) { snprintf(out, n, "%s", TR("定时: 本曲后", "Sleep: Track")); return; }
    if (g_sleep_mode == SLEEP_ALBUM) { snprintf(out, n, "%s", TR("定时: 本专后", "Sleep: Album")); return; }
    if (g_sleep_end_ms != 0 && (int32_t)(g_sleep_end_ms - now) > 0) {
        Uint32 rem = (g_sleep_end_ms - now + 999u) / 1000u;
        snprintf(out, n, "zzZ %u:%02u", (unsigned)(rem / 60u), (unsigned)(rem % 60u));
    }
}

static void sleep_finish_now(void) {
    g_sleep_mode = SLEEP_OFF;
    g_sleep_end_ms = 0;
    engine_set_pause(1);
    engine_set_master_gain(app_base_master_gain());
    resume_save();
    if (!__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) {
        ui_toast(TR("睡眠定时已到，已暂停播放", "Sleep timer ended — paused"));
        if (!platform_is_screen_off()) screen_off_enter();
        dirty = 1;
    }
}

/* Sleep timer tick (15s linear fade-out, pause, LED/screen off) */
void sleep_tick(Uint32 now) {
    if (engine_consume_sleep_stop()) {
        sleep_finish_now();
        return;
    }
    if (g_sleep_mode >= SLEEP_15M && g_sleep_mode <= SLEEP_60M && g_sleep_end_ms != 0) {
        if ((int32_t)(g_sleep_end_ms - now) <= 0) {
            sleep_finish_now();
        } else {
            Uint32 rem = g_sleep_end_ms - now;
            float base_g = app_base_master_gain();
            if (rem <= 15000u) {
                engine_set_master_gain(base_g * ((float)rem / 15000.0f));
            } else {
                engine_set_master_gain(base_g);
            }
        }
    }
}

/* ============================ U4: Lyrics helper ============================ */
void lyrics_sync_for_song(int song) {
    if (song == g_lrc_song) return;
    lyrics_free(&g_lrc);
    g_lrc_song = song;
    g_lrc_scroll = 0;
    if (song >= 0 && song < g_nsongs) {
        lyrics_load_for_song(g_songs[song].path, &g_lrc);
    }
}

/* ============================ U6: Folder cache helper ============================ */
void folder_invalidate(void) {
    free(g_fent);
    g_fent = NULL;
    g_nfent = 0;
    g_fent_dir[0] = '\x01';
    g_fent_dir[1] = '\0';
}

void folder_ensure_loaded(const char *rel_dir) {
    const char *want = rel_dir ? rel_dir : "";
    if (strcmp(g_fent_dir, want) == 0) return;
    free(g_fent);
    g_fent = NULL;
    g_nfent = browse_list_dir(music_root, want, &g_fent);
    snprintf(g_fent_dir, sizeof(g_fent_dir), "%s", want);
}

/* ============================ U8: Audio route (USB / Built-in Direct / Bg Dmix) & Dim EQ ============================ */
static int g_dim_eq_saved_is_builtin = 0;

float app_base_master_gain(void) {
    static const float k_bt_gain_tbl[4] = { 1.0f, 1.41f, 2.0f, 2.82f };
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);
    if (ainfo.out_route != ENGINE_ROUTE_BT) return 1.0f;
    int idx = g_bt_gain_mode;
    if (idx < 0) idx = 0;
    if (idx > 3) idx = 3;
    return k_bt_gain_tbl[idx];
}

void sync_bt_master_gain(void) {
    /* Don't override active 15s sleep fade-out; sleep_tick() scales from app_base_master_gain() */
    if (g_sleep_mode >= SLEEP_15M && g_sleep_mode <= SLEEP_60M && g_sleep_end_ms != 0) {
        Uint32 now = SDL_GetTicks();
        if ((int32_t)(g_sleep_end_ms - now) > 0 && (g_sleep_end_ms - now) <= 15000u) return;
    }
    engine_set_master_gain(app_base_master_gain());
}

void sync_builtin_eq_bypass(void) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    EngineAudioInfo ainfo;
    engine_get_audio_info(&ainfo);
    if (ainfo.out_route == ENGINE_ROUTE_BT) {
        /* BlueALSA does not pass through usbeq; keep player's built-in 10-band EQ active */
        engine_set_eq_bypass(0);
        return;
    }
    int active_global_eq = (ainfo.out_route == ENGINE_ROUTE_USB)
                           ? ust.eq_enabled
                           : ust.builtin_eq_enabled;
    int bypass = (g_usb_cfg.auto_bypass_builtin_eq &&
                  usbaudio_link_is_eq_ready(&g_usb_cfg) &&
                  active_global_eq) ? 1 : 0;
    engine_set_eq_bypass(bypass);
}

void apply_usb_audio_route(int force_pause) {
    UsbLinkState ust;
    usbaudio_link_get_state(&ust);
    EngineAudioConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    if (g_usb_cfg.enabled && ust.daemon_alive && ust.connected && ust.card_index >= 0) {
        /* Priority 1: External USB DAC exclusive direct (PCM up to 384 kHz + Native DSD / DoP) */
        if (os_out_meta(g_os_out_mode)->is_dsd && ust.eq_enabled && !ust.sw_vol_fallback) {
            usbaudio_link_set_eq_enabled_for(0, 0);
            ui_toast(TR("DSD 模式已自动旁路 USB EQ", "USB EQ auto-bypassed for DSD"));
        }
        cfg.out_route = ENGINE_ROUTE_USB;
        cfg.use_usb = 1;
        cfg.allow_dsd = 1;
        cfg.card_index = ust.card_index;
        cfg.hi_res_32bit = g_usb_cfg.hi_res_32bit;
        cfg.native_rate = g_usb_cfg.native_rate;
        cfg.sw_vol_fallback = ust.sw_vol_fallback;
        cfg.oversample_out_mode = g_os_out_mode;
        cfg.oversample_filter = g_os_filter;
        cfg.oversample_mult = g_os_mult;
        cfg.oversample_dsd_mode = g_os_dsd_mode;
        cfg.oversample_headroom = g_os_headroom;
        cfg.dac_fmt_mask = ust.dac_fmt_mask;
        cfg.max_native_dsd_osr = ust.max_native_dsd_osr;
        int nr = ust.num_supported_rates;
        if (nr > ENGINE_MAX_USB_RATES) nr = ENGINE_MAX_USB_RATES;
        cfg.num_supported_rates = nr;
        for (int i = 0; i < nr; i++) cfg.supported_rates[i] = ust.supported_rates[i];
    } else if (ust.bt_connected && ust.bt_sample_rate >= 8000) {
        /* Priority 2: Bluetooth HD Audio via BlueALSA (supports HQPlayer oversampling -> LDAC 96k/24b, aptX-HD 48k/24b) */
        cfg.out_route = ENGINE_ROUTE_BT;
        cfg.use_usb = 0;
        cfg.allow_dsd = 0;
        cfg.card_index = -1;
        cfg.hi_res_32bit = g_usb_cfg.hi_res_32bit;
        cfg.native_rate = 1;
        cfg.sw_vol_fallback = 0;
        cfg.oversample_out_mode = g_os_out_mode;
        cfg.oversample_filter = g_os_filter;
        cfg.oversample_mult = g_os_mult;
        cfg.oversample_dsd_mode = OS_DSD_MODE_NATIVE;
        cfg.oversample_headroom = g_os_headroom;
        cfg.bt_hw_bits = (ust.bt_bit_depth >= 24) ? 24 : 16;
        cfg.dac_fmt_mask = (cfg.bt_hw_bits >= 24)
            ? (ENGINE_DAC_FMT_S16 | ENGINE_DAC_FMT_S24 | ENGINE_DAC_FMT_S32)
            : ENGINE_DAC_FMT_S16;
        cfg.max_native_dsd_osr = 0;
        cfg.supported_rates[0] = ust.bt_sample_rate;
        cfg.num_supported_rates = 1;
        snprintf(cfg.bt_codec, sizeof(cfg.bt_codec), "%s", ust.bt_codec[0] ? ust.bt_codec : "A2DP");
    } else if (!bg && ust.builtin_card_index >= 0) {
        /* Priority 2: Built-in audiocodec foreground exclusive lossless direct (Route A: S24_LE, no DSD) */
        cfg.out_route = ENGINE_ROUTE_BUILTIN_DIRECT;
        cfg.use_usb = 0;
        cfg.allow_dsd = 0;
        cfg.card_index = ust.builtin_card_index;
        cfg.hi_res_32bit = g_usb_cfg.hi_res_32bit;
        cfg.native_rate = g_usb_cfg.native_rate;
        cfg.sw_vol_fallback = 0;
        cfg.oversample_out_mode = g_os_out_mode;
        cfg.oversample_filter = g_os_filter;
        cfg.oversample_mult = g_os_mult;
        cfg.oversample_dsd_mode = OS_DSD_MODE_NATIVE;
        cfg.oversample_headroom = g_os_headroom;
        cfg.dac_fmt_mask = ust.builtin_fmt_mask ? ust.builtin_fmt_mask : (ENGINE_DAC_FMT_S16 | ENGINE_DAC_FMT_S24);
        cfg.max_native_dsd_osr = 0;
        int nr = ust.num_builtin_rates;
        if (nr > ENGINE_MAX_USB_RATES) nr = ENGINE_MAX_USB_RATES;
        cfg.num_supported_rates = nr;
        for (int i = 0; i < nr; i++) cfg.supported_rates[i] = ust.builtin_rates[i];
    } else {
        /* Priority 3: Background PlaybackDmix fallback (shared with MainUI & games) */
        cfg.out_route = ENGINE_ROUTE_DMIX;
        cfg.use_usb = 0;
        cfg.allow_dsd = 0;
        cfg.card_index = -1;
    }
    engine_reconfigure_audio(&cfg, force_pause);
    if (__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) {
        EngineAudioInfo post_info;
        engine_get_audio_info(&post_info);
        set_bluealsa_bg_yield(post_info.out_route == ENGINE_ROUTE_BT ? 1 : 0);
    }
    sync_builtin_eq_bypass();
    sync_bt_master_gain();
}

void set_dim_mode_with_eq(int on) {
    int was_dim = platform_is_dim_mode();
    platform_set_dim_mode(on);
    if (on && !was_dim) {
        EngineAudioInfo ainfo;
        engine_get_audio_info(&ainfo);
        if (ainfo.out_route != ENGINE_ROUTE_BT &&
            g_usb_cfg.dim_eq_preset != USB_DIM_EQ_NONE && usbaudio_link_is_eq_ready(&g_usb_cfg)) {
            const char *target_id = usbaudio_link_dim_eq_preset_id(g_usb_cfg.dim_eq_preset);
            if (target_id) {
                UsbLinkState ust;
                usbaudio_link_get_state(&ust);
                int is_bi = !ust.connected;
                g_dim_eq_saved_is_builtin = is_bi;
                snprintf(g_dim_eq_saved_id, sizeof(g_dim_eq_saved_id), "%s",
                         is_bi ? ust.builtin_active_preset_id : ust.active_preset_id);
                if (usbaudio_link_select_preset_by_id_for(is_bi, target_id) != 0) {
                    g_dim_eq_saved_id[0] = '\0';
                }
            }
        }
    } else if (!on && was_dim) {
        if (usbaudio_link_daemon_alive() && g_dim_eq_saved_id[0]) {
            usbaudio_link_select_preset_by_id_for(g_dim_eq_saved_is_builtin, g_dim_eq_saved_id);
        }
        g_dim_eq_saved_id[0] = '\0';
    }
}
