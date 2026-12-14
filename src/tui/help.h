#pragma once

#include "tui/tui.h"

const char *tui_bind_keys(tui_bind_func_t function, int value);
void tui_menu_controls(struct tui_menu *menu, const char *action, const char *extras);
void tui_help_format(struct wstring *text);
void tui_footer_draw(void);
void tui_footer_cleanup(void);
