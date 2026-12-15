/*
 * Zero-Dependency ALSA Native DSD Playback Backend (via runtime dlopen("libasound.so.2"))
 * - Opens hw:<card>,0 directly with DSD_U32_BE / DSD_U32_LE / DSD_U16_BE / DSD_U16_LE
 * - Pull-callback model identical to SDL_AudioCallback so audio engines can switch
 *   between SDL PCM/DoP and ALSA Native DSD with minimal glue code
 * - Zero new compile-time NEEDED shared library dependencies (libasound.so.2 is native on Brick)
 */
#ifndef OS_ALSA_DSD_H
#define OS_ALSA_DSD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*OsAlsaDsdCallback)(void *userdata, uint8_t *stream, int len);

typedef struct OsAlsaDsdDev OsAlsaDsdDev;

/* Open hw:<card_index>,0 in Native DSD mode.
 * native_fmt_bit: one of OS_DAC_FMT_DSD_U32_BE / U32_LE / U16_BE / U16_LE.
 * rate: hardware ALSA rate (e.g. 88200 / 176400 / 352800).
 * Returns NULL if libasound.so.2 or the DAC rejects Native DSD (caller falls back to DoP/PCM). */
OsAlsaDsdDev *os_alsa_dsd_open(int card_index, unsigned int native_fmt_bit, int rate,
                               OsAlsaDsdCallback cb, void *userdata);

void os_alsa_dsd_close(OsAlsaDsdDev *dev);
void os_alsa_dsd_pause(OsAlsaDsdDev *dev, int pause_on);
int  os_alsa_dsd_bytes_per_frame(const OsAlsaDsdDev *dev);
int  os_alsa_dsd_rate(const OsAlsaDsdDev *dev);

/* Direct ALSA PCM backend for Bluetooth (BlueALSA).
 * Bypasses SDL2's ALSA wrapper (whose snd_pcm_drain deadlocks bluealsa ioplug on close/disconnect)
 * and uses non-blocking snd_pcm_wait + snd_pcm_drop for instant pause, hotplug, and clean exit. */
typedef struct OsAlsaBtDev OsAlsaBtDev;

OsAlsaBtDev *os_alsa_bt_open(int rate, int want_24bit, OsAlsaDsdCallback cb, void *userdata);
void os_alsa_bt_close(OsAlsaBtDev *dev);
void os_alsa_bt_pause(OsAlsaBtDev *dev, int pause_on);
int  os_alsa_bt_bytes_per_frame(const OsAlsaBtDev *dev);
int  os_alsa_bt_hw_bits(const OsAlsaBtDev *dev);
int  os_alsa_bt_rate(const OsAlsaBtDev *dev);
int  os_alsa_bt_period_frames(const OsAlsaBtDev *dev);
const char *os_alsa_bt_dev_name(const OsAlsaBtDev *dev);

#ifdef __cplusplus
}
#endif

#endif /* OS_ALSA_DSD_H */
