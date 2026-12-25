/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NEXTSU_CLI_H
#define NEXTSU_CLI_H

#include <stddef.h>
#include <sys/types.h>

#include "nextsu_client.h"

#define NEXTSU_DEFAULT_ROOT NEXTSU_ADB_DIR

extern const char *g_nextsu_root;

/* Resolve <root>/<rel> into a newly allocated string. */
char *nextsu_root_path(const char *rel);

int su_mode_main(int argc, char **argv);
int cli_mode_main(int argc, char **argv);

/* Send a single-line request to nextsud.  On success returns 0 and
 * stores a malloc'd payload (NUL terminated) in *payload.  On failure
 * returns a negative errno and stores a malloc'd error message in
 * *errmsg (if non-NULL). */
int nextsu_daemon_request(const char *request, char **payload, char **errmsg);

#endif /* NEXTSU_CLI_H */
