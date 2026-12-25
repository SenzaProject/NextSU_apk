/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NEXTSU_PATCH_LZ4_H
#define NEXTSU_PATCH_LZ4_H

#include <stddef.h>
#include <stdint.h>

#define NEXTSU_LZ4_LEGACY_MAGIC 0x184C2102U
#define NEXTSU_LZ4_LEGACY_CHUNK (8U << 20)

/* Raw LZ4 block codec (clean-room implementation). */
int nextsu_lz4_block_decompress(const uint8_t *src, size_t src_len,
				uint8_t *dst, size_t dst_cap,
				size_t *dst_len);
int nextsu_lz4_block_compress(const uint8_t *src, size_t src_len,
			      uint8_t *dst, size_t dst_cap,
			      size_t *dst_len);

/* Android/Linux initramfs legacy LZ4 container:
 *   LE32 magic 0x184C2102, then repeated LE32 compressed_size + block. */
int nextsu_lz4_legacy_decompress(const uint8_t *src, size_t src_len,
				 uint8_t **out, size_t *out_len,
				 size_t max_out, char *err, size_t errlen);
int nextsu_lz4_legacy_compress(const uint8_t *src, size_t src_len,
			       uint8_t **out, size_t *out_len,
			       char *err, size_t errlen);

#endif
