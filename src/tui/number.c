#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "automation.h"
#include "config.h"
#include "i18n.h"
#include "macros.h"
#include "pw/effect-chain.h"
#include "tui/help.h"
#include "tui/number.h"
#include "utils.h"

static struct tui_menu *editor;
static char input[96], label[256], unit[16], error[256];
static size_t cursor;
static double minimum, maximum;
static bool integer, replace;
static tui_number_apply_t apply;
static uint64_t origin_token;
static struct { uint32_t id; char serial[32], name[256]; } control_target;

void tui_bind_parameter_adjust(union tui_bind_data data) { /* Handled by parameter pages. */ }
void tui_bind_parameter_reset(union tui_bind_data data) { /* Handled by parameter pages. */ }

double tui_parameter_adjustment(wint_t key) {
    const struct tui_bind *bind = map_get(&config.binds, key);
    if (!bind) return 0;
    if (bind->func == tui_bind_parameter_adjust) return bind->data.index / 100.0;
    if (bind->func == tui_bind_change_volume) return bind->data.direction == DOWN ? -1 : 1;
    return 0;
}
bool tui_parameter_reset_key(wint_t key) {
    const struct tui_bind *bind = map_get(&config.binds, key);
    return bind && bind->func == tui_bind_parameter_reset;
}

const char *tui_parameter_unit(const char *name) {
    const char *p = strrchr(name, ':'); p = p ? p + 1 : name;
    if (streq(p, "Freq") || streq(p, "Frequency")) return "Hz";
    if (strstr(p, " dB") || streq(p, "Gain")) return "dB";
    if (strstr(p, " ms")) return "ms";
    if (streq(p, "Attack") || streq(p, "Hold") || streq(p, "Release") || streq(p, "Decay")) return "s";
    if (streq(p, "Mult") || streq(p, "Ratio")) return "x";
    return "";
}

double tui_parameter_step(const struct graph_node *node, const struct graph_control *control) {
    double step = (control->maximum - control->minimum) / 100;
    const char *p = strrchr(control->name, ':'); p = p ? p + 1 : control->name;
    struct effect_chain chain;
    unsigned n;
    const struct effect_processor *processors = effect_processors(&n);
    if (effect_chain_read(node, &chain) == 0)
        for (unsigned i = 0; i < chain.count; i++) if (effect_chain_stage_control(&chain.stages[i], control->name))
            for (unsigned j = 0; j < processors[chain.stages[i].processor].count; j++)
                if (streq(p, processors[chain.stages[i].processor].params[j].name))
                    step = processors[chain.stages[i].processor].params[j].step;
    if (streq(p, "Freq")) step = fmax(1, fabs(control->value) * .1);
    else if (streq(p, "Q")) step = .1;
    else if (streq(p, "Gain")) step = .5;
    else if (streq(p, "Mult")) step = .05;
    if (!step) step = fmax(1, fabs(control->value) * .1);
    if (control->type == SPA_TYPE_Int || control->type == SPA_TYPE_Bool) step = fmax(1, round(step));
    return step;
}

void tui_parameter_hint(struct tui_menu *menu, const char *extras) {
    wstring_clear(&menu->hint);
    wstring_printf(&menu->hint, trw(L"%s: edit | %s: reset | %s/%s: adjust"),
        tui_bind_keys(tui_bind_confirm_selection, NOTHING), tui_bind_keys(tui_bind_parameter_reset, NOTHING),
        tui_bind_keys(tui_bind_change_volume, DOWN), tui_bind_keys(tui_bind_change_volume, UP));
    wstring_printf(&menu->hint, trw(L" | %s/%s: coarse | %s/%s: fine"),
        tui_bind_keys(tui_bind_parameter_adjust, -1000), tui_bind_keys(tui_bind_parameter_adjust, 1000),
        tui_bind_keys(tui_bind_parameter_adjust, -10), tui_bind_keys(tui_bind_parameter_adjust, 10));
    if (extras) { wstring_appendsz(&menu->hint, " | "); wstring_appendsz(&menu->hint, tr(extras)); }
}

bool tui_number_active(void) { return editor != NULL; }
struct tui_menu *tui_number_menu(void) { return editor; }
void tui_number_close(void) {
    if (editor) tui_menu_free(editor);
    editor = NULL; apply = NULL;
    if (tui.pad_win) touchwin(tui.pad_win);
}

void tui_number_open(const char *name, const char *units, double value, double low,
                     double high, bool whole, tui_number_apply_t callback) {
    tui_number_close();
    editor = tui_menu_create(3);
    snprintf(label, sizeof(label), "%s", name);
    snprintf(unit, sizeof(unit), "%s", units);
    snprintf(input, sizeof(input), "%.9g", value);
    cursor = strlen(input); replace = true; error[0] = 0;
    minimum = low; maximum = high; integer = whole; apply = callback;
    origin_token = tui.menu ? tui.menu->token : 0;
    wstring_appendsz(&editor->header, tr("Edit value"));
    tui_menu_controls(editor, "apply", "Ctrl+U: clear | Left/Right: cursor");
}

static int apply_control(double value) {
    const struct graph_node *node = graph_node_find(control_target.id);
    if (!node || !streq(control_target.serial, dict_get(&node->props, PW_KEY_OBJECT_SERIAL))) return -ESTALE;
    const struct graph_control *control = graph_control_find(node, control_target.name);
    if (!control || !control->visible || !control->has_value) return -ENOENT;
    const char *names[] = {control_target.name};
    int result = graph_validate_controls(node->id, names, &value, 1);
    if (result >= 0) result = automation_take_control(node->id, control_target.name);
    return result < 0 ? result : graph_set_controls(node->id, names, &value, 1);
}

void tui_number_edit_control(uint32_t id, const char *name) {
    const struct graph_node *node = graph_node_find(id);
    const struct graph_control *control = node ? graph_control_find(node, name) : NULL;
    if (!control || !control->has_value || !control->has_info || !control->writable || !control->visible) {
        tui_notice_error(tr("Parameter disappeared or is not editable")); return;
    }
    const char *serial = dict_get(&node->props, PW_KEY_OBJECT_SERIAL);
    if (!serial || strlen(name) >= sizeof(control_target.name)) { tui_notice_error(strerror(EINVAL)); return; }
    control_target.id = id;
    snprintf(control_target.serial, sizeof(control_target.serial), "%s", serial);
    snprintf(control_target.name, sizeof(control_target.name), "%s", name);
    tui_number_open(tr_parameter(name), tui_parameter_unit(name), control->value, control->minimum,
        control->maximum, control->type == SPA_TYPE_Int || control->type == SPA_TYPE_Bool, apply_control);
}

static void confirm(void) {
    char *end; errno = 0;
    double value = strtod(input, &end);
    bool parsed = end != input;
    while (isspace((unsigned char)*end)) end++;
    if (!parsed || *end || errno || !isfinite(value)) snprintf(error, sizeof(error), "%s", tr("Enter a finite number"));
    else if (value < minimum || value > maximum) snprintf(error, sizeof(error), tr("Allowed range: %g .. %g %s"), minimum, maximum, unit);
    else if (integer && value != round(value)) snprintf(error, sizeof(error), "%s", tr("Enter a whole number"));
    else {
        int result = apply ? apply(value) : -ESTALE;
        if (result < 0) {
            snprintf(error, sizeof(error), "%s", result == -ESTALE ? tr("Selected object changed; reopen the editor") : strerror(-result));
            tui_notice_error(error);
        } else { tui_number_close(); tui_notice(tr("Value updated")); }
    }
}

bool tui_number_key(wint_t key) {
    if (!editor || key == KEY_RESIZE) return false;
    const struct tui_bind *bind = map_get(&config.binds, key);
    if (key == 27 || (bind && (bind->func == tui_bind_cancel_selection || bind->func == tui_bind_quit_or_cancel_selection))) { tui_number_close(); return true; }
    if (bind && bind->func == tui_bind_quit) { tui_number_close(); bind->func(bind->data); return true; }
    /* Printable keys belong to the input even when bound to a menu action. */
    if (bind && bind->func == tui_bind_confirm_selection) { confirm(); return true; }
    size_t length = strlen(input);
    if (key == KEY_LEFT) { if (cursor) cursor--; replace = false; }
    else if (key == KEY_RIGHT) { if (cursor < length) cursor++; replace = false; }
    else if (key == KEY_HOME || key == 1) { cursor = 0; replace = false; }
    else if (key == KEY_END || key == 5) { cursor = length; replace = false; }
    else if (key == 21) { input[0] = 0; cursor = 0; replace = false; }
    else if (key == KEY_BACKSPACE || key == 127 || key == 8) {
        if (replace) { input[0] = 0; cursor = 0; }
        else if (cursor) { memmove(input + cursor - 1, input + cursor, length - cursor + 1); cursor--; }
        replace = false;
    } else if (key == KEY_DC) { if (cursor < length) memmove(input + cursor, input + cursor + 1, length - cursor); replace = false; }
    else if (key >= 32 && key < 127) {
        if (replace) { input[0] = 0; length = cursor = 0; replace = false; }
        if (length + 1 < sizeof(input)) { memmove(input + cursor + 1, input + cursor, length - cursor + 1); input[cursor++] = key; }
    }
    return true;
}

void tui_number_mouse(const MEVENT *event) { if (event->bstate & BUTTON3_PRESSED) tui_number_close(); }

void tui_number_draw(void) {
    if (!editor) return;
    if (!tui.menu || tui.menu->token != origin_token) { tui_number_close(); return; }
    wstring_clear(&editor->header); wstring_appendsz(&editor->header,tr("Edit value"));
    for (unsigned i = 0; i < 3; i++) wstring_clear(&editor->items[i].wstr);
    wstring_printf(&editor->items[0].wstr, L"%s = %.*s_%s %s", tr(label), (int)cursor, input, input + cursor, unit);
    wstring_printf(&editor->items[1].wstr, trw(L"Allowed range: %g .. %g %s"), minimum, maximum, unit);
    if (*error) wstring_appendsz(&editor->items[2].wstr, error);
    editor->anchor = (struct tui_menu_anchor){.active = true, .x = tui.menu->x + 3,
        .y = tui.menu->y + 1 + tui.menu->selected - tui_menu_first_visible(tui.menu)};
    tui_menu_resize(editor, tui.term_width, tui.term_height);
    tui_menu_draw(editor);
}
