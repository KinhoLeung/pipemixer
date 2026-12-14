#pragma once
#include <stdbool.h>

bool tui_status_poll(void);
const char *tui_status_text(void);
const char *tui_status_text_width(int width);
void tui_status_cleanup(void);
