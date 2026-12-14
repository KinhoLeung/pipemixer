#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "labels.h"
#include "collections/dict.h"

static void replace_file(const char *path, const char *text) {
    FILE *stream = fopen(path, "w"); assert(stream);
    assert(fputs(text, stream) >= 0); assert(fclose(stream) == 0);
}
int main(void) {
    char test_root[] = "/tmp/pipemixer-labels-XXXXXX";
    assert(mkdtemp(test_root)); assert(setenv("XDG_CONFIG_HOME", test_root, 1) == 0);
    struct object_label label;
    assert(labels_read("scene", "scene1", &label) == 0 && !*label.display_name && !*label.note);
    assert(labels_update("scene", "scene1", false, "直播 / 人声\"主\"\\备") == 0);
    assert(labels_update("scene", "scene1", true, "麦克风→压缩器；备用设备") == 0);
    assert(labels_read("scene", "scene1", &label) == 0);
    assert(!strcmp(label.display_name, "直播 / 人声\"主\"\\备") && !strcmp(label.note, "麦克风→压缩器；备用设备"));
    char *path = labels_filename("scene", "scene1"); struct stat st;
    assert(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
    assert(labels_update("bus", "scene1", false, "音乐总线") == 0);
    assert(labels_update("rule", "scene1", false, "USB 路由") == 0);
    assert(!strcmp(labels_name("scene", "scene1"), label.display_name));
    assert(!strcmp(labels_name("bus", "scene1"), "音乐总线"));
    assert(!strcmp(labels_name("rule", "scene1"), "USB 路由"));
    assert(labels_update("scene", "../scene1", false, "oops") == -EINVAL);
    assert(labels_update("scene", "场景", false, "oops") == -EINVAL);
    assert(labels_update("unknown", "scene1", false, "oops") == -EINVAL);
    const char *invalid[] = {"line\nbreak", "\033[2J", "\177", "\xc0\xaf", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xe4\xb8"};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
        assert(labels_update("scene", "scene1", false, invalid[i]) == -EINVAL);
    char long_name[LABEL_NAME_LIMIT + 2]; memset(long_name, 'a', sizeof(long_name) - 1); long_name[sizeof(long_name) - 1] = 0;
    assert(labels_update("scene", "scene1", false, long_name) == -EINVAL);
    assert(labels_read("scene", "scene1", &label) == 0 && !strcmp(label.note, "麦克风→压缩器；备用设备"));
    const char *bad[] = {
        "{\"version\":1,\"display_name\":\"x\",\"display_name\":\"y\",\"note\":\"z\"}",
        "{\"version\":1,\"display_name\":\"x\",\"note\":\"z\"} trailing",
        "{\"version\":1,\"display_name\":\"a\\u0000b\",\"note\":\"z\"}",
        "{\"version\":2,\"display_name\":\"x\",\"note\":\"z\"}",
        "{\"version\":1,\"display_name\":\"x\",\"note\":\"z\"",
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
        replace_file(path, bad[i]);
        assert(labels_read("scene", "scene1", &label) == -EINVAL);
        assert(labels_update("scene", "scene1", true, "new note") == -EINVAL);
        FILE *stream = fopen(path, "r"); char buffer[1024] = {0}; assert(stream);
        assert(fread(buffer, 1, sizeof(buffer) - 1, stream) == strlen(bad[i])); fclose(stream);
        assert(!strcmp(buffer, bad[i]));
    }
    assert(labels_remove("scene", "scene1") == 0);
    assert(labels_update("scene", "scene1", false, "重建场景") == 0);
    assert(labels_refresh() && !strcmp(labels_name("scene", "scene1"), "重建场景"));
    assert(labels_update("scene", "scene1", false, "") == 0);
    assert(labels_refresh() && !strcmp(labels_name("scene", "scene1"), "scene1"));
    assert(access(path, F_OK) < 0);
    struct dict props = {0};
    dict_insert(&props, "pipemixer.kind", "bus"); dict_insert(&props, "pipemixer.group", "scene1");
    assert(!strcmp(labels_node_display(&props), "音乐总线"));
    dict_insert(&props, "pipemixer.kind", "effect"); assert(labels_node_display(&props) == NULL); dict_free(&props);
    assert(labels_remove("bus", "scene1") == 0 && labels_remove("rule", "scene1") == 0);
    labels_cleanup();
    free(path);
    char lock[512], base[512], app[512]; snprintf(base, sizeof(base), "%s/pipemixer/labels", test_root);
    snprintf(lock, sizeof(lock), "%s/pipemixer/labels/.lock", test_root); unlink(lock);
    assert(rmdir(base) == 0); snprintf(app, sizeof(app), "%s/pipemixer", test_root); assert(rmdir(app) == 0);
    snprintf(lock,sizeof(lock),"%s/.pipemixer-config.lock",test_root);assert(unlink(lock)==0);assert(rmdir(test_root) == 0);
    puts("LABEL STORAGE AND UTF-8 PASSED");
}
