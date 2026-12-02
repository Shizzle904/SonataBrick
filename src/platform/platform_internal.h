#ifndef VIBE_PLATFORM_INTERNAL_H
#define VIBE_PLATFORM_INTERNAL_H

#include "platform.h"

/* Shared cross-module platform state */
extern int g_in_foreground;
extern int g_screen_off;
extern int g_dim_mode;
extern int dim_brightness;
extern int led_dim_scale;

/* LED internal lifecycle hooks */
void platform_led_init(void);
void platform_led_close_frame_fd(void);

/* CPU / Eco internal lifecycle hooks */
void platform_cpu_init(void);
void platform_cpu_apply_current_mode(void);
void platform_cpu_restore_stock_only(void);
void platform_eco_on_screen_off(void);
void platform_eco_restore_screen_on(void);
int  platform_eco_is_extreme(void);

#endif /* VIBE_PLATFORM_INTERNAL_H */
