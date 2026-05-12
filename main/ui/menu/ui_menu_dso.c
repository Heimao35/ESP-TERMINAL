/**
 * @file ui_menu_dso.c
 */
#include "ui_menu_dso.h"

#include "signal_gen.h"

#include "esp_log.h"

#include "lvgl.h"

#include <stdlib.h>

/**
 * PCM5102 I2S wiring (ESP32-S3 -> module):
 *   GPIO39 -> BCK (bit clock)
 *   GPIO40 -> LRCK / LCK (word select)
 *   GPIO41 -> DIN (MCU I2S data out)
 *   GPIO47 -> SCK (MCLK / system clock)
 * (GPIO42 unused.) Also connect module VDD/GND and analog GND to ESP32 GND.
 */
#define DSO_I2S_PIN_MCLK    GPIO_NUM_47
#define DSO_I2S_PIN_BCK     GPIO_NUM_39
#define DSO_I2S_PIN_WS      GPIO_NUM_40
#define DSO_I2S_PIN_DOUT    GPIO_NUM_41
#define DSO_I2S_SAMPLE_HZ   48000u
#define DSO_FREQ_MIN_HZ     1
#define DSO_FREQ_MAX_HZ     1000

typedef struct {
    signal_gen_t *gen;
    lv_obj_t *btn_sine;
    lv_obj_t *btn_square;
    lv_obj_t *btn_triangle;
    lv_obj_t *freq_lbl;
    lv_obj_t *amp_lbl;
} dso_ctx_t;

static void wave_buttons_sync(dso_ctx_t *ctx, signal_gen_wave_t w)
{
    if (!ctx) return;
    lv_obj_clear_state(ctx->btn_sine, LV_STATE_CHECKED);
    lv_obj_clear_state(ctx->btn_square, LV_STATE_CHECKED);
    lv_obj_clear_state(ctx->btn_triangle, LV_STATE_CHECKED);
    if (w == SIGNAL_GEN_WAVE_SINE) {
        lv_obj_add_state(ctx->btn_sine, LV_STATE_CHECKED);
    } else if (w == SIGNAL_GEN_WAVE_TRIANGLE) {
        lv_obj_add_state(ctx->btn_triangle, LV_STATE_CHECKED);
    } else {
        lv_obj_add_state(ctx->btn_square, LV_STATE_CHECKED);
    }
}

static void dso_update_value_labels(dso_ctx_t *ctx)
{
    if (!ctx || !ctx->gen) return;
    if (ctx->freq_lbl) {
        lv_label_set_text_fmt(ctx->freq_lbl, "Freq: %u Hz", (unsigned)signal_gen_get_freq_hz(ctx->gen));
    }
    if (ctx->amp_lbl) {
        lv_label_set_text_fmt(ctx->amp_lbl, "Amp: %u %%", (unsigned)signal_gen_get_amplitude_pct(ctx->gen));
    }
}

static void wave_btn_evt(lv_event_t *e)
{
    dso_ctx_t *ctx = (dso_ctx_t *)lv_event_get_user_data(e);
    lv_obj_t *btn = lv_event_get_target(e);
    if (!ctx || !ctx->gen || !btn) return;
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;

    signal_gen_wave_t w = SIGNAL_GEN_WAVE_SQUARE;
    if (btn == ctx->btn_sine) w = SIGNAL_GEN_WAVE_SINE;
    else if (btn == ctx->btn_triangle) w = SIGNAL_GEN_WAVE_TRIANGLE;

    signal_gen_set_wave(ctx->gen, w);
    wave_buttons_sync(ctx, w);
}

static void freq_slider_evt(lv_event_t *e)
{
    dso_ctx_t *ctx = (dso_ctx_t *)lv_event_get_user_data(e);
    lv_obj_t *sl = lv_event_get_target(e);
    if (!ctx || !ctx->gen || !sl) return;
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;

    const int32_t v = lv_slider_get_value(sl);
    signal_gen_set_freq_hz(ctx->gen, (uint32_t)v);
    dso_update_value_labels(ctx);
}

static void amp_slider_evt(lv_event_t *e)
{
    dso_ctx_t *ctx = (dso_ctx_t *)lv_event_get_user_data(e);
    lv_obj_t *sl = lv_event_get_target(e);
    if (!ctx || !ctx->gen || !sl) return;
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;

    const int32_t v = lv_slider_get_value(sl);
    signal_gen_set_amplitude_pct(ctx->gen, (uint8_t)v);
    dso_update_value_labels(ctx);
}

static void panel_delete_evt(lv_event_t *e)
{
    dso_ctx_t *ctx = (dso_ctx_t *)lv_event_get_user_data(e);
    if (!ctx) return;
    if (ctx->gen) {
        signal_gen_destroy(ctx->gen);
        ctx->gen = NULL;
    }
    free(ctx);
}

static void dso_enable_event_bubble(lv_obj_t *obj)
{
    if (!obj) {
        return;
    }
    lv_obj_add_flag(obj, LV_OBJ_FLAG_EVENT_BUBBLE);
    const uint32_t n = lv_obj_get_child_cnt(obj);
    for (uint32_t i = 0; i < n; i++) {
        dso_enable_event_bubble(lv_obj_get_child(obj, i));
    }
}

/** Vertical padding inside `root` (must match sum used in layout math below). */
#define DSO_PAD_TOP      52
#define DSO_PAD_LR       16
#define DSO_PAD_BOTTOM   16
#define DSO_ROW_GAP      18

static void dso_style_hslider(lv_obj_t *sl)
{
    /* Wider touch target: thin bars miss easily on small AMOLED. */
    lv_obj_set_height(sl, 36);
    lv_obj_set_ext_click_area(sl, 14);
    lv_obj_set_style_pad_ver(sl, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_hor(sl, 2, LV_PART_MAIN);
}

static lv_obj_t *make_wave_btn(lv_obj_t *parent, const char *txt)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_height(btn, 54);
    lv_obj_set_flex_grow(btn, 1);
    lv_obj_set_style_radius(btn, 12, LV_PART_MAIN);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x1e293b), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(btn, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x0ea5e9), LV_PART_MAIN | LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(btn, LV_OPA_60, LV_PART_MAIN | LV_STATE_CHECKED);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, txt);
    lv_obj_center(lbl);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xE2E8F0), LV_PART_MAIN);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_16, LV_PART_MAIN);
    return btn;
}

void ui_menu_dso_populate(lv_obj_t *panel)
{
    dso_ctx_t *ctx = (dso_ctx_t *)calloc(1, sizeof(*ctx));
    if (!ctx) {
        return;
    }

    signal_gen_config_t cfg = {
        .pin_mclk = DSO_I2S_PIN_MCLK,
        .pin_bck = DSO_I2S_PIN_BCK,
        .pin_ws = DSO_I2S_PIN_WS,
        .pin_dout = DSO_I2S_PIN_DOUT,
        .sample_rate_hz = DSO_I2S_SAMPLE_HZ,
        .freq_hz = 100,
        .amplitude_pct = 60,
        .wave = SIGNAL_GEN_WAVE_SINE,
    };
    ctx->gen = signal_gen_create(&cfg);
    if (ctx->gen && !signal_gen_start(ctx->gen)) {
        ESP_LOGE("ui_menu_dso", "signal_gen_start failed");
        signal_gen_destroy(ctx->gen);
        ctx->gen = NULL;
    }

    lv_obj_add_event_cb(panel, panel_delete_evt, LV_EVENT_DELETE, ctx);

    const lv_coord_t w = lv_disp_get_hor_res(lv_obj_get_disp(panel));
    const lv_coord_t h = lv_disp_get_ver_res(lv_obj_get_disp(panel));

    lv_obj_t *title = lv_label_create(panel);
    lv_obj_add_flag(title, LV_OBJ_FLAG_FLOATING);
    lv_obj_add_flag(title, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_text(title, "DSO");
    lv_obj_set_style_text_color(title, lv_color_hex(0x94A3B8), LV_PART_MAIN);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_18, LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 12, 8);

    if (!ctx->gen) {
        lv_obj_t *warn = lv_label_create(panel);
        lv_obj_add_flag(warn, LV_OBJ_FLAG_FLOATING);
        lv_obj_add_flag(warn, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_clear_flag(warn, LV_OBJ_FLAG_CLICKABLE);
        lv_label_set_text(warn, "Audio out: I2S init failed\n(DMA/RAM). Check serial log.");
        lv_obj_set_style_text_color(warn, lv_color_hex(0xF87171), LV_PART_MAIN);
        lv_obj_set_style_text_font(warn, &lv_font_montserrat_14, LV_PART_MAIN);
        lv_obj_set_width(warn, (lv_coord_t)(w - 24));
        lv_label_set_long_mode(warn, LV_LABEL_LONG_WRAP);
        lv_obj_align(warn, LV_ALIGN_BOTTOM_MID, 0, -16);
    }

    lv_obj_t *root = lv_obj_create(panel);
    lv_obj_set_size(root, w, h);
    lv_obj_align(root, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(root, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_left(root, DSO_PAD_LR, LV_PART_MAIN);
    lv_obj_set_style_pad_right(root, DSO_PAD_LR, LV_PART_MAIN);
    lv_obj_set_style_pad_top(root, DSO_PAD_TOP, LV_PART_MAIN);
    lv_obj_set_style_pad_bottom(root, DSO_PAD_BOTTOM, LV_PART_MAIN);
    lv_obj_set_style_pad_row(root, DSO_ROW_GAP, LV_PART_MAIN);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);

    /* Split remaining height so top + gap + bottom fits (avoids clip / dead touch at seam). */
    const lv_coord_t inner_h = h - DSO_PAD_TOP - DSO_PAD_BOTTOM;
    const lv_coord_t half_h   = (inner_h - DSO_ROW_GAP) / 2;

    /* Top: wave buttons */
    lv_obj_t *top = lv_obj_create(root);
    lv_obj_set_width(top, LV_PCT(100));
    lv_obj_set_height(top, half_h);
    lv_obj_set_style_bg_opa(top, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(top, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(top, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_column(top, 12, LV_PART_MAIN);
    lv_obj_clear_flag(top, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(top, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_ROW);

    ctx->btn_sine = make_wave_btn(top, "Sine");
    ctx->btn_square = make_wave_btn(top, "Square");
    ctx->btn_triangle = make_wave_btn(top, "Triangle");
    lv_obj_add_event_cb(ctx->btn_sine, wave_btn_evt, LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(ctx->btn_square, wave_btn_evt, LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(ctx->btn_triangle, wave_btn_evt, LV_EVENT_CLICKED, ctx);
    wave_buttons_sync(ctx, cfg.wave);

    /* Bottom: sliders */
    lv_obj_t *bottom = lv_obj_create(root);
    lv_obj_set_width(bottom, LV_PCT(100));
    lv_obj_set_height(bottom, half_h);
    lv_obj_set_style_bg_opa(bottom, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(bottom, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(bottom, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_row(bottom, 16, LV_PART_MAIN);
    lv_obj_clear_flag(bottom, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(bottom, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(bottom, LV_FLEX_FLOW_COLUMN);

    lv_obj_t *freq_row = lv_obj_create(bottom);
    lv_obj_set_width(freq_row, LV_PCT(100));
    lv_obj_set_style_bg_opa(freq_row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(freq_row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(freq_row, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_column(freq_row, 12, LV_PART_MAIN);
    lv_obj_clear_flag(freq_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(freq_row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(freq_row, LV_FLEX_FLOW_ROW);

    ctx->freq_lbl = lv_label_create(freq_row);
    lv_obj_set_style_text_color(ctx->freq_lbl, lv_color_hex(0xCBD5E1), LV_PART_MAIN);
    lv_obj_set_style_text_font(ctx->freq_lbl, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_width(ctx->freq_lbl, 140);
    lv_label_set_long_mode(ctx->freq_lbl, LV_LABEL_LONG_CLIP);

    lv_obj_t *freq_sl = lv_slider_create(freq_row);
    lv_slider_set_range(freq_sl, DSO_FREQ_MIN_HZ, DSO_FREQ_MAX_HZ);
    lv_slider_set_value(freq_sl, (int32_t)cfg.freq_hz, LV_ANIM_OFF);
    lv_obj_set_flex_grow(freq_sl, 1);
    dso_style_hslider(freq_sl);
    lv_obj_set_style_radius(freq_sl, 12, LV_PART_MAIN);
    lv_obj_set_style_bg_color(freq_sl, lv_color_hex(0x1e293b), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(freq_sl, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(freq_sl, lv_color_hex(0x5EEAD4), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(freq_sl, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(freq_sl, lv_color_hex(0xF1F5F9), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(freq_sl, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_pad_all(freq_sl, 6, LV_PART_KNOB);
    lv_obj_add_event_cb(freq_sl, freq_slider_evt, LV_EVENT_VALUE_CHANGED, ctx);

    lv_obj_t *amp_row = lv_obj_create(bottom);
    lv_obj_set_width(amp_row, LV_PCT(100));
    lv_obj_set_style_bg_opa(amp_row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(amp_row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_ver(amp_row, 6, LV_PART_MAIN);
    lv_obj_set_style_pad_column(amp_row, 12, LV_PART_MAIN);
    lv_obj_clear_flag(amp_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(amp_row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(amp_row, LV_FLEX_FLOW_ROW);

    ctx->amp_lbl = lv_label_create(amp_row);
    lv_obj_set_style_text_color(ctx->amp_lbl, lv_color_hex(0xCBD5E1), LV_PART_MAIN);
    lv_obj_set_style_text_font(ctx->amp_lbl, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_width(ctx->amp_lbl, 140);
    lv_label_set_long_mode(ctx->amp_lbl, LV_LABEL_LONG_CLIP);

    lv_obj_t *amp_sl = lv_slider_create(amp_row);
    lv_slider_set_range(amp_sl, 0, 100);
    lv_slider_set_value(amp_sl, (int32_t)cfg.amplitude_pct, LV_ANIM_OFF);
    lv_obj_set_flex_grow(amp_sl, 1);
    dso_style_hslider(amp_sl);
    lv_obj_set_style_radius(amp_sl, 12, LV_PART_MAIN);
    lv_obj_set_style_bg_color(amp_sl, lv_color_hex(0x1e293b), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(amp_sl, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(amp_sl, lv_color_hex(0x5EEAD4), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(amp_sl, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(amp_sl, lv_color_hex(0xF1F5F9), LV_PART_KNOB);
    lv_obj_set_style_bg_opa(amp_sl, LV_OPA_COVER, LV_PART_KNOB);
    lv_obj_set_style_pad_all(amp_sl, 6, LV_PART_KNOB);
    lv_obj_add_event_cb(amp_sl, amp_slider_evt, LV_EVENT_VALUE_CHANGED, ctx);

    dso_update_value_labels(ctx);

    /* Let PRESSED/RELEASED bubble to the fullscreen panel (right-swipe back). */
    dso_enable_event_bubble(panel);
}

