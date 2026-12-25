/* SPDX-License-Identifier: GPL-2.0-only */
#include "bootimg.h"
#include "kmi.h"
#include "lz4.h"
#include "patch.h"
#include "ramdisk.h"
#include "sha1.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, ...) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
		fprintf(stderr, __VA_ARGS__); \
		fprintf(stderr, "\n"); \
		failures++; \
	} \
} while (0)

struct buf {
	uint8_t *p;
	size_t len;
	size_t cap;
};

static void buf_reserve(struct buf *b, size_t add)
{
	size_t ncap;
	uint8_t *n;

	if (add > SIZE_MAX - b->len) {
		fprintf(stderr, "out of memory\n");
		exit(1);
	}
	if (b->len + add <= b->cap)
		return;
	ncap = b->cap ? b->cap : 1024;
	while (ncap < b->len + add)
		ncap *= 2;
	n = realloc(b->p, ncap);
	if (!n) {
		fprintf(stderr, "out of memory\n");
		exit(1);
	}
	b->p = n;
	b->cap = ncap;
}

static void buf_add(struct buf *b, const void *p, size_t len)
{
	buf_reserve(b, len);
	if (len)
		memcpy(b->p + b->len, p, len);
	b->len += len;
}

static void buf_zero(struct buf *b, size_t len)
{
	buf_reserve(b, len);
	memset(b->p + b->len, 0, len);
	b->len += len;
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static void put64(uint8_t *p, uint64_t v)
{
	put32(p, (uint32_t)v);
	put32(p + 4, (uint32_t)(v >> 32));
}

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t get64(const uint8_t *p)
{
	return (uint64_t)get32(p) | ((uint64_t)get32(p + 4) << 32);
}

static size_t align4(size_t v)
{
	return (v + 3) & ~(size_t)3;
}

static size_t align_page(size_t v, size_t page)
{
	return (v + page - 1) & ~(page - 1);
}

static void cpio_add_entry(struct buf *out, const char *name, uint32_t mode,
			   const void *data, size_t len, uint32_t ino)
{
	char hdr[111];
	uint32_t check = 0;
	size_t namesz = strlen(name) + 1;
	size_t i;

	if (memcmp(data ? data : "", "", 0) != 0)
		return; /* unreachable; keeps compilers quiet */
	if (mode == 0100755 || (mode & 0170000) == 0100000) {
		const uint8_t *p = data;
		for (i = 0; i < len; i++)
			check += p[i];
	}
	snprintf(hdr, sizeof(hdr),
		 "070701%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x",
		 ino, mode, 0U, 0U, 1U, 0U, (uint32_t)len, 0U, 0U, 0U, 0U,
		 (uint32_t)namesz, 0U);
	buf_add(out, hdr, 110);
	buf_add(out, name, namesz);
	while (out->len % 4)
		buf_zero(out, 1);
	if (len) {
		buf_add(out, data, len);
		while (out->len % 4)
			buf_zero(out, 1);
	}
	(void)check;
}

static void cpio_finish(struct buf *out)
{
	static const char trailer[] = "TRAILER!!!";
	cpio_add_entry(out, trailer, 0, NULL, 0, 0);
}

static void cpio_add_crc_entry(struct buf *out, const char *name, uint32_t mode,
			       const void *data, size_t len, uint32_t ino)
{
	char hdr[111];
	uint32_t check = 0;
	const uint8_t *p = data;
	size_t namesz = strlen(name) + 1;
	size_t i;

	for (i = 0; i < len; i++)
		check += p[i];
	snprintf(hdr, sizeof(hdr),
		 "070702%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x%08x",
		 ino, mode, 0U, 0U, 1U, 0U, (uint32_t)len, 0U, 0U, 0U, 0U,
		 (uint32_t)namesz, check);
	buf_add(out, hdr, 110);
	buf_add(out, name, namesz);
	while (out->len % 4)
		buf_zero(out, 1);
	if (len) {
		buf_add(out, data, len);
		while (out->len % 4)
			buf_zero(out, 1);
	}
}

static int cpio_find(const uint8_t *cpio, size_t len, const char *want,
		     const uint8_t **data, size_t *data_len)
{
	size_t pos = 0;

	while (pos + 110 <= len) {
		const uint8_t *h = cpio + pos;
		uint32_t filesize = 0, namesize = 0;
		char f[9];
		size_t name_off, data_off, next;
		const char *name;

		if (memcmp(h, "070701", 6) != 0 &&
		    memcmp(h, "070702", 6) != 0)
			return 0;
		memcpy(f, h + 6 + 6 * 8, 8);
		f[8] = 0;
		filesize = (uint32_t)strtoul(f, NULL, 16);
		memcpy(f, h + 6 + 11 * 8, 8);
		f[8] = 0;
		namesize = (uint32_t)strtoul(f, NULL, 16);
		name_off = pos + 110;
		if (namesize == 0 || name_off + namesize > len)
			return 0;
		name = (const char *)(cpio + name_off);
		data_off = name_off + namesize;
		data_off = align4(data_off);
		if (data_off + filesize > len)
			return 0;
		if (strcmp(name, "TRAILER!!!") == 0)
			return 0;
		if (strcmp(name, want) == 0) {
			if (data)
				*data = cpio + data_off;
			if (data_len)
				*data_len = filesize;
			return 1;
		}
		next = align4(data_off + filesize);
		pos = next;
	}
	return 0;
}

static uint8_t *make_init_cpio(size_t *out_len, int with_init)
{
	struct buf b = {0};
	static const char init[] = "#!/system/bin/sh\necho stock init\n";

	if (with_init)
		cpio_add_entry(&b, "init", 0100755, init,
			       sizeof(init) - 1, 1);
	cpio_add_entry(&b, "dev", 0040755, NULL, 0, 2);
	cpio_finish(&b);
	*out_len = b.len;
	return b.p;
}

static void make_fake_elf(uint8_t *buf, size_t len, int is_loader)
{
	uint8_t *ph;

	memset(buf, 0, len);
	buf[0] = 0x7f;
	buf[1] = 'E';
	buf[2] = 'L';
	buf[3] = 'F';
	buf[4] = 2; /* ELFCLASS64 */
	buf[5] = 1; /* ELFDATA2LSB */
	buf[6] = 1;
	buf[16] = is_loader ? 2 : 1; /* ET_EXEC / ET_REL */
	buf[18] = 183; /* EM_AARCH64 */
	buf[19] = 0;
	put32(buf + 20, 1);
	if (is_loader) {
		put64(buf + 32, 64); /* e_phoff */
		buf[52] = 64; /* e_ehsize */
		buf[54] = 56; /* e_phentsize */
		buf[56] = 1; /* e_phnum */
		ph = buf + 64;
		put32(ph + 0, 1); /* PT_LOAD */
		put32(ph + 4, 5); /* R+X */
		put32(ph + 32, 4096);
	}
}

static uint8_t *make_kernel(size_t *out_len, uint32_t major, uint32_t minor,
			    uint32_t android)
{
	struct buf b = {0};
	char release[128];
	size_t i = 0;

	while (i < 2000) {
		buf_reserve(&b, 100);
		memset(b.p + b.len, 'A' + (i % 23), 100);
		b.len += 100;
		i++;
	}
	if (major) {
		snprintf(release, sizeof(release),
			 "Linux version %u.%u.52-android%u-9-g123456789abc "
			 "(buildd@host) #1 SMP PREEMPT Thu Dec 25 00:00:00 UTC 2026",
			 major, minor, android);
		buf_add(&b, release, strlen(release) + 1);
	}
	while (b.len < 8192)
		buf_zero(&b, 1);
	*out_len = b.len;
	return b.p;
}

static uint8_t *build_boot_image(uint32_t version,
				 const uint8_t *kernel, size_t klen,
				 const uint8_t *ramdisk, size_t rlen,
				 const uint8_t *second, size_t slen,
				 const uint8_t *dtbo, size_t dlen,
				 const uint8_t *dtb, size_t tblen,
				 const uint8_t *sig, size_t siglen,
				 size_t *out_len)
{
	struct buf b = {0};
	size_t page = 4096;
	uint64_t kernel_pages = align_page(klen, page);
	uint64_t ramdisk_pages = align_page(rlen, page);
	uint64_t second_pages = align_page(slen, page);
		uint64_t dtbo_off = page * (1 + kernel_pages / page +
				    ramdisk_pages / page +
				    second_pages / page);
	uint8_t *hdr;

	buf_zero(&b, page);
	hdr = b.p;
	memcpy(hdr, "ANDROID!", 8);
	if (version <= 2) {
		put32(hdr + 8, (uint32_t)klen);
		put32(hdr + 12, 0x10008000);
		put32(hdr + 16, (uint32_t)rlen);
		put32(hdr + 20, 0x11000000);
		put32(hdr + 24, (uint32_t)slen);
		put32(hdr + 28, 0x10f00000);
		put32(hdr + 32, 0x10000100);
		put32(hdr + 36, (uint32_t)page);
		put32(hdr + 40, version);
		put32(hdr + 44, 0x0c000000);
		memcpy(hdr + 48, "nextsu-test", 12);
		memcpy(hdr + 64, "console=ttyMSM0", 14);
		if (version >= 1) {
			put32(hdr + 1632, (uint32_t)dlen);
			put64(hdr + 1636, dlen ? dtbo_off : 0);
			put32(hdr + 1644, version == 1 ? 1648 : 1660);
		}
		if (version == 2) {
			put32(hdr + 1648, (uint32_t)tblen);
			put64(hdr + 1652, 0x11f00000);
		}
	} else {
		put32(hdr + 8, (uint32_t)klen);
		put32(hdr + 12, (uint32_t)rlen);
		put32(hdr + 16, 0x0c000000);
		put32(hdr + 20, version == 3 ? 1580 : 1584);
		put32(hdr + 40, version);
		memcpy(hdr + 44, "console=ttyMSM0", 14);
		if (version == 4)
			put32(hdr + 1580, (uint32_t)siglen);
	}
	{
		const uint8_t *sections[5];
		size_t lens[5];
		int count = 0, i;

		sections[count] = kernel;
		lens[count++] = klen;
		sections[count] = ramdisk;
		lens[count++] = rlen;
		if (version <= 2) {
			sections[count] = second;
			lens[count++] = slen;
			if (version >= 1) {
				sections[count] = dtbo;
				lens[count++] = dlen;
			}
			if (version == 2) {
				sections[count] = dtb;
				lens[count++] = tblen;
			}
		} else if (version == 4 && siglen) {
			sections[count] = sig;
			lens[count++] = siglen;
		}
		for (i = 0; i < count; i++) {
			if (lens[i])
				buf_add(&b, sections[i], lens[i]);
			while (b.len % page)
				buf_zero(&b, 1);
		}
	}
	*out_len = b.len;
	return b.p;
}

static void sha_update_section(struct nextsu_sha1_ctx *s,
			       const uint8_t *data, uint32_t len)
{
	uint8_t sz[4];

	if (len)
		nextsu_sha1_update(s, data, len);
	put32(sz, len);
	nextsu_sha1_update(s, sz, 4);
}

static void verify_patched(const uint8_t *orig, size_t orig_len,
			   const uint8_t *patched, size_t patched_len,
			   const struct nextsu_patch_result *res,
			   const uint8_t *loader, size_t loader_len,
			   const uint8_t *module, size_t module_len,
			   const uint8_t *dtbo, size_t dlen,
			   const uint8_t *dtb, size_t tblen,
			   int expect_sig_stripped)
{
	struct nextsu_boot_info in_info, out_info;
	char err[256] = "";
	uint8_t *cpio = NULL;
	size_t cpio_len = 0;
	char fmt[16] = "";
	uint32_t version;
	size_t page;

	CHECK(nextsu_boot_parse(orig, orig_len, &in_info, err, sizeof(err)) == 0,
	      "parse original: %s", err);
	CHECK(nextsu_boot_parse(patched, patched_len, &out_info, err,
				sizeof(err)) == 0,
	      "parse patched: %s", err);
	version = in_info.header_version;
	page = in_info.page_size;
	CHECK(out_info.header_version == version, "version changed");
	CHECK(out_info.page_size == page, "page size changed");
	CHECK(out_info.kernel_size == in_info.kernel_size,
	      "kernel size changed");
	CHECK(out_info.ramdisk_size == res->output_ramdisk_size,
	      "ramdisk size mismatch: hdr=%u res=%u", out_info.ramdisk_size,
	      res->output_ramdisk_size);
	CHECK(out_info.second_size == in_info.second_size,
	      "second size changed");
	CHECK(out_info.recovery_dtbo_size == in_info.recovery_dtbo_size,
	      "dtbo size changed");
	CHECK(out_info.dtb_size == in_info.dtb_size, "dtb size changed");
	if (expect_sig_stripped) {
		CHECK(out_info.signature_size == 0,
		      "v4 signature size not cleared");
		CHECK(res->signature_stripped == 1,
		      "signature_stripped not reported");
		CHECK(patched_len == align_page(4096 + in_info.kernel_size, page) +
		      align_page(out_info.ramdisk_size, page),
		      "v4 patched image still has trailing signature pages");
	} else {
		CHECK(res->signature_stripped == 0,
		      "unexpected signature stripped flag");
	}
	CHECK(memcmp(patched + 4096, orig + in_info.kernel_offset,
		     in_info.kernel_size) == 0,
	      "kernel bytes changed");
	if (version <= 2) {
		struct nextsu_sha1_ctx sha;
		uint8_t digest[20];
		uint8_t id[32];

		if (in_info.second_size > 0)
			CHECK(memcmp(patched + out_info.second_offset,
				     orig + in_info.second_offset,
				     in_info.second_size) == 0,
			      "second bytes changed");
		if (version >= 1 && dlen > 0) {
			uint64_t expect_off = (uint64_t)page *
				(1 +
				 align_page(in_info.kernel_size, page) / page +
				 align_page(out_info.ramdisk_size, page) / page +
				 align_page(in_info.second_size, page) / page);
			CHECK(get64(patched + 1636) == expect_off,
			      "v%u recovery_dtbo_offset=%llu expected=%llu",
			      version,
			      (unsigned long long)get64(patched + 1636),
			      (unsigned long long)expect_off);
			CHECK(out_info.recovery_dtbo_file_offset == expect_off,
			      "parsed dtbo offset mismatch");
			CHECK(memcmp(patched + out_info.recovery_dtbo_file_offset,
				     dtbo, dlen) == 0,
			      "recovery dtbo bytes changed");
		}
		if (version == 2 && tblen > 0) {
			uint64_t expect_dtb = (uint64_t)page *
				(1 +
				 align_page(in_info.kernel_size, page) / page +
				 align_page(out_info.ramdisk_size, page) / page +
				 align_page(in_info.second_size, page) / page +
				 align_page(in_info.recovery_dtbo_size, page) / page);
			CHECK(out_info.dtb_offset == expect_dtb,
			      "dtb offset mismatch");
			CHECK(memcmp(patched + out_info.dtb_offset, dtb,
				     tblen) == 0, "dtb bytes changed");
		}
		nextsu_sha1_init(&sha);
		sha_update_section(&sha, patched + out_info.kernel_offset,
				   out_info.kernel_size);
		sha_update_section(&sha, patched + out_info.ramdisk_offset,
				   out_info.ramdisk_size);
		sha_update_section(&sha,
				   out_info.second_size ?
				   patched + out_info.second_offset : NULL,
				   out_info.second_size);
		if (version >= 1)
			sha_update_section(&sha,
					   out_info.recovery_dtbo_size ?
					   patched + out_info.recovery_dtbo_file_offset :
					   NULL,
					   out_info.recovery_dtbo_size);
		if (version == 2)
			sha_update_section(&sha,
					   out_info.dtb_size ?
					   patched + out_info.dtb_offset : NULL,
					   out_info.dtb_size);
		nextsu_sha1_final(&sha, digest);
		memset(id, 0, sizeof(id));
		memcpy(id, digest, 20);
		CHECK(memcmp(patched + 576, id, 32) == 0,
		      "v%u boot id digest mismatch", version);
	}
	CHECK(nextsu_ramdisk_unpack(patched + out_info.ramdisk_offset,
				    out_info.ramdisk_size, &cpio, &cpio_len,
				    fmt, sizeof(fmt), err, sizeof(err)) == 0,
	      "unpack patched ramdisk: %s", err);
	if (cpio) {
		const uint8_t *p = NULL;
		size_t n = 0;
		const uint8_t *orig_init = NULL;
		size_t orig_init_len = 0;
		struct nextsu_ramdisk_info ri;
		char ierr[128] = "";

		CHECK(nextsu_cpio_inspect(cpio, cpio_len, &ri, ierr,
					  sizeof(ierr)) == 0,
		      "cpio inspect: %s", ierr);
		CHECK(ri.entries == 5, "unexpected entry count %u", ri.entries);
		CHECK(ri.has_init == 1, "missing init");
		CHECK(ri.already_patched == 1, "marker not detected");
		CHECK(cpio_find(cpio, cpio_len, "init", &p, &n) == 1,
		      "missing /init");
		CHECK(n == loader_len && memcmp(p, loader, loader_len) == 0,
		      "/init is not the loader");
		CHECK(cpio_find(cpio, cpio_len, "nextsu/nextsu.ko", &p, &n) == 1,
		      "missing module");
		CHECK(n == module_len && memcmp(p, module, module_len) == 0,
		      "module content mismatch");
		CHECK(cpio_find(cpio, cpio_len, "init.nextsu.orig", &p, &n) == 1,
		      "missing original init");
		if (version == 0 && orig_len) {
			/* First patch path verified below via content. */
		}
		/* Original init content is the same tiny shell header. */
		{
			static const char init[] =
				"#!/system/bin/sh\necho stock init\n";
			CHECK(n == sizeof(init) - 1 &&
			      memcmp(p, init, sizeof(init) - 1) == 0,
			      "original init content mismatch");
			orig_init = p;
			orig_init_len = n;
		}
		(void)orig_init;
		(void)orig_init_len;
		free(cpio);
	}
	(void)orig;
}

static void test_lz4(void)
{
	size_t sizes[] = { 0, 1, 13, 100, 4096, 70000 };
	size_t s;

	for (s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
		size_t n = sizes[s];
		uint8_t *src = malloc(n ? n : 1);
		uint8_t *dst, *dec;
		size_t clen = 0, dlen = 0;
		size_t i;

		for (i = 0; i < n; i++)
			src[i] = (uint8_t)((i * 37 / 7) & 0x3f);
		if (n > 1000) {
			for (i = 500; i < 900; i++)
				src[i] = src[100 + (i - 500) % 50];
		}
		dst = malloc(n + n / 255 + 64);
		dec = malloc(n + 1);
		CHECK(nextsu_lz4_block_compress(src, n, dst,
						n + n / 255 + 64,
						&clen) == 0,
		      "block compress size %zu", n);
		CHECK(nextsu_lz4_block_decompress(dst, clen, dec, n + 1,
						  &dlen) == 0,
		      "block decompress size %zu", n);
		CHECK(dlen == n && memcmp(src, dec, n) == 0,
		      "block roundtrip size %zu", n);
		free(src);
		free(dst);
		free(dec);
	}

	{
		size_t n = 9 * 1024 * 1024;
		uint8_t *src = malloc(n);
		uint8_t *comp = NULL, *dec = NULL;
		size_t clen = 0, dlen = 0, i;
		char err[128] = "";

		for (i = 0; i < n; i++)
			src[i] = (uint8_t)((i / 4096) ^ (i % 251));
		CHECK(nextsu_lz4_legacy_compress(src, n, &comp, &clen,
						 err, sizeof(err)) == 0,
		      "legacy compress: %s", err);
		CHECK(clen > 4 && get32(comp) == NEXTSU_LZ4_LEGACY_MAGIC,
		      "legacy magic missing");
		CHECK(nextsu_lz4_legacy_decompress(comp, clen, &dec, &dlen,
						   n * 2, err,
						   sizeof(err)) == 0,
		      "legacy decompress: %s", err);
		CHECK(dlen == n && memcmp(src, dec, n) == 0,
		      "legacy roundtrip mismatch");
		/* Corrupt chunk length must be rejected cleanly. */
		if (clen > 12) {
			comp[4] = 0xff;
			comp[5] = 0xff;
			comp[6] = 0xff;
			comp[7] = 0x7f;
			CHECK(nextsu_lz4_legacy_decompress(comp, clen, &dec,
							   &dlen, n * 2,
							   err, sizeof(err)) != 0,
			      "corrupt legacy stream accepted");
		}
		free(src);
		free(comp);
		free(dec);
		CHECK(nextsu_lz4_legacy_decompress((const uint8_t *)"1234", 4,
						   &dec, &dlen, 1024, err,
						   sizeof(err)) != 0,
		      "non-LZ4 magic accepted");
	}
}

static void test_cpio_and_ramdisk(void)
{
	uint8_t *cpio, *loader, *module;
	size_t cpio_len, llen = 160, mlen = 96;
	uint8_t *packed = NULL, *unpacked = NULL, *patched = NULL;
	size_t packed_len = 0, unpacked_len = 0, patched_len = 0;
	char err[256] = "";
	struct nextsu_ramdisk_info info;
	int was = -1;
	uint32_t entries = 0;
	int stripped = 0;
	uint8_t *outbuf = NULL;
	size_t outbuf_len = 0;

	cpio = make_init_cpio(&cpio_len, 1);
	loader = malloc(llen);
	module = malloc(mlen);
	make_fake_elf(loader, llen, 1);
	make_fake_elf(module, mlen, 0);
	memcpy(loader + 120, "LOADER-A", 8);
	memcpy(module + 80, "MOD-A", 5);

	/* gzip */
	CHECK(nextsu_ramdisk_pack(cpio, cpio_len, "gzip", &packed,
				  &packed_len, err, sizeof(err)) == 0,
	      "gzip pack: %s", err);
	CHECK(nextsu_ramdisk_unpack(packed, packed_len, &unpacked,
				    &unpacked_len, NULL, 0, err,
				    sizeof(err)) == 0,
	      "gzip unpack: %s", err);
	CHECK(unpacked_len == cpio_len &&
	      memcmp(unpacked, cpio, cpio_len) == 0, "gzip roundtrip");
	CHECK(nextsu_cpio_inspect(unpacked, unpacked_len, &info, err,
				  sizeof(err)) == 0, "inspect: %s", err);
	CHECK(info.entries == 2 && info.has_init && !info.already_patched,
	      "initial cpio info wrong");
	free(unpacked);
	unpacked = NULL;

	CHECK(nextsu_ramdisk_inject(cpio, cpio_len, loader, llen, module,
				    mlen, &patched, &patched_len, &was,
				    &entries, err, sizeof(err)) == 0,
	      "inject: %s", err);
	CHECK(was == 0 && entries == 5, "inject flags wrong");
	CHECK(nextsu_cpio_inspect(patched, patched_len, &info, err,
				  sizeof(err)) == 0, "inspect patched: %s", err);
	CHECK(info.already_patched && info.has_init && info.entries == 5,
	      "patched cpio info wrong");

	/* Re-inject with a different loader; orig must stay stock. */
	{
		uint8_t *loader2 = malloc(llen);
		uint8_t *patched2 = NULL;
		size_t patched2_len = 0;
		const uint8_t *p;
		size_t n;

		make_fake_elf(loader2, llen, 1);
		memcpy(loader2 + 120, "LOADER-B", 8);
		CHECK(nextsu_ramdisk_inject(patched, patched_len, loader2, llen,
					    module, mlen, &patched2,
					    &patched2_len, &was, &entries,
					    err, sizeof(err)) == 0,
		      "re-inject: %s", err);
		CHECK(was == 1, "re-inject did not detect prior patch");
		CHECK(cpio_find(patched2, patched2_len, "init", &p, &n) &&
		      n == llen && memcmp(p, loader2, llen) == 0,
		      "new loader not installed");
		CHECK(cpio_find(patched2, patched2_len, "init.nextsu.orig",
				&p, &n),
		      "missing orig after re-inject");
		{
			static const char init[] =
				"#!/system/bin/sh\necho stock init\n";
			CHECK(n == sizeof(init) - 1 &&
			      memcmp(p, init, sizeof(init) - 1) == 0,
			      "orig overwritten on re-inject");
		}
		free(loader2);
		free(patched2);
	}

	/* CRC cpio variant */
	{
		struct buf b = {0};
		uint8_t *crc_patched = NULL;
		size_t crc_len = 0;
		const uint8_t *p;
		size_t n;

		cpio_add_crc_entry(&b, "init", 0100755, "abcd", 4, 1);
		cpio_add_crc_entry(&b, "file", 0100644, "xyz", 3, 2);
		cpio_finish(&b);
		/* cpio_finish emits newc trailer; convert magic to crc. */
		{
			size_t pos = 0;
			while (pos + 110 <= b.len) {
				memcpy(b.p + pos,
				       memcmp(b.p + pos, "070701", 6) == 0 ?
				       "070702" : "070702", 6);
				{
					char f[9];
					uint32_t fs, ns;
					memcpy(f, b.p + pos + 6 + 6 * 8, 8);
					f[8] = 0;
					fs = (uint32_t)strtoul(f, NULL, 16);
					memcpy(f, b.p + pos + 6 + 11 * 8, 8);
					f[8] = 0;
					ns = (uint32_t)strtoul(f, NULL, 16);
					if (strcmp((char *)b.p + pos + 110,
						   "TRAILER!!!") == 0)
						break;
					pos = align4(align4(pos + 110 + ns) +
						     fs);
				}
			}
		}
		CHECK(nextsu_ramdisk_inject(b.p, b.len, loader, llen,
					    module, mlen, &crc_patched,
					    &crc_len, &was, &entries,
					    err, sizeof(err)) == 0,
		      "crc inject: %s", err);
		CHECK(nextsu_cpio_inspect(crc_patched, crc_len, &info, err,
					  sizeof(err)) == 0,
		      "crc inspect: %s", err);
		CHECK(cpio_find(crc_patched, crc_len, "init.nextsu.orig",
				&p, &n) && n == 4 &&
		      memcmp(p, "abcd", 4) == 0, "crc orig content");
		CHECK(memcmp(crc_patched, "070702", 6) == 0, "crc magic?");
		free(crc_patched);
		free(b.p);
	}

	/* LZ4 ramdisk pack/unpack via boot image helper path */
	CHECK(nextsu_ramdisk_pack(cpio, cpio_len, "lz4_legacy", &outbuf,
				  &outbuf_len, err, sizeof(err)) == 0,
	      "lz4 pack: %s", err);
	CHECK(nextsu_ramdisk_unpack(outbuf, outbuf_len, &unpacked,
				    &unpacked_len, NULL, 0, err,
				    sizeof(err)) == 0,
	      "lz4 unpack: %s", err);
	CHECK(unpacked_len == cpio_len &&
	      memcmp(unpacked, cpio, cpio_len) == 0, "lz4 roundtrip");

	free(outbuf);
	free(unpacked);
	free(patched);
	free(packed);
	free(loader);
	free(module);
	free(cpio);
	(void)stripped;
}

static void test_kmi(void)
{
	struct {
		const char *release;
		const char *series;
		const char *target;
	} cases[] = {
		{ "5.10.198-android12-9-gabc", "5.10", "android12-5.10" },
		{ "5.10.198-android13-8-gabc", "5.10", "android13-5.10" },
		{ "5.15.148-android13-8-gabc", "5.15", "android13-5.15" },
		{ "5.15.148-android14-11-gabc", "5.15", "android14-5.15" },
		{ "6.1.75-android14-11-gabc", "6.1", "android14-6.1" },
		{ "6.6.50-android15-8-gabc", "6.6", "android15-6.6" },
		{ "6.12.52-android16-9-gabc", "6.12", "android16-6.12" },
		{ "6.18.0-android17-1-gabc", "6.18", "android17-6.18" },
		{ "4.14.336", "4.14", "" },
	};
	size_t i;

	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		char series[16] = "", target[32] = "";
		nextsu_kmi_from_release(cases[i].release, series,
					sizeof(series), target,
					sizeof(target));
		CHECK(strcmp(series, cases[i].series) == 0,
		      "series for %s: got %s want %s", cases[i].release,
		      series, cases[i].series);
		CHECK(strcmp(target, cases[i].target) == 0,
		      "target for %s: got %s want %s", cases[i].release,
		      target, cases[i].target);
	}
	{
		static const char blob[] =
			"xxxxLinux version 5.15.148-android14-11-gdeadbeef "
			"(buildd@host) #1 SMP";
		char rel[128] = "";
		CHECK(nextsu_kmi_scan_kernel((const uint8_t *)blob,
					     sizeof(blob) - 1, rel,
					     sizeof(rel)) == 1,
		      "kernel scan failed");
		CHECK(strcmp(rel, "5.15.148-android14-11-gdeadbeef") == 0,
		      "kernel release token: %s", rel);
	}
	{
		char rel[128] = "";
		CHECK(nextsu_kmi_scan_hint("5.10.200-android12-9", rel,
					   sizeof(rel)) == 1,
		      "hint bare release failed");
		CHECK(strcmp(rel, "5.10.200-android12-9") == 0,
		      "hint release: %s", rel);
		CHECK(nextsu_kmi_scan_hint(
			"Linux version 6.6.1-android15-1 (x@y) #1", rel,
			sizeof(rel)) == 1, "hint /proc/version failed");
		CHECK(strcmp(rel, "6.6.1-android15-1") == 0,
		      "hint /proc/version release: %s", rel);
	}
}

static void test_boot_versions(void)
{
	size_t loader_len = 200, module_len = 96;
	uint8_t *loader = malloc(loader_len);
	uint8_t *module = malloc(module_len);
	uint8_t *ramdisk_cpio;
	size_t ramdisk_cpio_len;
	uint8_t *ramdisk_gz = NULL, *ramdisk_lz4 = NULL;
	size_t ramdisk_gz_len = 0, ramdisk_lz4_len = 0;
	uint8_t *kernel;
	size_t kernel_len;
	static uint8_t second[5000];
	static uint8_t dtbo[1500];
	static uint8_t dtb[700];
	static uint8_t sig[4096];
	char err[512];
	uint32_t v;

	make_fake_elf(loader, loader_len, 1);
	memcpy(loader + 120, "LOADER-X", 8);
	make_fake_elf(module, module_len, 0);
	memcpy(module + 80, "MOD-X", 5);
	memset(second, 0x33, sizeof(second));
	memset(dtbo, 0x44, sizeof(dtbo));
	memset(dtb, 0x55, sizeof(dtb));
	memset(sig, 0x66, sizeof(sig));
	ramdisk_cpio = make_init_cpio(&ramdisk_cpio_len, 1);
	CHECK(nextsu_ramdisk_pack(ramdisk_cpio, ramdisk_cpio_len, "gzip",
				  &ramdisk_gz, &ramdisk_gz_len, err,
				  sizeof(err)) == 0, "gz ramdisk: %s", err);
	CHECK(nextsu_ramdisk_pack(ramdisk_cpio, ramdisk_cpio_len,
				  "lz4_legacy", &ramdisk_lz4,
				  &ramdisk_lz4_len, err,
				  sizeof(err)) == 0, "lz4 ramdisk: %s", err);
	kernel = make_kernel(&kernel_len, 6, 12, 16);

	for (v = 0; v <= 4; v++) {
		uint8_t *img, *out = NULL, *repatched = NULL;
		size_t img_len, out_len = 0, repatched_len = 0;
		struct nextsu_patch_result res, ires, rres;
		char in_err[256] = "";

		img = build_boot_image(v, kernel, kernel_len,
				       v == 3 ? ramdisk_lz4 : ramdisk_gz,
				       v == 3 ? ramdisk_lz4_len : ramdisk_gz_len,
				       v <= 2 ? second : NULL,
				       v <= 2 ? sizeof(second) : 0,
				       (v == 1 || v == 2) ? dtbo : NULL,
				       (v == 1 || v == 2) ? sizeof(dtbo) : 0,
				       v == 2 ? dtb : NULL,
				       v == 2 ? sizeof(dtb) : 0,
				       v == 4 ? sig : NULL,
				       v == 4 ? sizeof(sig) : 0,
				       &img_len);
		memset(&ires, 0, sizeof(ires));
		CHECK(nextsu_boot_inspect_memory(img, img_len, NULL, &ires,
						 in_err,
						 sizeof(in_err)) == 0,
		      "v%u inspect: %s", v, in_err);
		CHECK(ires.boot.header_version == v, "v%u header version", v);
		CHECK(ires.kernel_release[0] &&
		      strcmp(ires.detected_kmi, "android16-6.12") == 0,
		      "v%u detected kmi %s release %s", v,
		      ires.detected_kmi, ires.kernel_release);
		CHECK(ires.kernel_series[0] &&
		      strcmp(ires.kernel_series, "6.12") == 0,
		      "v%u series", v);
		CHECK(ires.patchable == 1, "v%u not patchable: %s", v,
		      ires.warning);
		CHECK(strcmp(ires.ramdisk_format,
			     v == 3 ? "lz4_legacy" : "gzip") == 0,
		      "v%u format %s", v, ires.ramdisk_format);
		CHECK(ires.has_kernel && ires.has_ramdisk, "v%u flags", v);

		memset(&res, 0, sizeof(res));
		CHECK(nextsu_boot_patch_memory(img, img_len, loader,
					       loader_len, module,
					       module_len, NULL, NULL,
					       &out, &out_len, &res,
					       err, sizeof(err)) == 0,
		      "v%u patch: %s", v, err);
		CHECK(res.target[0] &&
		      strcmp(res.target, "android16-6.12") == 0,
		      "v%u target %s", v, res.target);
		verify_patched(img, img_len, out, out_len, &res,
			       loader, loader_len, module, module_len,
			       dtbo, sizeof(dtbo), dtb, sizeof(dtb),
			       v == 4);
		CHECK(out_len == res.output_size, "v%u output size field", v);

		/* Repatch and ensure the original stock init is preserved. */
		memset(&rres, 0, sizeof(rres));
		CHECK(nextsu_boot_patch_memory(out, out_len, loader,
					       loader_len, module,
					       module_len, NULL, NULL,
					       &repatched, &repatched_len,
					       &rres, err,
					       sizeof(err)) == 0,
		      "v%u repatch: %s", v, err);
		CHECK(rres.already_patched == 1, "v%u repatch marker", v);
		verify_patched(out, out_len, repatched, repatched_len, &rres,
			       loader, loader_len, module, module_len,
			       dtbo, sizeof(dtbo), dtb, sizeof(dtb), 0);

		free(img);
		free(out);
		free(repatched);
	}

	free(kernel);
	free(ramdisk_gz);
	free(ramdisk_lz4);
	free(ramdisk_cpio);
	free(loader);
	free(module);
}

static void test_init_boot_and_gzip_kernel(void)
{
	size_t loader_len = 200, module_len = 96;
	uint8_t *loader = malloc(loader_len);
	uint8_t *module = malloc(module_len);
	uint8_t *cpio, *ramdisk = NULL;
	size_t cpio_len, ramdisk_len = 0;
	uint8_t *img, *out = NULL, *kernel_gz = NULL;
	size_t img_len, out_len = 0, kgz_len = 0;
	struct nextsu_patch_result res;
	char err[512] = "";
	static const char hint[] =
		"Linux version 5.10.198-android13-9-gabc (buildd@host) #1 SMP";

	make_fake_elf(loader, loader_len, 1);
	make_fake_elf(module, module_len, 0);
	cpio = make_init_cpio(&cpio_len, 1);
	CHECK(nextsu_ramdisk_pack(cpio, cpio_len, "gzip", &ramdisk,
				  &ramdisk_len, err, sizeof(err)) == 0,
	      "ramdisk gzip: %s", err);

	/* init_boot style v4: no kernel, ramdisk only. */
	img = build_boot_image(4, NULL, 0, ramdisk, ramdisk_len, NULL, 0,
			       NULL, 0, NULL, 0, NULL, 0, &img_len);
	CHECK(nextsu_boot_inspect_memory(img, img_len, NULL, &res, err,
					 sizeof(err)) == 0,
	      "init_boot inspect: %s", err);
	CHECK(res.detected == 0 && res.patchable == 1 &&
	      res.has_ramdisk && !res.has_kernel,
	      "init_boot inspect flags: detected=%d patchable=%d",
	      res.detected, res.patchable);
	memset(&res, 0, sizeof(res));
	CHECK(nextsu_boot_patch_memory(img, img_len, loader, loader_len,
				       module, module_len, NULL, NULL, &out,
				       &out_len, &res, err,
				       sizeof(err)) != 0,
	      "init_boot patched without KMI/hint");
	CHECK(strstr(err, "detect") != NULL || strstr(err, "KMI") != NULL,
	      "unexpected no-KMI error: %s", err);

	CHECK(nextsu_boot_inspect_memory(img, img_len, hint, &res, err,
					 sizeof(err)) == 0,
	      "init_boot hint inspect: %s", err);
	CHECK(res.detected && strcmp(res.kmi_source, "hint") == 0 &&
	      strcmp(res.kernel_series, "5.10") == 0 &&
	      strcmp(res.detected_kmi, "android13-5.10") == 0,
	      "init_boot hint detection: src=%s series=%s kmi=%s",
	      res.kmi_source, res.kernel_series, res.detected_kmi);
	memset(&res, 0, sizeof(res));
	CHECK(nextsu_boot_patch_memory(img, img_len, loader, loader_len,
				       module, module_len, NULL, hint, &out,
				       &out_len, &res, err,
				       sizeof(err)) == 0,
	      "init_boot hint patch: %s", err);
	CHECK(strcmp(res.target, "android13-5.10") == 0,
	      "init_boot target %s", res.target);
	CHECK(res.boot.kernel_size == 0, "kernel size should stay zero");
	verify_patched(img, img_len, out, out_len, &res, loader, loader_len,
		       module, module_len, NULL, 0, NULL, 0, 0);
	free(img);
	free(out);
	out = NULL;

	/* gzip-compressed kernel release detection and preservation. */
	{
		size_t klen;
		uint8_t *kernel = make_kernel(&klen, 6, 6, 15);

		CHECK(nextsu_ramdisk_pack(kernel, klen, "gzip", &kernel_gz,
					  &kgz_len, err,
					  sizeof(err)) == 0,
		      "gzip kernel: %s", err);
		free(kernel);
		img = build_boot_image(3, kernel_gz, kgz_len, ramdisk,
				       ramdisk_len, NULL, 0, NULL, 0, NULL,
				       0, NULL, 0, &img_len);
		memset(&res, 0, sizeof(res));
		CHECK(nextsu_boot_inspect_memory(img, img_len, NULL, &res,
						 err, sizeof(err)) == 0,
		      "gzip kernel inspect: %s", err);
		CHECK(res.detected && strcmp(res.kmi_source, "kernel") == 0 &&
		      strcmp(res.detected_kmi, "android15-6.6") == 0 &&
		      strcmp(res.kernel_series, "6.6") == 0,
		      "gzip kernel detection: src=%s kmi=%s series=%s",
		      res.kmi_source, res.detected_kmi,
		      res.kernel_series);
		memset(&res, 0, sizeof(res));
		CHECK(nextsu_boot_patch_memory(img, img_len, loader,
					       loader_len, module,
					       module_len, NULL, NULL,
					       &out, &out_len, &res, err,
					       sizeof(err)) == 0,
		      "gzip kernel patch: %s", err);
		verify_patched(img, img_len, out, out_len, &res, loader,
			       loader_len, module, module_len, NULL, 0, NULL,
			       0, 0);
	}
	free(img);
	free(out);
	free(kernel_gz);
	free(ramdisk);
	free(cpio);
	free(loader);
	free(module);
}

static void test_errors(void)
{
	size_t loader_len = 200, module_len = 96;
	uint8_t *loader = malloc(loader_len);
	uint8_t *module = malloc(module_len);
	uint8_t *cpio, *ramdisk_gz = NULL, *kernel;
	size_t cpio_len, ramdisk_gz_len = 0, kernel_len;
	uint8_t *img, *out = NULL;
	size_t img_len, out_len = 0;
	struct nextsu_patch_result res;
	char err[512] = "";
	uint8_t bad[96];

	make_fake_elf(loader, loader_len, 1);
	make_fake_elf(module, module_len, 0);
	cpio = make_init_cpio(&cpio_len, 1);
	CHECK(nextsu_ramdisk_pack(cpio, cpio_len, "gzip", &ramdisk_gz,
				  &ramdisk_gz_len, err, sizeof(err)) == 0,
	      "pack: %s", err);
	kernel = make_kernel(&kernel_len, 6, 12, 16);

	img = build_boot_image(3, kernel, kernel_len, ramdisk_gz,
			       ramdisk_gz_len, NULL, 0, NULL, 0, NULL, 0,
			       NULL, 0, &img_len);

	/* Invalid image. */
	CHECK(nextsu_boot_inspect_memory((const uint8_t *)"not an image", 12,
					 NULL, &res, err, sizeof(err)) != 0,
	      "bad magic accepted");

	/* Non-ELF loader / wrong-arch module. */
	CHECK(nextsu_boot_patch_memory(img, img_len, (const uint8_t *)"junk",
				       4, module, module_len, NULL, NULL,
				       &out, &out_len, &res, err,
				       sizeof(err)) != 0,
	      "bad loader accepted");
	memset(bad, 0, sizeof(bad));
	make_fake_elf(bad, sizeof(bad), 0);
	bad[18] = 62; /* EM_X86_64 */
	CHECK(nextsu_boot_patch_memory(img, img_len, loader, loader_len,
				       bad, sizeof(bad), NULL, NULL, &out,
				       &out_len, &res, err,
				       sizeof(err)) != 0,
	      "x86_64 module accepted");

	/* Mismatched target series. */
	CHECK(nextsu_boot_patch_memory(img, img_len, loader, loader_len,
				       module, module_len, "android14-6.1",
				       NULL, &out, &out_len, &res, err,
				       sizeof(err)) != 0,
	      "mismatched target accepted");
	CHECK(strstr(err, "does not match") != NULL,
	      "mismatch error unclear: %s", err);

	/* Unknown target. */
	CHECK(nextsu_boot_patch_memory(img, img_len, loader, loader_len,
				       module, module_len, "android99-9.9",
				       NULL, &out, &out_len, &res, err,
				       sizeof(err)) != 0,
	      "unknown target accepted");

	/* Alias target is accepted for 6.12. */
	memset(&res, 0, sizeof(res));
	CHECK(nextsu_boot_patch_memory(img, img_len, loader, loader_len,
				       module, module_len, "android15-6.12",
				       NULL, &out, &out_len, &res, err,
				       sizeof(err)) == 0,
	      "6.12 alias rejected: %s", err);
	CHECK(strcmp(res.target, "android15-6.12") == 0, "alias target");
	free(out);
	out = NULL;

	/* Kernel-only v4 boot image: inspect ok, patch fails cleanly. */
	{
		uint8_t *kimg = build_boot_image(4, kernel, kernel_len, NULL,
						 0, NULL, 0, NULL, 0, NULL,
						 0, NULL, 0, &img_len);
		uint64_t klen = img_len;

		CHECK(nextsu_boot_inspect_memory(kimg, img_len, NULL, &res,
						 err, sizeof(err)) == 0,
		      "kernel-only inspect: %s", err);
		CHECK(res.has_kernel && !res.has_ramdisk &&
		      res.patchable == 0 &&
		      strstr(res.warning, "no ramdisk") != NULL,
		      "kernel-only flags wrong: %s", res.warning);
		CHECK(nextsu_boot_patch_memory(kimg, img_len, loader,
					       loader_len, module,
					       module_len, NULL, NULL, &out,
					       &out_len, &res, err,
					       sizeof(err)) != 0,
		      "kernel-only patch accepted");
		free(kimg);
		(void)klen;
	}

	/* Unsupported ramdisk compression (zstd magic). */
	{
		static const uint8_t zstd[] = { 0x28, 0xb5, 0x2f, 0xfd, 0, 0, 0, 0,
						0, 0, 0, 0, 0, 0, 0, 0 };
		uint8_t *zimg = build_boot_image(3, kernel, kernel_len,
						 zstd, sizeof(zstd), NULL, 0,
						 NULL, 0, NULL, 0, NULL, 0,
						 &img_len);

		CHECK(nextsu_boot_inspect_memory(zimg, img_len, NULL, &res,
						 err, sizeof(err)) == 0,
		      "zstd inspect header: %s", err);
		CHECK(res.patchable == 0 &&
		      strstr(res.warning, "zstd") != NULL &&
		      strcmp(res.ramdisk_format, "unsupported") == 0,
		      "zstd inspect warning: %s", res.warning);
		CHECK(nextsu_boot_patch_memory(zimg, img_len, loader,
					       loader_len, module,
					       module_len, NULL, NULL, &out,
					       &out_len, &res, err,
					       sizeof(err)) != 0,
		      "zstd patch accepted");
		free(zimg);
	}

	/* Ramdisk cpio without /init. */
	{
		uint8_t *nocpio = make_init_cpio(&cpio_len, 0);
		uint8_t *noram = NULL;
		size_t noram_len = 0;
		uint8_t *noimg;

		CHECK(nextsu_ramdisk_pack(nocpio, cpio_len, "gzip", &noram,
					  &noram_len, err, sizeof(err)) == 0,
		      "pack no-init: %s", err);
		noimg = build_boot_image(3, kernel, kernel_len, noram,
					 noram_len, NULL, 0, NULL, 0, NULL,
					 0, NULL, 0, &img_len);
		CHECK(nextsu_boot_inspect_memory(noimg, img_len, NULL, &res,
						 err, sizeof(err)) == 0,
		      "no-init inspect: %s", err);
		CHECK(res.patchable == 0 &&
		      strstr(res.warning, "no /init") != NULL,
		      "no-init warning: %s", res.warning);
		CHECK(nextsu_boot_patch_memory(noimg, img_len, loader,
					       loader_len, module,
					       module_len, NULL, NULL, &out,
					       &out_len, &res, err,
					       sizeof(err)) != 0,
		      "no-init patch accepted");
		free(noimg);
		free(noram);
		free(nocpio);
	}

	/* Truncated image. */
	CHECK(nextsu_boot_inspect_memory(img, 100, NULL, &res, err,
					 sizeof(err)) != 0,
	      "truncated image accepted");

	free(img);
	free(kernel);
	free(ramdisk_gz);
	free(cpio);
	free(loader);
	free(module);
}

static int write_file(const char *path, const void *data, size_t len)
{
	FILE *f = fopen(path, "wb");
	size_t n;

	if (!f)
		return -1;
	n = fwrite(data, 1, len, f);
	fclose(f);
	return n == len ? 0 : -1;
}

static void test_file_api(void)
{
	char dir[] = "/tmp/nextsu-patch-test.XXXXXX";
	char in_path[256], out_path[256], loader_path[256], module_path[256];
	size_t loader_len = 200, module_len = 96;
	uint8_t *loader = malloc(loader_len);
	uint8_t *module = malloc(module_len);
	uint8_t *cpio, *ramdisk = NULL, *kernel, *img;
	size_t cpio_len, ramdisk_len = 0, kernel_len, img_len;
	char err[512] = "";
	struct nextsu_patch_result res;
	struct stat st;

	if (!mkdtemp(dir)) {
		CHECK(0, "mkdtemp failed: %s", strerror(errno));
		free(loader);
		free(module);
		return;
	}
	snprintf(in_path, sizeof(in_path), "%s/boot.img", dir);
	snprintf(out_path, sizeof(out_path), "%s/patched.img", dir);
	snprintf(loader_path, sizeof(loader_path), "%s/loader", dir);
	snprintf(module_path, sizeof(module_path), "%s/module.ko", dir);
	make_fake_elf(loader, loader_len, 1);
	make_fake_elf(module, module_len, 0);
	cpio = make_init_cpio(&cpio_len, 1);
	CHECK(nextsu_ramdisk_pack(cpio, cpio_len, "gzip", &ramdisk,
				  &ramdisk_len, err, sizeof(err)) == 0,
	      "file pack: %s", err);
	kernel = make_kernel(&kernel_len, 5, 15, 14);
	img = build_boot_image(4, kernel, kernel_len, ramdisk, ramdisk_len,
			       NULL, 0, NULL, 0, NULL, 0, NULL, 0, &img_len);
	CHECK(write_file(in_path, img, img_len) == 0, "write boot");
	CHECK(write_file(loader_path, loader, loader_len) == 0, "write loader");
	CHECK(write_file(module_path, module, module_len) == 0, "write module");

	CHECK(nextsu_boot_inspect_file(in_path, NULL, &res, err,
				       sizeof(err)) == 0,
	      "inspect file: %s", err);
	CHECK(strcmp(res.detected_kmi, "android14-5.15") == 0,
	      "file detected kmi %s", res.detected_kmi);
	memset(&res, 0, sizeof(res));
	CHECK(nextsu_boot_patch_file(in_path, out_path, loader_path,
				     module_path, NULL, NULL, &res, err,
				     sizeof(err)) == 0,
	      "patch file: %s", err);
	CHECK(stat(out_path, &st) == 0 && (uint64_t)st.st_size ==
	      res.output_size, "output file size");
	CHECK(nextsu_boot_inspect_file(out_path, NULL, &res, err,
				       sizeof(err)) == 0,
	      "inspect patched file: %s", err);
	CHECK(res.already_patched == 1 && res.patchable == 1,
	      "patched file flags");
	/* In-place patch must be refused and leave the input intact. */
	CHECK(nextsu_boot_patch_file(in_path, in_path, loader_path,
				     module_path, NULL, NULL, &res, err,
				     sizeof(err)) != 0,
	      "in-place patch accepted");
	CHECK(stat(in_path, &st) == 0 && (uint64_t)st.st_size == img_len,
	      "input modified by rejected in-place patch");

	unlink(out_path);
	unlink(in_path);
	unlink(loader_path);
	unlink(module_path);
	rmdir(dir);
	free(img);
	free(kernel);
	free(ramdisk);
	free(cpio);
	free(loader);
	free(module);
}

static int emit_fixture(const char *dir)
{
	char boot_path[256], loader_path[256], module_path[256];
	size_t loader_len = 200, module_len = 96;
	uint8_t *loader = malloc(loader_len);
	uint8_t *module = malloc(module_len);
	uint8_t *cpio, *ramdisk = NULL, *kernel, *img;
	size_t cpio_len, ramdisk_len = 0, kernel_len, img_len;
	char err[512] = "";
	int rc = 1;

	if (!loader || !module) {
		fprintf(stderr, "out of memory\n");
		goto out_free;
	}
	make_fake_elf(loader, loader_len, 1);
	memcpy(loader + 120, "LOADER-CLI", 10);
	make_fake_elf(module, module_len, 0);
	memcpy(module + 80, "MOD-CLI", 7);
	cpio = make_init_cpio(&cpio_len, 1);
	if (!cpio) {
		fprintf(stderr, "cpio allocation failed\n");
		goto out_free;
	}
	if (nextsu_ramdisk_pack(cpio, cpio_len, "gzip", &ramdisk,
				&ramdisk_len, err, sizeof(err)) != 0) {
		fprintf(stderr, "fixture ramdisk pack: %s\n", err);
		free(cpio);
		goto out_free;
	}
	free(cpio);
	kernel = make_kernel(&kernel_len, 6, 12, 16);
	img = build_boot_image(4, kernel, kernel_len, ramdisk, ramdisk_len,
			       NULL, 0, NULL, 0, NULL, 0, NULL, 0,
			       &img_len);
	free(kernel);

	snprintf(boot_path, sizeof(boot_path), "%s/boot.img", dir);
	snprintf(loader_path, sizeof(loader_path), "%s/loader", dir);
	snprintf(module_path, sizeof(module_path), "%s/module.ko", dir);
	if (write_file(boot_path, img, img_len) != 0 ||
	    write_file(loader_path, loader, loader_len) != 0 ||
	    write_file(module_path, module, module_len) != 0) {
		fprintf(stderr, "could not write fixture files in %s: %s\n",
			dir, strerror(errno));
		free(img);
		free(ramdisk);
		goto out_free;
	}
	free(img);
	free(ramdisk);
	rc = 0;
out_free:
	free(loader);
	free(module);
	return rc;
}

int main(int argc, char **argv)
{
	if (argc == 3 && strcmp(argv[1], "--emit-fixture") == 0)
		return emit_fixture(argv[2]);
	test_lz4();
	test_cpio_and_ramdisk();
	test_kmi();
	test_boot_versions();
	test_init_boot_and_gzip_kernel();
	test_errors();
	test_file_api();

	if (failures) {
		fprintf(stderr, "patcher tests: %d failure(s)\n", failures);
		return 1;
	}
	printf("patcher tests: all passed\n");
	return 0;
}
