#define _POSIX_C_SOURCE 200809L

#include "usbaudio_internal.h"
#include "cJSON.h"
#include "i18n.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    const char *id;
    const char *name_zh;
    const char *name_en;
    float       gains[USBLINK_MAX_BANDS];
} BuiltinPresetDef;

static const float DEFAULT_FREQS[USBLINK_MAX_BANDS] = {
    31.0f, 62.0f, 125.0f, 250.0f, 500.0f,
    1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f
};

/* Single source of truth for built-in EQ presets (31, 62, 125, 250, 500, 1k, 2k, 4k, 8k, 16k Hz) */
static const BuiltinPresetDef BUILTIN_PRESETS[USBLINK_BUILTIN_N] = {
    { "flat",   "平直原声 (Flat)",          "Flat",
      {  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f } },
    { "harman", "哈曼目标 (Harman IEM)",    "Harman IEM",
      {  4.5f,  5.5f,  2.5f, -2.0f, -0.5f,  0.5f,  3.0f,  4.0f,  1.0f,  2.5f } },
    { "bass",   "低频增强 (Bass Boost)",    "Bass Boost",
      {  7.5f,  8.5f,  5.5f,  1.5f, -1.5f, -2.0f, -0.5f,  0.5f,  1.5f,  1.5f } },
    { "vocal",  "人声清晰 (Vocal / ASMR)",  "Vocal / ASMR",
      { -4.5f, -4.0f, -2.5f,  0.0f,  2.0f,  4.5f,  5.5f,  3.0f, -3.5f,  2.0f } },
    { "retro",  "复古暖声 (Retro Warm)",    "Retro Warm",
      {  3.5f,  5.0f,  4.5f,  3.0f,  1.5f,  0.0f, -2.5f, -5.0f, -6.5f, -7.0f } },
    { "bright", "通透解析 (Bright Detail)", "Bright Detail",
      { -3.5f, -3.0f, -2.0f, -1.5f, -0.5f,  1.0f,  3.5f,  5.5f,  6.5f,  7.0f } },
    { "night",  "深夜轻听 (Late Night)",    "Late Night",
      {  5.5f,  6.0f,  3.0f,  1.0f, -0.5f, -1.0f, -2.5f, -3.5f, -1.5f, -2.5f } }
};

static LinkPreset   g_presets[USBLINK_MAX_PRESETS];
static int          g_preset_count = 0;
static LinkSettings g_settings;
static FileStamp    g_settings_stamp;
static FileStamp    g_presets_stamp;

static const BuiltinPresetDef *find_builtin_by_id(const char *id) {
    if (!id || !id[0]) return NULL;
    for (int i = 0; i < USBLINK_BUILTIN_N; i++) {
        if (strcmp(BUILTIN_PRESETS[i].id, id) == 0) return &BUILTIN_PRESETS[i];
    }
    return NULL;
}

static void fill_preset(LinkPreset *p, const char *id, const char *name,
                        int is_custom, const float gains[USBLINK_MAX_BANDS]) {
    memset(p, 0, sizeof(*p));
    snprintf(p->id, sizeof(p->id), "%s", id);
    snprintf(p->name, sizeof(p->name), "%s", name);
    p->is_custom = is_custom;
    p->eq_mode = EQ_MODE_GEQ;
    p->auto_preamp = 1;
    p->preamp_db = 0.0f;
    for (int i = 0; i < USBLINK_MAX_BANDS; i++) {
        p->bands[i].type = EQ_TYPE_PK;
        p->bands[i].enabled = 1;
        p->bands[i].freq_hz = DEFAULT_FREQS[i];
        p->bands[i].gain_db = gains ? gains[i] : 0.0f;
        p->bands[i].q = 1.414f;
    }
}

static void init_builtin_presets(void) {
    for (int i = 0; i < USBLINK_BUILTIN_N; i++) {
        fill_preset(&g_presets[i], BUILTIN_PRESETS[i].id,
                    BUILTIN_PRESETS[i].name_zh, 0, BUILTIN_PRESETS[i].gains);
    }
    for (int c = 0; c < USBLINK_CUSTOM_N; c++) {
        char id[32], name[48];
        snprintf(id, sizeof(id), "custom%d", c + 1);
        snprintf(name, sizeof(name), "自定义 %d", c + 1);
        fill_preset(&g_presets[USBLINK_BUILTIN_N + c], id, name, 1, BUILTIN_PRESETS[0].gains);
    }
    g_preset_count = USBLINK_MAX_PRESETS;
}

static void profile_default(LinkEqProfile *p, int enabled_def) {
    memset(p, 0, sizeof(*p));
    p->eq_enabled = enabled_def ? 1 : 0;
    snprintf(p->active_preset_id, sizeof(p->active_preset_id), "flat");
    p->eq_mode = EQ_MODE_GEQ;
    p->auto_preamp = 1;
    p->preamp_db = 0.0f;
    for (int i = 0; i < USBLINK_MAX_BANDS; i++) {
        p->bands[i].type = EQ_TYPE_PK;
        p->bands[i].enabled = 1;
        p->bands[i].freq_hz = DEFAULT_FREQS[i];
        p->bands[i].gain_db = 0.0f;
        p->bands[i].q = 1.414f;
    }
}

static void settings_default(LinkSettings *s) {
    memset(s, 0, sizeof(*s));
    s->vol_curve = 0;
    s->eq_enabled = 1;
    s->eq_install_on_boot = 1;
    snprintf(s->active_preset_id, sizeof(s->active_preset_id), "flat");
    s->eq_mode = EQ_MODE_GEQ;
    s->auto_preamp = 1;
    s->preamp_db = 0.0f;
    for (int i = 0; i < USBLINK_MAX_BANDS; i++) {
        s->bands[i].type = EQ_TYPE_PK;
        s->bands[i].enabled = 1;
        s->bands[i].freq_hz = DEFAULT_FREQS[i];
        s->bands[i].gain_db = 0.0f;
        s->bands[i].q = 1.414f;
    }
    profile_default(&s->builtin_eq, 0);
}

void usbaudio_eq_init(void) {
    init_builtin_presets();
    settings_default(&g_settings);
    memset(&g_settings_stamp, 0, sizeof(g_settings_stamp));
    memset(&g_presets_stamp, 0, sizeof(g_presets_stamp));
}

static void bands_from_json(const cJSON *arr, UsbEqBand *bands) {
    if (!cJSON_IsArray(arr)) return;
    int n = cJSON_GetArraySize(arr);
    if (n > USBLINK_MAX_BANDS) n = USBLINK_MAX_BANDS;
    for (int i = 0; i < n; i++) {
        cJSON *el = cJSON_GetArrayItem(arr, i);
        if (!cJSON_IsObject(el)) continue;
        cJSON *t = cJSON_GetObjectItemCaseSensitive(el, "type");
        cJSON *en = cJSON_GetObjectItemCaseSensitive(el, "enabled");
        cJSON *f = cJSON_GetObjectItemCaseSensitive(el, "freq");
        cJSON *g = cJSON_GetObjectItemCaseSensitive(el, "gain");
        cJSON *q = cJSON_GetObjectItemCaseSensitive(el, "q");
        if (cJSON_IsNumber(t)) bands[i].type = (int32_t)usblink_clamp_d(t->valuedouble, 0, 2);
        if (cJSON_IsBool(en)) bands[i].enabled = cJSON_IsTrue(en) ? 1 : 0;
        else if (cJSON_IsNumber(en)) bands[i].enabled = en->valueint ? 1 : 0;
        if (cJSON_IsNumber(f)) bands[i].freq_hz = usblink_clamp_f((float)f->valuedouble, 20.0f, 20000.0f);
        if (cJSON_IsNumber(g)) bands[i].gain_db = usblink_clamp_f((float)g->valuedouble, -12.0f, 12.0f);
        if (cJSON_IsNumber(q)) bands[i].q = usblink_clamp_f((float)q->valuedouble, 0.3f, 10.0f);
    }
}

static cJSON *bands_to_json(const UsbEqBand *bands) {
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < USBLINK_MAX_BANDS; i++) {
        cJSON *el = cJSON_CreateObject();
        cJSON_AddNumberToObject(el, "type", bands[i].type);
        cJSON_AddBoolToObject(el, "enabled", bands[i].enabled ? 1 : 0);
        cJSON_AddNumberToObject(el, "freq", (double)bands[i].freq_hz);
        cJSON_AddNumberToObject(el, "gain", (double)bands[i].gain_db);
        cJSON_AddNumberToObject(el, "q", (double)bands[i].q);
        cJSON_AddItemToArray(arr, el);
    }
    return arr;
}

static int find_preset_index_by_id(const char *id) {
    if (!id || !id[0]) return 0;
    for (int i = 0; i < g_preset_count; i++) {
        if (strcmp(g_presets[i].id, id) == 0) return i;
    }
    return 0;
}

const char *usbaudio_eq_localized_preset_name(int idx) {
    if (idx < 0 || idx >= g_preset_count) {
        return TR(BUILTIN_PRESETS[0].name_zh, BUILTIN_PRESETS[0].name_en);
    }
    const LinkPreset *p = &g_presets[idx];
    if (!p->is_custom) {
        const BuiltinPresetDef *def = find_builtin_by_id(p->id);
        if (def) return TR(def->name_zh, def->name_en);
    } else if (strncmp(p->id, "custom", 6) == 0) {
        int slot = atoi(p->id + 6);
        if (slot >= 1 && slot <= USBLINK_CUSTOM_N) {
            char def_zh[32], def_en[32];
            snprintf(def_zh, sizeof(def_zh), "自定义 %d", slot);
            snprintf(def_en, sizeof(def_en), "Custom %d", slot);
            if (!p->name[0] || strcmp(p->name, def_zh) == 0 || strcmp(p->name, def_en) == 0) {
                static char s_custom[USBLINK_CUSTOM_N][32];
                if (g_ui_lang == LANG_ZH) {
                    snprintf(s_custom[slot - 1], sizeof(s_custom[0]), "自定义 %d", slot);
                } else {
                    snprintf(s_custom[slot - 1], sizeof(s_custom[0]), "Custom %d", slot);
                }
                return s_custom[slot - 1];
            }
        }
    }
    return p->name[0] ? p->name : TR(BUILTIN_PRESETS[0].name_zh, BUILTIN_PRESETS[0].name_en);
}

static void sync_preset_label_to_state(void) {
    g_usblink_state.eq_enabled = g_settings.eq_enabled ? 1 : 0;
    snprintf(g_usblink_state.active_preset_id, sizeof(g_usblink_state.active_preset_id),
             "%s", g_settings.active_preset_id);
    int idx = find_preset_index_by_id(g_settings.active_preset_id);
    g_usblink_state.active_preset_idx = idx;
    snprintf(g_usblink_state.active_preset_name, sizeof(g_usblink_state.active_preset_name),
             "%s", usbaudio_eq_localized_preset_name(idx));

    g_usblink_state.builtin_eq_enabled = g_settings.builtin_eq.eq_enabled ? 1 : 0;
    snprintf(g_usblink_state.builtin_active_preset_id, sizeof(g_usblink_state.builtin_active_preset_id),
             "%s", g_settings.builtin_eq.active_preset_id);
    int bidx = find_preset_index_by_id(g_settings.builtin_eq.active_preset_id);
    g_usblink_state.builtin_active_preset_idx = bidx;
    snprintf(g_usblink_state.builtin_active_preset_name, sizeof(g_usblink_state.builtin_active_preset_name),
             "%s", usbaudio_eq_localized_preset_name(bidx));
}

void usbaudio_eq_load_presets_if_changed(int force) {
    if (!g_usblink_state.appdir[0]) return;
    char path[320];
    snprintf(path, sizeof(path), "%s/eq_presets.json", g_usblink_state.appdir);
    struct stat st;
    if (stat(path, &st) != 0) {
        snprintf(path, sizeof(path), "%s/presets.json", g_usblink_state.appdir);
        if (stat(path, &st) != 0) return;
    }
    if (!force && usblink_stamp_matches(&g_presets_stamp, &st)) return;
    usblink_stamp_set(&g_presets_stamp, &st);

    init_builtin_presets();
    char *txt = usblink_read_whole_file(path);
    if (!txt) return;
    cJSON *root = cJSON_Parse(txt);
    free(txt);
    if (!root) return;

    cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "custom_presets");
    if (cJSON_IsArray(arr)) {
        int n = cJSON_GetArraySize(arr);
        for (int i = 0; i < n; i++) {
            cJSON *item = cJSON_GetArrayItem(arr, i);
            if (!cJSON_IsObject(item)) continue;
            cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
            if (!cJSON_IsString(id) || !id->valuestring) continue;
            for (int k = USBLINK_BUILTIN_N; k < g_preset_count; k++) {
                if (strcmp(g_presets[k].id, id->valuestring) == 0) {
                    cJSON *nm = cJSON_GetObjectItemCaseSensitive(item, "name");
                    cJSON *md = cJSON_GetObjectItemCaseSensitive(item, "eq_mode");
                    cJSON *ap = cJSON_GetObjectItemCaseSensitive(item, "auto_preamp");
                    cJSON *pa = cJSON_GetObjectItemCaseSensitive(item, "preamp_db");
                    if (cJSON_IsString(nm) && nm->valuestring && nm->valuestring[0]) {
                        snprintf(g_presets[k].name, sizeof(g_presets[k].name), "%s", nm->valuestring);
                    }
                    if (cJSON_IsNumber(md)) g_presets[k].eq_mode = md->valueint ? EQ_MODE_PEQ : EQ_MODE_GEQ;
                    if (cJSON_IsBool(ap)) g_presets[k].auto_preamp = cJSON_IsTrue(ap) ? 1 : 0;
                    else if (cJSON_IsNumber(ap)) g_presets[k].auto_preamp = ap->valueint ? 1 : 0;
                    if (cJSON_IsNumber(pa)) g_presets[k].preamp_db = usblink_clamp_f((float)pa->valuedouble, -15.0f, 6.0f);
                    bands_from_json(cJSON_GetObjectItemCaseSensitive(item, "bands"), g_presets[k].bands);
                    break;
                }
            }
        }
    }
    cJSON_Delete(root);
}

void usbaudio_eq_load_settings_if_changed(int force) {
    if (!g_usblink_state.appdir[0]) return;
    char path[320];
    snprintf(path, sizeof(path), "%s/settings.json", g_usblink_state.appdir);
    struct stat st;
    if (stat(path, &st) != 0) {
        if (force) sync_preset_label_to_state();
        return;
    }
    if (!force && usblink_stamp_matches(&g_settings_stamp, &st)) return;
    usblink_stamp_set(&g_settings_stamp, &st);

    settings_default(&g_settings);
    char *txt = usblink_read_whole_file(path);
    if (!txt) {
        sync_preset_label_to_state();
        return;
    }
    cJSON *root = cJSON_Parse(txt);
    free(txt);
    if (!root) {
        sync_preset_label_to_state();
        return;
    }

    cJSON *v;
    v = cJSON_GetObjectItemCaseSensitive(root, "vol_curve");
    if (cJSON_IsNumber(v)) g_settings.vol_curve = (int)usblink_clamp_d(v->valuedouble, 0, 2);
    v = cJSON_GetObjectItemCaseSensitive(root, "eq_enabled");
    if (cJSON_IsBool(v)) g_settings.eq_enabled = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) g_settings.eq_enabled = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "eq_install_on_boot");
    if (cJSON_IsBool(v)) g_settings.eq_install_on_boot = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) g_settings.eq_install_on_boot = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "active_preset_id");
    if (cJSON_IsString(v) && v->valuestring) {
        snprintf(g_settings.active_preset_id, sizeof(g_settings.active_preset_id), "%s", v->valuestring);
    }
    v = cJSON_GetObjectItemCaseSensitive(root, "eq_mode");
    if (cJSON_IsNumber(v)) g_settings.eq_mode = v->valueint ? EQ_MODE_PEQ : EQ_MODE_GEQ;
    v = cJSON_GetObjectItemCaseSensitive(root, "auto_preamp");
    if (cJSON_IsBool(v)) g_settings.auto_preamp = cJSON_IsTrue(v) ? 1 : 0;
    else if (cJSON_IsNumber(v)) g_settings.auto_preamp = v->valueint ? 1 : 0;
    v = cJSON_GetObjectItemCaseSensitive(root, "preamp_db");
    if (cJSON_IsNumber(v)) g_settings.preamp_db = usblink_clamp_f((float)v->valuedouble, -15.0f, 6.0f);
    bands_from_json(cJSON_GetObjectItemCaseSensitive(root, "bands"), g_settings.bands);

    cJSON *bi = cJSON_GetObjectItemCaseSensitive(root, "builtin_eq");
    if (cJSON_IsObject(bi)) {
        v = cJSON_GetObjectItemCaseSensitive(bi, "eq_enabled");
        if (cJSON_IsBool(v)) g_settings.builtin_eq.eq_enabled = cJSON_IsTrue(v) ? 1 : 0;
        else if (cJSON_IsNumber(v)) g_settings.builtin_eq.eq_enabled = v->valueint ? 1 : 0;
        v = cJSON_GetObjectItemCaseSensitive(bi, "active_preset_id");
        if (cJSON_IsString(v) && v->valuestring) {
            snprintf(g_settings.builtin_eq.active_preset_id, sizeof(g_settings.builtin_eq.active_preset_id), "%s", v->valuestring);
        }
        v = cJSON_GetObjectItemCaseSensitive(bi, "eq_mode");
        if (cJSON_IsNumber(v)) g_settings.builtin_eq.eq_mode = v->valueint ? EQ_MODE_PEQ : EQ_MODE_GEQ;
        v = cJSON_GetObjectItemCaseSensitive(bi, "auto_preamp");
        if (cJSON_IsBool(v)) g_settings.builtin_eq.auto_preamp = cJSON_IsTrue(v) ? 1 : 0;
        else if (cJSON_IsNumber(v)) g_settings.builtin_eq.auto_preamp = v->valueint ? 1 : 0;
        v = cJSON_GetObjectItemCaseSensitive(bi, "preamp_db");
        if (cJSON_IsNumber(v)) g_settings.builtin_eq.preamp_db = usblink_clamp_f((float)v->valuedouble, -15.0f, 6.0f);
        bands_from_json(cJSON_GetObjectItemCaseSensitive(bi, "bands"), g_settings.builtin_eq.bands);
    }

    cJSON_Delete(root);
    sync_preset_label_to_state();
}

static int write_profile_shm(const char *shm_path, int enabled, int eq_mode,
                             int auto_preamp, float preamp_db,
                             const UsbEqBand *bands, int preserve_sw_vol) {
    int fd = open(shm_path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) != 0 || (size_t)st.st_size != sizeof(UsbEqShm)) {
        if (ftruncate(fd, (off_t)sizeof(UsbEqShm)) != 0) {
            close(fd);
            return 0;
        }
    }
    void *p = mmap(NULL, sizeof(UsbEqShm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return 0;

    UsbEqShm *dst = (UsbEqShm *)p;
    int is_init = (dst->magic == USBEQ_MAGIC && dst->abi_ver == USBEQ_ABI_VER);
    uint32_t next_ver = is_init ? (dst->version + 1) : 1;
    dst->magic = USBEQ_MAGIC;
    dst->abi_ver = USBEQ_ABI_VER;
    dst->enabled = enabled ? 1 : 0;
    dst->eq_mode = eq_mode;
    dst->auto_preamp = auto_preamp ? 1 : 0;
    dst->num_bands = USBLINK_MAX_BANDS;
    dst->preamp_db = usblink_clamp_f(preamp_db, -15.0f, 6.0f);
    for (int i = 0; i < USBLINK_MAX_BANDS; i++) {
        dst->bands[i] = bands[i];
    }
    if (!preserve_sw_vol || !is_init) {
        dst->sw_vol_active = 0;
        dst->sw_vol_gain = 1.0f;
    }
    __sync_synchronize();
    dst->version = next_ver;
    munmap(dst, sizeof(UsbEqShm));
    return 1;
}

static int save_app_settings_and_shm(void) {
    int shm_ok = 0;
    int file_ok = 1;
    /* 1. Write BOTH device-bound SHM files for zero-latency live EQ updates */
    shm_ok |= write_profile_shm(USBEQ_SHM_PATH, g_settings.eq_enabled, g_settings.eq_mode,
                                g_settings.auto_preamp, g_settings.preamp_db, g_settings.bands, 1);
    shm_ok |= write_profile_shm(USBEQ_BUILTIN_SHM_PATH, g_settings.builtin_eq.eq_enabled,
                                g_settings.builtin_eq.eq_mode, g_settings.builtin_eq.auto_preamp,
                                g_settings.builtin_eq.preamp_db, g_settings.builtin_eq.bands, 0);

    /* 2. Persist both USB & built-in EQ profiles to <appdir>/settings.json */
    if (g_usblink_state.appdir[0]) {
        char path[320];
        snprintf(path, sizeof(path), "%s/settings.json", g_usblink_state.appdir);
        cJSON *root = cJSON_CreateObject();
        cJSON_AddNumberToObject(root, "vol_curve", g_settings.vol_curve);
        cJSON_AddBoolToObject(root, "eq_enabled", g_settings.eq_enabled ? 1 : 0);
        cJSON_AddBoolToObject(root, "eq_install_on_boot", g_settings.eq_install_on_boot ? 1 : 0);
        cJSON_AddStringToObject(root, "active_preset_id", g_settings.active_preset_id);
        cJSON_AddNumberToObject(root, "eq_mode", g_settings.eq_mode);
        cJSON_AddBoolToObject(root, "auto_preamp", g_settings.auto_preamp ? 1 : 0);
        cJSON_AddNumberToObject(root, "preamp_db", (double)g_settings.preamp_db);
        cJSON_AddItemToObject(root, "bands", bands_to_json(g_settings.bands));

        cJSON *bi = cJSON_CreateObject();
        cJSON_AddBoolToObject(bi, "eq_enabled", g_settings.builtin_eq.eq_enabled ? 1 : 0);
        cJSON_AddStringToObject(bi, "active_preset_id", g_settings.builtin_eq.active_preset_id);
        cJSON_AddNumberToObject(bi, "eq_mode", g_settings.builtin_eq.eq_mode);
        cJSON_AddBoolToObject(bi, "auto_preamp", g_settings.builtin_eq.auto_preamp ? 1 : 0);
        cJSON_AddNumberToObject(bi, "preamp_db", (double)g_settings.builtin_eq.preamp_db);
        cJSON_AddItemToObject(bi, "bands", bands_to_json(g_settings.builtin_eq.bands));
        cJSON_AddItemToObject(root, "builtin_eq", bi);

        char *out = cJSON_Print(root);
        cJSON_Delete(root);
        if (out) {
            if (usblink_write_file_atomic(path, out) != 0) file_ok = 0;
            free(out);
            struct stat st;
            if (file_ok && stat(path, &st) == 0) usblink_stamp_set(&g_settings_stamp, &st);
        } else {
            file_ok = 0;
        }
    }

    /* 3. Notify usbaudio_daemon to reload */
    int rfd = open(USBEQ_RELOAD_FLAG, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (rfd >= 0) close(rfd);

    sync_preset_label_to_state();
    return (shm_ok || file_ok) ? 0 : -1;
}

int usbaudio_link_preset_count(void) {
    return g_preset_count;
}

const char *usbaudio_link_preset_name(int idx) {
    return usbaudio_eq_localized_preset_name(idx);
}

int usbaudio_link_set_eq_enabled_for(int is_builtin, int enabled) {
    if (!g_usblink_state.daemon_alive) return -1;
    if (is_builtin) g_settings.builtin_eq.eq_enabled = enabled ? 1 : 0;
    else g_settings.eq_enabled = enabled ? 1 : 0;
    return save_app_settings_and_shm();
}

int usbaudio_link_select_preset_for(int is_builtin, int preset_idx) {
    if (!g_usblink_state.daemon_alive) return -1;
    if (preset_idx < 0 || preset_idx >= g_preset_count) return -1;
    const LinkPreset *p = &g_presets[preset_idx];
    if (is_builtin) {
        snprintf(g_settings.builtin_eq.active_preset_id, sizeof(g_settings.builtin_eq.active_preset_id), "%s", p->id);
        g_settings.builtin_eq.eq_mode = p->eq_mode;
        g_settings.builtin_eq.auto_preamp = p->auto_preamp;
        g_settings.builtin_eq.preamp_db = p->preamp_db;
        for (int i = 0; i < USBLINK_MAX_BANDS; i++) g_settings.builtin_eq.bands[i] = p->bands[i];
    } else {
        snprintf(g_settings.active_preset_id, sizeof(g_settings.active_preset_id), "%s", p->id);
        g_settings.eq_mode = p->eq_mode;
        g_settings.auto_preamp = p->auto_preamp;
        g_settings.preamp_db = p->preamp_db;
        for (int i = 0; i < USBLINK_MAX_BANDS; i++) g_settings.bands[i] = p->bands[i];
    }
    return save_app_settings_and_shm();
}

int usbaudio_link_select_preset_by_id_for(int is_builtin, const char *preset_id) {
    if (!preset_id || !preset_id[0]) return -1;
    for (int i = 0; i < g_preset_count; i++) {
        if (strcmp(g_presets[i].id, preset_id) == 0) {
            return usbaudio_link_select_preset_for(is_builtin, i);
        }
    }
    return -1;
}

int usbaudio_link_set_eq_enabled(int enabled) {
    return usbaudio_link_set_eq_enabled_for(!g_usblink_state.connected, enabled);
}

int usbaudio_link_select_preset(int preset_idx) {
    return usbaudio_link_select_preset_for(!g_usblink_state.connected, preset_idx);
}

int usbaudio_link_select_preset_by_id(const char *preset_id) {
    return usbaudio_link_select_preset_by_id_for(!g_usblink_state.connected, preset_id);
}

const char *usbaudio_link_dim_eq_preset_id(int mode) {
    switch (mode) {
    case USB_DIM_EQ_NIGHT: return "night";
    case USB_DIM_EQ_VOCAL: return "vocal";
    case USB_DIM_EQ_FLAT:  return "flat";
    default:               return NULL;
    }
}

const char *usbaudio_link_dim_eq_label(int mode) {
    const char *id = usbaudio_link_dim_eq_preset_id(mode);
    const BuiltinPresetDef *def = find_builtin_by_id(id);
    if (def) return TR(def->name_zh, def->name_en);
    return TR("不切换", "No Change");
}
