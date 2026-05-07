/**
 * @file app_pomodoro.c
 */
#include "app_pomodoro.h"

#include "button_buzzer.h"
#include "rtc_pcf85063.h"

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <string.h>
#include <sys/time.h>
#include <time.h>

static const char *TAG = "app_pomodoro";

#define POMO_TASK_STACK   4096
#define POMO_TASK_PRIO    4
#define POLL_MS           200

#define BEEP_FREQ_HZ      3500U
#define BEEP_SHORT_MS     70U
#define BEEP_GAP_MS       55U

typedef struct {
    bool use_wall_end;
    time_t end_epoch;

    bool use_mono_end;
    int64_t end_mono_us;
} pomodoro_deadline_t;

static TaskHandle_t s_task;
static SemaphoreHandle_t s_mtx;

static volatile bool s_running;
static pomodoro_deadline_t s_dl;
static uint32_t s_rem_s;
static uint32_t s_total_s;

static app_pomodoro_ui_tick_fn s_ui_hook;
static void *s_ui_ud;

static void play_two_quick_beeps(void)
{
    button_buzzer_play(BEEP_FREQ_HZ, BEEP_SHORT_MS);
    vTaskDelay(pdMS_TO_TICKS(BEEP_GAP_MS));
    button_buzzer_play(BEEP_FREQ_HZ, BEEP_SHORT_MS);
}

static void play_alarm_cycle(void)
{
    /* One cycle: three quick beeps. */
    for (int i = 0; i < 3; i++) {
        button_buzzer_play(BEEP_FREQ_HZ, BEEP_SHORT_MS);
        vTaskDelay(pdMS_TO_TICKS(BEEP_GAP_MS));
    }
}

static void play_alarm_pattern(void)
{
    /* Spec: 3 quick beeps as one cycle, repeat cycle 4 times. */
    for (int c = 0; c < 4; c++) {
        play_alarm_cycle();
        vTaskDelay(pdMS_TO_TICKS(260));
    }
}

static bool read_epoch_now(time_t *out_epoch)
{
    if (!out_epoch) {
        return false;
    }

    struct tm tm_rtc;
    memset(&tm_rtc, 0, sizeof(tm_rtc));

    if (rtc_pcf85063_present()) {
        if (rtc_pcf85063_read_local_tm(&tm_rtc) == ESP_OK) {
            tm_rtc.tm_isdst = -1;
            time_t t = mktime(&tm_rtc);
            if (t != (time_t)-1) {
                *out_epoch = t;
                return true;
            }
        }
    }

    /* libc wall clock (may be SNTP-backed) */
    const time_t t = time(NULL);
    if (t == (time_t)-1) {
        return false;
    }
    *out_epoch = t;
    return true;
}

static void ui_notify_locked(void)
{
    if (s_ui_hook) {
        s_ui_hook(s_rem_s, s_running, s_ui_ud);
    }
}

static void recompute_remaining_locked(void)
{
    if (!s_running) {
        if (s_rem_s != 0u) {
            s_rem_s = 0u;
            ui_notify_locked();
        }
        return;
    }

    uint32_t rem = 0;

    if (s_dl.use_wall_end) {
        time_t now = 0;
        if (!read_epoch_now(&now)) {
            /* If we can't read time, hold last value (best effort). */
            return;
        }
        if (now >= s_dl.end_epoch) {
            rem = 0;
        } else {
            const time_t diff = s_dl.end_epoch - now;
            rem = (uint32_t)((diff > 0) ? diff : 0);
        }
    } else if (s_dl.use_mono_end) {
        const int64_t now_us = (int64_t)esp_timer_get_time();
        if (now_us >= s_dl.end_mono_us) {
            rem = 0;
        } else {
            const int64_t left_us = s_dl.end_mono_us - now_us;
            rem = (uint32_t)((left_us + 999999LL) / 1000000LL);
        }
    } else {
        s_running = false;
        rem = 0;
    }

    if (rem != s_rem_s) {
        s_rem_s = rem;
        ui_notify_locked();
    }

    if (rem == 0u) {
        s_running = false;
        s_total_s = 0u;
        s_dl.use_wall_end = false;
        s_dl.use_mono_end = false;
        play_alarm_pattern();
        if (s_rem_s != 0u) {
            s_rem_s = 0u;
        }
        ui_notify_locked();
    }
}

static void arm_deadline_locked(uint32_t duration_s)
{
    memset(&s_dl, 0, sizeof(s_dl));

    time_t now = 0;
    if (read_epoch_now(&now)) {
        s_dl.use_wall_end = true;
        s_dl.end_epoch = now + (time_t)duration_s;
        ESP_LOGI(TAG, "armed wall end: now=%lld dur=%lu end=%lld", (long long)now, (unsigned long)duration_s, (long long)s_dl.end_epoch);
        return;
    }

    s_dl.use_mono_end = true;
    s_dl.end_mono_us = (int64_t)esp_timer_get_time() + (int64_t)duration_s * 1000000LL;
    ESP_LOGW(TAG, "RTC/time unavailable; using monotonic end (+ %lu s)", (unsigned long)duration_s);
}

static void pomodoro_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
            recompute_remaining_locked();
            xSemaphoreGive(s_mtx);
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

void app_pomodoro_init(void)
{
    static bool s_inited;
    if (s_inited) {
        return;
    }
    s_inited = true;

    s_mtx = xSemaphoreCreateMutex();
    if (!s_mtx) {
        ESP_LOGE(TAG, "mutex create failed");
        return;
    }

    if (xTaskCreatePinnedToCore(pomodoro_task, "pomodoro", POMO_TASK_STACK, NULL, POMO_TASK_PRIO, &s_task, tskNO_AFFINITY) !=
        pdPASS) {
        ESP_LOGE(TAG, "task create failed");
    }
}

static bool pomodoro_try_arm(uint32_t duration_s)
{
    if (duration_s == 0u) {
        return false;
    }
    if (!s_mtx) {
        app_pomodoro_init();
    }
    if (!s_mtx) {
        return false;
    }

    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) != pdTRUE) {
        return false;
    }

    s_running = true;
    s_rem_s = duration_s;
    s_total_s = duration_s;
    arm_deadline_locked(duration_s);
    ui_notify_locked();
    xSemaphoreGive(s_mtx);
    return true;
}

void app_pomodoro_arm(uint32_t duration_s)
{
    (void)pomodoro_try_arm(duration_s);
}

void app_pomodoro_start(uint32_t duration_s)
{
    if (pomodoro_try_arm(duration_s)) {
        play_two_quick_beeps();
    }
}

void app_pomodoro_cancel(void)
{
    if (!s_mtx) {
        return;
    }
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) != pdTRUE) {
        return;
    }
    s_running = false;
    s_rem_s = 0u;
    s_total_s = 0u;
    s_dl.use_wall_end = false;
    s_dl.use_mono_end = false;
    ui_notify_locked();
    xSemaphoreGive(s_mtx);
}

uint32_t app_pomodoro_remaining_s(void)
{
    if (!s_mtx) {
        return 0;
    }
    uint32_t r = 0;
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        r = s_rem_s;
        xSemaphoreGive(s_mtx);
    }
    return r;
}

uint32_t app_pomodoro_total_s(void)
{
    if (!s_mtx) {
        return 0;
    }
    uint32_t t = 0;
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        t = s_total_s;
        xSemaphoreGive(s_mtx);
    }
    return t;
}

bool app_pomodoro_is_running(void)
{
    if (!s_mtx) {
        return false;
    }
    bool r = false;
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        r = s_running;
        xSemaphoreGive(s_mtx);
    }
    return r;
}

void app_pomodoro_set_ui_hook(app_pomodoro_ui_tick_fn cb, void *user_data)
{
    if (!s_mtx) {
        app_pomodoro_init();
    }
    if (!s_mtx) {
        return;
    }
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(200)) != pdTRUE) {
        return;
    }
    s_ui_hook = cb;
    s_ui_ud = user_data;
    ui_notify_locked();
    xSemaphoreGive(s_mtx);
}
