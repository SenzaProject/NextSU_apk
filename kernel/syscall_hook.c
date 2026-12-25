// SPDX-License-Identifier: GPL-2.0-only
/*
 * NextSU syscall hooks.
 *
 * NextSU replaces a handful of entries in the arm64 sys_call_table:
 *
 *   prctl       - supercall fd installation
 *   execve      - su compatibility redirect
 *   execveat    - su compatibility redirect
 *   faccessat   - hide/emulate su metadata for trusted callers
 *   faccessat2  - same as faccessat with flags
 *   newfstatat  - redirect stat of su to the nextsu binary
 *   statx       - same as newfstatat
 *   readlinkat  - report /system/bin/su as a non-symlink
 *
 * The table lives in read-only kernel memory; memory.c patches each
 * entry through a temporary fixmap with all CPUs stopped.
 */
#include "nextsu.h"

#include <linux/cred.h>
#include <linux/fcntl.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/ptrace.h>
#include <linux/sched.h>
#include <linux/string.h>
#include <linux/uaccess.h>

#include <asm/memory.h>
#include <asm/syscall.h>
#include <asm/unistd.h>

#ifndef __nocfi
#define __nocfi
#endif

/* Userspace access(2) mode bits (the kernel headers do not define R_OK
 * and friends; values are fixed by the Linux ABI). */
#define NEXTSU_X_OK 1
#define NEXTSU_W_OK 2
#define NEXTSU_R_OK 4
#define NEXTSU_ACCESS_MODE_MASK (NEXTSU_X_OK | NEXTSU_W_OK | NEXTSU_R_OK)
#define NEXTSU_ACCESS_FLAGS_MASK \
	(AT_EACCESS | AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)

static syscall_fn_t orig_prctl;
static syscall_fn_t orig_execve;
static syscall_fn_t orig_execveat;
static syscall_fn_t orig_faccessat;
#ifdef __NR_faccessat2
static syscall_fn_t orig_faccessat2;
#endif
static syscall_fn_t orig_newfstatat;
static syscall_fn_t orig_statx;
static syscall_fn_t orig_readlinkat;

/*
 * Build a short-lived string just below the current user stack pointer so
 * we can hand a kernel-chosen path to an existing syscall implementation.
 * The bytes stay valid for the duration of the syscall and are never
 * dereferenced by the caller after return.
 */
static void __user *nextsu_user_stack_buffer(const void *data, size_t len)
{
	char __user *p;

	if (!data || !len || len > 512)
		return NULL;

	p = (char __user *)current_user_stack_pointer() - len;
	if (copy_to_user(p, data, len))
		return NULL;
	return p;
}

static bool nextsu_path_is_su(const char __user *filename)
{
	char path[64];
	unsigned long addr;
	long n;

	if (!filename)
		return false;

	addr = untagged_addr((unsigned long)filename);
	n = strncpy_from_user(path, (const char __user *)addr, sizeof(path));
	if (n < 0 || (size_t)n >= sizeof(path))
		return false;
	path[sizeof(path) - 1] = '\0';
	return strcmp(path, NEXTSU_SU_PATH) == 0;
}

bool nextsu_uid_trusted(u32 uid)
{
	u32 appid;

	if (uid == 0)
		return true;

	appid = uid % NEXTSU_PER_USER_RANGE;
	if (!appid)
		return false;

	if (nextsu_allowlist_contains(appid))
		return true;

	/* The manager is auto-trusted only once its package name, uid and
	 * pinned APK signing certificate have all been verified. */
	if (nextsu_manager_uid_trusted((uid_t)uid))
		return true;

	return false;
}

/* ------------------------------------------------------------------ */
/* prctl: supercall fd bootstrap                                       */
/* ------------------------------------------------------------------ */

static long __nocfi nextsu_sys_prctl(const struct pt_regs *regs)
{
	unsigned long option = regs->regs[0];
	unsigned long arg2 = regs->regs[1];
	unsigned long arg3 = regs->regs[2];

	if (option == NEXTSU_PRCTL_MAGIC &&
	    arg2 == NEXTSU_PRCTL_INSTALL_FD &&
	    arg3 && regs->regs[3] == 0 && regs->regs[4] == 0)
		return nextsu_install_supercall_fd((int __user *)arg3);

	return orig_prctl(regs);
}

/* ------------------------------------------------------------------ */
/* execve / execveat: su compatibility redirect                        */
/* ------------------------------------------------------------------ */

static long __nocfi nextsu_su_redirect(const struct pt_regs *regs, bool is_execveat,
			       u32 caller_uid, syscall_fn_t orig)
{
	struct pt_regs r;
	const struct cred *old = current->cred;
	struct cred *root;
	struct file *file;
	char __user *empty;
	int fd;
	long ret;

	root = nextsu_prepare_root_cred();
	if (!root)
		return orig(regs);

	/*
	 * Keep an extra reference to the caller's credentials so they survive
	 * commit_creds(root).  If the exec fails we transfer that reference
	 * back with commit_creds(); if it succeeds we release it.
	 */
	get_cred(old);
	commit_creds(root);

	file = filp_open(NEXTSU_BIN_PATH, O_PATH, 0);
	if (IS_ERR(file)) {
		ret = PTR_ERR(file);
		goto fail_restore;
	}

	fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0) {
		fput(file);
		ret = fd;
		goto fail_restore;
	}
	fd_install(fd, file);

	empty = nextsu_user_stack_buffer("", 1);
	if (!empty) {
		nextsu_close_fd((unsigned int)fd);
		ret = -EFAULT;
		goto fail_restore;
	}

	r = *regs;
	r.regs[0] = (unsigned long)fd;
	r.regs[1] = (unsigned long)empty;
	if (is_execveat) {
		/* execveat(fd, "", argv, envp, AT_EMPTY_PATH) */
		r.regs[2] = regs->regs[2];
		r.regs[3] = regs->regs[3];
	} else {
		/* execve(..., "") becomes execveat(fd, "", argv, envp, ...) */
		r.regs[2] = regs->regs[1];
		r.regs[3] = regs->regs[2];
	}
	r.regs[4] = AT_EMPTY_PATH;

	ret = orig_execveat(&r);
	if (ret < 0) {
		nextsu_close_fd((unsigned int)fd);
		goto fail_restore;
	}

	nextsu_log_emit(NEXTSU_LOG_SU, caller_uid,
			"su redirect granted (uid %u)", caller_uid);
	/* Exec succeeded; the task no longer references the old creds. */
	put_cred(old);
	return ret;

fail_restore:
	/* Transfer our extra reference back to the task. */
	commit_creds((struct cred *)old);
	nextsu_log_emit(NEXTSU_LOG_SU, caller_uid,
			"su redirect failed: %ld", ret);
	return ret;
}

static long __nocfi nextsu_sys_execve(const struct pt_regs *regs)
{
	const char __user *filename = (const char __user *)regs->regs[0];
	u32 uid;

	if (!nextsu_path_is_su(filename))
		return orig_execve(regs);

	uid = __kuid_val(current_uid());
	if (!nextsu_uid_trusted(uid)) {
		nextsu_log_emit(NEXTSU_LOG_DENIED, uid, "su exec denied");
		return orig_execve(regs);
	}

	return nextsu_su_redirect(regs, false, uid, orig_execve);
}

static long __nocfi nextsu_sys_execveat(const struct pt_regs *regs)
{
	const char __user *filename = (const char __user *)regs->regs[1];
	u32 uid;

	/* Only redirect direct AT_FDCWD lookups of the su path. */
	if ((int)regs->regs[0] != AT_FDCWD || (int)regs->regs[4] != 0)
		return orig_execveat(regs);

	if (!nextsu_path_is_su(filename))
		return orig_execveat(regs);

	uid = __kuid_val(current_uid());
	if (!nextsu_uid_trusted(uid)) {
		nextsu_log_emit(NEXTSU_LOG_DENIED, uid, "su execveat denied");
		return orig_execveat(regs);
	}

	return nextsu_su_redirect(regs, true, uid, orig_execveat);
}

/* ------------------------------------------------------------------ */
/* Metadata emulation for /system/bin/su                               */
/* ------------------------------------------------------------------ */

static bool nextsu_is_trusted_su_path(const char __user *filename)
{
	return nextsu_path_is_su(filename) &&
	       nextsu_uid_trusted(__kuid_val(current_uid()));
}

static long __nocfi nextsu_sys_faccessat(const struct pt_regs *regs)
{
	const char __user *filename = (const char __user *)regs->regs[1];
	int mode = (int)regs->regs[2];

	if (!(mode & ~NEXTSU_ACCESS_MODE_MASK) &&
	    nextsu_is_trusted_su_path(filename))
		return (mode & NEXTSU_W_OK) ? -EACCES : 0;

	return orig_faccessat(regs);
}

#ifdef __NR_faccessat2
static long __nocfi nextsu_sys_faccessat2(const struct pt_regs *regs)
{
	const char __user *filename = (const char __user *)regs->regs[1];
	int mode = (int)regs->regs[2];
	int flags = (int)regs->regs[3];

	if (!(mode & ~NEXTSU_ACCESS_MODE_MASK) &&
	    !(flags & ~NEXTSU_ACCESS_FLAGS_MASK) &&
	    nextsu_is_trusted_su_path(filename))
		return (mode & NEXTSU_W_OK) ? -EACCES : 0;

	return orig_faccessat2(regs);
}
#endif

static long __nocfi nextsu_sys_newfstatat(const struct pt_regs *regs)
{
	const char __user *filename = (const char __user *)regs->regs[1];
	struct nextsu_root_scope scope;
	struct pt_regs r;
	char __user *path;
	long ret;

	if (!nextsu_is_trusted_su_path(filename))
		return orig_newfstatat(regs);

	path = nextsu_user_stack_buffer(NEXTSU_BIN_PATH,
					sizeof(NEXTSU_BIN_PATH));
	if (!path)
		return orig_newfstatat(regs);

	ret = nextsu_root_begin(&scope);
	if (ret)
		return orig_newfstatat(regs);

	r = *regs;
	r.regs[1] = (unsigned long)path;
	ret = orig_newfstatat(&r);
	nextsu_root_end(&scope);
	return ret;
}

static long __nocfi nextsu_sys_statx(const struct pt_regs *regs)
{
	const char __user *filename = (const char __user *)regs->regs[1];
	struct nextsu_root_scope scope;
	struct pt_regs r;
	char __user *path;
	long ret;

	if (!nextsu_is_trusted_su_path(filename))
		return orig_statx(regs);

	path = nextsu_user_stack_buffer(NEXTSU_BIN_PATH,
					sizeof(NEXTSU_BIN_PATH));
	if (!path)
		return orig_statx(regs);

	ret = nextsu_root_begin(&scope);
	if (ret)
		return orig_statx(regs);

	r = *regs;
	r.regs[1] = (unsigned long)path;
	ret = orig_statx(&r);
	nextsu_root_end(&scope);
	return ret;
}

static long __nocfi nextsu_sys_readlinkat(const struct pt_regs *regs)
{
	const char __user *filename = (const char __user *)regs->regs[1];

	if (nextsu_is_trusted_su_path(filename))
		return -EINVAL;

	return orig_readlinkat(regs);
}

/* ------------------------------------------------------------------ */
/* Hook installation                                                   */
/* ------------------------------------------------------------------ */

struct nextsu_hook_desc {
	unsigned int nr;
	syscall_fn_t replacement;
	syscall_fn_t *orig;
	bool installed;
};

static struct nextsu_hook_desc nextsu_hooks[] = {
	{ __NR_prctl, nextsu_sys_prctl, &orig_prctl, false },
	{ __NR_execve, nextsu_sys_execve, &orig_execve, false },
	{ __NR_execveat, nextsu_sys_execveat, &orig_execveat, false },
	{ __NR_faccessat, nextsu_sys_faccessat, &orig_faccessat, false },
#ifdef __NR_faccessat2
	{ __NR_faccessat2, nextsu_sys_faccessat2, &orig_faccessat2, false },
#endif
	{ __NR_newfstatat, nextsu_sys_newfstatat, &orig_newfstatat, false },
	{ __NR_statx, nextsu_sys_statx, &orig_statx, false },
	{ __NR_readlinkat, nextsu_sys_readlinkat, &orig_readlinkat, false },
};

static const syscall_fn_t *nextsu_sys_call_table;

int nextsu_syscall_hooks_init(void)
{
	size_t i, j;
	int ret = 0;

	nextsu_sys_call_table = (const syscall_fn_t *)
		nextsu_lookup_symbol("sys_call_table");
	if (!nextsu_sys_call_table) {
		pr_err(NEXTSU_LOGTAG "cannot resolve sys_call_table\n");
		return -ENOENT;
	}

	for (i = 0; i < ARRAY_SIZE(nextsu_hooks); i++) {
		struct nextsu_hook_desc *h = &nextsu_hooks[i];
		syscall_fn_t orig = nextsu_sys_call_table[h->nr];

		if (!orig) {
			pr_err(NEXTSU_LOGTAG "syscall %u has no table entry\n",
			       h->nr);
			ret = -ENOENT;
			goto fail;
		}
		*h->orig = orig;
		ret = nextsu_patch_pointer((void *)&nextsu_sys_call_table[h->nr],
					   &h->replacement,
					   sizeof(h->replacement));
		if (ret) {
			pr_err(NEXTSU_LOGTAG "cannot hook syscall %u: %d\n",
			       h->nr, ret);
			goto fail;
		}
		h->installed = true;
	}

	pr_info(NEXTSU_LOGTAG "installed %zu syscall hooks\n",
		ARRAY_SIZE(nextsu_hooks));
	return 0;

fail:
	for (j = i; j-- > 0;) {
		struct nextsu_hook_desc *h = &nextsu_hooks[j];

		if (!h->installed)
			continue;
		nextsu_patch_pointer((void *)&nextsu_sys_call_table[h->nr],
				     h->orig, sizeof(*h->orig));
		h->installed = false;
	}
	return ret;
}

void nextsu_syscall_hooks_exit(void)
{
	size_t i;

	if (!nextsu_sys_call_table)
		return;

	for (i = ARRAY_SIZE(nextsu_hooks); i-- > 0;) {
		struct nextsu_hook_desc *h = &nextsu_hooks[i];

		if (!h->installed)
			continue;
		if (nextsu_patch_pointer((void *)&nextsu_sys_call_table[h->nr],
					 h->orig, sizeof(*h->orig)))
			pr_err(NEXTSU_LOGTAG "cannot restore syscall %u\n",
			       h->nr);
		h->installed = false;
	}
}
