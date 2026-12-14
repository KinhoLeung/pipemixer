#pragma once

#include <ncurses.h>
#include <stdint.h>

#include "collections/wstring.h"

struct tui_menu;
struct tui_menu_item;

typedef void (*tui_menu_callback_t)(struct tui_menu *menu, struct tui_menu_item *pick);

struct tui_menu_item {
    struct wstring wstr;

    union {
        void *ptr;
        uintptr_t uint;
    } data;
};

struct tui_menu_anchor {
    bool active, device, routing;
    int x, y, tab;
    uint32_t port;
    char serial[32], port_serial[32];
};

struct tui_menu {
    WINDOW *win;
    int x, y, w, h;
    uint64_t token;
    bool readonly;
    struct tui_menu_anchor anchor;
    struct wstring header, hint, details;
    tui_menu_callback_t callback;

    union {
        void *ptr;
        uintptr_t uint;
    } data;

    unsigned int n_items;
    unsigned int selected;
    struct tui_menu_item items[];
};

struct tui_menu *tui_menu_create(unsigned int n_items);
void tui_menu_resize(struct tui_menu *menu, int term_width, int term_height);
void tui_menu_free(struct tui_menu *menu);

void tui_menu_draw(const struct tui_menu *menu);

bool tui_menu_change_focus(struct tui_menu *menu, int direction);
bool tui_menu_page(struct tui_menu *menu, int direction);
unsigned tui_menu_first_visible(const struct tui_menu *menu);
unsigned tui_menu_count(const struct tui_menu *menu);
const wchar_t *tui_menu_hint(const struct tui_menu *menu);
void tui_menu_wrap(struct tui_menu *menu, const wchar_t *text, unsigned *count, int columns);
