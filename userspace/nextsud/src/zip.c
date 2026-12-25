/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal safe ZIP extractor for NextSU module archives.
 * Supports stored (0) and deflate (8) entries, rejects zip64, encrypted
 * entries, symlinks and path traversal.  Uses zlib for deflate.
 */
#define _GNU_SOURCE
#include "nextsud.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define ZIP_MAX_ARCHIVE_SIZE (512ULL * 1024 * 1024)
#define ZIP_MAX_FILE_SIZE (128ULL * 1024 * 1024)
#define ZIP_MAX_TOTAL_SIZE (1024ULL * 1024 * 1024)

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int fail(char **errmsg, const char *msg)
{
	if (errmsg)
		*errmsg = strdup(msg);
	return -EINVAL;
}

static int sanitize_name(const uint8_t *name, size_t len, char *out, size_t outsz,
			 bool *is_dir, char **errmsg)
{
	size_t i, o = 0;

	if (len == 0 || len > 1024)
		return fail(errmsg, "zip: invalid entry name length");
	if (name[0] == '/')
		return fail(errmsg, "zip: absolute entry path rejected");
	*is_dir = name[len - 1] == '/';

	i = 0;
	while (i < len) {
		size_t start = i, comp_len;
		while (i < len && name[i] != '/') {
			if (name[i] == '\\' || name[i] == '\0')
				return fail(errmsg, "zip: invalid character in entry path");
			i++;
		}
		comp_len = i - start;
		if (comp_len == 0) {
			/* collapse duplicate slashes */
		} else if (comp_len == 1 && name[start] == '.') {
			/* skip "." */
		} else if (comp_len == 2 && name[start] == '.' && name[start + 1] == '.') {
			return fail(errmsg, "zip: path traversal entry rejected");
		} else {
			if (o && o + 1 < outsz)
				out[o++] = '/';
			if (o + comp_len >= outsz)
				return fail(errmsg, "zip: entry path too long");
			memcpy(out + o, name + start, comp_len);
			o += comp_len;
		}
		if (i < len && name[i] == '/')
			i++;
	}
	if (o == 0) {
		if (*is_dir) {
			out[0] = '\0';
			return 0;
		}
		return fail(errmsg, "zip: empty entry path");
	}
	out[o] = '\0';
	return 0;
}

static int write_plain(int out, const uint8_t *src, size_t len)
{
	return nextsu_write_all(out, src, len);
}

static int extract_entry_file(const uint8_t *data, size_t size, uint32_t lho,
			      uint16_t method, uint32_t csize, uint32_t usize,
			      const char *dest, mode_t mode, char **errmsg)
{
	char parent[NEXTSUD_PATH_MAX];
	int out = -1, ret = 0;
	const uint8_t *in;
	uint16_t nlen, elen;
	uint64_t data_off;

	if (usize > ZIP_MAX_FILE_SIZE)
		return fail(errmsg, "zip: entry too large");
	if ((uint64_t)lho + 30 > size || rd32(data + lho) != 0x04034b50)
		return fail(errmsg, "zip: bad local header");
	nlen = rd16(data + lho + 26);
	elen = rd16(data + lho + 28);
	data_off = (uint64_t)lho + 30 + nlen + elen;
	if (data_off + csize > size)
		return fail(errmsg, "zip: entry data out of bounds");
	in = data + data_off;

	snprintf(parent, sizeof(parent), "%s", dest);
	char *slash = strrchr(parent, '/');
	if (slash) {
		*slash = '\0';
		ret = nextsu_mkdir_p(parent, 0755);
		if (ret) {
			if (errmsg)
				*errmsg = strdup("zip: cannot create parent directory");
			return ret;
		}
	}
	out = open(dest, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (out < 0) {
		if (errmsg)
			*errmsg = strdup("zip: cannot create destination file");
		return -errno;
	}

	if (method == 0) {
		if (csize != usize) {
			ret = fail(errmsg, "zip: stored entry size mismatch");
			goto out;
		}
		ret = write_plain(out, in, csize);
		if (ret && errmsg)
			*errmsg = strdup("zip: write failed");
	} else if (method == 8) {
		z_stream zs;
		uint8_t obuf[65536];
		size_t in_left = csize;
		const uint8_t *in_ptr = in;
		uint64_t total_out = 0;
		int zr;

		memset(&zs, 0, sizeof(zs));
		if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
			ret = fail(errmsg, "zip: inflateInit failed");
			goto out;
		}
		for (;;) {
			zs.next_in = (Bytef *)in_ptr;
			zs.avail_in = (uInt)(in_left > 0x40000000U ? 0x40000000U : in_left);
			do {
				zs.next_out = obuf;
				zs.avail_out = sizeof(obuf);
				zr = inflate(&zs, Z_NO_FLUSH);
				if (zr != Z_OK && zr != Z_STREAM_END) {
					inflateEnd(&zs);
					ret = fail(errmsg, "zip: corrupt deflate stream");
					goto out;
				}
				size_t have = sizeof(obuf) - zs.avail_out;
				if (have) {
					ret = write_plain(out, obuf, have);
					if (ret) {
						if (errmsg)
							*errmsg = strdup("zip: write failed");
						inflateEnd(&zs);
						goto out;
					}
					total_out += have;
					if (total_out > ZIP_MAX_FILE_SIZE) {
						inflateEnd(&zs);
						ret = fail(errmsg, "zip: inflated size limit exceeded");
						goto out;
					}
				}
			} while (zs.avail_out == 0 && zr != Z_STREAM_END);
			in_left -= zs.next_in - in_ptr;
			in_ptr = zs.next_in;
			if (zr == Z_STREAM_END)
				break;
			if (in_left == 0) {
				inflateEnd(&zs);
				ret = fail(errmsg, "zip: truncated deflate stream");
				goto out;
			}
		}
		uint64_t consumed = zs.total_in;
		inflateEnd(&zs);
		if (consumed != csize || total_out != usize) {
			ret = fail(errmsg, "zip: size mismatch after inflate");
			goto out;
		}
	} else {
		ret = fail(errmsg, "zip: unsupported compression method");
		goto out;
	}

	if (fchmod(out, mode & 0777) < 0) {
		/* non fatal */
	}
out:
	if (close(out) < 0 && ret == 0)
		ret = -errno;
	if (ret)
		unlink(dest);
	return ret;
}

int nextsu_zip_extract(const char *zip_path, const char *dest_dir, char **errmsg)
{
	int fd = -1, ret = 0;
	struct stat st;
	uint8_t *data = NULL;
	size_t size, eocd_pos, cd_off, cd_size, p;
	unsigned entries, i;
	uint64_t total_out = 0;

	if (errmsg)
		*errmsg = NULL;
	fd = open(zip_path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		if (errmsg)
			*errmsg = strdup("zip: cannot open archive");
		return -errno;
	}
	if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
		if (errmsg)
			*errmsg = strdup("zip: not a regular file");
		ret = -EINVAL;
		goto out;
	}
	if (st.st_size < 22 || (uint64_t)st.st_size > ZIP_MAX_ARCHIVE_SIZE) {
		if (errmsg)
			*errmsg = strdup("zip: archive size out of range");
		ret = -EINVAL;
		goto out;
	}
	size = (size_t)st.st_size;
	data = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	if (data == MAP_FAILED) {
		data = NULL;
		if (errmsg)
			*errmsg = strdup("zip: mmap failed");
		ret = -errno;
		goto out;
	}

	/* Locate end-of-central-directory record. */
	for (eocd_pos = size - 22;; eocd_pos--) {
		if (rd32(data + eocd_pos) == 0x06054b50U) {
			uint16_t clen = rd16(data + eocd_pos + 20);
			if (eocd_pos + 22 + clen == size)
				break;
		}
		if (eocd_pos == 0 || size - 22 - eocd_pos >= 65535) {
			ret = fail(errmsg, "zip: end of central directory not found");
			goto out;
		}
	}
	entries = rd16(data + eocd_pos + 10);
	cd_size = rd32(data + eocd_pos + 12);
	cd_off = rd32(data + eocd_pos + 16);
	if (entries == 0xFFFF || cd_size == 0xFFFFFFFFU || cd_off == 0xFFFFFFFFU) {
		ret = fail(errmsg, "zip: zip64 archives are not supported");
		goto out;
	}
	if (entries == 0) {
		ret = fail(errmsg, "zip: archive is empty");
		goto out;
	}
	if (cd_off > size || cd_size > size - cd_off || cd_off + cd_size > eocd_pos) {
		ret = fail(errmsg, "zip: invalid central directory bounds");
		goto out;
	}

	p = cd_off;
	for (i = 0; i < entries; i++) {
		uint16_t made_by, flags, method, nlen, elen, clen;
		uint32_t csize, usize, extattr, lho;
		const uint8_t *name;
		char rel[NEXTSUD_PATH_MAX], dest[NEXTSUD_PATH_MAX];
		bool is_dir;
		mode_t mode = 0644;

		if (p + 46 > cd_off + cd_size || rd32(data + p) != 0x02014b50U) {
			ret = fail(errmsg, "zip: corrupt central directory");
			goto out;
		}
		made_by = rd16(data + p + 4);
		flags = rd16(data + p + 8);
		method = rd16(data + p + 10);
		csize = rd32(data + p + 20);
		usize = rd32(data + p + 24);
		nlen = rd16(data + p + 28);
		elen = rd16(data + p + 30);
		clen = rd16(data + p + 32);
		extattr = rd32(data + p + 38);
		lho = rd32(data + p + 42);
		if (p + 46 + nlen + elen + clen > cd_off + cd_size) {
			ret = fail(errmsg, "zip: central directory entry out of bounds");
			goto out;
		}
		name = data + p + 46;
		p += 46 + nlen + elen + clen;

		if (flags & 1) {
			ret = fail(errmsg, "zip: encrypted entries are not supported");
			goto out;
		}
		if (method != 0 && method != 8) {
			ret = fail(errmsg, "zip: unsupported compression method");
			goto out;
		}
		if (sanitize_name(name, nlen, rel, sizeof(rel), &is_dir, errmsg) < 0) {
			ret = -EINVAL;
			goto out;
		}
		if (snprintf(dest, sizeof(dest), "%s/%s", dest_dir, rel) >= (int)sizeof(dest)) {
			ret = fail(errmsg, "zip: destination path too long");
			goto out;
		}
		/* Unix permission bits plus file type, when present. */
		if ((made_by >> 8) == 3) {
			mode_t m = (mode_t)((extattr >> 16) & 0xffff);
			mode_t type = m & S_IFMT;
			if (type == S_IFLNK) {
				ret = fail(errmsg, "zip: symbolic links are rejected");
				goto out;
			}
			if (type != 0 && type != S_IFREG && type != S_IFDIR) {
				ret = fail(errmsg, "zip: special files are rejected");
				goto out;
			}
			mode = m & 0777;
			if (!(mode & 0600))
				mode |= 0600;
		} else {
			mode = 0644;
		}
		if (is_dir) {
			ret = nextsu_mkdir_p(dest, 0755);
			if (ret) {
				if (errmsg)
					*errmsg = strdup("zip: cannot create directory");
				goto out;
			}
			continue;
		}
		total_out += usize;
		if (total_out > ZIP_MAX_TOTAL_SIZE) {
			ret = fail(errmsg, "zip: total extracted size limit exceeded");
			goto out;
		}
		ret = extract_entry_file(data, size, lho, method, csize, usize,
					 dest, mode, errmsg);
		if (ret)
			goto out;
	}

out:
	if (data)
		munmap(data, size);
	if (fd >= 0)
		close(fd);
	return ret;
}
