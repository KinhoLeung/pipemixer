#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "labels.h"
#include "scene.h"
#include "route-rules.h"
#include "i18n.h"
#include "pw/managed.h"
#include "tui/object-info.h"
#include "tui/input.h"
#include "tui/help.h"
#include "utils.h"

static char target_kind[6], target_name[49], target_serial[32];
static bool editing_note;

static void input_details(struct wstring *text) {
    const struct object_label *label = labels_get(target_kind, target_name);
    wstring_printf(text, L"%s: %s\n%s: %s\n%s", tr("Internal ID"), target_name,
        tr("Display name"), *label->display_name ? label->display_name : "-", tr("Display names do not change connection or command identifiers."));
}

void tui_object_info(struct wstring *text, const char *kind, const char *name) {
    const struct object_label *label = labels_get(kind, name);
    if (text->len) wstring_appendwc(text, L'\n');
    wstring_printf(text, L"%s: %s\n%s: %s\n%s: %s", tr("Internal ID"), name,
        tr("Display name"), *label->display_name ? label->display_name : "-", tr("Note"), *label->note ? label->note : "-");
}
void tui_object_hint(struct tui_menu *menu) {
    char kind[6], name[49]; if (!tui_object_context(kind, name)) return;
    const char *keys = tui_bind_keys(tui_bind_edit_display_name, NOTHING);
    if (!streq(keys, tr("unbound"))) wstring_printf(&menu->hint, trw(L" | %s: name"), keys);
    keys = tui_bind_keys(tui_bind_edit_note, NOTHING);
    if (!streq(keys, tr("unbound"))) wstring_printf(&menu->hint, trw(L" | %s: note"), keys);
}
static int apply(const char *text) {
    char kind[6], name[49];
    if (!tui_object_context(kind, name) || !streq(kind, target_kind) || !streq(name, target_name)) return -ESTALE;
    if (streq(kind, "bus")) {
        const struct graph_node *node = managed_find("bus", name, "input");
        if (!node || !streq(target_serial, dict_get(&node->props, PW_KEY_OBJECT_SERIAL))) return -ESTALE;
    } else {
        char *path = streq(kind, "scene") ? scene_filename(name) : route_rules_directory();
        if (!path) return -errno;
        bool exists;
        if (streq(kind, "scene")) exists = access(path, R_OK) == 0;
        else { char filename[4096]; snprintf(filename, sizeof(filename), "%s/%s.json", path, name); exists = access(filename, R_OK) == 0; }
        free(path); if (!exists) return -ESTALE;
    }
    int result = labels_update(kind, name, editing_note, text);
    return result;
}
static void open(bool note) {
    if (tui_input_active()) return;
    if (!tui_object_context(target_kind, target_name)) { tui_notice_error(tr("Select a scene, bus or routing rule first")); return; }
    struct object_label label;
    int result = labels_read(target_kind, target_name, &label);
    if (result < 0) { tui_notice_error(strerror(-result)); return; }
    target_serial[0] = 0;
    if (streq(target_kind, "bus")) {
        const struct graph_node *node = managed_find("bus", target_name, "input");
        const char *serial = node ? dict_get(&node->props, PW_KEY_OBJECT_SERIAL) : NULL;
        if (!serial) { tui_notice_error(tr("Selected object changed; reopen the editor")); return; }
        snprintf(target_serial, sizeof(target_serial), "%s", serial);
    }
    editing_note = note;
    tui_input_open(note ? "Edit note" : "Edit display name", note ? label.note : label.display_name,
                   note ? LABEL_NOTE_LIMIT : LABEL_NAME_LIMIT, apply, input_details);
}
void tui_bind_edit_display_name(union tui_bind_data data) { open(false); }
void tui_bind_edit_note(union tui_bind_data data) { open(true); }
