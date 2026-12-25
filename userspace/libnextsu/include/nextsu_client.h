/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * libnextsu - userspace client library for the NextSU kernel supercall
 * interface.
 */
#ifndef NEXTSU_CLIENT_H
#define NEXTSU_CLIENT_H

#include <sys/types.h>
#include <stdint.h>

#include "nextsu.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Install a supercall fd via the prctl() bootstrap.  Returns a
 * non-negative fd on success, or a negative errno-style value. */
int nextsu_ctl_open(void);

/* Close a fd returned by nextsu_ctl_open(). */
void nextsu_ctl_close(int fd);

int nextsu_get_info(int fd, struct nextsu_info *info);

int nextsu_get_allowlist(int fd, struct nextsu_allowlist *list);
int nextsu_set_allowlist(int fd, const struct nextsu_allowlist *list);

/* Read-modify-write helpers.  Return 0 on success, -errno on failure. */
int nextsu_allow_uid(int fd, uint32_t uid, uint32_t flags);
int nextsu_revoke_uid(int fd, uint32_t uid);

/* Returns index in list, or -1 if the uid is not allowed. */
int nextsu_allowlist_find(const struct nextsu_allowlist *list, uint32_t uid);

/* Fetch up to max_count log entries.  On success returns the number of
 * entries written (>= 0). */
int nextsu_get_logs(int fd, struct nextsu_log_entry *entries, uint32_t max_count);
int nextsu_clear_logs(int fd);

const char *nextsu_version_string(void);
int nextsu_version_code(void);

#ifdef __cplusplus
}
#endif

#endif /* NEXTSU_CLIENT_H */
