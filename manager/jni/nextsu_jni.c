/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * JNI bridge between NextSU Manager (Java) and libnextsu.
 *
 * All JSON emitted here is pure ASCII: arbitrary bytes from kernel strings
 * are emitted as \u00XX escapes so the Java JSON parser always receives
 * valid UTF-8, even for non-UTF-8 process names.
 */
#define _GNU_SOURCE
#include <jni.h>

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nextsu_client.h"
#include "kmi.h"
#include "patch.h"

struct jbuf {
	char *data;
	size_t len;
	size_t cap;
	int oom;
};

static void jb_reserve(struct jbuf *b, size_t extra)
{
	size_t need;
	size_t ncap;
	char *n;

	if (b->oom)
		return;
	if (extra > SIZE_MAX - b->len - 1) {
		b->oom = 1;
		return;
	}
	need = b->len + extra + 1;
	if (need <= b->cap)
		return;
	ncap = b->cap ? b->cap : 256;
	while (ncap < need) {
		if (ncap > SIZE_MAX / 2) {
			b->oom = 1;
			return;
		}
		ncap *= 2;
	}
	n = realloc(b->data, ncap);
	if (!n) {
		b->oom = 1;
		return;
	}
	b->data = n;
	b->cap = ncap;
}

static void jb_append(struct jbuf *b, const char *s)
{
	size_t n = strlen(s);

	jb_reserve(b, n);
	if (b->oom)
		return;
	memcpy(b->data + b->len, s, n);
	b->len += n;
	b->data[b->len] = '\0';
}

static void __attribute__((format(printf, 2, 3)))
jb_appendf(struct jbuf *b, const char *fmt, ...)
{
	va_list ap;
	char tmp[512];
	int n;

	va_start(ap, fmt);
	n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
	va_end(ap);
	if (n < 0) {
		b->oom = 1;
		return;
	}
	jb_reserve(b, (size_t)n);
	if (b->oom)
		return;
	if ((size_t)n < sizeof(tmp)) {
		memcpy(b->data + b->len, tmp, (size_t)n);
	} else {
		va_start(ap, fmt);
		vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
		va_end(ap);
	}
	b->len += (size_t)n;
	b->data[b->len] = '\0';
}

/* Append a JSON string literal using only ASCII characters. */
static void jb_json_string(struct jbuf *b, const char *s)
{
	const unsigned char *p = (const unsigned char *)(s ? s : "");
	char esc[8];

	jb_append(b, "\"");
	for (; *p; p++) {
		unsigned char c = *p;

		switch (c) {
		case '"':
			jb_append(b, "\\\"");
			break;
		case '\\':
			jb_append(b, "\\\\");
			break;
		case '\b':
			jb_append(b, "\\b");
			break;
		case '\f':
			jb_append(b, "\\f");
			break;
		case '\n':
			jb_append(b, "\\n");
			break;
		case '\r':
			jb_append(b, "\\r");
			break;
		case '\t':
			jb_append(b, "\\t");
			break;
		default:
			if (c < 0x20 || c >= 0x7f) {
				snprintf(esc, sizeof(esc), "\\u%04x", c);
				jb_append(b, esc);
			} else {
				esc[0] = (char)c;
				esc[1] = '\0';
				jb_append(b, esc);
			}
			break;
		}
		if (b->oom)
			return;
	}
	jb_append(b, "\"");
}

static jstring jbuf_to_jstring(JNIEnv *env, struct jbuf *b)
{
	jstring out;

	if (b->oom || !b->data) {
		free(b->data);
		return (*env)->NewStringUTF(env,
			"{\"ok\":false,\"error\":-12,\"message\":\"Out of memory\"}");
	}
	out = (*env)->NewStringUTF(env, b->data);
	free(b->data);
	return out;
}

static jstring make_error_json(JNIEnv *env, int code)
{
	struct jbuf b = {0};
	int e = code < 0 ? -code : code;
	const char *msg = (code == 0) ? "ok" : strerror(e);

	jb_appendf(&b, "{\"ok\":false,\"error\":%d,\"message\":", code);
	jb_json_string(&b, msg ? msg : "unknown error");
	jb_append(&b, "}");
	return jbuf_to_jstring(env, &b);
}

static void copy_cstr(char *dst, size_t dstsz, const char *src, size_t srcsz)
{
	size_t n = 0;

	if (dstsz == 0)
		return;
	while (n < srcsz && n + 1 < dstsz && src[n]) {
		dst[n] = src[n];
		n++;
	}
	dst[n] = '\0';
}

JNIEXPORT jint JNICALL
Java_com_nextsu_manager_NextSuNative_nativeOpenCtl(JNIEnv *env, jclass cls)
{
	(void)env;
	(void)cls;
	return (jint)nextsu_ctl_open();
}

JNIEXPORT void JNICALL
Java_com_nextsu_manager_NextSuNative_nativeCloseCtl(JNIEnv *env, jclass cls,
						    jint fd)
{
	(void)env;
	(void)cls;
	nextsu_ctl_close(fd);
}

JNIEXPORT jstring JNICALL
Java_com_nextsu_manager_NextSuNative_nativeGetInfoJson(JNIEnv *env, jclass cls,
						       jint fd)
{
	struct nextsu_info info;
	struct jbuf b = {0};
	char release[NEXTSU_KERNEL_RELEASE_LEN + 1];
	char arch[NEXTSU_ARCH_LEN + 1];
	int ret;

	(void)cls;
	ret = nextsu_get_info(fd, &info);
	if (ret)
		return make_error_json(env, ret);

	copy_cstr(release, sizeof(release), info.kernel_release,
		  sizeof(info.kernel_release));
	copy_cstr(arch, sizeof(arch), info.arch, sizeof(info.arch));

	jb_append(&b, "{\"ok\":true,\"versionCode\":");
	jb_appendf(&b, "%u,\"version\":\"%u.%u.%u\",\"abiVersion\":%u,",
		   info.version_code, info.version_code / 10000,
		   (info.version_code / 100) % 100, info.version_code % 100,
		   info.abi_version);
	jb_appendf(&b, "\"features\":%llu,\"managerAppid\":%u,"
		   "\"managerPresent\":%s,\"allowCount\":%u,\"kernelRelease\":",
		   (unsigned long long)info.features, info.manager_appid,
		   info.manager_present ? "true" : "false", info.allow_count);
	jb_json_string(&b, release);
	jb_append(&b, ",\"arch\":");
	jb_json_string(&b, arch);
	jb_append(&b, "}");
	return jbuf_to_jstring(env, &b);
}

JNIEXPORT jstring JNICALL
Java_com_nextsu_manager_NextSuNative_nativeGetAllowlistJson(JNIEnv *env,
							    jclass cls,
							    jint fd)
{
	struct nextsu_allowlist *list;
	struct jbuf b = {0};
	int ret;

	(void)cls;
	list = calloc(1, sizeof(*list));
	if (!list)
		return make_error_json(env, -ENOMEM);
	ret = nextsu_get_allowlist(fd, list);
	if (ret) {
		free(list);
		return make_error_json(env, ret);
	}

	jb_append(&b, "{\"ok\":true,\"count\":");
	jb_appendf(&b, "%u,\"entries\":[", list->count);
	for (uint32_t i = 0; i < list->count; i++) {
		if (i)
			jb_append(&b, ",");
		jb_appendf(&b, "{\"uid\":%u,\"flags\":%u}",
			   list->entries[i].uid, list->entries[i].flags);
	}
	jb_append(&b, "]}");
	free(list);
	return jbuf_to_jstring(env, &b);
}

JNIEXPORT jint JNICALL
Java_com_nextsu_manager_NextSuNative_nativeAllowUid(JNIEnv *env, jclass cls,
						    jint fd, jint uid,
						    jint flags)
{
	(void)env;
	(void)cls;
	return (jint)nextsu_allow_uid(fd, (uint32_t)uid, (uint32_t)flags);
}

JNIEXPORT jint JNICALL
Java_com_nextsu_manager_NextSuNative_nativeRevokeUid(JNIEnv *env, jclass cls,
						     jint fd, jint uid)
{
	(void)env;
	(void)cls;
	return (jint)nextsu_revoke_uid(fd, (uint32_t)uid);
}

JNIEXPORT jstring JNICALL
Java_com_nextsu_manager_NextSuNative_nativeGetLogsJson(JNIEnv *env, jclass cls,
						       jint fd,
						       jint maxCount)
{
	struct nextsu_log_entry *entries = NULL;
	struct jbuf b = {0};
	uint32_t want;
	int ret;

	(void)cls;
	if (maxCount < 0)
		maxCount = 0;
	if (maxCount > NEXTSU_MAX_LOG_ENTRIES)
		maxCount = NEXTSU_MAX_LOG_ENTRIES;
	want = (uint32_t)maxCount;
	if (want) {
		entries = calloc(want, sizeof(*entries));
		if (!entries)
			return make_error_json(env, -ENOMEM);
	}
	ret = nextsu_get_logs(fd, entries, want);
	if (ret < 0) {
		free(entries);
		return make_error_json(env, ret);
	}

	jb_append(&b, "{\"ok\":true,\"count\":");
	jb_appendf(&b, "%d,\"entries\":[", ret);
	for (int i = 0; i < ret; i++) {
		const struct nextsu_log_entry *e = &entries[i];
		char comm[NEXTSU_LOG_COMM_LEN + 1];
		char msg[NEXTSU_LOG_MSG_LEN + 1];

		copy_cstr(comm, sizeof(comm), e->comm, sizeof(e->comm));
		copy_cstr(msg, sizeof(msg), e->msg, sizeof(e->msg));
		if (i)
			jb_append(&b, ",");
		jb_appendf(&b, "{\"tsMs\":%llu,\"pid\":%u,\"uid\":%u,"
			   "\"type\":%u,\"comm\":",
			   (unsigned long long)(e->timestamp_ns / 1000000ULL),
			   e->pid, e->uid, e->type);
		jb_json_string(&b, comm);
		jb_append(&b, ",\"msg\":");
		jb_json_string(&b, msg);
		jb_append(&b, "}");
	}
	jb_append(&b, "]}");
	free(entries);
	return jbuf_to_jstring(env, &b);
}

JNIEXPORT jint JNICALL
Java_com_nextsu_manager_NextSuNative_nativeClearLogs(JNIEnv *env, jclass cls,
						     jint fd)
{
	(void)env;
	(void)cls;
	return (jint)nextsu_clear_logs(fd);
}

JNIEXPORT jstring JNICALL
Java_com_nextsu_manager_NextSuNative_nativeErrorString(JNIEnv *env, jclass cls,
						       jint code)
{
	const char *msg;
	char buf[160];
	int e = code < 0 ? -code : code;

	(void)cls;
	if (code == 0)
		return (*env)->NewStringUTF(env, "ok");
	msg = strerror(e);
	snprintf(buf, sizeof(buf), "%s (error %d)", msg ? msg : "unknown", e);
	return (*env)->NewStringUTF(env, buf);
}

/* ------------------------------------------------------------------ */
/* Boot image patcher bridge (Install screen)                         */
/* ------------------------------------------------------------------ */

static char *jstring_dup(JNIEnv *env, jstring value)
{
	const char *utf;
	char *copy;

	if (!value)
		return NULL;
	utf = (*env)->GetStringUTFChars(env, value, NULL);
	if (!utf)
		return NULL;
	copy = strdup(utf);
	(*env)->ReleaseStringUTFChars(env, value, utf);
	return copy;
}

static jstring make_text_error_json(JNIEnv *env, const char *message)
{
	struct jbuf b = {0};

	jb_append(&b, "{\"ok\":false,\"error\":");
	jb_json_string(&b, message ? message : "unknown error");
	jb_append(&b, "}");
	return jbuf_to_jstring(env, &b);
}

static void append_patch_result_fields(struct jbuf *b,
				       const struct nextsu_patch_result *r)
{
	jb_appendf(b, "\"headerVersion\":%u,\"pageSize\":%u,"
		   "\"kernelSize\":%u,\"ramdiskSize\":%u,"
		   "\"signatureSize\":%u,\"hasKernel\":%s,"
		   "\"hasRamdisk\":%s,\"patchable\":%s,"
		   "\"alreadyPatched\":%s,\"cpioEntries\":%u,"
		   "\"detected\":%s,\"signatureStripped\":%s,",
		   r->boot.header_version, r->boot.page_size,
		   r->boot.kernel_size, r->boot.ramdisk_size,
		   r->boot.signature_size,
		   r->has_kernel ? "true" : "false",
		   r->has_ramdisk ? "true" : "false",
		   r->patchable ? "true" : "false",
		   r->already_patched ? "true" : "false",
		   r->cpio_entries,
		   r->detected ? "true" : "false",
		   r->signature_stripped ? "true" : "false");
	jb_appendf(b, "\"outputRamdiskSize\":%u,\"inputSize\":%llu,"
		   "\"outputSize\":%llu,\"ramdiskFormat\":",
		   r->output_ramdisk_size,
		   (unsigned long long)r->input_size,
		   (unsigned long long)r->output_size);
	jb_json_string(b, r->ramdisk_format);
	jb_append(b, ",\"kmiSource\":");
	jb_json_string(b, r->kmi_source);
	jb_append(b, ",\"kernelRelease\":");
	jb_json_string(b, r->kernel_release);
	jb_append(b, ",\"kernelSeries\":");
	jb_json_string(b, r->kernel_series);
	jb_append(b, ",\"detectedKmi\":");
	jb_json_string(b, r->detected_kmi);
	jb_append(b, ",\"target\":");
	jb_json_string(b, r->target);
	jb_append(b, ",\"warning\":");
	jb_json_string(b, r->warning);
}

JNIEXPORT jstring JNICALL
Java_com_nextsu_manager_NextSuNative_nativeGetTargetsJson(JNIEnv *env, jclass cls)
{
	const struct nextsu_kmi_target *targets;
	size_t count = 0, i;
	struct jbuf b = {0};

	(void)cls;
	targets = nextsu_kmi_targets(&count);
	jb_append(&b, "{\"ok\":true,\"targets\":[");
	for (i = 0; i < count; i++) {
		if (i)
			jb_append(&b, ",");
		jb_append(&b, "{\"name\":");
		jb_json_string(&b, targets[i].target);
		jb_append(&b, ",\"series\":");
		jb_json_string(&b, targets[i].series);
		jb_append(&b, ",\"note\":");
		jb_json_string(&b, targets[i].note);
		jb_append(&b, "}");
	}
	jb_append(&b, "]}");
	return jbuf_to_jstring(env, &b);
}

JNIEXPORT jstring JNICALL
Java_com_nextsu_manager_NextSuNative_nativeInspectBoot(JNIEnv *env, jclass cls,
						       jstring path,
						       jstring hint)
{
	char *path_c = NULL, *hint_c = NULL;
	struct nextsu_patch_result res;
	struct jbuf b = {0};
	char err[512] = "";
	jstring out;
	int rc;

	(void)cls;
	path_c = jstring_dup(env, path);
	hint_c = jstring_dup(env, hint);
	if (!path_c) {
		free(hint_c);
		return make_text_error_json(env, "Out of memory");
	}
	rc = nextsu_boot_inspect_file(path_c, hint_c, &res, err, sizeof(err));
	free(path_c);
	free(hint_c);
	if (rc != 0)
		return make_text_error_json(env, err[0] ? err : "inspect failed");
	jb_append(&b, "{\"ok\":true,");
	append_patch_result_fields(&b, &res);
	jb_append(&b, "}");
	out = jbuf_to_jstring(env, &b);
	return out;
}

JNIEXPORT jstring JNICALL
Java_com_nextsu_manager_NextSuNative_nativePatchBoot(JNIEnv *env, jclass cls,
						     jstring in_path,
						     jstring out_path,
						     jstring loader_path,
						     jstring module_path,
						     jstring target,
						     jstring hint)
{
	char *in_c = NULL, *out_c = NULL, *loader_c = NULL, *mod_c = NULL;
	char *target_c = NULL, *hint_c = NULL;
	struct nextsu_patch_result res;
	struct jbuf b = {0};
	char err[512] = "";
	jstring result;
	int rc;

	(void)cls;
	in_c = jstring_dup(env, in_path);
	out_c = jstring_dup(env, out_path);
	loader_c = jstring_dup(env, loader_path);
	mod_c = jstring_dup(env, module_path);
	target_c = jstring_dup(env, target);
	hint_c = jstring_dup(env, hint);
	if (!in_c || !out_c || !loader_c || !mod_c) {
		result = make_text_error_json(env, "Out of memory");
		goto cleanup;
	}
	rc = nextsu_boot_patch_file(in_c, out_c, loader_c, mod_c,
				    target_c, hint_c, &res, err, sizeof(err));
	if (rc != 0) {
		result = make_text_error_json(env,
					      err[0] ? err : "patch failed");
		goto cleanup;
	}
	jb_append(&b, "{\"ok\":true,");
	append_patch_result_fields(&b, &res);
	jb_append(&b, "}");
	result = jbuf_to_jstring(env, &b);

cleanup:
	free(in_c);
	free(out_c);
	free(loader_c);
	free(mod_c);
	free(target_c);
	free(hint_c);
	return result;
}
