/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * High-level boot image inspection and patching.
 * Ramdisk injection: /init -> loader, original moved to /init.nextsu.orig,
 * module installed as /nextsu/nextsu.ko.
 */
#include "patch.h"
#include "kmi.h"
#include "ramdisk.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef MAP_FAILED
#define MAP_FAILED ((void *)-1)
#endif

#define NEXTSU_ELF_MACHINE_AARCH64 183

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

static void append_warning(struct nextsu_patch_result *res, const char *msg)
{
	size_t have = strlen(res->warning);

	if (!msg || !*msg)
		return;
	if (have + 2 >= sizeof(res->warning))
		return;
	if (have) {
		res->warning[have++] = ';';
		res->warning[have++] = ' ';
		res->warning[have] = '\0';
	}
	snprintf(res->warning + have, sizeof(res->warning) - have, "%s", msg);
}

static uint32_t rd32_le(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int looks_compressed(const uint8_t *p, size_t len)
{
	if (len >= 2 && p[0] == 0x1f && p[1] == 0x8b)
		return 1;
	if (len >= 4 && p[0] == 0x02 && p[1] == 0x21 &&
	    p[2] == 0x4c && p[3] == 0x18)
		return 1;
	return 0;
}

static void detect_kernel_release(const uint8_t *img,
				  const struct nextsu_boot_info *boot,
				  const char *hint_release,
				  struct nextsu_patch_result *res)
{
	res->kernel_release[0] = '\0';
	res->kernel_series[0] = '\0';
	res->detected_kmi[0] = '\0';
	res->kmi_source[0] = '\0';
	res->detected = 0;

	if (boot->kernel_size > 0) {
		const uint8_t *k = img + boot->kernel_offset;
		size_t klen = boot->kernel_size;

		if (nextsu_kmi_scan_kernel(k, klen, res->kernel_release,
					   sizeof(res->kernel_release))) {
			snprintf(res->kmi_source, sizeof(res->kmi_source),
				 "kernel");
		} else if (looks_compressed(k, klen)) {
			uint8_t *dec = NULL;
			size_t declen = 0;
			char fmt[16], derr[128];

			if (nextsu_decompress_blob(k, klen, &dec, &declen,
						   fmt, sizeof(fmt),
						   derr, sizeof(derr)) == 0) {
				if (nextsu_kmi_scan_kernel(dec, declen,
						res->kernel_release,
						sizeof(res->kernel_release)))
					snprintf(res->kmi_source,
						 sizeof(res->kmi_source),
						 "kernel");
				free(dec);
			}
		}
	}

	if (!res->kernel_release[0] && hint_release && *hint_release) {
		if (nextsu_kmi_scan_hint(hint_release, res->kernel_release,
					 sizeof(res->kernel_release)))
			snprintf(res->kmi_source, sizeof(res->kmi_source),
				 "hint");
	}

	if (res->kernel_release[0]) {
		res->detected = 1;
		nextsu_kmi_from_release(res->kernel_release,
					res->kernel_series,
					sizeof(res->kernel_series),
					res->detected_kmi,
					sizeof(res->detected_kmi));
	}
}


static int validate_elf(const uint8_t *data, size_t len, int is_loader,
			char *err, size_t errlen)
{
	uint16_t machine, type;
	uint64_t phoff;
	uint16_t phentsize, phnum, i;

	if (len < 64 || data[0] != 0x7f || data[1] != 'E' ||
	    data[2] != 'L' || data[3] != 'F') {
		set_err(err, errlen, "not an ELF file");
		return -1;
	}
	if (data[4] != 2 || data[5] != 1) {
		set_err(err, errlen, "ELF is not 64-bit little-endian");
		return -1;
	}
	machine = (uint16_t)(data[18] | (data[19] << 8));
	type = (uint16_t)(data[16] | (data[17] << 8));
	if (machine != NEXTSU_ELF_MACHINE_AARCH64) {
		set_err(err, errlen,
			"ELF is not AArch64 (e_machine=%u)", machine);
		return -1;
	}
	if (is_loader) {
		if (type != 2 && type != 3) {
			set_err(err, errlen,
				"loader must be an executable ELF (e_type=%u)",
				type);
			return -1;
		}
		phoff = (uint64_t)rd32_le(data + 32) |
			((uint64_t)rd32_le(data + 36) << 32);
		phentsize = (uint16_t)(data[54] | (data[55] << 8));
		phnum = (uint16_t)(data[56] | (data[57] << 8));
		if (phoff > len || (uint64_t)phentsize * phnum >
		    len - (size_t)phoff) {
			set_err(err, errlen, "loader ELF program headers are invalid");
			return -1;
		}
		for (i = 0; i < phnum; i++) {
			const uint8_t *ph = data + (size_t)phoff +
					    (size_t)i * phentsize;
			uint32_t ptype = rd32_le(ph);

			if (ptype == 3) { /* PT_INTERP */
				set_err(err, errlen,
					"loader must be statically linked (PT_INTERP found)");
				return -1;
			}
		}
	} else {
		if (type != 1) {
			set_err(err, errlen,
				"kernel module must be a relocatable ELF (e_type=%u)",
				type);
			return -1;
		}
	}
	return 0;
}

int nextsu_boot_inspect_memory(const uint8_t *img, size_t len,
			       const char *hint_release,
			       struct nextsu_patch_result *res,
			       char *err, size_t errlen)
{
	struct nextsu_boot_info boot;
	char tmp[256];

	memset(res, 0, sizeof(*res));
	if (nextsu_boot_parse(img, len, &boot, err, errlen) != 0)
		return -1;
	res->boot = boot;
	res->input_size = len;
	res->has_kernel = boot.kernel_size > 0;
	res->has_ramdisk = boot.ramdisk_size > 0;

	detect_kernel_release(img, &boot, hint_release, res);
	if (res->detected && !res->detected_kmi[0]) {
		if (res->kernel_series[0])
			snprintf(tmp, sizeof(tmp),
				 "Linux %s is not in the supported 5.10-6.18 ACK matrix",
				 res->kernel_series);
		else
			snprintf(tmp, sizeof(tmp),
				 "unrecognized kernel release string");
		append_warning(res, tmp);
	}

	if (boot.ramdisk_size == 0) {
		append_warning(res,
			"image has no ramdisk (Android 13+ split boot: select init_boot.img to patch the ramdisk)");
		return 0;
	}

	{
		uint8_t *cpio = NULL;
		size_t cpio_len = 0;
		char fmt[16] = "";
		struct nextsu_ramdisk_info rinfo;

		if (nextsu_ramdisk_unpack(img + boot.ramdisk_offset,
					  boot.ramdisk_size,
					  &cpio, &cpio_len, fmt, sizeof(fmt),
					  tmp, sizeof(tmp)) != 0) {
			append_warning(res, tmp);
			snprintf(res->ramdisk_format,
				 sizeof(res->ramdisk_format), "unsupported");
			return 0;
		}
		snprintf(res->ramdisk_format, sizeof(res->ramdisk_format),
			 "%s", fmt);
		if (nextsu_cpio_inspect(cpio, cpio_len, &rinfo,
					tmp, sizeof(tmp)) != 0) {
			append_warning(res, tmp);
			free(cpio);
			return 0;
		}
		res->cpio_entries = rinfo.entries;
		res->already_patched = rinfo.already_patched;
		if (!rinfo.has_init) {
			append_warning(res,
				"ramdisk has no /init entry to wrap");
		} else {
			res->patchable = 1;
		}
		free(cpio);
	}
	return 0;
}

struct mapped_file {
	void *data;
	size_t len;
};

static int map_file(const char *path, size_t max_len,
		    struct mapped_file *m, struct stat *st_out,
		    char *err, size_t errlen)
{
	struct stat st;
	void *p;
	int fd;

	memset(m, 0, sizeof(*m));
	if (!path || !*path) {
		set_err(err, errlen, "empty input path");
		return -1;
	}
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		set_err(err, errlen, "cannot open %s: %s", path,
			strerror(errno));
		return -1;
	}
	if (fstat(fd, &st) != 0) {
		set_err(err, errlen, "cannot stat %s: %s", path,
			strerror(errno));
		close(fd);
		return -1;
	}
	if (!S_ISREG(st.st_mode)) {
		set_err(err, errlen, "%s is not a regular file", path);
		close(fd);
		return -1;
	}
	if (st.st_size <= 0) {
		set_err(err, errlen, "%s is empty", path);
		close(fd);
		return -1;
	}
	if ((uint64_t)st.st_size > max_len) {
		set_err(err, errlen, "%s exceeds size limit", path);
		close(fd);
		return -1;
	}
	p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (p == MAP_FAILED) {
		set_err(err, errlen, "cannot map %s: %s", path,
			strerror(errno));
		return -1;
	}
	m->data = p;
	m->len = (size_t)st.st_size;
	if (st_out)
		*st_out = st;
	return 0;
}

static void unmap_file(struct mapped_file *m)
{
	if (m->data && m->data != MAP_FAILED)
		munmap(m->data, m->len);
	m->data = NULL;
	m->len = 0;
}

int nextsu_boot_inspect_file(const char *path, const char *hint_release,
			     struct nextsu_patch_result *res,
			     char *err, size_t errlen)
{
	struct mapped_file m;
	int rc;

	if (map_file(path, NEXTSU_PATCH_MAX_BOOT_SIZE, &m, NULL,
		     err, errlen) != 0)
		return -1;
	rc = nextsu_boot_inspect_memory(m.data, m.len, hint_release,
				       res, err, errlen);
	unmap_file(&m);
	return rc;
}

struct mem_sink {
	uint8_t *buf;
	size_t len;
	size_t cap;
};

static int mem_sink_write(void *ctx, const void *data, size_t len)
{
	struct mem_sink *s = ctx;
	size_t ncap;
	uint8_t *n;

	if (len > SIZE_MAX - s->len)
		return -1;
	if (s->len + len > s->cap) {
		ncap = s->cap ? s->cap : 65536;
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

static int prepare_patched_ramdisk(const uint8_t *img, size_t len,
				   const uint8_t *loader, size_t loader_len,
				   const uint8_t *module, size_t module_len,
				   const char *target_override,
				   const char *hint_release,
				   struct nextsu_patch_result *res,
				   uint8_t **new_ramdisk,
				   size_t *new_ramdisk_len,
				   char *err, size_t errlen)
{
	const struct nextsu_kmi_target *t;
	char chosen[32];
	char tmp[256];
	uint8_t *cpio = NULL;
	size_t cpio_len = 0;
	uint8_t *patched_cpio = NULL;
	size_t patched_len = 0;
	uint8_t *packed = NULL;
	size_t packed_len = 0;
	int was_patched = 0;
	uint32_t entries = 0;

	if (nextsu_boot_inspect_memory(img, len, hint_release, res,
				       err, errlen) != 0)
		return -1;
	if (validate_elf(loader, loader_len, 1, err, errlen) != 0)
		return -1;
	if (validate_elf(module, module_len, 0, err, errlen) != 0)
		return -1;
	if (!res->has_ramdisk) {
		set_err(err, errlen,
			"image has no ramdisk; on Android 13+ select init_boot.img (or another image containing the generic ramdisk)");
		return -1;
	}
	if (!res->patchable) {
		set_err(err, errlen, "ramdisk is not patchable: %s",
			res->warning[0] ? res->warning : "unsupported format");
		return -1;
	}

	chosen[0] = '\0';
	if (target_override && *target_override)
		snprintf(chosen, sizeof(chosen), "%s", target_override);
	else if (res->detected_kmi[0])
		snprintf(chosen, sizeof(chosen), "%s", res->detected_kmi);
	if (!chosen[0]) {
		set_err(err, errlen,
			"could not detect the KMI; select a target module explicitly");
		return -1;
	}
	t = nextsu_kmi_find_target(chosen);
	if (!t) {
		set_err(err, errlen, "unknown KMI target: %s", chosen);
		return -1;
	}
	if (res->kernel_series[0] &&
	    strcmp(t->series, res->kernel_series) != 0) {
		set_err(err, errlen,
			"target %s (Linux %s) does not match detected kernel series %s",
			chosen, t->series, res->kernel_series);
		return -1;
	}
	snprintf(res->target, sizeof(res->target), "%s", chosen);

	if (nextsu_ramdisk_unpack(img + res->boot.ramdisk_offset,
				  res->boot.ramdisk_size,
				  &cpio, &cpio_len, res->ramdisk_format,
				  sizeof(res->ramdisk_format),
				  tmp, sizeof(tmp)) != 0) {
		set_err(err, errlen, "cannot unpack ramdisk: %s", tmp);
		return -1;
	}
	if (nextsu_ramdisk_inject(cpio, cpio_len, loader, loader_len,
				  module, module_len, &patched_cpio,
				  &patched_len, &was_patched, &entries,
				  tmp, sizeof(tmp)) != 0) {
		set_err(err, errlen, "cannot inject loader/module: %s", tmp);
		free(cpio);
		return -1;
	}
	free(cpio);
	if (nextsu_ramdisk_pack(patched_cpio, patched_len,
				res->ramdisk_format, &packed, &packed_len,
				tmp, sizeof(tmp)) != 0) {
		set_err(err, errlen, "cannot repack ramdisk: %s", tmp);
		free(patched_cpio);
		return -1;
	}
	free(patched_cpio);
	if (packed_len > UINT32_MAX) {
		set_err(err, errlen, "repacked ramdisk is too large");
		free(packed);
		return -1;
	}
	*new_ramdisk = packed;
	*new_ramdisk_len = packed_len;
	res->output_ramdisk_size = (uint32_t)packed_len;
	res->cpio_entries = entries;
	res->already_patched = was_patched;
	return 0;
}

int nextsu_boot_patch_memory(const uint8_t *img, size_t len,
			     const uint8_t *loader, size_t loader_len,
			     const uint8_t *module, size_t module_len,
			     const char *target_override,
			     const char *hint_release,
			     uint8_t **out, size_t *out_len,
			     struct nextsu_patch_result *res,
			     char *err, size_t errlen)
{
	uint8_t *new_ramdisk = NULL;
	size_t new_ramdisk_len = 0;
	struct mem_sink sink = {0};
	int stripped = 0;

	if (prepare_patched_ramdisk(img, len, loader, loader_len,
				    module, module_len, target_override,
				    hint_release, res, &new_ramdisk,
				    &new_ramdisk_len, err, errlen) != 0)
		return -1;
	if (nextsu_boot_repack_stream(img, len, &res->boot,
				      new_ramdisk, new_ramdisk_len,
				      mem_sink_write, &sink, &stripped,
				      err, errlen) != 0) {
		free(new_ramdisk);
		free(sink.buf);
		return -1;
	}
	free(new_ramdisk);
	res->signature_stripped = stripped;
	res->output_size = sink.len;
	if (stripped)
		append_warning(res,
			"v4 boot signature removed; re-sign the image or disable verification before flashing");
	*out = sink.buf;
	*out_len = sink.len;
	return 0;
}

struct file_sink {
	FILE *fp;
};

static int file_sink_write(void *ctx, const void *data, size_t len)
{
	struct file_sink *s = ctx;

	if (len == 0)
		return 0;
	return fwrite(data, 1, len, s->fp) == len ? 0 : -1;
}

int nextsu_boot_patch_file(const char *in_path, const char *out_path,
			   const char *loader_path, const char *module_path,
			   const char *target_override,
			   const char *hint_release,
			   struct nextsu_patch_result *res,
			   char *err, size_t errlen)
{
	struct mapped_file in;
	struct stat st_in, st_out;
	struct file_sink sink;
	FILE *out = NULL;
	uint8_t *loader = NULL, *module = NULL;
	size_t loader_len = 0, module_len = 0;
	uint8_t *new_ramdisk = NULL;
	size_t new_ramdisk_len = 0;
	int stripped = 0;
	int rc = -1;
	char tmp[256];

	memset(res, 0, sizeof(*res));
	if (!out_path || !*out_path) {
		set_err(err, errlen, "empty output path");
		return -1;
	}
	if (map_file(in_path, NEXTSU_PATCH_MAX_BOOT_SIZE, &in, &st_in,
		     err, errlen) != 0)
		return -1;
	if (stat(out_path, &st_out) == 0 &&
	    st_out.st_dev == st_in.st_dev && st_out.st_ino == st_in.st_ino) {
		set_err(err, errlen,
			"refusing to overwrite the input image in place; choose a new output file");
		goto out_unmap;
	}
	if (nextsu_patch_read_file(loader_path, &loader, &loader_len,
				   NEXTSU_PATCH_MAX_LOADER_SIZE,
				   err, errlen) != 0)
		goto out_unmap;
	if (nextsu_patch_read_file(module_path, &module, &module_len,
				   NEXTSU_PATCH_MAX_MODULE_SIZE,
				   err, errlen) != 0)
		goto out_unmap;

	if (prepare_patched_ramdisk(in.data, in.len, loader, loader_len,
				    module, module_len, target_override,
				    hint_release, res, &new_ramdisk,
				    &new_ramdisk_len, err, errlen) != 0)
		goto out_unmap;

	out = fopen(out_path, "wb");
	if (!out) {
		set_err(err, errlen, "cannot create %s: %s", out_path,
			strerror(errno));
		goto out_unmap;
	}
	sink.fp = out;
	if (nextsu_boot_repack_stream(in.data, in.len, &res->boot,
				      new_ramdisk, new_ramdisk_len,
				      file_sink_write, &sink, &stripped,
				      tmp, sizeof(tmp)) != 0) {
		set_err(err, errlen, "cannot write %s: %s", out_path, tmp);
		fclose(out);
		out = NULL;
		unlink(out_path);
		goto out_unmap;
	}
	if (fflush(out) != 0) {
		set_err(err, errlen, "cannot flush %s: %s", out_path,
			strerror(errno));
		fclose(out);
		out = NULL;
		unlink(out_path);
		goto out_unmap;
	}
	if (fclose(out) != 0) {
		set_err(err, errlen, "cannot close %s: %s", out_path,
			strerror(errno));
		out = NULL;
		unlink(out_path);
		goto out_unmap;
	}
	out = NULL;
	{
		struct stat st;
		if (stat(out_path, &st) == 0)
			res->output_size = (uint64_t)st.st_size;
	}
	res->signature_stripped = stripped;
	if (stripped)
		append_warning(res,
			"v4 boot signature removed; re-sign the image or disable verification before flashing");
	rc = 0;

out_unmap:
	free(new_ramdisk);
	free(loader);
	free(module);
	unmap_file(&in);
	if (rc != 0 && !err[0])
		set_err(err, errlen, "boot image patch failed");
	return rc;
}
