/**
 * @file ui_menu_alarm.c
 *
 * Rolling clock digits use the same strip / ring animation as @ref ui_menu_pomodoro.c (not main clock).
 */
#include "ui_menu_alarm.h"

#include "app_alarm.h"
#include "app_time.h"
#include "ui_menu_app.h"
#include "ui_status_bar.h"

#include "lvgl.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define ALR_FONT                (&lv_font_montserrat_48)
#define ALR_DIGIT_COL_W         40
#define ALR_SLOT_PAD            4
#define ALR_TIME_ANIM_BASE_MS   380
#define ALR_TIME_ANIM_PER_SLOT  95
#define ALR_TIME_ANIM_MAX_MS    2200
/** Same geometry as pomodoro: rows 0..11, duplicate '0' row for 1→0 wrap. */
#define ALR_STRIP_LAST_ROW      11

typedef struct {
    lv_obj_t *viewport;
    lv_obj_t *strip;
    int8_t    shown_digit;
    int8_t    target_digit;
} alr_roll_t;

typedef struct {
    lv_obj_t   *panel;
    lv_timer_t *tick;
    lv_obj_t   *time_row;
    alr_roll_t h10, h01, m10, m01, s10, s01;
    int         last_h, last_m, last_s;
    bool        had_time;
    lv_obj_t   *date_lbl;
    lv_obj_t   *scroll;
    lv_obj_t   *row_sw[APP_ALARM_COUNT];
    lv_obj_t   *row_time[APP_ALARM_COUNT];
    lv_obj_t   *row_wd[APP_ALARM_COUNT];
} alarm_list_ctx_t;

static alarm_list_ctx_t s_list;

static const char *const s_wd3[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};

typedef struct {
    int       slot_idx;
    bool      wsel[7];
    lv_obj_t *roller_h;
    lv_obj_t *roller_m;
    lv_obj_t *wk_btn[7];
    bool      enabled_snap;
} alarm_edit_ctx_t;

static void wk_btn_style(alarm_edit_ctx_t *ec, int i, bool on);
static void wk_btn_cb(lv_event_t *e);
static void edit_panel_delete_cb(lv_event_t *e);

static void alarm_obj_bubble_no_scroll(lv_obj_t *o)
{
    if (!o) {
        return;
    }
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE);
}

static uint8_t alr_digit_to_slot(int8_t d)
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

static int8_t alr_ring_idx_from_slot(uint8_t s)
{
    if (s == 0u || s > 11u) {
        return -1;
    }
    if (s == 11u) {
        return 0;
    }
    return (int8_t)(s - 1u);
}

static uint8_t alr_ring_step_fwd_slot(uint8_t s)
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

static uint8_t alr_ring_step_back_slot(uint8_t s)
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

static lv_coord_t alr_slot_h(void)
{
    return lv_font_get_line_height(ALR_FONT) + ALR_SLOT_PAD * 2;
}

static lv_coord_t alr_strip_y_for_slot(uint8_t s)
{
    const lv_coord_t sh = alr_slot_h();
    return (lv_coord_t)(-((int32_t)ALR_STRIP_LAST_ROW - (int32_t)s) * (int32_t)sh);
}

static void alr_sync_shown_from_geom(alr_roll_t *r)
{
    if (!r->strip) {
        return;
    }
    const lv_coord_t sh = alr_slot_h();
    const lv_coord_t y  = lv_obj_get_y(r->strip);
    int32_t          k;
    if (y <= 0) {
        k = ALR_STRIP_LAST_ROW - (int32_t)(((int32_t)(-y) + (int32_t)sh / 2) / (int32_t)sh);
    } else {
        k = ALR_STRIP_LAST_ROW - (int32_t)(((int32_t)y + (int32_t)sh / 2) / (int32_t)sh);
    }
    if (k < 0) {
        k = 0;
    }
    if (k > ALR_STRIP_LAST_ROW) {
        k = ALR_STRIP_LAST_ROW;
    }
    if (k == 0) {
        r->shown_digit = -1;
    } else if (k == 1 || k == 11) {
        r->shown_digit = 0;
    } else {
        r->shown_digit = (int8_t)(11 - k);
    }
}

static void alr_resync_after_anim_cut(alr_roll_t *r)
{
    if (!r->strip || !lv_obj_is_valid(r->strip)) {
        return;
    }
    const lv_coord_t y = lv_obj_get_y(r->strip);
    lv_coord_t best_d = LV_COORD_MAX;
    uint8_t    nearest_s = 0;
    for (uint8_t s = 0; s <= ALR_STRIP_LAST_ROW; s++) {
        const lv_coord_t sy = alr_strip_y_for_slot(s);
        lv_coord_t d      = y - sy;
        if (d < 0) {
            d = (lv_coord_t)(-d);
        }
        if (d < best_d) {
            best_d    = d;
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
    const uint8_t canon = alr_digit_to_slot(digit);
    lv_obj_set_y(r->strip, alr_strip_y_for_slot(canon));
    alr_sync_shown_from_geom(r);
}

static void alr_anim_y(void *var, int32_t v)
{
    lv_obj_set_y((lv_obj_t *)var, (lv_coord_t)v);
}

static void alr_anim_ready(lv_anim_t *anim)
{
    alr_roll_t *rd = (alr_roll_t *)lv_anim_get_user_data(anim);
    if (rd && rd->strip && lv_obj_is_valid(rd->strip)) {
        rd->shown_digit = rd->target_digit;
        if (lv_obj_get_y(rd->strip) == alr_strip_y_for_slot(11)) {
            lv_obj_set_y(rd->strip, alr_strip_y_for_slot(1));
        }
    }
}

static uint32_t alr_anim_duration_ms(uint8_t from_slot, uint8_t to_slot, int ring_steps)
{
    int dist = (int)to_slot - (int)from_slot;
    if (dist < 0) {
        dist = -dist;
    }
    if (from_slot != 0u && to_slot != 0u && ring_steps >= 0) {
        dist = ring_steps;
    }
    uint32_t ms = ALR_TIME_ANIM_BASE_MS + (uint32_t)dist * ALR_TIME_ANIM_PER_SLOT;
    if (ms > ALR_TIME_ANIM_MAX_MS) {
        ms = ALR_TIME_ANIM_MAX_MS;
    }
    return ms;
}

static lv_coord_t alr_col_w(void)
{
    const uint16_t gw = lv_font_get_glyph_width(ALR_FONT, '0', '0');
    lv_coord_t     w  = (lv_coord_t)gw + 12;
    return w < ALR_DIGIT_COL_W ? ALR_DIGIT_COL_W : w;
}

static void alr_build(alr_roll_t *r, lv_obj_t *parent, lv_coord_t cw)
{
    memset(r, 0, sizeof(*r));
    r->shown_digit = r->target_digit = -1;
    const lv_coord_t sh = alr_slot_h();

    r->viewport = lv_obj_create(parent);
    lv_obj_clear_flag(r->viewport, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(r->viewport, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_size(r->viewport, cw, sh);
    lv_obj_set_style_bg_opa(r->viewport, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(r->viewport, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(r->viewport, 0, LV_PART_MAIN);

    r->strip = lv_obj_create(r->viewport);
    lv_obj_clear_flag(r->strip, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(r->strip, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_size(r->strip, cw, sh * (ALR_STRIP_LAST_ROW + 1));
    lv_obj_set_style_bg_opa(r->strip, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(r->strip, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(r->strip, 0, LV_PART_MAIN);
    lv_obj_set_pos(r->strip, 0, alr_strip_y_for_slot(0));

    static const char *const sym[] = {
        "-", "0", "9", "8", "7", "6", "5", "4", "3", "2", "1", "0",
    };
    for (int i = 0; i < (int)(sizeof(sym) / sizeof(sym[0])); i++) {
        lv_obj_t *lb = lv_label_create(r->strip);
        lv_obj_clear_flag(lb, LV_OBJ_FLAG_CLICKABLE);
        lv_label_set_text(lb, sym[i]);
        lv_label_set_long_mode(lb, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_font(lb, ALR_FONT, LV_PART_MAIN);
        lv_obj_set_style_text_color(lb, lv_color_hex(0xE2E8F0), LV_PART_MAIN);
        lv_obj_set_style_text_opa(lb, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_text_align(lb, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
        lv_obj_set_style_text_letter_space(lb, 1, LV_PART_MAIN);
        lv_obj_set_size(lb, cw, sh);
        lv_obj_set_pos(lb, 0, (ALR_STRIP_LAST_ROW - i) * sh);
    }
}

static void alr_roll_to(alr_roll_t *r, int8_t new_digit)
{
    if (!r->strip || !lv_obj_is_valid(r->strip)) {
        return;
    }
    r->target_digit = new_digit;
    lv_anim_del(r->strip, alr_anim_y);
    alr_resync_after_anim_cut(r);

    const uint8_t from_slot = alr_digit_to_slot(r->shown_digit);
    const uint8_t to_slot   = alr_digit_to_slot(new_digit);
    if (from_slot == to_slot) {
        return;
    }

    const lv_coord_t y_from = alr_strip_y_for_slot(from_slot);
    lv_coord_t y_to         = alr_strip_y_for_slot(to_slot);
    int ring_steps          = -1;

    if (from_slot != 0u && to_slot != 0u) {
        const int8_t rf = alr_ring_idx_from_slot(from_slot);
        const int8_t rt = alr_ring_idx_from_slot(to_slot);
        if (rf >= 0 && rt >= 0) {
            const int step_fwd  = (int)((rt - rf + 10) % 10);
            const int step_back = (int)((rf - rt + 10) % 10);
            ring_steps = LV_MIN(step_fwd, step_back);
            uint8_t s = from_slot;
            if (step_fwd <= step_back) {
                for (int k = 0; k < ring_steps; k++) {
                    s = alr_ring_step_fwd_slot(s);
                }
            } else {
                for (int k = 0; k < ring_steps; k++) {
                    s = alr_ring_step_back_slot(s);
                }
            }
            y_to = alr_strip_y_for_slot(s);
        }
    }

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, r->strip);
    lv_anim_set_exec_cb(&a, alr_anim_y);
    lv_anim_set_values(&a, y_from, y_to);
    lv_anim_set_time(&a, alr_anim_duration_ms(from_slot, to_slot, ring_steps));
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_ready_cb(&a, alr_anim_ready);
    lv_anim_set_user_data(&a, r);
    lv_anim_start(&a);
}

static void alr_apply_hms(int h, int m, int s, bool ok)
{
    if (!ok) {
        alr_roll_to(&s_list.h10, -1);
        alr_roll_to(&s_list.h01, -1);
        alr_roll_to(&s_list.m10, -1);
        alr_roll_to(&s_list.m01, -1);
        alr_roll_to(&s_list.s10, -1);
        alr_roll_to(&s_list.s01, -1);
        s_list.last_h = s_list.last_m = s_list.last_s = -1;
        s_list.had_time = false;
        return;
    }
    if (!s_list.had_time || h != s_list.last_h || m != s_list.last_m || s != s_list.last_s) {
        alr_roll_to(&s_list.h10, (int8_t)((h / 10) % 10));
        alr_roll_to(&s_list.h01, (int8_t)(h % 10));
        alr_roll_to(&s_list.m10, (int8_t)((m / 10) % 10));
        alr_roll_to(&s_list.m01, (int8_t)(m % 10));
        alr_roll_to(&s_list.s10, (int8_t)((s / 10) % 10));
        alr_roll_to(&s_list.s01, (int8_t)(s % 10));
    }
    s_list.last_h = h;
    s_list.last_m = m;
    s_list.last_s = s;
    s_list.had_time = true;
}

static void fmt_wd_list(char *buf, size_t cap, uint8_t mask)
{
    mask &= 0x7Fu;
    if (mask == 0u) {
        (void)snprintf(buf, cap, "NONE");
        return;
    }
    if (mask == 0x7Fu) {
        (void)snprintf(buf, cap, "EVERY DAY");
        return;
    }

    buf[0] = '\0';
    bool first = true;
    for (int i = 0; i < 7; i++) {
        if ((mask & (uint8_t)(1u << i)) == 0u) {
            continue;
        }
        size_t L = strlen(buf);
        if (L + 5 >= cap) {
            break;
        }
        if (!first && L + 1 < cap) {
            (void)strcat(buf, " ");
        }
        first = false;
        (void)strncat(buf, s_wd3[i], cap - L - 1);
    }
}

static void list_sync_rows(void)
{
    for (int i = 0; i < APP_ALARM_COUNT; i++) {
        app_alarm_slot_t sl;
        app_alarm_get_slot(i, &sl);
        char tb[8];
        (void)snprintf(tb, sizeof(tb), "%02u:%02u", (unsigned)sl.hour, (unsigned)sl.minute);
        if (s_list.row_time[i] && lv_obj_is_valid(s_list.row_time[i])) {
            lv_label_set_text(s_list.row_time[i], tb);
        }
        char wb[48];
        fmt_wd_list(wb, sizeof(wb), sl.wday_mask);
        if (s_list.row_wd[i] && lv_obj_is_valid(s_list.row_wd[i])) {
            lv_label_set_text(s_list.row_wd[i], wb);
        }
        if (s_list.row_sw[i] && lv_obj_is_valid(s_list.row_sw[i])) {
            if (sl.enabled) {
                lv_obj_add_state(s_list.row_sw[i], LV_STATE_CHECKED);
            } else {
                lv_obj_clear_state(s_list.row_sw[i], LV_STATE_CHECKED);
            }
        }
    }
}

static void list_tick(lv_timer_t *t)
{
    (void)t;
    if (!s_list.panel || !lv_obj_is_valid(s_list.panel)) {
        return;
    }
    struct tm tmv;
    if (!app_time_local_tm(&tmv)) {
        alr_apply_hms(0, 0, 0, false);
        if (s_list.date_lbl && lv_obj_is_valid(s_list.date_lbl)) {
            lv_label_set_text(s_list.date_lbl, "—");
        }
        return;
    }
    alr_apply_hms(tmv.tm_hour, tmv.tm_min, tmv.tm_sec, true);
    char line[64];
    int wdi = (tmv.tm_wday >= 0 && tmv.tm_wday <= 6) ? tmv.tm_wday : 0;
    (void)snprintf(line, sizeof(line), "%04u-%02u-%02u  %s",
                   (unsigned)(tmv.tm_year + 1900),
                   (unsigned)(tmv.tm_mon + 1),
                   (unsigned)tmv.tm_mday,
                   s_wd3[wdi]);
    if (s_list.date_lbl && lv_obj_is_valid(s_list.date_lbl)) {
        lv_label_set_text(s_list.date_lbl, line);
    }
}

static void list_del(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_DELETE) {
        return;
    }
    if (s_list.tick) {
        lv_timer_del(s_list.tick);
        s_list.tick = NULL;
    }
    memset(&s_list, 0, sizeof(s_list));
}

/** Remove default roller frame / blue selection box; keep scroll & value behavior. */
static void alarm_edit_style_roller_plain(lv_obj_t *r)
{
    lv_obj_set_style_radius(r, 0, LV_PART_MAIN);
    lv_obj_set_style_border_width(r, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(r, 0, LV_PART_MAIN);
    lv_obj_set_style_outline_width(r, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(r, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, LV_PART_SELECTED);
    lv_obj_set_style_border_width(r, 0, LV_PART_SELECTED);
    lv_obj_set_style_outline_width(r, 0, LV_PART_SELECTED);
    lv_obj_set_style_shadow_width(r, 0, LV_PART_SELECTED);
    lv_obj_set_style_text_color(r, lv_color_hex(0x64748B), LV_PART_MAIN);
    lv_obj_set_style_text_color(r, lv_color_hex(0xF8FAFC), LV_PART_SELECTED);
}

static void sw_cb(lv_event_t *e)
{
    lv_obj_t *sw = lv_event_get_target(e);
    intptr_t idx = (intptr_t)lv_obj_get_user_data(sw);
    if (idx < 0 || idx >= APP_ALARM_COUNT) {
        return;
    }
    app_alarm_slot_t sl;
    app_alarm_get_slot((int)idx, &sl);
    sl.enabled = lv_obj_has_state(sw, LV_STATE_CHECKED);
    app_alarm_set_slot((int)idx, &sl);
    app_alarm_save();
    ui_status_bar_sync_alarm(app_alarm_any_enabled());
}

static void row_click(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    intptr_t idx = (intptr_t)lv_obj_get_user_data(lv_event_get_target(e));
    if (idx < 0 || idx >= APP_ALARM_COUNT) {
        return;
    }

    app_alarm_slot_t cur;
    app_alarm_get_slot((int)idx, &cur);

    alarm_edit_ctx_t *ec = (alarm_edit_ctx_t *)lv_mem_alloc(sizeof(*ec));
    if (!ec) {
        return;
    }
    memset(ec, 0, sizeof(*ec));
    ec->slot_idx     = (int)idx;
    ec->enabled_snap = cur.enabled;
    for (int i = 0; i < 7; i++) {
        ec->wsel[i] = (cur.wday_mask & (uint8_t)(1u << i)) != 0;
    }

    lv_obj_t *st = ui_menu_app_get_stage();
    if (!st) {
        lv_mem_free(ec);
        return;
    }

    lv_disp_t *disp     = lv_obj_get_disp(st);
    const lv_coord_t pw = lv_disp_get_hor_res(disp);
    const lv_coord_t ph = lv_disp_get_ver_res(disp);

    lv_obj_t *p = lv_obj_create(st);
    lv_obj_set_size(p, pw, ph);
    lv_obj_set_style_bg_color(p, lv_color_hex(0x0f172a), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_border_width(p, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(p, 0, LV_PART_MAIN);
    lv_obj_set_user_data(p, ec);
    lv_obj_add_event_cb(p, edit_panel_delete_cb, LV_EVENT_DELETE, NULL);
    alarm_obj_bubble_no_scroll(p);

    lv_obj_t *title = lv_label_create(p);
    lv_obj_add_flag(title, LV_OBJ_FLAG_FLOATING);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);
    char tt[24];
    (void)snprintf(tt, sizeof(tt), "Alarm %d", (int)idx + 1);
    lv_label_set_text(title, tt);
    lv_obj_set_style_text_color(title, lv_color_hex(0x94A3B8), LV_PART_MAIN);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_18, LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 12, 8);
    lv_obj_add_flag(title, LV_OBJ_FLAG_EVENT_BUBBLE);

    lv_obj_t *roller_row = lv_obj_create(p);
    lv_obj_set_size(roller_row, pw - 24, ph / 2 - 40);
    lv_obj_align(roller_row, LV_ALIGN_TOP_MID, 0, 36);
    lv_obj_set_style_bg_opa(roller_row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(roller_row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(roller_row, 0, LV_PART_MAIN);
    lv_obj_set_flex_flow(roller_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(roller_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(roller_row, 16, LV_PART_MAIN);
    alarm_obj_bubble_no_scroll(roller_row);

    static char hopts[160];
    static char mopts[320];
    {
        char *o = hopts;
        size_t left = sizeof(hopts);
        for (int h = 0; h < 24; h++) {
            int n = (h == 0) ? snprintf(o, left, "%02d", h) : snprintf(o, left, "\n%02d", h);
            if (n <= 0 || (size_t)n >= left) {
                break;
            }
            o += (size_t)n;
            left -= (size_t)n;
        }
    }
    {
        char *o = mopts;
        size_t left = sizeof(mopts);
        for (int m = 0; m < 60; m++) {
            int n = (m == 0) ? snprintf(o, left, "%02d", m) : snprintf(o, left, "\n%02d", m);
            if (n <= 0 || (size_t)n >= left) {
                break;
            }
            o += (size_t)n;
            left -= (size_t)n;
        }
    }

    ec->roller_h = lv_roller_create(roller_row);
    lv_roller_set_options(ec->roller_h, hopts, LV_ROLLER_MODE_NORMAL);
    lv_roller_set_visible_row_count(ec->roller_h, 3);
    lv_obj_set_width(ec->roller_h, pw / 3);
    lv_obj_set_style_text_font(ec->roller_h, &lv_font_montserrat_48, LV_PART_MAIN);
    lv_obj_set_style_text_font(ec->roller_h, &lv_font_montserrat_48, LV_PART_SELECTED);
    alarm_edit_style_roller_plain(ec->roller_h);
    lv_roller_set_selected(ec->roller_h, cur.hour, LV_ANIM_OFF);

    lv_obj_t *colon = lv_label_create(roller_row);
    lv_label_set_text(colon, ":");
    lv_obj_set_style_text_font(colon, &lv_font_montserrat_48, LV_PART_MAIN);
    lv_obj_set_style_text_color(colon, lv_color_hex(0xE2E8F0), LV_PART_MAIN);
    lv_obj_clear_flag(colon, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(colon, LV_OBJ_FLAG_EVENT_BUBBLE);

    ec->roller_m = lv_roller_create(roller_row);
    lv_roller_set_options(ec->roller_m, mopts, LV_ROLLER_MODE_NORMAL);
    lv_roller_set_visible_row_count(ec->roller_m, 3);
    lv_obj_set_width(ec->roller_m, pw / 3);
    lv_obj_set_style_text_font(ec->roller_m, &lv_font_montserrat_48, LV_PART_MAIN);
    lv_obj_set_style_text_font(ec->roller_m, &lv_font_montserrat_48, LV_PART_SELECTED);
    alarm_edit_style_roller_plain(ec->roller_m);
    lv_roller_set_selected(ec->roller_m, cur.minute, LV_ANIM_OFF);

    lv_obj_t *wk_bar = lv_obj_create(p);
    lv_obj_set_size(wk_bar, pw - 24, 64);
    lv_obj_align_to(wk_bar, roller_row, LV_ALIGN_OUT_BOTTOM_MID, 0, 18);
    lv_obj_set_style_bg_opa(wk_bar, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(wk_bar, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(wk_bar, 0, LV_PART_MAIN);
    lv_obj_set_flex_flow(wk_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(wk_bar, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(wk_bar, 2, LV_PART_MAIN);
    alarm_obj_bubble_no_scroll(wk_bar);

    for (int i = 0; i < 7; i++) {
        lv_obj_t *b = lv_btn_create(wk_bar);
        lv_obj_set_flex_grow(b, 1);
        lv_obj_set_height(b, 56);
        lv_obj_set_style_pad_all(b, 4, LV_PART_MAIN);
        lv_obj_set_style_radius(b, 4, LV_PART_MAIN);
        lv_obj_set_style_border_width(b, 1, LV_PART_MAIN);
        lv_obj_set_style_border_color(b, lv_color_hex(0x334155), LV_PART_MAIN);
        lv_obj_t *lb = lv_label_create(b);
        lv_label_set_text(lb, s_wd3[i]);
        lv_obj_set_style_text_font(lb, &lv_font_montserrat_14, LV_PART_MAIN);
        lv_obj_center(lb);
        lv_obj_add_event_cb(b, wk_btn_cb, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)i);
        alarm_obj_bubble_no_scroll(b);
        ec->wk_btn[i] = b;
        wk_btn_style(ec, i, ec->wsel[i]);
    }

    lv_obj_add_flag(ec->roller_h, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_add_flag(ec->roller_m, LV_OBJ_FLAG_EVENT_BUBBLE);

    (void)ui_menu_app_push_fullscreen(p);
}

static void wk_btn_style(alarm_edit_ctx_t *ec, int i, bool on)
{
    lv_obj_t *b = ec->wk_btn[i];
    if (!b || !lv_obj_is_valid(b)) {
        return;
    }
    if (on) {
        lv_obj_set_style_bg_color(b, lv_color_hex(0x2563EB), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_hex(0xF8FAFC), LV_PART_MAIN);
    } else {
        lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_text_color(lv_obj_get_child(b, 0), lv_color_hex(0x94A3B8), LV_PART_MAIN);
    }
}

static void wk_btn_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_SHORT_CLICKED) {
        return;
    }
    lv_obj_t *b    = lv_event_get_target(e);
    lv_obj_t *bar  = lv_obj_get_parent(b);
    lv_obj_t *panel = lv_obj_get_parent(bar);
    alarm_edit_ctx_t *ec = (alarm_edit_ctx_t *)lv_obj_get_user_data(panel);
    intptr_t wi = (intptr_t)lv_event_get_user_data(e);
    if (!ec || wi < 0 || wi > 6) {
        return;
    }
    ec->wsel[(int)wi] = !ec->wsel[(int)wi];
    wk_btn_style(ec, (int)wi, ec->wsel[(int)wi]);
}

static void edit_panel_delete_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_DELETE) {
        return;
    }
    lv_obj_t *panel = lv_event_get_target(e);
    alarm_edit_ctx_t *ec = (alarm_edit_ctx_t *)lv_obj_get_user_data(panel);
    if (!ec) {
        return;
    }

    app_alarm_slot_t sl;
    memset(&sl, 0, sizeof(sl));
    sl.enabled = ec->enabled_snap;
    if (ec->roller_h && lv_obj_is_valid(ec->roller_h)) {
        sl.hour = (uint8_t)lv_roller_get_selected(ec->roller_h);
    }
    if (ec->roller_m && lv_obj_is_valid(ec->roller_m)) {
        sl.minute = (uint8_t)lv_roller_get_selected(ec->roller_m);
    }
    uint8_t mask = 0;
    for (int i = 0; i < 7; i++) {
        if (ec->wsel[i]) {
            mask |= (uint8_t)(1u << i);
        }
    }
    sl.wday_mask = mask;

    app_alarm_set_slot(ec->slot_idx, &sl);
    app_alarm_save();
    ui_status_bar_sync_alarm(app_alarm_any_enabled());
    list_sync_rows();

    lv_obj_set_user_data(panel, NULL);
    lv_mem_free(ec);
}

void ui_menu_alarm_populate(lv_obj_t *panel)
{
    memset(&s_list, 0, sizeof(s_list));
    s_list.panel = panel;
    lv_obj_add_event_cb(panel, list_del, LV_EVENT_DELETE, NULL);
    alarm_obj_bubble_no_scroll(panel);

    lv_disp_t *disp     = lv_obj_get_disp(panel);
    const lv_coord_t pw = lv_disp_get_hor_res(disp);
    const lv_coord_t ph = lv_disp_get_ver_res(disp);

    lv_obj_t *title = lv_label_create(panel);
    lv_obj_add_flag(title, LV_OBJ_FLAG_FLOATING);
    lv_obj_clear_flag(title, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_text(title, "Alarm");
    lv_obj_set_style_text_color(title, lv_color_hex(0x94A3B8), LV_PART_MAIN);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_18, LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 12, 8);
    lv_obj_add_flag(title, LV_OBJ_FLAG_EVENT_BUBBLE);

    const lv_coord_t top_h = (ph * 48) / 100;
    lv_obj_t *top = lv_obj_create(panel);
    lv_obj_set_size(top, pw, top_h);
    lv_obj_align(top, LV_ALIGN_TOP_MID, 0, 32);
    lv_obj_set_style_bg_opa(top, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(top, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(top, 0, LV_PART_MAIN);
    lv_obj_set_flex_flow(top, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(top, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(top, 8, LV_PART_MAIN);
    alarm_obj_bubble_no_scroll(top);

    const lv_coord_t cw = alr_col_w();
    s_list.time_row = lv_obj_create(top);
    lv_obj_set_size(s_list.time_row, LV_SIZE_CONTENT, alr_slot_h());
    alarm_obj_bubble_no_scroll(s_list.time_row);
    lv_obj_set_style_bg_opa(s_list.time_row, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_list.time_row, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_list.time_row, 0, LV_PART_MAIN);
    lv_obj_set_flex_flow(s_list.time_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_list.time_row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_list.time_row, 4, LV_PART_MAIN);

    alr_build(&s_list.h10, s_list.time_row, cw);
    alr_build(&s_list.h01, s_list.time_row, cw);
    lv_obj_t *c1 = lv_label_create(s_list.time_row);
    lv_label_set_text(c1, ":");
    lv_obj_set_style_text_font(c1, ALR_FONT, LV_PART_MAIN);
    lv_obj_set_style_text_color(c1, lv_color_hex(0xE2E8F0), LV_PART_MAIN);
    lv_obj_clear_flag(c1, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(c1, LV_OBJ_FLAG_EVENT_BUBBLE);
    alr_build(&s_list.m10, s_list.time_row, cw);
    alr_build(&s_list.m01, s_list.time_row, cw);
    lv_obj_t *c2 = lv_label_create(s_list.time_row);
    lv_label_set_text(c2, ":");
    lv_obj_set_style_text_font(c2, ALR_FONT, LV_PART_MAIN);
    lv_obj_set_style_text_color(c2, lv_color_hex(0xE2E8F0), LV_PART_MAIN);
    lv_obj_clear_flag(c2, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(c2, LV_OBJ_FLAG_EVENT_BUBBLE);
    alr_build(&s_list.s10, s_list.time_row, cw);
    alr_build(&s_list.s01, s_list.time_row, cw);

    s_list.date_lbl = lv_label_create(top);
    lv_obj_set_style_text_font(s_list.date_lbl, &lv_font_montserrat_16, LV_PART_MAIN);
    lv_obj_set_style_text_color(s_list.date_lbl, lv_color_hex(0x94A3B8), LV_PART_MAIN);
    lv_label_set_text(s_list.date_lbl, "—");
    lv_obj_add_flag(s_list.date_lbl, LV_OBJ_FLAG_EVENT_BUBBLE);

    s_list.scroll = lv_obj_create(panel);
    lv_obj_set_size(s_list.scroll, pw - 8, ph - top_h - 48);
    lv_obj_align(s_list.scroll, LV_ALIGN_BOTTOM_MID, 0, -4);
    lv_obj_set_style_bg_opa(s_list.scroll, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(s_list.scroll, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(s_list.scroll, 4, LV_PART_MAIN);
    lv_obj_set_flex_flow(s_list.scroll, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_list.scroll, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(s_list.scroll, 8, LV_PART_MAIN);
    lv_obj_add_flag(s_list.scroll, LV_OBJ_FLAG_EVENT_BUBBLE);
    lv_obj_set_scroll_dir(s_list.scroll, LV_DIR_VER);

    const lv_coord_t alarm_row_h    = 62;
    const lv_coord_t alarm_row_pad  = 6;
    const lv_coord_t alarm_tap_h    = alarm_row_h - 2 * alarm_row_pad;

    for (int i = 0; i < APP_ALARM_COUNT; i++) {
        lv_obj_t *row = lv_obj_create(s_list.scroll);
        lv_obj_set_size(row, lv_pct(100), alarm_row_h);
        alarm_obj_bubble_no_scroll(row);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x1e293b), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(row, 8, LV_PART_MAIN);
        lv_obj_set_style_border_width(row, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(row, alarm_row_pad, LV_PART_MAIN);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 8, LV_PART_MAIN);

        lv_obj_t *sw_col = lv_obj_create(row);
        lv_obj_set_size(sw_col, LV_SIZE_CONTENT, alarm_tap_h);
        lv_obj_set_style_bg_opa(sw_col, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(sw_col, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(sw_col, 0, LV_PART_MAIN);
        lv_obj_set_flex_flow(sw_col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(sw_col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        alarm_obj_bubble_no_scroll(sw_col);

        lv_obj_t *sw = lv_switch_create(sw_col);
        lv_obj_set_user_data(sw, (void *)(intptr_t)i);
        lv_obj_add_event_cb(sw, sw_cb, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_clear_flag(sw, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(sw, LV_OBJ_FLAG_EVENT_BUBBLE);
        s_list.row_sw[i] = sw;

        /* Full-height transparent hit target (lv_btn was small / flaky inside scroll). */
        lv_obj_t *tap = lv_obj_create(row);
        lv_obj_set_flex_grow(tap, 1);
        lv_obj_set_height(tap, alarm_tap_h);
        lv_obj_add_flag(tap, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_opa(tap, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(tap, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(tap, 2, LV_PART_MAIN);
        lv_obj_set_user_data(tap, (void *)(intptr_t)i);
        lv_obj_add_event_cb(tap, row_click, LV_EVENT_CLICKED, NULL);
        alarm_obj_bubble_no_scroll(tap);

        lv_obj_t *inner = lv_obj_create(tap);
        lv_obj_set_size(inner, LV_PCT(100), LV_PCT(100));
        lv_obj_set_style_bg_opa(inner, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_border_width(inner, 0, LV_PART_MAIN);
        lv_obj_set_style_pad_all(inner, 0, LV_PART_MAIN);
        lv_obj_set_flex_flow(inner, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(inner, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(inner, 10, LV_PART_MAIN);
        lv_obj_clear_flag(inner, LV_OBJ_FLAG_CLICKABLE);
        alarm_obj_bubble_no_scroll(inner);

        lv_obj_t *tl = lv_label_create(inner);
        lv_obj_set_style_text_font(tl, &lv_font_montserrat_22, LV_PART_MAIN);
        lv_obj_set_style_text_color(tl, lv_color_hex(0xF8FAFC), LV_PART_MAIN);
        lv_obj_add_flag(tl, LV_OBJ_FLAG_EVENT_BUBBLE);
        s_list.row_time[i] = tl;

        lv_obj_t *wl = lv_label_create(inner);
        lv_label_set_long_mode(wl, LV_LABEL_LONG_CLIP);
        lv_obj_set_flex_grow(wl, 1);
        lv_obj_set_style_text_font(wl, &lv_font_montserrat_14, LV_PART_MAIN);
        lv_obj_set_style_text_color(wl, lv_color_hex(0x94A3B8), LV_PART_MAIN);
        lv_obj_add_flag(wl, LV_OBJ_FLAG_EVENT_BUBBLE);
        s_list.row_wd[i] = wl;
    }

    list_sync_rows();
    ui_status_bar_sync_alarm(app_alarm_any_enabled());

    s_list.tick = lv_timer_create(list_tick, 1000, NULL);
    if (s_list.tick) {
        lv_timer_set_repeat_count(s_list.tick, -1);
    }
    list_tick(s_list.tick);
}
