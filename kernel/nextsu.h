/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * NextSU kernel module internal declarations.
 */
#ifndef _NEXTSU_KERNEL_H
#define _NEXTSU_KERNEL_H

#include <linux/cred.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/spinlock.h>
#include <linux/types.h>
#include <linux/version.h>

#include <uapi/nextsu.h>

/* Build-time defaults for external-module builds without Kconfig symbols. */
#ifndef CONFIG_NEXTSU_MANAGER_PACKAGE
#define CONFIG_NEXTSU_MANAGER_PACKAGE "com.nextsu.manager"
#endif
#ifndef CONFIG_NEXTSU_MANAGER_CERT_SHA256
#define CONFIG_NEXTSU_MANAGER_CERT_SHA256 ""
#endif

#ifdef CONFIG_NEXTSU_ALLOWLIST_PERSIST
#define NEXTSU_CONFIG_PERSIST 1
#elif defined(CONFIG_NEXTSU) || defined(CONFIG_NEXTSU_MODULE)
#define NEXTSU_CONFIG_PERSIST 0
#else
/* External module builds have no Kconfig: match the Kconfig default (y). */
#define NEXTSU_CONFIG_PERSIST 1
#endif

#ifdef CONFIG_NEXTSU_SECURITY_LOG
#define NEXTSU_CONFIG_SECURITY_LOG 1
#elif defined(CONFIG_NEXTSU) || defined(CONFIG_NEXTSU_MODULE)
#define NEXTSU_CONFIG_SECURITY_LOG 0
#else
/* External module builds have no Kconfig: match the Kconfig default (y). */
#define NEXTSU_CONFIG_SECURITY_LOG 1
#endif

#define NEXTSU_MANAGER_LIST_PATH "/data/system/packages.list"
#define NEXTSU_MANAGER_XML_PATH  "/data/system/packages.xml"

#define NEXTSU_LOGTAG "nextsu: "

/* ------------------------------------------------------------------ */
/* gki.c - symbols outside the frozen GKI KMI, resolved at runtime     */
/* ------------------------------------------------------------------ */

/*
 * android12-5.10 and android13-5.10 GKI kernels trim exports that are not
 * on the KMI symbol list, so a loadable module cannot link to these.
 */
#if defined(MODULE) && LINUX_VERSION_CODE < KERNEL_VERSION(5, 11, 0)
#define NEXTSU_RUNTIME_SYMBOLS 1

int nextsu_gki_init(void);
int nextsu_commit_creds(struct cred *new);
struct cred *nextsu_prepare_kernel_cred(struct task_struct *daemon);
const struct cred *nextsu_override_creds(const struct cred *new);
void nextsu_revert_creds(const struct cred *old);
ssize_t nextsu_kernel_read(struct file *file, void *buf, size_t n,
			   loff_t *pos);
ssize_t nextsu_kernel_write(struct file *file, const void *buf, size_t n,
			    loff_t *pos);

#ifndef NEXTSU_GKI_IMPLEMENTATION
#define commit_creds		nextsu_commit_creds
#define prepare_kernel_cred	nextsu_prepare_kernel_cred
#define override_creds		nextsu_override_creds
#define revert_creds		nextsu_revert_creds
#define kernel_read		nextsu_kernel_read
#define kernel_write		nextsu_kernel_write
#endif
#endif

/* ------------------------------------------------------------------ */
/* memory.c - kallsyms lookup and kernel text/data patching            */
/* ------------------------------------------------------------------ */

int nextsu_memory_init(void);
unsigned long nextsu_lookup_symbol(const char *name);
int nextsu_patch_pointer(void *addr, const void *new_value, size_t len);

/* ------------------------------------------------------------------ */
/* creds.c - root credentials and privileged VFS helpers               */
/* ------------------------------------------------------------------ */

struct nextsu_root_scope {
	struct cred *root;
	const struct cred *old;
};

struct cred *nextsu_prepare_root_cred(void);
int nextsu_root_begin(struct nextsu_root_scope *scope);
void nextsu_root_end(struct nextsu_root_scope *scope);

int nextsu_read_file(const char *path, char *buf, size_t cap, size_t *out_len);
int nextsu_write_file(const char *path, const char *buf, size_t len,
		      int flags, umode_t mode);
int nextsu_close_fd(unsigned int fd);

/* ------------------------------------------------------------------ */
/* allowlist.c                                                         */
/* ------------------------------------------------------------------ */

void nextsu_allowlist_init(void);
void nextsu_allowlist_exit(void);
bool nextsu_allowlist_contains(u32 appid);
u32 nextsu_allowlist_count(void);
int nextsu_allowlist_get(struct nextsu_allowlist *out);
int nextsu_allowlist_set(const struct nextsu_allowlist *in);

/* ------------------------------------------------------------------ */
/* manager.c                                                           */
/* ------------------------------------------------------------------ */

void nextsu_manager_init(void);
void nextsu_manager_refresh(void);
void nextsu_manager_info(u32 *appid, u32 *present);
bool nextsu_manager_configured(void);
bool nextsu_manager_uid_trusted(uid_t uid);
int nextsu_manager_authenticate(uid_t caller_uid);

/* ------------------------------------------------------------------ */
/* klog.c                                                              */
/* ------------------------------------------------------------------ */

void nextsu_log_init(void);
void nextsu_log_emit(u32 type, u32 uid, const char *fmt, ...);
u32 nextsu_log_snapshot(struct nextsu_log_entry *out, u32 max_count);
void nextsu_log_clear(void);

#define nextsu_info(fmt, ...) nextsu_log_emit(NEXTSU_LOG_INFO, __kuid_val(current_uid()), fmt, ##__VA_ARGS__)
#define nextsu_log_su(msg, ...) nextsu_log_emit(NEXTSU_LOG_SU, __kuid_val(current_uid()), msg, ##__VA_ARGS__)

/* ------------------------------------------------------------------ */
/* supercall.c                                                         */
/* ------------------------------------------------------------------ */

int nextsu_install_supercall_fd(int __user *out_fd);
extern const struct file_operations nextsu_supercall_fops;

/* ------------------------------------------------------------------ */
/* syscall_hook.c                                                      */
/* ------------------------------------------------------------------ */

int nextsu_syscall_hooks_init(void);
void nextsu_syscall_hooks_exit(void);

bool nextsu_uid_trusted(u32 uid);

#endif /* _NEXTSU_KERNEL_H */
