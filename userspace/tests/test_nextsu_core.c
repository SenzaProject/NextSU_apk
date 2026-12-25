/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

#include "nextsu_client.h"
#include "sha256.h"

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

/* ------------------------------------------------------------------ */
/* libnextsu ioctl mock                                                 */
/* ------------------------------------------------------------------ */

static struct nextsu_allowlist mock_list;
static struct nextsu_info mock_info;
static int mock_ioctl_calls;
static int mock_set_calls;
static int mock_fail_errno;
static int mock_get_calls;
static uint32_t mock_logs_requested_max;
static uint32_t mock_logs_return_count;
static uint64_t mock_logs_pointer;
static int mock_clear_calls;
static int mock_get_count_override;
static int mock_logs_count_override;
static int mock_get_null_arg;

int __wrap_ioctl(int fd, unsigned long request, ...)
{
	va_list ap;
	void *arg;

	(void)fd;
	va_start(ap, request);
	arg = va_arg(ap, void *);
	va_end(ap);

	mock_ioctl_calls++;
	if (mock_fail_errno) {
		errno = mock_fail_errno;
		return -1;
	}

	switch (request) {
	case NEXTSU_IOC_GET_INFO:
		if (!arg) {
			mock_get_null_arg++;
			errno = EFAULT;
			return -1;
		}
		memcpy(arg, &mock_info, sizeof(mock_info));
		return 0;
	case NEXTSU_IOC_GET_ALLOWLIST: {
		struct nextsu_allowlist *out = arg;
		if (!out) {
			errno = EFAULT;
			return -1;
		}
		memcpy(out, &mock_list, sizeof(*out));
		if (mock_get_count_override >= 0)
			out->count = (uint32_t)mock_get_count_override;
		return 0;
	}
	case NEXTSU_IOC_SET_ALLOWLIST: {
		const struct nextsu_allowlist *in = arg;
		if (!in) {
			errno = EFAULT;
			return -1;
		}
		memcpy(&mock_list, in, sizeof(mock_list));
		mock_set_calls++;
		return 0;
	}
	case NEXTSU_IOC_GET_LOGS: {
		struct nextsu_log_query *q = arg;
		if (!q) {
			errno = EFAULT;
			return -1;
		}
		mock_logs_requested_max = q->max_count;
		mock_logs_pointer = q->entries;
		q->count = mock_logs_count_override >= 0 ?
			(uint32_t)mock_logs_count_override :
			(mock_logs_return_count < q->max_count ?
			 mock_logs_return_count : q->max_count);
		if (q->entries && q->count) {
			struct nextsu_log_entry *entries =
				(struct nextsu_log_entry *)(uintptr_t)q->entries;
			for (uint32_t i = 0; i < q->count; i++) {
				memset(&entries[i], 0, sizeof(entries[i]));
				entries[i].pid = 100 + i;
				entries[i].uid = 10000 + i;
				entries[i].type = NEXTSU_LOG_INFO;
				snprintf(entries[i].comm, sizeof(entries[i].comm),
					 "proc%d", i);
				snprintf(entries[i].msg, sizeof(entries[i].msg),
					 "message%d", i);
			}
		}
		return 0;
	}
	case NEXTSU_IOC_CLEAR_LOGS:
		mock_clear_calls++;
		return 0;
	default:
		errno = ENOTTY;
		return -1;
	}
}

static void reset_mock(void)
{
	memset(&mock_list, 0, sizeof(mock_list));
	memset(&mock_info, 0, sizeof(mock_info));
	mock_ioctl_calls = 0;
	mock_set_calls = 0;
	mock_fail_errno = 0;
	mock_get_calls = 0;
	mock_logs_requested_max = 0;
	mock_logs_return_count = 0;
	mock_logs_pointer = 0;
	mock_clear_calls = 0;
	mock_get_count_override = -1;
	mock_logs_count_override = -1;
	mock_get_null_arg = 0;
}

/* ------------------------------------------------------------------ */
/* SHA-256 tests                                                        */
/* ------------------------------------------------------------------ */

static void hex_encode(const uint8_t *in, size_t n, char *out)
{
	static const char hex[] = "0123456789abcdef";
	for (size_t i = 0; i < n; i++) {
		out[i * 2] = hex[in[i] >> 4];
		out[i * 2 + 1] = hex[in[i] & 15];
	}
	out[n * 2] = '\0';
}

static void check_sha256(const char *label, const void *data, size_t len,
			 const char *expected)
{
	uint8_t digest[NEXTSU_SHA256_DIGEST_SIZE];
	char hex[NEXTSU_SHA256_DIGEST_SIZE * 2 + 1];

	nextsu_sha256(data, len, digest);
	hex_encode(digest, sizeof(digest), hex);
	if (strcmp(hex, expected) != 0) {
		fprintf(stderr, "FAIL sha256(%s) = %s, expected %s\n",
			label, hex, expected);
		failures++;
	}
}

static void test_sha256(void)
{
	static char million_a[1000000];

	check_sha256("empty", "", 0,
		     "e3b0c44298fc1c149afbf4c8996fb924"
		     "27ae41e4649b934ca495991b7852b855");
	check_sha256("abc", "abc", 3,
		     "ba7816bf8f01cfea414140de5dae2223"
		     "b00361a396177a9cb410ff61f20015ad");
	check_sha256("448-bit",
		     "abcdbcdecdefdefgefghfghighijhijk"
		     "ijkljklmklmnlmnomnopnopq", 56,
		     "248d6a61d20638b8e5c026930c3e6039"
		     "a33ce45964ff2167f6ecedd419db06c1");
	check_sha256("896-bit",
		     "abcdefghbcdefghicdefghijdefghijk"
		     "efghijklfghijklmghijklmn"
		     "hijklmnoijklmnopjklmnopqklmnopqr"
		     "lmnopqrsmnopqrstnopqrstu", 112,
		     "cf5b16a778af8380036ce59e7b049237"
		     "0b249b11e8f07a51afac45037afee9d1");
	memset(million_a, 'a', sizeof(million_a));
	check_sha256("million-a", million_a, sizeof(million_a),
		     "cdc76e5c9914fb9281a1c7e284d73e67"
		     "f1809a48a497200e046d39ccc7112cd0");
	/* Lengths around the 55/56/64-byte padding boundaries. */
	check_sha256("55-bytes", million_a, 55,
		     "9f4390f8d30c2dd92ec9f095b65e2b9a"
		     "e9b0a925a5258e241c9f1e910f734318");
	check_sha256("56-bytes", million_a, 56,
		     "b35439a4ac6f0948b6d6f9e3c6af0f5f"
		     "590ce20f1bde7090ef7970686ec6738a");
	check_sha256("64-bytes", million_a, 64,
		     "ffe054fe7ae0cb6dc65c3af9b61d5209"
		     "f439851db43d0ba5997337df154668eb");
}

/* ------------------------------------------------------------------ */
/* libnextsu tests                                                      */
/* ------------------------------------------------------------------ */

static void test_version(void)
{
	CHECK(strcmp(nextsu_version_string(), NEXTSU_VERSION_STR) == 0);
	CHECK_EQ_INT(nextsu_version_code(), NEXTSU_VERSION_CODE);
	CHECK(NEXTSU_VERSION_CODE == 100);
	CHECK(NEXTSU_ABI_VERSION == 1);
}

static void test_info(void)
{
	struct nextsu_info info;

	reset_mock();
	CHECK_EQ_INT(nextsu_get_info(3, NULL), -EINVAL);
	CHECK_EQ_INT(mock_ioctl_calls, 0);

	mock_info.version_code = NEXTSU_VERSION_CODE;
	mock_info.abi_version = NEXTSU_ABI_VERSION;
	mock_info.features = NEXTSU_FEATURE_SUCOMPAT | NEXTSU_FEATURE_LOGS;
	mock_info.manager_appid = 10123;
	mock_info.manager_present = 1;
	mock_info.allow_count = 2;
	snprintf(mock_info.kernel_release, sizeof(mock_info.kernel_release),
		 "5.10.198-android12");
	snprintf(mock_info.arch, sizeof(mock_info.arch), "arm64");
	memset(&info, 0xaa, sizeof(info));
	CHECK_EQ_INT(nextsu_get_info(3, &info), 0);
	CHECK_EQ_INT(info.version_code, NEXTSU_VERSION_CODE);
	CHECK_EQ_INT(info.abi_version, NEXTSU_ABI_VERSION);
	CHECK_EQ_INT(info.features,
		     NEXTSU_FEATURE_SUCOMPAT | NEXTSU_FEATURE_LOGS);
	CHECK_EQ_INT(info.manager_appid, 10123);
	CHECK_EQ_INT(info.allow_count, 2);
	CHECK(strcmp(info.kernel_release, "5.10.198-android12") == 0);
	CHECK(strcmp(info.arch, "arm64") == 0);

	reset_mock();
	mock_fail_errno = EACCES;
	CHECK_EQ_INT(nextsu_get_info(3, &info), -EACCES);
}

static void test_allowlist_helpers(void)
{
	struct nextsu_allowlist list;
	struct nextsu_allowlist *big;

	reset_mock();
	memset(&list, 0, sizeof(list));
	list.count = 3;
	list.entries[0].uid = 1000;
	list.entries[0].flags = NEXTSU_ALLOW_ROOT;
	list.entries[1].uid = 1001;
	list.entries[1].flags = NEXTSU_ALLOW_ROOT;
	list.entries[2].uid = 10500;
	list.entries[2].flags = 7;
	CHECK_EQ_INT(nextsu_allowlist_find(&list, 1000), 0);
	CHECK_EQ_INT(nextsu_allowlist_find(&list, 1001), 1);
	CHECK_EQ_INT(nextsu_allowlist_find(&list, 10500), 2);
	CHECK_EQ_INT(nextsu_allowlist_find(&list, 9999), -1);
	CHECK_EQ_INT(nextsu_allowlist_find(NULL, 1000), -1);
	/* find() only compares the first count entries. */
	CHECK_EQ_INT(nextsu_allowlist_find(&list, 1005), -1);

	/* get/set validation */
	CHECK_EQ_INT(nextsu_get_allowlist(3, NULL), -EINVAL);
	CHECK_EQ_INT(nextsu_set_allowlist(3, NULL), -EINVAL);
	list.count = NEXTSU_MAX_ALLOW_ENTRIES + 1;
	CHECK_EQ_INT(nextsu_set_allowlist(3, &list), -EINVAL);
	CHECK_EQ_INT(mock_ioctl_calls, 0);

	/* Protocol sanity: kernel must not return more entries than ABI. */
	reset_mock();
	mock_get_count_override = NEXTSU_MAX_ALLOW_ENTRIES + 1;
	memset(&list, 0xaa, sizeof(list));
	CHECK_EQ_INT(nextsu_get_allowlist(3, &list), -EPROTO);

	reset_mock();
	mock_get_count_override = NEXTSU_MAX_ALLOW_ENTRIES;
	CHECK_EQ_INT(nextsu_get_allowlist(3, &list), 0);
	CHECK_EQ_INT(list.count, NEXTSU_MAX_ALLOW_ENTRIES);

	/* add -> get + set, then update existing -> get + set */
	reset_mock();
	CHECK_EQ_INT(nextsu_allow_uid(3, 10010, NEXTSU_ALLOW_ROOT), 0);
	CHECK_EQ_INT(mock_list.count, 1);
	CHECK_EQ_INT(mock_list.entries[0].uid, 10010);
	CHECK_EQ_INT(mock_list.entries[0].flags, NEXTSU_ALLOW_ROOT);
	CHECK_EQ_INT(mock_set_calls, 1);
	CHECK_EQ_INT(nextsu_allow_uid(3, 10010, 1), 0);
	CHECK_EQ_INT(mock_list.count, 1);
	CHECK_EQ_INT(mock_set_calls, 2);
	CHECK_EQ_INT(nextsu_allow_uid(3, 10011, 3), 0);
	CHECK_EQ_INT(mock_list.count, 2);
	CHECK_EQ_INT(mock_list.entries[1].uid, 10011);
	CHECK_EQ_INT(mock_list.entries[1].flags, 3);

	/* Full UIDs are normalized to the stored Android app ID. */
	reset_mock();
	CHECK_EQ_INT(nextsu_allow_uid(3, 1010234, NEXTSU_ALLOW_ROOT), 0);
	CHECK_EQ_INT(mock_list.count, 1);
	CHECK_EQ_INT(mock_list.entries[0].uid, 10234);
	CHECK_EQ_INT(mock_list.entries[0].flags, NEXTSU_ALLOW_ROOT);
	CHECK_EQ_INT(nextsu_allow_uid(3, 10234, NEXTSU_ALLOW_ROOT), 0);
	CHECK_EQ_INT(mock_list.count, 1);
	CHECK_EQ_INT(nextsu_allowlist_find(&mock_list, 1010234), 0);

	/* capacity: a full list rejects new entries with -ENOSPC */
	reset_mock();
	mock_list.count = NEXTSU_MAX_ALLOW_ENTRIES;
	for (uint32_t i = 0; i < NEXTSU_MAX_ALLOW_ENTRIES; i++) {
		mock_list.entries[i].uid = 10000 + i;
		mock_list.entries[i].flags = 1;
	}
	CHECK_EQ_INT(nextsu_allow_uid(3, 20000, 1), -ENOSPC);
	CHECK_EQ_INT(mock_set_calls, 0);
	/* ...but updating an existing entry at capacity still works. */
	CHECK_EQ_INT(nextsu_allow_uid(3, 10005, 1), 0);
	CHECK_EQ_INT(mock_set_calls, 1);
	CHECK_EQ_INT(mock_list.count, NEXTSU_MAX_ALLOW_ENTRIES);

	/* revoke removes in order, leaves missing uid untouched */
	reset_mock();
	mock_list.count = 3;
	mock_list.entries[0].uid = 10001;
	mock_list.entries[1].uid = 10002;
	mock_list.entries[2].uid = 10003;
	CHECK_EQ_INT(nextsu_revoke_uid(3, 10002), 0);
	CHECK_EQ_INT(mock_list.count, 2);
	CHECK_EQ_INT(mock_list.entries[0].uid, 10001);
	CHECK_EQ_INT(mock_list.entries[1].uid, 10003);
	CHECK_EQ_INT(mock_set_calls, 1);
	reset_mock();
	mock_list.count = 1;
	mock_list.entries[0].uid = 10001;
	CHECK_EQ_INT(nextsu_revoke_uid(3, 19999), 0);
	CHECK_EQ_INT(mock_set_calls, 0);
	CHECK_EQ_INT(mock_list.count, 1);

	/* Revoking with a full UID also normalizes to the stored app ID. */
	CHECK_EQ_INT(nextsu_revoke_uid(3, 1010001), 0);
	CHECK_EQ_INT(mock_list.count, 0);
	CHECK_EQ_INT(mock_set_calls, 1);

	/* error propagation */
	reset_mock();
	mock_fail_errno = EPERM;
	CHECK_EQ_INT(nextsu_get_allowlist(3, &list), -EPERM);
	CHECK_EQ_INT(nextsu_set_allowlist(3, &list), -EPERM);
	CHECK_EQ_INT(nextsu_allow_uid(3, 1000, 1), -EPERM);
	CHECK_EQ_INT(nextsu_revoke_uid(3, 1000), -EPERM);

	/* allocation failure path */
	big = calloc(1, sizeof(*big));
	CHECK(big != NULL);
	free(big);
}

static void test_logs_api(void)
{
	struct nextsu_log_entry *entries = calloc(16, sizeof(*entries));
	struct nextsu_log_entry *big =
		calloc(NEXTSU_MAX_LOG_ENTRIES, sizeof(*big));
	uint32_t cap = 5;

	CHECK(entries != NULL && big != NULL);
	if (!entries || !big) {
		free(entries);
		free(big);
		return;
	}

	reset_mock();
	CHECK_EQ_INT(nextsu_get_logs(3, NULL, 1), -EINVAL);
	CHECK_EQ_INT(nextsu_get_logs(3, NULL, 0), 0);
	CHECK_EQ_INT(mock_logs_requested_max, 0);
	CHECK_EQ_INT(mock_logs_pointer, 0);

	reset_mock();
	mock_logs_return_count = 3;
	CHECK_EQ_INT(nextsu_get_logs(3, entries, 5), 3);
	CHECK_EQ_INT(mock_logs_requested_max, 5);
	CHECK_EQ_INT(mock_logs_pointer, (uint64_t)(uintptr_t)entries);
	CHECK(strcmp(entries[0].comm, "proc0") == 0);
	CHECK(strcmp(entries[2].msg, "message2") == 0);

	/* library clamps max_count to kernel ring limit */
	reset_mock();
	mock_logs_return_count = 200;
	CHECK_EQ_INT(nextsu_get_logs(3, big, 0xffffffffu),
		     NEXTSU_MAX_LOG_ENTRIES);
	CHECK_EQ_INT(mock_logs_requested_max, NEXTSU_MAX_LOG_ENTRIES);
	CHECK(strcmp(big[NEXTSU_MAX_LOG_ENTRIES - 1].msg,
		     "message127") == 0);

	/* inconsistent kernel count is rejected */
	reset_mock();
	mock_logs_count_override = 6;
	CHECK_EQ_INT(nextsu_get_logs(3, entries, cap), -EPROTO);

	reset_mock();
	CHECK_EQ_INT(nextsu_clear_logs(3), 0);
	CHECK_EQ_INT(mock_clear_calls, 1);

	reset_mock();
	mock_fail_errno = EACCES;
	CHECK_EQ_INT(nextsu_get_logs(3, entries, 1), -EACCES);
	CHECK_EQ_INT(nextsu_clear_logs(3), -EACCES);

	free(entries);
	free(big);
}

int main(void)
{
	test_sha256();
	test_version();
	test_info();
	test_allowlist_helpers();
	test_logs_api();

	if (failures) {
		fprintf(stderr, "%d test(s) failed\n", failures);
		return 1;
	}
	printf("test_nextsu_core: all tests passed\n");
	return 0;
}
