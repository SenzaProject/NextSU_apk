/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Ramdisk decompression/compression and newc/crc cpio manipulation.
 *
 * Everything here is implemented from the public cpio newc format and
 * Linux initramfs behavior; no code is shared with other root managers.
 */
#include "ramdisk.h"
#include "lz4.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define CPIO_MAGIC_NEWC "070701"
#define CPIO_MAGIC_CRC "070702"
#define CPIO_HEADER_LEN 110
#define CPIO_MAX_ENTRIES 100000U
#define CPIO_MAX_NAMESIZE 4096U
#define CPIO_MAX_FLAG 4096U

struct cpio_entry {
	char *name;
	size_t name_len;
	uint32_t ino;
	uint32_t mode;
	uint32_t uid;
	uint32_t gid;
	uint32_t nlink;
	uint32_t mtime;
	uint32_t filesize;
	uint32_t devmajor;
	uint32_t devminor;
	uint32_t rdevmajor;
	uint32_t rdevminor;
	uint32_t check;
	uint8_t *data;
};

struct cpio_archive {
	int crc;
	uint32_t count;
	struct cpio_entry *entries;
};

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

static int append_mem(uint8_t **buf, size_t *len, size_t *cap,
		      const void *data, size_t add)
{
	if (add > SIZE_MAX - *len)
		return -1;
	if (*len + add > *cap) {
		size_t ncap = *cap ? *cap : 4096;
		uint8_t *n;

		while (ncap < *len + add) {
			if (ncap > SIZE_MAX / 2) {
				ncap = *len + add;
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

static int gzip_decompress(const uint8_t *src, size_t src_len,
			   uint8_t **out, size_t *out_len, size_t max_out,
			   char *err, size_t errlen)
{
	z_stream zs;
	uint8_t *res = NULL;
	size_t len = 0, cap = 0;
	uint8_t chunk[16384];
	int rc;

	memset(&zs, 0, sizeof(zs));
	rc = inflateInit2(&zs, 16 + MAX_WBITS);
	if (rc != Z_OK) {
		set_err(err, errlen, "zlib inflate init failed");
		return -1;
	}
	zs.next_in = (Bytef *)src;
	zs.avail_in = (uInt)(src_len > UINT32_MAX ? UINT32_MAX : src_len);
	for (;;) {
		size_t produced;

		zs.next_out = chunk;
		zs.avail_out = sizeof(chunk);
		rc = inflate(&zs, Z_NO_FLUSH);
		produced = sizeof(chunk) - zs.avail_out;
		if (produced) {
			if (produced > max_out - len ||
			    append_mem(&res, &len, &cap, chunk, produced) != 0) {
				set_err(err, errlen,
					"decompressed data too large");
				inflateEnd(&zs);
				free(res);
				return -1;
			}
		}
		if (rc == Z_STREAM_END)
			break;
		if (rc != Z_OK) {
			set_err(err, errlen, "invalid gzip stream (%s)",
				zs.msg ? zs.msg : "zlib error");
			inflateEnd(&zs);
			free(res);
			return -1;
		}
		if (zs.avail_in == 0 && produced == 0) {
			set_err(err, errlen, "truncated gzip stream");
			inflateEnd(&zs);
			free(res);
			return -1;
		}
	}
	inflateEnd(&zs);
	*out = res ? res : calloc(1, 1);
	if (!*out) {
		set_err(err, errlen, "out of memory");
		return -1;
	}
	*out_len = len;
	return 0;
}

static int gzip_compress(const uint8_t *src, size_t src_len,
			 uint8_t **out, size_t *out_len,
			 char *err, size_t errlen)
{
	z_stream zs;
	uint8_t *res = NULL;
	size_t len = 0, cap = 0;
	uint8_t chunk[16384];
	int rc;

	memset(&zs, 0, sizeof(zs));
	rc = deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED,
			  16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
	if (rc != Z_OK) {
		set_err(err, errlen, "zlib deflate init failed");
		return -1;
	}
	{
		gz_header hdr;

		memset(&hdr, 0, sizeof(hdr));
		hdr.time = 0;
		hdr.os = 3; /* Unix, deterministic header */
		deflateSetHeader(&zs, &hdr);
	}
	zs.next_in = (Bytef *)src;
	zs.avail_in = (uInt)(src_len > UINT32_MAX ? UINT32_MAX : src_len);
	{
		size_t fed = zs.avail_in;

		do {
			size_t produced;
			int flush = (fed == src_len) ? Z_FINISH : Z_NO_FLUSH;

			/* Keep feeding if input exceeds uInt or not all sent. */
			if (zs.avail_in == 0 && fed < src_len) {
				size_t more = src_len - fed;

				if (more > UINT32_MAX)
					more = UINT32_MAX;
				zs.next_in = (Bytef *)(src + fed);
				zs.avail_in = (uInt)more;
				fed += more;
				flush = (fed == src_len) ? Z_FINISH : Z_NO_FLUSH;
			}
			zs.next_out = chunk;
			zs.avail_out = sizeof(chunk);
			rc = deflate(&zs, flush);
			produced = sizeof(chunk) - zs.avail_out;
			if (produced &&
			    append_mem(&res, &len, &cap, chunk, produced) != 0) {
				set_err(err, errlen, "out of memory");
				deflateEnd(&zs);
				free(res);
				return -1;
			}
			if (rc == Z_STREAM_END)
				break;
			if (rc != Z_OK) {
				set_err(err, errlen, "gzip compression failed");
				deflateEnd(&zs);
				free(res);
				return -1;
			}
			if (zs.avail_in == 0 && fed == src_len &&
			    produced == 0) {
				set_err(err, errlen, "gzip compression stalled");
				deflateEnd(&zs);
				free(res);
				return -1;
			}
		} while (1);
	}
	deflateEnd(&zs);
	*out = res ? res : calloc(1, 1);
	if (!*out) {
		set_err(err, errlen, "out of memory");
		return -1;
	}
	*out_len = len;
	return 0;
}

static int has_magic(const uint8_t *src, size_t len, const uint8_t *magic,
		     size_t magic_len)
{
	return len >= magic_len && memcmp(src, magic, magic_len) == 0;
}

static int is_lz4_legacy(const uint8_t *src, size_t len)
{
	return len >= 4 && src[0] == 0x02 && src[1] == 0x21 &&
	       src[2] == 0x4c && src[3] == 0x18;
}

static int is_cpio(const uint8_t *src, size_t len)
{
	return len >= 6 &&
	       (memcmp(src, CPIO_MAGIC_NEWC, 6) == 0 ||
		memcmp(src, CPIO_MAGIC_CRC, 6) == 0);
}

int nextsu_decompress_blob(const uint8_t *src, size_t src_len,
			   uint8_t **out, size_t *out_len,
			   char *format, size_t format_len,
			   char *err, size_t errlen)
{
	*out = NULL;
	*out_len = 0;
	if (format && format_len)
		format[0] = '\0';

	if (is_lz4_legacy(src, src_len)) {
		if (nextsu_lz4_legacy_decompress(src, src_len, out, out_len,
						 NEXTSU_RAMDISK_MAX_OUT,
						 err, errlen) != 0)
			return -1;
		if (format && format_len)
			snprintf(format, format_len, "lz4_legacy");
		return 0;
	}
	if (has_magic(src, src_len, (const uint8_t *)"\x1f\x8b", 2)) {
		if (gzip_decompress(src, src_len, out, out_len,
				    NEXTSU_RAMDISK_MAX_OUT, err, errlen) != 0)
			return -1;
		if (format && format_len)
			snprintf(format, format_len, "gzip");
		return 0;
	}
	if (has_magic(src, src_len,
		      (const uint8_t *)"\x28\xb5\x2f\xfd", 4)) {
		set_err(err, errlen,
			"zstd-compressed images are not supported");
		return -1;
	}
	if (has_magic(src, src_len,
		      (const uint8_t *)"\xfd\x37\x7a\x58\x5a\x00", 6)) {
		set_err(err, errlen, "xz-compressed images are not supported");
		return -1;
	}
	if (has_magic(src, src_len,
		      (const uint8_t *)"\x04\x22\x4d\x18", 4)) {
		set_err(err, errlen,
			"standard LZ4 frame images are not supported (legacy LZ4 is required by Linux initramfs)");
		return -1;
	}
	if (is_cpio(src, src_len)) {
		uint8_t *copy = malloc(src_len);

		if (!copy) {
			set_err(err, errlen, "out of memory");
			return -1;
		}
		memcpy(copy, src, src_len);
		*out = copy;
		*out_len = src_len;
		if (format && format_len)
			snprintf(format, format_len, "none");
		return 0;
	}
	/* Raw kernel images and other uncompressed blobs. */
	{
		uint8_t *copy = malloc(src_len ? src_len : 1);

		if (!copy) {
			set_err(err, errlen, "out of memory");
			return -1;
		}
		if (src_len)
			memcpy(copy, src, src_len);
		*out = copy;
		*out_len = src_len;
		if (format && format_len)
			snprintf(format, format_len, "raw");
		return 0;
	}
}

int nextsu_ramdisk_unpack(const uint8_t *src, size_t src_len,
			  uint8_t **cpio_out, size_t *cpio_len,
			  char *format_out, size_t format_out_len,
			  char *err, size_t errlen)
{
	char fmt[16] = {0};
	uint8_t *out = NULL;
	size_t out_len = 0;
	int is_gzip = has_magic(src, src_len, (const uint8_t *)"\x1f\x8b", 2);
	int is_lz4 = is_lz4_legacy(src, src_len);
	int is_raw_cpio = is_cpio(src, src_len);

	if (!is_gzip && !is_lz4 && !is_raw_cpio) {
		if (has_magic(src, src_len,
			      (const uint8_t *)"\x28\xb5\x2f\xfd", 4))
			set_err(err, errlen,
				"zstd-compressed ramdisk is not supported");
		else if (has_magic(src, src_len,
				   (const uint8_t *)"\xfd\x37\x7a\x58\x5a\x00",
				   6))
			set_err(err, errlen,
				"xz-compressed ramdisk is not supported");
		else if (has_magic(src, src_len,
				   (const uint8_t *)"\x04\x22\x4d\x18", 4))
			set_err(err, errlen,
				"standard LZ4 frame ramdisk is not supported; Linux initramfs expects legacy LZ4");
		else
			set_err(err, errlen,
				"unrecognized ramdisk compression/format");
		return -1;
	}

	if (is_lz4) {
		if (nextsu_lz4_legacy_decompress(src, src_len, &out, &out_len,
						 NEXTSU_RAMDISK_MAX_OUT,
						 err, errlen) != 0)
			return -1;
		snprintf(fmt, sizeof(fmt), "lz4_legacy");
	} else if (is_gzip) {
		if (gzip_decompress(src, src_len, &out, &out_len,
				    NEXTSU_RAMDISK_MAX_OUT, err, errlen) != 0)
			return -1;
		snprintf(fmt, sizeof(fmt), "gzip");
	} else {
		out = malloc(src_len);
		if (!out) {
			set_err(err, errlen, "out of memory");
			return -1;
		}
		memcpy(out, src, src_len);
		out_len = src_len;
		snprintf(fmt, sizeof(fmt), "none");
	}
	if (!is_cpio(out, out_len)) {
		set_err(err, errlen,
			"ramdisk decompressed but is not a newc/crc cpio archive");
		free(out);
		return -1;
	}
	*cpio_out = out;
	*cpio_len = out_len;
	if (format_out && format_out_len)
		snprintf(format_out, format_out_len, "%s", fmt);
	return 0;
}

int nextsu_ramdisk_pack(const uint8_t *cpio, size_t cpio_len,
			const char *format,
			uint8_t **out, size_t *out_len,
			char *err, size_t errlen)
{
	if (strcmp(format, "gzip") == 0)
		return gzip_compress(cpio, cpio_len, out, out_len, err, errlen);
	if (strcmp(format, "lz4_legacy") == 0)
		return nextsu_lz4_legacy_compress(cpio, cpio_len, out, out_len,
						  err, errlen);
	if (strcmp(format, "none") == 0) {
		uint8_t *copy = malloc(cpio_len ? cpio_len : 1);

		if (!copy) {
			set_err(err, errlen, "out of memory");
			return -1;
		}
		if (cpio_len)
			memcpy(copy, cpio, cpio_len);
		*out = copy;
		*out_len = cpio_len;
		return 0;
	}
	set_err(err, errlen, "unsupported ramdisk format: %s", format);
	return -1;
}

/* ------------------------------------------------------------------ */
/* cpio newc/crc parser and writer                                     */
/* ------------------------------------------------------------------ */

static uint32_t align4_u32(uint32_t v)
{
	return (v + 3U) & ~3U;
}

static size_t align4_sz(size_t v)
{
	return (v + 3U) & ~(size_t)3U;
}

static int parse_hex8(const uint8_t *p, uint32_t *out)
{
	uint32_t v = 0;
	int i;

	for (i = 0; i < 8; i++) {
		uint8_t c = p[i];

		v <<= 4;
		if (c >= '0' && c <= '9')
			v |= (uint32_t)(c - '0');
		else if (c >= 'a' && c <= 'f')
			v |= (uint32_t)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F')
			v |= (uint32_t)(c - 'A' + 10);
		else
			return -1;
	}
	*out = v;
	return 0;
}

static void free_archive(struct cpio_archive *a)
{
	uint32_t i;

	if (!a)
		return;
	for (i = 0; i < a->count; i++) {
		free(a->entries[i].name);
		free(a->entries[i].data);
	}
	free(a->entries);
	memset(a, 0, sizeof(*a));
}

static int parse_cpio(const uint8_t *cpio, size_t len,
		      struct cpio_archive *ar, char *err, size_t errlen)
{
	size_t pos = 0;
	uint32_t max_ino = 0;

	memset(ar, 0, sizeof(*ar));
	if (len < CPIO_HEADER_LEN || !is_cpio(cpio, len)) {
		set_err(err, errlen, "missing cpio newc header");
		return -1;
	}
	ar->crc = memcmp(cpio, CPIO_MAGIC_CRC, 6) == 0;
	while (pos + CPIO_HEADER_LEN <= len) {
		const uint8_t *h = cpio + pos;
		uint32_t fields[13];
		uint32_t name_len, body_len;
		size_t name_off, data_off, next;
		const char *name;
		struct cpio_entry *e;
		uint32_t i;

		for (i = 0; i < 13; i++) {
			if (parse_hex8(h + 6 + i * 8, &fields[i]) != 0) {
				set_err(err, errlen,
					"invalid cpio hex field");
				goto fail;
			}
		}
		/* fields: ino mode uid gid nlink mtime filesize devmajor
		 * devminor rdevmajor rdevminor namesize check */
		name_len = fields[11];
		body_len = fields[6];
		if (name_len == 0 || name_len > CPIO_MAX_NAMESIZE) {
			set_err(err, errlen, "invalid cpio name length");
			goto fail;
		}
		if (name_len > len - pos - CPIO_HEADER_LEN) {
			set_err(err, errlen, "truncated cpio name");
			goto fail;
		}
		name_off = pos + CPIO_HEADER_LEN;
		name = (const char *)(cpio + name_off);
		if (name[name_len - 1] != '\0') {
			set_err(err, errlen, "cpio name is not NUL terminated");
			goto fail;
		}
		for (i = 0; i + 1 < name_len; i++) {
			if (name[i] == '\0') {
				set_err(err, errlen,
					"cpio name contains embedded NUL");
				goto fail;
			}
		}
		{
			/* Kernel N_ALIGN(namesize) == align to 4 of
			 * CPIO_HEADER_LEN + namesize. */
			size_t name_area = align4_sz(CPIO_HEADER_LEN +
						     name_len) -
					    CPIO_HEADER_LEN;

			if (name_area < name_len ||
			    name_area > len - name_off) {
				set_err(err, errlen,
					"truncated cpio name padding");
				goto fail;
			}
			data_off = name_off + name_area;
		}
		if (body_len > len - data_off) {
			set_err(err, errlen, "truncated cpio file data");
			goto fail;
		}
		(void)align4_u32;
		next = align4_sz(data_off + body_len);

		if (name_len == 11 &&
		    memcmp(name, "TRAILER!!!", 10) == 0) {
			if (body_len != 0) {
				set_err(err, errlen,
					"cpio trailer has non-zero size");
				goto fail;
			}
			/* Accept trailing zero padding after the trailer. */
			while (next < len) {
				if (cpio[next] != 0) {
					set_err(err, errlen,
						"trailing data after cpio trailer");
					goto fail;
				}
				next++;
			}
			pos = next;
			break;
		}

		if (ar->count >= CPIO_MAX_ENTRIES) {
			set_err(err, errlen, "too many cpio entries");
			goto fail;
		}
		{
			struct cpio_entry *n = realloc(ar->entries,
				(size_t)(ar->count + 1) * sizeof(*n));

			if (!n) {
				set_err(err, errlen, "out of memory");
				goto fail;
			}
			ar->entries = n;
		}
		e = &ar->entries[ar->count++];
		memset(e, 0, sizeof(*e));
		e->name = malloc(name_len);
		if (!e->name) {
			set_err(err, errlen, "out of memory");
			goto fail;
		}
		memcpy(e->name, name, name_len);
		e->name_len = name_len - 1;
		e->ino = fields[0];
		e->mode = fields[1];
		e->uid = fields[2];
		e->gid = fields[3];
		e->nlink = fields[4];
		e->mtime = fields[5];
		e->filesize = body_len;
		e->devmajor = fields[7];
		e->devminor = fields[8];
		e->rdevmajor = fields[9];
		e->rdevminor = fields[10];
		e->check = fields[12];
		if (e->ino > max_ino)
			max_ino = e->ino;
		if (body_len) {
			e->data = malloc(body_len);
			if (!e->data) {
				set_err(err, errlen, "out of memory");
				goto fail;
			}
			memcpy(e->data, cpio + data_off, body_len);
		}
		pos = next;
	}
	(void)max_ino;
	if (ar->count == 0 && pos == 0) {
		set_err(err, errlen, "cpio archive has no entries");
		goto fail;
	}
	return 0;
fail:
	free_archive(ar);
	return -1;
}

static int name_is(const struct cpio_entry *e, const char *want)
{
	const char *p = e->name;
	size_t n = e->name_len;
	size_t wlen = strlen(want);

	while (n >= 2 && p[0] == '.' && p[1] == '/') {
		p += 2;
		n -= 2;
	}
	while (n > 0 && p[0] == '/') {
		p++;
		n--;
	}
	while (n > 0 && p[n - 1] == '/')
		n--;
	return n == wlen && memcmp(p, want, wlen) == 0;
}

static int find_entry(struct cpio_archive *ar, const char *name)
{
	uint32_t i;

	for (i = 0; i < ar->count; i++) {
		if (name_is(&ar->entries[i], name))
			return (int)i;
	}
	return -1;
}

int nextsu_cpio_inspect(const uint8_t *cpio, size_t cpio_len,
			struct nextsu_ramdisk_info *info,
			char *err, size_t errlen)
{
	struct cpio_archive ar;

	if (parse_cpio(cpio, cpio_len, &ar, err, errlen) != 0)
		return -1;
	memset(info, 0, sizeof(*info));
	info->entries = ar.count;
	info->has_init = find_entry(&ar, "init") >= 0;
	info->already_patched = find_entry(&ar, "init.nextsu.orig") >= 0 ||
				find_entry(&ar, "nextsu/nextsu.ko") >= 0;
	free_archive(&ar);
	return 0;
}

static uint32_t next_ino(struct cpio_archive *ar)
{
	uint32_t max_ino = 0;
	uint32_t i;

	for (i = 0; i < ar->count; i++) {
		if (ar->entries[i].ino > max_ino)
			max_ino = ar->entries[i].ino;
	}
	return max_ino + 1;
}

static struct cpio_entry *append_entry(struct cpio_archive *ar)
{
	struct cpio_entry *n;

	if (ar->count >= CPIO_MAX_ENTRIES)
		return NULL;
	n = realloc(ar->entries, (size_t)(ar->count + 1) * sizeof(*n));
	if (!n)
		return NULL;
	ar->entries = n;
	memset(&ar->entries[ar->count], 0, sizeof(*n));
	return &ar->entries[ar->count++];
}

static int set_entry_data(struct cpio_entry *e, const uint8_t *data,
			  size_t len)
{
	uint8_t *copy = NULL;

	if (len > UINT32_MAX)
		return -1;
	if (len) {
		copy = malloc(len);
		if (!copy)
			return -1;
		memcpy(copy, data, len);
	}
	free(e->data);
	e->data = copy;
	e->filesize = (uint32_t)len;
	e->nlink = 1;
	return 0;
}

static int set_entry_name(struct cpio_entry *e, const char *name)
{
	size_t len = strlen(name);
	char *copy = malloc(len + 1);

	if (!copy)
		return -1;
	memcpy(copy, name, len + 1);
	free(e->name);
	e->name = copy;
	e->name_len = len;
	return 0;
}

static int copy_entry(struct cpio_entry *dst, const struct cpio_entry *src)
{
	memset(dst, 0, sizeof(*dst));
	if (set_entry_name(dst, src->name) != 0)
		return -1;
	dst->ino = src->ino;
	dst->mode = src->mode;
	dst->uid = src->uid;
	dst->gid = src->gid;
	dst->nlink = src->nlink;
	dst->mtime = src->mtime;
	dst->devmajor = src->devmajor;
	dst->devminor = src->devminor;
	dst->rdevmajor = src->rdevmajor;
	dst->rdevminor = src->rdevminor;
	dst->check = src->check;
	if (src->filesize) {
		dst->data = malloc(src->filesize);
		if (!dst->data)
			return -1;
		memcpy(dst->data, src->data, src->filesize);
	}
	dst->filesize = src->filesize;
	return 0;
}

static int write_hex8(uint8_t *dst, uint32_t v)
{
	static const char hex[] = "0123456789abcdef";
	int i;

	for (i = 7; i >= 0; i--) {
		dst[i] = (uint8_t)hex[v & 0xf];
		v >>= 4;
	}
	return 0;
}

static int encode_cpio(struct cpio_archive *ar, uint8_t **out, size_t *out_len,
		       char *err, size_t errlen)
{
	uint8_t *buf = NULL;
	size_t len = 0, cap = 0;
	uint32_t i;

	for (i = 0; i <= ar->count; i++) {
		const struct cpio_entry *e = NULL;
		uint8_t hdr[CPIO_HEADER_LEN];
		uint32_t fields[13];
		uint32_t name_len, check = 0;
		size_t pad;

		if (i == ar->count) {
			static const char trailer[] = "TRAILER!!!";

			memset(hdr, 0, sizeof(hdr));
			memcpy(hdr, ar->crc ? CPIO_MAGIC_CRC : CPIO_MAGIC_NEWC,
			       6);
			write_hex8(hdr + 6 + 0 * 8, 0);
			write_hex8(hdr + 6 + 1 * 8, 0);
			write_hex8(hdr + 6 + 2 * 8, 0);
			write_hex8(hdr + 6 + 3 * 8, 0);
			write_hex8(hdr + 6 + 4 * 8, 1);
			write_hex8(hdr + 6 + 5 * 8, 0);
			write_hex8(hdr + 6 + 6 * 8, 0);
			write_hex8(hdr + 6 + 7 * 8, 0);
			write_hex8(hdr + 6 + 8 * 8, 0);
			write_hex8(hdr + 6 + 9 * 8, 0);
			write_hex8(hdr + 6 + 10 * 8, 0);
			write_hex8(hdr + 6 + 11 * 8, sizeof(trailer));
			write_hex8(hdr + 6 + 12 * 8, 0);
			if (append_mem(&buf, &len, &cap, hdr, sizeof(hdr)) != 0 ||
			    append_mem(&buf, &len, &cap, trailer,
				       sizeof(trailer)) != 0) {
				set_err(err, errlen, "out of memory");
				goto fail;
			}
			pad = (4 - (len & 3)) & 3;
			if (pad) {
				static const uint8_t zero[4];

				if (append_mem(&buf, &len, &cap, zero,
					       pad) != 0) {
					set_err(err, errlen, "out of memory");
					goto fail;
				}
			}
			break;
		}

		e = &ar->entries[i];
		if (e->filesize != 0 && !e->data) {
			set_err(err, errlen, "internal cpio entry error");
			goto fail;
		}
		name_len = (uint32_t)strlen(e->name) + 1;
		if (name_len == 0 || name_len > CPIO_MAX_NAMESIZE) {
			set_err(err, errlen, "cpio entry name too long");
			goto fail;
		}
		if (ar->crc) {
			uint32_t j;

			for (j = 0; j < e->filesize; j++)
				check += e->data[j];
		}
		fields[0] = e->ino;
		fields[1] = e->mode;
		fields[2] = e->uid;
		fields[3] = e->gid;
		fields[4] = e->nlink ? e->nlink : 1;
		fields[5] = e->mtime;
		fields[6] = e->filesize;
		fields[7] = e->devmajor;
		fields[8] = e->devminor;
		fields[9] = e->rdevmajor;
		fields[10] = e->rdevminor;
		fields[11] = name_len;
		fields[12] = ar->crc ? check : 0;
		memcpy(hdr, ar->crc ? CPIO_MAGIC_CRC : CPIO_MAGIC_NEWC, 6);
		for (int f = 0; f < 13; f++)
			write_hex8(hdr + 6 + f * 8, fields[f]);
		if (append_mem(&buf, &len, &cap, hdr, sizeof(hdr)) != 0 ||
		    append_mem(&buf, &len, &cap, e->name, name_len) != 0) {
			set_err(err, errlen, "out of memory");
			goto fail;
		}
		pad = (4 - ((CPIO_HEADER_LEN + name_len) & 3)) & 3;
		if (pad) {
			static const uint8_t zero[4];

			if (append_mem(&buf, &len, &cap, zero, pad) != 0) {
				set_err(err, errlen, "out of memory");
				goto fail;
			}
		}
		if (e->filesize) {
			if (append_mem(&buf, &len, &cap, e->data,
				       e->filesize) != 0) {
				set_err(err, errlen, "out of memory");
				goto fail;
			}
			pad = (4 - (e->filesize & 3)) & 3;
			if (pad) {
				static const uint8_t zero[4];

				if (append_mem(&buf, &len, &cap, zero,
					       pad) != 0) {
					set_err(err, errlen, "out of memory");
					goto fail;
				}
			}
		}
	}
	*out = buf;
	*out_len = len;
	return 0;
fail:
	free(buf);
	return -1;
}

int nextsu_ramdisk_inject(const uint8_t *cpio, size_t cpio_len,
			  const uint8_t *loader, size_t loader_len,
			  const uint8_t *module, size_t module_len,
			  uint8_t **out_cpio, size_t *out_cpio_len,
			  int *was_patched, uint32_t *entries_out,
			  char *err, size_t errlen)
{
	struct cpio_archive ar;
	int init_idx, orig_idx, mod_idx, dir_idx;
	int already;
	uint32_t ino_next;
	uint32_t entries_before;
	struct cpio_entry *dummy;

	memset(&ar, 0, sizeof(ar));
	if (loader_len == 0 || loader_len > UINT32_MAX ||
	    module_len == 0 || module_len > UINT32_MAX) {
		set_err(err, errlen, "invalid loader or module size");
		return -1;
	}
	if (parse_cpio(cpio, cpio_len, &ar, err, errlen) != 0)
		return -1;
	entries_before = ar.count;
	init_idx = find_entry(&ar, "init");
	orig_idx = find_entry(&ar, "init.nextsu.orig");
	mod_idx = find_entry(&ar, "nextsu/nextsu.ko");
	dir_idx = find_entry(&ar, "nextsu");
	already = orig_idx >= 0;

	if (init_idx < 0) {
		set_err(err, errlen, "ramdisk has no /init entry to wrap");
		goto fail;
	}
	if ((ar.entries[init_idx].mode & 0170000) != 0100000 ||
	    ar.entries[init_idx].filesize == 0) {
		set_err(err, errlen,
			"ramdisk /init is not a non-empty regular file");
		goto fail;
	}
	if (dir_idx >= 0 &&
	    (ar.entries[dir_idx].mode & 0170000) != 040000) {
		set_err(err, errlen,
			"ramdisk /nextsu exists but is not a directory");
		goto fail;
	}
	if (orig_idx >= 0 &&
	    (ar.entries[orig_idx].mode & 0170000) != 0100000) {
		set_err(err, errlen,
			"ramdisk /init.nextsu.orig is not a regular file");
		goto fail;
	}
	if (mod_idx >= 0 &&
	    (ar.entries[mod_idx].mode & 0170000) != 0100000) {
		set_err(err, errlen,
			"ramdisk /nextsu/nextsu.ko is not a regular file");
		goto fail;
	}

	ino_next = next_ino(&ar);

	if (!already) {
		/* Preserve the stock init at /init.nextsu.orig. */
		dummy = append_entry(&ar);
		if (!dummy) {
			set_err(err, errlen, "out of memory");
			goto fail;
		}
		if (copy_entry(dummy, &ar.entries[init_idx]) != 0) {
			set_err(err, errlen, "out of memory");
			goto fail;
		}
		if (set_entry_name(dummy, "init.nextsu.orig") != 0) {
			set_err(err, errlen, "out of memory");
			goto fail;
		}
		dummy->ino = ino_next++;
		dummy->nlink = 1;
		orig_idx = (int)(ar.count - 1);
	}

	/* Replace /init with the loader, keeping executable permissions. */
	{
		struct cpio_entry *init = &ar.entries[init_idx];

		if (set_entry_data(init, loader, loader_len) != 0) {
			set_err(err, errlen, "out of memory");
			goto fail;
		}
		init->mode = (init->mode & 0170000) | 0755;
		init->uid = 0;
		init->gid = 0;
		init->ino = ino_next++;
		init->nlink = 1;
	}

	if (dir_idx < 0) {
		struct cpio_entry *dir = append_entry(&ar);

		if (!dir) {
			set_err(err, errlen, "out of memory");
			goto fail;
		}
		if (set_entry_name(dir, "nextsu") != 0) {
			set_err(err, errlen, "out of memory");
			goto fail;
		}
		dir->ino = ino_next++;
		dir->mode = 0040755;
		dir->uid = 0;
		dir->gid = 0;
		dir->nlink = 2;
		dir->mtime = 0;
		dir->filesize = 0;
		dir_idx = (int)(ar.count - 1);
	}

	if (mod_idx < 0) {
		struct cpio_entry *mod = append_entry(&ar);

		if (!mod) {
			set_err(err, errlen, "out of memory");
			goto fail;
		}
		if (set_entry_name(mod, "nextsu/nextsu.ko") != 0) {
			set_err(err, errlen, "out of memory");
			goto fail;
		}
		mod->ino = ino_next++;
		mod_idx = (int)(ar.count - 1);
	}
	{
		struct cpio_entry *mod = &ar.entries[mod_idx];

		if (set_entry_data(mod, module, module_len) != 0) {
			set_err(err, errlen, "out of memory");
			goto fail;
		}
		mod->mode = 0100644;
		mod->uid = 0;
		mod->gid = 0;
		mod->mtime = 0;
		mod->nlink = 1;
		mod->check = 0;
		if (mod->ino == 0)
			mod->ino = ino_next++;
	}

	if (encode_cpio(&ar, out_cpio, out_cpio_len, err, errlen) != 0) {
		free_archive(&ar);
		return -1;
	}
	if (was_patched)
		*was_patched = already;
	if (entries_out)
		*entries_out = ar.count;
	(void)entries_before;
	free_archive(&ar);
	return 0;
fail:
	free_archive(&ar);
	return -1;
}
