#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wctype.h>
#include "config.h"
#include "i18n.h"
#include "labels.h"
#include "macros.h"
#include "tui/input.h"
#include "tui/text.h"

static struct tui_menu *editor;
static wchar_t input[LABEL_NOTE_LIMIT + 1];
static char error[256];
static char title[64];
static char success_notice[128];
static size_t cursor, limit;
static bool replace;
static uint64_t origin_token;
static tui_input_apply_t apply;
static tui_input_details_t details;

bool tui_input_active(void) { return editor != NULL; }
struct tui_menu *tui_input_menu(void) { return editor; }
void tui_input_close(void) {
    if (editor) tui_menu_free(editor);
    editor = NULL; apply = NULL; details = NULL;
    if (tui.pad_win) touchwin(tui.pad_win);
}
void tui_input_open(const char *heading, const char *value, size_t maximum, tui_input_apply_t callback, tui_input_details_t provider) {
    tui_input_close();
    snprintf(success_notice,sizeof(success_notice),"%s","Object information saved");
    size_t n = mbstowcs(input, value, LABEL_NOTE_LIMIT + 1);
    if (n == (size_t)-1 || n > LABEL_NOTE_LIMIT) { tui_notice_error(tr("Use a UTF-8 terminal locale to edit this text")); return; }
    editor = tui_menu_create(3); input[n] = 0;
    cursor = n; limit = MIN(maximum, LABEL_NOTE_LIMIT); apply = callback; replace = true; error[0] = 0;
    origin_token = tui.menu_active && tui.menu ? tui.menu->token : 0;
    snprintf(title, sizeof(title), "%s", heading);
    wstring_appendsz(&editor->header, tr(title));
    details = provider;
    wstring_appendsz(&editor->hint, tr("Enter: save | Esc: cancel | Ctrl+U: clear | Left/Right: cursor"));
}
void tui_input_success_notice(const char *message){snprintf(success_notice,sizeof(success_notice),"%s",message?:"");}
static bool encode(char *text) {
    size_t n = wcstombs(NULL, input, 0);
    if (n == (size_t)-1 || n > limit) return false;
    wcstombs(text, input, LABEL_NOTE_LIMIT + 1);
    return labels_valid_text(text, limit);
}
static void confirm(void) {
    char text[LABEL_NOTE_LIMIT + 1];
    if (!encode(text)) { snprintf(error, sizeof(error), tr("Text must fit within %zu UTF-8 bytes"), limit); return; }
    int result = apply ? apply(text) : -ESTALE;
    if (result < 0) {
        snprintf(error, sizeof(error), "%s", result == -ESTALE ? tr("Selected object changed; reopen the editor") : strerror(-result));
        tui_notice_error(error); return;
    }
    tui_input_close();if(*success_notice)tui_notice(tr(success_notice));
}
bool tui_input_key(wint_t key, bool keycode) {
    if (!editor || (keycode && key == KEY_RESIZE)) return false;
    const struct tui_bind *bind = map_get(&config.binds, key);
    if (key == 27 || (keycode && bind && (bind->func == tui_bind_cancel_selection || bind->func == tui_bind_quit_or_cancel_selection))) {
        tui_input_close(); return true;
    }
    if (key == '\n' || key == '\r' || (keycode && (key == KEY_ENTER || (bind && bind->func == tui_bind_confirm_selection)))) { confirm(); return true; }
    if (keycode && bind && bind->func == tui_bind_quit) { tui_input_close(); bind->func(bind->data); return true; }
    if (keycode && bind && (bind->func == tui_bind_show_help || bind->func == tui_bind_show_details
        || bind->func == tui_bind_show_notices || bind->func == tui_bind_toggle_language)) return false;
    if (keycode && (key == KEY_NPAGE || key == KEY_PPAGE)) return false;
    size_t n = wcslen(input);
    if ((keycode && key == KEY_LEFT)) { if (cursor) cursor--; replace = false; }
    else if ((keycode && key == KEY_RIGHT)) { if (cursor < n) cursor++; replace = false; }
    else if ((keycode && key == KEY_HOME) || key == 1) { cursor = 0; replace = false; }
    else if ((keycode && key == KEY_END) || key == 5) { cursor = n; replace = false; }
    else if (key == 21) { input[0] = 0; cursor = 0; replace = false; }
    else if ((keycode && key == KEY_BACKSPACE) || key == 127 || key == 8) {
        if (replace) { input[0] = 0; cursor = 0; }
        else if (cursor) { memmove(input + cursor - 1, input + cursor, (n - cursor + 1) * sizeof(wchar_t)); cursor--; }
        replace = false;
    } else if (keycode && key == KEY_DC) {
        if (cursor < n) memmove(input + cursor, input + cursor + 1, (n - cursor) * sizeof(wchar_t));
        replace = false;
    } else if (!keycode && iswprint(key) && key >= 32) {
        wchar_t previous[LABEL_NOTE_LIMIT + 1]; wcscpy(previous, input); size_t old_cursor = cursor; bool old_replace = replace;
        if (replace) { input[0] = 0; n = cursor = 0; replace = false; }
        if (n < LABEL_NOTE_LIMIT) {
            memmove(input + cursor + 1, input + cursor, (n - cursor + 1) * sizeof(wchar_t)); input[cursor++] = key;
            char text[LABEL_NOTE_LIMIT + 1];
            if (!encode(text)) { wcscpy(input, previous); cursor = old_cursor; replace = old_replace; snprintf(error, sizeof(error), tr("Text must fit within %zu UTF-8 bytes"), limit); }
            else error[0] = 0;
        }
    }
    return true;
}
void tui_input_mouse(const MEVENT *event) { if (event->bstate & BUTTON3_PRESSED) tui_input_close(); }
void tui_input_format(void) {
    if (!editor) return;
    if (origin_token && (!tui.menu_active || !tui.menu || tui.menu->token != origin_token)) { tui_input_close(); return; }
    wstring_clear(&editor->header); wstring_appendsz(&editor->header, tr(title));
    wstring_clear(&editor->hint); wstring_appendsz(&editor->hint, tr("Enter: save | Esc: cancel | Ctrl+U: clear | Left/Right: cursor"));
    if (details) { wstring_clear(&editor->details); details(&editor->details); }
    wstring_clear(&editor->items[0].wstr); wstring_clear(&editor->items[1].wstr); wstring_clear(&editor->items[2].wstr);
    size_t first = 0; int cells = 0, columns = MAX(1, MIN(120, tui_content_width() - 2) - 4);
    for (size_t i = 0; i < cursor; i++) cells += MAX(0, wcwidth(input[i]));
    while (first < cursor && cells > columns - 2) cells -= MAX(0, wcwidth(input[first++]));
    for (size_t i = first; i < cursor; i++) wstring_appendwc(&editor->items[0].wstr, input[i]);
    wstring_appendwc(&editor->items[0].wstr, L'_');
    wstring_appendwsz(&editor->items[0].wstr, input + cursor);
    char text[LABEL_NOTE_LIMIT + 1] = {0}; encode(text);
    wstring_printf(&editor->items[1].wstr, trw(L"%zu/%zu UTF-8 bytes; empty clears this field"), strlen(text), limit);
    wstring_appendsz(&editor->items[2].wstr, *error ? error : tr("Printable keys enter text, including keys used by other tools."));
}
void tui_input_draw(void) {
    if (!editor) return;
    if (origin_token) editor->anchor = (struct tui_menu_anchor){.active = true, .x = tui.menu->x + 3,
        .y = tui.menu->y + 1 + tui.menu->selected - tui_menu_first_visible(tui.menu)};
    else tui_menu_attach(editor);
    tui_menu_resize(editor, tui.term_width, tui.term_height);
    tui_menu_draw(editor);
}
