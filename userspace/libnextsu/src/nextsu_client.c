/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "nextsu_client.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef SYS_prctl
#error "SYS_prctl is required"
#endif

int nextsu_ctl_open(void)
{
	int fd = -1;
	long ret;

	errno = 0;
	/* The kernel intercepts this exact prctl() call in its prctl
	 * syscall wrapper and installs an anon-inode fd into our fd table,
	 * writing the new descriptor into `fd`.  A stock kernel simply
	 * returns -EINVAL and leaves `fd` untouched. */
	ret = syscall(SYS_prctl, (unsigned long)NEXTSU_PRCTL_MAGIC,
		      (unsigned long)NEXTSU_PRCTL_INSTALL_FD,
		      (unsigned long)&fd, 0UL, 0UL);
	if (fd >= 0)
		return fd;
	if (ret == 0)
		return -EIO;
	return errno ? -errno : -ENODEV;
}

void nextsu_ctl_close(int fd)
{
	if (fd >= 0)
		close(fd);
}

int nextsu_get_info(int fd, struct nextsu_info *info)
{
	if (!info)
		return -EINVAL;
	memset(info, 0, sizeof(*info));
	if (ioctl(fd, NEXTSU_IOC_GET_INFO, info) < 0)
		return -errno;
	return 0;
}

int nextsu_get_allowlist(int fd, struct nextsu_allowlist *list)
{
	if (!list)
		return -EINVAL;
	memset(list, 0, sizeof(*list));
	if (ioctl(fd, NEXTSU_IOC_GET_ALLOWLIST, list) < 0)
		return -errno;
	if (list->count > NEXTSU_MAX_ALLOW_ENTRIES)
		return -EPROTO;
	return 0;
}

int nextsu_set_allowlist(int fd, const struct nextsu_allowlist *list)
{
	if (!list || list->count > NEXTSU_MAX_ALLOW_ENTRIES)
		return -EINVAL;
	if (ioctl(fd, NEXTSU_IOC_SET_ALLOWLIST, list) < 0)
		return -errno;
	return 0;
}

int nextsu_allowlist_find(const struct nextsu_allowlist *list, uint32_t uid)
{
	uint32_t appid = uid % NEXTSU_PER_USER_RANGE;

	if (!list)
		return -1;
	for (uint32_t i = 0; i < list->count && i < NEXTSU_MAX_ALLOW_ENTRIES; i++) {
		if (list->entries[i].uid == appid)
			return (int)i;
	}
	return -1;
}

int nextsu_allow_uid(int fd, uint32_t uid, uint32_t flags)
{
	struct nextsu_allowlist *list;
	int idx, ret;

	uid %= NEXTSU_PER_USER_RANGE;
	list = calloc(1, sizeof(*list));
	if (!list)
		return -ENOMEM;
	ret = nextsu_get_allowlist(fd, list);
	if (ret)
		goto out;

	idx = nextsu_allowlist_find(list, uid);
	if (idx >= 0) {
		list->entries[idx].flags = flags;
	} else {
		if (list->count >= NEXTSU_MAX_ALLOW_ENTRIES) {
			ret = -ENOSPC;
			goto out;
		}
		list->entries[list->count].uid = uid;
		list->entries[list->count].flags = flags;
		list->count++;
	}
	ret = nextsu_set_allowlist(fd, list);
out:
	free(list);
	return ret;
}

int nextsu_revoke_uid(int fd, uint32_t uid)
{
	struct nextsu_allowlist *list;
	int idx, ret;

	uid %= NEXTSU_PER_USER_RANGE;
	list = calloc(1, sizeof(*list));
	if (!list)
		return -ENOMEM;
	ret = nextsu_get_allowlist(fd, list);
	if (ret)
		goto out;

	idx = nextsu_allowlist_find(list, uid);
	if (idx < 0) {
		ret = 0;
		goto out;
	}
	for (uint32_t i = (uint32_t)idx; i + 1 < list->count; i++)
		list->entries[i] = list->entries[i + 1];
	list->count--;
	ret = nextsu_set_allowlist(fd, list);
out:
	free(list);
	return ret;
}

int nextsu_get_logs(int fd, struct nextsu_log_entry *entries, uint32_t max_count)
{
	struct nextsu_log_query q;

	if (!entries && max_count)
		return -EINVAL;
	if (max_count > NEXTSU_MAX_LOG_ENTRIES)
		max_count = NEXTSU_MAX_LOG_ENTRIES;
	memset(&q, 0, sizeof(q));
	q.max_count = max_count;
	q.entries = (uint64_t)(uintptr_t)entries;
	if (ioctl(fd, NEXTSU_IOC_GET_LOGS, &q) < 0)
		return -errno;
	if (q.count > max_count)
		return -EPROTO;
	return (int)q.count;
}

int nextsu_clear_logs(int fd)
{
	if (ioctl(fd, NEXTSU_IOC_CLEAR_LOGS, 0) < 0)
		return -errno;
	return 0;
}

const char *nextsu_version_string(void)
{
	return NEXTSU_VERSION_STR;
}

int nextsu_version_code(void)
{
	return NEXTSU_VERSION_CODE;
}
