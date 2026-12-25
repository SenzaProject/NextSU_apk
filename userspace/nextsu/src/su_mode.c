/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "cli.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void su_usage(FILE *fp, const char *prog)
{
	fprintf(fp,
		"Usage: %s [options] [user [shell-args...]]\n"
		"\n"
		"NextSU su - execute a command or shell as another user (default: root).\n"
		"\n"
		"Options:\n"
		"  -c, --command COMMAND   pass COMMAND to the shell\n"
		"  -s, --shell SHELL       use SHELL instead of the default shell\n"
		"  -l, --login             use login-style environment\n"
		"  -m, -p, --preserve-environment\n"
		"                          accepted for compatibility\n"
		"  -v, --version           print version\n"
		"  -h, --help              print this help\n",
		prog);
}

static const char *pick_shell(const char *requested)
{
	if (requested && *requested)
		return requested;
	if (access("/system/bin/sh", X_OK) == 0)
		return "/system/bin/sh";
	if (access("/bin/sh", X_OK) == 0)
		return "/bin/sh";
	return "/system/bin/sh";
}

static void sanitize_env(void)
{
	static const char *const dangerous[] = {
		"LD_PRELOAD", "LD_LIBRARY_PATH", "LD_AUDIT", "LD_DEBUG",
		"LD_DEBUG_OUTPUT", "LD_ORIGIN_PATH", "LD_PROFILE",
	};
	for (size_t i = 0; i < sizeof(dangerous) / sizeof(dangerous[0]); i++)
		unsetenv(dangerous[i]);
}

static int parse_user(const char *spec, uid_t *uid, gid_t *gid)
{
	if (!spec || strcmp(spec, "root") == 0 || strcmp(spec, "0") == 0) {
		*uid = 0;
		*gid = 0;
		return 0;
	}
	if (strcmp(spec, "shell") == 0) {
		*uid = 2000;
		*gid = 2000;
		return 0;
	}
	char *end = NULL;
	errno = 0;
	unsigned long v = strtoul(spec, &end, 10);
	if (errno == 0 && end && *end == '\0') {
		*uid = (uid_t)v;
		*gid = (gid_t)v;
		return 0;
	}
	struct passwd *pw = getpwnam(spec);
	if (pw) {
		*uid = pw->pw_uid;
		*gid = pw->pw_gid;
		return 0;
	}
	return -1;
}

int su_mode_main(int argc, char **argv)
{
	const char *command = NULL;
	const char *shell = NULL;
	const char *user_spec = NULL;
	int login = 0;
	int i;
	char *pos[64];
	int npos = 0;

	memset(pos, 0, sizeof(pos));

	for (i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (strcmp(a, "--") == 0) {
			i++;
			while (i < argc && npos < (int)(sizeof(pos) / sizeof(pos[0])))
				pos[npos++] = argv[i++];
			break;
		}
		if (strcmp(a, "-c") == 0 || strcmp(a, "--command") == 0) {
			if (++i >= argc) {
				fprintf(stderr, "su: option %s requires an argument\n", a);
				return 2;
			}
			command = argv[i];
		} else if (strncmp(a, "--command=", 10) == 0) {
			command = a + 10;
		} else if (strcmp(a, "-s") == 0 || strcmp(a, "--shell") == 0) {
			if (++i >= argc) {
				fprintf(stderr, "su: option %s requires an argument\n", a);
				return 2;
			}
			shell = argv[i];
		} else if (strncmp(a, "--shell=", 8) == 0) {
			shell = a + 8;
		} else if (strcmp(a, "-l") == 0 || strcmp(a, "--login") == 0 ||
			   strcmp(a, "-") == 0) {
			login = 1;
		} else if (strcmp(a, "-m") == 0 || strcmp(a, "-p") == 0 ||
			   strcmp(a, "--preserve-environment") == 0) {
			/* accepted for compatibility */
		} else if (strcmp(a, "-v") == 0 || strcmp(a, "--version") == 0) {
			printf("NextSU su %s\n", NEXTSU_VERSION_STR);
			return 0;
		} else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
			su_usage(stdout, argv[0]);
			return 0;
		} else if (a[0] == '-' && a[1] != '\0') {
			fprintf(stderr, "su: unknown option: %s\n", a);
			su_usage(stderr, argv[0]);
			return 2;
		} else {
			if (npos < (int)(sizeof(pos) / sizeof(pos[0])))
				pos[npos++] = argv[i];
			else {
				fprintf(stderr, "su: too many arguments\n");
				return 2;
			}
		}
	}

	if (npos > 0) {
		user_spec = pos[0];
		/* Remaining positionals are shell arguments. */
	}

	uid_t target_uid = 0;
	gid_t target_gid = 0;
	if (parse_user(user_spec, &target_uid, &target_gid) < 0) {
		fprintf(stderr, "su: unknown user: %s\n", user_spec);
		return 1;
	}

	if (geteuid() != 0) {
		fprintf(stderr,
			"su: permission denied (euid=%u). NextSU kernel support is not active or this uid is not allowed.\n",
			(unsigned)geteuid());
		return 1;
	}

	shell = pick_shell(shell);

	sanitize_env();
	if (login) {
		setenv("HOME", target_uid == 0 ? "/data/adb/nextsu" : "/", 1);
	}
	if (target_uid == 0) {
		setenv("USER", "root", 1);
		setenv("LOGNAME", "root", 1);
	} else {
		setenv("USER", user_spec ? user_spec : "shell", 1);
		setenv("LOGNAME", user_spec ? user_spec : "shell", 1);
	}
	setenv("SHELL", shell, 1);
	setenv("NEXTSU", "1", 1);
	setenv("NEXTSU_VERSION", NEXTSU_VERSION_STR, 1);
	setenv("NEXTSU_ROOT", g_nextsu_root ? g_nextsu_root : NEXTSU_DEFAULT_ROOT, 0);

	{
		const char *oldpath = getenv("PATH");
		char pathbuf[1024];
		if (oldpath && *oldpath)
			snprintf(pathbuf, sizeof(pathbuf),
				 "%s:/system/bin:/system/xbin:/vendor/bin:/product/bin:%s",
				 NEXTSU_BIN_DIR, oldpath);
		else
			snprintf(pathbuf, sizeof(pathbuf),
				 "%s:/system/bin:/system/xbin:/vendor/bin:/product/bin",
				 NEXTSU_BIN_DIR);
		setenv("PATH", pathbuf, 1);
	}

	if (target_uid != 0 || target_gid != 0) {
		if (setgroups(0, NULL) < 0) {
			fprintf(stderr, "su: setgroups failed: %s\n", strerror(errno));
			return 1;
		}
		if (setgid(target_gid) < 0) {
			fprintf(stderr, "su: setgid failed: %s\n", strerror(errno));
			return 1;
		}
		if (setuid(target_uid) < 0) {
			fprintf(stderr, "su: setuid failed: %s\n", strerror(errno));
			return 1;
		}
	}

	{
		char *exec_argv[70];
		int n = 0;
		exec_argv[n++] = (char *)shell;
		if (command) {
			exec_argv[n++] = (char *)"-c";
			exec_argv[n++] = (char *)command;
		} else {
			for (int p = user_spec ? 1 : 0; p < npos && n < 67; p++)
				exec_argv[n++] = pos[p];
		}
		exec_argv[n] = NULL;
		execv(shell, exec_argv);
		fprintf(stderr, "su: failed to execute %s: %s\n", shell, strerror(errno));
		return errno == ENOENT ? 127 : 126;
	}
}
