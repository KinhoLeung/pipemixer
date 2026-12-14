#include "tui/menu.h"
#include "xmalloc.h"
#include "config.h"
#include "log.h"
#include "tui/text.h"
#include "macros.h"
#include <wchar.h>
#include <stdio.h>
#include <stdlib.h>

const wchar_t *tui_menu_hint(const struct tui_menu *menu) {
    if (menu->hint.len) return menu->hint.data;
    const wchar_t *part = menu->header.data;
    while (part && (part = wcsstr(part, L" | "))) {
        part += 3;
        if (wcsstr(part, L"Enter") || wcsstr(part, L"Esc") || wcsstr(part, L"h/l")
            || wcsstr(part, L"Up/Down")) return part;
    }
    return NULL;
}

void tui_menu_resize(struct tui_menu *const menu, int term_width, int term_height) {
    term_width = tui_body_width(term_width, tui.sidebar != TUI_SIDEBAR_NONE);
    int available_width = MAX(1, term_width - 2);
    int available_height = MAX(1, term_height - 4);
    unsigned count = tui_menu_count(menu);
    int desired = 40;
    for (unsigned i = 0; i < count; i++) desired = MAX(desired, tui_wide_width(menu->items[i].wstr.data) + 4);
    const wchar_t *hint = tui_menu_hint(menu);
    if (hint && !menu->hint.len) {
        int cells = 0;
        for (const wchar_t *p = menu->header.data; p < hint - 3; p++) cells += MAX(0, wcwidth(*p));
        desired = MAX(desired, cells + 2);
    } else desired = MAX(desired, tui_wide_width(menu->header.data) + 2);
    int w = MIN(available_width, MIN(120, desired));
    int h = MIN(available_height, MAX(3, (int)count + 2));
    int x = MAX(0, (term_width - w) / 2);
    int y = term_height > 1 ? 1 + (available_height - h) / 2 : 0;
    if (menu->anchor.active && term_height >= 7 && term_width >= 3) {
        const int top = 1, bottom = top + available_height;
        const int row = MAX(top, MIN(bottom - 1, menu->anchor.y));
        const int below = bottom - row - 1, above = row - top;
        x = MAX(1, MIN(term_width - w - 1, menu->anchor.x));
        if (h <= below) y = row + 1;
        else if (h <= above) y = row - h;
        else if (MAX(below, above) >= 3) {
            /* Keep the originating label visible; long menus can scroll. */
            h = MAX(below, above);
            y = below >= above ? row + 1 : row - h;
        } else y = MAX(top, MIN(bottom - h, row + 1));
    }
    if (count && menu->selected >= count) menu->selected = count - 1;
    if (menu->win && menu->x == x && menu->y == y && menu->w == w && menu->h == h) return;
    if (menu->win) delwin(menu->win);
    menu->x = x; menu->y = y; menu->w = w; menu->h = h;
    menu->win = newwin(h, w, y, x);
    if (tui.pad_win) touchwin(tui.pad_win);
}

unsigned tui_menu_count(const struct tui_menu *menu) {
    unsigned count = menu->n_items;
    while (count && !menu->items[count - 1].wstr.len) count--;
    return count;
}

struct tui_menu *tui_menu_create(unsigned int n_items) {
    static uint64_t token;
    struct tui_menu *menu = xzalloc(sizeof(*menu) + (sizeof(*menu->items) * n_items));
    menu->n_items = n_items;
    menu->token = ++token;

    return menu;
}

void tui_menu_free(struct tui_menu *menu) {
    for (unsigned int i = 0; i < menu->n_items; i++) {
        wstring_free(&menu->items[i].wstr);
    }
    wstring_free(&menu->header);
    wstring_free(&menu->hint);
    wstring_free(&menu->details);
    if (menu->win) delwin(menu->win);
    free(menu);
}

bool tui_menu_change_focus(struct tui_menu *const menu, int direction) {
    bool change = false;
    unsigned count = tui_menu_count(menu);
    if (!count) return false;
    if (direction < 0) {
        if (menu->selected > 0) {
            menu->selected -= 1;
            change = true;
        } else if (config.wraparound) {
            menu->selected = count - 1;
            change = true;
        }
    } else {
        if (menu->selected < count - 1) {
            menu->selected += 1;
            change = true;
        } else if (config.wraparound) {
            menu->selected = 0;
            change = true;
        }
    }

    return change;
}

bool tui_menu_page(struct tui_menu *menu, int direction) {
    unsigned count = tui_menu_count(menu); if (!count) return false;
    unsigned page = MAX(1, menu->h - 2), old = menu->selected;
    menu->selected = direction < 0 ? (old > page ? old - page : 0) : MIN(count - 1, old + page);
    return menu->selected != old;
}

unsigned tui_menu_first_visible(const struct tui_menu *const menu) {
    const unsigned visible = menu->h > 2 ? (unsigned)(menu->h - 2) : 0;
    return visible && menu->selected >= visible ? menu->selected - visible + 1 : 0;
}

void tui_menu_draw(const struct tui_menu *const menu) {
    TRACE("tui_draw_menu: %dx%d at %dx%d", menu->w, menu->h, menu->x, menu->y);
    WINDOW *win = menu->win;
    if (!win) return;

    werase(win);

    /* box */
    wmove(win, 0, 0);
    waddwstr(win, config.borders.tl);
    for (int x = 1; x < menu->w - 1; x++) {
        waddwstr(win, config.borders.ts);
    }
    waddwstr(win, config.borders.tr);

    wmove(win, menu->h - 1, 0);
    waddwstr(win, config.borders.bl);
    for (int x = 1; x < menu->w - 1; x++) {
        waddwstr(win, config.borders.bs);
    }
    waddwstr(win, config.borders.br);

    for (int y = 1; y < menu->h - 1; y++) {
        wmove(win, y, 0);
        waddwstr(win, config.borders.ls);
        wmove(win, y, menu->w - 1);
        waddwstr(win, config.borders.rs);
    }

    const wchar_t *hint = tui_menu_hint(menu);
    if (hint && !menu->hint.len) {
        size_t length = hint - menu->header.data - 3;
        wchar_t *title = xmalloc((length + 1) * sizeof(*title));
        wmemcpy(title, menu->header.data, length); title[length] = 0;
        tui_write_wide(win, 0, 1, title, menu->w - 2);
        free(title);
    } else tui_write_wide(win, 0, 1, menu->header.data, menu->w - 2);
    const unsigned int visible = menu->h > 2 ? (unsigned int)(menu->h - 2) : 0;
    const unsigned int first = tui_menu_first_visible(menu);
    for (unsigned int row = 0; row < visible && first + row < tui_menu_count(menu); row++) {
        unsigned int i = first + row;
        if (!menu->readonly && i == menu->selected) {
            wattron(win, A_BOLD | A_REVERSE);
            mvwhline(win, 1 + row, 1, ' ', MAX(0, menu->w - 2));
        }
        tui_write_text(win, 1 + row, 1, !menu->readonly && i == menu->selected ? "> " : "  ", menu->w - 2);
        tui_write_wide(win, 1 + row, 3, menu->items[i].wstr.data, menu->w - 4);
        wattroff(win, A_BOLD | A_REVERSE);
    }

    unsigned count = tui_menu_count(menu);
    if (visible && count > visible && menu->w >= 8) {
        const char *up = first ? MB_CUR_MAX > 1 ? "↑" : "^" : " ",
            *down = first + visible < count ? MB_CUR_MAX > 1 ? "↓" : "v" : " ";
        char position[96];
        if (menu->readonly) snprintf(position, sizeof(position), " %s %u-%u/%u %s ", up, first + 1, MIN(count, first + visible), count, down);
        else snprintf(position, sizeof(position), " %s %u/%u %s ", up, menu->selected + 1, count, down);
        wattron(win, A_DIM);
        tui_write_text(win, menu->h - 1, MAX(1, menu->w - 1 - tui_text_width(position)), position, menu->w - 2);
        wattroff(win, A_DIM);
    }

    wnoutrefresh(win);
}

void tui_menu_wrap(struct tui_menu *menu, const wchar_t *text, unsigned *count, int columns) {
    columns = MAX(1, columns);
    while (text && *text && *count < menu->n_items) {
        unsigned length = 0; int cells = 0;
        while (text[length] && text[length] != L'\n') {
            int width = MAX(0, wcwidth(text[length]));
            if (cells + width > columns) break;
            cells += width; length++;
        }
        if (!length && *text != L'\n') length = 1;
        wstring_printf(&menu->items[(*count)++].wstr, L"%.*ls", (int)length, text);
        text += length;
        if (*text == L'\n') text++;
    }
}
