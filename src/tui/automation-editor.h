#pragma once
#include <stdbool.h>
#include <wchar.h>

void automation_editor_open(const char *focus, const char *rule);
bool automation_editor_active(void);
void automation_editor_cancel(void);
void automation_editor_refresh(void);
bool automation_editor_poll(void);
bool automation_editor_key(wint_t key);
void automation_editor_back(void);
void automation_editor_request_quit(void);
