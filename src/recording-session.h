#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "recorder.h"

/* The on-disk, shared timeline written by recorder.c (version 1). */
struct recorded_session {
    char directory[4096], mode[16], error[256];
    bool complete;
    unsigned rate, count, parts;
    uint64_t frames, segment_frames;
    struct { char source[512]; uint64_t gaps; } tracks[CAPTURE_TRACK_LIMIT];
};
struct recorded_entry { char *directory; struct recorded_session *session; int result; };
int recorded_session_load(const char *directory, struct recorded_session *session);
int recorded_sessions_list(const char *directory, struct recorded_entry **entries, unsigned *count);
void recorded_sessions_free(struct recorded_entry *entries, unsigned count);
void recorded_session_print(FILE *out, const struct recorded_session *session, bool json);
/* Validates the current part and returns an fd and PCM data offset. */
int recorded_part_open(int directory_fd, const struct recorded_session *session,
                       unsigned track, unsigned part, uint64_t *data_offset);
int recorded_library_cli(const char *command, const char *directory, bool json);
