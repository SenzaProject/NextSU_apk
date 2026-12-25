/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *g_nextsu_root = NULL;

int main(int argc, char **argv)
{
	const char *base;
	const char *env_root = getenv("NEXTSU_ROOT");

	if (env_root && *env_root)
		g_nextsu_root = env_root;

	base = strrchr(argv[0], '/');
	base = base ? base + 1 : argv[0];

	if (strcmp(base, "su") == 0 || strcmp(base, "nextsu-su") == 0)
		return su_mode_main(argc, argv);

	if (argc >= 2 && strcmp(argv[1], "su") == 0)
		return su_mode_main(argc - 1, argv + 1);

	return cli_mode_main(argc, argv);
}
