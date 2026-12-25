// SPDX-License-Identifier: GPL-2.0-only
/*
 * NextSU kernel module entry point.
 *
 * NextSU is a clean-room, device-agnostic root manager for arm64
 * Android kernels 5.10 through 6.18.  The module provides:
 *   - a prctl-based supercall fd for the manager app,
 *   - an in-kernel application allowlist,
 *   - a /system/bin/su compatibility redirect,
 *   - an in-kernel audit ring exposed through the supercall fd.
 *
 * See Documentation/nextsu in the repository for architecture, threat
 * model and build instructions.
 */
#include <linux/version.h>
#include <linux/stringify.h>
#include "nextsu.h"

#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>

#define NEXTSU_MODULE_DESC \
	"NextSU root manager (arm64, Linux 5.10-6.18)"

static int __init nextsu_init(void)
{
	int ret;

	nextsu_log_init();

	/* Symbol resolution comes first: the init calls below may need it. */
	ret = nextsu_memory_init();
	if (ret)
		return ret;
#ifdef NEXTSU_RUNTIME_SYMBOLS
	ret = nextsu_gki_init();
	if (ret)
		return ret;
#endif

	nextsu_allowlist_init();
	nextsu_manager_init();

	ret = nextsu_syscall_hooks_init();
	if (ret)
		goto err_allowlist;

	pr_info(NEXTSU_LOGTAG "loaded (abi %u, version %s)\n",
		NEXTSU_ABI_VERSION, NEXTSU_VERSION_STR);
	nextsu_log_emit(NEXTSU_LOG_INFO, 0, "nextsu %s loaded",
			NEXTSU_VERSION_STR);
	return 0;

err_allowlist:
	nextsu_allowlist_exit();
	return ret;
}

static void __exit nextsu_exit(void)
{
	nextsu_syscall_hooks_exit();
	nextsu_allowlist_exit();

	pr_info(NEXTSU_LOGTAG "unloaded\n");
}

module_init(nextsu_init);
module_exit(nextsu_exit);

MODULE_LICENSE("GPL");
/* filp_open() lives in this namespace on Android GKI kernels. */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
MODULE_IMPORT_NS(__stringify(ANDROID_GKI_VFS_EXPORT_ONLY));
#else
MODULE_IMPORT_NS(ANDROID_GKI_VFS_EXPORT_ONLY);
#endif
MODULE_AUTHOR("NextSU contributors");
MODULE_DESCRIPTION(NEXTSU_MODULE_DESC);
MODULE_SOFTDEP("pre: kallsyms");
