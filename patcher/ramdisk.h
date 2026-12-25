/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NEXTSU_PATCH_RAMDISK_H
#define NEXTSU_PATCH_RAMDISK_H

#include <stddef.h>
#include <stdint.h>

#define NEXTSU_RAMDISK_MAX_OUT (512ULL * 1024 * 1024)

struct nextsu_ramdisk_info {
	char format[16];
	int already_patched;
	int has_init;
	uint32_t entries;
};

/*
 * Detect, decompress and validate an initramfs image.  Accepted containers
 * are gzip, legacy LZ4 and uncompressed newc/crc cpio.
 */
int nextsu_ramdisk_unpack(const uint8_t *src, size_t src_len,
			  uint8_t **cpio_out, size_t *cpio_len,
			  char *format_out, size_t format_out_len,
			  char *err, size_t errlen);

int nextsu_ramdisk_pack(const uint8_t *cpio, size_t cpio_len,
			const char *format,
			uint8_t **out, size_t *out_len,
			char *err, size_t errlen);

/* Scan a decompressed cpio archive for entries / patch markers. */
int nextsu_cpio_inspect(const uint8_t *cpio, size_t cpio_len,
			struct nextsu_ramdisk_info *info,
			char *err, size_t errlen);

/*
 * Add/replace the loader init and kernel module in a decompressed cpio
 * archive.  If the archive was already patched, /init.nextsu.orig is kept
 * and only the loader and module are refreshed.
 */
int nextsu_ramdisk_inject(const uint8_t *cpio, size_t cpio_len,
			  const uint8_t *loader, size_t loader_len,
			  const uint8_t *module, size_t module_len,
			  uint8_t **out_cpio, size_t *out_cpio_len,
			  int *was_patched, uint32_t *entries_out,
			  char *err, size_t errlen);

/* Generic decompressor used for compressed kernel images. */
int nextsu_decompress_blob(const uint8_t *src, size_t src_len,
			   uint8_t **out, size_t *out_len,
			   char *format, size_t format_len,
			   char *err, size_t errlen);

#endif
