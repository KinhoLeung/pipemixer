#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "i18n.h"
#include "macros.h"
#include "pw/managed.h"
#include "pw/device.h"
#include "pw/node.h"
#include "tui/help.h"
#include "tui/inspect.h"
#include "tui/notices.h"
#include "tui/monitors.h"
#include "tui/number.h"
#include "tui/input.h"
#include "tui/object-info.h"
#include "labels.h"
#include "tui/routing.h"
#include "tui/status.h"
#include "tui/text.h"
#include "utils.h"

static struct tui_menu *sidebar;
static struct wstring side_snapshot, last_side;
static int side_width;
static bool side_chinese;
static char side_key[256];
static unsigned side_selected;

static const char *notice_action(void) {
    return tr(tui_input_active() || tui_number_active() || routing_is_searching() || map_get(&config.binds, KEY_DC)
        ? "Acknowledge notice" : "[Del] Acknowledge");
}

static void line(struct wstring *text, const char *label, const char *value) {
    wstring_appendsz(text, tr(label)); wstring_appendsz(text, ": ");
    wstring_appendsz(text, value ?: "-"); wstring_appendwc(text, L'\n');
}

static void selected_text(struct wstring *text) {
    wstring_clear(text);
    if (tui_input_active() || tui_number_active() || (tui.menu_active && tui.menu)) {
        struct tui_menu *menu = tui_input_active() ? tui_input_menu() : tui_number_active() ? tui_number_menu() : tui.menu;
        wstring_appendwsz(text, menu->header.data ?: L""); wstring_appendwc(text, L'\n');
        if (menu->details.len) { wstring_appendwsz(text, menu->details.data); wstring_appendwc(text, L'\n'); }
        if (menu->selected < tui_menu_count(menu)) {
            wstring_appendsz(text, tr("Selected item")); wstring_appendwc(text, L'\n');
            wstring_appendwsz(text, menu->items[menu->selected].wstr.data); wstring_appendwc(text, L'\n');
        }
        return;
    }
    if (tui.routing_active) {
        uint32_t output = routing_selected_node(false), input = routing_selected_node(true);
        line(text, "Source", graph_node_name(output)); line(text, "Target", graph_node_name(input));
        const struct graph_node *source_node = graph_node_find(output), *target_node = graph_node_find(input);
        if (source_node && streq(dict_get(&source_node->props, "pipemixer.kind"), "bus"))
            tui_object_info(text, "bus", dict_get(&source_node->props, "pipemixer.group"));
        if (target_node && streq(dict_get(&target_node->props, "pipemixer.kind"), "bus"))
            tui_object_info(text, "bus", dict_get(&target_node->props, "pipemixer.group"));
        uint32_t out, in;
        if (routing_selected(&out, &in)) {
            const struct graph_port *o = graph_port_find(out), *i = graph_port_find(in);
            line(text, "Output port", o ? dict_get(&o->props, PW_KEY_PORT_NAME) : NULL);
            line(text, "Input port", i ? dict_get(&i->props, PW_KEY_PORT_NAME) : NULL);
            const struct graph_link *link = graph_link_between(out, in);
            line(text, "Connection", tr(!link ? "Disconnected" : link->info->state == PW_LINK_STATE_ERROR
                 ? "Error" : link->info->state >= PW_LINK_STATE_PAUSED ? "Connected" : "negotiating"));
            if (link && link->info->error) line(text, "Error", link->info->error);
            routing_rule_details(text);
        }
        return;
    }
    const struct tui_tab_item *item = tui.tabs[tui.tab_index].focused;
    if (!item) { wstring_appendsz(text, tr("No selected item")); return; }
    const wchar_t *info = item->type == TUI_TAB_ITEM_TYPE_NODE ? item->as.node.info.data : item->as.device.info.data;
    wstring_appendwsz(text, info ?: L""); wstring_appendwc(text, L'\n');
    if (item->type == TUI_TAB_ITEM_TYPE_DEVICE) {
        wstring_printf(text, L"ID: %u\n", device_id(item->as.device.dev));
        line(text, "Serial", device_serial(item->as.device.dev));
        if (item->as.device.active_profile) {
            wstring_appendsz(text, tr("Profile")); wstring_appendwc(text, L'\n');
            wstring_appendwsz(text, item->as.device.active_profile->description.data ?: L"");
            wstring_appendwc(text, L'\n');
        }
    } else {
        const struct tui_tab_item_node_data *data = &item->as.node;
        const struct dict *props = node_properties(data->node);
        line(text, "Name", dict_get(props, PW_KEY_NODE_NAME));
        if (streq(dict_get(props, "pipemixer.kind"), "bus")) {
            tui_object_info(text, "bus", dict_get(props, "pipemixer.group")); wstring_appendwc(text, L'\n');
        }
        wstring_printf(text, L"ID: %u\n", data->id);
        line(text, "Serial", dict_get(props, PW_KEY_OBJECT_SERIAL));
        line(text, "Media class", dict_get(props, PW_KEY_MEDIA_CLASS));
        if (data->is_default) line(text, "Default", tr("yes"));
        line(text, "Mute", tr(data->muted ? "on" : "off"));
        if (monitor_ui_is_solo(graph_node_name(data->id))) line(text, "Solo", tr("on"));
        const struct graph_node *live = graph_node_find(data->id);
        const struct graph_control *wet = live ? graph_control_find(live, "wet:Mult") : NULL;
        const struct graph_control *dry = live ? graph_control_find(live, "dry:Mult") : NULL;
        if (wet && dry && wet->has_value && dry->has_value)
            line(text, "Bypass", tr(wet->value == 0 && dry->value == 1 ? "on" : "off"));
        for (unsigned i = 0; i < data->n_channels; i++)
            wstring_printf(text, L"%s: %.1f%%\n", data->channels[i].name, data->channels[i].volume * 100);
        if (data->active_route) {
            wstring_appendsz(text, tr("Route")); wstring_appendwc(text, L'\n');
            wstring_appendwsz(text, data->active_route->description.data ?: L""); wstring_appendwc(text, L'\n');
        }
    }
    line(text, "Global status", tui_status_text());
}

static void fill(struct tui_menu **menu, const struct wstring *text, int width) {
    unsigned selected = *menu ? (*menu)->selected : 0;
    if (*menu) tui_menu_free(*menu);
    *menu = tui_menu_create(MAX(256, MIN(4096, text->len + 1)));
    const char *title = tui.sidebar == TUI_SIDEBAR_HELP ? "Help | PgUp/PgDn"
        : tui.sidebar == TUI_SIDEBAR_NOTICES ? "Notification history | PgUp/PgDn" : "Details | PgUp/PgDn";
    wstring_printf(&(*menu)->header, L"%s", tr(title));
    unsigned count = 0;
    tui_menu_wrap(*menu, text->data, &count, MAX(1, width - 4));
    (*menu)->n_items = count;
    (*menu)->selected = MIN(selected, count ? count - 1 : 0);
    (*menu)->readonly = true;
}

static void toggle(enum tui_sidebar_view view) {
    tui.sidebar = tui.sidebar == view ? TUI_SIDEBAR_NONE : view;
    side_selected = 0; side_key[0] = 0;
    if (sidebar) { tui_menu_free(sidebar); sidebar = NULL; }
    wstring_clear(&last_side);
    tui_relayout();
    if (tui.sidebar != TUI_SIDEBAR_NONE && tui_content_width() == tui.term_width)
        tui_notice(tr("Sidebar enabled; widen the terminal to at least 80 columns"));
}

void tui_bind_show_help(union tui_bind_data data) { toggle(TUI_SIDEBAR_HELP); }
void tui_bind_show_notices(union tui_bind_data data) { toggle(TUI_SIDEBAR_NOTICES); }
void tui_bind_show_details(union tui_bind_data data) { toggle(TUI_SIDEBAR_DETAILS); }

static void selected_key(char *key, size_t size) {
    if (tui_number_active() || (tui.menu_active && tui.menu)) {
        const struct tui_menu *menu = tui_number_active() ? tui_number_menu() : tui.menu;
        snprintf(key, size, "menu:%llu:%u", (unsigned long long)menu->token, menu->selected);
    } else if (tui.routing_active) {
        uint32_t out = PW_ID_ANY, in = PW_ID_ANY;
        routing_selected(&out, &in);
        const struct graph_port *o = graph_port_find(out), *i = graph_port_find(in);
        snprintf(key, size, "routing:%u:%u:%u:%u:%s:%s", routing_selected_node(false), routing_selected_node(true), out, in,
            o ? dict_get(&o->props, PW_KEY_OBJECT_SERIAL) ?: "" : "",
            i ? dict_get(&i->props, PW_KEY_OBJECT_SERIAL) ?: "" : "");
    } else {
        const struct tui_tab_item *item = tui.tabs[tui.tab_index].focused;
        const char *serial = !item ? "" : item->type == TUI_TAB_ITEM_TYPE_DEVICE
            ? device_serial(item->as.device.dev) : node_meter_target(item->as.node.node);
        snprintf(key, size, "tab:%d:%s", tui.tab_index, serial ?: "");
    }
}

static void sidebar_scroll(int amount) {
    if (!sidebar || !sidebar->n_items) return;
    unsigned visible = MAX(1, sidebar->h - 2);
    int first = tui_menu_first_visible(sidebar);
    int last = MAX(0, (int)sidebar->n_items - (int)visible);
    first = MAX(0, MIN(last, first + amount));
    sidebar->selected = first ? first + visible - 1 : 0;
    side_selected = sidebar->selected;
}

bool tui_inspect_sidebar_key(wint_t key) {
    if (!sidebar || tui_content_width() == tui.term_width
        || tui_number_active() || map_get(&config.binds, key)) return false;
    if (key == KEY_DC && tui.sidebar == TUI_SIDEBAR_NOTICES && !routing_is_searching()) {
        tui_notices_acknowledge(); return true;
    }
    if (key != KEY_PPAGE && key != KEY_NPAGE) return false;
    sidebar_scroll((key == KEY_PPAGE ? -1 : 1) * MAX(1, sidebar->h - 2));
    return true;
}

bool tui_inspect_sidebar_mouse(const MEVENT *event) {
    if (!sidebar || tui_content_width() == tui.term_width || event->x < sidebar->x
        || event->y < sidebar->y || event->y >= sidebar->y + sidebar->h) return false;
    if (event->bstate & BUTTON4_PRESSED) sidebar_scroll(-3);
    else if (event->bstate & BUTTON5_PRESSED) sidebar_scroll(3);
    else if (tui.sidebar == TUI_SIDEBAR_NOTICES && (event->bstate & BUTTON1_PRESSED)
        && tui_menu_first_visible(sidebar) == 0 && event->y == sidebar->y + 1
        && event->x > sidebar->x && event->x < sidebar->x + sidebar->w - 1)
        tui_notices_acknowledge();
    return true;
}

void tui_inspect_sidebar(void) {
    if (tui_content_width() == tui.term_width) {
        if (sidebar) { side_selected = sidebar->selected; tui_menu_free(sidebar); sidebar = NULL; wstring_clear(&last_side); }
        return;
    }
    char key[sizeof(side_key)];
    if (tui.sidebar == TUI_SIDEBAR_NOTICES) snprintf(key, sizeof(key), "notices");
    else selected_key(key, sizeof(key));
    if (!streq(key, side_key)) {
        side_selected = 0;
        if (sidebar) sidebar->selected = 0;
        snprintf(side_key, sizeof(side_key), "%s", key);
    }
    if (tui.sidebar == TUI_SIDEBAR_HELP) tui_help_format(&side_snapshot);
    else if (tui.sidebar == TUI_SIDEBAR_NOTICES) {
        tui_notices_format(&side_snapshot);
        struct wstring history = {0};
        wstring_appendsz(&history, notice_action());
        wstring_appendwc(&history, L'\n');
        wstring_appendwsz(&history, side_snapshot.data ?: L"");
        wstring_clear(&side_snapshot); wstring_appendwsz(&side_snapshot, history.data);
        wstring_free(&history);
    } else selected_text(&side_snapshot);
    int x = tui_content_width() + 1, width = tui.term_width - x;
    bool chinese = i18n_is_chinese();
    if (!sidebar || width != side_width || chinese != side_chinese
        || wcscmp(side_snapshot.data ?: L"", last_side.data ?: L"")) {
        fill(&sidebar, &side_snapshot, width);
        sidebar->selected = MIN(side_selected, sidebar->n_items ? sidebar->n_items - 1 : 0);
        wstring_clear(&last_side); wstring_appendwsz(&last_side, side_snapshot.data ?: L"");
        side_width = width; side_chinese = chinese;
    }
    if (!sidebar->win) sidebar->win = newwin(tui_content_height(), width, 1, x);
    else { wresize(sidebar->win, tui_content_height(), width); mvwin(sidebar->win, 1, x); }
    sidebar->x = x; sidebar->y = 1; sidebar->w = width; sidebar->h = tui_content_height();
    tui_menu_draw(sidebar);
    if (tui.sidebar == TUI_SIDEBAR_NOTICES && tui_menu_first_visible(sidebar) == 0) {
        wattron(sidebar->win, A_BOLD | A_REVERSE);
        tui_write_text(sidebar->win, 1, 3, notice_action(), sidebar->w - 4);
        wattroff(sidebar->win, A_BOLD | A_REVERSE);
        wnoutrefresh(sidebar->win);
    }
}

void tui_inspect_cleanup(void) {
    if (sidebar) tui_menu_free(sidebar);
    sidebar = NULL;
    wstring_free(&side_snapshot); wstring_free(&last_side);
    side_key[0] = 0; side_selected = 0; tui.sidebar = TUI_SIDEBAR_NONE;
}
