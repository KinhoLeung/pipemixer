#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "config.h"
#include "macros.h"
#include "tui/help.h"
#include "tui/text.h"
#include "tui/status.h"
#include "tui/number.h"
#include "tui/input.h"
#include "tui/object-info.h"
#include "utils.h"

static WINDOW *footer;

static void key_label(uint32_t key, char *out, size_t size) {
    const struct { uint32_t key; const char *label; } names[] = {
        {KEY_UP, "Up"}, {KEY_DOWN, "Down"}, {KEY_LEFT, "Left"},
        {KEY_RIGHT, "Right"}, {'\n', "Enter"}, {'\t', "Tab"},
        {KEY_BTAB, "Shift+Tab"}, {' ', "Space"}, {27, "Esc"},
        {KEY_BACKSPACE, "Backspace"}, {127, "Backspace"}, {8, "Backspace"},
    };
    for (unsigned i = 0; i < SIZEOF_ARRAY(names); i++) {
        if (key == names[i].key) { snprintf(out, size, "%s", names[i].label); return; }
    }
    if (key >= KEY_F(1) && key <= KEY_F(12)) snprintf(out, size, "F%u", key - KEY_F(0));
    else snprintf(out, size, "%s", key_name_from_key_code(key));
}

static int key_order(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

const char *tui_bind_keys(tui_bind_func_t function, int value) {
    static char buffers[8][512];
    static unsigned next;
    char *out = buffers[next++ % SIZEOF_ARRAY(buffers)];
    uint32_t keys[128];
    unsigned count = 0;
    struct map_iter_state state = {0};
    struct tui_bind *bind;
    while ((bind = map_iter_next(&config.binds, &state))) {
        if (bind->func == function && bind->data.index == value && count < SIZEOF_ARRAY(keys))
            keys[count++] = state.entry->key;
    }
    qsort(keys, count, sizeof(keys[0]), key_order);
    out[0] = 0;
    for (unsigned i = 0; i < count; i++) {
        char label[32]; key_label(keys[i], label, sizeof(label));
        bool duplicate = false;
        for (const char *p = out; *p;) { const char *end = strchr(p, '/'); size_t n = end ? (size_t)(end - p) : strlen(p); if (n == strlen(label) && !strncmp(p, label, n)) duplicate = true; if (!end) break; p = end + 1; }
        if (duplicate) continue;
        size_t length = strlen(out);
        if (length + strlen(label) + 2 >= sizeof(buffers[0])) break;
        snprintf(out + length, sizeof(buffers[0]) - length, "%s%s", *out ? "/" : "", label);
    }
    return count ? out : tr("unbound");
}

static const char *bind_description(const struct tui_bind *bind) {
    tui_bind_func_t f = bind->func;
    if (f == tui_bind_change_focus) return tr(bind->data.direction == UP ? "Move focus up" : "Move focus down");
    if (f == tui_bind_parameter_adjust) return tr(bind->data.index < 0 ? (bind->data.index == -1000 ? "Decrease parameter (coarse)" : "Decrease parameter (fine)") : (bind->data.index == 1000 ? "Increase parameter (coarse)" : "Increase parameter (fine)"));
    if (f == tui_bind_change_volume) return tr(bind->data.direction == UP ? "Increase volume" : "Decrease volume");
    if (f == tui_bind_change_tab) return tr(bind->data.direction == UP ? "Next tab" : "Previous tab");
    const struct { tui_bind_func_t function; const char *description; } actions[] = {
        {tui_bind_focus_first, "First item"}, {tui_bind_focus_last, "Last item"},
        {tui_bind_change_mute, "Mute control"}, {tui_bind_change_channel_lock, "Channel linking"},
        {tui_bind_set_volume, "Set volume"}, {tui_bind_set_tab, "Select tab"},
        {tui_bind_set_tab_index, "Select tab"}, {tui_bind_set_default, "Set default device"},
        {tui_bind_select_route, "Select device route"}, {tui_bind_select_target, "Select stream target"},
        {tui_bind_select_profile, "Select card profile"}, {tui_bind_toggle_routing, "Routing matrix"},
        {tui_bind_toggle_language, "Switch language"}, {tui_bind_show_help, "Help"},
        {tui_bind_manage_audio, "Buses and sends"}, {tui_bind_manage_effects, "Effects"},
        {tui_bind_manage_scenes, "Scenes"}, {tui_bind_manage_routing_rules, "Automatic routing"},
        {tui_bind_save_routing_batch, "Save batch routing rule"}, {tui_bind_manage_monitors, "Monitors"},
        {tui_bind_monitor_solo, "Solo selected source"}, {tui_bind_monitor_listen, "Listen to selected source"},
        {tui_bind_monitor_clear_solo, "Clear all Solo sources"}, {tui_bind_diagnostics, "Diagnostics"},
        {tui_bind_manage_recording, "History and multitrack recording"},
        {tui_bind_manage_automation, "Automation and external control"},
        {tui_bind_manage_maintenance, "Configuration and maintenance"},
        {tui_bind_confirm_selection, "Confirm selection"}, {tui_bind_cancel_selection, "Cancel selection"},
        {tui_bind_parameter_reset, "Reset parameter"},
        {tui_bind_show_notices, "Notification history"}, {tui_bind_show_details, "Toggle details sidebar"},
        {tui_bind_edit_display_name, "Edit display name"}, {tui_bind_edit_note, "Edit note"},
        {tui_bind_quit_or_cancel_selection, "Back or cancel"}, {tui_bind_quit, "Quit TUI"},
    };
    for (unsigned i = 0; i < SIZEOF_ARRAY(actions); i++)
        if (f == actions[i].function) return tr(actions[i].description);
    return tr("Configured action");
}

void tui_menu_controls(struct tui_menu *menu, const char *action, const char *extras) {
    wstring_clear(&menu->hint);
    wstring_printf(&menu->hint, trw(L"%s: select | %s: %s | %s: back"),
        tui_bind_keys(tui_bind_change_focus, DOWN), tui_bind_keys(tui_bind_confirm_selection, NOTHING),
        tr(action), tui_bind_keys(tui_bind_quit_or_cancel_selection, NOTHING));
    if (extras && *extras) { wstring_appendwsz(&menu->hint, L" | "); wstring_appendsz(&menu->hint, tr(extras)); }
}

static void add_wide(struct wstring *text, const wchar_t *line) {
    if (!line || !*line) return;
    wstring_appendwsz(text, line);
    wstring_appendwc(text, L'\n');
}

static void add_text(struct wstring *text, const char *line) {
    wstring_appendsz(text, line);
    wstring_appendwc(text, L'\n');
}

void tui_help_format(struct wstring *text) {
    wstring_clear(text);
    add_text(text, tr("On this page"));
    struct tui_menu *current = tui_input_active() ? tui_input_menu() : tui_number_active() ? tui_number_menu() : tui.menu_active ? tui.menu : NULL;
    if (current) {
        add_wide(text, current->header.data);
        add_wide(text, current->details.data);
        add_wide(text, tui_menu_hint(current));
        if (current->selected < tui_menu_count(current)) {
            add_text(text, tr("Selected item"));
            add_wide(text, current->items[current->selected].wstr.data);
        }
        if (tui_input_active()) {
            add_text(text, tr("Printable keys enter text, including keys used by other tools."));
            add_text(text, tr("Home/End or Ctrl+A/Ctrl+E: first/last character; Backspace/Del: delete"));
        } else {
            add_text(text, tr("Use the configured focus keys to select an item; confirm or go back."));
            add_text(text, tr("Long lists show position and scroll arrows; PageUp/PageDown pages the menu when the sidebar is hidden."));
        }
    } else if (tui.routing_active) {
        const char *lines[] = {
            "[ ]: selected intersection  M/: device monitor ports",
            "Endpoint lines show port IDs and connection counts; details show full names.",
            "hjkl / arrows: move between ports", "Enter / Space: connect or disconnect",
            "v: grouping  f: filter  /: search", "z / Z: fold output / input group",
            "x / X: mark output / input port", "n / N: mark output / input node",
            "c / d: connect / disconnect marked ports", "u: clear marks  Esc: cancel batch or return",
        };
        for (unsigned i = 0; i < SIZEOF_ARRAY(lines); i++) add_text(text, tr(lines[i]));
    } else {
        add_text(text, tr("Select a device or stream, then adjust its volume or open a tool."));
        struct tui_tab_item *item = tui.tabs[tui.tab_index].focused;
        if (item) {
            add_text(text, tr("Selected item"));
            add_wide(text, item->type == TUI_TAB_ITEM_TYPE_NODE ? item->as.node.info.data : item->as.device.info.data);
        }
    }
    char kind[6], name[49];
    if (tui_object_context(kind, name)) {
        add_text(text, tr("Object names and notes"));
        tui_object_info(text, kind, name); wstring_appendwc(text, L'\n');
        wstring_printf(text, trw(L"%s: edit display name | %s: edit note\n"),
            tui_bind_keys(tui_bind_edit_display_name, NOTHING), tui_bind_keys(tui_bind_edit_note, NOTHING));
        add_text(text, tr("Display names do not change connection or command identifiers."));
    }
    add_text(text, tr("Sidebar controls"));
    add_text(text, tr("PageUp/PageDown or the wheel over the sidebar: scroll"));
    add_text(text, tr("Use the panel's shortcut again to close it; another shortcut switches panels."));
    add_text(text, tr("Main-view keys still operate the list or menu."));
    add_text(text, tr("Notification sidebar: Del or [Del] Acknowledge clears the current notice; history stays."));
    add_text(text, tr("Global status")); add_text(text, tui_status_text());
    add_text(text, tr("Configured shortcuts (main view)"));
    struct map_iter_state state = {0}; struct tui_bind *bind;
    struct { uint32_t key; struct tui_bind *bind; } entries[256]; unsigned n = 0;
    while ((bind = map_iter_next(&config.binds, &state)) && n < SIZEOF_ARRAY(entries)) {
        entries[n].key = state.entry->key; entries[n++].bind = bind;
    }
    /* Stable order also makes user overrides easy to compare. */
    for (unsigned i = 1; i < n; i++) {
        unsigned j = i;
        while (j && entries[j].key < entries[j - 1].key) {
            __typeof__(entries[0]) temp = entries[j]; entries[j] = entries[j - 1]; entries[j - 1] = temp; j--;
        }
    }
    for (unsigned i = 0; i < n; i++) {
        char key[32], row[256]; key_label(entries[i].key, key, sizeof(key));
        struct tui_bind *b = entries[i].bind;
        if (b->func == tui_bind_set_tab_index)
            snprintf(row, sizeof(row), "%s  %s %d", key, bind_description(b), b->data.index + 1);
        else if (b->func == tui_bind_set_volume)
            snprintf(row, sizeof(row), "%s  %s %.0f%%", key, bind_description(b), b->data.volume * 100);
        else snprintf(row, sizeof(row), "%s  %s", key, bind_description(b));
        add_text(text, row);
    }
}

static const char *footer_keys(tui_bind_func_t function, int value, bool compact) {
    const char *keys = tui_bind_keys(function, value);
    if (!compact) return keys;
    static char buffers[8][512];
    static unsigned next;
    char *out = buffers[next++ % SIZEOF_ARRAY(buffers)];
    const char *end = strchr(keys, '/');
    size_t length = end ? (size_t)(end - keys) : strlen(keys);
    snprintf(out, sizeof(buffers[0]), "%.*s", (int)length, keys);
    return out;
}

static void footer_tools(char *text, size_t size, bool compact, int columns) {
    const struct { tui_bind_func_t function; const char *format; } tools[] = {
        {tui_bind_show_notices, compact ? "%s log" : "%s: history"},
        {tui_bind_show_details, compact ? "%s info" : "%s: details"},
    };
    for (unsigned i = 0; i < SIZEOF_ARRAY(tools); i++) {
        const char *keys = tui_bind_keys(tools[i].function, NOTHING);
        if (streq(keys, tr("unbound"))) continue;
        char hint[768]; snprintf(hint, sizeof(hint), tr(tools[i].format), keys);
        if (columns > 0 && tui_text_width(text) + 3 + tui_text_width(hint) > columns) continue;
        size_t length = strlen(text);
        snprintf(text + length, size - length, " | %s", hint);
    }
}

static void footer_globals(char *text, size_t size, bool compact, bool tools) {
    char help_keys[512], language[768];
    snprintf(help_keys, sizeof(help_keys), "%s", tui_bind_keys(tui_bind_show_help, NOTHING));
    snprintf(language, sizeof(language), tr(compact ? "%s lang" : "%s: language"),
             tui_bind_keys(tui_bind_toggle_language, NOTHING));
    snprintf(text, size, "%s %s | %s", help_keys, tr("Help"), language);
    if (tools) footer_tools(text, size, compact, 0);
}

static void footer_main_context(char *context, size_t size, bool compact) {
    if (tui.routing_active)
        snprintf(context, size, "%s", tr("hjkl: move | Enter: link | /: search"));
    else if (tui.tabs[tui.tab_index].type == CARDS)
        snprintf(context, size, tr("%s/%s: select | %s: profile"),
            footer_keys(tui_bind_change_focus, UP, compact), footer_keys(tui_bind_change_focus, DOWN, compact),
            footer_keys(tui_bind_select_profile, NOTHING, compact));
    else snprintf(context, size, tr("%s/%s: select | %s/%s: volume | %s: mute"),
        footer_keys(tui_bind_change_focus, UP, compact), footer_keys(tui_bind_change_focus, DOWN, compact),
        footer_keys(tui_bind_change_volume, DOWN, compact), footer_keys(tui_bind_change_volume, UP, compact),
        footer_keys(tui_bind_change_mute, TOGGLE, compact));
}

void tui_footer_draw(void) {
    if (tui.term_height < 5) return;
    int y = tui.term_height - 3;
    if (!footer) footer = newwin(3, tui.term_width, y, 0);
    else { wresize(footer, 3, tui.term_width); mvwin(footer, y, 0); }
    if (!footer) return;
    werase(footer);
    char text[3072], context[1536], language[768], help_keys[512];
    int columns = tui.term_width - 1;
    snprintf(help_keys, sizeof(help_keys), "%s", tui_bind_keys(tui_bind_show_help, NOTHING));
    snprintf(language, sizeof(language), tr(tui.term_width < 40 ? "%s lang" : "%s: language"),
             tui_bind_keys(tui_bind_toggle_language, NOTHING));
    bool menu = tui_input_active() || tui_number_active() || (tui.menu_active && tui.menu);
    if (menu) {
        const struct tui_menu *current = tui_input_active() ? tui_input_menu() : tui_number_active() ? tui_number_menu() : tui.menu;
        const wchar_t *hint = current ? tui_menu_hint(current) : NULL;
        if (hint) snprintf(context, sizeof(context), "%ls", hint);
        else snprintf(context, sizeof(context), tr("%s: select | %s: confirm | %s: back"),
            tui_bind_keys(tui_bind_change_focus, DOWN), tui_bind_keys(tui_bind_confirm_selection, NOTHING),
            tui_bind_keys(tui_bind_quit_or_cancel_selection, NOTHING));
    } else footer_main_context(context, sizeof(context), false);
    if (menu) snprintf(text, sizeof(text), "%s %s | %s", help_keys, tr("Help"), language);
    else {
        footer_globals(text, sizeof(text), false, true);
        if (tui_text_width(text) + 3 + tui_text_width(context) > columns)
            footer_main_context(context, sizeof(context), true);
        if (tui_text_width(text) + 3 + tui_text_width(context) > columns)
            footer_globals(text, sizeof(text), true, true);
        if (tui_text_width(text) > columns) {
            footer_globals(text, sizeof(text), true, false);
            footer_tools(text, sizeof(text), true, columns);
        }
    }
    /* Do not clip a global hint just to make room for a separator. */
    if (tui_text_width(text) + 4 < tui.term_width) {
        size_t length = strlen(text);
        snprintf(text + length, sizeof(text) - length, " | %s", context);
    }
    if (menu) footer_tools(text, sizeof(text), false, columns);
    tui_write_text(footer, 1, 0, tui_status_text_width(tui.term_width - 1), tui.term_width - 1);
    tui_write_text(footer, 2, 0, text, tui.term_width - 1);
    wnoutrefresh(footer);
}

void tui_footer_cleanup(void) {
    if (footer) delwin(footer);
    footer = NULL;
}
