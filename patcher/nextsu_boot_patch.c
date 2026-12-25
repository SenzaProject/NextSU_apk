/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Host CLI for the NextSU clean-room boot image patcher.
 */
#include "kmi.h"
#include "patch.h"

#include <stdio.h>
#include <string.h>

static void usage(void)
{
	fprintf(stderr,
"Usage:\n"
"  nextsu-boot-patch targets\n"
"  nextsu-boot-patch inspect [--hint-release STR] IMAGE\n"
"  nextsu-boot-patch patch --loader FILE --module FILE [--target NAME]\n"
"                          [--hint-release STR] INPUT OUTPUT\n"
"\n"
"Inspect validates the boot/init_boot header, detects the KMI from the\n"
"kernel (or device kernel hint for init_boot images) and reports whether\n"
"the ramdisk can be patched.  Patch injects the loader as /init, moves the\n"
"original to /init.nextsu.orig and installs the module at /nextsu/nextsu.ko.\n");
}

static void print_targets(void)
{
	size_t n, i;
	const struct nextsu_kmi_target *t = nextsu_kmi_targets(&n);

	for (i = 0; i < n; i++)
		printf("%-18s %-5s %s\n", t[i].target, t[i].series,
		       t[i].note);
}

static void print_result(const struct nextsu_patch_result *r)
{
	printf("header_version=%u\n", r->boot.header_version);
	printf("page_size=%u\n", r->boot.page_size);
	printf("kernel_size=%u\n", r->boot.kernel_size);
	printf("ramdisk_size=%u\n", r->boot.ramdisk_size);
	if (r->output_ramdisk_size)
		printf("output_ramdisk_size=%u\n", r->output_ramdisk_size);
	printf("signature_size=%u\n", r->boot.signature_size);
	printf("ramdisk_format=%s\n",
	       r->ramdisk_format[0] ? r->ramdisk_format : "none");
	printf("cpio_entries=%u\n", r->cpio_entries);
	printf("has_kernel=%d\n", r->has_kernel);
	printf("has_ramdisk=%d\n", r->has_ramdisk);
	printf("patchable=%d\n", r->patchable);
	printf("already_patched=%d\n", r->already_patched);
	printf("detected=%d\n", r->detected);
	printf("kmi_source=%s\n", r->kmi_source[0] ? r->kmi_source : "none");
	printf("kernel_release=%s\n", r->kernel_release);
	printf("kernel_series=%s\n", r->kernel_series);
	printf("detected_kmi=%s\n",
	       r->detected_kmi[0] ? r->detected_kmi : "unknown");
	printf("target=%s\n", r->target[0] ? r->target : "none");
	if (r->input_size)
		printf("input_size=%llu\n",
		       (unsigned long long)r->input_size);
	if (r->output_size)
		printf("output_size=%llu\n",
		       (unsigned long long)r->output_size);
	if (r->signature_stripped)
		printf("signature_stripped=1\n");
	if (r->warning[0])
		printf("warning=%s\n", r->warning);
}

int main(int argc, char **argv)
{
	const char *hint = NULL;
	const char *target = NULL;
	const char *loader = NULL;
	const char *module = NULL;
	const char *in_path = NULL, *out_path = NULL;
	struct nextsu_patch_result res;
	char err[512] = "";
	int i, rc;

	if (argc < 2) {
		usage();
		return 2;
	}
	if (strcmp(argv[1], "targets") == 0) {
		print_targets();
		return 0;
	}
	if (strcmp(argv[1], "inspect") == 0) {
		for (i = 2; i < argc; i++) {
			if (strcmp(argv[i], "--hint-release") == 0 &&
			    i + 1 < argc) {
				hint = argv[++i];
			} else if (argv[i][0] == '-' &&
				   strcmp(argv[i], "--") != 0) {
				fprintf(stderr, "unknown option: %s\n",
					argv[i]);
				usage();
				return 2;
			} else if (!in_path) {
				in_path = argv[i];
			} else {
				fprintf(stderr, "unexpected argument: %s\n",
					argv[i]);
				usage();
				return 2;
			}
		}
		if (!in_path) {
			usage();
			return 2;
		}
		rc = nextsu_boot_inspect_file(in_path, hint, &res,
					      err, sizeof(err));
		if (rc != 0) {
			fprintf(stderr, "inspect failed: %s\n",
				err[0] ? err : "unknown error");
			return 1;
		}
		print_result(&res);
		return 0;
	}
	if (strcmp(argv[1], "patch") == 0) {
		for (i = 2; i < argc; i++) {
			if (strcmp(argv[i], "--loader") == 0 && i + 1 < argc)
				loader = argv[++i];
			else if (strcmp(argv[i], "--module") == 0 &&
				 i + 1 < argc)
				module = argv[++i];
			else if (strcmp(argv[i], "--target") == 0 &&
				 i + 1 < argc)
				target = argv[++i];
			else if (strcmp(argv[i], "--hint-release") == 0 &&
				 i + 1 < argc)
				hint = argv[++i];
			else if (argv[i][0] == '-' &&
				 strcmp(argv[i], "--") != 0) {
				fprintf(stderr, "unknown option: %s\n",
					argv[i]);
				usage();
				return 2;
			} else if (!in_path) {
				in_path = argv[i];
			} else if (!out_path) {
				out_path = argv[i];
			} else {
				fprintf(stderr, "unexpected argument: %s\n",
					argv[i]);
				usage();
				return 2;
			}
		}
		if (!loader || !module || !in_path || !out_path) {
			usage();
			return 2;
		}
		rc = nextsu_boot_patch_file(in_path, out_path, loader, module,
					    target, hint, &res,
					    err, sizeof(err));
		if (rc != 0) {
			fprintf(stderr, "patch failed: %s\n",
				err[0] ? err : "unknown error");
			return 1;
		}
		print_result(&res);
		return 0;
	}
	usage();
	return 2;
}
