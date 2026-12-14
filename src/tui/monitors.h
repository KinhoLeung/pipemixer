#pragma once
#include <stdbool.h>
void monitor_ui_cancel(void);
void monitor_ui_cleanup(void);
bool monitor_ui_poll(void);
const char *monitor_ui_status(void);
const char *monitor_ui_status_width(int width);
bool monitor_ui_is_solo(const char *source);
