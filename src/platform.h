#ifndef VIBE_PLATFORM_H
#define VIBE_PLATFORM_H

#include <SDL.h>

/* Display / safe screen-off / dim night mode (/dev/disp ioctl, never fb0/blank) */
void platform_set_display_opts(int use_ioctl, int use_backlight, int default_bl);
void platform_set_dim_opts(int dim_bl, int overlay_alpha, int led_dim_pct);
int  platform_disp_get_brightness(void);
void platform_disp_set_brightness(int v);
void platform_screen_off(SDL_Renderer *ren);
void platform_screen_wake(void);
int  platform_is_screen_off(void);
void platform_set_dim_mode(int on);
int  platform_is_dim_mode(void);
int  platform_dim_overlay_alpha(void);
void platform_restore_brightness(void);

/* RGB LED synchronization & 23-slot stereo VU reactive lighting */
typedef enum {
    LED_MODE_OFF = 0,    /* 关闭 */
    LED_MODE_STATIC = 1, /* 静态跟随封面/主题色 */
    LED_MODE_VU = 2,     /* 音频律动 (立体声 VU) */
    LED_MODE_COUNT = 3
} LedMode;

void        platform_led_shutdown(void);
void        platform_led_set_mode(LedMode mode);
LedMode     platform_led_get_mode(void);
const char *platform_led_mode_label(LedMode mode);
void        platform_led_set_screen_off_dark(int dark_on_screen_off);
void        platform_led_update(SDL_Color accent, float vu_l, float vu_r, int playing,
                                int low_power_dim, int bat_pct, int charging, int in_bg);

/* CPU frequency & governor management (Allwinner A133P / BrickTools compatible) */
typedef enum {
    CPU_MODE_DEFAULT = 0,
    CPU_MODE_ULTRA_LOW,
    CPU_MODE_LOW,
    CPU_MODE_BALANCED,
    CPU_MODE_PERF,
    CPU_MODE_COUNT
} CpuMode;

void        platform_cpu_shutdown(void);
void        platform_cpu_set_mode(CpuMode mode);
CpuMode     platform_cpu_get_mode(void);
const char *platform_cpu_mode_label(CpuMode mode);
int         platform_cpu_applied_mhz(void);

/* CPU independent undervolting (tcs4838 @ 6-0041 REG 0x00, 12.5 mV/step) */
typedef enum {
    CPU_UV_OFF = 0,          /* 关闭 (0 mV，原厂电压与动态调频) */
    CPU_UV_CONSERVATIVE,     /* 保守 (高安全裕量，锁频降压) */
    CPU_UV_RECOMMENDED,      /* 推荐 (实机满载稳压，锁频降压) */
    CPU_UV_COUNT
} CpuUvMode;

void        platform_cpu_uv_set_mode(CpuUvMode mode);
CpuUvMode   platform_cpu_uv_get_mode(void);
const char *platform_cpu_uv_mode_label(CpuUvMode mode);
int         platform_cpu_uv_available(void);
int         platform_cpu_uv_applied_mv_x10(void);
int         platform_cpu_vcpu_mv_x10(void);
int         platform_cpu_uv_steps_for_khz(int khz, CpuUvMode mode);

/* Screen-off power-saving profile (auto DVFS + CPU hotplug on screen off, auto restore on wake) */
typedef enum {
    ECO_MODE_OFF = 0,       /* 关闭（息屏不降频不关核） */
    ECO_MODE_LIGHT,         /* 轻度（816MHz 全核） */
    ECO_MODE_BALANCED,      /* 均衡（600MHz 3核） */
    ECO_MODE_EXTREME,       /* 极致（408MHz 双核 + 息屏关灯） */
    ECO_MODE_COUNT
} EcoMode;

void        platform_eco_set_mode(EcoMode mode);
EcoMode     platform_eco_get_mode(void);
const char *platform_eco_mode_label(EcoMode mode);

/* Keep-awake (prevent Stock OS S3 suspend) & exclusive power-button interception */
typedef enum {
    PWRKEY_NONE = 0,
    PWRKEY_SHORT_PRESS,   /* Short press (< 1.5s): toggle safe screen-off / wake */
    PWRKEY_LONG_PRESS     /* Long press (>= 1.5s): prompt confirm poweroff modal */
} PowerKeyEvent;

void          platform_keep_awake_set(int enabled);
int           platform_keep_awake_get(void);
void          platform_keep_awake_shutdown(void);
int           platform_powerkey_active(void);
PowerKeyEvent platform_powerkey_poll(unsigned int now_ms);

/* Foreground/background hardware handoff (yields CPU/LED/power-key/daemons to games in BG) */
void platform_enter_foreground(void);
void platform_leave_foreground(void);

/* Clean system poweroff */
void platform_poweroff(void);

#endif /* VIBE_PLATFORM_H */
