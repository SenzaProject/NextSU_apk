/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NEXTSU_PATCH_BOOTIMG_H
#define NEXTSU_PATCH_BOOTIMG_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Android boot image header versions 0 through 4. */
struct nextsu_boot_info {
	uint32_t header_version;
	uint32_t page_size;
	uint32_t kernel_size;
	uint32_t ramdisk_size;
	uint32_t second_size;
	uint32_t recovery_dtbo_size;
	uint32_t dtb_size;
	uint32_t signature_size;
	uint64_t recovery_dtbo_file_offset;
	uint64_t kernel_offset;
	uint64_t ramdisk_offset;
	uint64_t second_offset;
	uint64_t dtb_offset;
	uint64_t signature_offset;
};

typedef int (*nextsu_boot_write_fn)(void *ctx, const void *data, size_t len);

/*
 * Validate and parse an Android boot image header.  Does not allocate or
 * modify the input.  Returns 0 on success; on failure writes a human-readable
 * reason to err.
 */
int nextsu_boot_parse(const uint8_t *img, size_t len,
		      struct nextsu_boot_info *info,
		      char *err, size_t errlen);

/*
 * Write a repacked boot image to a caller supplied sink, replacing the
 * ramdisk with new_ramdisk/new_ramdisk_len and updating header sizes,
 * offsets and legacy SHA-1 id.  v4 boot signatures are dropped and
 * signature_size is cleared.  If signature_stripped is non-NULL it is set to
 * 1 when a non-empty signature was removed.
 */
int nextsu_boot_repack_stream(const uint8_t *orig, size_t orig_len,
			      const struct nextsu_boot_info *info,
			      const uint8_t *new_ramdisk,
			      size_t new_ramdisk_len,
			      nextsu_boot_write_fn write_fn, void *ctx,
			      int *signature_stripped,
			      char *err, size_t errlen);

/* In-memory convenience wrapper for tests and small images. */
int nextsu_boot_repack_memory(const uint8_t *orig, size_t orig_len,
			      const struct nextsu_boot_info *info,
			      const uint8_t *new_ramdisk,
			      size_t new_ramdisk_len,
			      uint8_t **out, size_t *out_len,
			      int *signature_stripped,
			      char *err, size_t errlen);

/* Read a file into memory.  Caller frees *out.  Returns 0 on success. */
int nextsu_patch_read_file(const char *path, uint8_t **out, size_t *out_len,
			   size_t max_len, char *err, size_t errlen);

#endif
