#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "scene.h"
#include "labels.h"
#include "tui/object-info.h"
#include "diagnostics.h"
#include "i18n.h"
#include "macros.h"
#include "tui/scenes.h"
#include "tui/tui.h"
#include "tui/help.h"
#include "tui/number.h"

static struct scene_plan *plan;
static char name[49];
static bool active, backup, waiting, chinese;
static int width;
static uint64_t deadline;
static unsigned details_selection;
bool scene_ui_active(void) { return active; }

void scene_ui_cancel(void) {
    active = waiting = false;
    scene_plan_free(plan); plan = NULL;
}

static const char *value(const char *text) { return text ? tr(text) : "-"; }
static void change_text(struct wstring *text, const struct scene_change *change) {
    wstring_printf(text, L"%s%s: %s", change->blocking ? "! " : "", tr(scene_change_name(change->kind)), change->subject ?: "");
    if (change->parameter) {
        char title[512];
        if (change->kind == SCENE_WARNING) labels_title("rule", change->parameter, title, sizeof(title));
        wstring_printf(text, L" / %s", change->kind == SCENE_WARNING ? title : tr_parameter(change->parameter));
    }
    const char *unit = change->kind == SCENE_PARAMETER && change->parameter ? tui_parameter_unit(change->parameter) : "";
    wstring_printf(text, L" | %s%s -> %s%s", value(change->before), change->before ? unit : "", value(change->after), change->after ? unit : "");
}
static unsigned wrapped_rows(const wchar_t *text, int columns) {
    unsigned count = 0;
    while (text && *text) {
        unsigned length = 0; int cells = 0;
        while (text[length] && text[length] != L'\n') {
            int n = MAX(0, wcwidth(text[length]));
            if (cells + n > columns) break;
            cells += n; length++;
        }
        if (!length && *text != L'\n') length = 1;
        text += length; if (*text == L'\n') text++;
        count++;
    }
    return count;
}
static void details(void) {
    wstring_clear(&tui.menu->details);
    wstring_printf(&tui.menu->details, trw(L"%u changes; %u blocking requirements"), scene_plan_count(plan), scene_plan_blocked(plan));
    wstring_appendwc(&tui.menu->details, L'\n');
    wstring_appendsz(&tui.menu->details, tr("A snapshot is saved before applying; failures restore the previous state."));
    if (!backup) tui_object_info(&tui.menu->details, "scene", name);
    if (tui.menu->selected < tui_menu_count(tui.menu)) {
        unsigned index = tui.menu->items[tui.menu->selected].data.uint;
        const struct scene_change *change = index >= 2 ? scene_plan_change(plan, index - 2) : NULL;
        if (change) { wstring_appendwc(&tui.menu->details, L'\n'); change_text(&tui.menu->details, change); }
    }
    details_selection = tui.menu->selected;
}
static void choose(struct tui_menu *menu, struct tui_menu_item *pick);
static void rebuild(void) {
    unsigned selected = tui.menu_active && tui.menu ? tui.menu->items[tui.menu->selected].data.uint : 0;
    if (tui.menu_active && tui.menu) tui_menu_free(tui.menu);
    width = tui_content_width(); chinese = i18n_is_chinese();
    int columns = MAX(1, MIN(120, width - 2) - 4);
    struct wstring text = {0}; unsigned rows = 2;
    for (unsigned i = 0; i < scene_plan_count(plan); i++) {
        wstring_clear(&text); change_text(&text, scene_plan_change(plan, i)); rows += wrapped_rows(text.data, columns);
    }
    tui.menu = tui_menu_create(rows); tui.menu->callback = choose;
    char title[512]; labels_title("scene", name, title, sizeof(title));
    wstring_printf(&tui.menu->header, trw(L"Scene preview: %s"), backup ? tr("Last pre-load snapshot") : title);
    tui_menu_controls(tui.menu, "action", "r: refresh preview");
    wstring_printf(&tui.menu->items[0].wstr, L"%s", tr(waiting ? "Checking scene..." : scene_plan_blocked(plan) ? "Apply unavailable: resolve the requirements below" : "Apply scene"));
    tui.menu->items[0].data.uint = 0;
    wstring_printf(&tui.menu->items[1].wstr, L"%s", tr("Cancel")); tui.menu->items[1].data.uint = 1;
    rows = 2;
    for (unsigned i = 0; i < scene_plan_count(plan); i++) {
        wstring_clear(&text); change_text(&text, scene_plan_change(plan, i)); unsigned first = rows;
        tui_menu_wrap(tui.menu, text.data, &rows, columns);
        for (unsigned r = first; r < rows; r++) tui.menu->items[r].data.uint = i + 2;
    }
    wstring_free(&text);
    tui.menu->selected = 0;
    for (unsigned i = 0; i < rows; i++) if (tui.menu->items[i].data.uint == selected) { tui.menu->selected = i; break; }
    tui.menu_active = true; details(); tui_menu_resize(tui.menu, tui.term_width, tui.term_height);
}
static bool refresh_plan(void) {
    char error[256] = {0}; struct scene_plan *next = scene_preview(name, backup, error, sizeof(error));
    if (!next) {
        if (errno == EAGAIN || errno == EBUSY) {
            if (!waiting) deadline = diagnostics_now_ns() + 5000000000ull;
            waiting = true; return false;
        }
        waiting = false; tui_notice_error(error[0] ? error : strerror(errno)); return false;
    }
    scene_plan_free(plan); plan = next; waiting = false; rebuild(); return true;
}
static void choose(struct tui_menu *menu, struct tui_menu_item *pick) {
    if (pick->data.uint == 1) { tui_bind_cancel_selection((union tui_bind_data){0}); return; }
    if (pick->data.uint || waiting || !plan) return;
    if (scene_plan_blocked(plan)) { tui_notice_error(tr("Resolve the blocking requirements before applying this scene")); return; }
    char error[256] = {0}; struct scene_job *job = scene_plan_apply(plan, error, sizeof(error));
    if (job) { tui_scene_load_job(job, backup ? tr("Last pre-load snapshot") : name); return; }
    if (errno == ESTALE) {
        if (refresh_plan()) tui_notice(tr("Preview refreshed; review the changes and apply again"));
        else if (waiting) tui_notice_progress(tr("Checking scene..."));
        return;
    }
    tui_notice_error(error[0] ? error : strerror(errno));
}
void scene_ui_open(const char *scene, bool restore) {
    snprintf(name, sizeof(name), "%s", scene ?: "@backup"); backup = restore; active = true;
    if (!refresh_plan()) {
        if (waiting) { rebuild(); tui_notice_progress(tr("Checking scene...")); }
        else scene_ui_cancel();
    }
}
bool scene_ui_key(wint_t key) {
    if (!active || !tui.menu_active || key != 'r') return false;
    if (refresh_plan()) tui_notice(tr("Preview refreshed"));
    else if (waiting) { rebuild(); tui_notice_progress(tr("Checking scene...")); }
    return true;
}
bool scene_ui_poll(void) {
    if (!active || !tui.menu_active) return false;
    if (waiting) {
        if (diagnostics_now_ns() >= deadline) { waiting = false; tui_notice_error(tr("Audio state is still updating; refresh the preview shortly")); rebuild(); return true; }
        if (refresh_plan()) return true;
    }
    if (width != tui_content_width() || chinese != i18n_is_chinese()) { rebuild(); return true; }
    if (details_selection != tui.menu->selected) { details(); return true; }
    return false;
}
