/**
 * @file app_pomodoro.h
 * @brief Background Pomodoro timer (survives leaving the LVGL page).
 *
 * Time base:
 * - Prefer PCF85063 civil time via @ref rtc_pcf85063_read_local_tm when present.
 * - Fall back to libc @c time(NULL) (still OK while SNTP has synced) if RTC read fails.
 */
#ifndef APP_POMODORO_H
#define APP_POMODORO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void app_pomodoro_init(void);

/**
 * Start/restart a countdown for @p duration_s seconds.
 * Triggers a short "armed" beep pattern immediately (two quick beeps).
 */
void app_pomodoro_start(uint32_t duration_s);

/**
 * Same as @ref app_pomodoro_start but does not play buzzer (UI may have already signaled).
 */
void app_pomodoro_arm(uint32_t duration_s);

/** Cancel countdown immediately (silent) and clear remaining/total. */
void app_pomodoro_cancel(void);

/** @return 0 if idle or finished; otherwise seconds remaining (ceil). */
uint32_t app_pomodoro_remaining_s(void);

/** @return Total seconds of currently armed timer; 0 if idle. */
uint32_t app_pomodoro_total_s(void);

bool app_pomodoro_is_running(void);

typedef void (*app_pomodoro_ui_tick_fn)(uint32_t remaining_s, bool running, void *user_data);

/**
 * Optional UI hook invoked from the Pomodoro task when state/remaining changes.
 * If you touch LVGL, marshal with @c lv_async_call from inside this callback.
 */
void app_pomodoro_set_ui_hook(app_pomodoro_ui_tick_fn cb, void *user_data);

#ifdef __cplusplus
}
#endif

#endif /* APP_POMODORO_H */
