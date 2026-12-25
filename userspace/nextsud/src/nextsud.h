/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NEXTSUD_H
#define NEXTSUD_H

#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "nextsu_client.h"

#define NEXTSU_DEFAULT_ROOT NEXTSU_ADB_DIR

#define NEXTSUD_PATH_MAX 4096
#define NEXTSUD_MAX_MODULES 256

/* log.c */
void nextsu_log_init(const char *root);
void nextsu_log_open(void);
void nextsu_log_close(void);
void nextsu_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
const char *nextsu_root(void);
int nextsu_join(char *out, size_t outsz, const char *rel);
int nextsu_mkdir_p(const char *path, mode_t mode);
int nextsu_write_all(int fd, const void *buf, size_t len);
int nextsu_read_file(const char *path, char **out, size_t *out_len, size_t max_size);
int nextsu_rm_rf(const char *path);
int nextsu_copy_file(const char *src, const char *dst, mode_t mode);
int nextsu_file_exists(const char *path);
char *nextsu_json_escape(const char *s);

/* module.c */
struct nextsu_module {
	char id[64];
	char name[128];
	char version[64];
	char version_code[32];
	char author[128];
	char description[256];
	bool enabled;
};

struct nextsu_module_list {
	struct nextsu_module *items;
	size_t count;
};

int nextsu_module_scan(struct nextsu_module_list *list);
void nextsu_module_list_free(struct nextsu_module_list *list);
int nextsu_module_install(const char *zip_path, char **payload, char **errmsg);
int nextsu_module_remove(const char *id, char **payload, char **errmsg);
int nextsu_module_set_enabled(const char *id, bool enabled, char **payload, char **errmsg);
int nextsu_run_boot_stage(const char *stage);
int nextsu_validate_module_id(const char *id);

/* zip.c */
int nextsu_zip_extract(const char *zip_path, const char *dest_dir, char **errmsg);

/* server.c */
int nextsu_server_run(const char *root);
extern volatile sig_atomic_t nextsu_stop_requested;

/* nextsud.c helpers */
int nextsu_daemon_boot(int run_daemon, const char *stage);

#endif /* NEXTSUD_H */
