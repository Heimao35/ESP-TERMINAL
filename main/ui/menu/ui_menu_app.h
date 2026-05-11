/**
 * @file ui_menu_app.h
 * @brief Root menu UI: stacked panels, slide transitions, entry point for main.c
 */
#ifndef UI_MENU_APP_H
#define UI_MENU_APP_H

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Build the menu on the default display and load it as the active screen. */
void ui_menu_app_init(void);

/** Stage object that holds stacked fullscreen menu panels (for child panels). */
lv_obj_t *ui_menu_app_get_stage(void);

/**
 * Slide @p panel in from the right over the current top panel; becomes new stack top.
 * @p panel must be a direct or reparentable fullscreen child of the stage (see @ref ui_menu_app_get_stage).
 */
bool ui_menu_app_push_fullscreen(lv_obj_t *panel);

#ifdef __cplusplus
}
#endif

#endif /* UI_MENU_APP_H */
