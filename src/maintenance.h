#pragma once
#include <stdbool.h>
#include <stddef.h>
/* Offline commands. Import validates in a separate process, then exchanges the
 * complete directory under a stable lock and retains the previous directory. */
int maintenance_cli(const char *operation,const char *path,const char *expected,bool json);
