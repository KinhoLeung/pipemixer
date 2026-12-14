#pragma once
#include <stdbool.h>
#include <stddef.h>
#define SUPPORT_FILE_LIMIT (4u*1024u*1024u)
#define SUPPORT_TOTAL_LIMIT (16u*1024u*1024u)
#define SUPPORT_COUNT_LIMIT 1024u
struct support_file {char *path;unsigned char *data;size_t size;char hash[65];};
struct support_archive {struct support_file *files;unsigned count;size_t total;};
void support_archive_free(struct support_archive *a);
int support_archive_add(struct support_archive *a,const char *path,const void *data,size_t size);
int support_archive_capture(struct support_archive *a,const char *directory);
int support_archive_capture_prefix(struct support_archive *a,const char *directory,const char *prefix);
void support_archive_digest(const struct support_archive *a,char hex[65]);
/* Ustar + versioned JSON manifest, regular files only, all SHA-256 verified. */
int support_archive_write(struct support_archive *a,const char *format,const char *path);
int support_archive_read(struct support_archive *a,const char *format,const char *path);
int support_archive_extract(const struct support_archive *a,const char *directory);
int support_remove_tree(const char *path);
bool support_config_path(const char *path);
