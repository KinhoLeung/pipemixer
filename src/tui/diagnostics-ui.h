#pragma once
#include <stdbool.h>
#include <wchar.h>
void diagnostic_ui_cancel(void);
bool diagnostic_ui_poll(void);
bool diagnostic_ui_active(void);
bool diagnostic_ui_key(wint_t key);
void diagnostic_ui_refresh(void);
