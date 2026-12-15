#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "platform_internal.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define STOPPED_PIDS_FILE "/tmp/vibe_stopped_pids"
#define STAY_AWAKE_FILE   "/tmp/stay_awake"
#define STAY_ALIVE_FILE   "/tmp/stay_alive"
#define KEEP_AWAKE_MARKER "/tmp/vibe_keep_awake"

int g_in_foreground = 0;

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
                if (g_stopped_n < 32 && kill(pid, SIGSTOP) == 0) {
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
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) { close(fd); return 1; }
    return 0;
}

static void keep_awake_apply_hw(int on) {
    if (on == g_keep_awake_active) return;
    if (on) {
        g_stay_awake_owned = touch_file_if_absent(STAY_AWAKE_FILE);
        g_stay_alive_owned = touch_file_if_absent(STAY_ALIVE_FILE);
        if (g_stay_awake_owned || g_stay_alive_owned) {
            int mfd = open(KEEP_AWAKE_MARKER, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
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

int platform_powerkey_active(void) { return g_pwr_fd >= 0; }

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
    platform_cpu_apply_current_mode();
    keep_awake_apply_hw(g_keep_awake_desired);
}

void platform_leave_foreground(void) {
    if (!g_in_foreground) return;
    g_in_foreground = 0;
    platform_restore_brightness();
    keep_awake_apply_hw(0);
    platform_eco_restore_screen_on();
    platform_cpu_restore_stock_only();
    platform_led_shutdown();
    platform_led_close_frame_fd();
    system_daemons_resume();
}

void platform_poweroff(void) {
    sync();
    execl("/sbin/poweroff", "poweroff", (char *)NULL);
    execl("/usr/sbin/poweroff", "poweroff", (char *)NULL);
}
