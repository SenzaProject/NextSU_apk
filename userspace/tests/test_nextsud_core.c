/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

#include "nextsud.h"

static int failures;

#define CHECK(cond)                                                          \
	do {                                                                 \
		if (!(cond)) {                                               \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__,       \
				__LINE__, #cond);                            \
			failures++;                                          \
		}                                                            \
	} while (0)

#define CHECK_EQ_INT(actual, expected)                                       \
	do {                                                                 \
		long _a = (long)(actual);                                   \
		long _e = (long)(expected);                                  \
		if (_a != _e) {                                              \
			fprintf(stderr, "FAIL %s:%d: %s = %ld, expected %ld\n", \
				__FILE__, __LINE__, #actual, _a, _e);        \
			failures++;                                          \
		}                                                            \
	} while (0)

static void check_streq(const char *actual, const char *expected,
			const char *what, int line)
{
	if (!actual || strcmp(actual, expected) != 0) {
		fprintf(stderr, "FAIL %s:%d: %s = \"%s\", expected \"%s\"\n",
			__FILE__, line, what, actual ? actual : "(null)",
			expected);
		failures++;
	}
}

#define CHECK_STREQ(actual, expected) \
	check_streq((actual), (expected), #actual, __LINE__)

static void wr16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

/* ------------------------------------------------------------------ */
/* Small in-memory ZIP writer                                           */
/* ------------------------------------------------------------------ */

struct zip_entry {
	const char *name;
	const void *data;
	size_t len;
	uint16_t method;
	uint16_t flags;
	uint32_t extattr;
	int two_byte_extattr; /* 1 => DOS/DOS, 0 => Unix */
	int raw;              /* do not deflate even when method == 8 */
	long usize_override;  /* -1 => real size */
};

struct out_buf {
	uint8_t *p;
	size_t len;
	size_t cap;
	int oom;
};

static void ob_reserve(struct out_buf *b, size_t extra)
{
	if (b->oom)
		return;
	if (b->len + extra <= b->cap)
		return;
	size_t ncap = b->cap ? b->cap : 256;
	while (ncap < b->len + extra)
		ncap *= 2;
	uint8_t *np = realloc(b->p, ncap);
	if (!np) {
		b->oom = 1;
		return;
	}
	b->p = np;
	b->cap = ncap;
}

static void ob_append(struct out_buf *b, const void *data, size_t len)
{
	ob_reserve(b, len);
	if (b->oom)
		return;
	memcpy(b->p + b->len, data, len);
	b->len += len;
}

static void ob_u16(struct out_buf *b, uint16_t v)
{
	uint8_t t[2];
	wr16(t, v);
	ob_append(b, t, sizeof(t));
}

static void ob_u32(struct out_buf *b, uint32_t v)
{
	uint8_t t[4];
	wr32(t, v);
	ob_append(b, t, sizeof(t));
}

struct built_entry {
	uint8_t *comp;
	size_t comp_len;
	uint32_t crc;
	uint32_t usize;
	uint32_t lho;
};

static uint8_t *deflate_raw(const void *data, size_t len, size_t *out_len)
{
	z_stream zs;
	uLong bound = deflateBound(NULL, (uLong)len);
	uint8_t *out;
	int zr;

	memset(&zs, 0, sizeof(zs));
	if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS,
			 8, Z_DEFAULT_STRATEGY) != Z_OK)
		return NULL;
	out = malloc(bound ? bound : 1);
	if (!out) {
		deflateEnd(&zs);
		return NULL;
	}
	zs.next_in = (Bytef *)data;
	zs.avail_in = (uInt)len;
	zs.next_out = out;
	zs.avail_out = (uInt)bound;
	zr = deflate(&zs, Z_FINISH);
	if (zr != Z_STREAM_END) {
		free(out);
		deflateEnd(&zs);
		return NULL;
	}
	*out_len = zs.total_out;
	deflateEnd(&zs);
	return out;
}

/*
 * Build a ZIP archive in memory.  Returns 0 on success and stores malloc'd
 * bytes in *out / *out_len.
 */
static int build_zip(const struct zip_entry *entries, size_t n,
		     uint8_t **out, size_t *out_len)
{
	struct out_buf b = {0};
	struct built_entry *built = calloc(n ? n : 1, sizeof(*built));
	uint8_t *final = NULL;

	if (!built)
		return -ENOMEM;
	for (size_t i = 0; i < n; i++) {
		const struct zip_entry *e = &entries[i];
		size_t csize;
		uint32_t crc = (uint32_t)crc32(0L, Z_NULL, 0);
		crc = (uint32_t)crc32(crc, e->data, (uInt)e->len);
		built[i].crc = crc;
		built[i].usize = (uint32_t)e->len;
		if (e->method == 8 && !e->raw) {
			built[i].comp = deflate_raw(e->data, e->len, &csize);
			if (!built[i].comp) {
				free(built);
				free(b.p);
				return -ENOMEM;
			}
			built[i].comp_len = csize;
		} else {
			built[i].comp = malloc(e->len ? e->len : 1);
			if (!built[i].comp) {
				free(built);
				free(b.p);
				return -ENOMEM;
			}
			memcpy(built[i].comp, e->data, e->len);
			built[i].comp_len = e->len;
		}
	}
	for (size_t i = 0; i < n; i++) {
		const struct zip_entry *e = &entries[i];
		uint16_t nlen = (uint16_t)strlen(e->name);
		uint32_t csize = (uint32_t)built[i].comp_len;
		uint32_t usize = e->usize_override >= 0 ?
			(uint32_t)e->usize_override : built[i].usize;
		built[i].lho = (uint32_t)b.len;
		ob_u32(&b, 0x04034b50u);
		ob_u16(&b, 20);
		ob_u16(&b, e->flags);
		ob_u16(&b, e->method);
		ob_u16(&b, 0);
		ob_u16(&b, 0);
		ob_u32(&b, built[i].crc);
		ob_u32(&b, csize);
		ob_u32(&b, usize);
		ob_u16(&b, nlen);
		ob_u16(&b, 0);
		ob_append(&b, e->name, nlen);
		ob_append(&b, built[i].comp, built[i].comp_len);
	}
	uint32_t cd_off = (uint32_t)b.len;
	for (size_t i = 0; i < n; i++) {
		const struct zip_entry *e = &entries[i];
		uint16_t nlen = (uint16_t)strlen(e->name);
		uint32_t csize = (uint32_t)built[i].comp_len;
		uint32_t usize = e->usize_override >= 0 ?
			(uint32_t)e->usize_override : built[i].usize;
		uint32_t ext = e->extattr;
		uint16_t made = e->two_byte_extattr ? 20 : (uint16_t)((3 << 8) | 20);

		ob_u32(&b, 0x02014b50u);
		ob_u16(&b, made);
		ob_u16(&b, 20);
		ob_u16(&b, e->flags);
		ob_u16(&b, e->method);
		ob_u16(&b, 0);
		ob_u16(&b, 0);
		ob_u32(&b, built[i].crc);
		ob_u32(&b, csize);
		ob_u32(&b, usize);
		ob_u16(&b, nlen);
		ob_u16(&b, 0);
		ob_u16(&b, 0);
		ob_u16(&b, 0);
		ob_u16(&b, 0);
		ob_u32(&b, ext);
		ob_u32(&b, built[i].lho);
		ob_append(&b, e->name, nlen);
	}
	uint32_t cd_size = (uint32_t)b.len - cd_off;
	ob_u32(&b, 0x06054b50u);
	ob_u16(&b, 0);
	ob_u16(&b, 0);
	ob_u16(&b, (uint16_t)n);
	ob_u16(&b, (uint16_t)n);
	ob_u32(&b, cd_size);
	ob_u32(&b, cd_off);
	ob_u16(&b, 0);

	for (size_t i = 0; i < n; i++)
		free(built[i].comp);
	free(built);
	if (b.oom) {
		free(b.p);
		return -ENOMEM;
	}
	final = b.p;
	*out = final;
	*out_len = b.len;
	return 0;
}

static int write_file_raw(const char *path, const void *data, size_t len)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return -errno;
	int ret = nextsu_write_all(fd, data, len);
	if (close(fd) < 0 && !ret)
		ret = -errno;
	return ret;
}

static int write_zip_file(const char *path, const struct zip_entry *entries,
			  size_t n)
{
	uint8_t *data = NULL;
	size_t len = 0;
	int ret;

	ret = build_zip(entries, n, &data, &len);
	if (ret)
		return ret;
	ret = write_file_raw(path, data, len);
	free(data);
	return ret;
}

/* ------------------------------------------------------------------ */
/* Module id validation and JSON escaping                              */
/* ------------------------------------------------------------------ */

static void test_validate_module_id(void)
{
	char long63[64], long64[65];

	memset(long63, 'a', 63);
	long63[63] = '\0';
	memset(long64, 'a', 64);
	long64[64] = '\0';

	CHECK(nextsu_validate_module_id("a"));
	CHECK(nextsu_validate_module_id("A1_.-Z"));
	CHECK(nextsu_validate_module_id(long63));
	CHECK(!nextsu_validate_module_id(NULL));
	CHECK(!nextsu_validate_module_id(""));
	CHECK(!nextsu_validate_module_id("."));
	CHECK(!nextsu_validate_module_id(".."));
	CHECK(!nextsu_validate_module_id("../x"));
	CHECK(!nextsu_validate_module_id("a/b"));
	CHECK(!nextsu_validate_module_id("a b"));
	CHECK(!nextsu_validate_module_id("-abc"));
	CHECK(!nextsu_validate_module_id("_abc"));
	CHECK(!nextsu_validate_module_id(".abc"));
	CHECK(!nextsu_validate_module_id("abc\n"));
	CHECK(!nextsu_validate_module_id("abc$"));
	CHECK(!nextsu_validate_module_id(long64));
}

static void test_json_escape(void)
{
	char *s;

	s = nextsu_json_escape("plain text 123 /[]{}");
	CHECK(s != NULL);
	CHECK_STREQ(s, "plain text 123 /[]{}");
	free(s);

	s = nextsu_json_escape("a\"b\\c\nd\re\tf\x01\x1f");
	CHECK(s != NULL);
	CHECK_STREQ(s, "a\\\"b\\\\c\\nd\\re\\tf\\u0001\\u001f");
	free(s);

	s = nextsu_json_escape(NULL);
	CHECK(s != NULL);
	CHECK_STREQ(s, "");
	free(s);

	/* Bytes >= 0x20 (including UTF-8 sequences) pass through. */
	s = nextsu_json_escape("caf\xc3\xa9");
	CHECK(s != NULL);
	CHECK_STREQ(s, "caf\xc3\xa9");
	free(s);
}

/* ------------------------------------------------------------------ */
/* util.c tests                                                         */
/* ------------------------------------------------------------------ */

static void test_util(const char *root)
{
	char path[NEXTSUD_PATH_MAX], path2[NEXTSUD_PATH_MAX];
	char *out = NULL;
	size_t out_len = 0;
	struct stat st;
	long long big;
	char *too_long;

	CHECK_EQ_INT(nextsu_join(path, sizeof(path), "modules"), 0);
	CHECK(strncmp(path, root, strlen(root)) == 0);
	CHECK_EQ_INT(nextsu_join(path, 5, "modules"), -ENAMETOOLONG);
	too_long = malloc(5000);
	CHECK(too_long != NULL);
	memset(too_long, 'x', 4999);
	too_long[4999] = '\0';
	CHECK_EQ_INT(nextsu_join(path, sizeof(path), too_long), -ENAMETOOLONG);
	free(too_long);

	snprintf(path, sizeof(path), "%s/a/b/c", root);
	CHECK_EQ_INT(nextsu_mkdir_p(path, 0700), 0);
	CHECK(stat(path, &st) == 0 && S_ISDIR(st.st_mode));
	CHECK_EQ_INT(nextsu_mkdir_p(path, 0700), 0); /* EEXIST is success */
	CHECK_EQ_INT(nextsu_mkdir_p("", 0700), -EINVAL);
	snprintf(path, sizeof(path), "%s/a/b/c/file.txt", root);
	CHECK_EQ_INT(write_file_raw(path, "hello\nworld", 11), 0);

	CHECK_EQ_INT(nextsu_read_file(path, &out, &out_len, 64), 0);
	CHECK(out != NULL && out_len == 11);
	CHECK_STREQ(out, "hello\nworld");
	free(out);
	out = NULL;

	CHECK_EQ_INT(nextsu_read_file(path, &out, &out_len, 11), 0);
	CHECK(out != NULL && out_len == 11);
	free(out);
	out = NULL;

	CHECK_EQ_INT(nextsu_read_file(path, &out, &out_len, 10), -EFBIG);
	CHECK(out == NULL);
	CHECK_EQ_INT(nextsu_read_file("/nonexistent/nextsu/file", &out, &out_len,
				      10), -ENOENT);
	CHECK(out == NULL);

	CHECK(nextsu_file_exists(path));
	CHECK(!nextsu_file_exists("/nonexistent/nextsu/file"));

	snprintf(path2, sizeof(path2), "%s/a/b/c/copy.txt", root);
	CHECK_EQ_INT(nextsu_copy_file(path, path2, 0640), 0);
	CHECK_EQ_INT(nextsu_read_file(path2, &out, &out_len, 64), 0);
	CHECK(out != NULL && out_len == 11);
	CHECK_STREQ(out, "hello\nworld");
	free(out);
	out = NULL;

	/* rm_rf on a missing path is a no-op success. */
	snprintf(path, sizeof(path), "%s/does-not-exist", root);
	CHECK_EQ_INT(nextsu_rm_rf(path), 0);

	/* nextsu_read_file refuses oversized regular files. */
	snprintf(path, sizeof(path2), "%s/a/big.bin", root);
	big = 4096;
	{
		char *blob = calloc(1, 4096);
		CHECK(blob != NULL);
		CHECK_EQ_INT(write_file_raw(path, blob, 4096), 0);
		free(blob);
	}
	CHECK(big == 4096);
	CHECK_EQ_INT(nextsu_read_file(path, &out, &out_len, 100), -EFBIG);
}

/* ------------------------------------------------------------------ */
/* zip.c tests                                                          */
/* ------------------------------------------------------------------ */

static void test_zip_good_and_bad(const char *root)
{
	char zip_path[NEXTSUD_PATH_MAX], dest[NEXTSUD_PATH_MAX];
	char file_path[NEXTSUD_PATH_MAX];
	char *out = NULL;
	char *err = NULL;
	size_t out_len = 0;
	uint8_t *zbuf = NULL;
	size_t zlen = 0;
	const char *stored = "stored payload";
	const char *deflated =
		"deflated payload: the quick brown fox jumps over the lazy dog "
		"0123456789 repeated repeated repeated repeated repeated";
	struct zip_entry good[] = {
		{ .name = "module.prop", .data = stored, .len = 14,
		  .method = 0, .extattr = 0644u << 16, .usize_override = -1 },
		{ .name = "system/bin/tool", .data = deflated,
		  .len = strlen(deflated), .method = 8,
		  .extattr = 0755u << 16, .usize_override = -1 },
		{ .name = "system/empty/", .data = "", .len = 0,
		  .method = 0, .extattr = (040755u) << 16,
		  .usize_override = -1 },
	};
	int ret;

	snprintf(zip_path, sizeof(zip_path), "%s/good.zip", root);
	snprintf(dest, sizeof(dest), "%s/out-good", root);
	CHECK_EQ_INT(nextsu_mkdir_p(dest, 0700), 0);
	CHECK_EQ_INT(write_zip_file(zip_path, good, 3), 0);
	err = NULL;
	ret = nextsu_zip_extract(zip_path, dest, &err);
	CHECK_EQ_INT(ret, 0);
	CHECK(err == NULL);

	snprintf(file_path, sizeof(file_path), "%s/module.prop", dest);
	CHECK_EQ_INT(nextsu_read_file(file_path, &out, &out_len, 64), 0);
	CHECK_STREQ(out, stored);
	free(out);
	out = NULL;

	snprintf(file_path, sizeof(file_path), "%s/system/bin/tool", dest);
	CHECK_EQ_INT(nextsu_read_file(file_path, &out, &out_len, 1024), 0);
	CHECK_STREQ(out, deflated);
	free(out);
	out = NULL;
	CHECK(nextsu_file_exists(file_path));
	snprintf(file_path, sizeof(file_path), "%s/system/empty", dest);
	CHECK(nextsu_file_exists(file_path));

	/* Existing symlink at the destination must not be followed. */
	snprintf(zip_path, sizeof(zip_path), "%s/symlink-target.zip", root);
	snprintf(dest, sizeof(dest), "%s/out-symlink-target", root);
	CHECK_EQ_INT(nextsu_mkdir_p(dest, 0700), 0);
	{
		char outside[NEXTSUD_PATH_MAX], linkpath[NEXTSUD_PATH_MAX];
		const char *payload = "do not overwrite";
		struct zip_entry e = {
			.name = "target", .data = "attacker", .len = 8,
			.method = 0, .usize_override = -1,
		};
		snprintf(outside, sizeof(outside), "%s/outside.txt", root);
		snprintf(linkpath, sizeof(linkpath), "%s/target", dest);
		CHECK_EQ_INT(write_file_raw(outside, payload, strlen(payload)), 0);
		CHECK(symlink(outside, linkpath) == 0);
		CHECK_EQ_INT(write_zip_file(zip_path, &e, 1), 0);
		err = NULL;
		ret = nextsu_zip_extract(zip_path, dest, &err);
		CHECK(ret < 0);
		free(err);
		err = NULL;
		CHECK_EQ_INT(nextsu_read_file(outside, &out, &out_len, 64), 0);
		CHECK_STREQ(out, payload);
		free(out);
		out = NULL;
	}

	/* Bad archives. */
	{
		struct zip_entry bad_len = {
			.name = "x", .data = "abc", .len = 3, .method = 0,
			.usize_override = 5,
		};
		struct zip_entry traversal = {
			.name = "../escape.txt", .data = "x", .len = 1,
			.method = 0, .usize_override = -1,
		};
		struct zip_entry traversal2 = {
			.name = "a/../../escape.txt", .data = "x", .len = 1,
			.method = 0, .usize_override = -1,
		};
		struct zip_entry absolute = {
			.name = "/abs.txt", .data = "x", .len = 1,
			.method = 0, .usize_override = -1,
		};
		struct zip_entry backslash = {
			.name = "a\\b.txt", .data = "x", .len = 1,
			.method = 0, .usize_override = -1,
		};
		struct zip_entry encrypted = {
			.name = "enc.txt", .data = "x", .len = 1, .method = 0,
			.flags = 1, .usize_override = -1,
		};
		struct zip_entry symlink_entry = {
			.name = "link", .data = "/etc/passwd", .len = 11,
			.method = 0, .extattr = (0120777u) << 16,
			.usize_override = -1,
		};
		struct zip_entry fifo_entry = {
			.name = "fifo", .data = "", .len = 0, .method = 0,
			.extattr = (0010644u) << 16, .usize_override = -1,
		};
		struct zip_entry bad_method = {
			.name = "m.txt", .data = "x", .len = 1, .method = 99,
			.usize_override = -1,
		};
		struct zip_entry corrupt_deflate = {
			.name = "z.txt", .data = "not-a-deflate-stream", .len = 20,
			.method = 8, .raw = 1, .usize_override = -1,
		};
		struct {
			const char *label;
			struct zip_entry e;
		} cases[] = {
			{ "stored size mismatch", bad_len },
			{ "path traversal", traversal },
			{ "nested path traversal", traversal2 },
			{ "absolute path", absolute },
			{ "backslash path", backslash },
			{ "encrypted", encrypted },
			{ "symlink", symlink_entry },
			{ "fifo", fifo_entry },
			{ "unsupported method", bad_method },
			{ "corrupt deflate", corrupt_deflate },
		};
		for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
			snprintf(zip_path, sizeof(zip_path), "%s/bad-%zu.zip",
				 root, i);
			snprintf(dest, sizeof(dest), "%s/out-bad-%zu", root, i);
			CHECK_EQ_INT(nextsu_mkdir_p(dest, 0700), 0);
			CHECK_EQ_INT(write_zip_file(zip_path, &cases[i].e, 1), 0);
			err = NULL;
			ret = nextsu_zip_extract(zip_path, dest, &err);
			if (ret >= 0) {
				fprintf(stderr, "FAIL bad zip accepted: %s\n",
					cases[i].label);
				failures++;
			}
			free(err);
			err = NULL;
		}
		snprintf(file_path, sizeof(file_path), "%s/escape.txt", root);
		CHECK(!nextsu_file_exists(file_path));
		snprintf(file_path, sizeof(file_path), "%s/out-bad-1/../escape.txt",
			 root);
		CHECK(!nextsu_file_exists(file_path));
	}

	/* Empty archive (valid EOCD with zero entries) is rejected. */
	snprintf(zip_path, sizeof(zip_path), "%s/empty.zip", root);
	snprintf(dest, sizeof(dest), "%s/out-empty", root);
	CHECK_EQ_INT(nextsu_mkdir_p(dest, 0700), 0);
	CHECK_EQ_INT(build_zip(NULL, 0, &zbuf, &zlen), 0);
	CHECK_EQ_INT(write_file_raw(zip_path, zbuf, zlen), 0);
	free(zbuf);
	zbuf = NULL;
	err = NULL;
	ret = nextsu_zip_extract(zip_path, dest, &err);
	CHECK(ret < 0);
	free(err);
	err = NULL;

	/* Zip64 sentinel in EOCD is rejected. */
	{
		struct zip_entry e = {
			.name = "a.txt", .data = "hello", .len = 5, .method = 0,
			.usize_override = -1,
		};
		snprintf(zip_path, sizeof(zip_path), "%s/zip64.zip", root);
		CHECK_EQ_INT(build_zip(&e, 1, &zbuf, &zlen), 0);
		for (size_t i = 0; i + 4 <= zlen; i++) {
			if (zbuf[i] == 0x50 && zbuf[i + 1] == 0x4b &&
			    zbuf[i + 2] == 0x05 && zbuf[i + 3] == 0x06) {
				wr16(zbuf + i + 10, 0xffff);
				break;
			}
		}
		CHECK_EQ_INT(write_file_raw(zip_path, zbuf, zlen), 0);
		free(zbuf);
		zbuf = NULL;
		err = NULL;
		ret = nextsu_zip_extract(zip_path, dest, &err);
		CHECK(ret < 0);
		free(err);
		err = NULL;
	}

	/* Truncated archive and garbage input. */
	snprintf(zip_path, sizeof(zip_path), "%s/truncated.zip", root);
	CHECK_EQ_INT(write_file_raw(zip_path, "PK\x03\x04", 4), 0);
	err = NULL;
	ret = nextsu_zip_extract(zip_path, dest, &err);
	CHECK(ret < 0);
	free(err);
	err = NULL;

	snprintf(zip_path, sizeof(zip_path), "%s/garbage.zip", root);
	CHECK_EQ_INT(write_file_raw(zip_path,
				    "this is definitely not a zip archive at all....",
				    48), 0);
	err = NULL;
	ret = nextsu_zip_extract(zip_path, dest, &err);
	CHECK(ret < 0);
	free(err);
	err = NULL;

	/* Missing zip file. */
	err = NULL;
	ret = nextsu_zip_extract("/nonexistent/nope.zip", dest, &err);
	CHECK_EQ_INT(ret, -ENOENT);
	CHECK(err != NULL);
	free(err);
	err = NULL;
}

/* ------------------------------------------------------------------ */
/* module.c tests                                                       */
/* ------------------------------------------------------------------ */

static const char prop_good[] =
	"# comment\n"
	"id=testmod\n"
	"name=Test Module\n"
	"version=v1.2.3\n"
	"versionCode=123\n"
	"author=Alice\n"
	"description=A test module\n";

static void make_module_zip(const char *zip_path, const char *prop,
			    const char *customize, const char *script,
			    const char *script_name, int include_payload)
{
	struct zip_entry e[5];
	size_t n = 0;

	e[n++] = (struct zip_entry){
		.name = "module.prop", .data = prop, .len = strlen(prop),
		.method = 8, .extattr = 0644u << 16, .usize_override = -1,
	};
	if (include_payload) {
		e[n++] = (struct zip_entry){
			.name = "system/hello.txt", .data = "hello module\n",
			.len = 14, .method = 8, .extattr = 0644u << 16,
			.usize_override = -1,
		};
	}
	if (customize) {
		e[n++] = (struct zip_entry){
			.name = "customize.sh", .data = customize,
			.len = strlen(customize), .method = 8,
			.extattr = 0755u << 16, .usize_override = -1,
		};
	}
	if (script) {
		e[n++] = (struct zip_entry){
			.name = script_name, .data = script,
			.len = strlen(script), .method = 8,
			.extattr = 0755u << 16, .usize_override = -1,
		};
	}
	CHECK_EQ_INT(write_zip_file(zip_path, e, n), 0);
}

static void test_modules(const char *root)
{
	char zip_path[NEXTSUD_PATH_MAX], path[NEXTSUD_PATH_MAX];
	char *payload = NULL, *err = NULL, *out = NULL;
	size_t out_len = 0;
	struct nextsu_module_list list;
	int ret;

	snprintf(zip_path, sizeof(zip_path), "%s/testmod.zip", root);
	make_module_zip(zip_path, prop_good, NULL, NULL, NULL, 1);

	CHECK_EQ_INT(nextsu_module_scan(&list), 0);
	CHECK_EQ_INT(list.count, 0);
	nextsu_module_list_free(&list);

	ret = nextsu_module_install(zip_path, &payload, &err);
	CHECK_EQ_INT(ret, 0);
	CHECK(err == NULL);
	CHECK(payload && strstr(payload, "Installed module testmod") != NULL);
	free(payload);
	payload = NULL;

	CHECK_EQ_INT(nextsu_module_scan(&list), 0);
	CHECK_EQ_INT(list.count, 1);
	if (list.count == 1) {
		CHECK_STREQ(list.items[0].id, "testmod");
		CHECK_STREQ(list.items[0].name, "Test Module");
		CHECK_STREQ(list.items[0].version, "v1.2.3");
		CHECK_STREQ(list.items[0].version_code, "123");
		CHECK_STREQ(list.items[0].author, "Alice");
		CHECK_STREQ(list.items[0].description, "A test module");
		CHECK(list.items[0].enabled);
	}
	nextsu_module_list_free(&list);

	snprintf(path, sizeof(path), "%s/modules/testmod/system/hello.txt", root);
	CHECK_EQ_INT(nextsu_read_file(path, &out, &out_len, 64), 0);
	CHECK_STREQ(out, "hello module\n");
	free(out);
	out = NULL;

	/* Reinstall of the same module id is refused. */
	payload = NULL;
	err = NULL;
	ret = nextsu_module_install(zip_path, &payload, &err);
	CHECK_EQ_INT(ret, -EEXIST);
	CHECK(err && strstr(err, "already installed") != NULL);
	free(err);
	err = NULL;

	/* Disable / enable. */
	payload = NULL;
	err = NULL;
	CHECK_EQ_INT(nextsu_module_set_enabled("testmod", false, &payload, &err), 0);
	CHECK(err == NULL);
	CHECK(payload && strstr(payload, "disabled") != NULL);
	free(payload);
	payload = NULL;
	CHECK_EQ_INT(nextsu_module_scan(&list), 0);
	CHECK_EQ_INT(list.count, 1);
	CHECK(list.count == 1 && !list.items[0].enabled);
	nextsu_module_list_free(&list);

	payload = NULL;
	CHECK_EQ_INT(nextsu_module_set_enabled("testmod", true, &payload, &err), 0);
	free(payload);
	payload = NULL;
	CHECK_EQ_INT(nextsu_module_scan(&list), 0);
	CHECK(list.count == 1 && list.items[0].enabled);
	nextsu_module_list_free(&list);

	/* Unknown / invalid module operations. */
	err = NULL;
	CHECK_EQ_INT(nextsu_module_set_enabled("missing", true, NULL, &err),
		     -ENOENT);
	CHECK(err != NULL);
	free(err);
	err = NULL;
	CHECK_EQ_INT(nextsu_module_remove("../testmod", NULL, &err), -EINVAL);
	CHECK(err != NULL);
	free(err);
	err = NULL;
	CHECK_EQ_INT(nextsu_module_remove("missing", NULL, &err), -ENOENT);
	CHECK(err != NULL);
	free(err);
	err = NULL;

	/* Remove module. */
	payload = NULL;
	err = NULL;
	ret = nextsu_module_remove("testmod", &payload, &err);
	CHECK_EQ_INT(ret, 0);
	CHECK(err == NULL);
	CHECK(payload && strstr(payload, "Removed module testmod") != NULL);
	free(payload);
	payload = NULL;
	CHECK_EQ_INT(nextsu_module_scan(&list), 0);
	CHECK_EQ_INT(list.count, 0);
	nextsu_module_list_free(&list);
}

static void test_module_scripts(const char *root)
{
	char zip_path[NEXTSUD_PATH_MAX], path[NEXTSUD_PATH_MAX];
	char *payload = NULL, *err = NULL, *out = NULL;
	size_t out_len = 0;
	struct nextsu_module_list list;

	/* customize.sh runs inside staging with the module environment. */
	snprintf(zip_path, sizeof(zip_path), "%s/custom.zip", root);
	make_module_zip(zip_path, "id=custom\nname=Custom\n",
			"#!/system/bin/sh\n"
			"echo custom-output\n"
			"echo \"$MODID:$MODPATH\" > built.txt\n",
			NULL, NULL, 0);
	CHECK_EQ_INT(nextsu_module_install(zip_path, &payload, &err), 0);
	CHECK(err == NULL);
	free(payload);
	payload = NULL;
	snprintf(path, sizeof(path), "%s/modules/custom/built.txt", root);
	CHECK_EQ_INT(nextsu_read_file(path, &out, &out_len, 512), 0);
	CHECK(out && strncmp(out, "custom:", 7) == 0);
	CHECK(strstr(out, "/modules/.staging-") != NULL);
	free(out);
	out = NULL;
	snprintf(path, sizeof(path), "%s/modules/custom", root);
	CHECK_EQ_INT(nextsu_module_remove("custom", NULL, NULL), 0);

	/* Failing customize.sh aborts installation and cleans staging. */
	snprintf(zip_path, sizeof(zip_path), "%s/failcustom.zip", root);
	make_module_zip(zip_path, "id=failmod\nname=Fail\n",
			"#!/system/bin/sh\n"
			"echo something-broke >&2\n"
			"exit 3\n",
			NULL, NULL, 0);
	payload = NULL;
	err = NULL;
	CHECK_EQ_INT(nextsu_module_install(zip_path, &payload, &err), -EIO);
	CHECK(payload == NULL);
	CHECK(err != NULL && strstr(err, "exit 3") != NULL &&
	      strstr(err, "something-broke") != NULL);
	free(err);
	err = NULL;
	snprintf(path, sizeof(path), "%s/modules/failmod", root);
	CHECK(!nextsu_file_exists(path));

	/* Missing/invalid module.prop is rejected. */
	snprintf(zip_path, sizeof(zip_path), "%s/badprop.zip", root);
	make_module_zip(zip_path, "id=../bad\nname=Bad\n", NULL, NULL, NULL, 0);
	payload = NULL;
	err = NULL;
	CHECK_EQ_INT(nextsu_module_install(zip_path, &payload, &err), -EINVAL);
	CHECK(err != NULL);
	free(err);
	err = NULL;

	/* Boot stage runs enabled modules in sorted order and skips disabled. */
	{
		char dir[NEXTSUD_PATH_MAX], script[NEXTSUD_PATH_MAX];
		const char *prop_s = "id=smod\nname=S\n";
		const char *stage_script =
			"echo \"$MODID|$MODPATH\" > \"$NEXTSU_ROOT/post-marker\"\n";
		const char *off_script =
			"echo bad > \"$NEXTSU_ROOT/off-marker\"\n";

		snprintf(dir, sizeof(dir), "%s/modules", root);
		CHECK_EQ_INT(nextsu_mkdir_p(dir, 0755), 0);

		snprintf(dir, sizeof(dir), "%s/modules/smod", root);
		CHECK_EQ_INT(nextsu_mkdir_p(dir, 0755), 0);
		snprintf(path, sizeof(path), "%s/module.prop", dir);
		CHECK_EQ_INT(write_file_raw(path, prop_s, strlen(prop_s)), 0);
		snprintf(script, sizeof(script), "%s/post-fs-data.sh", dir);
		CHECK_EQ_INT(write_file_raw(script, stage_script,
					    strlen(stage_script)), 0);

		snprintf(dir, sizeof(dir), "%s/modules/offmod", root);
		CHECK_EQ_INT(nextsu_mkdir_p(dir, 0755), 0);
		snprintf(path, sizeof(path), "%s/module.prop", dir);
		CHECK_EQ_INT(write_file_raw(path, "id=offmod\n", 10), 0);
		snprintf(script, sizeof(script), "%s/post-fs-data.sh", dir);
		CHECK_EQ_INT(write_file_raw(script, off_script,
					    strlen(off_script)), 0);
		snprintf(path, sizeof(path), "%s/.disable", dir);
		CHECK_EQ_INT(write_file_raw(path, "", 0), 0);
	}
	CHECK_EQ_INT(nextsu_run_boot_stage("post-fs-data"), 0);
	snprintf(path, sizeof(path), "%s/post-marker", root);
	CHECK_EQ_INT(nextsu_read_file(path, &out, &out_len, 512), 0);
	CHECK(out && strncmp(out, "smod|", 5) == 0 &&
	      strstr(out, "/modules/smod") != NULL);
	free(out);
	out = NULL;
	snprintf(path, sizeof(path), "%s/off-marker", root);
	CHECK(!nextsu_file_exists(path));
	snprintf(path, sizeof(path), "%s/modules/offmod", root);
	CHECK_EQ_INT(nextsu_module_remove("offmod", NULL, NULL), 0);
	snprintf(path, sizeof(path), "%s/modules/smod", root);
	CHECK_EQ_INT(nextsu_module_remove("smod", NULL, NULL), 0);
	CHECK_EQ_INT(nextsu_run_boot_stage("bogus"), -EINVAL);
	CHECK_EQ_INT(nextsu_module_scan(&list), 0);
	CHECK_EQ_INT(list.count, 0);
	nextsu_module_list_free(&list);
}

int main(void)
{
	char tmpl[] = "/tmp/nextsu-tests-XXXXXX";
	char *root = mkdtemp(tmpl);

	if (!root) {
		perror("mkdtemp");
		return 1;
	}
	nextsu_log_init(root);

	test_validate_module_id();
	test_json_escape();
	test_util(root);
	test_zip_good_and_bad(root);
	test_modules(root);
	test_module_scripts(root);

	CHECK_EQ_INT(nextsu_rm_rf(root), 0);
	if (failures) {
		fprintf(stderr, "%d test(s) failed\n", failures);
		return 1;
	}
	printf("test_nextsud_core: all tests passed\n");
	return 0;
}
