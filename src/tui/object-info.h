#pragma once
#include "tui/tui.h"
bool tui_object_context(char *kind, char *name);
void tui_object_info(struct wstring *text, const char *kind, const char *name);
void tui_object_hint(struct tui_menu *menu);
void tui_bind_edit_display_name(union tui_bind_data data);
void tui_bind_edit_note(union tui_bind_data data);
