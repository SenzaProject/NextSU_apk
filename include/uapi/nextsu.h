/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * NextSU user/kernel ABI.
 *
 * This header is shared by the NextSU kernel module, the userspace
 * tools (nextsu, nextsud, libnextsu) and the Android manager app (JNI).
 * It must stay self-contained and compile in both kernel and userspace.
 */
#ifndef _UAPI_NEXTSU_H
#define _UAPI_NEXTSU_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/ioctl.h>
#else
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <linux/types.h>
#endif

/* ------------------------------------------------------------------ */
/* Version                                                             */
/* ------------------------------------------------------------------ */

#define NEXTSU_VERSION_MAJOR 0
#define NEXTSU_VERSION_MINOR 1
#define NEXTSU_VERSION_PATCH 0
#define NEXTSU_VERSION_STR "0.1.0"
#define NEXTSU_VERSION_CODE \
	(NEXTSU_VERSION_MAJOR * 10000 + NEXTSU_VERSION_MINOR * 100 + NEXTSU_VERSION_PATCH)

#define NEXTSU_ABI_VERSION 1

/* ------------------------------------------------------------------ */
/* Supercall bootstrap                                                 */
/* ------------------------------------------------------------------ */
/*
 * Every process may ask the kernel for a "supercall fd":
 *
 *   syscall(__NR_prctl, NEXTSU_PRCTL_MAGIC, NEXTSU_PRCTL_INSTALL_FD,
 *           &fd, 0, 0);
 *
 * The kernel intercepts this prctl() invocation, installs an anonymous
 * inode fd and writes the new descriptor to `fd`.  Sensitive ioctls on
 * that fd are only honoured for the authenticated manager app (or root).
 */
#define NEXTSU_PRCTL_MAGIC 0x4E53554FU /* "NSUO" */
#define NEXTSU_PRCTL_INSTALL_FD 0x4E535501U

/* ------------------------------------------------------------------ */
/* Paths and limits                                                    */
/* ------------------------------------------------------------------ */

#define NEXTSU_ADB_DIR "/data/adb/nextsu"
#define NEXTSU_BIN_DIR "/data/adb/nextsu/bin"
#define NEXTSU_BIN_PATH "/data/adb/nextsu/bin/nextsu"
#define NEXTSU_DAEMON_PATH "/data/adb/nextsu/bin/nextsud"
#define NEXTSU_RUN_DIR "/data/adb/nextsu/run"
#define NEXTSU_SOCKET_PATH "/data/adb/nextsu/run/nextsud.sock"
#define NEXTSU_ALLOWLIST_PATH "/data/adb/nextsu/allowlist"
#define NEXTSU_MODULES_DIR "/data/adb/nextsu/modules"
#define NEXTSU_LOG_DIR "/data/adb/nextsu/log"
#define NEXTSU_KERNEL_LOG_PATH "/data/adb/nextsu/log/kernel.log"

/* Android's de-facto "su" lookup path.  The kernel redirects attempts
 * to execute this path to NEXTSU_BIN_PATH. */
#define NEXTSU_SU_PATH "/system/bin/su"
#define NEXTSU_SYSTEM_SHELL "/system/bin/sh"

#define NEXTSU_MAX_ALLOW_ENTRIES 512
#define NEXTSU_MAX_LOG_ENTRIES 128
#define NEXTSU_LOG_MSG_LEN 96
#define NEXTSU_LOG_COMM_LEN 16
#define NEXTSU_KERNEL_RELEASE_LEN 64
#define NEXTSU_ARCH_LEN 16

/* ------------------------------------------------------------------ */
/* Feature bits                                                        */
/* ------------------------------------------------------------------ */

#define NEXTSU_FEATURE_SUCOMPAT (1ULL << 0)
#define NEXTSU_FEATURE_MANAGER_AUTH (1ULL << 1)
#define NEXTSU_FEATURE_LOGS (1ULL << 2)
#define NEXTSU_FEATURE_ALLOWLIST_PERSIST (1ULL << 3)
#define NEXTSU_FEATURE_SELINUX_DOMAIN (1ULL << 4)

/* ------------------------------------------------------------------ */
/* Allowlist                                                           */
/* ------------------------------------------------------------------ */

/* The only flag in ABI v1: full root profile.  Future versions may add
 * per-app profiles; unknown bits are rejected by the kernel. */
#define NEXTSU_ALLOW_ROOT (1U << 0)
#define NEXTSU_ALLOW_MASK (NEXTSU_ALLOW_ROOT)

struct nextsu_allow_entry {
	__u32 uid;
	__u32 flags;
};

struct nextsu_allowlist {
	__u32 count;
	__u32 reserved;
	struct nextsu_allow_entry entries[NEXTSU_MAX_ALLOW_ENTRIES];
};

/* ------------------------------------------------------------------ */
/* Kernel info                                                         */
/* ------------------------------------------------------------------ */

struct nextsu_info {
	__u32 version_code;
	__u32 abi_version;
	__u64 features;
	__u32 manager_appid; /* app id (uid % 100000), or 0xffffffff if unset */
	__u32 manager_present;
	__u32 allow_count;
	__u32 reserved;
	char kernel_release[NEXTSU_KERNEL_RELEASE_LEN];
	char arch[NEXTSU_ARCH_LEN];
};

/* ------------------------------------------------------------------ */
/* Kernel log ring                                                     */
/* ------------------------------------------------------------------ */

enum nextsu_log_type {
	NEXTSU_LOG_INFO = 0,
	NEXTSU_LOG_SU = 1,
	NEXTSU_LOG_ALLOW = 2,
	NEXTSU_LOG_MANAGER = 3,
	NEXTSU_LOG_DENIED = 4,
};

struct nextsu_log_entry {
	__u64 timestamp_ns;
	__u32 pid;
	__u32 uid;
	__u32 type;
	__u32 reserved;
	char comm[NEXTSU_LOG_COMM_LEN];
	char msg[NEXTSU_LOG_MSG_LEN];
};

struct nextsu_log_query {
	__u32 max_count;
	__u32 count;
	__u64 entries; /* userspace pointer to nextsu_log_entry[]. */
};

/* ------------------------------------------------------------------ */
/* IOCTLs on the supercall fd                                          */
/* ------------------------------------------------------------------ */

#define NEXTSU_IOC_GET_INFO _IOWR('N', 0x01, struct nextsu_info)
#define NEXTSU_IOC_GET_ALLOWLIST _IOWR('N', 0x02, struct nextsu_allowlist)
#define NEXTSU_IOC_SET_ALLOWLIST _IOW('N', 0x03, struct nextsu_allowlist)
#define NEXTSU_IOC_GET_LOGS _IOWR('N', 0x10, struct nextsu_log_query)
#define NEXTSU_IOC_CLEAR_LOGS _IO('N', 0x11)

/* ------------------------------------------------------------------ */
/* Daemon / manager conventions (not kernel ABI)                       */
/* ------------------------------------------------------------------ */

#define NEXTSU_INVALID_APPID 0xFFFFFFFFU
#define NEXTSU_PER_USER_RANGE 100000U

/*
 * nextsud control socket protocol (line oriented, one request per
 * connection, EOF terminates the response):
 *
 *   request  := command [SP argument] LF
 *   response := "OK" LF payload | "ERR" SP message LF
 *
 * Commands:
 *   PING
 *   STATUS
 *   MODULE_LIST [json]
 *   MODULE_INSTALL <zip-path>
 *   MODULE_REMOVE <id>
 *   MODULE_ENABLE <id>
 *   MODULE_DISABLE <id>
 *   LOG [lines]
 *   STOP
 */
#define NEXTSU_DAEMON_PROTO_VERSION 1

#endif /* _UAPI_NEXTSU_H */
