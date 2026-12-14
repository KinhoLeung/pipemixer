#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

/* Editable source document. Runtime condition/fade state never enters this tree. */
enum auto_json_type { AJ_OBJECT, AJ_ARRAY, AJ_STRING, AJ_NUMBER, AJ_BOOLEAN, AJ_NIL };
struct auto_json {
    enum auto_json_type type;
    char *key, *text;
    double number;
    bool boolean;
    unsigned count;
    struct auto_json **items;
};
struct automation_document {
    struct auto_json *root;
    char *path, *original;
    size_t original_size;
    bool existed;
};
struct auto_json *auto_json_new(enum auto_json_type type);
struct auto_json *auto_json_parse(const char *data,size_t size);
void auto_json_write(FILE *out,const struct auto_json *value);
struct auto_json *auto_json_string(const char *text);
struct auto_json *auto_json_number(double number);
struct auto_json *auto_json_boolean(bool value);
struct auto_json *auto_json_get(const struct auto_json *object, const char *key);
int auto_json_set(struct auto_json *object, const char *key, struct auto_json *value);
int auto_json_append(struct auto_json *array, struct auto_json *value);
void auto_json_remove(struct auto_json *object, const char *key);
void auto_json_delete(struct auto_json *array, unsigned index);
struct auto_json *auto_json_clone(const struct auto_json *value);
void auto_json_free(struct auto_json *value);
int automation_document_open(struct automation_document **out, char *error, size_t size);
int automation_document_validate(const struct automation_document *doc, char *error, size_t size);
/* Compare exact source bytes under the same lock as CLI imports/enables. */
int automation_document_save(struct automation_document *doc, char *error, size_t size);
void automation_document_free(struct automation_document *doc);
