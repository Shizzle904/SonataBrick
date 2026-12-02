#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "platform_internal.h"
#include "i18n.h"
#include "sysfs_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ============================ CPU Frequency & Eco Mode ============================ */
#define CPU_MAX_FREQS 32

static int     cpu_inited = 0;
static int     cpu_hw_restored = 0;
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

static int cpu_core_count(void) {
    static int cached = 0;
    if (cached <= 0) {
        long n = sysconf(_SC_NPROCESSORS_CONF);
        if (n < 1) n = 1;
        if (n > 16) n = 16;
        cached = (int)n;
    }
    return cached;
}

static int cpu_read_int(const char *path) {
    char b[32];
    if (!sysfs_read_str(path, b, sizeof(b))) return 0;
    return atoi(b);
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
    if (sysfs_read_str("/sys/devices/system/cpu/cpufreq/policy0/scaling_available_frequencies", buf, sizeof(buf)) ||
        sysfs_read_str("/sys/devices/system/cpu/cpu0/cpufreq/scaling_available_frequencies", buf, sizeof(buf))) {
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

static void cpu_write_gov(const char *gov) {
    if (!gov || !gov[0]) return;
    if (sysfs_write_str(CPU_GOV_PATHS[0], gov)) return;
    int ncores = cpu_core_count();
    for (int i = 0; i < ncores; i++) {
        char p[96];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_governor", i);
        sysfs_write_str(p, gov);
    }
}

static void cpu_write_freq_range(int min_khz, int max_khz) {
    if (min_khz <= 0 || max_khz <= 0) return;
    if (min_khz > max_khz) min_khz = max_khz;
    int floor_khz = (cpu_navail > 0 && cpu_avail[0] < min_khz) ? cpu_avail[0] : min_khz;
    int ncores = cpu_core_count();

    if (!sysfs_write_int("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", floor_khz)) {
        for (int i = 0; i < ncores; i++) {
            char p[96];
            snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_min_freq", i);
            sysfs_write_int(p, floor_khz);
        }
    }
    if (!sysfs_write_int("/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq", max_khz)) {
        for (int i = 0; i < ncores; i++) {
            char p[96];
            snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_max_freq", i);
            sysfs_write_int(p, max_khz);
        }
    }
    if (min_khz != floor_khz) {
        if (!sysfs_write_int("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq", min_khz)) {
            for (int i = 0; i < ncores; i++) {
                char p[96];
                snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_min_freq", i);
                sysfs_write_int(p, min_khz);
            }
        }
    }
}

void platform_cpu_init(void) {
    if (cpu_inited) return;
    cpu_inited = 1;
    cpu_parse_avail_freqs();
    if (!sysfs_read_str("/sys/devices/system/cpu/cpufreq/policy0/scaling_available_governors",
                        cpu_avail_govs, sizeof(cpu_avail_govs))) {
        sysfs_read_str("/sys/devices/system/cpu/cpu0/cpufreq/scaling_available_governors",
                       cpu_avail_govs, sizeof(cpu_avail_govs));
    }
    if (!sysfs_read_str(CPU_GOV_PATHS[0], cpu_saved_gov, sizeof(cpu_saved_gov))) {
        sysfs_read_str(CPU_GOV_PATHS[1], cpu_saved_gov, sizeof(cpu_saved_gov));
    }
    cpu_saved_min = cpu_read_int("/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq");
    if (cpu_saved_min <= 0) cpu_saved_min = cpu_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_min_freq");
    cpu_saved_max = cpu_read_int("/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq");
    if (cpu_saved_max <= 0) cpu_saved_max = cpu_read_int("/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq");
    cpu_applied_khz = cpu_saved_max;
}

void platform_cpu_restore_stock_only(void) {
    if (!cpu_inited) return;
    if (cpu_saved_min > 0 && cpu_saved_max > 0) {
        cpu_write_freq_range(cpu_saved_min, cpu_saved_max);
    }
    if (cpu_saved_gov[0]) cpu_write_gov(cpu_saved_gov);
    cpu_hw_restored = 1;
}

void platform_cpu_shutdown(void) {
    platform_eco_restore_screen_on();
    if (!cpu_inited) return;
    if (cpu_mode != CPU_MODE_DEFAULT && !cpu_hw_restored) {
        platform_cpu_restore_stock_only();
    }
    cpu_mode = CPU_MODE_DEFAULT;
}

void platform_cpu_apply_current_mode(void) {
    if (!cpu_inited) platform_cpu_init();
    if (cpu_mode == CPU_MODE_DEFAULT) {
        platform_cpu_restore_stock_only();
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
    if (!g_screen_off) platform_cpu_apply_current_mode();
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
    int ncores = cpu_core_count();
    if (count < 1) count = 1;
    if (count > ncores) count = ncores;
    for (int i = 1; i < ncores; i++) {
        char p[64];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/online", i);
        sysfs_write_str(p, (i < count) ? "1" : "0");
    }
}

void platform_eco_on_screen_off(void) {
    if (eco_mode == ECO_MODE_OFF) return;
    if (!cpu_inited) platform_cpu_init();
    eco_active = 1;

    int ncores = cpu_core_count();
    int min_khz = (cpu_navail > 0) ? cpu_avail[0] : 408000;
    int max_khz = 600000;
    int cores = ncores;
    const char *gov = cpu_pick_gov(0);

    if (eco_mode == ECO_MODE_LIGHT) {
        max_khz = cpu_pick_nearest_freq(816000);
        cores = ncores;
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

void platform_eco_restore_screen_on(void) {
    if (!eco_active) return;
    eco_active = 0;
    cpu_set_online_cores(cpu_core_count());
    platform_cpu_apply_current_mode();
}

int platform_eco_is_extreme(void) {
    return eco_mode == ECO_MODE_EXTREME;
}

void platform_eco_set_mode(EcoMode mode) {
    if ((int)mode < 0 || mode >= ECO_MODE_COUNT) mode = ECO_MODE_BALANCED;
    eco_mode = mode;
    if (g_screen_off) {
        if (eco_mode == ECO_MODE_OFF) platform_eco_restore_screen_on();
        else platform_eco_on_screen_off();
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
