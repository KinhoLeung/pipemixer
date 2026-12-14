#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <spa/param/audio/raw-utils.h>
#include "playback.h"
#include "recording-session.h"
#include "diagnostics.h"
#include "eventloop.h"
#include "pw/common.h"
#include "pw/graph.h"
#include "utils.h"

#define BLOCK 1024u
#define QUEUE 16u
#define MAGIC 0x504d5031u
struct message { unsigned magic; struct playback_request request; };
struct ready_message { int result; char error[256]; };
struct block {
    unsigned generation, frames;
    uint64_t frame, loop_start, loop_end;
    bool end;
    float pcm[CAPTURE_TRACK_LIMIT][BLOCK * 2];
};
struct player {
    struct recorded_session session;
    char target[512], serial[32], socket_path[108], error[256];
    int server, lock, dir, ready_fd, sync_seq;
    bool owns_socket, ready, connected, activated, writer_started, registry_ready;
    unsigned draining_generation;
    uint64_t deadline, cpu_at, cpu_ns;
    double cpu_percent;
    struct pw_stream *stream;
    struct spa_source *io, *timer, *signals[2];
    struct event_hook *hook;
    pthread_t writer;
    pthread_mutex_t mutex;
    uint64_t seek, loop_start, loop_end;
    bool loop;
    atomic_bool shutdown, paused, format_ok;
    atomic_uint generation, position_generation, ended_generation, mute_mask;
    atomic_uint read_index, write_index;
    atomic_int io_error;
    atomic_uint_fast64_t position, underruns, invalid_samples, clipped_samples;
    /* Only the realtime callback owns offset. Ring slots have one writer and one reader. */
    unsigned offset;
    struct block *queue;
};
static int runtime_path(char *path, size_t size, const char *suffix) {
    const char *runtime = getenv("XDG_RUNTIME_DIR"); struct stat st;
    if (!runtime || !*runtime) return -ENOENT;
    if (lstat(runtime, &st) < 0) return -errno;
    if (!S_ISDIR(st.st_mode) || st.st_uid != getuid()) return -EPERM;
    const char *config = getenv("XDG_CONFIG_HOME") ?: getenv("HOME");
    uint64_t hash = 1469598103934665603ull;
    for (const char *p = config ?: ""; *p; p++) { hash ^= (unsigned char)*p; hash *= 1099511628211ull; }
    int n = snprintf(path, size, "%s/pipemixer-playback-%016"PRIx64"%s", runtime, hash, suffix);
    return n < 0 || (size_t)n >= size ? -ENAMETOOLONG : 0;
}
int playback_request(const struct playback_request *request, struct playback_status *reply, unsigned timeout) {
    memset(reply, 0, sizeof(*reply));
    char path[108]; int result = runtime_path(path, sizeof(path), ".sock");
    if (result < 0) return result;
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -errno;
    struct timeval tv = {.tv_sec = timeout / 1000, .tv_usec = timeout % 1000 * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)); setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_un addr = {.sun_family = AF_UNIX}; strcpy(addr.sun_path, path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { result = -errno; goto out; }
    struct message message = {.magic = MAGIC, .request = *request};
    if (send(fd, &message, sizeof(message), MSG_NOSIGNAL) != sizeof(message)) { result = -EIO; goto out; }
    if (recv(fd, reply, sizeof(*reply), MSG_TRUNC) != sizeof(*reply)) { result = -EIO; goto out; }
    reply->directory[sizeof(reply->directory)-1] = 0; reply->target[sizeof(reply->target)-1] = 0; reply->error[sizeof(reply->error)-1] = 0;
    result = reply->result;
out: close(fd); return result;
}
static void ready(struct player *p, int result, const char *error) {
    if (p->ready_fd < 0) return;
    struct ready_message message = {.result = result}; snprintf(message.error, sizeof(message.error), "%s", error ?: "");
    ssize_t n = write(p->ready_fd, &message, sizeof(message)); (void)n;
    close(p->ready_fd); p->ready_fd = -1;
}
static void fail(struct player *p, const char *error) {
    if (!*p->error) snprintf(p->error, sizeof(p->error), "%s", error);
    atomic_store(&p->paused, true);
    if (p->stream) pw_stream_set_active(p->stream, false);
    ready(p, -EIO, p->error);
}
static uint64_t position(struct player *p) {
    unsigned gen = atomic_load(&p->generation);
    return atomic_load(&p->position_generation) == gen ? atomic_load(&p->position) : p->seek;
}
static int reset_timeline(struct spa_loop *loop, bool async, uint32_t seq,
                          const void *data, size_t size, void *user_data) {
    struct player *p = user_data;
    unsigned gen = atomic_fetch_add(&p->generation, 1) + 1;
    p->offset = 0;
    atomic_store_explicit(&p->read_index, atomic_load_explicit(&p->write_index, memory_order_acquire), memory_order_release);
    atomic_store(&p->position, p->seek); atomic_store(&p->position_generation, gen);
    if (p->seek == p->session.frames) atomic_store(&p->ended_generation, gen);
    return 0;
}
static void reposition(struct player *p, uint64_t frame) {
    pthread_mutex_lock(&p->mutex);
    p->seek = frame;
    /* Reset the consumer on its own data loop, including when paused. The
     * producer cannot publish a new generation until this reset completes. */
    struct pw_loop *loop = p->stream ? pw_stream_get_data_loop(p->stream) : NULL;
    if (loop) pw_loop_invoke(loop, reset_timeline, 0, NULL, 0, true, p);
    else reset_timeline(NULL, false, 0, NULL, 0, p);
    pthread_mutex_unlock(&p->mutex);
    p->draining_generation = 0;
    if (p->stream) pw_stream_flush(p->stream, false);
}
static bool seconds_frame(double seconds, unsigned rate, uint64_t maximum, uint64_t *frame) {
    if (!isfinite(seconds) || seconds < 0 || seconds > maximum / (double)rate) return false;
    *frame = llround(seconds * rate); return *frame <= maximum;
}
static void status(struct player *p, struct playback_status *s) {
    *s = (struct playback_status){.pid = getpid(), .rate = p->session.rate, .count = p->session.count, .frames = p->session.frames,
        .position = position(p), .paused = atomic_load(&p->paused), .ended = atomic_load(&p->ended_generation) == atomic_load(&p->generation),
        .mute_mask = atomic_load(&p->mute_mask), .loop = p->loop, .loop_start = p->loop_start, .loop_end = p->loop_end,
        .underruns = atomic_load(&p->underruns), .invalid_samples = atomic_load(&p->invalid_samples),
        .clipped_samples = atomic_load(&p->clipped_samples), .cpu_percent = p->cpu_percent};
    snprintf(s->directory, sizeof(s->directory), "%s", p->session.directory);
    snprintf(s->target, sizeof(s->target), "%s", p->target);
    snprintf(s->error, sizeof(s->error), "%s", p->error);
    FILE *f = fopen("/proc/self/statm", "r"); unsigned long pages, rss;
    if (f) { if (fscanf(f, "%lu %lu", &pages, &rss) == 2) s->rss_kb = rss * (unsigned long)sysconf(_SC_PAGESIZE) / 1024; fclose(f); }
}
static void accept_request(void *data, int fd, uint32_t mask) {
    struct player *p = data; int client;
    while ((client = accept4(fd, NULL, NULL, SOCK_CLOEXEC)) >= 0) {
        struct timeval tv = {.tv_usec = 10000}; setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)); setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        struct message m; struct ucred cred; socklen_t size = sizeof(cred);
        int result = 0; ssize_t n = recv(client, &m, sizeof(m), MSG_TRUNC);
        if (getsockopt(client, SOL_SOCKET, SO_PEERCRED, &cred, &size) < 0 || cred.uid != getuid()
            || n != sizeof(m) || m.magic != MAGIC || m.request.operation > PLAYBACK_MUTE) result = -EINVAL;
        else {
            struct playback_request *r = &m.request; uint64_t frame, end;
            switch (r->operation) {
            case PLAYBACK_STATUS: case PLAYBACK_STOP: break;
            case PLAYBACK_PAUSE:
                if (*p->error || !p->ready) { result = -EIO; break; }
                if (!r->enabled && atomic_load(&p->ended_generation) == atomic_load(&p->generation)) reposition(p, p->loop ? p->loop_start : 0);
                atomic_store(&p->paused, r->enabled);
                pw_stream_set_active(p->stream, !r->enabled); break;
            case PLAYBACK_SEEK:
                if (!seconds_frame(r->seconds, p->session.rate, p->session.frames, &frame)) { result = -ERANGE; break; }
                if (p->loop && (frame < p->loop_start || frame >= p->loop_end)) { result = -ERANGE; break; }
                reposition(p, frame);
                if (!atomic_load(&p->paused) && !*p->error) pw_stream_set_active(p->stream, true);
                break;
            case PLAYBACK_LOOP:
                if (r->enabled && (!seconds_frame(r->seconds, p->session.rate, p->session.frames, &frame)
                    || !seconds_frame(r->end_seconds, p->session.rate, p->session.frames, &end) || end <= frame)) { result = -ERANGE; break; }
                if (!r->enabled) { frame = 0; end = p->session.frames; }
                uint64_t at = position(p);
                pthread_mutex_lock(&p->mutex); p->loop = r->enabled; p->loop_start = frame; p->loop_end = end; pthread_mutex_unlock(&p->mutex);
                reposition(p, !r->enabled || (at >= frame && at < end) ? at : frame);
                if (!atomic_load(&p->paused) && !*p->error) pw_stream_set_active(p->stream, true);
                break;
            case PLAYBACK_MUTE:
                if (!r->track || r->track > p->session.count) { result = -ERANGE; break; }
                if (r->enabled) atomic_fetch_or(&p->mute_mask, 1u << (r->track - 1));
                else atomic_fetch_and(&p->mute_mask, ~(1u << (r->track - 1)));
                break;
            }
        }
        struct playback_status reply; status(p, &reply); reply.result = result;
        n = send(client, &reply, sizeof(reply), MSG_NOSIGNAL); (void)n; close(client);
        if (!result && m.request.operation == PLAYBACK_STOP) { pw_main_loop_quit(main_loop); break; }
    }
}
static int read_pcm(struct player *p, int *fd, unsigned *part_open, unsigned track,
                    uint64_t from, unsigned frames, float *pcm) {
    if (from > p->session.frames || frames > p->session.frames - from) return -EINVAL;
    unsigned at = 0;
    while (at < frames) {
        uint64_t frame = from + at;
        unsigned part = frame / p->session.segment_frames + 1;
        uint64_t offset = 56, part_frame = frame % p->session.segment_frames;
        if (*part_open != part) {
            if (*fd >= 0) close(*fd);
            *fd = recorded_part_open(p->dir, &p->session, track, part, &offset);
            if (*fd < 0) return *fd;
            *part_open = part;
        }
        unsigned n = frames - at;
        if (n > p->session.segment_frames - part_frame) n = p->session.segment_frames - part_frame;
        size_t bytes = n * 8, done = 0;
        while (done < bytes) {
            ssize_t r = pread(*fd, (char *)(pcm + at * 2) + done, bytes - done, offset + part_frame * 8 + done);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) return r < 0 ? -errno : -EIO;
            done += r;
        }
        at += n;
    }
    uint64_t invalid = 0;
    for (unsigned i = 0; i < frames * 2; i++) if (!isfinite(pcm[i])) { pcm[i] = 0; invalid++; }
    if (invalid) atomic_fetch_add(&p->invalid_samples, invalid);
    return 0;
}
static void *reader(void *data) {
    struct player *p = data; int fds[CAPTURE_TRACK_LIMIT]; unsigned parts[CAPTURE_TRACK_LIMIT] = {0};
    for (unsigned i = 0; i < CAPTURE_TRACK_LIMIT; i++) fds[i] = -1;
    unsigned gen = 0; uint64_t cursor = 0; bool sent_end = false;
    while (!atomic_load(&p->shutdown)) {
        bool loop; uint64_t a, b;
        pthread_mutex_lock(&p->mutex);
        unsigned wanted = atomic_load(&p->generation);
        if (gen != wanted) { gen = wanted; cursor = p->seek; sent_end = false; }
        loop = p->loop; a = p->loop_start; b = p->loop_end;
        pthread_mutex_unlock(&p->mutex);
        if (loop && (cursor < a || cursor >= b)) cursor = a;
        unsigned w = atomic_load_explicit(&p->write_index, memory_order_relaxed), r = atomic_load_explicit(&p->read_index, memory_order_acquire);
        if (w - r == QUEUE || sent_end || atomic_load(&p->io_error)) { struct timespec t = {.tv_nsec = 5000000}; nanosleep(&t, NULL); continue; }
        struct block *block = &p->queue[w % QUEUE];
        block->generation = gen; block->frame = cursor; block->end = cursor == p->session.frames; block->frames = 0;
        block->loop_start = a; block->loop_end = loop ? b : 0;
        if (block->end) sent_end = true;
        else {
            unsigned part = cursor / p->session.segment_frames + 1;
            uint64_t part_start = (uint64_t)(part - 1) * p->session.segment_frames;
            uint64_t remaining = p->session.frames - cursor;
            if (remaining > p->session.segment_frames - (cursor - part_start)) remaining = p->session.segment_frames - (cursor - part_start);
            if (loop && remaining > b - cursor) remaining = b - cursor;
            unsigned frames = remaining > BLOCK ? BLOCK : remaining;
            bool short_loop = loop && b - a < BLOCK;
            if (short_loop) frames = BLOCK;
            int result = 0;
            for (unsigned i = 0; i < p->session.count; i++) {
                float *pcm = block->pcm[i];
                if (short_loop) {
                    /* Read one cycle (possibly spanning parts), then repeat it
                     * in memory. Even a one-frame loop supplies a full block. */
                    unsigned first = b - cursor, cycle = b - a;
                    result = read_pcm(p, &fds[i], &parts[i], i, cursor, first, pcm);
                    if (!result && first < cycle) result = read_pcm(p, &fds[i], &parts[i], i, a, cycle - first, pcm + first * 2);
                    for (unsigned copied = cycle; !result && copied < frames;) {
                        unsigned n = frames - copied; if (n > copied) n = copied;
                        memcpy(pcm + copied * 2, pcm, n * 8); copied += n;
                    }
                } else result = read_pcm(p, &fds[i], &parts[i], i, cursor, frames, pcm);
                if (result < 0) break;
            }
            if (result < 0) { atomic_store(&p->io_error, result); continue; }
            block->frames = frames; cursor += frames;
            if (loop && cursor >= b) cursor = a + (cursor - a) % (b - a);
        }
        atomic_store_explicit(&p->write_index, w + 1, memory_order_release);
    }
    for (unsigned i = 0; i < CAPTURE_TRACK_LIMIT; i++) if (fds[i] >= 0) close(fds[i]);
    return NULL;
}
static void process(void *data) {
    struct player *p = data; struct pw_buffer *buffer = pw_stream_dequeue_buffer(p->stream);
    if (!buffer) return;
    if (!buffer->buffer->n_datas) { pw_stream_queue_buffer(p->stream, buffer); return; }
    struct spa_data *audio = &buffer->buffer->datas[0];
    if (!audio->data || !audio->chunk) { pw_stream_queue_buffer(p->stream, buffer); return; }
    unsigned frames = audio->maxsize / 8;
    if (buffer->requested && buffer->requested < frames) frames = buffer->requested;
    float *pcm = audio->data; memset(pcm, 0, frames * 8);
    unsigned at = 0; uint64_t clipped = 0;
    unsigned gen = atomic_load(&p->generation);
    if (!atomic_load(&p->paused) && atomic_load(&p->format_ok) && !atomic_load(&p->io_error)
        && atomic_load(&p->ended_generation) != gen) {
        unsigned r = atomic_load_explicit(&p->read_index, memory_order_relaxed);
        while (at < frames) {
            unsigned w = atomic_load_explicit(&p->write_index, memory_order_acquire);
            if (r == w) { atomic_fetch_add(&p->underruns, 1); break; }
            struct block *block = &p->queue[r % QUEUE];
            if (block->generation != gen) { r++; p->offset = 0; atomic_store_explicit(&p->read_index, r, memory_order_release); continue; }
            if (block->end) {
                atomic_store(&p->position, p->session.frames); atomic_store(&p->position_generation, gen);
                atomic_store(&p->ended_generation, gen); break;
            }
            unsigned n = block->frames - p->offset; if (n > frames - at) n = frames - at;
            unsigned muted = atomic_load(&p->mute_mask);
            for (unsigned i = 0; i < n * 2; i++) {
                double sample = 0;
                for (unsigned t = 0; t < p->session.count; t++) if (!(muted & (1u << t))) sample += block->pcm[t][p->offset * 2 + i];
                if (sample > 1) { sample = 1; clipped++; } else if (sample < -1) { sample = -1; clipped++; }
                pcm[at * 2 + i] = sample;
            }
            at += n; p->offset += n;
            uint64_t at_frame = block->frame + p->offset;
            if (block->loop_end && at_frame >= block->loop_end) at_frame = block->loop_start + (at_frame - block->loop_start) % (block->loop_end - block->loop_start);
            atomic_store(&p->position, at_frame); atomic_store(&p->position_generation, gen);
            if (p->offset == block->frames) { r++; p->offset = 0; atomic_store_explicit(&p->read_index, r, memory_order_release); }
            if (atomic_load(&p->generation) != gen) break;
        }
    }
    if (clipped) atomic_fetch_add(&p->clipped_samples, clipped);
    audio->chunk->offset = 0; audio->chunk->stride = 8; audio->chunk->size = frames * 8;
    buffer->size = frames;
    pw_stream_queue_buffer(p->stream, buffer);
}
static void state_changed(void *data, enum pw_stream_state old, enum pw_stream_state state, const char *error) {
    struct player *p = data;
    if (state == PW_STREAM_STATE_ERROR) fail(p, error ?: "Playback stream failed");
    if (state == PW_STREAM_STATE_STREAMING && !p->ready) { p->ready = true; ready(p, 0, NULL); }
}
static void format_changed(void *data, uint32_t id, const struct spa_pod *pod) {
    struct player *p = data; if (id != SPA_PARAM_Format) return;
    struct spa_audio_info_raw info = {0};
    atomic_store(&p->format_ok, pod && spa_format_audio_raw_parse(pod, &info) >= 0
        && info.format == SPA_AUDIO_FORMAT_F32 && info.rate == p->session.rate && info.channels == 2);
}
static void drained(void *data) {
    struct player *p = data;
    if (p->draining_generation == atomic_load(&p->generation)) pw_stream_set_active(p->stream, false);
}
static const struct pw_stream_events stream_events = {.version = PW_VERSION_STREAM_EVENTS,
    .process = process, .state_changed = state_changed, .param_changed = format_changed, .drained = drained};
static int connect_output(struct player *p) {
    if (!*p->target) snprintf(p->target, sizeof(p->target), "%s", pipewire_get_default(DEFAULT_AUDIO_SINK) ?: "");
    uint32_t id;
    if (!*p->target || graph_resolve_node(p->target, &id) < 0) return -ENOENT;
    const struct graph_node *node = graph_node_find(id);
    const char *cls = dict_get(&node->props, PW_KEY_MEDIA_CLASS), *name = graph_node_name(id);
    const char *serial = dict_get(&node->props, PW_KEY_OBJECT_SERIAL);
    if (!cls || (strcmp(cls, "Audio/Sink") && strcmp(cls, "Audio/Duplex")) || !serial
        || !graph_node_has_ports(id, PW_DIRECTION_INPUT) || !name || strlen(name) >= sizeof(p->target)) return -EINVAL;
    strcpy(p->target, name); snprintf(p->serial, sizeof(p->serial), "%s", serial);
    struct pw_properties *props = pw_properties_new(PW_KEY_NODE_NAME, "pipemixer.playback",
        PW_KEY_MEDIA_NAME, "PipeMixer multitrack playback", PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback",
        PW_KEY_TARGET_OBJECT, p->serial, PW_KEY_NODE_DONT_RECONNECT, "true", "node.dont-fallback", "true",
        "state.restore-props", "false", "state.restore-target", "false", "pipemixer.internal", "true", PW_KEY_NODE_VIRTUAL, "true", NULL);
    p->stream = pw_stream_new_simple(event_loop, "PipeMixer multitrack playback", props, &stream_events, p);
    if (!p->stream) return -errno;
    uint8_t storage[512]; struct spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    const struct spa_pod *pod = spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat,
        &SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_F32, .rate = p->session.rate, .channels = 2,
                                .position = {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR}));
    return pw_stream_connect(p->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
        PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS
        | PW_STREAM_FLAG_DONT_RECONNECT | PW_STREAM_FLAG_INACTIVE, &pod, 1);
}
static void stop(void *data, int signal) { pw_main_loop_quit(main_loop); }
static void server_error(int code, const char *message, void *data) {
    if (code == -EPIPE || code == -ECONNRESET || code == -ENOTCONN) { fail(data, "PipeWire disconnected"); pw_main_loop_quit(main_loop); }
}
static void synchronized(int seq, void *data) {
    struct player *p = data;
    if (seq == p->sync_seq) p->registry_ready = true;
}
static const struct pipewire_events pipewire_events = {.error = server_error, .sync = synchronized};
static void tick(void *data, uint64_t count) {
    struct player *p = data; uint64_t now = diagnostics_now_ns();
    if (!p->connected && p->registry_ready && graph_ready() && atomic_load(&p->write_index)
        && (*p->target || pipewire_get_default(DEFAULT_AUDIO_SINK))) {
        int r = connect_output(p); p->connected = true;
        if (r < 0) { fail(p, r == -ENOENT ? "Playback output is unavailable" : "Playback target must be an audio output device"); pw_main_loop_quit(main_loop); return; }
    }
    if (p->stream && !p->activated && pw_stream_get_state(p->stream, NULL) == PW_STREAM_STATE_PAUSED) {
        p->activated = true; pw_stream_set_active(p->stream, true);
    }
    if (p->connected && !*p->error) {
        uint32_t id; const struct graph_node *node = graph_resolve_node(p->target, &id) == 0 ? graph_node_find(id) : NULL;
        if (!node || strcmp(dict_get(&node->props, PW_KEY_OBJECT_SERIAL) ?: "", p->serial)) fail(p, "Playback output disconnected; stop and choose an available output");
    }
    int io_error = atomic_load(&p->io_error);
    if (io_error && !*p->error) { char text[256]; snprintf(text, sizeof(text), "Cannot read recording audio: %s", strerror(-io_error)); fail(p, text); }
    if (!p->ready && now >= p->deadline) { fail(p, "Playback did not become ready; check output availability and WAV files"); pw_main_loop_quit(main_loop); }
    unsigned gen = atomic_load(&p->generation);
    if (p->stream && atomic_load(&p->ended_generation) == gen && p->draining_generation != gen) {
        p->draining_generation = gen; pw_stream_flush(p->stream, true);
    }
    if (now - p->cpu_at >= 500000000ull) {
        struct rusage u; if (getrusage(RUSAGE_SELF, &u) == 0) {
            uint64_t ns = (uint64_t)(u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1000000000ull + (u.ru_utime.tv_usec + u.ru_stime.tv_usec) * 1000ull;
            if (p->cpu_at) p->cpu_percent = 100.0 * (ns - p->cpu_ns) / (now - p->cpu_at);
            p->cpu_at = now; p->cpu_ns = ns;
        }
    }
}
int playback_worker(const char *directory, const char *target, int ready_fd) {
    struct player *p = calloc(1, sizeof(*p)); if (!p) return 1;
    p->server = p->lock = p->dir = -1; p->ready_fd = ready_fd;
    pthread_mutex_init(&p->mutex, NULL); atomic_store(&p->generation, 1);
    int result = recorded_session_load(directory, &p->session);
    if (result < 0 || !p->session.complete || !p->session.frames) { ready(p, -EINVAL, "Recording must be finalized and contain audio before playback"); goto out; }
    snprintf(p->target, sizeof(p->target), "%s", target ?: "");
    p->loop_end = p->session.frames; p->deadline = diagnostics_now_ns() + 10000000000ull;
    char lock[128];
    if (runtime_path(p->socket_path, sizeof(p->socket_path), ".sock") < 0 || runtime_path(lock, sizeof(lock), ".lock") < 0) goto out;
    p->lock = open(lock, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (p->lock < 0 || flock(p->lock, LOCK_EX | LOCK_NB) < 0) { ready(p, -EBUSY, "Another recording is already open for playback; stop it first"); goto out; }
    p->server = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (p->server < 0) goto out;
    unlink(p->socket_path); struct sockaddr_un addr = {.sun_family = AF_UNIX}; strcpy(addr.sun_path, p->socket_path);
    if (bind(p->server, (struct sockaddr *)&addr, sizeof(addr)) < 0) goto out;
    p->owns_socket = true;
    if (chmod(p->socket_path, 0600) < 0 || listen(p->server, 8) < 0) goto out;
    p->dir = open(p->session.directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    p->queue = calloc(QUEUE, sizeof(*p->queue)); if (p->dir < 0 || !p->queue) goto out;
    p->io = pw_loop_add_io(event_loop, p->server, SPA_IO_IN, false, accept_request, p);
    p->timer = pw_loop_add_timer(event_loop, tick, p);
    p->signals[0] = pw_loop_add_signal(event_loop, SIGINT, stop, p); p->signals[1] = pw_loop_add_signal(event_loop, SIGTERM, stop, p);
    p->hook = pipewire_add_listener(&pipewire_events, p);
    p->sync_seq = pipewire_sync();
    if (p->sync_seq < 0) goto out;
    if (!p->io || !p->timer || pthread_create(&p->writer, NULL, reader, p) != 0) goto out;
    p->writer_started = true;
    struct timespec interval = {.tv_nsec = 20000000}; pw_loop_update_timer(event_loop, p->timer, &interval, &interval, false);
    pw_main_loop_run(main_loop);
out:
    atomic_store(&p->shutdown, true);
    if (p->stream) pw_stream_destroy(p->stream);
    if (p->writer_started) pthread_join(p->writer, NULL);
    if (p->hook) event_hook_release(p->hook);
    if (p->io) pw_loop_destroy_source(event_loop, p->io);
    if (p->timer) pw_loop_destroy_source(event_loop, p->timer);
    for (unsigned i = 0; i < 2; i++) if (p->signals[i]) pw_loop_destroy_source(event_loop, p->signals[i]);
    if (p->server >= 0) close(p->server);
    if (p->owns_socket) unlink(p->socket_path);
    if (p->lock >= 0) close(p->lock);
    if (p->dir >= 0) close(p->dir);
    ready(p, -EIO, "Cannot start playback; check the playback worker log");
    int exit_status = p->ready ? 0 : 1;
    free(p->queue); pthread_mutex_destroy(&p->mutex); free(p); return exit_status;
}
int playback_start(const char *directory, const char *target, unsigned timeout) {
    struct recorded_session s; int r = recorded_session_load(directory, &s);
    if (r < 0 || !s.complete || !s.frames) { fprintf(stderr, "pipemixer: recording must be finalized and contain audio\n"); return 1; }
    int dir = open(s.directory, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) return 1;
    for (unsigned i = 0; i < s.count; i++) {
        uint64_t offset; int fd = recorded_part_open(dir, &s, i, 1, &offset);
        if (fd < 0) { close(dir); fprintf(stderr, "pipemixer: cannot read recording track %u: %s\n", i + 1, strerror(-fd)); return 1; }
        close(fd);
    }
    close(dir);
    char log[160]; if (runtime_path(log, sizeof(log), ".log") < 0) return 1;
    int fds[2]; if (pipe2(fds, O_CLOEXEC) < 0) return 1;
    pid_t pid = fork(); if (pid < 0) { close(fds[0]); close(fds[1]); return 1; }
    if (!pid) {
        close(fds[0]); setsid(); umask(077);
        int fd = open("/dev/null", O_RDWR); dup2(fd, STDIN_FILENO); dup2(fd, STDOUT_FILENO); close(fd);
        fd = open(log, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW, 0600);
        if (fd >= 0) { dup2(fd, STDERR_FILENO); close(fd); }
        fcntl(fds[1], F_SETFD, 0); char ready_fd[24]; snprintf(ready_fd, sizeof(ready_fd), "%d", fds[1]);
        char *args[] = {"pipemixer", "__playback-worker", s.directory, (char *)(target ?: ""), ready_fd, NULL};
        execv("/proc/self/exe", args); _exit(127);
    }
    close(fds[1]); struct pollfd fd = {.fd = fds[0], .events = POLLIN};
    struct ready_message message = {.result = -ETIMEDOUT};
    if (poll(&fd, 1, timeout) > 0) { if (read(fds[0], &message, sizeof(message)) != sizeof(message)) message.result = -EIO; }
    close(fds[0]);
    if (message.result < 0) { kill(pid, SIGTERM); waitpid(pid, NULL, 0); fprintf(stderr, "pipemixer: %s\n", *message.error ? message.error : strerror(-message.result)); return message.result == -EBUSY ? 3 : 1; }
    return 0;
}
int playback_cli(const char *command, const char *directory, const char *target,
                 const struct playback_request *request, bool json, unsigned timeout) {
    if (!strcmp(command, "play-recording")) return playback_start(directory, target, timeout);
    struct playback_status s; int r = playback_request(request, &s, timeout);
    if (r < 0) { fprintf(stderr, "pipemixer: %s\n", *s.error ? s.error : strerror(-r)); return r == -ENOENT || r == -ECONNREFUSED ? 3 : 1; }
    if (request->operation == PLAYBACK_STOP) {
        char path[128];
        if (runtime_path(path, sizeof(path), ".lock") == 0) {
            int fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
            uint64_t deadline = diagnostics_now_ns() + (uint64_t)timeout * 1000000;
            while (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) < 0) {
                if (errno != EWOULDBLOCK || diagnostics_now_ns() >= deadline) { close(fd); return 1; }
                struct timespec t = {.tv_nsec = 5000000}; nanosleep(&t, NULL);
            }
            if (fd >= 0) close(fd);
        }
    }
    if (request->operation == PLAYBACK_STATUS) {
        const char *state = *s.error ? "error" : s.ended ? "finished" : s.paused ? "paused" : "playing";
        if (json) {
            char *dir = json_quote(s.directory), *output = json_quote(s.target), *error = json_quote(s.error);
            printf("{\"directory\":%s,\"output\":%s,\"state\":\"%s\",\"pid\":%u,\"rate\":%u,\"tracks\":%u,\"duration_seconds\":%.6f,\"position_seconds\":%.6f,\"loop\":%s,\"loop_start_seconds\":%.6f,\"loop_end_seconds\":%.6f,\"mute_mask\":%u,\"underruns\":%"PRIu64",\"invalid_samples\":%"PRIu64",\"clipped_samples\":%"PRIu64",\"rss_kb\":%u,\"cpu_percent_one_core\":%.2f,\"error\":%s}\n",
                dir, output, state, s.pid, s.rate, s.count, s.frames / (double)s.rate, s.position / (double)s.rate,
                s.loop ? "true" : "false", s.loop_start / (double)s.rate, s.loop_end / (double)s.rate, s.mute_mask,
                s.underruns, s.invalid_samples, s.clipped_samples, s.rss_kb, s.cpu_percent, error);
            free(dir); free(output); free(error);
        } else {
            printf("%s | %.3f / %.3f s | %u tracks | %s\n%s\n", state, s.position / (double)s.rate,
                s.frames / (double)s.rate, s.count, s.target, s.directory);
            if (*s.error) printf("Error: %s\n", s.error);
        }
    }
    return 0;
}
