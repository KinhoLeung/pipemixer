#include <assert.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "config.h"
#include "i18n.h"
#include "tui/menu.h"
#include "tui/text.h"

struct tui tui;
struct pipemixer_config config = {
    .borders = {.tl = L"┌", .tr = L"┐", .bl = L"└", .br = L"┘", .ts = L"─", .bs = L"─", .ls = L"│", .rs = L"│"},
};

static attr_t attributes(WINDOW *win, int y, int x, wchar_t *value) {
    cchar_t cell; wchar_t chars[CCHARW_MAX]; attr_t attrs; short pair;
    assert(mvwin_wch(win, y, x, &cell) == OK);
    assert(getcchar(&cell, chars, &attrs, &pair, NULL) == OK);
    *value = chars[0]; return attrs;
}

int main(void) {
    assert(setlocale(LC_CTYPE, "C.UTF-8") || setlocale(LC_CTYPE, "en_US.UTF-8"));
    FILE *input = tmpfile(), *output = tmpfile();
    SCREEN *screen = newterm("xterm", output, input); assert(screen);
    struct tui_menu *menu = tui_menu_create(6);
    wstring_printf(&menu->header, L"中文场景 | Enter: load Esc: back");
    wstring_printf(&menu->items[0].wstr, L"保存当前场景");
    wstring_printf(&menu->items[1].wstr, L"加载中文场景");
    assert(tui_menu_count(menu) == 2); // Unused trailing rows cannot receive focus.
    tui_menu_resize(menu, 100, 24);
    assert(menu->win && menu->w < 100 && menu->h < 20 && menu->x > 1 && menu->y > 1);
    assert(tui_menu_change_focus(menu, 1));
    assert(!tui_menu_change_focus(menu, 1));
    tui_menu_draw(menu);
    wchar_t value;
    attr_t selected = attributes(menu->win, 2, 1, &value);
    assert(value == L'>' && (selected & A_REVERSE));
    attributes(menu->win, 2, menu->w - 1, &value); assert(value == L'│');
    const int sizes[][2] = {{8,24},{7,20},{4,12},{1,1},{30,160},{24,100}};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        int rows = sizes[i][0], columns = sizes[i][1];
        assert(resize_term(rows, columns) == OK);
        tui_menu_resize(menu, columns, rows);
        assert(menu->win && menu->x >= 0 && menu->y >= 0);
        assert(menu->x + menu->w <= columns && menu->y + menu->h <= rows);
        assert(menu->selected == 1);
        tui_menu_draw(menu);
    }
    menu->anchor = (struct tui_menu_anchor){.active = true, .x = 2, .y = 3};
    tui_menu_resize(menu, 100, 24);
    assert(menu->x == 2 && menu->y == 4); // Below the originating label.
    menu->anchor.y = 18;
    tui_menu_resize(menu, 100, 24);
    assert(menu->y + menu->h == 18); // Bottom edge opens upward.
    menu->anchor.x = 99;
    tui_menu_resize(menu, 100, 24);
    assert(menu->x + menu->w == 99); // Keep a margin at the right edge.
    struct tui_menu *long_menu = tui_menu_create(30);
    for (unsigned i = 0; i < long_menu->n_items; i++) wstring_printf(&long_menu->items[i].wstr, L"项目 %u", i);
    long_menu->anchor = (struct tui_menu_anchor){.active = true, .x = 2, .y = 10};
    tui_menu_resize(long_menu, 100, 24);
    assert(long_menu->y == 11 && long_menu->h == 10);
    long_menu->selected = 29;
    tui_menu_draw(long_menu);
    assert(tui_menu_first_visible(long_menu) + long_menu->h - 2 == 30);
    attributes(long_menu->win, long_menu->h - 2, 1, &value); assert(value == L'>');
    bool arrow = false;
    for (int x = 1; x < long_menu->w - 1; x++) {
        attributes(long_menu->win, long_menu->h - 1, x, &value); arrow |= value == L'↑';
    }
    assert(arrow);
    assert(tui_menu_page(long_menu, -1) && long_menu->selected == 21);
    assert(tui_menu_page(long_menu, 1) && long_menu->selected == 29);
    assert(!tui_menu_page(long_menu, 1));
    long_menu->selected = 0; tui_menu_draw(long_menu); arrow = false;
    for (int x = 1; x < long_menu->w - 1; x++) {
        attributes(long_menu->win, long_menu->h - 1, x, &value); arrow |= value == L'↓';
    }
    assert(arrow); long_menu->selected = 29;
    const int narrow[][2] = {{30,1},{24,2},{7,20},{8,24},{1,1},{24,100}};
    for (unsigned i = 0; i < sizeof(narrow) / sizeof(narrow[0]); i++) {
        int rows = narrow[i][0], columns = narrow[i][1];
        assert(resize_term(rows, columns) == OK);
        tui_menu_resize(long_menu, columns, rows);
        assert(long_menu->win && long_menu->x + long_menu->w <= columns);
        assert(long_menu->y + long_menu->h <= rows && long_menu->selected == 29);
        tui_menu_draw(long_menu);
    }
    for (enum tui_sidebar_view state = TUI_SIDEBAR_NONE; state <= TUI_SIDEBAR_DETAILS; state++) {
        tui.sidebar = state;
        const int columns[] = {160,100,80,79,40,20,1,100};
        for (unsigned i = 0; i < sizeof(columns) / sizeof(columns[0]); i++) {
            assert(resize_term(24, columns[i]) == OK);
            tui_menu_resize(long_menu, columns[i], 24);
            assert(long_menu->win && long_menu->x + long_menu->w <= tui_body_width(columns[i], state));
            assert(long_menu->selected == 29);
            tui_menu_draw(long_menu);
        }
    }
    tui_menu_free(long_menu);
    tui_menu_free(menu); endwin(); delscreen(screen); fclose(input); fclose(output);
    puts("PASS centered/anchored menus, edge avoidance, long-list scrolling, CJK cells and extreme resize recovery");
}
