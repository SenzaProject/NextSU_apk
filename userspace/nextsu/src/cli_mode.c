/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "cli.h"

#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void print_usage(FILE *fp)
{
	fprintf(fp,
		"NextSU %s - kernel-based root manager, userspace CLI\n"
		"\n"
		"Usage: nextsu [--root DIR] <command> [args]\n"
		"\n"
		"Commands:\n"
		"  version                         print version\n"
		"  info                            query kernel supercall interface\n"
		"  status                          show daemon + kernel status\n"
		"  allow list                      list allowlisted app IDs (kernel)\n"
		"  allow add UID|APPID [flags]     allow an app (default flags: 1 = root)\n"
		"  allow remove UID|APPID          revoke an app\n"
		"  log [-n COUNT] [--clear]        show/clear kernel su log\n"
		"  module list [--json]            list installed modules\n"
		"  module install ZIP              install a module archive\n"
		"  module remove ID                uninstall a module\n"
		"  module enable ID                enable a module\n"
		"  module disable ID               disable a module\n"
		"  su [args...]                    run as su (same as invoking as su)\n"
		"\n"
		"Environment:\n"
		"  NEXTSU_ROOT                     override /data/adb/nextsu\n",
		NEXTSU_VERSION_STR);
}

static const char *log_type_name(uint32_t type)
{
	switch (type) {
	case NEXTSU_LOG_INFO:
		return "info";
	case NEXTSU_LOG_SU:
		return "su";
	case NEXTSU_LOG_ALLOW:
		return "allow";
	case NEXTSU_LOG_MANAGER:
		return "manager";
	case NEXTSU_LOG_DENIED:
		return "denied";
	default:
		return "?";
	}
}

static int open_ctl_or_report(int *out_fd)
{
	int fd = nextsu_ctl_open();
	if (fd < 0) {
		fprintf(stderr,
			"nextsu: cannot open kernel supercall fd (%s). "
			"Is the NextSU kernel module loaded?\n",
			strerror(-fd));
		return fd;
	}
	*out_fd = fd;
	return 0;
}

static int cmd_info(void)
{
	struct nextsu_info info;
	int fd, ret;

	ret = open_ctl_or_report(&fd);
	if (ret)
		return 1;
	ret = nextsu_get_info(fd, &info);
	nextsu_ctl_close(fd);
	if (ret) {
		fprintf(stderr, "nextsu: GET_INFO failed: %s\n", strerror(-ret));
		return 1;
	}

	printf("NextSU kernel: %u.%u.%u (abi %u, code %u)\n",
	       info.version_code / 10000, (info.version_code / 100) % 100,
	       info.version_code % 100, info.abi_version, info.version_code);
	printf("kernel: %s (%s)\n",
	       info.kernel_release[0] ? info.kernel_release : "unknown",
	       info.arch[0] ? info.arch : "unknown");
	printf("features:");
	if (info.features & NEXTSU_FEATURE_SUCOMPAT)
		printf(" sucompat");
	if (info.features & NEXTSU_FEATURE_MANAGER_AUTH)
		printf(" manager_auth");
	if (info.features & NEXTSU_FEATURE_LOGS)
		printf(" logs");
	if (info.features & NEXTSU_FEATURE_ALLOWLIST_PERSIST)
		printf(" allowlist_persist");
	if (info.features & NEXTSU_FEATURE_SELINUX_DOMAIN)
		printf(" selinux_domain");
	if (!info.features)
		printf(" none");
	printf("\n");
	if (info.manager_appid == NEXTSU_INVALID_APPID)
		printf("manager: not detected\n");
	else
		printf("manager: appid %u\n", info.manager_appid);
	printf("allowlist entries: %u\n", info.allow_count);
	return 0;
}

static int cmd_allow(int argc, char **argv)
{
	int fd, ret;

	if (argc < 1) {
		fprintf(stderr, "usage: nextsu allow list|add|remove ...\n");
		return 2;
	}
	ret = open_ctl_or_report(&fd);
	if (ret)
		return 1;

	if (strcmp(argv[0], "list") == 0) {
		struct nextsu_allowlist *list = calloc(1, sizeof(*list));
		if (!list) {
			nextsu_ctl_close(fd);
			return 1;
		}
		ret = nextsu_get_allowlist(fd, list);
		nextsu_ctl_close(fd);
		if (ret) {
			fprintf(stderr, "nextsu: GET_ALLOWLIST failed: %s\n", strerror(-ret));
			free(list);
			return 1;
		}
		printf("APPID\tFLAGS\n");
		for (uint32_t i = 0; i < list->count; i++)
			printf("%u\t0x%x\n", list->entries[i].uid, list->entries[i].flags);
		printf("%u entr%s\n", list->count, list->count == 1 ? "y" : "ies");
		free(list);
		return 0;
	}
	if (strcmp(argv[0], "add") == 0) {
		if (argc < 2) {
			fprintf(stderr, "usage: nextsu allow add UID|APPID [FLAGS]\n");
			nextsu_ctl_close(fd);
			return 2;
		}
		char *end = NULL;
		unsigned long uid = strtoul(argv[1], &end, 10);
		if (!end || *end || uid > 0xffffffffUL) {
			fprintf(stderr, "nextsu: invalid uid: %s\n", argv[1]);
			nextsu_ctl_close(fd);
			return 2;
		}
		unsigned long flags = NEXTSU_ALLOW_ROOT;
		if (argc >= 3) {
			flags = strtoul(argv[2], &end, 0);
			if (!end || *end) {
				fprintf(stderr, "nextsu: invalid flags: %s\n", argv[2]);
				nextsu_ctl_close(fd);
				return 2;
			}
		}
		ret = nextsu_allow_uid(fd, (uint32_t)uid, (uint32_t)flags);
		nextsu_ctl_close(fd);
		if (ret) {
			fprintf(stderr, "nextsu: allow app %lu failed: %s\n", uid, strerror(-ret));
			return 1;
		}
		printf("allowlisted appid %lu (flags 0x%lx)\n", uid % NEXTSU_PER_USER_RANGE, flags);
		return 0;
	}
	if (strcmp(argv[0], "remove") == 0 || strcmp(argv[0], "rm") == 0) {
		if (argc < 2) {
			fprintf(stderr, "usage: nextsu allow remove UID|APPID\n");
			nextsu_ctl_close(fd);
			return 2;
		}
		char *end = NULL;
		unsigned long uid = strtoul(argv[1], &end, 10);
		if (!end || *end || uid > 0xffffffffUL) {
			fprintf(stderr, "nextsu: invalid uid: %s\n", argv[1]);
			nextsu_ctl_close(fd);
			return 2;
		}
		ret = nextsu_revoke_uid(fd, (uint32_t)uid);
		nextsu_ctl_close(fd);
		if (ret) {
			fprintf(stderr, "nextsu: revoke app %lu failed: %s\n", uid, strerror(-ret));
			return 1;
		}
		printf("revoked appid %lu\n", uid % NEXTSU_PER_USER_RANGE);
		return 0;
	}
	nextsu_ctl_close(fd);
	fprintf(stderr, "nextsu: unknown allow subcommand: %s\n", argv[0]);
	return 2;
}

static int cmd_log(int argc, char **argv)
{
	int fd, ret;
	long limit = NEXTSU_MAX_LOG_ENTRIES;
	int clear = 0;

	for (int i = 0; i < argc; i++) {
		if (strcmp(argv[i], "--clear") == 0) {
			clear = 1;
		} else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
			limit = strtol(argv[++i], NULL, 10);
			if (limit < 0)
				limit = 0;
		} else {
			fprintf(stderr, "nextsu: unknown log option: %s\n", argv[i]);
			return 2;
		}
	}
	ret = open_ctl_or_report(&fd);
	if (ret)
		return 1;
	if (clear) {
		ret = nextsu_clear_logs(fd);
		nextsu_ctl_close(fd);
		if (ret) {
			fprintf(stderr, "nextsu: CLEAR_LOGS failed: %s\n", strerror(-ret));
			return 1;
		}
		printf("kernel log cleared\n");
		return 0;
	}
	if (limit > NEXTSU_MAX_LOG_ENTRIES)
		limit = NEXTSU_MAX_LOG_ENTRIES;
	struct nextsu_log_entry *entries = calloc((size_t)limit ? (size_t)limit : 1,
						  sizeof(*entries));
	if (!entries) {
		nextsu_ctl_close(fd);
		return 1;
	}
	ret = nextsu_get_logs(fd, entries, (uint32_t)limit);
	nextsu_ctl_close(fd);
	if (ret < 0) {
		fprintf(stderr, "nextsu: GET_LOGS failed: %s\n", strerror(-ret));
		free(entries);
		return 1;
	}
	for (int i = 0; i < ret; i++) {
		time_t sec = (time_t)(entries[i].timestamp_ns / 1000000000ULL);
		struct tm tm;
		char ts[32] = "?";
		if (gmtime_r(&sec, &tm))
			strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
		printf("%sZ %-7s uid=%u pid=%u comm=%s msg=%s\n",
		       ts, log_type_name(entries[i].type), entries[i].uid,
		       entries[i].pid, entries[i].comm, entries[i].msg);
	}
	if (ret == 0)
		printf("(kernel log is empty)\n");
	free(entries);
	return 0;
}

static char *daemon_or_err(const char *request, int *exit_code)
{
	char *payload = NULL, *err = NULL;
	int ret = nextsu_daemon_request(request, &payload, &err);

	if (ret) {
		fprintf(stderr, "nextsu: %s\n", err ? err : strerror(-ret));
		free(err);
		if (exit_code)
			*exit_code = 1;
		return NULL;
	}
	return payload;
}

static int cmd_module(int argc, char **argv)
{
	if (argc < 1) {
		fprintf(stderr, "usage: nextsu module list|install|remove|enable|disable ...\n");
		return 2;
	}
	if (strcmp(argv[0], "list") == 0) {
		int json = argc >= 2 && strcmp(argv[1], "--json") == 0;
		char *payload = daemon_or_err(json ? "MODULE_LIST json" : "MODULE_LIST text", NULL);
		if (!payload)
			return 1;
		if (json) {
			fputs(payload, stdout);
		} else {
			char *save = NULL;
			char *line = strtok_r(payload, "\n", &save);
			int count = 0;
			while (line) {
				char *fields[8] = {0};
				int nf = 0;
				char *p = line;
				while (nf < 8) {
					fields[nf++] = p;
					char *tab = strchr(p, '\t');
					if (!tab)
						break;
					*tab = '\0';
					p = tab + 1;
				}
				if (nf >= 7) {
					printf("[%s] %s  %s  (%s)  %s\n",
					       strcmp(fields[6], "1") == 0 ? "on " : "off",
					       fields[0], fields[1], fields[3], fields[2]);
					if (fields[4][0] || fields[5][0])
						printf("      by %s%s%s\n", fields[4],
						       fields[4][0] && fields[5][0] ? " - " : "",
						       fields[5]);
					count++;
				}
				line = strtok_r(NULL, "\n", &save);
			}
			if (count == 0)
				printf("(no modules installed)\n");
		}
		free(payload);
		return 0;
	}

	char *req = NULL;
	if (strcmp(argv[0], "install") == 0) {
		if (argc < 2) {
			fprintf(stderr, "usage: nextsu module install ZIP\n");
			return 2;
		}
		char *abs = realpath(argv[1], NULL);
		if (!abs) {
			fprintf(stderr, "nextsu: %s: %s\n", argv[1], strerror(errno));
			return 1;
		}
		if (asprintf(&req, "MODULE_INSTALL %s", abs) < 0)
			req = NULL;
		free(abs);
	} else {
		int which;
		if (strcmp(argv[0], "remove") == 0 || strcmp(argv[0], "uninstall") == 0)
			which = 0;
		else if (strcmp(argv[0], "enable") == 0)
			which = 1;
		else if (strcmp(argv[0], "disable") == 0)
			which = 2;
		else {
			fprintf(stderr, "nextsu: unknown module subcommand: %s\n", argv[0]);
			return 2;
		}
		if (argc < 2) {
			fprintf(stderr, "nextsu: module %s requires a module id\n", argv[0]);
			return 2;
		}
		static const char *const cmds[] = {
			"MODULE_REMOVE", "MODULE_ENABLE", "MODULE_DISABLE"
		};
		if (asprintf(&req, "%s %s", cmds[which], argv[1]) < 0)
			req = NULL;
	}
	if (!req)
		return 1;
	char *payload = daemon_or_err(req, NULL);
	free(req);
	if (!payload)
		return 1;
	fputs(payload, stdout);
	if (*payload && payload[strlen(payload) - 1] != '\n')
		putchar('\n');
	free(payload);
	return 0;
}

static int cmd_status(void)
{
	char *payload = daemon_or_err("STATUS", NULL);
	int rc = 0;
	if (payload) {
		printf("nextsud status:\n%s", payload);
		if (*payload && payload[strlen(payload) - 1] != '\n')
			putchar('\n');
		free(payload);
	} else {
		rc = 1;
	}
	printf("\nkernel interface:\n");
	if (cmd_info() != 0)
		rc = 1;
	return rc;
}

int cli_mode_main(int argc, char **argv)
{
	int i = 1;

	while (i < argc) {
		if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
			g_nextsu_root = argv[i + 1];
			i += 2;
		} else if (strncmp(argv[i], "--root=", 7) == 0) {
			g_nextsu_root = argv[i] + 7;
			i += 2 - 1;
		} else {
			break;
		}
	}
	if (i >= argc) {
		print_usage(stderr);
		return 2;
	}
	const char *cmd = argv[i];
	int sub_argc = argc - i - 1;
	char **sub_argv = argv + i + 1;

	if (strcmp(cmd, "version") == 0 || strcmp(cmd, "--version") == 0) {
		printf("NextSU %s\n", NEXTSU_VERSION_STR);
		return 0;
	}
	if (strcmp(cmd, "help") == 0 || strcmp(cmd, "--help") == 0 ||
	    strcmp(cmd, "-h") == 0) {
		print_usage(stdout);
		return 0;
	}
	if (strcmp(cmd, "info") == 0)
		return cmd_info();
	if (strcmp(cmd, "status") == 0)
		return cmd_status();
	if (strcmp(cmd, "allow") == 0)
		return cmd_allow(sub_argc, sub_argv);
	if (strcmp(cmd, "log") == 0)
		return cmd_log(sub_argc, sub_argv);
	if (strcmp(cmd, "module") == 0 || strcmp(cmd, "modules") == 0)
		return cmd_module(sub_argc, sub_argv);
	if (strcmp(cmd, "su") == 0)
		return su_mode_main(sub_argc + 1, argv + i);

	fprintf(stderr, "nextsu: unknown command: %s\n\n", cmd);
	print_usage(stderr);
	return 2;
}
