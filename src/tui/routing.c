#include "i18n.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <wctype.h>

#include "tui/routing.h"
#include "tui/menu.h"
#include "tui/text.h"
#include "tui/tui.h"
#include "diagnostics.h"
#include "tui/routing-view.h"
#include "tui/routing-batch.h"
#include "pw/graph.h"
#include "route-rules.h"
#include "labels.h"
#include "xmalloc.h"
#include "utils.h"
#include "macros.h"

enum { ROUTING_DATA_ROW = 3, ROUTING_MIN_HEIGHT = 9 };

static struct {
    WINDOW *win;
    struct routing_axis outputs, inputs;
    struct routing_filter filter;
    struct routing_marks marked_outputs, marked_inputs;
    struct routing_batch batch;
    bool searching;
    char previous_filter[128];
    int height, width, left, columns, cell_width, visible_rows;
    struct { uint64_t time, output, input; int kind, x, y; } click;
    int pending;
    uint64_t pending_deadline;
    char monitor[128];
    uint32_t pending_output, pending_input;
    char message[256];
} routing = { .pending = -1 };

static struct {
    struct route_rule *rules;
    struct route_rule_pair *pairs;
    unsigned count, n_pairs;
    uint64_t tick;
    bool running, available;
} rule_cache;

static void clear_rule_cache(void) {
    route_rules_free(rule_cache.rules, rule_cache.count); free(rule_cache.pairs);
    memset(&rule_cache, 0, sizeof(rule_cache));
}
static bool update_rule_cache(void) {
    uint64_t now = diagnostics_now_ns();
    if (rule_cache.tick && now - rule_cache.tick < 1000000000ull) return false;
    clear_rule_cache(); rule_cache.tick = now;
    char error[256];
    int result = route_rules_load(&rule_cache.rules, &rule_cache.count, error, sizeof(error));
    if (!result) result = route_rules_pairs(rule_cache.rules, rule_cache.count, &rule_cache.pairs, &rule_cache.n_pairs);
    rule_cache.available = result >= 0; rule_cache.running = route_rules_running(); return true;
}
static const struct route_rule *maintaining_rule(uint32_t output, uint32_t input) {
    update_rule_cache();
    for (unsigned i = 0; i < rule_cache.n_pairs; i++) {
        const struct route_rule_pair *p = &rule_cache.pairs[i];
        if (p->output == output && p->input == input && p->selected && p->available) return &rule_cache.rules[p->rule];
    }
    return NULL;
}
void routing_rule_details(struct wstring *text) {
    uint32_t output, input; if (!routing_selected(&output, &input)) return;
    update_rule_cache();
    wstring_printf(text, L"%s: %s\n", tr("Automatic routing"), tr(rule_cache.running ? "running" : "stopped"));
    if (!rule_cache.available) { wstring_printf(text, L"%s\n", tr("routing rule status unavailable")); return; }
    bool found = false;
    for (unsigned i = 0; i < rule_cache.n_pairs; i++) {
        const struct route_rule_pair *p = &rule_cache.pairs[i];
        if (p->output != output || p->input != input) continue;
        const struct route_rule *r = &rule_cache.rules[p->rule]; found = true;
        char title[512]; labels_title("rule", r->name, title, sizeof(title));
        wstring_printf(text, trw(L"Rule %s | priority %d | %s | target %u\n"), title, r->priority,
            tr(!p->available ? "unavailable" : !p->selected ? "suppressed" : rule_cache.running ? "maintained automatically" : "engine stopped"), p->target);
        if (r->group) wstring_printf(text, L"%s: %s\n", tr("Group"), r->group);
        const struct object_label *label = labels_get("rule", r->name);
        if (*label->note) wstring_printf(text, L"%s: %s\n", tr("Note"), label->note);
    }
    if (!found) wstring_printf(text, L"%s\n", tr("No active rule matches this pair"));
    const struct graph_link *link = graph_link_between(output, input);
    const char *owner = link && link->info->props ? spa_dict_lookup(link->info->props, "pipemixer.route-rule") : NULL;
    if (owner) wstring_printf(text, L"%s: %s\n", tr("Link owner rule"), owner);
    if (found && rule_cache.running) wstring_printf(text, L"%s\n", tr("Disable the matching rule to keep this pair disconnected."));
}

bool routing_is_searching(void) { return routing.searching; }

static void rebuild(void) {
    bool removed = routing_marks_prune(&routing.marked_outputs);
    removed |= routing_marks_prune(&routing.marked_inputs);
    if (removed) {
        snprintf(routing.message, sizeof(routing.message), tr("Removed marks for changed or missing ports"));
        routing_batch_abort(&routing.batch, tr("selected endpoint changed or disappeared"));
    }
    routing_view_build(&routing.outputs, PW_DIRECTION_OUTPUT, &routing.filter);
    routing_view_build(&routing.inputs, PW_DIRECTION_INPUT, &routing.filter);
}

void routing_language_changed(void) {
    routing.message[0] = 0;
    clear_rule_cache();
    rebuild();
}
void routing_labels_changed(void) { rebuild(); }
static void clear_marks(void) {
    routing_marks_clear(&routing.marked_outputs); routing_marks_clear(&routing.marked_inputs);
}
static void mark(bool input, bool node) {
    if (routing.batch.active) { snprintf(routing.message, sizeof(routing.message), tr("Wait for batch completion or Esc to cancel")); return; }
    uint32_t *ids;
    unsigned count = routing_view_members(input ? &routing.inputs : &routing.outputs,
        input ? PW_DIRECTION_INPUT : PW_DIRECTION_OUTPUT, &routing.filter, node, &ids);
    if (!routing_marks_toggle(input ? &routing.marked_inputs : &routing.marked_outputs, ids, count))
        snprintf(routing.message, sizeof(routing.message), tr("Selection limit is 256 ports per side"));
    else snprintf(routing.message, sizeof(routing.message), tr("Marked output:%u input:%u | c connect / d disconnect / u clear"),
                  routing.marked_outputs.count, routing.marked_inputs.count);
    free(ids);
}
static bool item_marked(const struct routing_axis *axis, unsigned index, bool input) {
    const struct routing_marks *marks = input ? &routing.marked_inputs : &routing.marked_outputs;
    if (axis->items[index].port != PW_ID_ANY) return routing_marks_has(marks, axis->items[index].port);
    struct routing_axis focused = *axis; focused.cursor = index;
    uint32_t *ids; unsigned count = routing_view_members(&focused, input ? PW_DIRECTION_INPUT : PW_DIRECTION_OUTPUT, &routing.filter, false, &ids);
    bool marked = false;
    for (unsigned i = 0; i < count; i++) marked |= routing_marks_has(marks, ids[i]);
    free(ids); return marked;
}

static void text(int y, int x, int columns, const char *value) {
    if (columns <= 0 || y < 0 || y >= routing.height || x >= routing.width) return;
    if (wmove(routing.win, y, x) != OK) return;
    mbstate_t state = {0};
    const char *cursor = value ?: "";
    while (*cursor && columns > 0) {
        wchar_t wc;
        size_t bytes = mbrtowc(&wc, cursor, strlen(cursor), &state);
        if (bytes == (size_t)-1 || bytes == (size_t)-2) {
            wc = L'?'; bytes = 1; memset(&state, 0, sizeof(state));
        }
        int width = MAX(0, wcwidth(wc));
        if (width > columns) break;
        if (wc < L' ') wc = L'?';
        wchar_t string[2] = {wc, L'\0'};
        waddwstr(routing.win, string);
        columns -= width;
        cursor += bytes;
    }
}

struct link_count { uint32_t port; unsigned count; bool input; };
static void count_link(const struct graph_link *link, void *data) {
    struct link_count *count = data;
    if (graph_link_is_audio(link) && (count->input ? link->info->input_port_id : link->info->output_port_id) == count->port)
        count->count++;
}

static void endpoint_text(int y, const char *prefix, const struct routing_axis *axis, bool input) {
    const struct routing_item *item = routing_view_selected(axis);
    if (!item) return;
    uint32_t id = item->port;
    if (id == PW_ID_ANY) {
        char *value; xasprintf(&value, tr("%s group: %s (%s)"), prefix, item->label, tr(item->folded ? "folded" : "expanded"));
        text(y, 0, routing.width, value); free(value); return;
    }
    struct link_count count = {.port = id, .input = input};
    graph_foreach_link(count_link, &count);
    char tail[96], label[256];
    snprintf(tail, sizeof(tail), "#%u %s:%u", id, tr("Links"), count.count);
    int tail_width = tui_text_width(tail), start = tui_text_width(prefix) + 1;
    routing_port_label(id, MAX(1, routing.width - start - tail_width - 1), label, sizeof(label));
    text(y, 0, start, prefix);
    text(y, start, routing.width - start - tail_width - 1, label);
    text(y, MAX(start, routing.width - tail_width), tail_width, tail);
}

static void check_pending(void) {
    if (routing.pending < 0) return;
    const struct graph_link *link = graph_link_between(routing.pending_output, routing.pending_input);
    if (!graph_port_find(routing.pending_output) || !graph_port_find(routing.pending_input)) {
        routing_error(tr("Selected port disappeared"));
    } else if (link && link->info->state == PW_LINK_STATE_ERROR) {
        routing_error(link->info->error ?: tr("Connection failed"));
    } else if ((!routing.pending && !link) ||
               (routing.pending && link && link->info->state >= PW_LINK_STATE_PAUSED)) {
        snprintf(routing.message, sizeof(routing.message), "%s", tr(routing.pending ? "Connected" : "Disconnected"));
        tui_notice(routing.message);
        routing.pending = -1;
    } else if (diagnostics_now_ns() >= routing.pending_deadline) {
        routing_error(tr("Connection operation timed out"));
    }
}

static void position_axes(int height, int width) {
    routing.left = MIN(40, MAX(12, width / 2));
    routing.cell_width = MAX(10, MIN(18, (width - routing.left) / 3));
    routing.columns = MAX(1, (width - routing.left) / routing.cell_width);
    routing.visible_rows = MAX(1, height - ROUTING_MIN_HEIGHT);
    routing.outputs.scroll = MIN(routing.outputs.scroll, routing.outputs.cursor);
    if (routing.outputs.cursor >= routing.outputs.scroll + routing.visible_rows)
        routing.outputs.scroll = routing.outputs.cursor - routing.visible_rows + 1;
    routing.inputs.scroll = MIN(routing.inputs.scroll, routing.inputs.cursor);
    if (routing.inputs.cursor >= routing.inputs.scroll + routing.columns)
        routing.inputs.scroll = routing.inputs.cursor - routing.columns + 1;
}

void routing_invalidate_window(void) {
    if (routing.win) delwin(routing.win);
    routing.win = NULL;
}

void routing_draw(int height, int width) {
    routing.height = MAX(1, height - 1);
    routing.width = MAX(1, width);
    if (!routing.win) routing.win = newwin(routing.height, routing.width, 1, 0);
    else wresize(routing.win, routing.height, routing.width);
    if (!routing.win) return;
    rebuild();
    check_pending();
    werase(routing.win);
    text(0, 0, width, tr("Routing matrix"));
    if (height < ROUTING_MIN_HEIGHT || width < 28) {
        text(2, 0, width, tr("Increase terminal size to see the matrix"));
        wnoutrefresh(routing.win); return;
    }
    position_axes(height, width);
    char heading[256];
    snprintf(heading, sizeof(heading), "%s | %s %u/%u  %s %u/%u", tr("Routing matrix"),
        tr("Source"), routing.outputs.count ? (unsigned)routing.outputs.cursor + 1 : 0, routing.outputs.count,
        tr("Target"), routing.inputs.count ? (unsigned)routing.inputs.cursor + 1 : 0, routing.inputs.count);
    if (tui_text_width(heading) > width)
        snprintf(heading, sizeof(heading), "%s | %u/%u %s %u/%u", tr("Routing matrix"),
            routing.outputs.count ? (unsigned)routing.outputs.cursor + 1 : 0, routing.outputs.count,
            MB_CUR_MAX > 1 ? "×" : "x", routing.inputs.count ? (unsigned)routing.inputs.cursor + 1 : 0, routing.inputs.count);
    text(0, 0, width, heading);
    char context[96]; snprintf(context, sizeof(context), "%s/%s O:%u I:%u", tr(routing_grouping_name(routing.filter.grouping)), tr(routing_kind_name(routing.filter.kind)), routing.marked_outputs.count, routing.marked_inputs.count);
    text(1, 0, routing.left, context);
    int selected_column = routing.inputs.cursor - routing.inputs.scroll;
    int selected_row = routing.outputs.cursor - routing.outputs.scroll;
    int data_rows = MIN(routing.visible_rows, MAX(0, (int)routing.outputs.count - routing.outputs.scroll));
    wattron(routing.win, A_REVERSE);
    for (int row = 1; row < data_rows + ROUTING_DATA_ROW; row++)
        if (routing.inputs.count) mvwhline(routing.win, row, routing.left + selected_column * routing.cell_width, ' ', routing.cell_width - 1);
    if (routing.outputs.count) mvwhline(routing.win, selected_row + ROUTING_DATA_ROW, 0, ' ', width);
    wattroff(routing.win, A_REVERSE);
    for (int c = 0; c < routing.columns && c + routing.inputs.scroll < (int)routing.inputs.count; c++) {
        const struct routing_item *item = &routing.inputs.items[c + routing.inputs.scroll];
        bool marked = item_marked(&routing.inputs, c + routing.inputs.scroll, true);
        char label[256];
        if (item->port == PW_ID_ANY) tui_text_short(item->label, routing.cell_width - 1 - marked, label, sizeof(label));
        else routing_port_label(item->port, routing.cell_width - 1 - marked, label, sizeof(label));
        if (marked) strncat(label, "*", sizeof(label) - strlen(label) - 1);
        if (c == selected_column) wattron(routing.win, A_REVERSE | A_BOLD);
        text(1, routing.left + c * routing.cell_width, routing.cell_width - 1, label);
        wattroff(routing.win, A_REVERSE | A_BOLD);
    }
    if (!routing.outputs.count || !routing.inputs.count) text(ROUTING_DATA_ROW + 1, 0, width, tr("No matching audio ports available"));
    for (int r = 0; r < routing.visible_rows && r + routing.outputs.scroll < (int)routing.outputs.count; r++) {
        const struct routing_item *item = &routing.outputs.items[r + routing.outputs.scroll];
        uint32_t id = item->port;
        if (r == selected_row) wattron(routing.win, A_BOLD | A_REVERSE);
        bool marked = item_marked(&routing.outputs, r + routing.outputs.scroll, false);
        char name[256], label[320];
        int available = routing.left - 3 - (marked ? 2 : 0);
        if (id == PW_ID_ANY) tui_text_short(item->label, available, name, sizeof(name));
        else routing_port_label(id, available, name, sizeof(name));
        snprintf(label, sizeof(label), "%s%s%s", r == selected_row ? "> " : "  ", marked ? "* " : "", name);
        text(r + ROUTING_DATA_ROW, 0, routing.left - 1, label);
        wattroff(routing.win, A_BOLD | A_REVERSE);
        for (int c = 0; c < routing.columns && c + routing.inputs.scroll < (int)routing.inputs.count; c++) {
            uint32_t input = routing.inputs.items[c + routing.inputs.scroll].port;
            const struct graph_link *link = id != PW_ID_ANY && input != PW_ID_ANY ? graph_link_between(id, input) : NULL;
            char cell = id == PW_ID_ANY || input == PW_ID_ANY ? ':' : !link ? '.' : link->info->state == PW_LINK_STATE_ERROR ? '!'
                : link->info->state >= PW_LINK_STATE_PAUSED ? '+' : '~';
            if (r == selected_row || c == selected_column) wattron(routing.win, A_REVERSE);
            if (cell == '+') wattron(routing.win, A_BOLD | COLOR_PAIR(1));
            else if (cell == '!') wattron(routing.win, A_BOLD | COLOR_PAIR(3));
            else if (cell == '~') wattron(routing.win, A_BOLD | COLOR_PAIR(2));
            else if (r != selected_row && c != selected_column) wattron(routing.win, A_DIM);
            int center = routing.left + c * routing.cell_width + (routing.cell_width - 1) / 2;
            if (r == selected_row && c == selected_column) {
                wattron(routing.win, A_BOLD);
                mvwaddch(routing.win, r + ROUTING_DATA_ROW, center - 1, '[');
                waddch(routing.win, cell); waddch(routing.win, ']');
            } else mvwaddch(routing.win, r + ROUTING_DATA_ROW, center, cell);
            wattroff(routing.win, A_REVERSE | A_BOLD | A_DIM | A_COLOR);
        }
    }
    for (int row = 1; row < data_rows + ROUTING_DATA_ROW; row++) {
        if (row == selected_row + ROUTING_DATA_ROW && routing.outputs.count) wattron(routing.win, A_REVERSE);
        text(row, routing.left - 1, 1, MB_CUR_MAX > 1 ? "│" : "|");
        wattroff(routing.win, A_REVERSE);
    }
    const char *horizontal = MB_CUR_MAX > 1 ? "─" : "-", *crossing = MB_CUR_MAX > 1 ? "┼" : "+";
    for (int x = 0; x < width; x++) {
        bool selected = routing.inputs.count && x >= routing.left + selected_column * routing.cell_width
            && x < routing.left + selected_column * routing.cell_width + routing.cell_width - 1;
        if (selected) wattron(routing.win, A_REVERSE);
        text(ROUTING_DATA_ROW - 1, x, 1, x == routing.left - 1 ? crossing : horizontal);
        wattroff(routing.win, A_REVERSE);
    }
    const struct routing_item *out = routing_view_selected(&routing.outputs), *in = routing_view_selected(&routing.inputs);
    char source[256] = "-", target[256] = "-", pair[640];
    const struct graph_link *link = out && in && out->port != PW_ID_ANY && in->port != PW_ID_ANY ? graph_link_between(out->port, in->port) : NULL;
    const char *state = tr(!out || !in ? "No selected item" : out->port == PW_ID_ANY || in->port == PW_ID_ANY ? "group"
        : !link ? "Disconnected" : link->info->state == PW_LINK_STATE_ERROR ? "Error" : link->info->state >= PW_LINK_STATE_PAUSED ? "Connected" : "negotiating");
    char badge[128]; snprintf(badge, sizeof(badge), "[%s]", state);
    const struct route_rule *rule = out && in ? maintaining_rule(out->port, in->port) : NULL;
    if (rule) {
        char label[64]; tui_text_short(labels_name("rule", rule->name), MAX(4, MIN(32, width / 4)), label, sizeof(label));
        snprintf(badge, sizeof(badge), "[%s] [%s:%s]", state, tr(rule_cache.running ? "Auto" : "Rule stopped"), label);
    }
    int badge_width = tui_text_width(badge);
    int cells = MAX(1, (width - badge_width - 4) / 2);
    if (out) { if (out->port != PW_ID_ANY) routing_port_label(out->port, cells, source, sizeof(source)); else tui_text_short(out->label, cells, source, sizeof(source)); }
    if (in) { if (in->port != PW_ID_ANY) routing_port_label(in->port, cells, target, sizeof(target)); else tui_text_short(in->label, cells, target, sizeof(target)); }
    snprintf(pair, sizeof(pair), "%s%s%s", source, MB_CUR_MAX > 1 ? " → " : " -> ", target);
    text(routing.height - 4, 0, MAX(0, width - badge_width - 1), pair);
    if (link) wattron(routing.win, A_BOLD | COLOR_PAIR(link->info->state == PW_LINK_STATE_ERROR ? 3 : link->info->state >= PW_LINK_STATE_PAUSED ? 1 : 2));
    text(routing.height - 4, MAX(0, width - badge_width), badge_width, badge);
    wattroff(routing.win, A_BOLD | A_COLOR);
    endpoint_text(routing.height - 3, tr("Output:"), &routing.outputs, false);
    endpoint_text(routing.height - 2, tr("Input: "), &routing.inputs, true);
    char search[512]; snprintf(search, sizeof(search), tr("Find: %s%s | %s"), routing.filter.text, routing.searching ? "_" : "", routing.searching ? tr("Enter apply / Esc cancel") : routing.message);
    text(routing.height - 1, 0, width, routing.searching || *routing.filter.text ? search : routing.message[0] ? routing.message : tr("+ connected  . disconnected  ! error  ~ negotiating  M/ monitor"));
    wnoutrefresh(routing.win);
}

static void toggle(void) {
    const struct routing_item *out = routing_view_selected(&routing.outputs), *in = routing_view_selected(&routing.inputs);
    if (!out || !in) return;
    if (out->port == PW_ID_ANY || in->port == PW_ID_ANY) {
        routing_view_fold(out->port == PW_ID_ANY ? &routing.outputs : &routing.inputs, &routing.filter);
        return;
    }
    if (routing.pending >= 0 || routing.batch.active) return;
    uint32_t output = out->port, input = in->port;
    bool connected = graph_link_between(output, input) != NULL;
    const struct route_rule *rule = maintaining_rule(output, input);
    int result = connected ? graph_disconnect(output, input) : graph_connect(output, input);
    if (result < 0) {
        routing_error(result == -ELOOP ? tr("Connection would create a feedback loop") : strerror(-result));
    } else {
        if (connected && rule && rule_cache.running) {
            char label[96]; tui_text_short(labels_name("rule", rule->name), 32, label, sizeof(label));
            snprintf(routing.message, sizeof(routing.message), tr("Disconnect requested; rule %s may reconnect. Disable it in automatic routing."), label);
            tui_notice(routing.message); return;
        }
        routing.pending = !connected;
        routing.pending_output = output;
        routing.pending_input = input;
        routing.pending_deadline = diagnostics_now_ns() + 5000000000ull;
        snprintf(routing.message, sizeof(routing.message), "%s", tr(connected ? "Disconnecting..." : "Connecting..."));
        tui_notice_progress(routing.message);
    }
}

bool routing_key(wint_t key, bool special) {
    routing_reset_click();
    rebuild();
    if (routing.batch.active && (key == 27 || key == 'q' || key == 'r' || key == 'x' || key == 'X'
        || key == 'n' || key == 'N' || key == 'u' || key == 'c' || key == 'd' || key == 'f' || key == '/'
        || key == 'M' || key == 'S' || key == 'L' || key == 'U')) {
        if (key == 27) routing_batch_abort(&routing.batch, "cancelled");
        else snprintf(routing.message, sizeof(routing.message), tr("Wait for batch completion or Esc to cancel"));
        return true;
    }
    if (routing.searching && key != KEY_RESIZE) {
        size_t length = strlen(routing.filter.text);
        if (key == 27) { strcpy(routing.filter.text, routing.previous_filter); routing.searching = false; }
        else if (key == '\n' || key == KEY_ENTER) {
            if (!streq(routing.filter.text, routing.previous_filter)) clear_marks();
            routing.searching = false;
        }
        else if (key == KEY_BACKSPACE || key == 127 || key == 8) {
            if (length) { do { length--; } while (length && ((unsigned char)routing.filter.text[length] & 0xc0) == 0x80); routing.filter.text[length] = 0; }
        } else if (key == 21) routing.filter.text[0] = 0;
        else if (!special && iswprint(key)) {
            char encoded[MB_LEN_MAX]; mbstate_t state = {0}; size_t count = wcrtomb(encoded, key, &state);
            if (count != (size_t)-1 && length + count < sizeof(routing.filter.text)) {
                memcpy(routing.filter.text + length, encoded, count); routing.filter.text[length + count] = 0;
            }
        }
        return true;
    }
    switch (key) {
    case KEY_UP: case 'k': routing.outputs.cursor = MAX(0, routing.outputs.cursor - 1); break;
    case KEY_DOWN: case 'j': routing.outputs.cursor = MIN(MAX(0, (int)routing.outputs.count - 1), routing.outputs.cursor + 1); break;
    case KEY_LEFT: case 'h': routing.inputs.cursor = MAX(0, routing.inputs.cursor - 1); break;
    case KEY_RIGHT: case 'l': routing.inputs.cursor = MIN(MAX(0, (int)routing.inputs.count - 1), routing.inputs.cursor + 1); break;
    case 'g': routing.outputs.cursor = routing.inputs.cursor = 0; break;
    case 'G': routing.outputs.cursor = MAX(0, (int)routing.outputs.count - 1); break;
    case 'v': routing.filter.grouping = (routing.filter.grouping + 1) % 3; break;
    case 'f': clear_marks(); routing.filter.kind = (routing.filter.kind + 1) % ROUTING_KIND_COUNT; break;
    case 'x': case 'X': mark(key == 'X', false); break;
    case 'n': case 'N': mark(key == 'N', true); break;
    case 'u': clear_marks(); snprintf(routing.message, sizeof(routing.message), tr("Selection cleared")); break;
    case 'c': case 'd': {
        int result = routing.pending >= 0 ? -EBUSY : routing_batch_start(&routing.batch, &routing.marked_outputs, &routing.marked_inputs, key == 'd');
        if (result == 0) snprintf(routing.message, sizeof(routing.message), "%s", routing.batch.message);
        else snprintf(routing.message, sizeof(routing.message), "%s", result == -ELOOP ? tr("Batch rejected: feedback loop; no links changed")
            : result == -EINVAL ? tr("Mark output ports with x/n and inputs with X/N first")
            : result == -ENOTSUP ? tr("Marked ports have no compatible audio channels") : strerror(-result));
        if (result < 0) tui_notice_error(routing.message); else tui_notice_progress(routing.message);
        break;
    }
    case '?': snprintf(routing.message, sizeof(routing.message), tr("hjkl move; Enter/Space link; z/Z fold; x/X mark; n/N node; c/d batch; u clear; a/A rule; r back")); break;
    case '/': strcpy(routing.previous_filter, routing.filter.text); routing.searching = true; break;
    case 'z': case 'Z':
        if (!routing_view_fold(key == 'z' ? &routing.outputs : &routing.inputs, &routing.filter))
            snprintf(routing.message, sizeof(routing.message), tr("Press v to group ports before folding"));
        break;
    case ' ': case '\n': case KEY_ENTER: toggle(); break;
    default: return false;
    }
    return true;
}

void routing_reset_click(void) { routing.click.time = 0; }

static uint64_t selected_identity(bool input) {
    uint32_t *ids = NULL;
    unsigned count = routing_view_members(input ? &routing.inputs : &routing.outputs,
        input ? PW_DIRECTION_INPUT : PW_DIRECTION_OUTPUT, &routing.filter, false, &ids);
    uint64_t hash = 14695981039346656037ull;
    for (unsigned i = 0; i < count; i++) {
        const struct graph_port *port = graph_port_find(ids[i]);
        const char *serial = port ? dict_get(&port->props, PW_KEY_OBJECT_SERIAL) : NULL;
        if (!serial) { hash = 0; break; }
        for (const char *p = serial; *p; p++) hash = (hash ^ (unsigned char)*p) * 1099511628211ull;
        hash = (hash ^ ids[i]) * 1099511628211ull;
    }
    free(ids); return count ? hash : 0;
}

void routing_mouse(const MEVENT *event) {
    if (routing.searching) return;
    rebuild();
    if (event->bstate & BUTTON4_PRESSED) routing_key(KEY_UP, true);
    else if (event->bstate & BUTTON5_PRESSED) routing_key(KEY_DOWN, true);
    else if (event->bstate & BUTTON1_PRESSED) {
        int first_row = ROUTING_DATA_ROW + 1;
        int row = event->y - first_row + routing.outputs.scroll;
        int column = (event->x - routing.left) / MAX(1, routing.cell_width) + routing.inputs.scroll;
        int kind = 0;
        bool in_columns = event->x >= routing.left && event->x < routing.left + routing.columns * routing.cell_width
            && column >= 0 && column < (int)routing.inputs.count;
        if (in_columns && event->y == 2) {
            routing.inputs.cursor = column; kind = 1;
        } else if (row >= 0 && row < (int)routing.outputs.count && event->y >= first_row && event->y < first_row + routing.visible_rows) {
            routing.outputs.cursor = row; kind = 2;
            if (in_columns) {
                routing.inputs.cursor = column; kind = 3;
            }
        }
        if (!kind) { routing_reset_click(); return; }
        if (event->bstate & BUTTON_SHIFT) {
            if (kind != 3) mark(kind == 1, false);
            routing_reset_click(); return;
        }
        uint64_t now = diagnostics_now_ns(), output = selected_identity(false), input = selected_identity(true);
        if (routing.click.time && now - routing.click.time <= 450000000ull && routing.click.kind == kind
            && routing.click.x == event->x && routing.click.y == event->y
            && output == routing.click.output && input == routing.click.input && output && input) {
            routing_reset_click();
            if (kind == 3) toggle();
            else {
                struct routing_axis *axis = kind == 1 ? &routing.inputs : &routing.outputs;
                const struct routing_item *item = routing_view_selected(axis);
                if (item && item->port == PW_ID_ANY) routing_view_fold(axis, &routing.filter);
            }
        } else {
            routing.click.time = now; routing.click.output = output; routing.click.input = input;
            routing.click.kind = kind; routing.click.x = event->x; routing.click.y = event->y;
        }
    } else if (!(event->bstate & BUTTON1_RELEASED)) routing_reset_click();
}

void routing_error(const char *message) {
    tui_notice_error(message ?: tr("PipeWire error"));
    snprintf(routing.message, sizeof(routing.message), "%s", message ?: tr("PipeWire error"));
    routing.pending = -1;
    routing_batch_abort(&routing.batch, message ?: tr("PipeWire error"));
}
bool routing_poll(void) {
    int pending = routing.pending;
    check_pending();
    bool removed = routing_marks_prune(&routing.marked_outputs);
    removed |= routing_marks_prune(&routing.marked_inputs);
    if (removed) {
        routing_batch_abort(&routing.batch, tr("selected endpoint changed or disappeared"));
        snprintf(routing.message, sizeof(routing.message), tr("Removed marks for changed or missing ports"));
    }
    bool changed = routing_batch_step(&routing.batch);
    if (changed) {
        snprintf(routing.message, sizeof(routing.message), "%s", routing.batch.message);
        (routing.batch.rollback ? tui_notice_error : routing.batch.active ? tui_notice_progress : tui_notice)(routing.message);
    }
    bool rules_changed = tui.routing_active && update_rule_cache();
    return removed || changed || pending != routing.pending || rules_changed;
}

bool routing_selected(uint32_t *output, uint32_t *input) {
    rebuild();
    const struct routing_item *out = routing_view_selected(&routing.outputs), *in = routing_view_selected(&routing.inputs);
    if (!out || !in || out->port == PW_ID_ANY || in->port == PW_ID_ANY) return false;
    *output = out->port; *input = in->port; return true;
}
static uint32_t selected_node(bool input) {
    uint32_t *ports = NULL;
    unsigned count = routing_view_members(input ? &routing.inputs : &routing.outputs,
        input ? PW_DIRECTION_INPUT : PW_DIRECTION_OUTPUT, &routing.filter, false, &ports);
    uint32_t id = PW_ID_ANY;
    for (unsigned i = 0; i < count; i++) {
        const struct graph_port *port = graph_port_find(ports[i]);
        if (!port || (id != PW_ID_ANY && id != port->node_id)) { id = PW_ID_ANY; break; }
        id = port->node_id;
    }
    free(ports); return id;
}
uint32_t routing_selected_node(bool input) { rebuild(); return selected_node(input); }

void routing_menu_attach(struct tui_menu *menu, uint32_t id) {
    rebuild();
    if (id == PW_ID_ANY || id != selected_node(false)) return;
    const struct graph_node *node = graph_node_find(id);
    const struct routing_item *item = routing_view_selected(&routing.outputs);
    const char *serial = node ? dict_get(&node->props, PW_KEY_OBJECT_SERIAL) : NULL;
    if (!item || !serial) return;
    const struct graph_port *port = graph_port_find(item->port);
    const char *port_serial = port ? dict_get(&port->props, PW_KEY_OBJECT_SERIAL) : NULL;
    if (item->port != PW_ID_ANY && !port_serial) return;
    menu->anchor.routing = true;
    menu->anchor.port = item->port;
    snprintf(menu->anchor.serial, sizeof(menu->anchor.serial), "%s", serial);
    snprintf(menu->anchor.port_serial, sizeof(menu->anchor.port_serial), "%s", port_serial ?: "");
}

void routing_menu_update(struct tui_menu *menu, int height, int width) {
    menu->anchor.active = false;
    if (height < ROUTING_MIN_HEIGHT || width < 28) return;
    rebuild();
    const struct graph_node *node = graph_node_find(selected_node(false));
    const struct routing_item *item = routing_view_selected(&routing.outputs);
    if (!node || !item || item->port != menu->anchor.port
        || !streq(menu->anchor.serial, dict_get(&node->props, PW_KEY_OBJECT_SERIAL))) return;
    if (item->port != PW_ID_ANY) {
        const struct graph_port *port = graph_port_find(item->port);
        if (!port || !streq(menu->anchor.port_serial, dict_get(&port->props, PW_KEY_OBJECT_SERIAL))) return;
    }
    position_axes(height, width);
    menu->anchor.active = true;
    menu->anchor.x = 2;
    menu->anchor.y = routing.outputs.cursor - routing.outputs.scroll + ROUTING_DATA_ROW + 1;
}
void routing_monitor_status(const char *status) { snprintf(routing.monitor, sizeof(routing.monitor), "%s", status ?: ""); }

void routing_cleanup(void) {
    clear_rule_cache();
    if (routing.win) delwin(routing.win);
    routing_view_clear(&routing.outputs); routing_view_clear(&routing.inputs); routing_filter_clear(&routing.filter);
    clear_marks(); routing_batch_clear(&routing.batch);
    memset(&routing, 0, sizeof(routing));
    routing.pending = -1;
}
