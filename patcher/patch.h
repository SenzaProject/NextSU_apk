/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NEXTSU_PATCH_H
#define NEXTSU_PATCH_H

#include <stddef.h>
#include <stdint.h>

#include "bootimg.h"

#define NEXTSU_PATCH_MAX_BOOT_SIZE (1024ULL * 1024 * 1024)
#define NEXTSU_PATCH_MAX_LOADER_SIZE (4ULL * 1024 * 1024)
#define NEXTSU_PATCH_MAX_MODULE_SIZE (128ULL * 1024 * 1024)

struct nextsu_patch_result {
	struct nextsu_boot_info boot;
	uint32_t cpio_entries;
	uint32_t output_ramdisk_size;
	uint64_t input_size;
	uint64_t output_size;
	int has_kernel;
	int has_ramdisk;
	int already_patched;
	int patchable;
	int signature_stripped;
	int detected;
	char ramdisk_format[16];
	char kernel_release[192];
	char kernel_series[16];
	char detected_kmi[32];
	char kmi_source[16];
	char target[32];
	char warning[512];
};

/*
 * Inspect a boot/init_boot image without modifying it.  hint_release may be
 * NULL or a device kernel release / /proc/version line used when the image
 * itself has no kernel (init_boot) or its KMI cannot be read.
 *
 * Returns 0 when the image header is valid, even if the ramdisk cannot be
 * patched (then patchable=0 and warning explains why).
 */
int nextsu_boot_inspect_memory(const uint8_t *img, size_t len,
			       const char *hint_release,
			       struct nextsu_patch_result *res,
			       char *err, size_t errlen);
int nextsu_boot_inspect_file(const char *path, const char *hint_release,
			     struct nextsu_patch_result *res,
			     char *err, size_t errlen);

/*
 * Patch a boot image by injecting loader as /init, preserving the original
 * init at /init.nextsu.orig, and installing module at /nextsu/nextsu.ko.
 * target_override may be NULL/empty to use the detected KMI target.
 */
int nextsu_boot_patch_memory(const uint8_t *img, size_t len,
			     const uint8_t *loader, size_t loader_len,
			     const uint8_t *module, size_t module_len,
			     const char *target_override,
			     const char *hint_release,
			     uint8_t **out, size_t *out_len,
			     struct nextsu_patch_result *res,
			     char *err, size_t errlen);
int nextsu_boot_patch_file(const char *in_path, const char *out_path,
			   const char *loader_path, const char *module_path,
			   const char *target_override,
			   const char *hint_release,
			   struct nextsu_patch_result *res,
			   char *err, size_t errlen);

#endif
