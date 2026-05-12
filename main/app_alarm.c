/**
 * @file app_alarm.c
 */
#include "app_alarm.h"

#include "app_time.h"
#include "button_buzzer.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include <string.h>

static const char *TAG = "app_alarm";

#define NVS_NS  "app_alarm"
#define NVS_KEY "slots"

#define RING_GROUPS        100
#define RING_BEEPS_PER_GRP 3
#define BEEP_FREQ_HZ       3500U
#define BEEP_MS            70U
#define BEEP_INTRA_GAP_MS  55U
#define BEEP_INTER_GRP_MS  260U

#define SVC_POLL_MS 250

static app_alarm_slot_t s_slot[APP_ALARM_COUNT];
static TaskHandle_t     s_ring_task;
static volatile bool    s_ring_stop;
static volatile bool    s_ring_active;

static uint32_t minute_key_from_tm(const struct tm *tm)
{
    /* Unique per local calendar minute (year avoids wrap on tm_yday). */
    const unsigned y = (unsigned)(tm->tm_year + 1900);
    const unsigned mon = (unsigned)(tm->tm_mon + 1);
    const unsigned d = (unsigned)tm->tm_mday;
    return (uint32_t)(((y * 13u + mon) * 32u + d) * 24u + (unsigned)tm->tm_hour) * 60u + (unsigned)tm->tm_min;
}

static uint32_t s_fired_minute_key[APP_ALARM_COUNT];

static esp_err_t load_from_nvs(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        memset(s_slot, 0, sizeof(s_slot));
        memset(s_fired_minute_key, 0xFF, sizeof(s_fired_minute_key));
        return ESP_OK;
    }
    if (err != ESP_OK) {
        memset(s_slot, 0, sizeof(s_slot));
        memset(s_fired_minute_key, 0xFF, sizeof(s_fired_minute_key));
        return err;
    }

    struct {
        uint8_t en;
        uint8_t h;
        uint8_t m;
        uint8_t mask;
    } raw[APP_ALARM_COUNT];

    size_t sz = sizeof(raw);
    err = nvs_get_blob(h, NVS_KEY, raw, &sz);
    nvs_close(h);

    if (err != ESP_OK || sz != sizeof(raw)) {
        memset(s_slot, 0, sizeof(s_slot));
        memset(s_fired_minute_key, 0xFF, sizeof(s_fired_minute_key));
        return (err == ESP_ERR_NVS_NOT_FOUND) ? ESP_OK : err;
    }

    for (int i = 0; i < APP_ALARM_COUNT; i++) {
        s_slot[i].enabled   = raw[i].en != 0;
        s_slot[i].hour      = raw[i].h > 23u ? 0u : raw[i].h;
        s_slot[i].minute    = raw[i].m > 59u ? 0u : raw[i].m;
        s_slot[i].wday_mask = raw[i].mask & 0x7Fu;
    }
    memset(s_fired_minute_key, 0xFF, sizeof(s_fired_minute_key));
    return ESP_OK;
}

static esp_err_t store_to_nvs(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }

    struct {
        uint8_t en;
        uint8_t h;
        uint8_t m;
        uint8_t mask;
    } raw[APP_ALARM_COUNT];

    for (int i = 0; i < APP_ALARM_COUNT; i++) {
        raw[i].en   = s_slot[i].enabled ? 1u : 0u;
        raw[i].h   = s_slot[i].hour;
        raw[i].m   = s_slot[i].minute;
        raw[i].mask = s_slot[i].wday_mask;
    }

    err = nvs_set_blob(h, NVS_KEY, raw, sizeof(raw));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

void app_alarm_get_slot(int index, app_alarm_slot_t *out)
{
    if (!out || index < 0 || index >= APP_ALARM_COUNT) {
        return;
    }
    *out = s_slot[index];
}

void app_alarm_set_slot(int index, const app_alarm_slot_t *slot)
{
    if (!slot || index < 0 || index >= APP_ALARM_COUNT) {
        return;
    }
    s_slot[index] = *slot;
    if (s_slot[index].hour > 23u) {
        s_slot[index].hour = 0;
    }
    if (s_slot[index].minute > 59u) {
        s_slot[index].minute = 0;
    }
    s_slot[index].wday_mask &= 0x7Fu;
}

void app_alarm_save(void)
{
    esp_err_t e = store_to_nvs();
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "nvs save: %s", esp_err_to_name(e));
    }
}

bool app_alarm_any_enabled(void)
{
    for (int i = 0; i < APP_ALARM_COUNT; i++) {
        if (s_slot[i].enabled) {
            return true;
        }
    }
    return false;
}

bool app_alarm_is_ringing(void)
{
    return s_ring_active;
}

void app_alarm_stop_ringing(void)
{
    s_ring_stop = true;
}

static bool alarm_press_filter(void *ud)
{
    (void)ud;
    if (s_ring_active) {
        s_ring_stop = true;
        return true;
    }
    return false;
}

static void alarm_ring_task(void *arg)
{
    (void)arg;
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        s_ring_active = true;
        s_ring_stop   = false;

        for (int g = 0; g < RING_GROUPS && !s_ring_stop; g++) {
            for (int b = 0; b < RING_BEEPS_PER_GRP && !s_ring_stop; b++) {
                button_buzzer_play(BEEP_FREQ_HZ, BEEP_MS);
                if (b + 1 < RING_BEEPS_PER_GRP && !s_ring_stop) {
                    vTaskDelay(pdMS_TO_TICKS(BEEP_INTRA_GAP_MS));
                }
            }
            if (g + 1 < RING_GROUPS && !s_ring_stop) {
                vTaskDelay(pdMS_TO_TICKS(BEEP_INTER_GRP_MS));
            }
        }

        s_ring_active = false;
        s_ring_stop   = false;
    }
}

static void fire_alarm_ring(void)
{
    if (!s_ring_task) {
        return;
    }
    if (s_ring_active) {
        return;
    }
    s_ring_stop = false;
    xTaskNotifyGive(s_ring_task);
}

static void alarm_service_task(void *arg)
{
    (void)arg;
    for (;;) {
        struct tm tmv;
        if (!app_time_local_tm(&tmv)) {
            vTaskDelay(pdMS_TO_TICKS(SVC_POLL_MS));
            continue;
        }

        const uint32_t mk = minute_key_from_tm(&tmv);
        const int wday = tmv.tm_wday;
        const uint8_t wbit = (wday >= 0 && wday <= 6) ? (uint8_t)(1u << wday) : 0u;

        bool should_ring = false;
        for (int i = 0; i < APP_ALARM_COUNT; i++) {
            if (!s_slot[i].enabled) {
                continue;
            }
            if (s_slot[i].hour != (uint8_t)tmv.tm_hour || s_slot[i].minute != (uint8_t)tmv.tm_min) {
                continue;
            }
            if (wbit == 0u || (s_slot[i].wday_mask & wbit) == 0u) {
                continue;
            }
            if (s_fired_minute_key[i] == mk) {
                continue;
            }
            s_fired_minute_key[i] = mk;
            should_ring           = true;
        }

        if (should_ring) {
            fire_alarm_ring();
        }

        vTaskDelay(pdMS_TO_TICKS(SVC_POLL_MS));
    }
}

void app_alarm_init(void)
{
    memset(s_fired_minute_key, 0xFF, sizeof(s_fired_minute_key));
    esp_err_t e = load_from_nvs();
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "load: %s", esp_err_to_name(e));
    }

    button_buzzer_set_press_filter(alarm_press_filter, NULL);

    if (!s_ring_task) {
        if (xTaskCreate(alarm_ring_task, "alarm_ring", 3072, NULL, 4, &s_ring_task) != pdPASS) {
            ESP_LOGE(TAG, "ring task create failed");
            s_ring_task = NULL;
        }
    }

    static bool svc_started;
    if (!svc_started) {
        svc_started = true;
        if (xTaskCreate(alarm_service_task, "alarm_svc", 4096, NULL, 3, NULL) != pdPASS) {
            ESP_LOGE(TAG, "service task create failed");
        }
    }

    ESP_LOGI(TAG, "init ok");
}
