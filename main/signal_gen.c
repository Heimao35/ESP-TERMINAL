/**
 * @file signal_gen.c
 *
 * PCM5102: Philips I2S, 16-bit stereo frames; drive same sample to L/R.
 */
#include "signal_gen.h"

#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "driver/i2s_common.h"
#include "driver/i2s_std.h"
#include "hal/i2s_types.h"

#include <math.h>
#include <stdlib.h>

static const char *TAG = "signal_gen";

#define SG_FRAMES_PER_WRITE 256

struct signal_gen {
    signal_gen_config_t cfg;
    i2s_chan_handle_t    tx;
    TaskHandle_t         task;
    SemaphoreHandle_t    mtx;
    volatile bool        run;
    volatile bool        started;

    float phase01;
};

static uint8_t clamp_u8(uint8_t v, uint8_t lo, uint8_t hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

static float wrap01(float p)
{
    while (p >= 1.f) {
        p -= 1.f;
    }
    while (p < 0.f) {
        p += 1.f;
    }
    return p;
}

static float wave_sample(signal_gen_wave_t w, float ph)
{
    ph = wrap01(ph);
    switch (w) {
    case SIGNAL_GEN_WAVE_SQUARE:
        return (ph < 0.5f) ? 1.f : -1.f;
    case SIGNAL_GEN_WAVE_TRIANGLE: {
        float t = ph * 4.f;
        if (t < 1.f) {
            return t;
        }
        if (t < 3.f) {
            return 2.f - t;
        }
        return t - 4.f;
    }
    case SIGNAL_GEN_WAVE_SINE:
    default:
        return sinf(ph * 2.f * (float)M_PI);
    }
}

static void read_cfg_locked(signal_gen_t *g, float *out_freq, float *out_amp, signal_gen_wave_t *out_wave)
{
    xSemaphoreTake(g->mtx, portMAX_DELAY);
    const float sr = (float)g->cfg.sample_rate_hz;
    float f = (float)g->cfg.freq_hz;
    if (f < 1.f) {
        f = 1.f;
    }
    if (f > sr * 0.45f) {
        f = sr * 0.45f;
    }
    *out_freq = f;
    *out_amp = (float)clamp_u8(g->cfg.amplitude_pct, 0, 100) / 100.f * 0.95f;
    *out_wave = g->cfg.wave;
    xSemaphoreGive(g->mtx);
}

static void gen_task(void *arg)
{
    signal_gen_t *g = (signal_gen_t *)arg;
    int16_t *buf = (int16_t *)malloc(SG_FRAMES_PER_WRITE * 2 * (int)sizeof(int16_t));
    if (!buf) {
        ESP_LOGE(TAG, "no mem for i2s buf");
        g->task = NULL;
        vTaskDelete(NULL);
        return;
    }

    const float sr = (float)g->cfg.sample_rate_hz;

    while (g->run) {
        float freq_hz = 1.f;
        float amp = 0.f;
        signal_gen_wave_t wave = SIGNAL_GEN_WAVE_SINE;

        for (int i = 0; i < SG_FRAMES_PER_WRITE; i++) {
            if ((i & 0x1F) == 0) {
                read_cfg_locked(g, &freq_hz, &amp, &wave);
            }
            const float dph = freq_hz / sr;
            const float s = wave_sample(wave, g->phase01) * amp;
            g->phase01 = wrap01(g->phase01 + dph);
            int32_t v = (int32_t)lrintf(s * 32767.f);
            if (v > 32767) {
                v = 32767;
            }
            if (v < -32768) {
                v = -32768;
            }
            const int16_t sm = (int16_t)v;
            buf[i * 2 + 0] = sm;
            buf[i * 2 + 1] = sm;
        }

        size_t wrote = 0;
        const esp_err_t e =
            i2s_channel_write(g->tx, buf, (size_t)SG_FRAMES_PER_WRITE * 2u * sizeof(int16_t), &wrote, pdMS_TO_TICKS(80));
        if (e != ESP_OK || wrote == 0) {
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }

    free(buf);
    g->task = NULL;
    vTaskDelete(NULL);
}

signal_gen_t *signal_gen_create(const signal_gen_config_t *cfg)
{
    if (!cfg) {
        return NULL;
    }

    signal_gen_t *g = (signal_gen_t *)calloc(1, sizeof(*g));
    if (!g) {
        return NULL;
    }
    g->cfg = *cfg;
    g->cfg.amplitude_pct = clamp_u8(g->cfg.amplitude_pct, 0, 100);
    if (g->cfg.freq_hz < 1u) {
        g->cfg.freq_hz = 1u;
    }
    if (g->cfg.sample_rate_hz == 0u) {
        g->cfg.sample_rate_hz = 48000u;
    }

    g->mtx = xSemaphoreCreateMutex();
    if (!g->mtx) {
        free(g);
        return NULL;
    }

    /*
     * Keep DMA footprint small: large dma_desc_num * dma_frame_num easily fails
     * i2s_alloc_dma_desc() on busy internal heap (LVGL + LCD), which leaves gen==NULL
     * and makes the DSO page look "dead" (all handlers bail out).
     */
    static const i2s_port_t k_ports[] = { I2S_NUM_0, I2S_NUM_1 };

    esp_err_t err = ESP_FAIL;
    for (size_t pi = 0; pi < sizeof(k_ports) / sizeof(k_ports[0]); pi++) {
        i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(k_ports[pi], I2S_ROLE_MASTER);
        chan_cfg.dma_desc_num = 3;
        chan_cfg.dma_frame_num = 48;

        err = i2s_new_channel(&chan_cfg, &g->tx, NULL);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "i2s_new_channel port=%d: %s", (int)k_ports[pi], esp_err_to_name(err));
            g->tx = NULL;
            continue;
        }

        i2s_std_config_t std_cfg = {
            .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(g->cfg.sample_rate_hz),
            .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
            .gpio_cfg =
                {
                    .mclk = g->cfg.pin_mclk,
                    .bclk = g->cfg.pin_bck,
                    .ws = g->cfg.pin_ws,
                    .dout = g->cfg.pin_dout,
                    .din = I2S_GPIO_UNUSED,
                    .invert_flags =
                        {
                            .mclk_inv = false,
                            .bclk_inv = false,
                            .ws_inv = false,
                        },
                },
        };

        err = i2s_channel_init_std_mode(g->tx, &std_cfg);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "I2S OK port=%d DMA desc=%u frames=%u", (int)k_ports[pi],
                     (unsigned)chan_cfg.dma_desc_num, (unsigned)chan_cfg.dma_frame_num);
            break;
        }

        ESP_LOGW(TAG, "i2s_channel_init_std_mode port=%d: %s", (int)k_ports[pi], esp_err_to_name(err));
        (void)i2s_del_channel(g->tx);
        g->tx = NULL;
    }

    if (err != ESP_OK || !g->tx) {
        ESP_LOGE(TAG, "I2S init failed (all ports), internal free heap=%u",
                 (unsigned)esp_get_free_internal_heap_size());
        vSemaphoreDelete(g->mtx);
        free(g);
        return NULL;
    }

    ESP_LOGI(TAG, "I2S PCM5102 pins: mclk=%d bck=%d ws=%d dout=%d sr=%u",
             (int)g->cfg.pin_mclk, (int)g->cfg.pin_bck, (int)g->cfg.pin_ws, (int)g->cfg.pin_dout,
             (unsigned)g->cfg.sample_rate_hz);

    return g;
}

void signal_gen_destroy(signal_gen_t *g)
{
    if (!g) {
        return;
    }
    signal_gen_stop(g);
    if (g->tx) {
        (void)i2s_del_channel(g->tx);
        g->tx = NULL;
    }
    if (g->mtx) {
        vSemaphoreDelete(g->mtx);
        g->mtx = NULL;
    }
    free(g);
}

bool signal_gen_start(signal_gen_t *g)
{
    if (!g || g->started) {
        return false;
    }

    esp_err_t err = i2s_channel_enable(g->tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_enable: %s", esp_err_to_name(err));
        return false;
    }

    g->run = true;
    g->phase01 = 0.f;

    const BaseType_t ok =
        xTaskCreatePinnedToCore(gen_task, "sig_gen", 4096, g, (UBaseType_t)(tskIDLE_PRIORITY + 6), &g->task, tskNO_AFFINITY);
    if (ok != pdPASS) {
        g->run = false;
        (void)i2s_channel_disable(g->tx);
        ESP_LOGE(TAG, "xTaskCreatePinnedToCore failed");
        return false;
    }
    g->started = true;
    return true;
}

void signal_gen_stop(signal_gen_t *g)
{
    if (!g || !g->started) {
        return;
    }
    g->run = false;
    g->started = false;
    (void)i2s_channel_disable(g->tx);

    for (int i = 0; i < 40 && g->task; i++) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
}

void signal_gen_set_wave(signal_gen_t *g, signal_gen_wave_t wave)
{
    if (!g || !g->mtx) {
        return;
    }
    xSemaphoreTake(g->mtx, portMAX_DELAY);
    g->cfg.wave = wave;
    xSemaphoreGive(g->mtx);
}

void signal_gen_set_freq_hz(signal_gen_t *g, uint32_t freq_hz)
{
    if (!g || !g->mtx) {
        return;
    }
    if (freq_hz < 1u) {
        freq_hz = 1u;
    }
    xSemaphoreTake(g->mtx, portMAX_DELAY);
    g->cfg.freq_hz = freq_hz;
    xSemaphoreGive(g->mtx);
}

void signal_gen_set_amplitude_pct(signal_gen_t *g, uint8_t amplitude_pct)
{
    if (!g || !g->mtx) {
        return;
    }
    xSemaphoreTake(g->mtx, portMAX_DELAY);
    g->cfg.amplitude_pct = clamp_u8(amplitude_pct, 0, 100);
    xSemaphoreGive(g->mtx);
}

signal_gen_wave_t signal_gen_get_wave(const signal_gen_t *g)
{
    if (!g || !g->mtx) {
        return SIGNAL_GEN_WAVE_SQUARE;
    }
    signal_gen_t *gg = (signal_gen_t *)g;
    xSemaphoreTake(gg->mtx, portMAX_DELAY);
    const signal_gen_wave_t w = gg->cfg.wave;
    xSemaphoreGive(gg->mtx);
    return w;
}

uint32_t signal_gen_get_freq_hz(const signal_gen_t *g)
{
    if (!g || !g->mtx) {
        return 0;
    }
    signal_gen_t *gg = (signal_gen_t *)g;
    xSemaphoreTake(gg->mtx, portMAX_DELAY);
    const uint32_t f = gg->cfg.freq_hz;
    xSemaphoreGive(gg->mtx);
    return f;
}

uint8_t signal_gen_get_amplitude_pct(const signal_gen_t *g)
{
    if (!g || !g->mtx) {
        return 0;
    }
    signal_gen_t *gg = (signal_gen_t *)g;
    xSemaphoreTake(gg->mtx, portMAX_DELAY);
    const uint8_t a = gg->cfg.amplitude_pct;
    xSemaphoreGive(gg->mtx);
    return a;
}
