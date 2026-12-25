/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "nextsud.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static char g_root[NEXTSUD_PATH_MAX] = NEXTSU_DEFAULT_ROOT;
static int g_log_fd = -1;

const char *nextsu_root(void)
{
	return g_root;
}

void nextsu_log_init(const char *root)
{
	if (root && *root)
		snprintf(g_root, sizeof(g_root), "%s", root);
	g_log_fd = -1;
}

int nextsu_join(char *out, size_t outsz, const char *rel)
{
	int n;
	if (!rel || !*rel)
		n = snprintf(out, outsz, "%s", g_root);
	else
		n = snprintf(out, outsz, "%s/%s", g_root, rel);
	if (n < 0 || (size_t)n >= outsz)
		return -ENAMETOOLONG;
	return 0;
}

int nextsu_mkdir_p(const char *path, mode_t mode)
{
	char tmp[NEXTSUD_PATH_MAX];
	size_t len;
	int i;

	if (!path || !*path)
		return -EINVAL;
	len = strlen(path);
	if (len >= sizeof(tmp))
		return -ENAMETOOLONG;
	memcpy(tmp, path, len + 1);
	while (len > 1 && tmp[len - 1] == '/')
		tmp[--len] = '\0';

	for (i = 1; i < (int)len; i++) {
		if (tmp[i] != '/')
			continue;
		tmp[i] = '\0';
		if (mkdir(tmp, mode) < 0 && errno != EEXIST)
			return -errno;
		tmp[i] = '/';
	}
	if (mkdir(tmp, mode) < 0 && errno != EEXIST)
		return -errno;
	return 0;
}

int nextsu_write_all(int fd, const void *buf, size_t len)
{
	const char *p = buf;
	while (len) {
		ssize_t w = write(fd, p, len);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			return -errno;
		}
		p += w;
		len -= (size_t)w;
	}
	return 0;
}

int nextsu_read_file(const char *path, char **out, size_t *out_len, size_t max_size)
{
	int fd;
	struct stat st;
	char *buf;
	size_t len = 0;

	*out = NULL;
	if (out_len)
		*out_len = 0;
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	if (fstat(fd, &st) < 0) {
		int e = -errno;
		close(fd);
		return e;
	}
	if (st.st_size < 0 || (size_t)st.st_size > max_size) {
		close(fd);
		return -EFBIG;
	}
	buf = malloc((size_t)st.st_size + 1);
	if (!buf) {
		close(fd);
		return -ENOMEM;
	}
	for (;;) {
		ssize_t r = read(fd, buf + len, (size_t)st.st_size - len);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			free(buf);
			close(fd);
			return -errno;
		}
		if (r == 0)
			break;
		len += (size_t)r;
		if (len >= (size_t)st.st_size)
			break;
	}
	close(fd);
	buf[len] = '\0';
	*out = buf;
	if (out_len)
		*out_len = len;
	return 0;
}

int nextsu_file_exists(const char *path)
{
	struct stat st;
	return lstat(path, &st) == 0;
}

int nextsu_rm_rf(const char *path)
{
	struct stat st;

	if (lstat(path, &st) < 0)
		return errno == ENOENT ? 0 : -errno;
	if (S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode)) {
		DIR *d = opendir(path);
		if (!d)
			return -errno;
		struct dirent *de;
		int ret = 0;
		while ((de = readdir(d)) != NULL) {
			char child[NEXTSUD_PATH_MAX];
			if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
				continue;
			if (snprintf(child, sizeof(child), "%s/%s", path, de->d_name) >=
			    (int)sizeof(child)) {
				ret = -ENAMETOOLONG;
				continue;
			}
			int r = nextsu_rm_rf(child);
			if (r < 0 && r != -ENOENT && ret == 0)
				ret = r;
		}
		closedir(d);
		if (rmdir(path) < 0 && errno != ENOENT && ret == 0)
			ret = -errno;
		return ret;
	}
	if (unlink(path) < 0 && errno != ENOENT)
		return -errno;
	return 0;
}

int nextsu_copy_file(const char *src, const char *dst, mode_t mode)
{
	int in = -1, out = -1, ret = 0;
	char buf[65536];

	in = open(src, O_RDONLY | O_CLOEXEC);
	if (in < 0)
		return -errno;
	out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
	if (out < 0) {
		ret = -errno;
		close(in);
		return ret;
	}
	for (;;) {
		ssize_t r = read(in, buf, sizeof(buf));
		if (r < 0) {
			if (errno == EINTR)
				continue;
			ret = -errno;
			break;
		}
		if (r == 0)
			break;
		ret = nextsu_write_all(out, buf, (size_t)r);
		if (ret)
			break;
	}
	close(in);
	if (close(out) < 0 && ret == 0)
		ret = -errno;
	return ret;
}

char *nextsu_json_escape(const char *s)
{
	size_t need = 1;
	const unsigned char *p;
	char *out, *q;

	if (!s)
		s = "";
	for (p = (const unsigned char *)s; *p; p++) {
		switch (*p) {
		case '"':
		case '\\':
		case '\n':
		case '\r':
		case '\t':
			need += 2;
			break;
		default:
			if (*p < 0x20)
				need += 6;
			else
				need += 1;
		}
	}
	out = malloc(need + 1);
	if (!out)
		return NULL;
	q = out;
	for (p = (const unsigned char *)s; *p; p++) {
		switch (*p) {
		case '"':
			*q++ = '\\'; *q++ = '"'; break;
		case '\\':
			*q++ = '\\'; *q++ = '\\'; break;
		case '\n':
			*q++ = '\\'; *q++ = 'n'; break;
		case '\r':
			*q++ = '\\'; *q++ = 'r'; break;
		case '\t':
			*q++ = '\\'; *q++ = 't'; break;
		default:
			if (*p < 0x20)
				q += sprintf(q, "\\u%04x", *p);
			else
				*q++ = (char)*p;
		}
	}
	*q = '\0';
	return out;
}

void nextsu_log(const char *fmt, ...)
{
	va_list ap;
	struct timeval tv;
	struct tm tm;
	char ts[32];
	char msg[2048];
	int n;

	gettimeofday(&tv, NULL);
	localtime_r(&tv.tv_sec, &tm);
	strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);

	va_start(ap, fmt);
	n = vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n >= sizeof(msg))
		n = (int)sizeof(msg) - 1;

	fprintf(stderr, "[nextsud %s] %s\n", ts, msg);
	if (g_log_fd >= 0) {
		char line[2200];
		int m = snprintf(line, sizeof(line), "%s.%03ld %s\n", ts,
				 (long)(tv.tv_usec / 1000), msg);
		if (m > 0)
			(void)nextsu_write_all(g_log_fd, line, (size_t)m < sizeof(line) ? (size_t)m : sizeof(line) - 1);
	}
}

void nextsu_log_open(void)
{
	char dir[NEXTSUD_PATH_MAX];
	char path[NEXTSUD_PATH_MAX];

	if (g_log_fd >= 0)
		return;
	snprintf(dir, sizeof(dir), "%s/log", g_root);
	nextsu_mkdir_p(dir, 0755);
	snprintf(path, sizeof(path), "%s/nextsud.log", dir);
	g_log_fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
}

void nextsu_log_close(void)
{
	if (g_log_fd >= 0) {
		close(g_log_fd);
		g_log_fd = -1;
	}
}
