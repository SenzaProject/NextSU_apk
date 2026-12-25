/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "cli.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

char *nextsu_root_path(const char *rel)
{
	const char *root = g_nextsu_root ? g_nextsu_root : NEXTSU_DEFAULT_ROOT;
	size_t n;
	char *out;

	if (!rel)
		rel = "";
	n = strlen(root) + strlen(rel) + 2;
	out = malloc(n);
	if (!out)
		return NULL;
	if (*rel)
		snprintf(out, n, "%s/%s", root, rel);
	else
		snprintf(out, n, "%s", root);
	return out;
}

static int write_full(int fd, const void *buf, size_t len)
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

static int read_all(int fd, char **out, size_t *out_len)
{
	char *buf = NULL;
	size_t len = 0, cap = 0;

	for (;;) {
		ssize_t r;
		if (len + 4096 + 1 > cap) {
			size_t ncap = cap ? cap * 2 : 8192;
			char *nbuf = realloc(buf, ncap);
			if (!nbuf) {
				free(buf);
				return -ENOMEM;
			}
			buf = nbuf;
			cap = ncap;
		}
		r = read(fd, buf + len, cap - len - 1);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			free(buf);
			return -errno;
		}
		if (r == 0)
			break;
		len += (size_t)r;
	}
	if (!buf) {
		buf = malloc(1);
		if (!buf)
			return -ENOMEM;
	}
	buf[len] = '\0';
	*out = buf;
	if (out_len)
		*out_len = len;
	return 0;
}

int nextsu_daemon_request(const char *request, char **payload, char **errmsg)
{
	struct sockaddr_un addr;
	char *sock_path = NULL;
	char *resp = NULL;
	size_t resp_len = 0;
	int fd = -1, ret;
	size_t req_len;

	if (payload)
		*payload = NULL;
	if (errmsg)
		*errmsg = NULL;

	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -errno;

	sock_path = nextsu_root_path("run/nextsud.sock");
	if (!sock_path) {
		close(fd);
		return -ENOMEM;
	}
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	if (strlen(sock_path) >= sizeof(addr.sun_path)) {
		free(sock_path);
		close(fd);
		return -ENAMETOOLONG;
	}
	strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		ret = -errno;
		if (errmsg) {
			char tmp[512];
			snprintf(tmp, sizeof(tmp),
				 "cannot connect to %s: %s (is nextsud running?)",
				 sock_path, strerror(-ret));
			*errmsg = strdup(tmp);
		}
		free(sock_path);
		close(fd);
		return ret;
	}
	free(sock_path);

	req_len = strlen(request);
	if (req_len == 0 || request[req_len - 1] != '\n') {
		char *line = malloc(req_len + 2);
		if (!line) {
			close(fd);
			return -ENOMEM;
		}
		memcpy(line, request, req_len);
		line[req_len] = '\n';
		line[req_len + 1] = '\0';
		ret = write_full(fd, line, req_len + 1);
		free(line);
	} else {
		ret = write_full(fd, request, req_len);
	}
	if (ret < 0) {
		close(fd);
		return ret;
	}
	shutdown(fd, SHUT_WR);

	ret = read_all(fd, &resp, &resp_len);
	close(fd);
	if (ret < 0)
		return ret;

	if (strncmp(resp, "OK", 2) == 0 && (resp[2] == '\n' || resp[2] == '\0')) {
		char *body = resp + 2;
		if (*body == '\n')
			body++;
		if (payload) {
			*payload = strdup(body);
			if (!*payload) {
				free(resp);
				return -ENOMEM;
			}
		}
		free(resp);
		return 0;
	}
	if (strncmp(resp, "ERR ", 4) == 0) {
		char *msg = resp + 4;
		size_t l = strlen(msg);
		while (l && (msg[l - 1] == '\n' || msg[l - 1] == '\r'))
			msg[--l] = '\0';
		if (errmsg)
			*errmsg = strdup(msg);
		free(resp);
		return -EIO;
	}
	if (errmsg)
		*errmsg = strdup("malformed response from nextsud");
	free(resp);
	return -EPROTO;
}
