#include "button_buzzer.h"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "button_buzzer";

/* Hardware mapping (board: buzzer transistor on GPIO48, tactile switch to GND on GPIO0). */
#define BUTTON_GPIO    GPIO_NUM_0
#define BUZZER_GPIO    GPIO_NUM_48

#define BUZZER_TIMER      LEDC_TIMER_1
#define BUZZER_MODE       LEDC_LOW_SPEED_MODE
#define BUZZER_CHANNEL    LEDC_CHANNEL_1
#define BUZZER_RESOLUTION LEDC_TIMER_10_BIT
/* Max duty matches timer resolution (ledc_get_max_duty removed/unavailable in some IDF versions). */
#define BUZZER_MAX_DUTY   ((1U << (unsigned)BUZZER_RESOLUTION) - 1U)

#define DEFAULT_BEEP_FREQ_HZ     3500
#define DEFAULT_BEEP_DURATION_MS 90

#define BUTTON_SCAN_MS           10
#define BUTTON_STABLE_HIGH_TICKS 4

static bool s_inited;
static TaskHandle_t s_task;

static button_buzzer_press_filter_fn s_press_filter;
static void *s_press_filter_ud;

static void buzzer_hw_init(void)
{
    ledc_timer_config_t tcfg = {
        .speed_mode = BUZZER_MODE,
        .duty_resolution = BUZZER_RESOLUTION,
        .timer_num = BUZZER_TIMER,
        .freq_hz = DEFAULT_BEEP_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&tcfg));

    ledc_channel_config_t ccfg = {
        .gpio_num = BUZZER_GPIO,
        .speed_mode = BUZZER_MODE,
        .channel = BUZZER_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = BUZZER_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ccfg));
}

void button_buzzer_play(uint32_t freq_hz, uint32_t duration_ms)
{
    if (!s_inited) {
        ESP_LOGW(TAG, "button_buzzer_play before init");
        return;
    }
    if (freq_hz < 100u || freq_hz > 100000u) {
        freq_hz = DEFAULT_BEEP_FREQ_HZ;
    }
    if (duration_ms == 0u) {
        return;
    }

    esp_err_t err = ledc_set_freq(BUZZER_MODE, BUZZER_TIMER, freq_hz);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ledc_set_freq: %s", esp_err_to_name(err));
        return;
    }

    uint32_t duty = BUZZER_MAX_DUTY / 2U;
    if (duty == 0U && BUZZER_MAX_DUTY > 0U) {
        duty = 1U;
    }

    ledc_set_duty(BUZZER_MODE, BUZZER_CHANNEL, duty);
    ledc_update_duty(BUZZER_MODE, BUZZER_CHANNEL);

    vTaskDelay(pdMS_TO_TICKS(duration_ms));

    ledc_set_duty(BUZZER_MODE, BUZZER_CHANNEL, 0);
    ledc_update_duty(BUZZER_MODE, BUZZER_CHANNEL);
}

static void button_buzzer_task(void *arg)
{
    (void)arg;
    int last_sample = 1;
    int high_streak = 0;
    bool armed = false;

    for (;;) {
        int level = gpio_get_level(BUTTON_GPIO);

        if (level == 1) {
            if (high_streak < 1000) {
                high_streak++;
            }
            if (high_streak >= BUTTON_STABLE_HIGH_TICKS) {
                armed = true;
            }
        } else {
            high_streak = 0;
        }

        if (armed && last_sample == 1 && level == 0) {
            bool skip = false;
            if (s_press_filter) {
                skip = s_press_filter(s_press_filter_ud);
            }
            if (!skip) {
                button_buzzer_play(DEFAULT_BEEP_FREQ_HZ, DEFAULT_BEEP_DURATION_MS);
            }
            armed = false;
        }

        last_sample = level;
        vTaskDelay(pdMS_TO_TICKS(BUTTON_SCAN_MS));
    }
}

void button_buzzer_set_press_filter(button_buzzer_press_filter_fn fn, void *user_data)
{
    s_press_filter   = fn;
    s_press_filter_ud = user_data;
}

void button_buzzer_init(void)
{
    if (s_inited) {
        return;
    }

    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BUTTON_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));

    buzzer_hw_init();

    s_inited = true;

    if (xTaskCreate(button_buzzer_task, "btn_buzz", 3072, NULL, 5, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "xTaskCreate(btn_buzz) failed");
        return;
    }

    ESP_LOGI(TAG, "button GPIO%d, buzzer GPIO%d (LEDC)", (int)BUTTON_GPIO, (int)BUZZER_GPIO);
}
