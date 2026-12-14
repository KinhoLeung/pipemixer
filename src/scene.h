#pragma once
#include <stdbool.h>
#include <stddef.h>

struct scene_job;

char *scene_directory(void);
char *scene_filename(const char *name);
/* Last pre-load snapshot, saved atomically outside the user's scene list. */
char *scene_backup_filename(void);
int scene_list(char ***names, unsigned *count);
void scene_list_free(char **names, unsigned count);
int scene_delete(const char *name);
int scene_validate(const char *name, char *error, size_t size);
int scene_validate_file(const char *path, char *error, size_t size);
int scene_save(const char *name, char *error, size_t size);
enum scene_change_kind {
    SCENE_PROFILE, SCENE_ROUTE, SCENE_PATH_ADD, SCENE_PATH_REPLACE, SCENE_NODE_ADD,
    SCENE_VOLUME, SCENE_MUTE, SCENE_PARAMETER, SCENE_TARGET, SCENE_DEFAULT,
    SCENE_LINK_ADD, SCENE_LINK_REMOVE, SCENE_WARNING, SCENE_PATH_REMOVE,
};
struct scene_change {
    enum scene_change_kind kind;
    const char *subject, *parameter, *before, *after;
    bool blocking;
};
struct scene_plan;
/* Read-only: no workers, links, parameters, backup or recovery files change. */
struct scene_plan *scene_preview(const char *name, bool backup, char *error, size_t size);
void scene_plan_free(struct scene_plan *plan);
unsigned scene_plan_count(const struct scene_plan *plan);
unsigned scene_plan_blocked(const struct scene_plan *plan);
const struct scene_change *scene_plan_change(const struct scene_plan *plan, unsigned index);
const char *scene_plan_name(const struct scene_plan *plan);
const char *scene_change_name(enum scene_change_kind kind);
void scene_plan_print(const struct scene_plan *plan, bool json);
/* Reject an outdated preview; callers refresh it before asking to apply again. */
struct scene_job *scene_plan_apply(const struct scene_plan *plan, char *error, size_t size);
struct scene_job *scene_load_backup(char *error, size_t size);
/* step: 0 complete, -EAGAIN waiting, other negative values are failures.
 * No cached PipeWire pointers survive between calls. */
struct scene_job *scene_load(const char *name, char *error, size_t size);
/* Restore independent paths when external devices/applications are absent. */
struct scene_job *scene_load_available(const char *name, char *error, size_t size);
struct effect_chain;
/* Rebuild one chain and its dependent Sends, preserving the current state. */
struct scene_job *scene_edit_effect(const char *name, const struct effect_chain *chain, char *error, size_t size);
unsigned scene_job_skipped(const struct scene_job *job);
const char *scene_job_stage(const struct scene_job *job);
/* Exact managed paths being replaced, including dependent Sends. */
bool scene_job_replaces_path(const struct scene_job *job, const char *kind, const char *name);
int scene_step(struct scene_job *job, char *error, size_t size);
/* Route errors, timeout and cancellation through step until recovery finishes.
 * Returns true when the job handled the error and must continue polling. */
bool scene_job_error(struct scene_job *job, int code, const char *message);
bool scene_job_restoring(const struct scene_job *job);
unsigned scene_job_restore_failures(const struct scene_job *job);
const char *scene_job_failure(const struct scene_job *job);
const char *scene_job_restore_detail(const struct scene_job *job);
void scene_job_free(struct scene_job *job, bool cancel);
char *scene_startup_get(void);
int scene_startup_set(const char *name, char *error, size_t size);

/* The routing engine calls tick while holding the exclusive scene lock.
 * True delays routing until newly appearing endpoints have their state. */
struct scene_recovery;
struct scene_recovery *scene_recovery_new(void);
bool scene_recovery_tick(struct scene_recovery *recovery);
bool scene_recovery_error(struct scene_recovery *recovery, int code, const char *message);
void scene_recovery_free(struct scene_recovery *recovery);
int scene_recovery_clear(void);
int scene_recovery_print(bool json, char *error, size_t size);
