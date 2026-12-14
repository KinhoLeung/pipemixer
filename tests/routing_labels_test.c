#include <assert.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "labels.h"

#include "tui/routing-view.h"
#include "tui/text.h"

static struct graph_node nodes[8];
static struct graph_port ports[16];
static unsigned n_nodes, n_ports;

const struct graph_node *graph_node_find(uint32_t id) {
    for (unsigned i = 0; i < n_nodes; i++) if (nodes[i].id == id) return &nodes[i];
    return NULL;
}
const struct graph_port *graph_port_find(uint32_t id) {
    for (unsigned i = 0; i < n_ports; i++) if (ports[i].id == id) return &ports[i];
    return NULL;
}
const char *graph_node_name(uint32_t id) {
    const struct graph_node *node = graph_node_find(id);
    return node ? dict_get(&node->props, PW_KEY_NODE_NAME) : NULL;
}
bool graph_port_is_audio(const struct graph_port *port) {
    return dict_get(&port->props, PW_KEY_AUDIO_CHANNEL) != NULL;
}
void graph_foreach_port(void (*callback)(const struct graph_port *, void *), void *data) {
    for (unsigned i = 0; i < n_ports; i++) callback(&ports[i], data);
}

static struct graph_node *node(uint32_t id, const char *name, const char *label) {
    struct graph_node *result = &nodes[n_nodes++]; result->id = id;
    dict_insert(&result->props, PW_KEY_NODE_NAME, name);
    dict_insert(&result->props, PW_KEY_NODE_DESCRIPTION, label);
    dict_insert(&result->props, PW_KEY_MEDIA_CLASS, "Audio/Sink");
    return result;
}
static struct graph_port *port(uint32_t id, uint32_t node_id, enum pw_direction direction, const char *channel, bool monitor) {
    struct graph_port *result = &ports[n_ports++];
    result->id = id; result->node_id = node_id; result->direction = direction;
    dict_insert(&result->props, PW_KEY_PORT_NAME, channel);
    dict_insert(&result->props, PW_KEY_AUDIO_CHANNEL, channel);
    if (monitor) dict_insert(&result->props, PW_KEY_PORT_MONITOR, "true");
    return result;
}
static void label(uint32_t id, int columns, const char *expected) {
    char text[256]; routing_port_label(id, columns, text, sizeof(text));
    if (strcmp(text, expected)) fprintf(stderr, "%u at %d: got %s, expected %s\n", id, columns, text, expected);
    assert(!strcmp(text, expected)); assert(tui_text_width(text) <= columns);
}

int main(void) {
    assert(setlocale(LC_ALL, "C.UTF-8"));
    struct graph_node *adc = node(1, "alsa.input.adc", "Built-in Audio Stereo");
    dict_insert(&adc->props, "api.alsa.card.name", "rockchip,es7210");
    dict_insert(&adc->props, PW_KEY_NODE_NICK, "ff300000.sai-ES7210 4CH ADC 0");
    port(11, 1, PW_DIRECTION_OUTPUT, "FL", false);
    port(12, 1, PW_DIRECTION_OUTPUT, "FR", false);
    label(11, 18, "es7210:FL"); label(12, 9, "es7210:FR");

    struct graph_node *dac = node(2, "alsa.output.dac", "Built-in Audio Stereo");
    dict_insert(&dac->props, "api.alsa.card.name", "rockchip,gcodec");
    port(21, 2, PW_DIRECTION_INPUT, "FL", false);
    port(22, 2, PW_DIRECTION_OUTPUT, "FL", true);
    label(21, 18, "gcodec:FL"); label(22, 18, "M/gcodec:FL");
    label(22, 9, "M/gco…:FL");

    node(3, "a.duplicate", "同名音频设备"); node(4, "b.duplicate", "同名音频设备");
    port(31, 3, PW_DIRECTION_INPUT, "FL", false); port(41, 4, PW_DIRECTION_INPUT, "FL", false);
    label(31, 14, "同名音…#31:FL"); label(41, 14, "同名音…#41:FL");
    node(5, "a.long", "Playback device A"); node(6, "b.long", "Playback device B");
    port(51, 5, PW_DIRECTION_INPUT, "FR", false); port(61, 6, PW_DIRECTION_INPUT, "FR", false);
    label(51, 12, "Playb…#51:FR"); label(61, 12, "Playb…#61:FR");

    struct routing_axis axis = {0}; struct routing_filter filter = {0};
    strcpy(filter.text, "es7210");
    routing_view_build(&axis, PW_DIRECTION_OUTPUT, &filter);
    assert(axis.count == 2 && axis.items[0].port == 11);
    routing_view_clear(&axis);
    filter.text[0] = 0; filter.grouping = ROUTING_NODE;
    routing_view_build(&axis, PW_DIRECTION_INPUT, &filter);
    assert(strstr(axis.items[0].label, "#3 同名音频设备"));
    assert(!strcmp(axis.items[0].key, "i:node:a.duplicate"));
    assert(routing_view_fold(&axis, &filter));
    routing_view_build(&axis, PW_DIRECTION_INPUT, &filter);
    assert(axis.items[0].folded && axis.items[0].ports == 1);
    routing_view_clear(&axis); routing_filter_clear(&filter);
    filter.grouping = ROUTING_NODE;
    routing_view_build(&axis, PW_DIRECTION_OUTPUT, &filter);
    bool found_monitor = false;
    for (unsigned i = 0; i < axis.count; i++) found_monitor |= strstr(axis.items[i].label, "M/gcodec") != NULL;
    assert(found_monitor); routing_view_clear(&axis);

    for (unsigned p = 0; p < n_ports; p++) for (int columns = 1; columns <= 40; columns++) {
        char text[256]; routing_port_label(ports[p].id, columns, text, sizeof(text));
        assert(tui_text_width(text) <= columns);
        if (columns >= 9) assert(strstr(text, ":FL") || strstr(text, ":FR"));
    }
    label(999, 9, "?"); assert(!strcmp(routing_node_label(999), "?"));
    char test_root[] = "/tmp/pipemixer-routing-labels-XXXXXX"; assert(mkdtemp(test_root));
    assert(setenv("XDG_CONFIG_HOME", test_root, 1) == 0);
    for (unsigned i = 0; i < 2; i++) {
        char name[32]; snprintf(name, sizeof(name), "bus%u", i + 1);
        struct graph_node *bus = node(7 + i, i ? "pipemixer.bus.bus2.input" : "pipemixer.bus.bus1.input", name);
        dict_insert(&bus->props, "pipemixer.kind", "bus"); dict_insert(&bus->props, "pipemixer.group", name);
        port(71 + i * 10, 7 + i, PW_DIRECTION_INPUT, "FL", false);
        assert(labels_update("bus", name, false, "会议总线") == 0);
    }
    labels_refresh(); label(71, 14, "会议总线#71:FL"); label(81, 14, "会议总线#81:FL");
    assert(labels_update("bus", "bus1", true, "麦克风备注") == 0); labels_refresh();
    memset(&filter, 0, sizeof(filter)); strcpy(filter.text, "麦克风备注");
    routing_view_build(&axis, PW_DIRECTION_INPUT, &filter);
    assert(axis.count == 1 && axis.items[0].port == 71); routing_view_clear(&axis);
    strcpy(filter.text, "bus2"); routing_view_build(&axis, PW_DIRECTION_INPUT, &filter);
    assert(axis.count == 1 && axis.items[0].port == 81); routing_view_clear(&axis);
    assert(labels_remove("bus", "bus1") == 0 && labels_remove("bus", "bus2") == 0); labels_cleanup();
    char path[512]; snprintf(path, sizeof(path), "%s/pipemixer/labels/.lock", test_root); unlink(path);
    snprintf(path, sizeof(path), "%s/pipemixer/labels", test_root); assert(rmdir(path) == 0);
    snprintf(path, sizeof(path), "%s/pipemixer", test_root); assert(rmdir(path) == 0); assert(rmdir(test_root) == 0);
    for (unsigned i = 0; i < n_ports; i++) dict_free(&ports[i].props);
    for (unsigned i = 0; i < n_nodes; i++) dict_free(&nodes[i].props);
    puts("PASS hardware models, monitor labels, duplicate/truncated CJK names and aliases, note/ID search, stable group keys and channels");
    return 0;
}
