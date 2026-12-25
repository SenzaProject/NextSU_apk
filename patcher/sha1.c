/* SPDX-License-Identifier: GPL-2.0-only */
/* Small clean-room SHA-1 implementation for legacy boot image IDs. */
#include "sha1.h"

#include <string.h>

static uint32_t rol32(uint32_t v, int n)
{
	return (v << n) | (v >> (32 - n));
}

static void sha1_transform(struct nextsu_sha1_ctx *ctx, const uint8_t *block)
{
	uint32_t w[80];
	uint32_t a, b, c, d, e;
	int i;

	for (i = 0; i < 16; i++) {
		w[i] = ((uint32_t)block[i * 4] << 24) |
		       ((uint32_t)block[i * 4 + 1] << 16) |
		       ((uint32_t)block[i * 4 + 2] << 8) |
		       (uint32_t)block[i * 4 + 3];
	}
	for (i = 16; i < 80; i++)
		w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

	a = ctx->state[0];
	b = ctx->state[1];
	c = ctx->state[2];
	d = ctx->state[3];
	e = ctx->state[4];
	for (i = 0; i < 80; i++) {
		uint32_t f, k, t;

		if (i < 20) {
			f = (b & c) | ((~b) & d);
			k = 0x5a827999U;
		} else if (i < 40) {
			f = b ^ c ^ d;
			k = 0x6ed9eba1U;
		} else if (i < 60) {
			f = (b & c) | (b & d) | (c & d);
			k = 0x8f1bbcdcU;
		} else {
			f = b ^ c ^ d;
			k = 0xca62c1d6U;
		}
		t = rol32(a, 5) + f + e + k + w[i];
		e = d;
		d = c;
		c = rol32(b, 30);
		b = a;
		a = t;
	}
	ctx->state[0] += a;
	ctx->state[1] += b;
	ctx->state[2] += c;
	ctx->state[3] += d;
	ctx->state[4] += e;
}

void nextsu_sha1_init(struct nextsu_sha1_ctx *ctx)
{
	ctx->state[0] = 0x67452301U;
	ctx->state[1] = 0xefcdab89U;
	ctx->state[2] = 0x98badcfeU;
	ctx->state[3] = 0x10325476U;
	ctx->state[4] = 0xc3d2e1f0U;
	ctx->total = 0;
	ctx->used = 0;
}

void nextsu_sha1_update(struct nextsu_sha1_ctx *ctx, const void *data,
			size_t len)
{
	const uint8_t *p = data;

	ctx->total += len;
	if (ctx->used) {
		size_t take = 64 - ctx->used;

		if (take > len)
			take = len;
		memcpy(ctx->block + ctx->used, p, take);
		ctx->used += take;
		p += take;
		len -= take;
		if (ctx->used == 64) {
			sha1_transform(ctx, ctx->block);
			ctx->used = 0;
		}
	}
	while (len >= 64) {
		sha1_transform(ctx, p);
		p += 64;
		len -= 64;
	}
	if (len) {
		memcpy(ctx->block, p, len);
		ctx->used = len;
	}
}

void nextsu_sha1_final(struct nextsu_sha1_ctx *ctx,
		       uint8_t digest[NEXTSU_SHA1_DIGEST_SIZE])
{
	uint64_t bits = ctx->total * 8;
	uint8_t pad[72];
	size_t padlen;
	uint8_t lenbuf[8];
	int i;

	pad[0] = 0x80;
	padlen = (ctx->used < 56) ? (56 - ctx->used) : (120 - ctx->used);
	memset(pad + 1, 0, padlen - 1);
	for (i = 0; i < 8; i++)
		lenbuf[7 - i] = (uint8_t)(bits >> (i * 8));
	nextsu_sha1_update(ctx, pad, padlen);
	nextsu_sha1_update(ctx, lenbuf, sizeof(lenbuf));
	for (i = 0; i < 5; i++) {
		digest[i * 4] = (uint8_t)(ctx->state[i] >> 24);
		digest[i * 4 + 1] = (uint8_t)(ctx->state[i] >> 16);
		digest[i * 4 + 2] = (uint8_t)(ctx->state[i] >> 8);
		digest[i * 4 + 3] = (uint8_t)ctx->state[i];
	}
}

void nextsu_sha1(const void *data, size_t len,
		 uint8_t digest[NEXTSU_SHA1_DIGEST_SIZE])
{
	struct nextsu_sha1_ctx ctx;

	nextsu_sha1_init(&ctx);
	nextsu_sha1_update(&ctx, data, len);
	nextsu_sha1_final(&ctx, digest);
}
