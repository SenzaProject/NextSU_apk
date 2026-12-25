/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NEXTSU_SHA1_H
#define NEXTSU_SHA1_H

#include <stddef.h>
#include <stdint.h>

#define NEXTSU_SHA1_DIGEST_SIZE 20

struct nextsu_sha1_ctx {
	uint32_t state[5];
	uint64_t total;
	uint8_t block[64];
	size_t used;
};

void nextsu_sha1_init(struct nextsu_sha1_ctx *ctx);
void nextsu_sha1_update(struct nextsu_sha1_ctx *ctx, const void *data,
			size_t len);
void nextsu_sha1_final(struct nextsu_sha1_ctx *ctx,
		       uint8_t digest[NEXTSU_SHA1_DIGEST_SIZE]);
void nextsu_sha1(const void *data, size_t len,
		 uint8_t digest[NEXTSU_SHA1_DIGEST_SIZE]);

#endif
