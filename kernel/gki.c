// SPDX-License-Identifier: GPL-2.0-only
/*
 * Runtime resolution of kernel functions that GKI does not export.
 *
 * Every wrapper is __nocfi: the targets are raw kallsyms addresses, which
 * clang CFI would otherwise reject with a kernel panic.
 */
#define NEXTSU_GKI_IMPLEMENTATION
#include "nextsu.h"

#ifdef NEXTSU_RUNTIME_SYMBOLS

#include <linux/errno.h>
#include <linux/uaccess.h>

static typeof(&commit_creds) p_commit_creds;
static typeof(&prepare_kernel_cred) p_prepare_kernel_cred;
static typeof(&override_creds) p_override_creds;
static typeof(&revert_creds) p_revert_creds;
static typeof(&kernel_read) p_kernel_read;
static typeof(&kernel_write) p_kernel_write;
static typeof(&__arch_copy_from_user) p___arch_copy_from_user;

#define NEXTSU_RESOLVE(name)						\
	do {								\
		p_##name = (void *)nextsu_lookup_symbol(#name);		\
		if (!p_##name) {					\
			pr_err(NEXTSU_LOGTAG "missing symbol " #name "\n");	\
			return -ENOENT;					\
		}							\
	} while (0)

/* Must succeed before any syscall hook is installed. */
int nextsu_gki_init(void)
{
	NEXTSU_RESOLVE(commit_creds);
	NEXTSU_RESOLVE(prepare_kernel_cred);
	NEXTSU_RESOLVE(override_creds);
	NEXTSU_RESOLVE(revert_creds);
	NEXTSU_RESOLVE(kernel_read);
	NEXTSU_RESOLVE(kernel_write);
	NEXTSU_RESOLVE(__arch_copy_from_user);
	return 0;
}

int __nocfi nextsu_commit_creds(struct cred *new)
{
	return p_commit_creds(new);
}

struct cred *__nocfi nextsu_prepare_kernel_cred(struct task_struct *daemon)
{
	return p_prepare_kernel_cred(daemon);
}

const struct cred *__nocfi nextsu_override_creds(const struct cred *new)
{
	return p_override_creds(new);
}

void __nocfi nextsu_revert_creds(const struct cred *old)
{
	p_revert_creds(old);
}

ssize_t __nocfi nextsu_kernel_read(struct file *file, void *buf, size_t n,
				   loff_t *pos)
{
	return p_kernel_read(file, buf, n, pos);
}

ssize_t __nocfi nextsu_kernel_write(struct file *file, const void *buf,
				    size_t n, loff_t *pos)
{
	return p_kernel_write(file, buf, n, pos);
}

/*
 * Some vendor GKI kernels do not export this.  Provide a local definition so
 * the inline copy_from_user() (which keeps access_ok/PAN handling) links to
 * this trampoline instead of an unresolved kernel symbol.
 */
unsigned long __nocfi __arch_copy_from_user(void *to, const void __user *from,
					    unsigned long n)
{
	return p___arch_copy_from_user(to, from, n);
}

#endif /* NEXTSU_RUNTIME_SYMBOLS */
