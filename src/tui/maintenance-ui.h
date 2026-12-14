#pragma once
#include <stdbool.h>
#include <wchar.h>
bool maintenance_ui_active(void);
void maintenance_ui_cancel(void);
void maintenance_ui_cleanup(void);
void maintenance_ui_refresh(void);
bool maintenance_ui_poll(void);
bool maintenance_ui_key(wint_t key);
bool maintenance_ui_quit(void);
