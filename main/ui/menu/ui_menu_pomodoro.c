/**
 * @file ui_menu_pomodoro.c
 */
#include "ui_menu_pomodoro.h"

#include "app_pomodoro.h"
#include "button_buzzer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_timer.h"

#include "lvgl.h"
#include "src/misc/lv_async.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/** Degrees: snap to detent when this close (arc is 0..359). */
#define POMO_SNAP_DEG 11
/** Outer knob as % of screen min side (smaller than before). */
#define POMO_KNOB_PCT 70
#define POMO_TICK_INSET 26
#define POMO_LBL_GAP   18
#define POMO_CENTER_CANCEL_RADIUS 58
#define POMO_ARC_STROKE_PX         12
#define POMO_CANCEL_SHRINK_MS      420

/** Rolling MM:SS digits — same strip / timing as @ref ui_main_clock.c */
#define POMO_TIME_FONT               (&lv_font_montserrat_48)
#define POMO_TIME_DIGIT_COL_W        40
#define POMO_TIME_SLOT_PAD           4
#define POMO_TIME_ANIM_BASE_MS       380
#define POMO_TIME_ANIM_PER_SLOT_MS   95
#define POMO_TIME_ANIM_MAX_MS        2200
/** Last strip row index: 12 rows (0..11): '-', 0,9,8..1, then duplicate '0' for 1->0 single step). */
#define POMO_TIME_STRIP_LAST_ROW     11

typedef struct {
    lv_obj_t *viewport;
    lv_obj_t *strip;
    int8_t    shown_digit;
    int8_t    target_digit;
} pomo_roll_digit_t;

typedef struct {
    lv_obj_t *arc;
    int32_t   v_start;
} pomo_arc_shrink_var_t;

typedef struct {
    lv_obj_t *panel;
    lv_obj_t *arc;
    lv_obj_t *time_row;
    pomo_roll_digit_t roll_m10;
    pomo_roll_digit_t roll_m01;
    pomo_roll_digit_t roll_s10;
    pomo_roll_digit_t roll_s01;
    lv_obj_t *hint_lbl;

    bool arc_dragging;
    bool arc_shrink_anim;
    pomo_arc_shrink_var_t arc_shrink;
    int32_t drag_preview_idx;
    int32_t active_slot_idx;
    bool dead;
    /** Latest state for LVGL thread (written before lv_async_call). */
    uint32_t ui_rem_s;
    bool ui_running;
} pomodoro_ui_ctx_t;

static int32_t index_for_seconds(uint32_t sec);
static const int32_t slot_deg[6];

static void pomo_apply_time_roll(pomodoro_ui_ctx_t *c);

static void pomodoro_ui_on_service_tick(uint32_t remaining_s, bool running, void *user_data);

static void pomodoro_async_free_ctx(void *ud)
{
    pomodoro_ui_ctx_t *c = (pomodoro_ui_ctx_t *)ud;
    lv_mem_free(c);
}

static void pomodoro_async_apply(void *ud)
{
    pomodoro_ui_ctx_t *c = (pomodoro_ui_ctx_t *)ud;
    if (!c) {
        return;
    }
    if (c->dead) {
        return;
    }

    pomo_apply_time_roll(c);

    if (c->ui_running) {
        if (c->hint_lbl && lv_obj_is_valid(c->hint_lbl)) {
            lv_label_set_text(c->hint_lbl, "Focusing");
        }
        if (c->arc && lv_obj_is_valid(c->arc) && !c->arc_dragging && !c->arc_shrink_anim) {
            const uint32_t total_s = app_pomodoro_total_s();
            if (c->active_slot_idx < 0) {
                c->active_slot_idx = index_for_seconds(total_s);
            }
            if (total_s > 0u && c->active_slot_idx >= 0) {
                uint32_t progress_deg = (slot_deg[c->active_slot_idx] * c->ui_rem_s + (total_s - 1u)) / total_s;
                if (progress_deg > (uint32_t)slot_deg[c->active_slot_idx]) {
                    progress_deg = (uint32_t)slot_deg[c->active_slot_idx];
                }
                lv_arc_set_value(c->arc, (int32_t)progress_deg);
            }
        }
    } else {
        if (c->hint_lbl && lv_obj_is_valid(c->hint_lbl)) {
            lv_label_set_text(c->hint_lbl, "Drag ring, release to start");
        }
        if (c->arc && lv_obj_is_valid(c->arc) && !c->arc_dragging && !c->arc_shrink_anim) {
            lv_arc_set_value(c->arc, 0);
        }
        c->active_slot_idx = -1;
    }
}

static void schedule_ui_refresh(pomodoro_ui_ctx_t *c, uint32_t remaining_s, bool running)
{
    if (!c || c->dead) {
        return;
    }
    c->ui_rem_s = remaining_s;
    c->ui_running = running;
    /* lv_async_call allocates internally; pass ctx pointer; callback runs on LVGL thread. */
    (void)lv_async_call(pomodoro_async_apply, c);
}

static void pomodoro_ui_on_service_tick(uint32_t remaining_s, bool running, void *user_data)
{
    pomodoro_ui_ctx_t *c = (pomodoro_ui_ctx_t *)user_data;
    schedule_ui_refresh(c, remaining_s, running);
}

static uint32_t slot_seconds[6] = {30, 60, 5 * 60, 30 * 60, 45 * 60, 60 * 60};
static const char *slot_labels[6] = {"30s", "1m", "5m", "30m", "45m", "1h"};

static const int32_t slot_deg[6] = {30, 90, 150, 210, 270, 330};

static int32_t circ_dist_deg(int32_t a, int32_t b)
{
    int32_t d = LV_ABS(a - b);
    return LV_MIN(d, 360 - d);
}

static int32_t nearest_slot_deg(int32_t v)
{
    int32_t best = slot_deg[0];
    int32_t best_d = circ_dist_deg(v, slot_deg[0]);
    for (int i = 1; i < 6; i++) {
        const int32_t d = circ_dist_deg(v, slot_deg[i]);
        if (d < best_d) {
            best_d = d;
            best = slot_deg[i];
        }
    }
    return best;
}

static esp_timer_handle_t s_pomo_det_buzz_tmr;
static int s_pomo_det_buzz_step;

static void pomo_det_buzz_timer_cb(void *arg)
{
    (void)arg;
    if (s_pomo_det_buzz_step == 0) {
        button_buzzer_play(3500U, 48U);
        s_pomo_det_buzz_step = 1;
        (void)esp_timer_start_once(s_pomo_det_buzz_tmr, 38000);
    } else {
        button_buzzer_play(3500U, 48U);
        s_pomo_det_buzz_step = 0;
    }
}

static void pomo_det_buzz_timer_init(void)
{
    static bool inited;
    if (inited) {
        return;
    }
    inited = true;
    const esp_timer_create_args_t cfg = {
        .callback = &pomo_det_buzz_timer_cb,
        .name = "pomo_det",
    };
    (void)esp_timer_create(&cfg, &s_pomo_det_buzz_tmr);
}

/** Two short beeps without blocking the LVGL thread (avoids drag stutter). */
static void play_detent_buzzer(void)
{
    pomo_det_buzz_timer_init();
    if (s_pomo_det_buzz_tmr) {
        (void)esp_timer_stop(s_pomo_det_buzz_tmr);
    }
    s_pomo_det_buzz_step = 0;
    (void)esp_timer_start_once(s_pomo_det_buzz_tmr, 1ULL);
}

static int32_t index_for_deg(int32_t deg)
{
    for (int i = 0; i < 6; i++) {
        if (slot_deg[i] == deg) {
            return i;
        }
    }
    return -1;
}

static int32_t index_for_seconds(uint32_t sec)
{
    for (int i = 0; i < 6; i++) {
        if (slot_seconds[i] == sec) {
            return i;
        }
    }
    return -1;
}

/* ---------- rolling MM:SS (ui_main_clock.c style) ---------- */

/** Stable slot for digit 0 is 1; slot 11 is duplicate '0' for ring wrap 1->0 in one step. */
static uint8_t pomo_digit_to_slot(int8_t d)
{
    if (d < 0) {
        return 0;
    }
    if (d > 9) {
        d = 9;
    }
    if (d == 0) {
        return 1u;
    }
    return (uint8_t)(11u - (uint8_t)d);
}

/** Ring index 0..9 for digit strip slots 1..10 (slot 11 shares index 0 with digit 0). */
static int8_t pomo_ring_idx_from_slot(uint8_t s)
{
    if (s == 0u || s > 11u) {
        return -1;
    }
    if (s == 11u) {
        return 0;
    }
    return (int8_t)(s - 1u);
}

static uint8_t pomo_ring_step_fwd_slot(uint8_t s)
{
    if (s == 0u) {
        return s;
    }
    if (s == 10u) {
        return 11u;
    }
    if (s == 11u) {
        return 2u;
    }
    return (uint8_t)(s + 1u);
}

static uint8_t pomo_ring_step_back_slot(uint8_t s)
{
    if (s == 0u) {
        return 0u;
    }
    if (s == 1u) {
        return 10u;
    }
    if (s == 2u) {
        return 1u;
    }
    return (uint8_t)(s - 1u);
}

static lv_coord_t pomo_slot_height(void)
{
    return lv_font_get_line_height(POMO_TIME_FONT) + POMO_TIME_SLOT_PAD * 2;
}

static lv_coord_t pomo_strip_y_for_slot(uint8_t s)
{
    const lv_coord_t sh = pomo_slot_height();
    return (lv_coord_t)(-((int32_t)POMO_TIME_STRIP_LAST_ROW - (int32_t)s) * (int32_t)sh);
}

static void pomo_roll_digit_sync_shown_from_geometry(pomo_roll_digit_t *r)
{
    if (!r->strip) {
        return;
    }
    const lv_coord_t sh = pomo_slot_height();
    const lv_coord_t y  = lv_obj_get_y(r->strip);
    int32_t          s;
    if (y <= 0) {
        s = POMO_TIME_STRIP_LAST_ROW - (int32_t)(((int32_t)(-y) + (int32_t)sh / 2) / (int32_t)sh);
    } else {
        s = POMO_TIME_STRIP_LAST_ROW - (int32_t)(((int32_t)y + (int32_t)sh / 2) / (int32_t)sh);
    }
    if (s < 0) {
        s = 0;
    }
    if (s > POMO_TIME_STRIP_LAST_ROW) {
        s = POMO_TIME_STRIP_LAST_ROW;
    }
    if (s == 0) {
        r->shown_digit = -1;
    } else if (s == 1u || s == 11u) {
        r->shown_digit = 0;
    } else {
        r->shown_digit = (int8_t)(11 - s);
    }
}

/**
 * After lv_anim_del the strip may stop between two rows. Infer digit from nearest slot Y,
 * then snap to the canonical slot row for that digit so shown_digit / geometry stay aligned.
 */
static void pomo_roll_digit_resync_after_anim_cut(pomo_roll_digit_t *r)
{
    if (!r->strip || !lv_obj_is_valid(r->strip)) {
        return;
    }
    const lv_coord_t y = lv_obj_get_y(r->strip);
    lv_coord_t best_d = LV_COORD_MAX;
    uint8_t    nearest_s = 0;
    for (uint8_t s = 0; s <= POMO_TIME_STRIP_LAST_ROW; s++) {
        const lv_coord_t sy = pomo_strip_y_for_slot(s);
        lv_coord_t d      = y - sy;
        if (d < 0) {
            d = (lv_coord_t)(-d);
        }
        if (d < best_d) {
            best_d   = d;
            nearest_s = s;
        }
    }
    int8_t digit;
    if (nearest_s == 0u) {
        digit = -1;
    } else if (nearest_s == 1u || nearest_s == 11u) {
        digit = 0;
    } else {
        digit = (int8_t)(11 - (int32_t)nearest_s);
    }
    r->shown_digit = digit;
    const uint8_t canon = pomo_digit_to_slot(digit);
    lv_obj_set_y(r->strip, pomo_strip_y_for_slot(canon));
    pomo_roll_digit_sync_shown_from_geometry(r);
}

static void pomo_anim_strip_y(void *var, int32_t v)
{
    lv_obj_set_y((lv_obj_t *)var, (lv_coord_t)v);
}

static void pomo_roll_anim_ready_cb(lv_anim_t *anim)
{
    pomo_roll_digit_t *rd = (pomo_roll_digit_t *)lv_anim_get_user_data(anim);
    if (rd && rd->strip && lv_obj_is_valid(rd->strip)) {
        rd->shown_digit = rd->target_digit;
        /* Landed on duplicate '0' row: snap to primary slot so next anim uses slot 1. */
        if (lv_obj_get_y(rd->strip) == pomo_strip_y_for_slot(11)) {
            lv_obj_set_y(rd->strip, pomo_strip_y_for_slot(1));
        }
    }
}

static uint32_t pomo_anim_duration_ms(uint8_t from_slot, uint8_t to_slot, int ring_steps)
{
    int dist = (int)to_slot - (int)from_slot;
    if (dist < 0) {
        dist = -dist;
    }
    if (from_slot != 0u && to_slot != 0u && ring_steps >= 0) {
        dist = ring_steps;
    }
    uint32_t ms = POMO_TIME_ANIM_BASE_MS + (uint32_t)dist * POMO_TIME_ANIM_PER_SLOT_MS;
    if (ms > POMO_TIME_ANIM_MAX_MS) {
        ms = POMO_TIME_ANIM_MAX_MS;
    }
    return ms;
}

static lv_coord_t pomo_time_digit_col_width(void)
{
    const uint16_t gw = lv_font_get_glyph_width(POMO_TIME_FONT, '0', '0');
    lv_coord_t     w  = (lv_coord_t)gw + 12;
    if (w < POMO_TIME_DIGIT_COL_W) {
        w = POMO_TIME_DIGIT_COL_W;
    }
    return w;
}

static void pomo_roll_digit_build(pomo_roll_digit_t *r, lv_obj_t *parent, lv_coord_t col_w)
{
    memset(r, 0, sizeof(*r));
    r->shown_digit  = -1;
    r->target_digit = -1;

    const lv_coord_t sh = pomo_slot_height();

    r->viewport = lv_obj_create(parent);
    lv_obj_clear_flag(r->viewport, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(r->viewport, col_w, sh);
    lv_obj_set_style_bg_opa(r->viewport, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(r->viewport, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(r->viewport, 0, LV_PART_MAIN);

    r->strip = lv_obj_create(r->viewport);
    lv_obj_clear_flag(r->strip, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(r->strip, col_w, sh * (POMO_TIME_STRIP_LAST_ROW + 1));
    lv_obj_set_style_bg_opa(r->strip, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(r->strip, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(r->strip, 0, LV_PART_MAIN);
    lv_obj_set_pos(r->strip, 0, pomo_strip_y_for_slot(0));

    static const char *const sym[] = {
        "-", "0", "9", "8", "7", "6", "5", "4", "3", "2", "1", "0",
    };
    for (int i = 0; i < (int)(sizeof(sym) / sizeof(sym[0])); i++) {
        lv_obj_t *lb = lv_label_create(r->strip);
        lv_obj_clear_flag(lb, LV_OBJ_FLAG_CLICKABLE);
        lv_label_set_text(lb, sym[i]);
        lv_label_set_long_mode(lb, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_font(lb, POMO_TIME_FONT, LV_PART_MAIN);
        lv_obj_set_style_text_color(lb, lv_color_hex(0xE2E8F0), LV_PART_MAIN);
        lv_obj_set_style_text_opa(lb, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_text_align(lb, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_obj_set_style_text_letter_space(lb, 1, LV_PART_MAIN);
        lv_obj_set_size(lb, col_w, sh);
        lv_obj_set_pos(lb, 0, (POMO_TIME_STRIP_LAST_ROW - i) * sh);
    }
}

static void pomo_roll_digit_animate_to(pomo_roll_digit_t *r, int8_t new_digit)
{
    if (!r->strip || !lv_obj_is_valid(r->strip)) {
        return;
    }
    r->target_digit = new_digit;
    lv_anim_del(r->strip, pomo_anim_strip_y);
    pomo_roll_digit_resync_after_anim_cut(r);

    const uint8_t from_slot = pomo_digit_to_slot(r->shown_digit);
    const uint8_t to_slot   = pomo_digit_to_slot(new_digit);
    if (from_slot == to_slot) {
        return;
    }

    const lv_coord_t y_from = pomo_strip_y_for_slot(from_slot);
    lv_coord_t y_to   = pomo_strip_y_for_slot(to_slot);
    int ring_steps    = -1;

    if (from_slot != 0u && to_slot != 0u) {
        const int8_t rf = pomo_ring_idx_from_slot(from_slot);
        const int8_t rt = pomo_ring_idx_from_slot(to_slot);
        if (rf >= 0 && rt >= 0) {
            const int step_fwd  = (int)((rt - rf + 10) % 10);
            const int step_back = (int)((rf - rt + 10) % 10);
            ring_steps = LV_MIN(step_fwd, step_back);
            uint8_t s = from_slot;
            if (step_fwd <= step_back) {
                for (int k = 0; k < ring_steps; k++) {
                    s = pomo_ring_step_fwd_slot(s);
                }
            } else {
                for (int k = 0; k < ring_steps; k++) {
                    s = pomo_ring_step_back_slot(s);
                }
            }
            y_to = pomo_strip_y_for_slot(s);
        }
    }

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, r->strip);
    lv_anim_set_exec_cb(&a, pomo_anim_strip_y);
    lv_anim_set_values(&a, y_from, y_to);
    lv_anim_set_time(&a, pomo_anim_duration_ms(from_slot, to_slot, ring_steps));
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_ready_cb(&a, pomo_roll_anim_ready_cb);
    lv_anim_set_user_data(&a, r);
    lv_anim_start(&a);
}

static void pomo_apply_time_roll(pomodoro_ui_ctx_t *c)
{
    if (!c->time_row || !lv_obj_is_valid(c->time_row)) {
        return;
    }
    if (!c->roll_m10.strip || !lv_obj_is_valid(c->roll_m10.strip)) {
        return;
    }

    if (!c->ui_running) {
        pomo_roll_digit_animate_to(&c->roll_m10, -1);
        pomo_roll_digit_animate_to(&c->roll_m01, -1);
        pomo_roll_digit_animate_to(&c->roll_s10, -1);
        pomo_roll_digit_animate_to(&c->roll_s01, -1);
        return;
    }

    const unsigned mm = c->ui_rem_s / 60U;
    const unsigned ss = c->ui_rem_s % 60U;
    pomo_roll_digit_animate_to(&c->roll_m10, (int8_t)((mm / 10U) % 10U));
    pomo_roll_digit_animate_to(&c->roll_m01, (int8_t)(mm % 10U));
    pomo_roll_digit_animate_to(&c->roll_s10, (int8_t)((ss / 10U) % 10U));
    pomo_roll_digit_animate_to(&c->roll_s01, (int8_t)(ss % 10U));
}

static void pomo_arc_shrink_exec(void *var, int32_t p)
{
    pomo_arc_shrink_var_t *s = (pomo_arc_shrink_var_t *)var;
    if (!s || !s->arc || !lv_obj_is_valid(s->arc)) {
        return;
    }
    int32_t val = s->v_start - (int32_t)((int64_t)s->v_start * (int64_t)p / 1024LL);
    if (val < 0) {
        val = 0;
    }
    lv_arc_set_value(s->arc, val);
}

static void pomo_arc_shrink_ready(lv_anim_t *anim)
{
    pomodoro_ui_ctx_t *c = (pomodoro_ui_ctx_t *)lv_anim_get_user_data(anim);
    if (!c || c->dead) {
        return;
    }
    if (c->arc && lv_obj_is_valid(c->arc)) {
        lv_arc_set_value(c->arc, 0);
    }
    c->arc_shrink_anim = false;
}

static void pomo_start_cancel_shrink_anim(pomodoro_ui_ctx_t *c)
{
    if (!c || !c->arc || !lv_obj_is_valid(c->arc)) {
        if (c) {
            c->arc_shrink_anim = false;
        }
        return;
    }
    (void)lv_anim_del(&c->arc_shrink, pomo_arc_shrink_exec);
    c->arc_shrink.arc     = c->arc;
    c->arc_shrink.v_start = lv_arc_get_value(c->arc);
    if (c->arc_shrink.v_start < 0) {
        c->arc_shrink.v_start = 0;
    }
    c->arc_shrink_anim = true;

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &c->arc_shrink);
    lv_anim_set_exec_cb(&a, pomo_arc_shrink_exec);
    lv_anim_set_values(&a, 0, 1024);
    lv_anim_set_time(&a, POMO_CANCEL_SHRINK_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
    lv_anim_set_user_data(&a, c);
    lv_anim_set_ready_cb(&a, pomo_arc_shrink_ready);
    lv_anim_start(&a);
}

static void arc_interaction_cb(lv_event_t *e)
{
    lv_obj_t *arc = lv_event_get_target(e);
    pomodoro_ui_ctx_t *c = (pomodoro_ui_ctx_t *)lv_event_get_user_data(e);
    if (!c || c->dead || !arc) {
        return;
    }

    const lv_event_code_t code = lv_event_get_code(e);

    if (code == LV_EVENT_PRESSED) {
        (void)lv_anim_del(&c->arc_shrink, pomo_arc_shrink_exec);
        c->arc_shrink_anim = false;
        c->arc_dragging = true;
        c->drag_preview_idx = -1;
        return;
    }

    if (code == LV_EVENT_PRESS_LOST) {
        /* Do not treat as "finger up": ring ADV hit-test can spuriously lose press near the inner hole. */
        c->arc_dragging = false;
        c->drag_preview_idx = -1;
        return;
    }

    if (code == LV_EVENT_RELEASED) {
        const int32_t v = lv_arc_get_value(arc);
        const int32_t snapped = nearest_slot_deg(v);
        c->arc_dragging = false;
        lv_arc_set_value(arc, snapped);
        const int32_t idx = index_for_deg(snapped);
        if (idx >= 0) {
            c->active_slot_idx = idx;
            app_pomodoro_arm(slot_seconds[idx]);
        }
        return;
    }

    if (code != LV_EVENT_VALUE_CHANGED) {
        return;
    }

    if (!c->arc_dragging) {
        return;
    }

    int32_t v = lv_arc_get_value(arc);
    const int32_t snapped = nearest_slot_deg(v);
    const int32_t d = circ_dist_deg(v, snapped);
    const bool locked = (d <= POMO_SNAP_DEG);

    if (!locked) {
        c->drag_preview_idx = -1;
        return;
    }

    /* Do not lv_arc_set_value while dragging — snapping fights LVGL arc tracking and causes stickiness. */
    const int32_t idx = index_for_deg(snapped);
    if (idx < 0) {
        return;
    }
    if (idx != c->drag_preview_idx) {
        c->drag_preview_idx = idx;
        play_detent_buzzer();
    }
}

static void center_cancel_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    pomodoro_ui_ctx_t *c = (pomodoro_ui_ctx_t *)lv_event_get_user_data(e);
    if (!c || c->dead || !c->arc || !lv_obj_is_valid(c->arc)) {
        return;
    }
    c->arc_dragging = false;
    c->drag_preview_idx = -1;
    c->active_slot_idx = -1;
    pomo_start_cancel_shrink_anim(c);
    app_pomodoro_cancel();
}

static void panel_delete_cb(lv_event_t *e)
{
    pomodoro_ui_ctx_t *c = (pomodoro_ui_ctx_t *)lv_event_get_user_data(e);
    if (!c) {
        return;
    }
    (void)lv_anim_del(&c->arc_shrink, pomo_arc_shrink_exec);
    c->arc_shrink_anim = false;
    c->dead = true;
    app_pomodoro_set_ui_hook(NULL, NULL);
    (void)lv_async_call_cancel(pomodoro_async_apply, c);
    /* Free on LVGL thread: there may be a pending lv_async_call(pomodoro_async_apply, c). */
    (void)lv_async_call(pomodoro_async_free_ctx, c);
}

void ui_menu_pomodoro_populate(lv_obj_t *panel)
{
    pomodoro_ui_ctx_t *c = (pomodoro_ui_ctx_t *)lv_mem_alloc(sizeof(*c));
    if (!c) {
        return;
    }
    memset(c, 0, sizeof(*c));
    c->panel = panel;
    c->drag_preview_idx = -1;
    c->active_slot_idx = -1;
    c->dead = false;

    lv_obj_add_event_cb(panel, panel_delete_cb, LV_EVENT_DELETE, c);

    lv_obj_set_style_pad_all(panel, 0, LV_PART_MAIN);

    lv_disp_t *disp = lv_obj_get_disp(panel);
    const lv_coord_t res_min = LV_MIN(lv_disp_get_hor_res(disp), lv_disp_get_ver_res(disp));
    const lv_coord_t side_fallback = (res_min * POMO_KNOB_PCT) / 100;

    lv_obj_t *knob = lv_obj_create(panel);
    lv_obj_set_size(knob, lv_pct(POMO_KNOB_PCT), lv_pct(POMO_KNOB_PCT));
    lv_obj_center(knob);
    lv_obj_set_style_bg_opa(knob, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(knob, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(knob, 0, LV_PART_MAIN);
    lv_obj_clear_flag(knob, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(knob, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(knob, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(knob, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

    /* lv_pct() is not resolved until layout runs; reading size before that yields 0 → invisible arc/ticks. */
    lv_obj_update_layout(panel);

    lv_coord_t cw = lv_obj_get_width(knob);
    lv_coord_t ch = lv_obj_get_height(knob);
    if (cw < 8 || ch < 8) {
        lv_obj_set_size(knob, side_fallback, side_fallback);
        lv_obj_center(knob);
        lv_obj_update_layout(panel);
        cw = lv_obj_get_width(knob);
        ch = lv_obj_get_height(knob);
    }

    const lv_coord_t cx = cw / 2;
    const lv_coord_t cy = ch / 2;
    const lv_coord_t Rtick = LV_MAX(6, LV_MIN(cw, ch) / 2 - POMO_TICK_INSET);
    const lv_coord_t Rlbl = Rtick + POMO_LBL_GAP;

    for (int i = 0; i < 6; i++) {
        const double a = ((double)slot_deg[i]) * M_PI / 180.0;
        const lv_coord_t x = (lv_coord_t)lrint(sin(a) * (double)Rtick);
        const lv_coord_t y = (lv_coord_t)lrint(-cos(a) * (double)Rtick);

        lv_obj_t *tick = lv_obj_create(knob);
        lv_obj_set_size(tick, 3, 14);
        lv_obj_set_style_bg_color(tick, lv_color_hex(0x94A3B8), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(tick, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(tick, 2, LV_PART_MAIN);
        lv_obj_set_style_border_width(tick, 0, LV_PART_MAIN);
        lv_obj_set_pos(tick, cx + x - 1, cy + y - 7);
        lv_obj_set_style_transform_pivot_x(tick, 1, LV_PART_MAIN);
        lv_obj_set_style_transform_pivot_y(tick, 7, LV_PART_MAIN);
        lv_obj_set_style_transform_angle(tick, slot_deg[i] * 10, LV_PART_MAIN);
        lv_obj_add_flag(tick, LV_OBJ_FLAG_EVENT_BUBBLE);
        lv_obj_clear_flag(tick, LV_OBJ_FLAG_CLICKABLE);

        const lv_coord_t lx = (lv_coord_t)lrint(sin(a) * (double)Rlbl);
        const lv_coord_t ly = (lv_coord_t)lrint(-cos(a) * (double)Rlbl);
        lv_obj_t *lb = lv_label_create(knob);
        lv_label_set_text(lb, slot_labels[i]);
        lv_obj_set_style_text_color(lb, lv_color_hex(0xCBD5E1), LV_PART_MAIN);
        lv_obj_set_style_text_font(lb, &lv_font_montserrat_14, LV_PART_MAIN);
        lv_label_set_long_mode(lb, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(lb, 52);
        lv_obj_set_height(lb, lv_font_get_line_height(&lv_font_montserrat_14));
        lv_coord_t dx = -18;
        if (i == 1) { /* 1m slightly right */
            dx += 8;
        }
        lv_obj_set_pos(lb, cx + lx + dx, cy + ly - 10);
        lv_obj_add_flag(lb, LV_OBJ_FLAG_EVENT_BUBBLE);
    }

    lv_obj_t *arc = lv_arc_create(knob);
    c->arc = arc;
    {
        lv_coord_t arc_side = LV_MIN(cw, ch) - 56;
        if (arc_side < 96) {
            arc_side = LV_MIN(cw, ch) - 44;
        }
        if (arc_side < 80) {
            arc_side = LV_MAX(80, LV_MIN(cw, ch) - 36);
        }
        lv_obj_set_size(arc, arc_side, arc_side);
    }
    lv_obj_center(arc);
    lv_arc_set_rotation(arc, 270);
    lv_arc_set_bg_angles(arc, 0, 360);
    lv_arc_set_mode(arc, LV_ARC_MODE_NORMAL);
    lv_arc_set_range(arc, 0, 359);
    /* Between detents (not top): avoids instant snap + arm on first tap. */
    lv_arc_set_value(arc, 90);

    lv_obj_set_style_arc_width(arc, POMO_ARC_STROKE_PX, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, lv_color_hex(0x334155), LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, POMO_ARC_STROKE_PX, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, lv_color_hex(0x38BDF8), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(arc, 0, LV_PART_MAIN);
    lv_obj_add_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    /* Without this, the arc's donut "hole" is non-clickable; finger can drop press while dragging across it. */
    lv_obj_clear_flag(arc, LV_OBJ_FLAG_ADV_HITTEST);
    lv_obj_clear_flag(arc, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_ext_click_area(arc, 28);

    lv_obj_add_event_cb(arc, arc_interaction_cb, LV_EVENT_PRESSED, c);
    lv_obj_add_event_cb(arc, arc_interaction_cb, LV_EVENT_RELEASED, c);
    lv_obj_add_event_cb(arc, arc_interaction_cb, LV_EVENT_PRESS_LOST, c);
    lv_obj_add_event_cb(arc, arc_interaction_cb, LV_EVENT_VALUE_CHANGED, c);

    lv_obj_t *center_cancel = lv_obj_create(knob);
    lv_obj_set_size(center_cancel, POMO_CENTER_CANCEL_RADIUS * 2, POMO_CENTER_CANCEL_RADIUS * 2);
    lv_obj_center(center_cancel);
    lv_obj_set_style_bg_opa(center_cancel, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(center_cancel, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(center_cancel, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_add_flag(center_cancel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(center_cancel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(center_cancel, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_event_cb(center_cancel, center_cancel_cb, LV_EVENT_CLICKED, c);

    {
        const lv_coord_t col_w = pomo_time_digit_col_width();
        const lv_coord_t sh    = pomo_slot_height();

        lv_obj_t *time_row = lv_obj_create(panel);
        c->time_row = time_row;
        lv_obj_add_flag(time_row, LV_OBJ_FLAG_FLOATING);
        lv_obj_clear_flag(time_row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_bg_opa(time_row, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(time_row, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(time_row, 0, LV_PART_MAIN);
        lv_obj_set_flex_flow(time_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(time_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(time_row, 4, LV_PART_MAIN);

        pomo_roll_digit_build(&c->roll_m10, time_row, col_w);
        pomo_roll_digit_build(&c->roll_m01, time_row, col_w);

        lv_obj_t *colon = lv_label_create(time_row);
        lv_label_set_text(colon, ":");
        lv_obj_set_style_text_font(colon, POMO_TIME_FONT, LV_PART_MAIN);
        lv_obj_set_style_text_color(colon, lv_color_hex(0xE2E8F0), LV_PART_MAIN);
        lv_obj_clear_flag(colon, LV_OBJ_FLAG_CLICKABLE);

        pomo_roll_digit_build(&c->roll_s10, time_row, col_w);
        pomo_roll_digit_build(&c->roll_s01, time_row, col_w);

        lv_obj_set_size(time_row, LV_SIZE_CONTENT, sh);
        lv_obj_align(time_row, LV_ALIGN_CENTER, 0, 10);
        lv_obj_add_flag(time_row, LV_OBJ_FLAG_EVENT_BUBBLE);
    }

    lv_obj_t *hint = lv_label_create(panel);
    c->hint_lbl = hint;
    lv_label_set_text(hint, "Drag ring, release to start");
    lv_obj_set_style_text_color(hint, lv_color_hex(0x94A3B8), LV_PART_MAIN);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, LV_PART_MAIN);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -18);
    lv_obj_add_flag(hint, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_clear_flag(hint, LV_OBJ_FLAG_CLICKABLE);

    app_pomodoro_set_ui_hook(pomodoro_ui_on_service_tick, c);
    /* Push an initial UI refresh */
    schedule_ui_refresh(c, app_pomodoro_remaining_s(), app_pomodoro_is_running());
}
