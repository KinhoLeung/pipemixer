#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <spa/utils/json.h>
#include "recording-session.h"
#include "utils.h"

static bool integer(struct spa_json *o, const char *key, uint64_t maximum, uint64_t *out) {
    const char *v; int n = spa_json_object_find(o, key, &v);
    if (n <= 0 || n > 20) return false;
    uint64_t number = 0;
    for (int i = 0; i < n; i++) {
        if (v[i] < '0' || v[i] > '9' || (uint64_t)(v[i] - '0') > maximum
            || number > (maximum - (unsigned)(v[i] - '0')) / 10) return false;
        number = number * 10 + v[i] - '0';
    }
    *out = number; return true;
}
static bool string(struct spa_json *o, const char *key, char *out, size_t size) {
    const char *v; int n = spa_json_object_find(o, key, &v);
    char decoded[4096];
    if (n <= 0 || !spa_json_is_string(v, n) || spa_json_parse_stringn(v, n, decoded, sizeof(decoded)) <= 0
        || strlen(decoded) >= size) return false;
    strcpy(out, decoded); return true;
}
int recorded_session_load(const char *directory, struct recorded_session *s) {
    memset(s, 0, sizeof(*s));
    char *absolute = realpath(directory, NULL);
    if (!absolute) return -errno;
    if (strlen(absolute) >= sizeof(s->directory)) { free(absolute); return -ENAMETOOLONG; }
    strcpy(s->directory, absolute); free(absolute);
    int dir = open(s->directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) return -errno;
    int fd = openat(dir, "session.json", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    close(dir); if (fd < 0) return -errno;
    struct stat st; int result = -EINVAL;
    char *text = NULL;
    if (fstat(fd, &st) < 0) { result = -errno; goto out; }
    if (!S_ISREG(st.st_mode) || st.st_size < 2 || st.st_size > 65536) goto out;
    text = calloc(st.st_size + 1, 1); if (!text) { result = -ENOMEM; goto out; }
    size_t at = 0;
    while (at < (size_t)st.st_size) {
        ssize_t n = read(fd, text + at, st.st_size - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { result = -EIO; goto out; } at += n;
    }
    struct spa_json validation = SPA_JSON_INIT(text, at); const char *value;
    int token = spa_json_next(&validation, &value);
    if (token <= 0 || !spa_json_is_object(value, token)) goto out;
    int length = spa_json_container_len(&validation, value, token);
    if (length <= 0 || (size_t)(value - text) + length > at) goto out;
    for (size_t i = (value - text) + length; i < at; i++) if (!strchr(" \t\r\n", text[i])) goto out;
    struct spa_json root = SPA_JSON_INIT(text, at), object;
    uint64_t version, rate, channels, start, end;
    char format[32];
    if (spa_json_enter_object(&root, &object) <= 0
        || !integer(&object, "version", 1, &version) || version != 1
        || !integer(&object, "rate", 48000, &rate) || rate != 48000
        || !integer(&object, "channels_per_track", 2, &channels) || channels != 2
        || !integer(&object, "frames_per_track", INT64_MAX / 8, &s->frames)
        || !integer(&object, "start_frame", INT64_MAX / 8, &start)
        || !integer(&object, "end_frame", INT64_MAX / 8, &end) || end < start || end - start != s->frames
        || !string(&object, "sample_format", format, sizeof(format)) || strcmp(format, "float32-le")
        || !string(&object, "mode", s->mode, sizeof(s->mode))) goto out;
    s->rate = rate;
    if (!strcmp(s->mode, "history")) {
        s->complete = true; s->parts = 1; s->segment_frames = s->frames;
    } else if (!strcmp(s->mode, "recording")) {
        const char *v; int n = spa_json_object_find(&object, "complete", &v);
        uint64_t parts, last;
        if (n <= 0 || spa_json_parse_bool(v, n, &s->complete) < 0
            || !integer(&object, "parts", UINT_MAX, &parts) || !parts
            || !integer(&object, "segment_frames", (UINT32_MAX - 48) / 8, &s->segment_frames) || !s->segment_frames
            || !integer(&object, "last_part_frames", s->segment_frames, &last)
            || (parts - 1) > s->frames / s->segment_frames
            || (parts - 1) * s->segment_frames + last != s->frames
            || !string(&object, "error", s->error, sizeof(s->error))) goto out;
        s->parts = parts;
    } else goto out;
    char key[128]; const char *v; int n;
    while ((n = spa_json_object_next(&object, key, sizeof(key), &v)) > 0) {
        if (strcmp(key, "tracks")) continue;
        struct spa_json tracks;
        if (!spa_json_is_array(v, n)) goto out;
        spa_json_enter(&object, &tracks);
        while ((n = spa_json_next(&tracks, &v)) > 0) {
            if (s->count == CAPTURE_TRACK_LIMIT) goto out;
            struct spa_json track;
            uint64_t index; char pattern[64], expected[64];
            snprintf(expected, sizeof(expected), "track%02u-part%%04u.wav", s->count + 1);
            if (!spa_json_is_object(v, n)) goto out;
            spa_json_enter(&tracks, &track);
            if (!integer(&track, "index", CAPTURE_TRACK_LIMIT, &index) || index != s->count + 1
                || !string(&track, "source", s->tracks[s->count].source, sizeof(s->tracks[0].source))
                || !*s->tracks[s->count].source
                || !string(&track, "file_pattern", pattern, sizeof(pattern)) || strcmp(pattern, expected)
                || !integer(&track, "gap_frames", INT64_MAX, &s->tracks[s->count].gaps)) goto out;
            s->count++;
        }
        if (n < 0 || !s->count) goto out;
        result = 0; break;
    }
out: free(text); close(fd); return result;
}
static int compare(const void *a, const void *b) {
    return strcmp(((const struct recorded_entry *)b)->directory, ((const struct recorded_entry *)a)->directory);
}
void recorded_sessions_free(struct recorded_entry *entries, unsigned count) {
    for (unsigned i = 0; i < count; i++) { free(entries[i].directory); free(entries[i].session); }
    free(entries);
}
int recorded_sessions_list(const char *directory, struct recorded_entry **out, unsigned *count) {
    *out = NULL; *count = 0;
    DIR *dir = opendir(directory);
    if (!dir) return errno == ENOENT ? 0 : -errno;
    struct recorded_entry *entries = NULL; int result = 0; struct dirent *de;
    while ((de = readdir(dir))) {
        if (*de->d_name == '.') continue;
        struct stat st;
        if (fstatat(dirfd(dir), de->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0 || !S_ISDIR(st.st_mode)) continue;
        char path[4096];
        if (snprintf(path, sizeof(path), "%s/%s", directory, de->d_name) >= (int)sizeof(path)) { result = -ENAMETOOLONG; break; }
        char manifest[4120]; snprintf(manifest, sizeof(manifest), "%s/session.json", path);
        if (lstat(manifest, &st) < 0) continue;
        if (*count == 4096) { result = -E2BIG; break; }
        struct recorded_entry *next = realloc(entries, (*count + 1) * sizeof(*next));
        if (!next) { result = -ENOMEM; break; } entries = next;
        struct recorded_entry *entry = &entries[*count]; *entry = (struct recorded_entry){0};
        entry->directory = strdup(path); entry->session = calloc(1, sizeof(*entry->session));
        (*count)++;
        if (!entry->directory || !entry->session) { result = -ENOMEM; break; }
        entry->result = recorded_session_load(path, entry->session);
    }
    closedir(dir);
    if (result < 0) { recorded_sessions_free(entries, *count); *count = 0; return result; }
    qsort(entries, *count, sizeof(*entries), compare); *out = entries; return 0;
}
static unsigned get16(const unsigned char *p) { return p[0] | (unsigned)p[1] << 8; }
static uint32_t get32(const unsigned char *p) { return get16(p) | (uint32_t)get16(p + 2) << 16; }
int recorded_part_open(int dir, const struct recorded_session *s, unsigned track, unsigned part, uint64_t *offset) {
    if (track >= s->count || !part || part > s->parts) return -EINVAL;
    char name[80]; snprintf(name, sizeof(name), "track%02u-part%04u.wav", track + 1, part);
    int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -errno;
    struct stat st; unsigned char h[56];
    uint64_t frames = part == s->parts ? s->frames - (uint64_t)(part - 1) * s->segment_frames : s->segment_frames;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || pread(fd, h, sizeof(h), 0) != sizeof(h)
        || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVEfmt ", 8) || get32(h + 16) != 16
        || get16(h + 20) != 3 || get16(h + 22) != 2 || get32(h + 24) != s->rate
        || get32(h + 28) != s->rate * 8 || get16(h + 32) != 8 || get16(h + 34) != 32
        || memcmp(h + 36, "fact", 4) || get32(h + 40) != 4 || memcmp(h + 48, "data", 4)
        || frames > (UINT32_MAX - 48) / 8 || get32(h + 44) != frames
        || get32(h + 52) != frames * 8 || get32(h + 4) != frames * 8 + 48
        || (uint64_t)st.st_size != 56 + frames * 8) { close(fd); return -EINVAL; }
    *offset = 56; return fd;
}
void recorded_session_print(FILE *out, const struct recorded_session *s, bool json) {
    if (!json) {
        fprintf(out, "%s | %.3f s | %u tracks | %s%s%s\n", s->directory, s->frames / (double)s->rate,
            s->count, s->complete ? "complete" : "unfinished", *s->error ? " | " : "", s->error);
        for (unsigned i = 0; i < s->count; i++) fprintf(out, "  %u %s | gaps %"PRIu64"\n", i + 1, s->tracks[i].source, s->tracks[i].gaps);
        return;
    }
    char *directory = json_quote(s->directory), *error = json_quote(s->error);
    fprintf(out, "{\"directory\":%s,\"mode\":\"%s\",\"complete\":%s,\"rate\":%u,\"frames_per_track\":%"PRIu64",\"duration_seconds\":%.6f,\"parts\":%u,\"error\":%s,\"tracks\":[",
        directory, s->mode, s->complete ? "true" : "false", s->rate, s->frames, s->frames / (double)s->rate, s->parts, error);
    free(directory); free(error);
    for (unsigned i = 0; i < s->count; i++) {
        char *source = json_quote(s->tracks[i].source);
        fprintf(out, "%s{\"index\":%u,\"source\":%s,\"gap_frames\":%"PRIu64"}", i ? "," : "", i + 1, source, s->tracks[i].gaps); free(source);
    }
    fputs("]}", out);
}
int recorded_library_cli(const char *command, const char *directory, bool json) {
    if (!strcmp(command, "recording-info")) {
        struct recorded_session s; int r = recorded_session_load(directory, &s);
        if (r < 0) { fprintf(stderr, "pipemixer: cannot read recording: %s\n", strerror(-r)); return 1; }
        recorded_session_print(stdout, &s, json); if (json) putchar('\n'); return 0;
    }
    char *base = directory ? strdup(directory) : capture_default_directory();
    if (!base) return 1;
    struct recorded_entry *entries; unsigned count;
    int r = recorded_sessions_list(base, &entries, &count); free(base);
    if (r < 0) { fprintf(stderr, "pipemixer: cannot list recordings: %s\n", strerror(-r)); return 1; }
    if (json) putchar('[');
    for (unsigned i = 0; i < count; i++) {
        if (json && i) putchar(',');
        if (!entries[i].result) recorded_session_print(stdout, entries[i].session, json);
        else if (json) { char *path = json_quote(entries[i].directory); printf("{\"directory\":%s,\"error\":\"Invalid session metadata\"}", path); free(path); }
        else printf("%s | invalid metadata\n", entries[i].directory);
    }
    if (json) puts("]");
    recorded_sessions_free(entries, count); return 0;
}
