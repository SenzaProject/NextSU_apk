// SPDX-License-Identifier: GPL-2.0-only
/*
 * NextSU UID allowlist.
 *
 * Entries are keyed by Android application ID (uid % 100000), not by a
 * full uid, so one allowlist entry covers all users of an app.
 *
 * Readers in the syscall hot path use an RCU-protected immutable snapshot;
 * the mutex is only taken for the initial lazy load and for SET_ALLOWLIST.
 * The list is mirrored to NEXTSU_ALLOWLIST_PATH when persistence is enabled.
 */
#include "nextsu.h"

#include <linux/fcntl.h>
#include <linux/lockdep.h>
#include <linux/rcupdate.h>
#include <linux/slab.h>
#include <linux/string.h>

struct nextsu_allow_snapshot {
	u32 count;
	struct nextsu_allow_entry entries[];
};

static DEFINE_MUTEX(nextsu_allow_lock);
static struct nextsu_allow_snapshot __rcu *nextsu_allow_snap;
static bool nextsu_allow_loaded;
static struct nextsu_allow_snapshot nextsu_allow_empty;

static bool parse_u32_dec(const char **pp, u32 *out)
{
	const char *p = *pp;
	u64 value = 0;
	int digits = 0;

	while (*p >= '0' && *p <= '9') {
		value = value * 10 + (u32)(*p - '0');
		if (value > 0xffffffffULL)
			return false;
		p++;
		digits++;
	}
	if (!digits)
		return false;
	*pp = p;
	*out = (u32)value;
	return true;
}

static void allow_free_snapshot(struct nextsu_allow_snapshot *snap)
{
	if (!snap || snap == &nextsu_allow_empty)
		return;
	synchronize_rcu();
	kfree(snap);
}

static struct nextsu_allow_snapshot *allow_alloc_snapshot(
	const struct nextsu_allow_entry *entries, u32 count)
{
	struct nextsu_allow_snapshot *snap;
	size_t size;

	if (!count)
		return &nextsu_allow_empty;
	size = sizeof(*snap) + count * sizeof(snap->entries[0]);
	snap = kmalloc(size, GFP_KERNEL);
	if (!snap)
		return NULL;
	snap->count = count;
	memcpy(snap->entries, entries, count * sizeof(snap->entries[0]));
	return snap;
}

static void allow_load_locked(void)
{
	char *buf;
	size_t len = 0;
	char *line;
	struct nextsu_allow_entry *tmp;
	u32 count = 0;
	struct nextsu_allow_snapshot *snap;
	int ret;

	if (nextsu_allow_loaded)
		return;
	nextsu_allow_loaded = true;

	if (!NEXTSU_CONFIG_PERSIST) {
		rcu_assign_pointer(nextsu_allow_snap, &nextsu_allow_empty);
		return;
	}

	buf = kmalloc(64 * 1024 + 1, GFP_KERNEL);
	if (!buf) {
		pr_warn(NEXTSU_LOGTAG "allowlist: out of memory loading file\n");
		rcu_assign_pointer(nextsu_allow_snap, &nextsu_allow_empty);
		return;
	}
	/* Keep the 4 KiB staging array off the kernel stack. */
	tmp = kmalloc_array(NEXTSU_MAX_ALLOW_ENTRIES, sizeof(*tmp),
			    GFP_KERNEL);
	if (!tmp) {
		pr_warn(NEXTSU_LOGTAG "allowlist: out of memory loading file\n");
		kfree(buf);
		rcu_assign_pointer(nextsu_allow_snap, &nextsu_allow_empty);
		return;
	}

	ret = nextsu_read_file(NEXTSU_ALLOWLIST_PATH, buf, 64 * 1024 + 1, &len);
	if (ret) {
		if (ret != -ENOENT)
			pr_warn(NEXTSU_LOGTAG "allowlist: cannot read %s: %d\n",
				NEXTSU_ALLOWLIST_PATH, ret);
		kfree(buf);
		kfree(tmp);
		rcu_assign_pointer(nextsu_allow_snap, &nextsu_allow_empty);
		return;
	}

	line = buf;
	while (line && *line) {
		char *nl = strchr(line, '\n');
		const char *p = line;
		u32 appid, flags = NEXTSU_ALLOW_ROOT;
		u32 i;

		if (nl) {
			*nl = '\0';
			line = nl + 1;
		} else {
			line = NULL;
		}

		while (*p == ' ' || *p == '\t' || *p == '\r')
			p++;
		if (*p == '\0' || *p == '#')
			continue;
		if (!parse_u32_dec(&p, &appid))
			continue;

		if (*p == ' ' || *p == '\t') {
			while (*p == ' ' || *p == '\t' || *p == '\r')
				p++;
			if (*p >= '0' && *p <= '9' && !parse_u32_dec(&p, &flags))
				flags = 0;
		}

		appid %= NEXTSU_PER_USER_RANGE;
		if (!appid)
			continue;
		flags &= NEXTSU_ALLOW_MASK;
		if (!flags)
			continue;
		if (count >= NEXTSU_MAX_ALLOW_ENTRIES)
			break;

		for (i = 0; i < count; i++) {
			if (tmp[i].uid == appid)
				break;
		}
		if (i < count)
			continue;

		tmp[count].uid = appid;
		tmp[count].flags = flags;
		count++;
	}
	kfree(buf);

	snap = allow_alloc_snapshot(tmp, count);
	kfree(tmp);
	if (!snap)
		snap = &nextsu_allow_empty;
	rcu_assign_pointer(nextsu_allow_snap, snap);
}

static void allow_ensure_loaded(void)
{
	struct nextsu_allow_snapshot *snap;

	rcu_read_lock();
	snap = rcu_dereference(nextsu_allow_snap);
	rcu_read_unlock();
	if (snap)
		return;

	mutex_lock(&nextsu_allow_lock);
	allow_load_locked();
	mutex_unlock(&nextsu_allow_lock);
}

static int allow_save_array(const struct nextsu_allow_entry *entries, u32 count)
{
	char *buf;
	size_t len = 0;
	u32 i;
	int ret;

	if (!NEXTSU_CONFIG_PERSIST)
		return 0;

	buf = kmalloc(NEXTSU_MAX_ALLOW_ENTRIES * 24 + 1, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	for (i = 0; i < count; i++) {
		int n = snprintf(buf + len, NEXTSU_MAX_ALLOW_ENTRIES * 24 + 1 - len,
				 "%u %u\n", entries[i].uid, entries[i].flags);
		if (n < 0 || len + (size_t)n > NEXTSU_MAX_ALLOW_ENTRIES * 24) {
			kfree(buf);
			return -E2BIG;
		}
		len += (size_t)n;
	}

	ret = nextsu_write_file(NEXTSU_ALLOWLIST_PATH, buf, len,
				O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (ret)
		pr_warn(NEXTSU_LOGTAG "allowlist: cannot write %s: %d\n",
			NEXTSU_ALLOWLIST_PATH, ret);
	kfree(buf);
	return ret;
}

void nextsu_allowlist_init(void)
{
	memset(&nextsu_allow_empty, 0, sizeof(nextsu_allow_empty));
	mutex_lock(&nextsu_allow_lock);
	nextsu_allow_loaded = false;
	rcu_assign_pointer(nextsu_allow_snap, NULL);
	if (!NEXTSU_CONFIG_PERSIST) {
		nextsu_allow_loaded = true;
		rcu_assign_pointer(nextsu_allow_snap, &nextsu_allow_empty);
	}
	mutex_unlock(&nextsu_allow_lock);
}

void nextsu_allowlist_exit(void)
{
	struct nextsu_allow_snapshot *snap;

	mutex_lock(&nextsu_allow_lock);
	nextsu_allow_loaded = false;
	snap = rcu_dereference_protected(nextsu_allow_snap,
					lockdep_is_held(&nextsu_allow_lock));
	rcu_assign_pointer(nextsu_allow_snap, NULL);
	mutex_unlock(&nextsu_allow_lock);
	allow_free_snapshot(snap);
}

bool nextsu_allowlist_contains(u32 appid)
{
	struct nextsu_allow_snapshot *snap;
	bool found = false;
	u32 i;

	appid %= NEXTSU_PER_USER_RANGE;
	if (!appid)
		return false;

	allow_ensure_loaded();

	rcu_read_lock();
	snap = rcu_dereference(nextsu_allow_snap);
	if (snap) {
		for (i = 0; i < snap->count; i++) {
			if (snap->entries[i].uid == appid &&
			    (snap->entries[i].flags & NEXTSU_ALLOW_ROOT)) {
				found = true;
				break;
			}
		}
	}
	rcu_read_unlock();
	return found;
}

u32 nextsu_allowlist_count(void)
{
	struct nextsu_allow_snapshot *snap;
	u32 count;

	allow_ensure_loaded();
	rcu_read_lock();
	snap = rcu_dereference(nextsu_allow_snap);
	count = snap ? snap->count : 0;
	rcu_read_unlock();
	return count;
}

int nextsu_allowlist_get(struct nextsu_allowlist *out)
{
	struct nextsu_allow_snapshot *snap;

	if (!out)
		return -EINVAL;

	allow_ensure_loaded();
	memset(out, 0, sizeof(*out));
	rcu_read_lock();
	snap = rcu_dereference(nextsu_allow_snap);
	if (snap) {
		out->count = snap->count;
		if (snap->count)
			memcpy(out->entries, snap->entries,
			       snap->count * sizeof(out->entries[0]));
	}
	rcu_read_unlock();
	return 0;
}

int nextsu_allowlist_set(const struct nextsu_allowlist *in)
{
	struct nextsu_allow_entry *tmp;
	struct nextsu_allow_snapshot *new_snap;
	struct nextsu_allow_snapshot *old_snap;
	u32 count;
	u32 i, j;
	int ret = 0;

	if (!in || in->count > NEXTSU_MAX_ALLOW_ENTRIES)
		return -EINVAL;

	count = in->count;
	tmp = kmalloc_array(NEXTSU_MAX_ALLOW_ENTRIES, sizeof(*tmp), GFP_KERNEL);
	if (!tmp)
		return -ENOMEM;

	for (i = 0; i < count; i++) {
		u32 appid = in->entries[i].uid % NEXTSU_PER_USER_RANGE;
		u32 flags = in->entries[i].flags;

		if (!appid || !flags || (flags & ~NEXTSU_ALLOW_MASK)) {
			ret = -EINVAL;
			goto out_tmp;
		}
		for (j = 0; j < i; j++) {
			if (tmp[j].uid == appid) {
				ret = -EINVAL;
				goto out_tmp;
			}
		}
		tmp[i].uid = appid;
		tmp[i].flags = flags & NEXTSU_ALLOW_MASK;
	}

	new_snap = allow_alloc_snapshot(tmp, count);
	if (!new_snap) {
		ret = -ENOMEM;
		goto out_tmp;
	}

	mutex_lock(&nextsu_allow_lock);
	/* Persist first so a failed write leaves the live list unchanged. */
	ret = allow_save_array(tmp, count);
	if (!ret) {
		old_snap = rcu_dereference_protected(nextsu_allow_snap,
						     lockdep_is_held(&nextsu_allow_lock));
		rcu_assign_pointer(nextsu_allow_snap, new_snap);
		nextsu_allow_loaded = true;
	} else {
		old_snap = NULL;
	}
	mutex_unlock(&nextsu_allow_lock);

	if (ret) {
		allow_free_snapshot(new_snap);
	} else {
		allow_free_snapshot(old_snap);
	}

out_tmp:
	kfree(tmp);
	return ret;
}
