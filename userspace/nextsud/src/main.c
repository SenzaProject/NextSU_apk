/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * nextsud - NextSU userspace daemon and boot-stage runner.
 *
 * Usage:
 *   nextsud [--root DIR] [--foreground]   run the control daemon
 *   nextsud [--root DIR] --stage NAME     run post-fs-data or service scripts
 *   nextsud --version | --help
 *
 * The daemon is normally started by init as root and listens on
 * <root>/run/nextsud.sock (root-only, mode 0600).  Boot stages are
 * invoked by the init integration script.
 */
#define _GNU_SOURCE
#include "nextsud.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void usage(FILE *fp, const char *prog)
{
	fprintf(fp,
		"Usage: %s [options]\n"
		"\n"
		"Options:\n"
		"  --root DIR          use DIR instead of %s\n"
		"  --stage NAME        run module boot stage (post-fs-data|service)\n"
		"                      and exit\n"
		"  -f, --foreground    run the daemon in the foreground (default)\n"
		"  -v, --version       print version\n"
		"  -h, --help          print this help\n",
		prog, NEXTSU_ADB_DIR);
}

int nextsu_daemon_boot(int run_daemon, const char *stage)
{
	const char *root = getenv("NEXTSU_ROOT");

	if (!root || !*root)
		root = NEXTSU_ADB_DIR;

	if (stage && *stage) {
		int ret;

		nextsu_log_init(root);
		nextsu_log_open();
		ret = nextsu_run_boot_stage(stage);
		nextsu_log_close();
		return ret ? 1 : 0;
	}

	if (!run_daemon)
		return 1;

	return nextsu_server_run(root) ? 1 : 0;
}

int main(int argc, char **argv)
{
	const char *stage = NULL;
	const char *root = NULL;
	int foreground = 1;
	int i;

	for (i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (strcmp(a, "--root") == 0) {
			if (++i >= argc) {
				fprintf(stderr, "nextsud: --root requires a directory\n");
				return 2;
			}
			root = argv[i];
		} else if (strncmp(a, "--root=", 7) == 0) {
			root = a + 7;
		} else if (strcmp(a, "--stage") == 0) {
			if (++i >= argc) {
				fprintf(stderr, "nextsud: --stage requires a name\n");
				return 2;
			}
			stage = argv[i];
		} else if (strncmp(a, "--stage=", 8) == 0) {
			stage = a + 8;
		} else if (strcmp(a, "-f") == 0 || strcmp(a, "--foreground") == 0) {
			foreground = 1;
		} else if (strcmp(a, "-v") == 0 || strcmp(a, "--version") == 0) {
			printf("NextSU nextsud %s\n", NEXTSU_VERSION_STR);
			return 0;
		} else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
			usage(stdout, argv[0]);
			return 0;
		} else {
			fprintf(stderr, "nextsud: unknown option: %s\n", a);
			usage(stderr, argv[0]);
			return 2;
		}
	}

	if (root && setenv("NEXTSU_ROOT", root, 1) < 0) {
		perror("nextsud: setenv");
		return 1;
	}

	if (root && *root == '\0') {
		fprintf(stderr, "nextsud: --root must not be empty\n");
		return 2;
	}

	(void)foreground;
	return nextsu_daemon_boot(1, stage);
}
