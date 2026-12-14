#pragma once
#include "tui/tui.h"
typedef int (*tui_input_apply_t)(const char *text);
typedef void (*tui_input_details_t)(struct wstring *text);
void tui_input_open(const char *title, const char *value, size_t limit, tui_input_apply_t apply, tui_input_details_t details);
/* Override the default saved-object notice; NULL leaves feedback to the caller. */
void tui_input_success_notice(const char *message);
bool tui_input_active(void);
struct tui_menu *tui_input_menu(void);
bool tui_input_key(wint_t key, bool keycode);
void tui_input_mouse(const MEVENT *event);
void tui_input_draw(void);
void tui_input_format(void);
void tui_input_close(void);
