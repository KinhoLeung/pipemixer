#pragma once
#include <stdbool.h>
#include <wchar.h>

void scene_ui_open(const char *name, bool backup);
void scene_ui_cancel(void);
bool scene_ui_active(void);
bool scene_ui_key(wint_t key);
bool scene_ui_poll(void);
