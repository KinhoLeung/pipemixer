#pragma once
#include <stdbool.h>
#include "collections/wstring.h"

bool tui_notices_poll(void);
void tui_notices_draw(void);
void tui_notices_format(struct wstring *text);
void tui_notices_acknowledge(void);
void tui_notices_cleanup(void);
