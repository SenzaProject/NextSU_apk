/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include "nextsud.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define NEXTSUD_SCRIPT_OUTPUT_MAX (64 * 1024)

int nextsu_validate_module_id(const char *id)
{
	size_t len, i;

	if (!id)
		return 0;
	len = strlen(id);
	if (len == 0 || len > 63)
		return 0;
	if (!isalnum((unsigned char)id[0]))
		return 0;
	for (i = 0; i < len; i++) {
		unsigned char c = (unsigned char)id[i];
		if (!(isalnum(c) || c == '_' || c == '-' || c == '.'))
			return 0;
	}
	return 1;
}

static void trim(char *s)
{
	size_t len;
	char *p = s;

	while (*p && isspace((unsigned char)*p))
		p++;
	if (p != s)
		memmove(s, p, strlen(p) + 1);
	len = strlen(s);
	while (len && isspace((unsigned char)s[len - 1]))
		s[--len] = '\0';
}

static void copy_field(char *dst, size_t dstsz, const char *src)
{
	size_t i = 0;

	if (dstsz == 0)
		return;
	while (*src && i + 1 < dstsz) {
		unsigned char c = (unsigned char)*src++;
		if (c == '\t' || c == '\n' || c == '\r' || c < 0x20)
			c = ' ';
		dst[i++] = (char)c;
	}
	dst[i] = '\0';
	while (i && dst[i - 1] == ' ')
		dst[--i] = '\0';
}

static int parse_module_prop(const char *path, struct nextsu_module *m)
{
	char *buf = NULL, *save = NULL, *line;
	size_t len = 0;
	int ret;

	memset(m, 0, sizeof(*m));
	m->enabled = true;
	snprintf(m->version, sizeof(m->version), "unknown");
	snprintf(m->version_code, sizeof(m->version_code), "0");

	ret = nextsu_read_file(path, &buf, &len, 64 * 1024);
	if (ret)
		return ret;
	line = strtok_r(buf, "\n", &save);
	while (line) {
		char *eq;
		trim(line);
		if (*line && *line != '#') {
			eq = strchr(line, '=');
			if (eq) {
				char *key, *val;
				*eq = '\0';
				key = line;
				val = eq + 1;
				trim(key);
				trim(val);
				if (strcmp(key, "id") == 0)
					copy_field(m->id, sizeof(m->id), val);
				else if (strcmp(key, "name") == 0)
					copy_field(m->name, sizeof(m->name), val);
				else if (strcmp(key, "version") == 0)
					copy_field(m->version, sizeof(m->version), val);
				else if (strcmp(key, "versionCode") == 0)
					copy_field(m->version_code, sizeof(m->version_code), val);
				else if (strcmp(key, "author") == 0)
					copy_field(m->author, sizeof(m->author), val);
				else if (strcmp(key, "description") == 0)
					copy_field(m->description, sizeof(m->description), val);
			}
		}
		line = strtok_r(NULL, "\n", &save);
	}
	free(buf);
	if (!nextsu_validate_module_id(m->id))
		return -EINVAL;
	if (!m->name[0])
		snprintf(m->name, sizeof(m->name), "%s", m->id);
	return 0;
}

static int module_cmp(const void *a, const void *b)
{
	const struct nextsu_module *ma = a, *mb = b;
	return strcmp(ma->id, mb->id);
}

void nextsu_module_list_free(struct nextsu_module_list *list)
{
	if (!list)
		return;
	free(list->items);
	list->items = NULL;
	list->count = 0;
}

int nextsu_module_scan(struct nextsu_module_list *list)
{
	char dirpath[NEXTSUD_PATH_MAX];
	DIR *d;
	struct dirent *de;
	size_t cap = 0;

	list->items = NULL;
	list->count = 0;
	if (nextsu_join(dirpath, sizeof(dirpath), "modules") < 0)
		return -ENAMETOOLONG;
	d = opendir(dirpath);
	if (!d)
		return errno == ENOENT ? 0 : -errno;
	while ((de = readdir(d)) != NULL) {
		char path[NEXTSUD_PATH_MAX], prop[NEXTSUD_PATH_MAX], disable[NEXTSUD_PATH_MAX];
		struct stat st;
		struct nextsu_module m;

		if (de->d_name[0] == '.')
			continue;
		if (snprintf(path, sizeof(path), "%s/%s", dirpath, de->d_name) >=
		    (int)sizeof(path))
			continue;
		if (stat(path, &st) < 0 || !S_ISDIR(st.st_mode))
			continue;
		if (snprintf(prop, sizeof(prop), "%s/module.prop", path) >= (int)sizeof(prop))
			continue;
		if (parse_module_prop(prop, &m) < 0)
			continue;
		if (snprintf(disable, sizeof(disable), "%s/.disable", path) <
		    (int)sizeof(disable) && nextsu_file_exists(disable))
			m.enabled = false;
		if (list->count == NEXTSUD_MAX_MODULES) {
			nextsu_log("module list truncated at %d entries", NEXTSUD_MAX_MODULES);
			break;
		}
		if (list->count == cap) {
			size_t ncap = cap ? cap * 2 : 16;
			struct nextsu_module *n = realloc(list->items, ncap * sizeof(*n));
			if (!n) {
				closedir(d);
				nextsu_module_list_free(list);
				return -ENOMEM;
			}
			list->items = n;
			cap = ncap;
		}
		list->items[list->count++] = m;
	}
	closedir(d);
	if (list->count > 1)
		qsort(list->items, list->count, sizeof(list->items[0]), module_cmp);
	return 0;
}

static const char *pick_shell(void)
{
	const char *env = getenv("NEXTSU_SHELL");
	if (env && *env && access(env, X_OK) == 0)
		return env;
	if (access("/system/bin/sh", X_OK) == 0)
		return "/system/bin/sh";
	if (access("/bin/sh", X_OK) == 0)
		return "/bin/sh";
	return "/system/bin/sh";
}

static const char *shim_header =
	"ui_print() { printf '%s\\n' \"$*\"; }\n"
	"abort() { printf '%s\\n' \"$*\" >&2; exit 1; }\n"
	"set_perm() { chown \"$2:$3\" \"$1\" 2>/dev/null; chmod \"$4\" \"$1\" 2>/dev/null; }\n"
	"set_perm_recursive() { chown -R \"$2:$3\" \"$1\" 2>/dev/null; "
	"find \"$1\" -type d -exec chmod \"$4\" {} + 2>/dev/null; "
	"find \"$1\" -type f -exec chmod \"$5\" {} + 2>/dev/null; }\n";

/*
 * Run a module shell script.  Returns 0 when the shell was executed and
 * waited for (exit status stored in *exit_status), negative errno on
 * spawn/fork failure.  stdout+stderr are captured (truncated) into
 * *output.
 */
static int run_script(const char *script, const char *module_dir, const char *modid,
		      char **output, int *exit_status)
{
	int pipefd[2];
	pid_t pid;
	char *out = NULL;
	size_t out_len = 0, out_cap = 0;
	int status = 0;
	const char *shell = pick_shell();
	char *cmd = NULL;

	if (output)
		*output = NULL;
	if (exit_status)
		*exit_status = -1;

	if (asprintf(&cmd, "%s. \"$1\"", shim_header) < 0)
		return -ENOMEM;
	if (pipe(pipefd) < 0) {
		free(cmd);
		return -errno;
	}
	pid = fork();
	if (pid < 0) {
		int e = -errno;
		close(pipefd[0]);
		close(pipefd[1]);
		free(cmd);
		return e;
	}
	if (pid == 0) {
		int devnull;
		close(pipefd[0]);
		dup2(pipefd[1], STDOUT_FILENO);
		dup2(pipefd[1], STDERR_FILENO);
		if (pipefd[1] > STDERR_FILENO)
			close(pipefd[1]);
		devnull = open("/dev/null", O_RDONLY);
		if (devnull >= 0) {
			dup2(devnull, STDIN_FILENO);
			if (devnull > STDERR_FILENO)
				close(devnull);
		}
		if (module_dir && chdir(module_dir) < 0)
			_exit(126);
		setenv("MODPATH", module_dir ? module_dir : "", 1);
		setenv("MODID", modid ? modid : "", 1);
		setenv("NEXTSU_ROOT", nextsu_root(), 1);
		{
			char path[2048];
			snprintf(path, sizeof(path),
				 "%s/bin:/system/bin:/system/xbin:/vendor/bin:/product/bin",
				 nextsu_root());
			setenv("PATH", path, 1);
		}
		execl(shell, "sh", "-c", cmd, "nextsu-shim", script, (char *)NULL);
		_exit(127);
	}
	free(cmd);
	close(pipefd[1]);
	for (;;) {
		char buf[4096];
		ssize_t r = read(pipefd[0], buf, sizeof(buf));
		if (r < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (r == 0)
			break;
		if (out_len < NEXTSUD_SCRIPT_OUTPUT_MAX) {
			size_t avail = NEXTSUD_SCRIPT_OUTPUT_MAX - out_len;
			size_t take = (size_t)r < avail ? (size_t)r : avail;
			if (out_len + take + 1 > out_cap) {
				size_t ncap = out_cap ? out_cap * 2 : 4096;
				while (ncap < out_len + take + 1)
					ncap *= 2;
				char *n = realloc(out, ncap);
				if (n) {
					out = n;
					out_cap = ncap;
				} else {
					/* Keep draining the pipe so the child
					 * cannot block, but stop recording. */
					out_len = NEXTSUD_SCRIPT_OUTPUT_MAX;
					continue;
				}
			}
			if (out) {
				memcpy(out + out_len, buf, take);
				out_len += take;
				out[out_len] = '\0';
			}
		}
	}
	close(pipefd[0]);
	while (waitpid(pid, &status, 0) < 0) {
		if (errno != EINTR)
			break;
	}
	if (output)
		*output = out;
	else
		free(out);

	if (WIFEXITED(status)) {
		if (exit_status)
			*exit_status = WEXITSTATUS(status);
	} else if (WIFSIGNALED(status)) {
		if (exit_status)
			*exit_status = 128 + WTERMSIG(status);
	}
	return 0;
}

static int install_script(const char *module_dir, const char *modid,
			  char **output, int *exit_status)
{
	char script[NEXTSUD_PATH_MAX];
	if (snprintf(script, sizeof(script), "%s/customize.sh", module_dir) >=
	    (int)sizeof(script))
		return -ENAMETOOLONG;
	return run_script(script, module_dir, modid, output, exit_status);
}

int nextsu_module_install(const char *zip_path, char **payload, char **errmsg)
{
	char modules_dir[NEXTSUD_PATH_MAX], staging[NEXTSUD_PATH_MAX];
	char prop[NEXTSUD_PATH_MAX], dest[NEXTSUD_PATH_MAX];
	char *zip_err = NULL, *script_out = NULL;
	struct nextsu_module m;
	int ret, exit_status = 0;
	struct stat st;

	if (payload)
		*payload = NULL;
	if (errmsg)
		*errmsg = NULL;

	if (nextsu_join(modules_dir, sizeof(modules_dir), "modules") < 0)
		return -ENAMETOOLONG;
	ret = nextsu_mkdir_p(modules_dir, 0755);
	if (ret)
		return ret;
	snprintf(staging, sizeof(staging), "%s/.staging-%ld-%ld", modules_dir,
		 (long)getpid(), (long)time(NULL));
	ret = nextsu_rm_rf(staging);
	if (ret == 0)
		ret = mkdir(staging, 0700);
	if (ret < 0) {
		if (errmsg)
			*errmsg = strdup("cannot create staging directory");
		return ret;
	}

	ret = nextsu_zip_extract(zip_path, staging, &zip_err);
	if (ret) {
		if (errmsg)
			*errmsg = zip_err ? zip_err : strdup("zip extraction failed");
		else
			free(zip_err);
		nextsu_rm_rf(staging);
		return ret;
	}

	if (snprintf(prop, sizeof(prop), "%s/module.prop", staging) >= (int)sizeof(prop) ||
	    parse_module_prop(prop, &m) < 0) {
		if (errmsg)
			*errmsg = strdup("invalid or missing module.prop (bad id?)");
		nextsu_rm_rf(staging);
		return -EINVAL;
	}

	if (snprintf(dest, sizeof(dest), "%s/%s", modules_dir, m.id) >= (int)sizeof(dest)) {
		if (errmsg)
			*errmsg = strdup("module path too long");
		nextsu_rm_rf(staging);
		return -ENAMETOOLONG;
	}
	if (stat(dest, &st) == 0) {
		if (errmsg) {
			char *emsg = NULL;
			if (asprintf(&emsg, "module %s is already installed", m.id) < 0)
				emsg = NULL;
			*errmsg = emsg;
		}
		nextsu_rm_rf(staging);
		return -EEXIST;
	}

	char script[NEXTSUD_PATH_MAX];
	snprintf(script, sizeof(script), "%s/customize.sh", staging);
	if (nextsu_file_exists(script)) {
		nextsu_log("running customize.sh for module %s", m.id);
		ret = install_script(staging, m.id, &script_out, &exit_status);
		if (script_out && *script_out) {
			nextsu_log("customize.sh output: %s", script_out);
		}
		if (ret || exit_status != 0) {
			if (errmsg) {
				char *emsg = NULL;
				if (asprintf(&emsg, "customize.sh failed (exit %d)%s%s",
					     exit_status,
					     script_out && *script_out ? ": " : "",
					     script_out && *script_out ? script_out : "") < 0)
					emsg = NULL;
				*errmsg = emsg;
			}
			free(script_out);
			nextsu_rm_rf(staging);
			return ret ? ret : -EIO;
		}
		free(script_out);
	}

	if (rename(staging, dest) < 0) {
		int e = -errno;
		if (errmsg)
			*errmsg = strdup("failed to move module into place");
		nextsu_rm_rf(staging);
		return e;
	}
	if (payload) {
		if (asprintf(payload, "Installed module %s (%s) version %s\n",
			     m.id, m.name, m.version) < 0)
			*payload = NULL;
	}
	nextsu_log("installed module %s (%s) version %s", m.id, m.name, m.version);
	return 0;
}

static int module_dir_for_id(const char *id, char *out, size_t outsz)
{
	char modules_dir[NEXTSUD_PATH_MAX];
	if (!nextsu_validate_module_id(id))
		return -EINVAL;
	if (nextsu_join(modules_dir, sizeof(modules_dir), "modules") < 0)
		return -ENAMETOOLONG;
	if (snprintf(out, outsz, "%s/%s", modules_dir, id) >= (int)outsz)
		return -ENAMETOOLONG;
	return 0;
}

int nextsu_module_remove(const char *id, char **payload, char **errmsg)
{
	char dir[NEXTSUD_PATH_MAX], script[NEXTSUD_PATH_MAX];
	struct stat st;
	int ret;

	if (payload)
		*payload = NULL;
	if (errmsg)
		*errmsg = NULL;
	ret = module_dir_for_id(id, dir, sizeof(dir));
	if (ret) {
		if (errmsg)
			*errmsg = strdup("invalid module id");
		return ret;
	}
	if (stat(dir, &st) < 0 || !S_ISDIR(st.st_mode)) {
		if (errmsg)
			*errmsg = strdup("module not found");
		return -ENOENT;
	}
	snprintf(script, sizeof(script), "%s/uninstall.sh", dir);
	if (nextsu_file_exists(script)) {
		char *out = NULL;
		int status = 0;
		nextsu_log("running uninstall.sh for module %s", id);
		run_script(script, dir, id, &out, &status);
		if (out && *out)
			nextsu_log("uninstall.sh output: %s", out);
		free(out);
	}
	ret = nextsu_rm_rf(dir);
	if (ret) {
		if (errmsg)
			*errmsg = strdup("failed to delete module directory");
		return ret;
	}
	if (payload && asprintf(payload, "Removed module %s\n", id) < 0)
		*payload = NULL;
	nextsu_log("removed module %s", id);
	return 0;
}

int nextsu_module_set_enabled(const char *id, bool enabled, char **payload, char **errmsg)
{
	char dir[NEXTSUD_PATH_MAX], flag[NEXTSUD_PATH_MAX];
	struct stat st;
	int ret;

	if (payload)
		*payload = NULL;
	if (errmsg)
		*errmsg = NULL;
	ret = module_dir_for_id(id, dir, sizeof(dir));
	if (ret) {
		if (errmsg)
			*errmsg = strdup("invalid module id");
		return ret;
	}
	if (stat(dir, &st) < 0 || !S_ISDIR(st.st_mode)) {
		if (errmsg)
			*errmsg = strdup("module not found");
		return -ENOENT;
	}
	snprintf(flag, sizeof(flag), "%s/.disable", dir);
	if (enabled) {
		if (unlink(flag) < 0 && errno != ENOENT) {
			if (errmsg)
				*errmsg = strdup("cannot enable module");
			return -errno;
		}
	} else {
		int fd = open(flag, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
		if (fd < 0) {
			if (errmsg)
				*errmsg = strdup("cannot disable module");
			return -errno;
		}
		close(fd);
	}
	if (payload && asprintf(payload, "Module %s %s\n", id,
				enabled ? "enabled" : "disabled") < 0)
		*payload = NULL;
	nextsu_log("module %s %s", id, enabled ? "enabled" : "disabled");
	return 0;
}

int nextsu_run_boot_stage(const char *stage)
{
	const char *script_name;
	struct nextsu_module_list list;
	int ran = 0;

	if (strcmp(stage, "post-fs-data") == 0)
		script_name = "post-fs-data.sh";
	else if (strcmp(stage, "service") == 0)
		script_name = "service.sh";
	else {
		fprintf(stderr, "nextsud: unknown boot stage: %s\n", stage);
		return -EINVAL;
	}
	if (nextsu_module_scan(&list) < 0)
		return -EIO;
	nextsu_log("running boot stage %s (%zu modules)", stage, list.count);
	for (size_t i = 0; i < list.count; i++) {
		char dir[NEXTSUD_PATH_MAX], script[NEXTSUD_PATH_MAX];
		char *out = NULL;
		int status = 0;
		if (!list.items[i].enabled)
			continue;
		if (module_dir_for_id(list.items[i].id, dir, sizeof(dir)))
			continue;
		snprintf(script, sizeof(script), "%s/%s", dir, script_name);
		if (!nextsu_file_exists(script))
			continue;
		nextsu_log("running %s for module %s", script_name, list.items[i].id);
		if (run_script(script, dir, list.items[i].id, &out, &status) == 0) {
			if (out && *out)
				nextsu_log("%s output: %s", list.items[i].id, out);
			if (status != 0)
				nextsu_log("%s exited with status %d", list.items[i].id, status);
			ran++;
		}
		free(out);
	}
	nextsu_module_list_free(&list);
	nextsu_log("boot stage %s finished (%d scripts run)", stage, ran);
	return 0;
}
