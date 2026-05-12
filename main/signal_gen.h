/**
 * @file signal_gen.h
 * @brief Simple signal generator: I2S Philips to PCM5102 (stereo buffer, same L/R).
 */
#ifndef SIGNAL_GEN_H
#define SIGNAL_GEN_H

#include <stdint.h>
#include <stdbool.h>
#include "driver/gpio.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SIGNAL_GEN_WAVE_SQUARE = 0,
    SIGNAL_GEN_WAVE_SINE,
    SIGNAL_GEN_WAVE_TRIANGLE,
} signal_gen_wave_t;

typedef struct signal_gen signal_gen_t;

/**
 * I2S master -> PCM5102: BCK, LRCK(LCK), DIN (MCU dout), SCK (MCLK).
 * Typical wiring for this project (see @ref ui_menu_dso.c):
 *   GPIO39 BCK, GPIO40 WS/LRCK, GPIO41 DOUT->DIN, GPIO47 MCLK->SCK.
 */
typedef struct {
    gpio_num_t        pin_mclk;
    gpio_num_t        pin_bck;
    gpio_num_t        pin_ws;
    gpio_num_t        pin_dout;
    uint32_t          sample_rate_hz;
    uint32_t          freq_hz;
    uint8_t           amplitude_pct;
    signal_gen_wave_t wave;
} signal_gen_config_t;

signal_gen_t *signal_gen_create(const signal_gen_config_t *cfg);
void signal_gen_destroy(signal_gen_t *g);

bool signal_gen_start(signal_gen_t *g);
void signal_gen_stop(signal_gen_t *g);

void signal_gen_set_wave(signal_gen_t *g, signal_gen_wave_t wave);
void signal_gen_set_freq_hz(signal_gen_t *g, uint32_t freq_hz);
void signal_gen_set_amplitude_pct(signal_gen_t *g, uint8_t amplitude_pct);

signal_gen_wave_t signal_gen_get_wave(const signal_gen_t *g);
uint32_t signal_gen_get_freq_hz(const signal_gen_t *g);
uint8_t signal_gen_get_amplitude_pct(const signal_gen_t *g);

#ifdef __cplusplus
}
#endif

#endif /* SIGNAL_GEN_H */
