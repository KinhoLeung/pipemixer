#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <spa/utils/json.h>
#include "labels.h"
#include "collections/dict.h"
#include "utils.h"
#include "config-store.h"
#include "xmalloc.h"

bool labels_valid_kind(const char *kind) {
    return streq(kind, "scene") || streq(kind, "bus") || streq(kind, "rule");
}
bool labels_valid_id(const char *name) {
    if (!name || !*name || strlen(name) > 48 || !strcmp(name, ".") || !strcmp(name, "..")) return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '-')) return false;
    return true;
}
bool labels_valid_text(const char *text, size_t limit) {
    if (!text || strlen(text) > limit) return false;
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        unsigned code, n, minimum;
        if (*p < 0x80) { code = *p++; n = 0; minimum = 0; }
        else if (*p >= 0xc2 && *p <= 0xdf) { code = *p++ & 0x1f; n = 1; minimum = 0x80; }
        else if (*p >= 0xe0 && *p <= 0xef) { code = *p++ & 0x0f; n = 2; minimum = 0x800; }
        else if (*p >= 0xf0 && *p <= 0xf4) { code = *p++ & 7; n = 3; minimum = 0x10000; }
        else return false;
        while (n--) { if ((*p & 0xc0) != 0x80) return false; code = (code << 6) | (*p++ & 0x3f); }
        if (code < minimum || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)
            || code < 32 || (code >= 0x7f && code <= 0x9f) || code == 0x2028 || code == 0x2029) return false;
    }
    return true;
}
static char *directory(void) {
    const char *root = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME"); char *path;
    if (root && *root) xasprintf(&path, "%s/pipemixer/labels", root);
    else if (home && *home) xasprintf(&path, "%s/.config/pipemixer/labels", home);
    else { errno = ENOENT; return NULL; }
    return path;
}
char *labels_filename(const char *kind, const char *name) {
    if (!labels_valid_kind(kind) || !labels_valid_id(name)) { errno = EINVAL; return NULL; }
    char *base = directory(), *path; if (!base) return NULL;
    xasprintf(&path, "%s/%s.%s.json", base, kind, name); free(base); return path;
}
static bool parse_text(const char *token, int length, char *value, size_t capacity) {
    if (length < 2 || *token != '"' || (size_t)length > capacity * 6 + 2) return false;
    for (int i = 0; i + 1 < length; i++) if (token[i] == '\\') {
        if (i + 5 < length && !strncmp(token + i, "\\u0000", 6)) return false;
        i++;
    }
    char *decoded = xcalloc(length + 1, 1);
    bool ok = spa_json_parse_stringn(token, length, decoded, length + 1) > 0 && labels_valid_text(decoded, capacity - 1);
    if (ok) memcpy(value, decoded, strlen(decoded) + 1);
    free(decoded); return ok;
}
int labels_read(const char *kind, const char *name, struct object_label *label) {
    *label = (struct object_label){0};
    char *path = labels_filename(kind, name); if (!path) return -errno;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK); free(path);
    if (fd < 0) return errno == ENOENT ? 0 : -errno;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > 16384) { close(fd); return -EINVAL; }
    char *data = xcalloc(st.st_size + 1, 1); size_t total = 0;
    while (total < (size_t)st.st_size) {
        ssize_t n = read(fd, data + total, st.st_size - total);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        total += n;
    }
    close(fd);
    struct spa_json iter = SPA_JSON_INIT(data, total), object;
    const char *token; int length; unsigned seen = 0; bool ok = false;
    if (total != (size_t)st.st_size || memchr(data, 0, total) || spa_json_enter_object(&iter, &object) <= 0) goto done;
    while ((length = spa_json_next(&object, &token)) > 0) {
        char key[32]; if (!parse_text(token, length, key, sizeof(key))) goto done;
        unsigned field = streq(key, "version") ? 1 : streq(key, "display_name") ? 2 : streq(key, "note") ? 4 : 0;
        if (!field || (seen & field) || (length = spa_json_next(&object, &token)) <= 0) goto done;
        seen |= field;
        if (field == 1) { if (length != 1 || *token != '1') goto done; }
        else if (!parse_text(token, length, field == 2 ? label->display_name : label->note,
                            field == 2 ? sizeof(label->display_name) : sizeof(label->note))) goto done;
    }
    ok = length == 0 && seen == 7 && spa_json_next(&iter, &token) == 0;
done:
    free(data);
    if (!ok) { *label = (struct object_label){0}; return -EINVAL; }
    return 0;
}
static int make_directory(const char *path) {
    char *copy = xstrdup(path); int result = 0;
    for (char *p = copy + 1; ; p++) {
        if (*p && *p != '/') continue;
        char saved = *p; *p = 0;
        struct stat st;
        if (mkdir(copy, 0700) < 0 && errno != EEXIST) { result = -errno; break; }
        if (stat(copy, &st) < 0 || !S_ISDIR(st.st_mode)) { result = -ENOTDIR; break; }
        *p = saved; if (!saved) break;
    }
    free(copy); return result;
}
static int lock_directory(char **base) {
    *base = directory(); if (!*base) return -errno;
    int result = make_directory(*base); if (result < 0) return result;
    char *path; xasprintf(&path, "%s/.lock", *base);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600); free(path);
    if (fd < 0) return -errno;
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) { close(fd); return -EINVAL; }
    if (flock(fd, LOCK_EX | LOCK_NB) < 0) { result = errno == EWOULDBLOCK ? -EBUSY : -errno; close(fd); return result; }
    return fd;
}
struct cached_label {
    char kind[6], name[49]; struct object_label label;
    struct cached_label *next;
};
static struct cached_label *cache;
static unsigned cache_count;
static bool dirty;
static time_t last_refresh;

int labels_update(const char *kind, const char *name, bool note, const char *text) {
    CONFIG_WRITE_GUARD();
    if (!labels_valid_kind(kind) || !labels_valid_id(name) || !labels_valid_text(text, note ? LABEL_NOTE_LIMIT : LABEL_NAME_LIMIT)) return -EINVAL;
    char *base = NULL; int lock = lock_directory(&base), result;
    if (lock < 0) { free(base); return lock; }
    struct object_label label;
    result = labels_read(kind, name, &label); if (result < 0) goto done;
    strcpy(note ? label.note : label.display_name, text);
    char *path = labels_filename(kind, name);
    if (!*label.note && !*label.display_name) {
        result = unlink(path) < 0 && errno != ENOENT ? -errno : 0;
        free(path); dirty = result == 0; goto sync;
    }
    char *temporary, *display = json_quote(label.display_name), *remark = json_quote(label.note), *doc;
    xasprintf(&temporary, "%s/.label-XXXXXX", base);
    xasprintf(&doc, "{\"version\":1,\"display_name\":%s,\"note\":%s}\n", display, remark);
    free(display); free(remark);
    int fd = mkostemp(temporary, O_CLOEXEC);
    if (fd < 0) result = -errno;
    else {
        size_t length = strlen(doc), written = 0;
        while (written < length) {
            ssize_t n = write(fd, doc + written, length - written);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { result = n < 0 ? -errno : -EIO; break; }
            written += n;
        }
        if (result == 0 && fsync(fd) < 0) result = -errno;
        if (close(fd) < 0 && result == 0) result = -errno;
        if (result == 0 && rename(temporary, path) < 0) result = -errno;
    }
    if (result < 0) unlink(temporary); else dirty = true;
    free(doc); free(temporary); free(path);
sync:
    if (result == 0) {
        int fd = open(base, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) result = -errno;
        else { if (fsync(fd) < 0) result = -errno; close(fd); }
    }
done:
    close(lock); free(base); return result;
}
int labels_remove(const char *kind, const char *name) {
    CONFIG_WRITE_GUARD();
    char *path = labels_filename(kind, name); if (!path) return -errno;
    struct stat st;
    if (lstat(path, &st) < 0 && errno == ENOENT) { free(path); return 0; }
    char *base = NULL; int lock = lock_directory(&base), result;
    if (lock < 0) { free(base); free(path); return lock; }
    result = unlink(path) < 0 && errno != ENOENT ? -errno : 0;
    if (result == 0) {
        dirty = true;
        int fd = open(base, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) result = -errno;
        else { if (fsync(fd) < 0) result = -errno; close(fd); }
    }
    close(lock); free(base); free(path); return result;
}
const struct object_label *labels_get(const char *kind, const char *name) {
    static const struct object_label empty;
    if (!labels_valid_kind(kind) || !labels_valid_id(name)) return &empty;
    for (struct cached_label *p = cache; p; p = p->next)
        if (streq(kind, p->kind) && streq(name, p->name)) return &p->label;
    if (cache_count >= 2048) return &empty;
    struct cached_label *p = xcalloc(1, sizeof(*p));
    strcpy(p->kind, kind); strcpy(p->name, name); labels_read(kind, name, &p->label);
    p->next = cache; cache = p; cache_count++; return &p->label;
}
const char *labels_name(const char *kind, const char *name) {
    const struct object_label *label = labels_get(kind, name);
    return *label->display_name ? label->display_name : name;
}
const char *labels_node_display(const struct dict *props) {
    if (!streq(dict_get(props, "pipemixer.kind"), "bus")) return NULL;
    const struct object_label *label = labels_get("bus", dict_get(props, "pipemixer.group"));
    return *label->display_name ? label->display_name : NULL;
}
void labels_title(const char *kind, const char *name, char *text, size_t size) {
    const struct object_label *label = labels_get(kind, name);
    if (*label->display_name) snprintf(text, size, "%s (%s)", label->display_name, name);
    else snprintf(text, size, "%s", name);
}
bool labels_refresh(void) {
    time_t now = time(NULL); if (!dirty && now == last_refresh) return false;
    last_refresh = now; bool changed = dirty; dirty = false;
    for (struct cached_label *p = cache; p; p = p->next) {
        struct object_label next; labels_read(p->kind, p->name, &next);
        if (memcmp(&next, &p->label, sizeof(next))) { p->label = next; changed = true; }
    }
    return changed;
}
void labels_cleanup(void) {
    while (cache) { struct cached_label *next = cache->next; free(cache); cache = next; }
    cache_count = 0; dirty = false; last_refresh = 0;
}
