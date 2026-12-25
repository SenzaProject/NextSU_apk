// SPDX-License-Identifier: GPL-2.0-only
/*
 * NextSU supercall fd and ioctl interface.
 *
 * Any process may obtain an anonymous-inode fd through a dedicated prctl()
 * command.  The fd itself is harmless; allowlist and log ioctls require
 * either real uid 0 or a manager authenticated on first use of this fd.
 */
#include "nextsu.h"

#include <generated/utsrelease.h>
#include <linux/anon_inodes.h>
#include <linux/cred.h>
#include <linux/fcntl.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>

struct nextsu_fd_priv {
	struct mutex lock;
	bool privileged;
	u32 auth_uid;
};

static bool nextsu_check_privileged(struct nextsu_fd_priv *priv)
{
	u32 uid = __kuid_val(current_uid());
	bool allowed = false;

	if (uid == 0)
		return true;

	mutex_lock(&priv->lock);
	if (priv->privileged) {
		allowed = priv->auth_uid == uid;
	} else if (nextsu_manager_authenticate(uid) == 0) {
		priv->privileged = true;
		priv->auth_uid = uid;
		allowed = true;
	}
	mutex_unlock(&priv->lock);
	return allowed;
}

static long nextsu_ioctl_get_info(struct nextsu_info __user *uinfo)
{
	struct nextsu_info info;
	u64 features = NEXTSU_FEATURE_SUCOMPAT | NEXTSU_FEATURE_LOGS;

	memset(&info, 0, sizeof(info));
	info.version_code = NEXTSU_VERSION_CODE;
	info.abi_version = NEXTSU_ABI_VERSION;
#if NEXTSU_CONFIG_PERSIST
	features |= NEXTSU_FEATURE_ALLOWLIST_PERSIST;
#endif
	if (nextsu_manager_configured())
		features |= NEXTSU_FEATURE_MANAGER_AUTH;
	info.features = features;
	nextsu_manager_info(&info.manager_appid, &info.manager_present);
	info.allow_count = nextsu_allowlist_count();
	strscpy(info.kernel_release, UTS_RELEASE, sizeof(info.kernel_release));
	strscpy(info.arch, "arm64", sizeof(info.arch));

	if (copy_to_user(uinfo, &info, sizeof(info)))
		return -EFAULT;
	return 0;
}

static long nextsu_ioctl_get_allowlist(void __user *uarg)
{
	struct nextsu_allowlist *list;
	int ret;

	list = kmalloc(sizeof(*list), GFP_KERNEL);
	if (!list)
		return -ENOMEM;
	ret = nextsu_allowlist_get(list);
	if (!ret && copy_to_user(uarg, list, sizeof(*list)))
		ret = -EFAULT;
	kfree(list);
	return ret;
}

static long nextsu_ioctl_set_allowlist(void __user *uarg)
{
	struct nextsu_allowlist *list;
	int ret;

	list = kmalloc(sizeof(*list), GFP_KERNEL);
	if (!list)
		return -ENOMEM;
	if (copy_from_user(list, uarg, sizeof(*list))) {
		kfree(list);
		return -EFAULT;
	}
	ret = nextsu_allowlist_set(list);
	if (!ret) {
		nextsu_log_emit(NEXTSU_LOG_ALLOW, __kuid_val(current_uid()),
				"allowlist updated (%u entries)", list->count);
	}
	kfree(list);
	return ret;
}

static long nextsu_ioctl_get_logs(void __user *uarg)
{
	struct nextsu_log_query q;
	struct nextsu_log_entry *entries = NULL;
	u32 want;
	u32 got = 0;
	long ret = 0;

	if (copy_from_user(&q, uarg, sizeof(q)))
		return -EFAULT;

	want = min(q.max_count, (u32)NEXTSU_MAX_LOG_ENTRIES);
	if (want) {
		entries = kmalloc_array(want, sizeof(*entries), GFP_KERNEL);
		if (!entries)
			return -ENOMEM;
		got = nextsu_log_snapshot(entries, want);
		if (got && copy_to_user((void __user *)(uintptr_t)q.entries,
					entries, got * sizeof(*entries)))
			ret = -EFAULT;
		kfree(entries);
	}
	if (ret)
		return ret;

	q.count = got;
	if (copy_to_user(uarg, &q, sizeof(q)))
		return -EFAULT;
	return 0;
}

static long nextsu_supercall_ioctl(struct file *file, unsigned int cmd,
				   unsigned long arg)
{
	struct nextsu_fd_priv *priv = file->private_data;

	if (!priv)
		return -EBADF;

	switch (cmd) {
	case NEXTSU_IOC_GET_INFO:
		return nextsu_ioctl_get_info((void __user *)arg);

	case NEXTSU_IOC_GET_ALLOWLIST:
		if (!nextsu_check_privileged(priv))
			return -EACCES;
		return nextsu_ioctl_get_allowlist((void __user *)arg);

	case NEXTSU_IOC_SET_ALLOWLIST:
		if (!nextsu_check_privileged(priv))
			return -EACCES;
		return nextsu_ioctl_set_allowlist((void __user *)arg);

	case NEXTSU_IOC_GET_LOGS:
		if (!nextsu_check_privileged(priv))
			return -EACCES;
		return nextsu_ioctl_get_logs((void __user *)arg);

	case NEXTSU_IOC_CLEAR_LOGS:
		if (!nextsu_check_privileged(priv))
			return -EACCES;
		nextsu_log_clear();
		return 0;

	default:
		return -ENOTTY;
	}
}

static int nextsu_supercall_release(struct inode *inode, struct file *file)
{
	struct nextsu_fd_priv *priv = file->private_data;

	(void)inode;
	if (priv) {
		mutex_destroy(&priv->lock);
		kfree(priv);
		file->private_data = NULL;
		module_put(THIS_MODULE);
	}
	return 0;
}

const struct file_operations nextsu_supercall_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = nextsu_supercall_ioctl,
	.release = nextsu_supercall_release,
	.llseek = noop_llseek,
};

int nextsu_install_supercall_fd(int __user *out_fd)
{
	struct nextsu_fd_priv *priv;
	int fd;

	if (!out_fd)
		return -EFAULT;

	priv = kzalloc(sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;
	mutex_init(&priv->lock);
	priv->privileged = false;
	priv->auth_uid = 0;

	if (!try_module_get(THIS_MODULE)) {
		mutex_destroy(&priv->lock);
		kfree(priv);
		return -ENODEV;
	}

	fd = anon_inode_getfd("nextsu", &nextsu_supercall_fops, priv,
			      O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		module_put(THIS_MODULE);
		mutex_destroy(&priv->lock);
		kfree(priv);
		return fd;
	}

	if (copy_to_user(out_fd, &fd, sizeof(fd))) {
		nextsu_close_fd((unsigned int)fd);
		return -EFAULT;
	}
	return 0;
}
