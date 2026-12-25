/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Clean-room LZ4 block and legacy-container codec.
 *
 * The legacy container is the format consumed by the Linux initramfs
 * decompressor (lib/decompress_unlz4.c): a little-endian magic word followed
 * by repeated [LE32 compressed_size][LZ4 block] chunks, each block expanding
 * to at most 8 MiB.
 */
#include "lz4.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void __attribute__((format(printf, 3, 4)))
set_err(char *err, size_t errlen, const char *fmt, ...)
{
	va_list ap;

	if (!err || errlen == 0)
		return;
	va_start(ap, fmt);
	vsnprintf(err, errlen, fmt, ap);
	va_end(ap);
}

static uint32_t rd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

int nextsu_lz4_block_decompress(const uint8_t *src, size_t src_len,
				uint8_t *dst, size_t dst_cap,
				size_t *dst_len)
{
	size_t ip = 0, op = 0;

	while (ip < src_len) {
		unsigned token = src[ip++];
		size_t lit = token >> 4;
		size_t match;

		if (lit == 15) {
			unsigned b;

			do {
				if (ip >= src_len)
					return -1;
				b = src[ip++];
				if (lit > SIZE_MAX - b)
					return -1;
				lit += b;
			} while (b == 255);
		}
		if (lit > src_len - ip || lit > dst_cap - op)
			return -1;
		if (lit) {
			memcpy(dst + op, src + ip, lit);
			ip += lit;
			op += lit;
		}
		if (ip == src_len)
			break;
		if (ip + 2 > src_len)
			return -1;
		{
			size_t offset = (size_t)src[ip] |
					((size_t)src[ip + 1] << 8);

			ip += 2;
			if (offset == 0 || offset > op)
				return -1;
			match = token & 0x0f;
			if (match == 15) {
				unsigned b;

				do {
					if (ip >= src_len)
						return -1;
					b = src[ip++];
					if (match > SIZE_MAX - b)
						return -1;
					match += b;
				} while (b == 255);
			}
			if (match > SIZE_MAX - 4)
				return -1;
			match += 4;
			if (match > dst_cap - op)
				return -1;
			while (match--) {
				dst[op] = dst[op - offset];
				op++;
			}
		}
	}
	*dst_len = op;
	return 0;
}

static uint32_t hash4(const uint8_t *p)
{
	uint32_t v = rd_le32(p);

	return (v * 2654435761U) >> 18; /* 14-bit table */
}

int nextsu_lz4_block_compress(const uint8_t *src, size_t src_len,
			      uint8_t *dst, size_t dst_cap,
			      size_t *dst_len)
{
	enum { HT_SIZE = 1 << 14 };
	uint32_t *table;
	size_t op = 0;
	size_t anchor = 0;
	size_t i = 0;
	size_t mflimit, matchlimit;
	int rc = 0;

	if (src_len == 0) {
		if (dst_cap < 1)
			return -1;
		dst[op++] = 0;
		*dst_len = op;
		return 0;
	}
	if (src_len < 13) {
		size_t lit = src_len;

		if (dst_cap < 1 + (lit >= 15 ? (lit - 15) / 255 + 1 : 0) + lit)
			return -1;
		if (lit >= 15) {
			size_t rem = lit - 15;

			dst[op++] = 0xf0;
			while (rem >= 255) {
				dst[op++] = 255;
				rem -= 255;
			}
			dst[op++] = (uint8_t)rem;
		} else {
			dst[op++] = (uint8_t)(lit << 4);
		}
		memcpy(dst + op, src, lit);
		op += lit;
		*dst_len = op;
		return 0;
	}

	table = calloc(HT_SIZE, sizeof(*table));
	if (!table)
		return -1;
	mflimit = src_len - 12;
	matchlimit = src_len - 5;

	while (i <= mflimit) {
		uint32_t h = hash4(src + i);
		size_t cand = table[h] ? (size_t)table[h] - 1 : SIZE_MAX;
		size_t match_len;

		table[h] = (uint32_t)(i + 1);
		if (cand == SIZE_MAX || i <= cand || i - cand > 65535 ||
		    memcmp(src + cand, src + i, 4) != 0) {
			i++;
			continue;
		}

		match_len = 4;
		while (i + match_len < matchlimit &&
		       src[cand + match_len] == src[i + match_len])
			match_len++;

		{
			size_t lit = i - anchor;
			size_t ml = match_len - 4;
			size_t token_pos = op;
			size_t rem;

			if (dst_cap - op < 1)
				goto fail;
			op++; /* token patched below */
			rem = lit;
			if (lit >= 15) {
				if (dst_cap - op < (lit - 15) / 255 + 1)
					goto fail;
				rem = lit - 15;
				while (rem >= 255) {
					dst[op++] = 255;
					rem -= 255;
				}
				dst[op++] = (uint8_t)rem;
			}
			if (dst_cap - op < lit + 2)
				goto fail;
			if (lit)
				memcpy(dst + op, src + anchor, lit);
			op += lit;
			{
				size_t off = i - cand;

				dst[op++] = (uint8_t)(off & 0xff);
				dst[op++] = (uint8_t)((off >> 8) & 0xff);
			}
			if (ml >= 15) {
				size_t extra = ml - 15;

				if (dst_cap - op < extra / 255 + 1)
					goto fail;
				while (extra >= 255) {
					dst[op++] = 255;
					extra -= 255;
				}
				dst[op++] = (uint8_t)extra;
			}
			dst[token_pos] = (uint8_t)(((lit >= 15) ? 0xf0 :
						    (lit << 4)) |
						   ((ml >= 15) ? 0x0f : ml));

			/* Index positions covered by the match for future hits. */
			{
				size_t p;

				for (p = i + 1;
				     p < i + match_len && p <= mflimit; p++)
					table[hash4(src + p)] = (uint32_t)(p + 1);
			}
			i += match_len;
			anchor = i;
		}
	}

	/* Final literals; there are always at least five bytes here. */
	{
		size_t lit = src_len - anchor;
		size_t token_pos = op;

		if (dst_cap - op < 1)
			goto fail;
		op++;
		if (lit >= 15) {
			size_t rem = lit - 15;

			if (dst_cap - op < (rem / 255) + 2 + lit)
				goto fail;
			dst[token_pos] = 0xf0;
			while (rem >= 255) {
				dst[op++] = 255;
				rem -= 255;
			}
			dst[op++] = (uint8_t)rem;
		} else {
			dst[token_pos] = (uint8_t)(lit << 4);
		}
		if (dst_cap - op < lit)
			goto fail;
		if (lit)
			memcpy(dst + op, src + anchor, lit);
		op += lit;
	}

	*dst_len = op;
	free(table);
	return rc;
fail:
	free(table);
	return -1;
}

static int append_buf(uint8_t **buf, size_t *len, size_t *cap,
		      const uint8_t *data, size_t add, size_t max)
{
	if (add > SIZE_MAX - *len || add > max - *len)
		return -1;
	if (*len + add > *cap) {
		size_t ncap = *cap ? *cap : 4096;
		uint8_t *n;

		while (ncap < *len + add) {
			if (ncap > max / 2) {
				ncap = max;
				break;
			}
			ncap *= 2;
		}
		n = realloc(*buf, ncap);
		if (!n)
			return -1;
		*buf = n;
		*cap = ncap;
	}
	if (add)
		memcpy(*buf + *len, data, add);
	*len += add;
	return 0;
}

int nextsu_lz4_legacy_decompress(const uint8_t *src, size_t src_len,
				 uint8_t **out, size_t *out_len,
				 size_t max_out, char *err, size_t errlen)
{
	uint8_t *res = NULL;
	size_t len = 0, cap = 0;
	uint8_t *chunk = NULL;
	size_t pos = 0;

	if (src_len < 4 || rd_le32(src) != NEXTSU_LZ4_LEGACY_MAGIC) {
		set_err(err, errlen, "not a legacy LZ4 stream");
		return -1;
	}
	chunk = malloc(NEXTSU_LZ4_LEGACY_CHUNK);
	if (!chunk) {
		set_err(err, errlen, "out of memory");
		return -1;
	}
	pos = 4;
	while (pos + 4 <= src_len) {
		uint32_t csize = rd_le32(src + pos);
		size_t dlen = 0;

		pos += 4;
		if (csize == 0)
			break;
		if (csize == NEXTSU_LZ4_LEGACY_MAGIC)
			continue;
		if (csize > src_len - pos) {
			set_err(err, errlen, "truncated legacy LZ4 chunk");
			goto fail;
		}
		if (nextsu_lz4_block_decompress(src + pos, csize, chunk,
						NEXTSU_LZ4_LEGACY_CHUNK,
						&dlen) != 0) {
			set_err(err, errlen, "invalid legacy LZ4 block");
			goto fail;
		}
		if (append_buf(&res, &len, &cap, chunk, dlen, max_out) != 0) {
			set_err(err, errlen, "decompressed ramdisk too large");
			goto fail;
		}
		pos += csize;
	}
	if (pos + 4 > src_len) {
		/* Tail constants or padding after the last chunk are ignored. */
	} else if (pos != src_len) {
		set_err(err, errlen, "trailing garbage in legacy LZ4 stream");
		goto fail;
	}
	free(chunk);
	*out = res ? res : calloc(1, 1);
	*out_len = len;
	return 0;
fail:
	free(chunk);
	free(res);
	return -1;
}

int nextsu_lz4_legacy_compress(const uint8_t *src, size_t src_len,
			       uint8_t **out, size_t *out_len,
			       char *err, size_t errlen)
{
	uint8_t *res = NULL;
	size_t len = 0, cap = 0;
	size_t chunk_bound = NEXTSU_LZ4_LEGACY_CHUNK +
			     NEXTSU_LZ4_LEGACY_CHUNK / 255 + 32;
	uint8_t *cbuf = malloc(chunk_bound);
	uint8_t hdr[4];
	size_t off = 0;
	int rc = -1;

	if (!cbuf) {
		set_err(err, errlen, "out of memory");
		return -1;
	}
	wr_le32(hdr, NEXTSU_LZ4_LEGACY_MAGIC);
	if (append_buf(&res, &len, &cap, hdr, 4, SIZE_MAX) != 0)
		goto oom;
	if (src_len == 0) {
		free(cbuf);
		*out = res;
		*out_len = len;
		return 0;
	}
	while (off < src_len) {
		size_t n = src_len - off;
		size_t clen = 0;

		if (n > NEXTSU_LZ4_LEGACY_CHUNK)
			n = NEXTSU_LZ4_LEGACY_CHUNK;
		if (nextsu_lz4_block_compress(src + off, n, cbuf,
					      chunk_bound, &clen) != 0) {
			set_err(err, errlen,
				"legacy LZ4 compression failed");
			goto out;
		}
		wr_le32(hdr, (uint32_t)clen);
		if (append_buf(&res, &len, &cap, hdr, 4, SIZE_MAX) != 0 ||
		    append_buf(&res, &len, &cap, cbuf, clen, SIZE_MAX) != 0)
			goto oom;
		off += n;
	}
	*out = res;
	*out_len = len;
	rc = 0;
	goto out;
oom:
	set_err(err, errlen, "out of memory");
out:
	free(cbuf);
	if (rc != 0)
		free(res);
	return rc;
}
