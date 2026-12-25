/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Android boot image header parser and repacker for versions 0..4.
 *
 * Implemented from the public Android boot image header layout.  The parser
 * only relies on the fixed header fields and standard page-aligned section
 * order; it does not shell out to mkbootimg/unpack_bootimg.
 */
#include "bootimg.h"
#include "sha1.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define BOOT_MAGIC "ANDROID!"
#define BOOT_MAGIC_SIZE 8
#define BOOT_HEADER_MIN_V0 1632U
#define BOOT_HEADER_MIN_V3 1580U
#define BOOT_HEADER_V4_SIZE 1584U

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

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
	return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void wr32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static void wr64(uint8_t *p, uint64_t v)
{
	wr32(p, (uint32_t)v);
	wr32(p + 4, (uint32_t)(v >> 32));
}

static uint64_t align_up(uint64_t v, uint64_t align)
{
	return (v + align - 1) & ~(align - 1);
}

static int range_ok(uint64_t off, uint64_t size, uint64_t len)
{
	return off <= len && size <= len - off;
}

int nextsu_boot_parse(const uint8_t *img, size_t len,
		      struct nextsu_boot_info *info,
		      char *err, size_t errlen)
{
	struct nextsu_boot_info b;
	uint64_t kernel_pages, ramdisk_pages, second_pages;
	uint64_t off;

	memset(&b, 0, sizeof(b));
	if (len < 48) {
		set_err(err, errlen, "image is too small to be a boot image");
		return -1;
	}
	if (memcmp(img, BOOT_MAGIC, BOOT_MAGIC_SIZE) != 0) {
		set_err(err, errlen,
			"not an Android boot image (missing ANDROID! magic)");
		return -1;
	}
	b.header_version = rd32(img + 40);
	if (b.header_version > 4) {
		set_err(err, errlen, "unsupported boot image header version %u",
			b.header_version);
		return -1;
	}

	if (b.header_version <= 2) {
		if (len < BOOT_HEADER_MIN_V0) {
			set_err(err, errlen, "truncated v%u boot header",
				b.header_version);
			return -1;
		}
		b.kernel_size = rd32(img + 8);
		b.ramdisk_size = rd32(img + 16);
		b.second_size = rd32(img + 24);
		b.page_size = rd32(img + 36);
		if (b.page_size < 2048 || b.page_size > (1U << 20) ||
		    (b.page_size & (b.page_size - 1)) != 0) {
			set_err(err, errlen, "invalid boot image page size %u",
				b.page_size);
			return -1;
		}
		if ((uint64_t)b.page_size < BOOT_HEADER_MIN_V0) {
			set_err(err, errlen,
				"page size %u is smaller than the boot header",
				b.page_size);
			return -1;
		}
		/* The first page holds the header (including v1/v2 DTBO/DTB
		 * fields) and must exist in the file. */
		if (len < b.page_size) {
			set_err(err, errlen,
				"boot image is smaller than one header page");
			return -1;
		}
		if (b.header_version >= 1) {
			b.recovery_dtbo_size = rd32(img + 1632);
			b.recovery_dtbo_file_offset = rd64(img + 1636);
		}
		if (b.header_version == 2)
			b.dtb_size = rd32(img + 1648);

		kernel_pages = align_up(b.kernel_size, b.page_size);
		ramdisk_pages = align_up(b.ramdisk_size, b.page_size);
		second_pages = align_up(b.second_size, b.page_size);
		b.kernel_offset = b.page_size;
		b.ramdisk_offset = b.kernel_offset + kernel_pages;
		b.second_offset = b.ramdisk_offset + ramdisk_pages;
		off = b.second_offset + second_pages;
		if (b.header_version >= 1) {
			uint64_t computed = off;
			uint64_t stored = b.recovery_dtbo_file_offset;

			if (b.recovery_dtbo_size > 0) {
				if (stored >= computed &&
				    stored % b.page_size == 0 &&
				    range_ok(stored, b.recovery_dtbo_size, len))
					b.recovery_dtbo_file_offset = stored;
				else
					b.recovery_dtbo_file_offset = computed;
				off = b.recovery_dtbo_file_offset +
				      align_up(b.recovery_dtbo_size,
					       b.page_size);
			} else {
				b.recovery_dtbo_file_offset = 0;
				off = computed;
			}
		}
		if (b.header_version == 2) {
			b.dtb_offset = off;
		}
		if (!range_ok(b.kernel_offset, b.kernel_size, len) ||
		    !range_ok(b.ramdisk_offset, b.ramdisk_size, len) ||
		    (b.second_size > 0 &&
		     !range_ok(b.second_offset, b.second_size, len)) ||
		    (b.header_version >= 1 && b.recovery_dtbo_size > 0 &&
		     !range_ok(b.recovery_dtbo_file_offset,
			       b.recovery_dtbo_size, len)) ||
		    (b.header_version == 2 && b.dtb_size > 0 &&
		     !range_ok(b.dtb_offset, b.dtb_size, len))) {
			set_err(err, errlen,
				"boot image sections extend past end of file");
			return -1;
		}
	} else {
		if (len < 4096) {
			set_err(err, errlen, "truncated v%u boot header",
				b.header_version);
			return -1;
		}
		if (rd32(img + 20) != 0 && rd32(img + 20) < BOOT_HEADER_MIN_V3) {
			set_err(err, errlen, "invalid v%u header size %u",
				b.header_version, rd32(img + 20));
			return -1;
		}
		b.page_size = 4096;
		b.kernel_size = rd32(img + 8);
		b.ramdisk_size = rd32(img + 12);
		if (b.header_version >= 4)
			b.signature_size = rd32(img + 1580);
		b.kernel_offset = 4096;
		b.ramdisk_offset = 4096 +
				   align_up(b.kernel_size, b.page_size);
		b.signature_offset = b.ramdisk_offset +
				     align_up(b.ramdisk_size, b.page_size);
		if (!range_ok(b.kernel_offset, b.kernel_size, len) ||
		    !range_ok(b.ramdisk_offset, b.ramdisk_size, len) ||
		    (b.signature_size > 0 &&
		     !range_ok(b.signature_offset, b.signature_size, len))) {
			set_err(err, errlen,
				"boot image sections extend past end of file");
			return -1;
		}
	}
	*info = b;
	return 0;
}

struct mem_sink {
	uint8_t *buf;
	size_t len;
	size_t cap;
};

static int mem_write(void *ctx, const void *data, size_t len)
{
	struct mem_sink *s = ctx;
	size_t ncap;
	uint8_t *n;

	if (len > SIZE_MAX - s->len)
		return -1;
	if (s->len + len > s->cap) {
		ncap = s->cap ? s->cap : 4096;
		while (ncap < s->len + len) {
			if (ncap > SIZE_MAX / 2) {
				ncap = s->len + len;
				break;
			}
			ncap *= 2;
		}
		n = realloc(s->buf, ncap);
		if (!n)
			return -1;
		s->buf = n;
		s->cap = ncap;
	}
	if (len)
		memcpy(s->buf + s->len, data, len);
	s->len += len;
	return 0;
}

static int write_zeros(nextsu_boot_write_fn write_fn, void *ctx, size_t n)
{
	static const uint8_t zeros[4096];

	while (n > 0) {
		size_t chunk = n > sizeof(zeros) ? sizeof(zeros) : n;

		if (write_fn(ctx, zeros, chunk) != 0)
			return -1;
		n -= chunk;
	}
	return 0;
}

static int write_padded(nextsu_boot_write_fn write_fn, void *ctx,
			const uint8_t *data, size_t len, uint32_t page_size)
{
	uint64_t padded = align_up(len, page_size);

	if (len && write_fn(ctx, data, len) != 0)
		return -1;
	if (padded > len && write_zeros(write_fn, ctx, (size_t)(padded - len)) != 0)
		return -1;
	return 0;
}

#define AVB_FOOTER_SIZE 64U

static uint64_t rd64be(const uint8_t *p)
{
	uint64_t v = 0;
	int i;

	for (i = 0; i < 8; i++)
		v = (v << 8) | p[i];
	return v;
}

static void wr64be(uint8_t *p, uint64_t v)
{
	int i;

	for (i = 7; i >= 0; i--, v >>= 8)
		p[i] = (uint8_t)v;
}

/*
 * Keep the output the same size as the input (the partition size).  If the
 * input ends with an AVB footer, move its vbmeta blob right after the new
 * content and point the footer at it.  The hash inside vbmeta is NOT
 * re-signed, so this only boots with verification disabled/unlocked.
 */
static int write_tail(nextsu_boot_write_fn write_fn, void *ctx,
		      const uint8_t *orig, size_t orig_len, uint64_t written,
		      char *err, size_t errlen)
{
	uint8_t footer[AVB_FOOTER_SIZE];
	uint64_t vb_off, vb_size;

	if (orig_len >= AVB_FOOTER_SIZE &&
	    memcmp(orig + orig_len - AVB_FOOTER_SIZE, "AVBf", 4) == 0) {
		memcpy(footer, orig + orig_len - AVB_FOOTER_SIZE, sizeof(footer));
		vb_off = rd64be(footer + 20);
		vb_size = rd64be(footer + 28);
		if (!range_ok(vb_off, vb_size, orig_len - AVB_FOOTER_SIZE)) {
			set_err(err, errlen, "invalid AVB footer");
			return -1;
		}
		if (written > orig_len - AVB_FOOTER_SIZE ||
		    vb_size > orig_len - AVB_FOOTER_SIZE - written) {
			set_err(err, errlen, "patched image does not fit in partition");
			return -1;
		}
		wr64be(footer + 12, written);
		wr64be(footer + 20, written);
		if (write_fn(ctx, orig + (size_t)vb_off, (size_t)vb_size) != 0 ||
		    write_zeros(write_fn, ctx, (size_t)(orig_len - AVB_FOOTER_SIZE -
							written - vb_size)) != 0 ||
		    write_fn(ctx, footer, sizeof(footer)) != 0)
			goto io_fail;
	} else if (written < orig_len) {
		if (write_zeros(write_fn, ctx, (size_t)(orig_len - written)) != 0)
			goto io_fail;
	}
	return 0;
io_fail:
	set_err(err, errlen, "failed writing image tail");
	return -1;
}

static void sha_update_section(struct nextsu_sha1_ctx *s,
			       const uint8_t *img, uint64_t off, uint32_t len)
{
	uint8_t sz[4];

	if (len)
		nextsu_sha1_update(s, img + (size_t)off, len);
	wr32(sz, len);
	nextsu_sha1_update(s, sz, sizeof(sz));
}

struct count_sink {
	nextsu_boot_write_fn fn;
	void *ctx;
	uint64_t n;
};

static int count_write(void *ctx, const void *data, size_t len)
{
	struct count_sink *c = ctx;

	c->n += len;
	return c->fn(c->ctx, data, len);
}

int nextsu_boot_repack_stream(const uint8_t *orig, size_t orig_len,
			      const struct nextsu_boot_info *info,
			      const uint8_t *new_ramdisk,
			      size_t new_ramdisk_len,
			      nextsu_boot_write_fn write_fn, void *ctx,
			      int *signature_stripped,
			      char *err, size_t errlen)
{
	uint8_t *hdr;
	uint32_t v = info->header_version;
	uint32_t page = info->page_size;
	uint32_t ramdisk32;
	uint64_t ramdisk_pages;
	uint64_t new_dtbo_offset = 0;
	int stripped = 0;
	struct count_sink count = { write_fn, ctx, 0 };

	write_fn = count_write;
	ctx = &count;

	if (new_ramdisk_len > UINT32_MAX) {
		set_err(err, errlen, "new ramdisk is too large");
		return -1;
	}
	ramdisk32 = (uint32_t)new_ramdisk_len;
	if (v <= 2 && orig_len < BOOT_HEADER_MIN_V0) {
		set_err(err, errlen, "original header is truncated");
		return -1;
	}
	if (v >= 3 && orig_len < BOOT_HEADER_V4_SIZE) {
		set_err(err, errlen, "original header is truncated");
		return -1;
	}
	hdr = malloc(page);
	if (!hdr) {
		set_err(err, errlen, "out of memory");
		return -1;
	}
	memcpy(hdr, orig, page);

	if (v <= 2) {
		uint64_t kernel_pages = align_up(info->kernel_size, page);
		uint64_t second_pages = align_up(info->second_size, page);

		wr32(hdr + 16, ramdisk32);
		ramdisk_pages = align_up(ramdisk32, page);
		if (v >= 1) {
			new_dtbo_offset = (uint64_t)page *
				(1 + kernel_pages / page + ramdisk_pages / page +
				 second_pages / page);
			if (info->recovery_dtbo_size > 0) {
				wr64(hdr + 1636, new_dtbo_offset);
			} else {
				wr64(hdr + 1636, 0);
			}
		}
		{
			struct nextsu_sha1_ctx sha;
			uint8_t digest[NEXTSU_SHA1_DIGEST_SIZE];
			uint8_t id[32];

			nextsu_sha1_init(&sha);
			sha_update_section(&sha, orig, info->kernel_offset,
					   info->kernel_size);
			if (ramdisk32)
				nextsu_sha1_update(&sha, new_ramdisk,
						   ramdisk32);
			{
				uint8_t rsz[4];

				wr32(rsz, ramdisk32);
				nextsu_sha1_update(&sha, rsz, sizeof(rsz));
			}
			sha_update_section(&sha, orig, info->second_offset,
					   info->second_size);
			if (v >= 1)
				sha_update_section(&sha, orig,
					info->recovery_dtbo_file_offset,
					info->recovery_dtbo_size);
			if (v >= 2)
				sha_update_section(&sha, orig,
					info->dtb_offset, info->dtb_size);
			nextsu_sha1_final(&sha, digest);
			memset(id, 0, sizeof(id));
			memcpy(id, digest, sizeof(digest));
			memcpy(hdr + 576, id, sizeof(id));
		}
	} else {
		wr32(hdr + 12, ramdisk32);
		if (v >= 4) {
			wr32(hdr + 1580, 0);
			if (info->signature_size > 0)
				stripped = 1;
		}
	}

	if (write_fn(ctx, hdr, page) != 0)
		goto io_fail;
	if (write_padded(write_fn, ctx, orig + info->kernel_offset,
			 info->kernel_size, page) != 0)
		goto io_fail;
	if (write_padded(write_fn, ctx, new_ramdisk, new_ramdisk_len, page) != 0)
		goto io_fail;
	if (v <= 2) {
		if (info->second_size > 0 &&
		    write_padded(write_fn, ctx, orig + info->second_offset,
				 info->second_size, page) != 0)
			goto io_fail;
		if (v >= 1 && info->recovery_dtbo_size > 0 &&
		    write_padded(write_fn, ctx,
				 orig + (size_t)info->recovery_dtbo_file_offset,
				 info->recovery_dtbo_size, page) != 0)
			goto io_fail;
		if (v == 2 && info->dtb_size > 0 &&
		    write_padded(write_fn, ctx, orig + (size_t)info->dtb_offset,
				 info->dtb_size, page) != 0)
			goto io_fail;
	}
	/* v4 signature is intentionally not written: it is invalidated by the
	 * ramdisk change and must be regenerated by the image signer. */

	free(hdr);
	if (write_tail(write_fn, ctx, orig, orig_len, count.n, err, errlen) != 0)
		return -1;
	if (signature_stripped)
		*signature_stripped = stripped;
	return 0;
io_fail:
	free(hdr);
	set_err(err, errlen, "failed writing repacked boot image");
	return -1;
}

int nextsu_boot_repack_memory(const uint8_t *orig, size_t orig_len,
			      const struct nextsu_boot_info *info,
			      const uint8_t *new_ramdisk,
			      size_t new_ramdisk_len,
			      uint8_t **out, size_t *out_len,
			      int *signature_stripped,
			      char *err, size_t errlen)
{
	struct mem_sink sink = {0};

	if (nextsu_boot_repack_stream(orig, orig_len, info, new_ramdisk,
				      new_ramdisk_len, mem_write, &sink,
				      signature_stripped, err, errlen) != 0) {
		free(sink.buf);
		return -1;
	}
	*out = sink.buf;
	*out_len = sink.len;
	return 0;
}

int nextsu_patch_read_file(const char *path, uint8_t **out, size_t *out_len,
			   size_t max_len, char *err, size_t errlen)
{
	FILE *f;
	uint8_t *buf = NULL;
	size_t len = 0, cap = 0;

	if (!path || !*path) {
		set_err(err, errlen, "empty file path");
		return -1;
	}
	f = fopen(path, "rb");
	if (!f) {
		set_err(err, errlen, "cannot open %s: %s", path,
			strerror(errno));
		return -1;
	}
	for (;;) {
		size_t got;
		uint8_t chunk[16384];

		got = fread(chunk, 1, sizeof(chunk), f);
		if (got) {
			size_t ncap;
			uint8_t *n;

			if (got > max_len - len) {
				set_err(err, errlen, "%s exceeds size limit",
					path);
				goto fail;
			}
			if (len + got > cap) {
				ncap = cap ? cap : 65536;
				while (ncap < len + got) {
					if (ncap > max_len / 2) {
						ncap = len + got;
						break;
					}
					ncap *= 2;
				}
				n = realloc(buf, ncap);
				if (!n) {
					set_err(err, errlen, "out of memory");
					goto fail;
				}
				buf = n;
				cap = ncap;
			}
			memcpy(buf + len, chunk, got);
			len += got;
		}
		if (got < sizeof(chunk)) {
			if (ferror(f)) {
				set_err(err, errlen, "error reading %s", path);
				goto fail;
			}
			break;
		}
	}
	fclose(f);
	if (!buf) {
		buf = malloc(1);
		if (!buf) {
			set_err(err, errlen, "out of memory");
			return -1;
		}
	}
	*out = buf;
	*out_len = len;
	return 0;
fail:
	fclose(f);
	free(buf);
	return -1;
}
