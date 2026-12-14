#pragma once
#include "tui/tui.h"

void tui_inspect_sidebar(void);
bool tui_inspect_sidebar_key(wint_t key);
bool tui_inspect_sidebar_mouse(const MEVENT *event);
void tui_inspect_cleanup(void);
