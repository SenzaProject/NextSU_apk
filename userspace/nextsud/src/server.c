/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "nextsud.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

volatile sig_atomic_t nextsu_stop_requested = 0;
static int g_signal_pipe_w = -1;

struct sbuf {
	char *data;
	size_t len;
	size_t cap;
	int oom;
};

static void sb_init(struct sbuf *b)
{
	b->data = NULL;
	b->len = 0;
	b->cap = 0;
	b->oom = 0;
}

static void sb_free(struct sbuf *b)
{
	free(b->data);
	b->data = NULL;
	b->len = b->cap = 0;
}

static void sb_append(struct sbuf *b, const char *s)
{
	size_t n;
	if (!s || b->oom)
		return;
	n = strlen(s);
	if (b->len + n + 1 > b->cap) {
		size_t ncap = b->cap ? b->cap * 2 : 4096;
		while (ncap < b->len + n + 1)
			ncap *= 2;
		char *nd = realloc(b->data, ncap);
		if (!nd) {
			b->oom = 1;
			return;
		}
		b->data = nd;
		b->cap = ncap;
	}
	memcpy(b->data + b->len, s, n);
	b->len += n;
	b->data[b->len] = '\0';
}

static void __attribute__((format(printf, 2, 3)))
sb_appendf(struct sbuf *b, const char *fmt, ...)
{
	va_list ap;
	char stack[1024];
	int n;

	va_start(ap, fmt);
	n = vsnprintf(stack, sizeof(stack), fmt, ap);
	va_end(ap);
	if (n < 0)
		return;
	if ((size_t)n < sizeof(stack)) {
		sb_append(b, stack);
		return;
	}
	char *heap = malloc((size_t)n + 1);
	if (!heap) {
		b->oom = 1;
		return;
	}
	va_start(ap, fmt);
	vsnprintf(heap, (size_t)n + 1, fmt, ap);
	va_end(ap);
	sb_append(b, heap);
	free(heap);
}

static void sb_append_json(struct sbuf *b, const char *s)
{
	char *esc = nextsu_json_escape(s ? s : "");
	if (!esc) {
		b->oom = 1;
		return;
	}
	sb_append(b, "\"");
	sb_append(b, esc);
	sb_append(b, "\"");
	free(esc);
}

static void signal_handler(int sig)
{
	char c = (char)sig;
	(void)sig;
	nextsu_stop_requested = 1;
	if (g_signal_pipe_w >= 0) {
		ssize_t r = write(g_signal_pipe_w, &c, 1);
		(void)r;
	}
}

static int send_response(int fd, const char *payload)
{
	int ret = nextsu_write_all(fd, "OK\n", 3);
	if (ret)
		return ret;
	if (payload && *payload)
		ret = nextsu_write_all(fd, payload, strlen(payload));
	return ret;
}

static int send_error(int fd, const char *msg)
{
	char buf[1024];
	size_t i;
	if (!msg)
		msg = "error";
	snprintf(buf, sizeof(buf), "ERR %s\n", msg);
	for (i = 4; buf[i]; i++) {
		if (buf[i] == '\n' || buf[i] == '\r')
			buf[i] = ' ';
	}
	/* keep the terminating newline */
	size_t len = strlen(buf);
	if (len == 0 || buf[len - 1] != '\n') {
		if (len + 1 < sizeof(buf)) {
			buf[len++] = '\n';
			buf[len] = '\0';
		}
	} else {
		buf[len - 1] = '\n';
	}
	return nextsu_write_all(fd, buf, strlen(buf));
}

static const char *selinux_status_str(void)
{
	static char buf[32];
	int fd = open("/sys/fs/selinux/enforce", O_RDONLY | O_CLOEXEC);
	char c = 0;
	ssize_t r;

	if (fd < 0)
		return "unknown";
	r = read(fd, &c, 1);
	close(fd);
	if (r == 1) {
		if (c == '1')
			return "enforcing";
		if (c == '0')
			return "permissive";
	}
	snprintf(buf, sizeof(buf), "unknown");
	return buf;
}

static int kernel_probe(struct nextsu_info *info, int *info_ok)
{
	int fd = nextsu_ctl_open();
	int ret;

	*info_ok = 0;
	if (fd < 0)
		return fd;
	ret = nextsu_get_info(fd, info);
	nextsu_ctl_close(fd);
	if (ret)
		return ret;
	*info_ok = 1;
	return 0;
}

static void payload_status(struct sbuf *b)
{
	struct nextsu_info info;
	struct nextsu_module_list list;
	int info_ok = 0;
	int kret = kernel_probe(&info, &info_ok);
	int mret = nextsu_module_scan(&list);
	size_t enabled = 0;

	if (mret == 0) {
		for (size_t i = 0; i < list.count; i++)
			if (list.items[i].enabled)
				enabled++;
	}
	sb_appendf(b, "version=%s\n", NEXTSU_VERSION_STR);
	sb_appendf(b, "protocol=%d\n", NEXTSU_DAEMON_PROTO_VERSION);
	sb_appendf(b, "root=%s\n", nextsu_root());
	sb_appendf(b, "pid=%ld\n", (long)getpid());
	sb_appendf(b, "selinux=%s\n", selinux_status_str());
	sb_appendf(b, "kernel_connected=%s\n", info_ok ? "yes" : "no");
	if (info_ok) {
		sb_appendf(b, "kernel_version=%u.%u.%u\n",
			   info.version_code / 10000, (info.version_code / 100) % 100,
			   info.version_code % 100);
		sb_appendf(b, "kernel_release=%s\n", info.kernel_release);
		sb_appendf(b, "kernel_arch=%s\n", info.arch);
	} else {
		sb_appendf(b, "kernel_error=%d\n", kret);
	}
	sb_appendf(b, "module_count=%zu\n", mret == 0 ? list.count : 0);
	sb_appendf(b, "module_enabled=%zu\n", enabled);
	if (mret == 0)
		nextsu_module_list_free(&list);
}

static void payload_module_list(struct sbuf *b, int json)
{
	struct nextsu_module_list list;
	int ret = nextsu_module_scan(&list);

	if (ret) {
		sb_appendf(b, "error scanning modules: %s\n", strerror(-ret));
		sb_append(b, json ? "[]\n" : "");
		return;
	}
	if (json) {
		sb_append(b, "[");
		for (size_t i = 0; i < list.count; i++) {
			const struct nextsu_module *m = &list.items[i];
			if (i)
				sb_append(b, ",");
			sb_append(b, "{\"id\":");
			sb_append_json(b, m->id);
			sb_append(b, ",\"name\":");
			sb_append_json(b, m->name);
			sb_append(b, ",\"version\":");
			sb_append_json(b, m->version);
			sb_append(b, ",\"versionCode\":");
			sb_append_json(b, m->version_code);
			sb_append(b, ",\"author\":");
			sb_append_json(b, m->author);
			sb_append(b, ",\"description\":");
			sb_append_json(b, m->description);
			sb_appendf(b, ",\"enabled\":%s}", m->enabled ? "true" : "false");
		}
		sb_append(b, "]\n");
	} else {
		for (size_t i = 0; i < list.count; i++) {
			const struct nextsu_module *m = &list.items[i];
			sb_appendf(b, "%s\t%s\t%s\t%s\t%s\t%s\t%d\n",
				   m->id, m->name, m->version, m->version_code,
				   m->author, m->description, m->enabled ? 1 : 0);
		}
	}
	nextsu_module_list_free(&list);
}

static void payload_log(struct sbuf *b, long lines)
{
	char path[NEXTSUD_PATH_MAX];
	char *buf = NULL;
	size_t len = 0;
	int ret;

	if (lines <= 0)
		lines = 100;
	if (lines > 1000)
		lines = 1000;
	snprintf(path, sizeof(path), "%s/log/nextsud.log", nextsu_root());
	ret = nextsu_read_file(path, &buf, &len, 2 * 1024 * 1024);
	if (ret) {
		sb_append(b, "(no daemon log yet)\n");
		return;
	}
	/* Find the start of the last `lines` lines. */
	size_t end = len;
	size_t pos = 0;
	long count = 0;

	/* A trailing newline terminates the final line; it does not start a
	 * new one. */
	if (end > 0 && buf[end - 1] == '\n')
		end--;
	for (size_t i = end; i > 0; i--) {
		if (buf[i - 1] == '\n') {
			count++;
			if (count == lines) {
				pos = i;
				break;
			}
		}
	}
	sb_append(b, buf + pos);
	if (len && buf[len - 1] != '\n')
		sb_append(b, "\n");
	free(buf);
}

static void handle_client(int cfd)
{
	char req[4096];
	size_t len = 0;
	ssize_t r;
	char *cmd, *arg;
	struct sbuf out;

	sb_init(&out);
	for (;;) {
		r = read(cfd, req + len, sizeof(req) - 1 - len);
		if (r < 0) {
			if (errno == EINTR)
				continue;
			send_error(cfd, "read failed");
			sb_free(&out);
			return;
		}
		if (r == 0)
			break;
		len += (size_t)r;
		if (memchr(req, '\n', len))
			break;
		if (len >= sizeof(req) - 1)
			break;
	}
	req[len] = '\0';
	char *nl = strpbrk(req, "\r\n");
	if (nl)
		*nl = '\0';
	if (len == 0) {
		sb_free(&out);
		return;
	}
	cmd = req;
	arg = strchr(req, ' ');
	if (arg) {
		*arg++ = '\0';
		while (*arg == ' ')
			arg++;
	} else {
		arg = req + strlen(req);
	}

	if (strcmp(cmd, "PING") == 0) {
		sb_append(&out, "pong\n");
		send_response(cfd, out.data);
		sb_free(&out);
		return;
	}
	if (strcmp(cmd, "STOP") == 0) {
		sb_append(&out, "stopping\n");
		send_response(cfd, out.data);
		nextsu_stop_requested = 1;
		if (g_signal_pipe_w >= 0) {
			char c = 's';
			ssize_t wr = write(g_signal_pipe_w, &c, 1);
			(void)wr;
		}
		sb_free(&out);
		return;
	}
	if (strcmp(cmd, "STATUS") == 0) {
		payload_status(&out);
		send_response(cfd, out.data);
		sb_free(&out);
		return;
	}
	if (strcmp(cmd, "MODULE_LIST") == 0) {
		int json = strcmp(arg, "json") == 0;
		payload_module_list(&out, json);
		if (out.oom)
			send_error(cfd, "out of memory");
		else
			send_response(cfd, out.data);
		sb_free(&out);
		return;
	}
	if (strcmp(cmd, "MODULE_INSTALL") == 0) {
		char *payload = NULL, *errmsg = NULL;
		int ret;
		if (*arg == '\0') {
			send_error(cfd, "MODULE_INSTALL requires a zip path");
			sb_free(&out);
			return;
		}
		nextsu_log("request: install module from %s", arg);
		ret = nextsu_module_install(arg, &payload, &errmsg);
		if (ret) {
			send_error(cfd, errmsg ? errmsg : "install failed");
		} else {
			send_response(cfd, payload);
		}
		free(payload);
		free(errmsg);
		sb_free(&out);
		return;
	}
	if (strcmp(cmd, "MODULE_REMOVE") == 0 || strcmp(cmd, "MODULE_ENABLE") == 0 ||
	    strcmp(cmd, "MODULE_DISABLE") == 0) {
		char *payload = NULL, *errmsg = NULL;
		int ret;
		if (*arg == '\0') {
			send_error(cfd, "command requires a module id");
			sb_free(&out);
			return;
		}
		if (strcmp(cmd, "MODULE_REMOVE") == 0)
			ret = nextsu_module_remove(arg, &payload, &errmsg);
		else
			ret = nextsu_module_set_enabled(arg, strcmp(cmd, "MODULE_ENABLE") == 0,
							&payload, &errmsg);
		if (ret)
			send_error(cfd, errmsg ? errmsg : "operation failed");
		else
			send_response(cfd, payload);
		free(payload);
		free(errmsg);
		sb_free(&out);
		return;
	}
	if (strcmp(cmd, "LOG") == 0) {
		long lines = *arg ? strtol(arg, NULL, 10) : 100;
		payload_log(&out, lines);
		if (out.oom)
			send_error(cfd, "out of memory");
		else
			send_response(cfd, out.data);
		sb_free(&out);
		return;
	}

	send_error(cfd, "unknown command");
	sb_free(&out);
}

int nextsu_server_run(const char *root)
{
	char run_dir[NEXTSUD_PATH_MAX], sock_path[NEXTSUD_PATH_MAX];
	struct sockaddr_un addr;
	struct sigaction sa;
	int sigpipe[2] = {-1, -1};
	int lfd = -1;
	int ret = 0;

	(void)root;
	nextsu_log_init(root);
	nextsu_log_open();
	nextsu_log("nextsud %s starting (root=%s, pid=%ld)", NEXTSU_VERSION_STR,
		   nextsu_root(), (long)getpid());

	if (nextsu_join(run_dir, sizeof(run_dir), "run") < 0 ||
	    nextsu_mkdir_p(run_dir, 0700)) {
		nextsu_log("failed to create run directory");
		nextsu_log_close();
		return 1;
	}
	snprintf(sock_path, sizeof(sock_path), "%s/nextsud.sock", run_dir);
	if (strlen(sock_path) >= sizeof(addr.sun_path)) {
		nextsu_log("socket path too long: %s", sock_path);
		nextsu_log_close();
		return 1;
	}

	if (pipe(sigpipe) < 0) {
		nextsu_log("pipe failed: %s", strerror(errno));
		nextsu_log_close();
		return 1;
	}
	fcntl(sigpipe[0], F_SETFL, O_NONBLOCK);
	fcntl(sigpipe[1], F_SETFL, O_NONBLOCK);
	fcntl(sigpipe[0], F_SETFD, FD_CLOEXEC);
	fcntl(sigpipe[1], F_SETFD, FD_CLOEXEC);
	g_signal_pipe_w = sigpipe[1];

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = signal_handler;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (lfd < 0) {
		nextsu_log("socket failed: %s", strerror(errno));
		ret = 1;
		goto out;
	}
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);
	unlink(sock_path);
	mode_t old_umask = umask(0077);
	if (bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		nextsu_log("bind %s failed: %s", sock_path, strerror(errno));
		umask(old_umask);
		ret = 1;
		goto out;
	}
	umask(old_umask);
	chmod(sock_path, 0600);
	if (listen(lfd, 16) < 0) {
		nextsu_log("listen failed: %s", strerror(errno));
		ret = 1;
		goto out;
	}
	nextsu_log("listening on %s", sock_path);

	while (!nextsu_stop_requested) {
		struct pollfd fds[2] = {
			{ .fd = lfd, .events = POLLIN },
			{ .fd = sigpipe[0], .events = POLLIN },
		};
		int pr = poll(fds, 2, -1);
		if (pr < 0) {
			if (errno == EINTR)
				continue;
			nextsu_log("poll failed: %s", strerror(errno));
			break;
		}
		if (fds[1].revents & POLLIN) {
			char drain[32];
			while (read(sigpipe[0], drain, sizeof(drain)) > 0)
				;
		}
		if (nextsu_stop_requested)
			break;
		if (fds[0].revents & POLLIN) {
			int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);
			if (cfd < 0) {
				if (errno != EINTR)
					nextsu_log("accept failed: %s", strerror(errno));
				continue;
			}
			handle_client(cfd);
			close(cfd);
		}
	}
	nextsu_log("nextsud stopping");
out:
	if (lfd >= 0)
		close(lfd);
	unlink(sock_path);
	if (sigpipe[0] >= 0)
		close(sigpipe[0]);
	if (sigpipe[1] >= 0)
		close(sigpipe[1]);
	g_signal_pipe_w = -1;
	{
		char pid_path[NEXTSUD_PATH_MAX];
		snprintf(pid_path, sizeof(pid_path), "%s/nextsud.pid", run_dir);
		unlink(pid_path);
	}
	nextsu_log_close();
	return ret;
}
