// SPDX-License-Identifier: GPL-2.0-only
/*
 * NextSU credential helpers.
 *
 * NextSU uses kernel credentials derived from init_task (global root,
 * full capabilities, kernel SELinux SID) for privileged file access and
 * for the su redirect.  Subjective overrides are scoped tightly around
 * individual operations; no override is ever held across an exec.
 */
#include "nextsu.h"

#include <linux/cred.h>
#include <linux/err.h>
#include <linux/fcntl.h>
#include <linux/fdtable.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/sched.h>
#include <linux/string.h>

/*
 * Close an installed fd.  Linux 5.11 renamed __close_fd(files, fd) to
 * close_fd(fd); resolving at runtime also copes with vendor backports.
 */
int __nocfi nextsu_close_fd(unsigned int fd)
{
	static int (*close_fd_fn)(unsigned int);
	static int (*__close_fd_fn)(struct files_struct *, unsigned int);

	if (!close_fd_fn && !__close_fd_fn) {
		close_fd_fn = (void *)nextsu_lookup_symbol("close_fd");
		__close_fd_fn = (void *)nextsu_lookup_symbol("__close_fd");
	}
	if (close_fd_fn)
		return close_fd_fn(fd);
	if (__close_fd_fn)
		return __close_fd_fn(current->files, fd);
	return -ENOSYS;
}

static struct task_struct *nextsu_init_task;

static struct task_struct *nextsu_get_init_task(void)
{
	if (unlikely(!nextsu_init_task)) {
		nextsu_init_task = (struct task_struct *)
			nextsu_lookup_symbol("init_task");
		if (!nextsu_init_task)
			pr_err(NEXTSU_LOGTAG "cannot resolve init_task\n");
	}
	return nextsu_init_task;
}

struct cred *nextsu_prepare_root_cred(void)
{
	struct task_struct *init = nextsu_get_init_task();

	if (!init)
		return NULL;
	return prepare_kernel_cred(init);
}

int nextsu_root_begin(struct nextsu_root_scope *scope)
{
	struct cred *root;

	if (!scope)
		return -EINVAL;

	root = nextsu_prepare_root_cred();
	if (!root)
		return -ENOMEM;

	scope->root = root;
	scope->old = override_creds(root);
	return 0;
}

void nextsu_root_end(struct nextsu_root_scope *scope)
{
	if (!scope || !scope->root)
		return;

	revert_creds(scope->old);
	/*
	 * 5.10's override_creds() takes its own reference and revert_creds()
	 * drops it.  6.18's inline versions transfer the caller's reference
	 * into current->cred and hand it back on revert.  In both cases the
	 * reference created by prepare_kernel_cred() is still ours to drop.
	 */
	put_cred(scope->root);
	scope->root = NULL;
	scope->old = NULL;
}

int nextsu_read_file(const char *path, char *buf, size_t max, size_t *out_len)
{
	struct nextsu_root_scope scope;
	struct file *file;
	loff_t pos = 0;
	size_t total = 0, limit;
	int ret;

	/* max is the total buffer capacity, including the trailing NUL. */
	if (!path || !buf || !out_len || max == 0)
		return -EINVAL;
	limit = max - 1;

	ret = nextsu_root_begin(&scope);
	if (ret)
		return ret;

	file = filp_open(path, O_RDONLY | O_LARGEFILE, 0);
	if (IS_ERR(file)) {
		ret = PTR_ERR(file);
		goto out_scope;
	}

	if (!S_ISREG(file_inode(file)->i_mode)) {
		ret = -EINVAL;
		goto out_file;
	}

	while (total < limit) {
		size_t want = min(limit - total, (size_t)SZ_64K);
		ssize_t n;

		n = kernel_read(file, buf + total, want, &pos);
		if (n == -EINTR)
			continue;
		if (n < 0) {
			ret = (int)n;
			goto out_file;
		}
		if (n == 0)
			break;
		total += (size_t)n;
	}

	if (total == limit) {
		ssize_t n;

		do {
			char extra;

			n = kernel_read(file, &extra, 1, &pos);
		} while (n == -EINTR);
		if (n > 0) {
			ret = -EFBIG;
			goto out_file;
		}
		if (n < 0) {
			ret = (int)n;
			goto out_file;
		}
	}

	buf[total] = '\0';
	*out_len = total;
	ret = 0;

out_file:
	filp_close(file, NULL);
out_scope:
	nextsu_root_end(&scope);
	return ret;
}

int nextsu_write_file(const char *path, const char *buf, size_t len,
		      int flags, umode_t mode)
{
	struct nextsu_root_scope scope;
	struct file *file;
	loff_t pos = 0;
	size_t total = 0;
	int ret;

	if (!path || !buf)
		return -EINVAL;

	ret = nextsu_root_begin(&scope);
	if (ret)
		return ret;

	file = filp_open(path, flags | O_LARGEFILE, mode);
	if (IS_ERR(file)) {
		ret = PTR_ERR(file);
		goto out_scope;
	}

	while (total < len) {
		size_t want = min(len - total, (size_t)SZ_64K);
		ssize_t n;

		n = kernel_write(file, buf + total, want, &pos);
		if (n == -EINTR)
			continue;
		if (n < 0) {
			ret = (int)n;
			goto out_file;
		}
		if (n == 0) {
			ret = -EIO;
			goto out_file;
		}
		total += (size_t)n;
	}
	ret = 0;

out_file:
	filp_close(file, NULL);
out_scope:
	nextsu_root_end(&scope);
	return ret;
}
