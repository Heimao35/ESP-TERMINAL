#ifndef BUTTON_BUZZER_H
#define BUTTON_BUZZER_H

#include <stdbool.h>
#include <stdint.h>

/**
 * Button (GPIO0, active low, internal pull-up) + passive buzzer on GPIO48 via transistor (LEDC PWM).
 * Starts a background task: each press triggers a short beep (edge on press, debounced).
 */
void button_buzzer_init(void);

/** Drive buzzer at freq_hz for duration_ms (blocking). Safe only after button_buzzer_init(). */
void button_buzzer_play(uint32_t freq_hz, uint32_t duration_ms);

/**
 * Optional filter on GPIO0 press before the default UI beep.
 * If @p fn returns true, the default beep is skipped.
 */
typedef bool (*button_buzzer_press_filter_fn)(void *user_data);
void button_buzzer_set_press_filter(button_buzzer_press_filter_fn fn, void *user_data);

#endif
