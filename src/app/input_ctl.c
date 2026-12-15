#define _GNU_SOURCE
#include "../app_state.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>

/* ---------- hold-to-repeat for the d-pad & joystick edge trackers ---------- */
static int    held[4];
static Uint32 nextfire[4];
static int    hat_prev = 0;
static int    ax_prev[2] = { 0, 0 };
static int    trig[2] = { 0, 0 };

void input_reset_state(void) {
    memset(held, 0, sizeof(held));
    memset(nextfire, 0, sizeof(nextfire));
    hat_prev = 0;
    ax_prev[0] = ax_prev[1] = 0;
    trig[0] = trig[1] = 0;
    SDL_FlushEvents(SDL_JOYAXISMOTION, SDL_JOYDEVICEREMOVED);
}

static void dir_press(int d) {
    if (!held[d]) {
        held[d] = 1;
        nextfire[d] = SDL_GetTicks() + 350;
        press(d);
    }
}

static void dir_release(int d) {
    held[d] = 0;
}

int any_held(void) {
    return held[0] || held[1] || held[2] || held[3];
}

void input_poll_repeat(Uint32 now) {
    if (__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) return;
    for (int d = 0; d < 4; d++) {
        if (held[d] && !platform_is_screen_off() && !platform_is_dim_mode() &&
            (int32_t)(now - nextfire[d]) >= 0) {
            nextfire[d] = now + 70;
            press(d);
        }
    }
}

/* ============================ button dispatch ============================ */
void press(int bt) {
    dirty = 1;
    g_now_active_ms = SDL_GetTicks();
    if (platform_is_screen_off()) {
        if (bt == BT_SELECT && !platform_powerkey_active()) wake();
        return;
    }
    if (g_poweroff_modal) { poweroff_modal_press(bt); return; }
    if (platform_is_dim_mode()) {
        if (bt == BT_SELECT || bt == BT_B || bt == BT_MENU || bt == BT_START) {
            g_dim_last_a_ms = 0;
            set_dim_mode_with_eq(0);
            ui_toast(TR("已退出暗屏模式", "Dim Mode Off"));
        } else if (bt == BT_A) {
            Uint32 now = SDL_GetTicks();
            if (g_dim_last_a_ms != 0 && (now - g_dim_last_a_ms) <= 450u) {
                g_dim_last_a_ms = 0;
                engine_toggle_pause();
                Snap s; engine_snapshot(&s);
                ui_toast(s.paused ? TR("已暂停", "Paused") : TR("继续播放", "Playing"));
            } else {
                g_dim_last_a_ms = now;
                ui_toast(TR("再按一次 A 暂停/继续 (SELECT/B 退出暗屏)", "Press A again to pause/play (SELECT/B exit dim)"));
            }
        }
        return;
    }
    if (menu_open) {
        menu_press(bt);
        return;
    }
    if (bt == BT_MENU && scr != SCR_USB_AUDIO && scr != SCR_USB_DAC_DETAIL) { open_menu(); return; }
    if (bt == BT_SELECT) {
        g_dim_last_a_ms = 0;
        set_dim_mode_with_eq(1);
        ui_toast(TR("已进入暗屏模式 (双击 A 暂停 / SELECT 或 B 退出)", "Dim Mode On (2xA Pause / SELECT or B Exit)"));
        return;
    }
    if (start_dim && bt == BT_START && (scr == SCR_NOW || (scr == SCR_GRID && !on_dl()))) {
        g_dim_last_a_ms = 0;
        set_dim_mode_with_eq(1);
        ui_toast(TR("已进入暗屏模式 (双击 A 暂停 / SELECT 或 B 退出)", "Dim Mode On (2xA Pause / SELECT or B Exit)"));
        return;
    }
    if (scr >= 0 && scr < SCR_COUNT && g_screens[scr] && g_screens[scr]->on_press) {
        g_screens[scr]->on_press(bt);
    }
}

/* ============================ control commands & SDL events ============================ */
static void handle_cmd_code(int code) {
    switch (code) {
    case 1: engine_toggle_pause(); break;
    case 2: engine_set_pause(0); break;
    case 3: engine_set_pause(1); break;
    case 4: engine_next(); break;
    case 5: engine_prev(); break;
    case 6: leave_bg(); break;
    case 7: want_quit = 1; break;
    }
    dirty = 1;
}

void process_event(const SDL_Event *e) {
    if (e->type == SDL_QUIT) { want_quit = 1; return; }
    if (e->type == ev_base) { handle_cmd_code(e->user.code); return; }
    if (__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) return;
    last_input = SDL_GetTicks();
    if (dbg) {
        FILE *f = fopen("input.log", "a");
        if (f) {
            fprintf(f, "type=0x%x btn=%d hat=%d axis=%d/%d key=%d\n", e->type, e->jbutton.button, e->jhat.value,
                    e->jaxis.axis, e->jaxis.value, e->key.keysym.sym);
            fclose(f);
        }
    }
    switch (e->type) {
    case SDL_KEYDOWN: {
        if (e->key.repeat) break;
        if (platform_is_screen_off()) {
            if (e->key.keysym.sym == SDLK_TAB && !platform_powerkey_active()) wake();
            break;
        }
        int k = e->key.keysym.sym;
        if (k == SDLK_UP) dir_press(BT_UP); else if (k == SDLK_DOWN) dir_press(BT_DOWN);
        else if (k == SDLK_LEFT) dir_press(BT_LEFT); else if (k == SDLK_RIGHT) dir_press(BT_RIGHT);
        else if (k == SDLK_RETURN || k == SDLK_SPACE) press(BT_A);
        else if (k == SDLK_BACKSPACE) press(BT_B);
        else if (k == SDLK_ESCAPE || k == SDLK_AC_BACK || k == SDLK_m) press(BT_MENU);
        else if (k == SDLK_x) press(BT_X); else if (k == SDLK_y) press(BT_Y);
        else if (k == SDLK_l) press(BT_L1); else if (k == SDLK_r) press(BT_R1);
        else if (k == SDLK_PAGEUP) press(BT_L2); else if (k == SDLK_PAGEDOWN) press(BT_R2);
        else if (k == SDLK_s) press(BT_START);
        else if (k == SDLK_TAB) press(BT_SELECT);
        break;
    }
    case SDL_KEYUP: {
        int k = e->key.keysym.sym;
        if (k == SDLK_UP) dir_release(BT_UP); else if (k == SDLK_DOWN) dir_release(BT_DOWN);
        else if (k == SDLK_LEFT) dir_release(BT_LEFT); else if (k == SDLK_RIGHT) dir_release(BT_RIGHT);
        break;
    }
    case SDL_JOYBUTTONDOWN:
        if (platform_is_screen_off()) {
            if (jmap[BT_SELECT] == e->jbutton.button && !platform_powerkey_active()) wake();
            break;
        }
        for (int i = BT_A; i < BT_COUNT; i++) if (jmap[i] == e->jbutton.button) { press(i); break; }
        break;
    case SDL_JOYHATMOTION: {
        int v = e->jhat.value;
        if (platform_is_screen_off()) { hat_prev = v; break; }
        static const int bits[4] = { SDL_HAT_UP, SDL_HAT_DOWN, SDL_HAT_LEFT, SDL_HAT_RIGHT };
        for (int d = 0; d < 4; d++) {
            if ((v & bits[d]) && !(hat_prev & bits[d])) dir_press(d);
            if (!(v & bits[d]) && (hat_prev & bits[d])) dir_release(d);
        }
        hat_prev = v;
        break;
    }
    case SDL_JOYAXISMOTION: {
        int a = e->jaxis.axis;
        if (a == axis_l2 || a == axis_r2) {
            int *st = &trig[a == axis_r2], pr = e->jaxis.value > 16000;
            if (pr && !*st) { *st = 1; if (!platform_is_screen_off()) press(a == axis_l2 ? BT_L2 : BT_R2); }
            else if (!pr) *st = 0;
            break;
        }
        if (a > 1) break;
        int v = e->jaxis.value, s = v > 16000 ? 1 : v < -16000 ? -1 : 0;
        if (platform_is_screen_off()) { ax_prev[a] = s; break; }
        int neg = a == 0 ? BT_LEFT : BT_UP, pos = a == 0 ? BT_RIGHT : BT_DOWN;
        if (s != ax_prev[a]) {
            if (ax_prev[a] == -1) dir_release(neg);
            if (ax_prev[a] == 1) dir_release(pos);
            if (s == -1) dir_press(neg);
            if (s == 1) dir_press(pos);
            ax_prev[a] = s;
        }
        break;
    }
    }
}

/* ============================ control FIFO & hotkey threads ============================ */
static int bg_thr_quit = 0;
static pthread_t ctl_thr, hk_thr;
static int ctl_thr_ok = 0, hk_thr_ok = 0;

static void *ctl_main(void *a) {
    (void)a;
    int fd = open(CTL_PATH, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    char buf[256];
    while (!__atomic_load_n(&bg_thr_quit, __ATOMIC_ACQUIRE)) {
        struct pollfd p = { fd, POLLIN, 0 };
        int pr = poll(&p, 1, 200);
        if (pr <= 0) continue;
        ssize_t n = read(fd, buf, sizeof buf - 1);
        if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (n <= 0) break;
        buf[n] = 0;
        char *saveptr = NULL;
        for (char *l = strtok_r(buf, "\r\n", &saveptr); l; l = strtok_r(NULL, "\r\n", &saveptr)) {
            int code = !strcmp(l, "toggle") ? 1 : !strcmp(l, "play") ? 2 : !strcmp(l, "pause") ? 3 :
                       !strcmp(l, "next") ? 4 : !strcmp(l, "prev") ? 5 : !strcmp(l, "show") ? 6 :
                       !strcmp(l, "quit") ? 7 : 0;
            if (code && !__atomic_load_n(&bg_thr_quit, __ATOMIC_ACQUIRE)) {
                SDL_Event ev;
                SDL_zero(ev);
                ev.type = ev_base;
                ev.user.code = code;
                SDL_PushEvent(&ev);
            }
        }
    }
    close(fd);
    return NULL;
}

/* ---------- hotkey thread: reads the controller's /dev/input/js0 without grabbing it ---------- */
struct jsev { uint32_t time; int16_t value; uint8_t type, number; };

void osd_toast(const char *text) {
    if (!toast_on || !text) return;
    char clean[80];
    size_t n = 0;
    for (const char *p = text; *p && n < 60; p++) {
        if (*p == '\n' || *p == '\r') continue;
        clean[n++] = *p;
    }
    if (n > 0 && (((unsigned char)clean[n - 1]) & 0x80) != 0) {
        size_t s = n - 1;
        while (s > 0 && (((unsigned char)clean[s]) & 0xC0) == 0x80) s--;
        unsigned char lead = (unsigned char)clean[s];
        size_t want = (lead >= 0xF0) ? 4 : (lead >= 0xE0) ? 3 : (lead >= 0xC0) ? 2 : 1;
        if (n - s < want) n = s;
    }
    clean[n] = '\0';
    const char *script = n <= 12 ? "short" : n <= 30 ? "" : n <= 45 ? "long" : "extra_long";
    char script_path[128];
    snprintf(script_path, sizeof script_path, "/usr/trimui/osd/show_default_msg%s%s.sh",
             script[0] ? "_" : "", script);
    pid_t pid = fork();
    if (pid == 0) {
        pid_t gc = fork();
        if (gc == 0) {
            setsid();
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, 0); dup2(dn, 1); dup2(dn, 2);
                if (dn > 2) close(dn);
            }
            execl("/bin/sh", "sh", script_path, clean, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (pid > 0) {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    }
}

static void fire_hotkey(int action) {
    if (!__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) return; /* while UI is visible, normal buttons apply */
    Snap s;
    if (action == HK_PAUSE) {
        engine_toggle_pause();
        engine_snapshot(&s);
        osd_toast(s.paused ? TR("已暂停", "Paused") : TR("继续播放", "Playing"));
    } else {
        if (action == HK_NEXT) engine_next(); else engine_prev();
        int tgt = engine_get_target_song();
        if (tgt >= 0 && tgt < g_nsongs) {
            osd_toast(g_songs[tgt].title);
        } else {
            engine_snapshot(&s);
            if (s.valid && s.song >= 0 && s.song < g_nsongs) osd_toast(g_songs[s.song].title);
        }
    }
}

static void js0_reset_fd(int *fd, unsigned *down, int *hat_x, int *hat_y, int *hat_val) {
    if (*fd >= 0) {
        close(*fd);
        *fd = -1;
    }
    *down = 0;
    *hat_x = *hat_y = *hat_val = 0;
    for (int k = 0; k < HK_N; k++) hks[k].armed = hks[k].fired = 0;
    usleep(100000);
}

static void *hotkey_main(void *a) {
    (void)a;
    int fd = -1;
    unsigned down = 0;
    /* D-pad hat state, decoded from js0 axes 6/7 (ABS_HAT0X/ABS_HAT0Y). */
    int hat_x = 0, hat_y = 0;
    int hat_val = 0;
    while (!__atomic_load_n(&bg_thr_quit, __ATOMIC_ACQUIRE)) {
        if (fd < 0) {
            fd = open("/dev/input/js0", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) {
                usleep(200000);
                continue;
            }
            down = 0;
            hat_x = hat_y = hat_val = 0;
        }
        struct pollfd p = { fd, POLLIN, 0 };
        int pr = poll(&p, 1, 50);
        if (pr > 0) {
            if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                js0_reset_fd(&fd, &down, &hat_x, &hat_y, &hat_val);
                continue;
            }
            struct jsev e;
            while (!__atomic_load_n(&bg_thr_quit, __ATOMIC_ACQUIRE)) {
                ssize_t nr = read(fd, &e, sizeof e);
                if (nr < 0) {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                    if (errno == EINTR) continue;
                    js0_reset_fd(&fd, &down, &hat_x, &hat_y, &hat_val);
                    break;
                }
                if (nr != (ssize_t)sizeof e) break;

                const int is_init = (e.type & 0x80) != 0;         /* JS_EVENT_INIT synthetic snapshot */
                const uint8_t et = e.type & 0x7f;
                const int is_bg = __atomic_load_n(&bg, __ATOMIC_ACQUIRE);

                if (et == 1) {                                    /* ---- button ---- */
                    if (dbg && !is_init) {
                        FILE *f = fopen("input.log", "a");
                        if (f) { fprintf(f, "js button=%d value=%d\n", e.number, e.value); fclose(f); }
                    }
                    int sdl_btn = e.number;
                    for (int i = BT_A; i < BT_COUNT; i++) {
                        if (jsmap[i] == e.number) {
                            if (e.value) down |= 1u << i; else down &= ~(1u << i);
                            if (jmap[i] >= 0) sdl_btn = jmap[i];
                        }
                    }
                    if (!is_init && !is_bg) {
                        SDL_Event sev; SDL_zero(sev);
                        sev.type = e.value ? SDL_JOYBUTTONDOWN : SDL_JOYBUTTONUP;
                        sev.jbutton.which = 0;
                        sev.jbutton.button = (Uint8)sdl_btn;
                        sev.jbutton.state = e.value ? 1 : 0;
                        SDL_PushEvent(&sev);
                    }
                } else if (et == 2) {                             /* ---- axis ---- */
                    if (e.number == 6 || e.number == 7) {
                        /* js0 maps ABS_HAT0X->axis 6 and ABS_HAT0Y->axis 7. Combine into one
                         * SDL_JOYHATMOTION so process_event() sees a real hat (skip redundant axis). */
                        if (e.number == 6) hat_x = e.value;
                        else               hat_y = e.value;
                        int hv = 0;
                        if (hat_x < 0) hv |= SDL_HAT_LEFT; else if (hat_x > 0) hv |= SDL_HAT_RIGHT;
                        if (hat_y < 0) hv |= SDL_HAT_UP;   else if (hat_y > 0) hv |= SDL_HAT_DOWN;
                        if (hv != hat_val) {
                            hat_val = hv;
                            if (!is_init && !is_bg) {
                                SDL_Event sev; SDL_zero(sev);
                                sev.type = SDL_JOYHATMOTION;
                                sev.jhat.which = 0;
                                sev.jhat.hat = 0;
                                sev.jhat.value = (Uint8)hv;
                                SDL_PushEvent(&sev);
                            }
                        }
                    } else if (!is_init && !is_bg) {
                        SDL_Event sev; SDL_zero(sev);
                        sev.type = SDL_JOYAXISMOTION;
                        sev.jaxis.which = 0;
                        sev.jaxis.axis = e.number;
                        sev.jaxis.value = e.value;
                        SDL_PushEvent(&sev);
                    }
                }
                if (!is_init && is_bg) {
                    for (int k = 0; k < HK_N; k++) {
                        Hotkey *h = &hks[k];
                        if (h->mask && down == h->mask) {
                            if (!h->armed) {
                                h->armed = 1; h->fired = 0; h->t0 = SDL_GetTicks();
                                if (h->hold == 0) { h->fired = 1; fire_hotkey(k); }
                            }
                        } else h->armed = h->fired = 0;
                    }
                } else if (!is_bg) {
                    for (int k = 0; k < HK_N; k++) hks[k].armed = hks[k].fired = 0;
                }
            }
        }
        if (__atomic_load_n(&bg_thr_quit, __ATOMIC_ACQUIRE)) break;
        if (__atomic_load_n(&bg, __ATOMIC_ACQUIRE)) {
            for (int k = 0; k < HK_N; k++) {                             /* long-press hotkeys */
                Hotkey *h = &hks[k];
                if (h->armed && !h->fired && h->hold > 0 && SDL_GetTicks() - h->t0 >= (Uint32)h->hold) {
                    h->fired = 1;
                    fire_hotkey(k);
                }
            }
        } else {
            for (int k = 0; k < HK_N; k++) hks[k].armed = hks[k].fired = 0;
        }
    }
    if (fd >= 0) close(fd);
    return NULL;
}

void input_threads_start(void) {
    __atomic_store_n(&bg_thr_quit, 0, __ATOMIC_RELEASE);
    unlink(CTL_PATH);
    mkfifo(CTL_PATH, 0666);
    if (pthread_create(&ctl_thr, NULL, ctl_main, NULL) == 0) ctl_thr_ok = 1;
    if (pthread_create(&hk_thr, NULL, hotkey_main, NULL) == 0) hk_thr_ok = 1;
}

void input_threads_stop(void) {
    __atomic_store_n(&bg_thr_quit, 1, __ATOMIC_RELEASE);
    if (ctl_thr_ok) { pthread_join(ctl_thr, NULL); ctl_thr_ok = 0; }
    if (hk_thr_ok)  { pthread_join(hk_thr, NULL);  hk_thr_ok = 0; }
}
