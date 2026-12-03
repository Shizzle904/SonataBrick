#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "platform_internal.h"
#include "i18n.h"
#include "sysfs_util.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* ============================ CPU Frequency, Undervolt & Eco Mode ============================ */
#define CPU_MAX_FREQS      32
#define TCS4838_REGMAP     "/sys/kernel/debug/regmap/6-0041/registers"
#define UV_STOCK_MARKER    "/tmp/vibe_uv_stock"
#define CPU_UV_MAX_STEPS   9     /* Max -112.5 mV (12.5 mV per step) */
#define CPU_UV_MIN_VSEL    5     /* Hard safety floor: 712.5 + 5*12.5 = 775.0 mV */

static int       cpu_inited = 0;
static int       cpu_hw_restored = 0;
static CpuMode   cpu_mode = CPU_MODE_DEFAULT;
static CpuUvMode cpu_uv_mode = CPU_UV_RECOMMENDED;
static int       cpu_uv_avail = 0;
static int       cpu_uv_active = 0;
static int       cpu_uv_have_stock = 0;
static uint8_t   cpu_uv_stock_reg0 = 0xCF;
static int       cpu_uv_applied_steps = 0;
static int       cpu_vcpu_mv_x10_val = 0;
static int       cpu_avail[CPU_MAX_FREQS];
static int       cpu_navail = 0;
static char      cpu_avail_govs[256] = "";
static char      cpu_saved_gov[64] = "";
static int       cpu_saved_min = 0;
static int       cpu_saved_max = 0;
static int       cpu_applied_khz = 0;

static const char *CPU_GOV_PATHS[2] = {
    "/sys/devices/system/cpu/cpufreq/policy0/scaling_governor",
    "/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor"
};

static void cpu_sleep_ms(long ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static int tcs4838_read_reg0(uint8_t *out) {
    if (!out) return -1;
    FILE *f = fopen(TCS4838_REGMAP, "r");
    if (!f) return -1;
    char line[64];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        unsigned int r = 0, v = 0;
        if (sscanf(line, "%x: %x", &r, &v) == 2 && r == 0u) {
            *out = (uint8_t)(v & 0xFFu);
            found = 1;
            break;
        }
    }
    fclose(f);
    return found ? 0 : -1;
}

static int tcs4838_write_reg0(uint8_t val) {
    FILE *f = fopen(TCS4838_REGMAP, "w");
    if (!f) return -1;
    int rc = fprintf(f, "00 %02x\n", (unsigned int)val);
    if (fclose(f) != 0 || rc < 0) return -1;
    return 0;
}

static int tcs4838_reg0_to_mv_x10(uint8_t reg0) {
    return 7125 + (int)(reg0 & 0x3Fu) * 125;
}

static void uv_write_stock_marker(uint8_t stock_reg0) {
    FILE *f = fopen(UV_STOCK_MARKER, "w");
    if (f) {
        fprintf(f, "%02x\n", (unsigned int)stock_reg0);
        fclose(f);
    }
}

/* Safety Redline #2: Always restore stock voltage BEFORE changing frequency or onlining cores */
static void cpu_uv_restore_stock(void) {
    if (cpu_uv_active && cpu_uv_have_stock) {
        if (tcs4838_write_reg0(cpu_uv_stock_reg0) == 0) {
            cpu_vcpu_mv_x10_val = tcs4838_reg0_to_mv_x10(cpu_uv_stock_reg0);
        }
        cpu_sleep_ms(5);
    }
    cpu_uv_active = 0;
    cpu_uv_applied_steps = 0;
    unlink(UV_STOCK_MARKER);
}

int platform_cpu_uv_steps_for_khz(int khz, CpuUvMode mode) {
    if (mode == CPU_UV_OFF || khz <= 0) return 0;
    /* Empirically 4-core full-load verified on Trimui Brick (A133P + tcs4838) with safety margin:
     *   408 MHz: stock 900.0 mV (0xCF) -> verified 787.5 mV -> rec -100.0 mV (8), cons -62.5 mV (5)
     *   600 MHz: stock 900.0 mV (0xCF) -> verified 800.0 mV -> rec  -87.5 mV (7), cons -50.0 mV (4)
     *   816 MHz: stock 900.0 mV (0xCF) -> verified 812.5 mV -> rec  -75.0 mV (6), cons -37.5 mV (3)
     *  1200 MHz: stock 937.5 mV (0xD2) -> verified 862.5 mV -> rec  -62.5 mV (5), cons -37.5 mV (3)
     *  1608 MHz: stock 1100  mV (0xDF) -> verified 1025  mV -> rec  -62.5 mV (5), cons -37.5 mV (3)
     *  2000 MHz: stock 1250  mV (0xEB) -> verified 1200  mV -> rec  -50.0 mV (4), cons -25.0 mV (2)
     */
    if (mode == CPU_UV_CONSERVATIVE) {
        if (khz <= 450000)  return 5;
        if (khz <= 650000)  return 4;
        if (khz <= 900000)  return 3;
        if (khz <= 1250000) return 3;
        if (khz <= 1650000) return 3;
        return 2;
    }
    /* CPU_UV_RECOMMENDED */
    if (khz <= 450000)  return 8;
    if (khz <= 650000)  return 7;
    if (khz <= 900000)  return 6;
    if (khz <= 1250000) return 5;
    if (khz <= 1650000) return 5;
    return 4;
}

static void cpu_uv_apply_locked_freq(int target_khz) {
    if (!cpu_uv_avail || cpu_uv_mode == CPU_UV_OFF) return;
    int want_steps = platform_cpu_uv_steps_for_khz(target_khz, cpu_uv_mode);
    if (want_steps <= 0) return;
    if (want_steps > CPU_UV_MAX_STEPS) want_steps = CPU_UV_MAX_STEPS;

    cpu_sleep_ms(15);
    uint8_t stock_reg0 = 0;
    if (tcs4838_read_reg0(&stock_reg0) != 0) return;
    cpu_uv_stock_reg0 = stock_reg0;
    cpu_uv_have_stock = 1;

    int stock_vsel = (int)(stock_reg0 & 0x3Fu);
    int target_vsel = stock_vsel - want_steps;
    if (target_vsel < CPU_UV_MIN_VSEL) target_vsel = CPU_UV_MIN_VSEL;
    if (target_vsel >= stock_vsel) {
        cpu_vcpu_mv_x10_val = tcs4838_reg0_to_mv_x10(stock_reg0);
        return;
    }

    uint8_t target_reg0 = (uint8_t)((stock_reg0 & 0xC0u) | (uint8_t)(target_vsel & 0x3Fu));
    uv_write_stock_marker(stock_reg0);
    if (tcs4838_write_reg0(target_reg0) == 0) {
        uint8_t rb = target_reg0;
        (void)tcs4838_read_reg0(&rb);
        int rb_vsel = (int)(rb & 0x3Fu);
        cpu_uv_applied_steps = (stock_vsel > rb_vsel) ? (stock_vsel - rb_vsel) : 0;
        cpu_uv_active = (cpu_uv_applied_steps > 0);
        cpu_vcpu_mv_x10_val = tcs4838_reg0_to_mv_x10(rb);
        if (!cpu_uv_active) unlink(UV_STOCK_MARKER);
        fprintf(stderr, "[CPU-UV] locked %dkHz stock=0x%02x(%d.%dmV) -> applied=0x%02x(%d.%dmV, -%d.%dmV)\n",
                target_khz,
                (unsigned)stock_reg0, tcs4838_reg0_to_mv_x10(stock_reg0) / 10, tcs4838_reg0_to_mv_x10(stock_reg0) % 10,
                (unsigned)rb, cpu_vcpu_mv_x10_val / 10, cpu_vcpu_mv_x10_val % 10,
                (cpu_uv_applied_steps * 125) / 10, (cpu_uv_applied_steps * 125) % 10);
    } else {
        unlink(UV_STOCK_MARKER);
    }
}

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

    /* Probe tcs4838 CPU voltage regulator regmap availability */
    uint8_t reg0 = 0;
    if (access(TCS4838_REGMAP, R_OK | W_OK) == 0 && tcs4838_read_reg0(&reg0) == 0) {
        cpu_uv_avail = 1;
        cpu_uv_stock_reg0 = reg0;
        cpu_uv_have_stock = 1;
        cpu_vcpu_mv_x10_val = tcs4838_reg0_to_mv_x10(reg0);
        fprintf(stderr, "[CPU-UV] tcs4838 detected: reg0=0x%02x (%d.%dmV)\n",
                (unsigned)reg0, cpu_vcpu_mv_x10_val / 10, cpu_vcpu_mv_x10_val % 10);
    } else {
        cpu_uv_avail = 0;
        fprintf(stderr, "[CPU-UV] tcs4838 regmap unavailable; undervolting disabled\n");
    }
}

void platform_cpu_restore_stock_only(void) {
    if (!cpu_inited) return;
    /* Safety Redline #2 & #3: Always restore stock voltage BEFORE restoring frequency/governor */
    cpu_uv_restore_stock();
    if (cpu_saved_min > 0 && cpu_saved_max > 0) {
        cpu_write_freq_range(cpu_saved_min, cpu_saved_max);
    }
    if (cpu_saved_gov[0]) cpu_write_gov(cpu_saved_gov);
    if (cpu_uv_avail) {
        uint8_t rb = 0;
        if (tcs4838_read_reg0(&rb) == 0) cpu_vcpu_mv_x10_val = tcs4838_reg0_to_mv_x10(rb);
    }
    cpu_hw_restored = 1;
}

void platform_cpu_shutdown(void) {
    platform_eco_restore_screen_on();
    if (!cpu_inited) return;
    cpu_uv_restore_stock();
    if (cpu_mode != CPU_MODE_DEFAULT && !cpu_hw_restored) {
        platform_cpu_restore_stock_only();
    }
    cpu_mode = CPU_MODE_DEFAULT;
}

void platform_cpu_apply_current_mode(void) {
    if (!cpu_inited) platform_cpu_init();
    /* Safety Redline #2: Always restore stock voltage before ANY frequency/governor transition */
    cpu_uv_restore_stock();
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

    /* Safety Redline #1: Lock frequency via performance governor when undervolting is active */
    int want_uv = (cpu_uv_avail && cpu_uv_mode != CPU_UV_OFF &&
                   platform_cpu_uv_steps_for_khz(max_khz, cpu_uv_mode) > 0);
    if (want_uv) {
        min_khz = max_khz;
        gov = cpu_pick_gov(1);
    }

    cpu_write_gov(gov);
    cpu_write_freq_range(min_khz, max_khz);
    cpu_applied_khz = max_khz;

    if (want_uv) {
        cpu_uv_apply_locked_freq(max_khz);
    } else if (cpu_uv_avail) {
        uint8_t rb = 0;
        if (tcs4838_read_reg0(&rb) == 0) cpu_vcpu_mv_x10_val = tcs4838_reg0_to_mv_x10(rb);
    }
}

void platform_cpu_set_mode(CpuMode mode) {
    if ((int)mode < 0 || mode >= CPU_MODE_COUNT) mode = CPU_MODE_DEFAULT;
    cpu_mode = mode;
    if (g_in_foreground && !g_screen_off) platform_cpu_apply_current_mode();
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

void platform_cpu_uv_set_mode(CpuUvMode mode) {
    if ((int)mode < 0 || mode >= CPU_UV_COUNT) mode = CPU_UV_RECOMMENDED;
    cpu_uv_mode = mode;
    if (!g_in_foreground) return;
    if (g_screen_off) {
        if (platform_eco_get_mode() != ECO_MODE_OFF) platform_eco_on_screen_off();
    } else {
        platform_cpu_apply_current_mode();
    }
}

CpuUvMode platform_cpu_uv_get_mode(void) { return cpu_uv_mode; }

const char *platform_cpu_uv_mode_label(CpuUvMode mode) {
    switch (mode) {
    case CPU_UV_OFF:          return TR("关闭 (原厂电压)", "Off (Stock V)");
    case CPU_UV_CONSERVATIVE: return TR("保守降压", "Conservative");
    case CPU_UV_RECOMMENDED:  return TR("推荐稳压", "Recommended");
    default:                  return TR("推荐稳压", "Recommended");
    }
}

int platform_cpu_uv_available(void) {
    if (!cpu_inited) platform_cpu_init();
    return cpu_uv_avail;
}

int platform_cpu_uv_applied_mv_x10(void) {
    return cpu_uv_active ? (cpu_uv_applied_steps * 125) : 0;
}

int platform_cpu_vcpu_mv_x10(void) {
    if (!cpu_inited) platform_cpu_init();
    if (cpu_uv_avail) {
        uint8_t rb = 0;
        if (tcs4838_read_reg0(&rb) == 0) {
            cpu_vcpu_mv_x10_val = tcs4838_reg0_to_mv_x10(rb);
        }
    }
    return cpu_vcpu_mv_x10_val;
}

/* ============================ Screen-off Eco Mode (DVFS + Hotplug + UV) ============================ */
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
    /* Safety Redline #2: Restore stock voltage before changing freq/cores */
    cpu_uv_restore_stock();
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

    int want_uv = (cpu_uv_avail && cpu_uv_mode != CPU_UV_OFF &&
                   platform_cpu_uv_steps_for_khz(max_khz, cpu_uv_mode) > 0);
    if (want_uv) {
        min_khz = max_khz;
        gov = cpu_pick_gov(1);
    }

    cpu_write_gov(gov);
    cpu_write_freq_range(min_khz, max_khz);
    cpu_set_online_cores(cores);
    if (want_uv) {
        cpu_uv_apply_locked_freq(max_khz);
    }
    fprintf(stderr, "[ECO] screen-off applied: mode=%d freq=%dkHz cores=%d gov=%s uv=-%d.%dmV\n",
            (int)eco_mode, max_khz, cores, gov ? gov : "",
            (cpu_uv_applied_steps * 125) / 10, (cpu_uv_applied_steps * 125) % 10);
}

void platform_eco_restore_screen_on(void) {
    if (!eco_active) return;
    eco_active = 0;
    /* Safety Redline #2: Restore stock voltage FIRST before onlining cores & raising freq */
    cpu_uv_restore_stock();
    cpu_set_online_cores(cpu_core_count());
    if (g_in_foreground) platform_cpu_apply_current_mode();
}

int platform_eco_is_extreme(void) {
    return eco_mode == ECO_MODE_EXTREME;
}

void platform_eco_set_mode(EcoMode mode) {
    if ((int)mode < 0 || mode >= ECO_MODE_COUNT) mode = ECO_MODE_BALANCED;
    eco_mode = mode;
    if (g_in_foreground && g_screen_off) {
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
