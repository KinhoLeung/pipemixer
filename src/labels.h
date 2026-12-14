#pragma once
#include <stdbool.h>
#include <stddef.h>

#define LABEL_NAME_LIMIT 256
#define LABEL_NOTE_LIMIT 1024
struct object_label {
    char display_name[LABEL_NAME_LIMIT + 1];
    char note[LABEL_NOTE_LIMIT + 1];
};
struct dict;
bool labels_valid_kind(const char *kind);
bool labels_valid_id(const char *name);
bool labels_valid_text(const char *text, size_t limit);
char *labels_filename(const char *kind, const char *name);
int labels_read(const char *kind, const char *name, struct object_label *label);
/* Atomic, serialized field updates preserve the other field. Empty text clears it. */
int labels_update(const char *kind, const char *name, bool note, const char *text);
int labels_remove(const char *kind, const char *name);
const struct object_label *labels_get(const char *kind, const char *name);
const char *labels_name(const char *kind, const char *name);
void labels_title(const char *kind, const char *name, char *text, size_t size);
const char *labels_node_display(const struct dict *props);
bool labels_refresh(void);
void labels_cleanup(void);
