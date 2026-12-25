// SPDX-License-Identifier: GPL-2.0-only
/*
 * NextSU in-kernel log ring.  This is a small, fixed-size audit trail of
 * su redirects, manager authentications and allowlist operations, exposed
 * through NEXTSU_IOC_GET_LOGS.
 */
#include "nextsu.h"

#include <linux/ktime.h>
#include <linux/sched.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/timekeeping.h>

static DEFINE_SPINLOCK(nextsu_log_lock);
static struct nextsu_log_entry nextsu_log_ring[NEXTSU_MAX_LOG_ENTRIES];
static u32 nextsu_log_next;
static u32 nextsu_log_count;

void nextsu_log_init(void)
{
	unsigned long flags;

	spin_lock_irqsave(&nextsu_log_lock, flags);
	memset(nextsu_log_ring, 0, sizeof(nextsu_log_ring));
	nextsu_log_next = 0;
	nextsu_log_count = 0;
	spin_unlock_irqrestore(&nextsu_log_lock, flags);
}

void nextsu_log_emit(u32 type, u32 uid, const char *fmt, ...)
{
	struct nextsu_log_entry entry;
	unsigned long flags;
	va_list args;

	memset(&entry, 0, sizeof(entry));
	entry.timestamp_ns = ktime_get_real_ns();
	entry.pid = task_pid_nr(current);
	entry.uid = uid;
	entry.type = type;
	strscpy(entry.comm, current->comm, sizeof(entry.comm));

	va_start(args, fmt);
	vsnprintf(entry.msg, sizeof(entry.msg), fmt, args);
	va_end(args);

	spin_lock_irqsave(&nextsu_log_lock, flags);
	nextsu_log_ring[nextsu_log_next] = entry;
	nextsu_log_next = (nextsu_log_next + 1) % NEXTSU_MAX_LOG_ENTRIES;
	if (nextsu_log_count < NEXTSU_MAX_LOG_ENTRIES)
		nextsu_log_count++;
	spin_unlock_irqrestore(&nextsu_log_lock, flags);

#if NEXTSU_CONFIG_SECURITY_LOG
	if (type == NEXTSU_LOG_SU || type == NEXTSU_LOG_DENIED ||
	    type == NEXTSU_LOG_MANAGER || type == NEXTSU_LOG_ALLOW)
		pr_info(NEXTSU_LOGTAG "%s: %s\n", entry.comm, entry.msg);
#endif
}

/* Copy up to max_count most recent entries in chronological order. */
u32 nextsu_log_snapshot(struct nextsu_log_entry *out, u32 max_count)
{
	unsigned long flags;
	u32 count;
	u32 start;
	u32 i;

	if (!out || !max_count)
		return 0;

	spin_lock_irqsave(&nextsu_log_lock, flags);
	count = min(max_count, nextsu_log_count);
	start = (nextsu_log_next + NEXTSU_MAX_LOG_ENTRIES - count) %
		NEXTSU_MAX_LOG_ENTRIES;
	for (i = 0; i < count; i++)
		out[i] = nextsu_log_ring[(start + i) % NEXTSU_MAX_LOG_ENTRIES];
	spin_unlock_irqrestore(&nextsu_log_lock, flags);
	return count;
}

void nextsu_log_clear(void)
{
	unsigned long flags;

	spin_lock_irqsave(&nextsu_log_lock, flags);
	nextsu_log_next = 0;
	nextsu_log_count = 0;
	spin_unlock_irqrestore(&nextsu_log_lock, flags);
}
