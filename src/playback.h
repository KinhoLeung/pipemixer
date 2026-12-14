#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "recorder.h"

enum playback_operation { PLAYBACK_STATUS, PLAYBACK_STOP, PLAYBACK_PAUSE, PLAYBACK_SEEK, PLAYBACK_LOOP, PLAYBACK_MUTE };
struct playback_request {
    unsigned operation, track;
    bool enabled;
    double seconds, end_seconds;
};
struct playback_status {
    int result;
    bool paused, ended, loop;
    unsigned pid, rate, count, mute_mask;
    uint64_t frames, position, loop_start, loop_end, underruns, invalid_samples, clipped_samples;
    unsigned rss_kb;
    double cpu_percent;
    char directory[4096], target[512], error[256];
};
int playback_request(const struct playback_request *request, struct playback_status *reply, unsigned timeout);
int playback_worker(const char *directory, const char *target, int ready_fd);
int playback_start(const char *directory, const char *target, unsigned timeout);
int playback_cli(const char *command, const char *directory, const char *target,
                 const struct playback_request *request, bool json, unsigned timeout);
