#define _GNU_SOURCE
#include "app_state.h"

#include <math.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* ============================ Global Shared State ============================ */
UiLang g_ui_lang = LANG_ZH;

int           scr = SCR_GRID, dirty = 1, pending_song = -1, anim = 0;
int           bg = 0, dbg = 0;
volatile sig_atomic_t want_quit = 0;
int           g_keep_awake_cfg = 1;
int           menu_open = 0, menu_col = 0, menu_sel = 0;
int           menu_l_ids[14], menu_l_n = 0, menu_r_ids[14], menu_r_n = 0;
int           menu_target_song = -1;
int           sub_open = 0, sub_sel = 0, sub_ids[12], sub_n = 0;
int           controls_open = 0, controls_scroll = 0;
int           theme_open = 0, theme_sel = 0, theme_top = 0, theme_orig = 0;
int           pick_open = 0, pick_sel = 0, pick_top = 0;
int           queue_open = 0, queue_sel = 0, queue_top = 0;
int          *g_qbuf = NULL, g_qbuf_n = 0, g_qbuf_cur = -1;
int           g_poweroff_modal = 0, g_poweroff_sel = 0;
int           eq_ret_scr = SCR_NOW;
Uint32        g_now_active_ms = 0, g_clean_last_ms = 0;
float         g_clean_t = 0.0f;
int           g_clean_animating = 0;
Uint32        g_dim_last_a_ms = 0;
char          g_dim_eq_saved_id[32] = "";
UsbLinkConfig g_usb_cfg = { 1, 1, 1, USB_HOTPLUG_MODE_FULL, USB_DIM_EQ_NONE, 1 };
OsOutMode     g_os_out_mode = OS_OUT_OFF;
OsFilter      g_os_filter = OS_FLT_SOXR_LIN;
OsMult        g_os_mult = OS_MULT_4X;
OsDsdMode     g_os_dsd_mode = OS_DSD_MODE_NATIVE;
int           g_os_headroom = OS_HR_TRUE_PEAK;
int           g_bt_gain_mode = 0;
UsbDacDetail  g_dac_detail;
int           g_dac_detail_scroll = 0;
int           g_usb_sel = 0, g_usb_prev_scr = SCR_GRID;
const char   *music_root = DEFAULT_MUSIC;
int           q_kind = 0;
char          q_pl_name[64], rs_pl_name[64];
char          q_folder_dir[512], rs_folder_dir[512];
int           rs_valid = 0, rs_kind = 0, rs_shuffle = 0, rs_repeat = 0;
double        rs_pos = 0.0;
char          rs_path[512];
Uint32        last_input = 0;
int           usb_on = 0, usb_dirty = 0;
int           g_usb_toggling = 0;
int           vis_mode = 0;
int           g_sleep_mode = SLEEP_OFF;
Uint32        g_sleep_end_ms = 0;
Lyrics        g_lrc;
int           g_lrc_song = -1, g_lrc_view = 0, g_lrc_scroll = 0;
float         g_lrc_offset = 0.0f;
int           g_usb_launching = 0, g_usb_launch_enter_scr = 0;
volatile int  g_tag_saving = 0;
volatile int  g_tag_save_rc = 0;
char          g_tag_save_err[160] = "";
pthread_t     g_tag_thr;
int           g_tag_thr_active = 0;
char          g_dir_stack[8][512];
FolderEntry  *g_fent = NULL;
int           g_nfent = 0;
char          g_fent_dir[512] = "\x01";
char          g_jump_char[8] = "";
Uint32        g_jump_t = 0;
Snap          sn;
Uint32        ev_base = 0;
int           g_cols = 4, g_rows = 2, g_T = 0, g_gx = 0, g_x0 = 0, g_rowh = 0, g_vis = 2, g_lrow = 104, g_lvis = 6;

/* ============================ Signals & Teardown ============================ */
static void on_sig(int s) { (void)s; want_quit = 1; }

static void on_crash_sig(int sig) {
    char buf[48] = "[SonataBrick] FATAL SIGNAL ";
    int n = 27;
    if (sig >= 10) buf[n++] = (char)('0' + (sig / 10) % 10);
    buf[n++] = (char)('0' + (sig % 10));
    buf[n++] = '\n';
    if (write(2, buf, (size_t)n) < 0) {}
    _exit(128 + sig);
}

static int g_cleaned_up = 0;
void cleanup(void) {
    if (g_cleaned_up) return;
    g_cleaned_up = 1;
    input_threads_stop();
    usbaudio_link_shutdown();
    dl_shutdown();
    resume_save();
    if (platform_is_dim_mode()) set_dim_mode_with_eq(0);
    if (usb_on || g_usb_toggling) {
        if (system("sh ./usbmusic.sh stop >> app.log 2>&1")) {}
        unlink("/tmp/vibe.usbbusy");
    }
    platform_leave_foreground();
    platform_keep_awake_shutdown();
    platform_cpu_shutdown();
    platform_led_shutdown();
    platform_restore_brightness();
    art_loader_stop();
    if (g_tag_thr_active) { pthread_join(g_tag_thr, NULL); g_tag_thr_active = 0; }
    lyrics_free(&g_lrc);
    folder_invalidate();
    free(g_qbuf); g_qbuf = NULL;
    engine_shutdown();
    /* Let BlueALSA finish tearing down the A2DP PCM FIFO before MainUI re-opens bluealsa,
     * and always restore pcm.bluealsa from bg null-yield back to normal bluealsa. */
    usleep(80000);
    set_bluealsa_bg_yield(0);
    gfx_shutdown();
    art_loader_free_all();
    pl_free_all();
    browse_free();
    artwork_cache_clear();
    free(g_songs); g_songs = NULL; g_nsongs = 0;
    TTF_Quit();
    SDL_Quit();
    unlink(PID_PATH);
    unlink(CTL_PATH);
    unlink(UI_PATH);
}

/* ============================ Main Entrypoint ============================ */
int main(int argc, char **argv) {
    /* Helper for usbmusic.sh on Stock OS BusyBox (which lacks the 'unshare' binary):
       creates a private mount namespace, bind-mounts Music onto /mnt/UDISK, and execs MtpDaemon. */
    if (argc >= 3 && !strcmp(argv[1], "--mtp-ns")) {
        if (unshare(CLONE_NEWNS) != 0) {
            perror("unshare(CLONE_NEWNS)");
            return 1;
        }
        if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) != 0) {
            perror("mount(MS_PRIVATE)");
            return 1;
        }
        if (mount(argv[2], "/mnt/UDISK", NULL, MS_BIND, NULL) != 0) {
            perror("mount(MS_BIND)");
            return 1;
        }
        execl("/usr/sbin/MtpDaemon", "MtpDaemon", "-D", (char *)NULL);
        perror("execl(MtpDaemon)");
        return 127;
    }
    (void)argc; (void)argv;
    signal(SIGTERM, on_sig); signal(SIGINT, on_sig); signal(SIGPIPE, SIG_IGN);
    signal(SIGSEGV, on_crash_sig); signal(SIGABRT, on_crash_sig);
    signal(SIGBUS, on_crash_sig);  signal(SIGFPE, on_crash_sig);

    dbg = getenv("MP_DEBUG") != NULL || access("debug", F_OK) == 0;
    lib_init();
    load_buttons();
    themes_init();
    settings_load();
    platform_keep_awake_set(g_keep_awake_cfg);
    engine_set_vu_enabled(platform_led_get_mode() == LED_MODE_VU);
    if (SDL_Init(SDL_INIT_AUDIO | SDL_INIT_EVENTS | SDL_INIT_TIMER) < 0) return 1;
    TTF_Init();
    ev_base = SDL_RegisterEvents(1);

    input_threads_start();
    FILE *pf = fopen(PID_PATH, "w");
    if (pf) { fprintf(pf, "%d\n", (int)getpid()); fclose(pf); }

    if (gfx_init() < 0) { cleanup(); return 1; }
    platform_enter_foreground();

    if (getenv("MUSIC_DIR")) music_root = getenv("MUSIC_DIR");
    char cwd[400] = ".";
    if (getcwd(cwd, sizeof cwd)) {}
    dl_init(cwd, music_root);
    usbaudio_link_init();
    sync_builtin_eq_bypass();
    atexit(cleanup);

    mkdir("cache", 0755);
    scan_cb(0);
    lib_scan(music_root, "cache/library2.tsv", scan_cb);
    browse_build();
    pl_load();
    resume_load();
    if (g_nsongs == 0) {
        tab = 5;
        ui_toast(TR("曲库为空：可使用「下载」或 MENU→USB 传歌导入音乐",
                    "No music yet: use Download tab or MENU > USB mode"));
    }
    reset_roots();
    vs[0] = saved_root[tab];
    art_loader_thumbs_realloc();

    if (engine_init() < 0) {
        SDL_SetRenderDrawColor(ren, 18, 18, 22, 255); SDL_RenderClear(ren);
        draw_text(F_L, TR("音频设备初始化失败", "Audio failed to open"), W / 2, H / 2, 0, 1, WHITE);
        SDL_RenderPresent(ren); SDL_Delay(3000); cleanup(); return 1;
    }
    apply_usb_audio_route(0);
    alog("==== start: %s", engine_audio_info());
    art_loader_start();

    Uint32 last_draw = 0;
    while (!want_quit) {
        int scr_off = platform_is_screen_off();
        Uint32 loop_now = SDL_GetTicks();
        int mq_wait = 1000;
        if (g_marquee_next_ms && !platform_is_dim_mode()) {
            int32_t d = (int32_t)(g_marquee_next_ms - loop_now);
            mq_wait = d <= 0 ? 1 : (d < 1000 ? (int)d : 1000);
        }
        int sleep_fading = (g_sleep_mode >= SLEEP_15M && g_sleep_mode <= SLEEP_60M &&
                            g_sleep_end_ms != 0 && (int32_t)(g_sleep_end_ms - loop_now) <= 16000);
        /* P8: Relaxed power-key poll cadence (200ms screen-off / 250ms idle vs 60ms/80ms) */
        int to = bg ? (sleep_fading ? 100 : 2000)
               : scr_off ? (sleep_fading ? 60 : (platform_keep_awake_get() ? 200 : 500))
               : (any_held() || anim || g_seek_pending || g_clean_animating) ? 16
               : art_loader_busy() ? 20
               : (g_usb_launching || g_usb_toggling || __atomic_load_n(&g_tag_saving, __ATOMIC_RELAXED) || sleep_fading) ? 100
               : (on_dl() && dl_busy()) ? 200
               : (scr == SCR_NOW && !sn.paused) ? ((vis_mode && !platform_is_dim_mode()) ? vis_ms / 2 : (g_lrc_view ? 150 : 250))
               : (mini_bar_active() && !sn.paused) ? 250
               : (platform_keep_awake_get() ? 250 : 1000);
        if (!bg && !scr_off && g_marquee_next_ms && !platform_is_dim_mode() && mq_wait < to) to = mq_wait;

        SDL_Event e;
        int got = SDL_WaitEventTimeout(&e, to);
        while (got) { process_event(&e); got = SDL_PollEvent(&e); }
        Uint32 now = SDL_GetTicks();

        /* Hardware power key (short = screen off/wake, long = confirm poweroff) */
        if (!bg) {
            PowerKeyEvent pkev = platform_powerkey_poll(now);
            if (pkev == PWRKEY_SHORT_PRESS) {
                if (platform_is_screen_off()) wake();
                else screen_off_enter();
            } else if (pkev == PWRKEY_LONG_PRESS) {
                if (platform_is_screen_off()) wake();
                if (platform_is_dim_mode()) set_dim_mode_with_eq(0);
                close_all_modals_safe();
                g_poweroff_sel = 0;
                g_poweroff_modal = 1;
                dirty = 1;
            }
        }

        input_poll_repeat(now);
        if (art_loader_poll() && !bg) dirty = 1;
        { static time_t lm; time_t nm = time(NULL) / 60; if (nm != lm) { lm = nm; dirty = 1; } }

        /* UsbAudioLink hotplug & daemon status polling */
        {
            UsbHotplugEvent uev = USB_HOTPLUG_NONE;
            usbaudio_link_poll(now, platform_is_screen_off() || bg, 0, &uev);
            sync_builtin_eq_bypass();
            if (uev == USB_HOTPLUG_BT_CONNECTED || uev == USB_HOTPLUG_BT_CODEC_CHANGED) {
                if (bg) set_bluealsa_bg_yield(1);
                apply_usb_audio_route(0);
                UsbLinkState st;
                usbaudio_link_get_state(&st);
                char msg[120];
                if (uev == USB_HOTPLUG_BT_CONNECTED) {
                    snprintf(msg, sizeof(msg),
                             TR("已切换蓝牙音频: %s (%s %dk)", "Bluetooth: %s (%s %dk)"),
                             st.bt_dev_name[0] ? st.bt_dev_name : "Bluetooth",
                             st.bt_codec[0] ? st.bt_codec : "A2DP",
                             st.bt_sample_rate / 1000);
                } else {
                    snprintf(msg, sizeof(msg),
                             TR("蓝牙编码切换: %s %d kHz", "BT Codec: %s %d kHz"),
                             st.bt_codec[0] ? st.bt_codec : "A2DP",
                             st.bt_sample_rate / 1000);
                }
                ui_toast(msg);
                dirty = 1;
            } else if (uev == USB_HOTPLUG_BT_DISCONNECTED) {
                /* Immediately clear stale Stock OS BT marker files so MainUI never crash-loops on exit */
                unlink("/tmp/btdev_addr");
                unlink("/tmp/bt_alsa_volume_dev");
                if (bg) set_bluealsa_bg_yield(0);
                if (g_usb_cfg.hotplug_mode >= USB_HOTPLUG_MODE_FULL) {
                    apply_usb_audio_route(1);
                    ui_toast(TR("蓝牙耳机已断开，已暂停播放", "Bluetooth disconnected (Paused)"));
                } else {
                    apply_usb_audio_route(0);
                    ui_toast(TR("蓝牙耳机已断开，切回内置音频", "Bluetooth disconnected (Built-in)"));
                }
                dirty = 1;
            } else if (uev != USB_HOTPLUG_NONE && g_usb_cfg.enabled) {
                if (uev == USB_HOTPLUG_CONNECTED && g_usb_cfg.hotplug_mode >= USB_HOTPLUG_MODE_CONNECT_ONLY) {
                    apply_usb_audio_route(0);
                    UsbLinkState st;
                    usbaudio_link_get_state(&st);
                    char msg[120];
                    snprintf(msg, sizeof(msg), TR("已切换 USB DAC: %s", "USB DAC: %s"),
                             st.card_name[0] ? st.card_name : "USB Audio");
                    ui_toast(msg);
                    dirty = 1;
                } else if (uev == USB_HOTPLUG_DISCONNECTED && g_usb_cfg.hotplug_mode >= USB_HOTPLUG_MODE_FULL) {
                    apply_usb_audio_route(1);
                    ui_toast(TR("USB DAC 已拔出，已暂停播放", "USB DAC unplugged (Paused)"));
                    dirty = 1;
                } else if (uev == USB_HOTPLUG_DISCONNECTED && g_usb_cfg.hotplug_mode >= USB_HOTPLUG_MODE_CONNECT_ONLY) {
                    apply_usb_audio_route(0);
                    EngineAudioInfo post_ai;
                    engine_get_audio_info(&post_ai);
                    if (post_ai.out_route == ENGINE_ROUTE_BT) {
                        ui_toast(TR("USB DAC 已拔出，切回蓝牙音频", "USB DAC unplugged (Bluetooth)"));
                    } else {
                        ui_toast(TR("USB DAC 已拔出，切回内置直通", "USB DAC unplugged (Built-in Direct)"));
                    }
                    dirty = 1;
                } else if (uev == USB_HOTPLUG_HP_UNPLUGGED && g_usb_cfg.hotplug_mode >= USB_HOTPLUG_MODE_FULL) {
                    engine_set_pause(1);
                    ui_toast(TR("3.5mm 耳机已拔出，已暂停播放", "3.5mm unplugged (Paused)"));
                    dirty = 1;
                } else if (uev == USB_HOTPLUG_HP_PLUGGED) {
                    ui_toast(TR("已接入 3.5mm 耳机 (24-bit 独占直通)", "3.5mm Headphone (24-bit Direct)"));
                    dirty = 1;
                } else if (uev == USB_HOTPLUG_DAEMON_LOST) {
                    apply_usb_audio_route(0);
                    ui_toast(TR("UsbAudio 服务已停止，切回内置音频", "UsbAudio stopped, back to Built-in"));
                    dirty = 1;
                }
            }
        }

        /* Async UsbAudio daemon launch & USB MTP toggle & tag save & search debounce */
        if (g_usb_launching) {
            int lst = usbaudio_link_launch_status(1);
            if (lst == 2) {
                g_usb_launching = 0;
                apply_usb_audio_route(0);
                sync_builtin_eq_bypass();
                ui_toast(TR("UsbAudio 服务已启动", "UsbAudio daemon started"));
                if (g_usb_launch_enter_scr) {
                    g_usb_launch_enter_scr = 0;
                    g_usb_prev_scr = scr;
                    g_usb_sel = 0;
                    scr = SCR_USB_AUDIO;
                }
                dirty = 1;
            } else if (lst == 3) {
                g_usb_launching = 0;
                g_usb_launch_enter_scr = 0;
                ui_toast(TR("启动 UsbAudio 服务失败", "Failed to start UsbAudio"));
                dirty = 1;
            }
        }
        usb_toggle_poll(now);
        search_poll_debounce(now);
        if (__atomic_load_n(&g_tag_saving, __ATOMIC_ACQUIRE) == 2) {
            tags_save_finish();
        }

        engine_snapshot(&sn);
        sleep_tick(now);
        seek_commit_if_due(now);
        { static Uint32 last_diag; char dl[200], cs[96];
          if (audio_log && now - last_diag >= 1000) { last_diag = now;
              if (engine_diag(dl, sizeof dl)) { cpu_state(cs, sizeof cs); alog("%s | screen=%s ui=%s idle=%us | %s", dl, platform_is_screen_off() ? "off" : "on", bg ? "background" : scr == SCR_NOW ? "now-playing" : "browse", (unsigned)((now - last_input) / 1000), cs); } } }
        led_tick();
        if (sn.valid) rs_valid = 0;
        resume_tick();
        if (bg) { if (sn.ended) break; continue; }
        if (__atomic_exchange_n(&g_track_changed, 0, __ATOMIC_ACQ_REL)) { dirty = 1; if (sn.valid) alog("track: %s", g_songs[sn.song].path); }

        /* 5s idle minimal Now Playing UI transition */
        {
            static int last_scr_clean = -1;
            if (scr != last_scr_clean) {
                if (scr == SCR_NOW) {
                    g_now_active_ms = now;
                    g_clean_t = 0.0f;
                    g_clean_last_ms = now;
                    g_clean_animating = 0;
                }
                last_scr_clean = scr;
            }
            int can_clean = (!bg && scr == SCR_NOW && sn.valid && !sn.paused && !sn.ended &&
                             !menu_open && !g_poweroff_modal && !platform_is_dim_mode() &&
                             !platform_is_screen_off() && !g_seek_pending);
            if (!can_clean) g_now_active_ms = now;
            float clean_target = (can_clean && (now - g_now_active_ms) >= 5000u) ? 1.0f : 0.0f;
            if (fabsf(g_clean_t - clean_target) > 0.001f) {
                Uint32 dt = g_clean_last_ms ? (now - g_clean_last_ms) : 16u;
                if (dt > 50u) dt = 50u;
                float dur = (clean_target > g_clean_t) ? 380.0f : 220.0f;
                float step = (float)dt / dur;
                if (clean_target > g_clean_t) {
                    g_clean_t += step;
                    if (g_clean_t > 1.0f) g_clean_t = 1.0f;
                } else {
                    g_clean_t -= step;
                    if (g_clean_t < 0.0f) g_clean_t = 0.0f;
                }
                g_clean_animating = 1;
                dirty = 1;
            } else {
                g_clean_t = clean_target;
                g_clean_animating = 0;
            }
            g_clean_last_ms = now;
        }

        if (anim && now - last_draw >= 16) dirty = 1;
        { static int last_now_sec = -1, last_lrc_idx = -2;
          int dim_now = platform_is_dim_mode();
          int active_play = ((scr == SCR_NOW || mini_bar_active()) && !sn.paused && sn.valid);
          if (active_play) {
              if (scr == SCR_NOW && vis_mode && !dim_now) {
                  if (now - last_draw >= (Uint32)vis_ms) dirty = 1;
              } else {
                  int cur_sec = (int)sn.elapsed;
                  if (cur_sec != last_now_sec) { last_now_sec = cur_sec; dirty = 1; }
                  if (scr == SCR_NOW && (g_lrc_view || dim_now) && g_lrc.count > 0 && g_lrc.synced) {
                      int li = lyrics_find_index(&g_lrc, sn.elapsed + (double)g_lrc_offset);
                      if (li != last_lrc_idx) { last_lrc_idx = li; dirty = 1; }
                  }
              }
          } else {
              last_now_sec = -1;
              last_lrc_idx = -2;
          } }
        if (g_marquee_next_ms && !platform_is_screen_off() && !platform_is_dim_mode() && (int32_t)(now - g_marquee_next_ms) >= 0) dirty = 1;
        if (__atomic_exchange_n(&dl_new_files, 0, __ATOMIC_ACQ_REL)) { usb_dirty = 1; }
        if (toast_msg[0] && now - toast_t > 2600) { toast_msg[0] = 0; dirty = 1; }
        if (g_jump_char[0] && now - g_jump_t > 1100) { g_jump_char[0] = '\0'; dirty = 1; }
        if (on_dl() && now - last_draw >= 250 && (dl_busy() || dl_has_flash())) dirty = 1;

        if (!platform_is_screen_off() && dirty && ren) {
            frame_no++;
            g_marquee_next_ms = 0;
            if (scr >= 0 && scr < SCR_COUNT && g_screens[scr] && g_screens[scr]->draw) {
                g_screens[scr]->draw();
            }
            if (platform_is_dim_mode()) {
                int da = platform_dim_overlay_alpha();
                if (scr == SCR_NOW) da = da / 2;
                if (da > 0) fill(0, 0, W, H, 0, 0, 0, da);
            }
            if (menu_open) draw_menu();
            if (g_poweroff_modal) draw_poweroff_modal();
            draw_toast();
            SDL_RenderPresent(ren);
            dirty = 0;
            last_draw = now;
        }
    }
    cleanup();
    return 0;
}
