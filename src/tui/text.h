#pragma once

#include <ncurses.h>
#include <stddef.h>
#include <stdbool.h>

int tui_text_width(const char *text);
int tui_wide_width(const wchar_t *text);
int tui_write_wide(WINDOW *win, int y, int x, const wchar_t *text, int columns);
int tui_write_text(WINDOW *win, int y, int x, const char *text, int columns);
int tui_body_width(int term_width, bool sidebar);
void tui_text_short(const char *text, int columns, char *out, size_t size);
