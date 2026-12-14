#pragma once

void routing_language_changed(void);
void routing_labels_changed(void);

#include <ncurses.h>
#include <stdint.h>

bool routing_is_searching(void);

struct tui_menu;
struct wstring;
void routing_rule_details(struct wstring *text);
void routing_menu_attach(struct tui_menu *menu, uint32_t node);
void routing_menu_update(struct tui_menu *menu, int height, int width);

void routing_draw(int height, int width);
/* Drop only the curses window; retain axes, cursor, filters and batch state. */
void routing_invalidate_window(void);
bool routing_key(wint_t key, bool special);
void routing_mouse(const MEVENT *event);
void routing_reset_click(void);
void routing_error(const char *message);
bool routing_poll(void);
void routing_cleanup(void);
bool routing_selected(uint32_t *output, uint32_t *input);
uint32_t routing_selected_node(bool input);
void routing_monitor_status(const char *status);
