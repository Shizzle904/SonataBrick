#define _POSIX_C_SOURCE 200809L

#include "usbaudio_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const int STD_CONTINUOUS_RATES[] = {
    44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000
};

static void trim_line(char *s) {
    size_t l = strlen(s);
    while (l > 0 && (s[l - 1] == '\n' || s[l - 1] == '\r' ||
                     s[l - 1] == ' ' || s[l - 1] == '\t')) {
        s[--l] = '\0';
    }
}

static int infer_bit_depth_from_fmt(const char *fmt) {
    if (!fmt) return 0;
    if (strstr(fmt, "32") || strstr(fmt, "FLOAT")) return 32;
    if (strstr(fmt, "24")) return 24;
    if (strstr(fmt, "16")) return 16;
    if (strstr(fmt, "8"))  return 8;
    return 0;
}

static void add_unique_rate(int *rates, int *count, int max_rates, int r) {
    if (r < 8000 || r > 384000) return;
    for (int i = 0; i < *count; i++) {
        if (rates[i] == r) return;
    }
    if (*count < max_rates) rates[(*count)++] = r;
}

static void sort_rates_asc(int *rates, int count) {
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            if (rates[j] < rates[i]) {
                int tmp = rates[i];
                rates[i] = rates[j];
                rates[j] = tmp;
            }
        }
    }
}

static void parse_rates_field(const char *p, int *rates, int *count, int max_rates,
                              int *out_continuous, int *out_min, int *out_max) {
    if (strstr(p, "continuous")) {
        long lo = 0, hi = 0;
        if (sscanf(p, " %ld - %ld", &lo, &hi) == 2 && hi >= lo) {
            if (out_continuous) *out_continuous = 1;
            if (out_min) *out_min = (int)lo;
            if (out_max) *out_max = (int)hi;
            for (size_t i = 0; i < sizeof(STD_CONTINUOUS_RATES) / sizeof(STD_CONTINUOUS_RATES[0]); i++) {
                if (STD_CONTINUOUS_RATES[i] >= lo && STD_CONTINUOUS_RATES[i] <= hi) {
                    add_unique_rate(rates, count, max_rates, STD_CONTINUOUS_RATES[i]);
                }
            }
        }
    } else {
        while (*p) {
            while (*p && (*p < '0' || *p > '9')) p++;
            if (!*p) break;
            char *endp = NULL;
            long v = strtol(p, &endp, 10);
            if (endp == p) break;
            add_unique_rate(rates, count, max_rates, (int)v);
            p = endp;
        }
    }
}

/* Unified /proc/asound/card<N>/stream0 Playback parser (supports continuous rates up to 384000 Hz) */
static void parse_stream0_playback(int card_idx,
                                   UsbDacAltset *altsets, int *out_num_altsets, int max_altsets,
                                   int *all_rates, int *out_num_rates, int max_rates,
                                   unsigned int *out_fmt_mask) {
    if (out_num_altsets) *out_num_altsets = 0;
    if (out_num_rates) *out_num_rates = 0;
    if (out_fmt_mask) *out_fmt_mask = 0u;
    if (card_idx < 1) return;

    char path[96];
    snprintf(path, sizeof(path), "/proc/asound/card%d/stream0", card_idx);
    FILE *fp = fopen(path, "re");
    if (!fp) return;

    char line[256];
    int in_playback = 0;
    UsbDacAltset *cur = NULL;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "Playback:", 9) == 0) {
            in_playback = 1;
            cur = NULL;
            continue;
        }
        if (strncmp(line, "Capture:", 8) == 0) {
            in_playback = 0;
            cur = NULL;
            continue;
        }
        if (!in_playback) continue;

        char *p;
        if (altsets && out_num_altsets && (p = strstr(line, "Altset ")) != NULL) {
            int aid = atoi(p + 7);
            if (*out_num_altsets < max_altsets) {
                cur = &altsets[(*out_num_altsets)++];
                memset(cur, 0, sizeof(*cur));
                cur->altset_id = aid;
            } else {
                cur = NULL;
            }
            continue;
        }

        if ((p = strstr(line, "Rates:")) != NULL) {
            const char *rp = p + 6;
            if (cur) {
                parse_rates_field(rp, cur->rates, &cur->num_rates, USBLINK_MAX_RATES,
                                  &cur->continuous, &cur->rate_min, &cur->rate_max);
                sort_rates_asc(cur->rates, cur->num_rates);
            }
            if (all_rates && out_num_rates) {
                parse_rates_field(rp, all_rates, out_num_rates, max_rates,
                                  NULL, NULL, NULL);
            }
            continue;
        }

        if ((p = strstr(line, "Format:")) != NULL) {
            p += 7;
            while (*p == ' ' || *p == '\t') p++;
            char fmt_tmp[32];
            snprintf(fmt_tmp, sizeof(fmt_tmp), "%s", p);
            trim_line(fmt_tmp);
            if (out_fmt_mask) {
                if (strstr(fmt_tmp, "S32")) *out_fmt_mask |= USBLINK_FMT_S32;
                else if (strstr(fmt_tmp, "S24")) *out_fmt_mask |= USBLINK_FMT_S24;
                else if (strstr(fmt_tmp, "S16")) *out_fmt_mask |= USBLINK_FMT_S16;
            }
            if (cur) {
                snprintf(cur->format, sizeof(cur->format), "%s", fmt_tmp);
                if (cur->bit_depth == 0) {
                    cur->bit_depth = infer_bit_depth_from_fmt(cur->format);
                }
            }
        } else if (!cur) {
            continue;
        } else if ((p = strstr(line, "Channels:")) != NULL) {
            cur->channels = atoi(p + 9);
        } else if ((p = strstr(line, "Bits:")) != NULL) {
            int b = atoi(p + 5);
            if (b > 0) cur->bit_depth = b;
        }
    }
    fclose(fp);

    if (all_rates && out_num_rates) {
        sort_rates_asc(all_rates, *out_num_rates);
    }
}

void usbaudio_procfs_parse_rates(int card_idx, int *out_rates, int *out_n, int max_rates) {
    if (!out_rates || !out_n || max_rates <= 0) return;
    parse_stream0_playback(card_idx, NULL, NULL, 0, out_rates, out_n, max_rates, NULL);
}

void usbaudio_procfs_query_caps(int card_idx, int *out_rates, int *out_n, int max_rates,
                                unsigned int *out_fmt_mask) {
    parse_stream0_playback(card_idx, NULL, NULL, 0, out_rates, out_n, max_rates, out_fmt_mask);
}

int usbaudio_link_get_dac_detail(UsbDacDetail *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    out->card_index = -1;

    if (!g_usblink_state.daemon_alive || !g_usblink_state.connected || g_usblink_state.card_index < 1) {
        return -1;
    }

    int card = g_usblink_state.card_index;
    out->valid = 1;
    out->card_index = card;
    snprintf(out->card_name, sizeof(out->card_name), "%s", g_usblink_state.card_name);
    snprintf(out->mixer_name, sizeof(out->mixer_name), "%s", g_usblink_state.mixer_name);
    out->db_min = g_usblink_state.db_min;
    out->db_max = g_usblink_state.db_max;
    out->db_cur = g_usblink_state.db_cur;
    out->sw_vol_fallback = g_usblink_state.sw_vol_fallback;

    /* 1. Read USB VID:PID */
    char path[96];
    snprintf(path, sizeof(path), "/proc/asound/card%d/usbid", card);
    FILE *fp = fopen(path, "re");
    if (fp) {
        if (fgets(out->usbid, (int)sizeof(out->usbid), fp)) {
            trim_line(out->usbid);
        }
        fclose(fp);
    }

    /* 2. Parse /proc/asound/card<N>/stream0 Playback altsets */
    parse_stream0_playback(card, out->altsets, &out->num_altsets, USBLINK_MAX_ALTSETS,
                           NULL, NULL, 0, NULL);

    /* 3. Read live ALSA hw_params */
    snprintf(path, sizeof(path), "/proc/asound/card%d/pcm0p/sub0/hw_params", card);
    fp = fopen(path, "re");
    if (fp) {
        char line[128];
        while (fgets(line, sizeof(line), fp)) {
            trim_line(line);
            if (strcmp(line, "closed") == 0) {
                out->hw_active = 0;
                break;
            }
            if (strncmp(line, "format:", 7) == 0) {
                const char *p = line + 7;
                while (*p == ' ' || *p == '\t') p++;
                snprintf(out->hw_format, sizeof(out->hw_format), "%s", p);
                out->hw_active = 1;
            } else if (strncmp(line, "channels:", 9) == 0) {
                out->hw_channels = atoi(line + 9);
            } else if (strncmp(line, "rate:", 5) == 0) {
                out->hw_rate = atoi(line + 5);
            }
        }
        fclose(fp);
    }

    return 0;
}
