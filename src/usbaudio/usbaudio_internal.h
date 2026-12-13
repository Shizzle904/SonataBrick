#ifndef USBAUDIO_INTERNAL_H
#define USBAUDIO_INTERNAL_H

#include "usbaudio_link.h"
#include "sysfs_util.h"

#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

#define USBLINK_MAX_BANDS     10
#define USBLINK_BUILTIN_N     7
#define USBLINK_CUSTOM_N      4
#define USBLINK_MAX_PRESETS   (USBLINK_BUILTIN_N + USBLINK_CUSTOM_N)

#define USBEQ_SHM_PATH         "/tmp/usbeq_params.bin"
#define USBEQ_BUILTIN_SHM_PATH "/tmp/usbeq_builtin_params.bin"
#define USBEQ_STATE_PATH       "/tmp/usbaudio_state.json"
#define USBEQ_DAEMON_PID      "/tmp/usbaudio_daemon.pid"
#define USBEQ_RELOAD_FLAG     "/tmp/usbaudio_reload"

#define USBEQ_MAGIC           0x55534245u
#define USBEQ_ABI_VER         1u

enum {
    EQ_TYPE_PK = 0
};

enum {
    EQ_MODE_GEQ = 0,
    EQ_MODE_PEQ = 1
};

typedef struct {
    int32_t type;
    int32_t enabled;
    float   freq_hz;
    float   gain_db;
    float   q;
} UsbEqBand;

typedef struct {
    uint32_t  magic;
    uint32_t  abi_ver;
    uint32_t  version;
    int32_t   enabled;
    int32_t   eq_mode;
    int32_t   auto_preamp;
    int32_t   num_bands;
    float     preamp_db;
    UsbEqBand bands[USBLINK_MAX_BANDS];
    int32_t   sw_vol_active;
    float     sw_vol_gain;
} UsbEqShm;

typedef struct {
    char      id[32];
    char      name[48];
    int       is_custom;
    int       eq_mode;
    int       auto_preamp;
    float     preamp_db;
    UsbEqBand bands[USBLINK_MAX_BANDS];
} LinkPreset;

typedef struct {
    int       eq_enabled;
    char      active_preset_id[32];
    int       eq_mode;
    int       auto_preamp;
    float     preamp_db;
    UsbEqBand bands[USBLINK_MAX_BANDS];
} LinkEqProfile;

typedef struct {
    int       vol_curve;
    int       eq_enabled;
    int       eq_install_on_boot;
    char      active_preset_id[32];
    int       eq_mode;
    int       auto_preamp;
    float     preamp_db;
    UsbEqBand bands[USBLINK_MAX_BANDS];
    LinkEqProfile builtin_eq;
} LinkSettings;

typedef struct {
    time_t sec;
    long   nsec;
    off_t  size;
    ino_t  ino;
    int    valid;
} FileStamp;

/* Shared link state owned by usbaudio_link.c */
extern UsbLinkState g_usblink_state;

/* FileStamp & numeric helpers */
static inline int usblink_stamp_matches(const FileStamp *a, const struct stat *st) {
    return a->valid && a->sec == st->st_mtime &&
           a->nsec == st->st_mtim.tv_nsec &&
           a->size == st->st_size && a->ino == st->st_ino;
}

static inline void usblink_stamp_set(FileStamp *a, const struct stat *st) {
    a->sec = st->st_mtime;
    a->nsec = st->st_mtim.tv_nsec;
    a->size = st->st_size;
    a->ino = st->st_ino;
    a->valid = 1;
}

static inline float usblink_clamp_f(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline double usblink_clamp_d(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline char *usblink_read_whole_file(const char *path) {
    return file_read_all(path, 512 * 1024);
}

static inline int usblink_write_file_atomic(const char *path, const char *data) {
    return file_write_atomic(path, data, strlen(data), 0);
}

/* usbaudio_procfs.c */
void usbaudio_procfs_parse_rates(int card_idx, int *out_rates, int *out_n, int max_rates);
void usbaudio_procfs_query_caps(int card_idx, int *out_rates, int *out_n, int max_rates,
                                unsigned int *out_fmt_mask, int *out_max_native_dsd_osr);

/* usbaudio_eq.c */
void        usbaudio_eq_init(void);
void        usbaudio_eq_load_presets_if_changed(int force);
void        usbaudio_eq_load_settings_if_changed(int force);
const char *usbaudio_eq_localized_preset_name(int idx);

#endif /* USBAUDIO_INTERNAL_H */
