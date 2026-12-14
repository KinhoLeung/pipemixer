#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <spa/utils/json.h>

#include "automation.h"
#include "diagnostics.h"
#include "i18n.h"
#include "recorder.h"
#include "playback.h"
#include "route-rules.h"
#include "tui/monitors.h"
#include "tui/status.h"
#include "tui/text.h"
#include "macros.h"

static uint64_t last_poll;
static unsigned histories, recordings, seconds, fades;
static bool capture_unavailable, routing_running;
static const char *automation_state = "stopped";
static struct automation_reply *automation_reply;
static bool playback_active;
static struct playback_status playback;

static double number(struct spa_json *object, const char *key) {
    const char *value; int length = spa_json_object_find(object, key, &value);
    char text[64];
    if (length <= 0 || length >= (int)sizeof(text)) return 0;
    memcpy(text, value, length); text[length] = 0;
    return strtod(text, NULL);
}

bool tui_status_poll(void) {
    uint64_t now = diagnostics_now_ns();
    if (last_poll && now - last_poll < 1000000000ull) return false;
    last_poll = now;
    playback_active = playback_request(&(struct playback_request){.operation=PLAYBACK_STATUS}, &playback, 8) == 0;
    routing_running = route_rules_running();
    if (!automation_reply) automation_reply = calloc(1, sizeof(*automation_reply));
    int result = automation_reply ? automation_request(
        &(struct automation_request){.operation = AUTOMATION_STATUS}, automation_reply, 10) : -ENOMEM;
    automation_state = result == 0 ? "running"
        : result == -ENOENT || result == -ECONNREFUSED ? "stopped" : "unavailable";
    fades = 0;
    if (!result) {
        struct spa_json root = SPA_JSON_INIT(automation_reply->text, strlen(automation_reply->text)), object;
        if (spa_json_enter_object(&root, &object) > 0) fades = number(&object, "active_fades");
    }
    char names[16][49]; histories = capture_list(names, 16);
    recordings = seconds = 0; capture_unavailable = false;
    /* A stalled capture must not turn a status refresh into a long UI pause. */
    uint64_t deadline = diagnostics_now_ns() + 30000000ull;
    for (unsigned i = 0; i < histories; i++) {
        if (diagnostics_now_ns() >= deadline) { capture_unavailable = true; break; }
        struct capture_reply reply;
        if (capture_request(names[i], CAPTURE_STATUS, NULL, 0, 8, &reply) < 0) {
            capture_unavailable = true; continue;
        }
        struct spa_json root = SPA_JSON_INIT(reply.text, strlen(reply.text)), object;
        if (spa_json_enter_object(&root, &object) <= 0) { capture_unavailable = true; continue; }
        const char *value; bool recording = false;
        int length = spa_json_object_find(&object, "recording", &value);
        if (length > 0) spa_json_parse_bool(value, length, &recording);
        if (recording) {
            recordings++;
            unsigned duration = number(&object, "recorded_seconds");
            if (duration > seconds) seconds = duration;
        }
    }
    return true;
}

const char *tui_status_text_width(int width) {
    static char text[1024];
    char capture[256], jobs[80];
    if (capture_unavailable) snprintf(capture, sizeof(capture), "%s", tr("Recording status unavailable"));
    else if (recordings) snprintf(capture, sizeof(capture), tr("REC %u %02u:%02u cache %u"),
        recordings, seconds / 60, seconds % 60, histories);
    else snprintf(capture, sizeof(capture), tr("REC off | cache %u"), histories);
    if (playback_active) {
        size_t at = strlen(capture);
        unsigned pos = playback.position / playback.rate, duration = playback.frames / playback.rate;
        snprintf(capture + at, sizeof(capture) - at, tr(" | PLAY %s %02u:%02u/%02u:%02u"),
            tr(*playback.error ? "error" : playback.ended ? "finished" : playback.paused ? "paused" : "playing"),
            pos / 60, pos % 60, duration / 60, duration % 60);
    }
    if (fades) snprintf(jobs, sizeof(jobs), tr("Automation: %s (%u fades)"), tr(automation_state), fades);
    else snprintf(jobs, sizeof(jobs), tr("Automation: %s"), tr(automation_state));
    char base[512]; snprintf(base, sizeof(base), "%s |  | %s | %s: %s", capture, jobs,
        tr("Routing"), tr(routing_running ? "running" : "stopped"));
    snprintf(text, sizeof(text), "%s | %s | %s | %s: %s", capture, monitor_ui_status_width(MAX(1, width - tui_text_width(base))), jobs,
        tr("Routing"), tr(routing_running ? "running" : "stopped"));
    return text;
}
const char *tui_status_text(void) { return tui_status_text_width(1000); }

void tui_status_cleanup(void) {
    free(automation_reply); automation_reply = NULL; last_poll = 0;
}
