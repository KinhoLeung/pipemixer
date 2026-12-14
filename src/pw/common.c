#include <errno.h>
#include <stdlib.h>

#include <pipewire/extensions/metadata.h>
#include <spa/utils/json.h>

#include "pw/common.h"
#include "pw/node.h"
#include "pw/peak.h"
#include "pw/device.h"
#include "pw/graph.h"
#include "collections/map.h"
#include "eventloop.h"
#include "xmalloc.h"
#include "macros.h"
#include "utils.h"
#include "log.h"

struct stream_target {
    char *node;
    char *object;
};

static void free_stream_target(struct stream_target *target) {
    if (!target) return;
    free(target->node);
    free(target->object);
    free(target);
}

struct pipewire {
    struct pw_loop *main_loop;
    int main_loop_fd;

    struct pw_context *context;

    struct pw_core *core;
    struct spa_hook core_listener;
    uint32_t server_cookie;

    struct pw_registry *registry;
    struct spa_hook registry_listener;

    struct default_metadata {
        union {
            struct pw_metadata *pw_metadata;
            struct pw_proxy *pw_proxy;
        };
        struct spa_hook listener, proxy_listener;
        uint32_t id;
        char *properties[DEFAULT_METADATA_KEY_COUNT];
        bool roundtrip;
    } default_metadata;

    struct map nodes, devices, stream_targets;

    struct event_emitter *emitter;
} pw = {0};

enum pipewire_event_types {
    PIPEWIRE_EVENT_NODE,
    PIPEWIRE_EVENT_DEVICE,
    PIPEWIRE_EVENT_DEFAULT,
    PIPEWIRE_EVENT_STREAM_TARGET,
    PIPEWIRE_EVENT_GRAPH,
    PIPEWIRE_EVENT_SYNC,
    PIPEWIRE_EVENT_ERROR,
};

struct pipewire_error {
    int code;
    char *message;
};

static void pipewire_event_dispatcher(uint64_t id, union event_data data,
                                      const void *callbacks, void *callbacks_data,
                                      void *_) {
    const struct pipewire_events *table = callbacks;

    switch ((enum pipewire_event_types)id) {
    case PIPEWIRE_EVENT_NODE: {
        struct node *node = data.p;
        EVENT_DISPATCH(table->node, node, callbacks_data);
        break;
    }
    case PIPEWIRE_EVENT_DEVICE: {
        struct device *dev = data.p;
        EVENT_DISPATCH(table->device, dev, callbacks_data);
        break;
    }
    case PIPEWIRE_EVENT_DEFAULT: {
        enum default_metadata_key key = data.u;
        struct default_metadata *md = &pw.default_metadata;
        EVENT_DISPATCH(table->default_, key, md->properties[key], callbacks_data);
        break;
    }
    case PIPEWIRE_EVENT_STREAM_TARGET:
        EVENT_DISPATCH(table->stream_target, (uint32_t)data.u, callbacks_data);
        break;
    case PIPEWIRE_EVENT_SYNC:
        EVENT_DISPATCH(table->sync, (int)data.i, callbacks_data);
        break;
    case PIPEWIRE_EVENT_GRAPH:
        EVENT_DISPATCH(table->graph, callbacks_data);
        break;
    case PIPEWIRE_EVENT_ERROR: {
        const struct pipewire_error *error = data.p;
        EVENT_DISPATCH(table->error, error->code, error->message, callbacks_data);
        break;
    }
    default:
        ERROR("unexpected pipewire event %"PRIu64, id);
    }
}

static void after_emit_node(union event_data data) {
    node_unref((struct node **)&data.p);
}

static void emit_node(struct node *node, struct event_hook *hook) {
    event_emit(pw.emitter, hook, PIPEWIRE_EVENT_NODE, after_emit_node, 'p', node_ref(node));
}

static void after_emit_device(union event_data data) {
    device_unref((struct device **)&data.p);
}

static void emit_device(struct device *dev, struct event_hook *hook) {
    event_emit(pw.emitter, hook, PIPEWIRE_EVENT_DEVICE, after_emit_device, 'p', device_ref(dev));
}

static void emit_default(enum default_metadata_key key, struct event_hook *hook) {
    event_emit(pw.emitter, hook, PIPEWIRE_EVENT_DEFAULT, NULL, 'u', (uint64_t)key);
}

static void emit_stream_target(uint32_t stream_id) {
    event_emit(pw.emitter, NULL, PIPEWIRE_EVENT_STREAM_TARGET, NULL, 'u', (uint64_t)stream_id);
}

static void emit_graph(void) {
    event_emit(pw.emitter, NULL, PIPEWIRE_EVENT_GRAPH, NULL, 'u', (uint64_t)0);
}

struct event_hook *pipewire_add_listener(const struct pipewire_events *events, void *data) {
    struct event_hook *hook = event_emitter_add_hook(pw.emitter, events, data, NULL, NULL);

    struct node *node;
    MAP_FOREACH(&pw.nodes, &node) {
        emit_node(node, hook);
    }

    struct device *device;
    MAP_FOREACH(&pw.devices, &device) {
        emit_device(device, hook);
    }

    if (pw.default_metadata.pw_metadata) {
        for (unsigned i = 0; i < DEFAULT_METADATA_KEY_COUNT; i++) {
            emit_default(i, hook);
        }
    }

    return hook;
}

struct node *node_lookup(uint32_t id) {
    struct node *node = map_get(&pw.nodes, id);
    if (!node) {
        WARN("node with id %u was not found", id);
    }
    return node;
}

struct device *device_lookup(uint32_t id) {
    struct device *device = map_get(&pw.devices, id);
    if (!device) {
        WARN("device with id %u was not found", id);
    }
    return device;
}

void pipewire_foreach_node(void (*callback)(struct node *node, void *data), void *data) {
    struct node *node;
    MAP_FOREACH(&pw.nodes, &node) {
        callback(node, data);
    }
}
void pipewire_foreach_device(void (*callback)(struct device *device, void *data), void *data) {
    struct device *device;
    MAP_FOREACH(&pw.devices, &device) callback(device, data);
}
uint32_t pipewire_server_cookie(void) { return pw.server_cookie; }

static const char *default_metadata_key_str(enum default_metadata_key key) {
    static const char *const keys[] = {
        [DEFAULT_AUDIO_SINK] = "default.audio.sink",
        [DEFAULT_CONFIGURED_AUDIO_SINK] = "default.configured.audio.sink",
        [DEFAULT_AUDIO_SOURCE] = "default.audio.source",
        [DEFAULT_CONFIGURED_AUDIO_SOURCE] = "default.configured.audio.source",
    };

    return keys[key];
}

bool pipewire_default_available(void) {
    return pw.default_metadata.pw_metadata != NULL;
}

int pipewire_sync(void) {
    return pw.core ? pw_core_sync(pw.core, PW_ID_CORE, 0) : -1;
}

const char *pipewire_get_default(enum default_metadata_key key) {
    return key < DEFAULT_METADATA_KEY_COUNT ? pw.default_metadata.properties[key] : NULL;
}

struct pw_context *pipewire_context(void) {
    return pw.context;
}

bool pipewire_set_default(enum default_metadata_key key, const char *value) {
    if (!pipewire_default_available() || !value) {
        return false;
    }

    char *quoted = json_quote(value);
    char *json;
    xasprintf(&json, "{ \"name\": %s }", quoted);
    free(quoted);

    const int result = pw_metadata_set_property(pw.default_metadata.pw_metadata, 0,
                                                 default_metadata_key_str(key),
                                                 "Spa:String:JSON", json);
    free(json);
    return result >= 0;
}

bool pipewire_clear_default(enum default_metadata_key key) {
    return key < DEFAULT_METADATA_KEY_COUNT && pipewire_default_available()
        && pw_metadata_set_property(pw.default_metadata.pw_metadata, 0,
                                    default_metadata_key_str(key), NULL, NULL) >= 0;
}

bool pipewire_set_stream_target(uint32_t stream_id, uint32_t target_id) {
    struct node *stream = map_get(&pw.nodes, stream_id);
    if (!pw.default_metadata.pw_metadata || !stream) return false;

    enum media_class target_class;
    switch (node_media_class(stream)) {
    case STREAM_OUTPUT_AUDIO: target_class = AUDIO_SINK; break;
    case STREAM_INPUT_AUDIO: target_class = AUDIO_SOURCE; break;
    default: return false;
    }
    if (target_id != PW_ID_ANY) {
        struct node *target = map_get(&pw.nodes, target_id);
        if (!target || node_media_class(target) != target_class) return false;
    }

    struct pw_metadata *md = pw.default_metadata.pw_metadata;
    int result;
    if (target_id == PW_ID_ANY) {
        result = pw_metadata_set_property(md, stream_id, "target.object", "Spa:Id", "-1");
        if (result < 0) return false;
        result = pw_metadata_set_property(md, stream_id, "target.node", "Spa:Id", "-1");
    } else {
        /* The two keys can conflict, so clear an existing target.object first. */
        result = pw_metadata_set_property(md, stream_id, "target.object", NULL, NULL);
        if (result < 0) return false;
        char value[32];
        snprintf(value, sizeof(value), "%u", target_id);
        result = pw_metadata_set_property(md, stream_id, "target.node", "Spa:Id", value);
    }
    return result >= 0;
}

uint32_t pipewire_get_stream_target(uint32_t stream_id) {
    const struct stream_target *target = map_get(&pw.stream_targets, stream_id);
    if (!target) return PW_ID_ANY;

    if (target->node) {
        char *end;
        errno = 0;
        unsigned long value = strtoul(target->node, &end, 10);
        if (!errno && end != target->node && !*end && value < PW_ID_ANY) {
            return (uint32_t)value;
        }
    }
    if (target->object && strcmp(target->object, "-1") != 0) {
        struct node *node;
        struct node *stream = map_get(&pw.nodes, stream_id);
        if (!stream) return PW_ID_ANY;
        const enum media_class target_class =
            node_media_class(stream) == STREAM_OUTPUT_AUDIO ? AUDIO_SINK : AUDIO_SOURCE;
        MAP_FOREACH(&pw.nodes, &node) {
            if (node_media_class(node) != target_class) continue;
            const char *serial = node_meter_target(node);
            const char *name = dict_get(node_properties(node), "node.name");
            if (streq(target->object, serial) || streq(target->object, name)) {
                return node_id(node);
            }
        }
    }
    return PW_ID_ANY;
}

bool pipewire_stream_target_matches(uint32_t stream_id, uint32_t target_id) {
    const struct stream_target *target = map_get(&pw.stream_targets, stream_id);
    if (!target) return target_id == PW_ID_ANY;

    const bool object_default = !target->object || streq(target->object, "-1")
                             || streq(target->object, "4294967295");
    if (target_id != PW_ID_ANY) {
        if (!object_default || !target->node) return false;
        char *end;
        errno = 0;
        unsigned long value = strtoul(target->node, &end, 10);
        return !errno && end != target->node && !*end && value == target_id;
    }

    const bool node_default = !target->node || streq(target->node, "-1")
                           || streq(target->node, "4294967295");
    return node_default && object_default;
}

static int on_default_metadata_property(void *data, uint32_t id, const char *key,
                                        const char *type, const char *val) {
    struct default_metadata *md = data;

    INFO("default metadata property id=%u key=%s type=%s val=%s",
         id, key ?: "(null)", type ?: "(null)", val ?: "(null)");

    if (id != 0 && (!key || streq(key, "target.node") || streq(key, "target.object"))) {
        struct stream_target *target = map_get(&pw.stream_targets, id);
        if (!key) {
            free_stream_target(map_remove(&pw.stream_targets, id));
        } else {
            if (!target) {
                target = xcalloc(1, sizeof(*target));
                map_insert(&pw.stream_targets, id, target);
            }
            char **field = streq(key, "target.node") ? &target->node : &target->object;
            free(*field);
            *field = xstrdup(val);
        }
        emit_stream_target(id);
        return 0;
    }

    if (!key) return 0;

    char *name = NULL;
    if (val) {
        if (!streq(type, "Spa:String:JSON")) {
            WARN("unexpected metadata property type %s", type ?: "(null)");
            return 0;
        }
        name = xmalloc(strlen(val) + 1);
        if (spa_json_str_object_find(val, strlen(val), "name", name,
                                     strlen(val) + 1) < 0) {
            ERROR("could not parse default metadata property JSON");
            free(name);
            return 0;
        }
    }

    for (unsigned i = 0; i < DEFAULT_METADATA_KEY_COUNT; i++) {
        if (streq(key, default_metadata_key_str(i))) {
            free(md->properties[i]);
            md->properties[i] = name;
            emit_default(i, NULL);
            name = NULL;
            break;
        }
    }
    free(name);

    return 0;
}

static const struct pw_metadata_events default_metadata_events = {
    .version = PW_VERSION_METADATA_EVENTS,
    .property = on_default_metadata_property,
};

static void on_registry_global(void *data, uint32_t id, uint32_t permissions,
                               const char *type, uint32_t version,
                               const struct spa_dict *props) {
    DEBUG("registry global: id=%d, perms=0o%o, type=%s, ver=%d", id, permissions, type, version);
    graph_global(id, type, version, props);

    if (streq(type, PW_TYPE_INTERFACE_Node)) {
        const char *name = spa_dict_lookup(props, PW_KEY_NODE_NAME);
        const char *suffix;
        if (streq(spa_dict_lookup(props, "pipemixer.internal"), "true")
            || (name && cut_prefix(name, PIPEMIXER_INTERNAL_NODE_PREFIX, &suffix))
            || streq(spa_dict_lookup(props, PEAK_METER_NODE_PROPERTY), "true")
            || (name && cut_prefix(name, PEAK_METER_NODE_PREFIX, &suffix))) {
            return;
        }

        const char *media_class = spa_dict_lookup(props, "media.class");
        enum media_class media_class_value;
        if (media_class == NULL) {
            DEBUG("empty media.class, not binding");
            return;
        } else if (streq(media_class, "Audio/Source")) {
            media_class_value = AUDIO_SOURCE;
        } else if (streq(media_class, "Audio/Sink")) {
            media_class_value = AUDIO_SINK;
        } else if (streq(media_class, "Stream/Input/Audio")) {
            media_class_value = STREAM_INPUT_AUDIO;
        } else if (streq(media_class, "Stream/Output/Audio")) {
            media_class_value = STREAM_OUTPUT_AUDIO;
        } else {
            DEBUG("not interested in media.class %s, not binding", media_class);
            return;
        }

        struct pw_node *pw_node = pw_registry_bind(pw.registry, id, type, PW_VERSION_NODE, 0);
        struct node *node = node_create(pw_node, id, media_class_value,
                                        spa_dict_lookup(props, PW_KEY_OBJECT_SERIAL), props);
        map_insert(&pw.nodes, id, node);
        emit_node(node, NULL);
    } else if (streq(type, PW_TYPE_INTERFACE_Device)) {
        const char *media_class = spa_dict_lookup(props, "media.class");
        if (media_class == NULL) {
            DEBUG("empty media.class, not binding");
            return;
        } else if (streq(media_class, "Audio/Device")) {
            /* no-op */
        } else {
            DEBUG("not interested in media.class %s, not binding", media_class);
            return;
        }

        struct pw_device *pw_device = pw_registry_bind(pw.registry, id, type, PW_VERSION_DEVICE, 0);
        struct device *device = device_create(pw_device, id, spa_dict_lookup(props, PW_KEY_OBJECT_SERIAL));
        map_insert(&pw.devices, id, device);
        struct node *node;
        MAP_FOREACH(&pw.nodes, &node) node_bind_device(node, device);
        emit_device(device, NULL);
    } else if (streq(type, PW_TYPE_INTERFACE_Metadata)) {
        if (!streq(spa_dict_lookup(props, "metadata.name"), "default")) {
            return;
        }

        struct default_metadata *md = &pw.default_metadata;
        if (md->pw_metadata) {
            WARN("got another instance of default metadata (id %d)", id);
            return;
        }

        INFO("got default metadata, id %d", id);
        md->pw_metadata = pw_registry_bind(pw.registry, id, type, PW_VERSION_METADATA, 0);
        md->id = id;
        pw_metadata_add_listener(md->pw_metadata, &md->listener,
                                 &default_metadata_events, md);
    }
}

static void on_registry_global_remove(void *data, uint32_t id) {
    graph_global_remove(id);
    struct default_metadata *md = &pw.default_metadata;
    if (md->pw_metadata && md->id == id) {
        spa_hook_remove(&md->listener);
        pw_proxy_destroy(md->pw_proxy);
        md->pw_metadata = NULL;
        md->id = 0;
        for (unsigned i = 0; i < DEFAULT_METADATA_KEY_COUNT; i++) {
            free(md->properties[i]);
            md->properties[i] = NULL;
            emit_default(i, NULL);
        }
        struct stream_target *target;
        MAP_FOREACH(&pw.stream_targets, &target) free_stream_target(target);
        map_free(&pw.stream_targets);
        return;
    }

    free_stream_target(map_remove(&pw.stream_targets, id));
    struct node *node = map_remove(&pw.nodes, id);
    if (node) {
        TRACE("registry global_remove: found node %u", id);
        node_unref(&node);
        return;
    }

    struct device *device = map_remove(&pw.devices, id);
    if (device) {
        TRACE("registry global_remove: found device %u", id);
        device_unref(&device);
        return;
    }
}

static const struct pw_registry_events registry_events = {
    .version = PW_VERSION_REGISTRY_EVENTS,
    .global = on_registry_global,
    .global_remove = on_registry_global_remove,
};

static void on_core_done(void *data, uint32_t id, int seq) {
    if (id == PW_ID_CORE) {
        event_emit(pw.emitter, NULL, PIPEWIRE_EVENT_SYNC, NULL, 'i', (int64_t)seq);
    }
}

static void free_pipewire_error(union event_data data) {
    struct pipewire_error *error = data.p;
    free(error->message);
    free(error);
}

static void on_core_error(void *data, uint32_t id, int seq, int res, const char *message) {
    ERROR("core error %d on object %d: %d (%s)", seq, id, res, message);
    /* A global can vanish before binding, or a failed negotiation can remove
     * a resource before our queued proxy cleanup reaches the server. */
    if (res == -ENOENT && (id != PW_ID_CORE || (message && !strncmp(message, "unknown resource ", 17)))) return;
    if (res == -ESTALE && message && !strncmp(message, "no global ", 10)) return;
    struct pipewire_error *error = xmalloc(sizeof(*error));
    *error = (struct pipewire_error){ .code = res, .message = xstrdup(message) };
    event_emit(pw.emitter, NULL, PIPEWIRE_EVENT_ERROR,
               free_pipewire_error, 'p', error);
}

static void on_core_info(void *data, const struct pw_core_info *info) { pw.server_cookie = info->cookie; }
static const struct pw_core_events core_events = {
    .version = PW_VERSION_CORE_EVENTS,
    .done = on_core_done,
    .error = on_core_error,
    .info = on_core_info,
};

bool pipewire_init(void) {
    pw.context = pw_context_new(event_loop, NULL, 0);
    if (pw.context == NULL) {
        ERROR("failed to create pw_context: %s", strerror(errno));
        return false;
    }

    pw.core = pw_context_connect(pw.context, NULL, 0);
    if (pw.core == NULL) {
        ERROR("failed to connect to pipewire: %s", strerror(errno));
        return false;
    }
    pw_core_add_listener(pw.core, &pw.core_listener, &core_events, NULL);

    pw.registry = pw_core_get_registry(pw.core, PW_VERSION_REGISTRY, 0);
    graph_init(pw.core, pw.registry, emit_graph);
    pw_registry_add_listener(pw.registry, &pw.registry_listener, &registry_events, NULL);

    pw.emitter = event_emitter_create(pipewire_event_dispatcher);

    return true;
}

void pipewire_cleanup(void) {
    graph_cleanup();
    struct stream_target *target;
    MAP_FOREACH(&pw.stream_targets, &target) free_stream_target(target);
    map_free(&pw.stream_targets);
    struct default_metadata *md = &pw.default_metadata;
    for (unsigned i = 0; i < DEFAULT_METADATA_KEY_COUNT; i++) {
        free(md->properties[i]);
        md->properties[i] = NULL;
    }
    if (md->pw_metadata) {
        spa_hook_remove(&md->listener);
        pw_proxy_destroy(md->pw_proxy);
        md->pw_metadata = NULL;
    }
    if (pw.registry != NULL) {
        pw_proxy_destroy((struct pw_proxy *)pw.registry);
    }
    if (pw.core != NULL) {
        pw_core_disconnect(pw.core);
    }
    if (pw.context != NULL) {
        pw_context_destroy(pw.context);
    }
    if (pw.main_loop != NULL) {
        pw_loop_destroy(pw.main_loop);
    }
    pw_deinit();
}
