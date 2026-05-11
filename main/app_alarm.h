/**
 * @file app_alarm.h
 * @brief Up to five weekday alarms: wall-time match, non-blocking buzzer pattern.
 *
 * All slot fields (enabled, time, weekday mask) are stored in NVS namespace @c app_alarm
 * key @c slots so settings survive power loss and reboot without reconfiguration.
 */
#ifndef APP_ALARM_H
#define APP_ALARM_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define APP_ALARM_COUNT 5

/** tm_wday: 0 = Sunday … bit 0 = Sunday … bit 6 = Saturday */
typedef struct {
    bool     enabled;
    uint8_t hour;       /* 0–23 */
    uint8_t minute;     /* 0–59 */
    uint8_t wday_mask; /* bits 0–6 = Sun–Sat */
} app_alarm_slot_t;

void app_alarm_init(void);

void app_alarm_get_slot(int index, app_alarm_slot_t *out);
void app_alarm_set_slot(int index, const app_alarm_slot_t *slot);

/** Persist current RAM copy (after @ref app_alarm_set_slot or toggle). */
void app_alarm_save(void);

bool app_alarm_any_enabled(void);

/**
 * @return true if alarm sequence is running (GPIO0 dismiss applies).
 */
bool app_alarm_is_ringing(void);

/**
 * Stop current ring pattern (e.g. GPIO0 while ringing).
 * Safe from any task.
 */
void app_alarm_stop_ringing(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_ALARM_H */
