/* SPDX-License-Identifier: GPL-2.0-only */
#include "kmi.h"
#include "ramdisk.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct nextsu_kmi_target targets[] = {
	{ "android12-5.10", "5.10", "Android 12, kernel 5.10 ACK" },
	{ "android13-5.10", "5.10", "Android 13, kernel 5.10 ACK" },
	{ "android13-5.15", "5.15", "Android 13, kernel 5.15 ACK" },
	{ "android14-5.15", "5.15", "Android 14, kernel 5.15 ACK" },
	{ "android14-6.1", "6.1", "Android 14, kernel 6.1 ACK" },
	{ "android15-6.6", "6.6", "Android 15, kernel 6.6 ACK" },
	{ "android15-6.12", "6.12", "Alias of 6.12 ACK" },
	{ "android16-6.12", "6.12", "Android 16, kernel 6.12 ACK" },
	{ "android17-6.18", "6.18", "Android 17, kernel 6.18 ACK" },
};

const struct nextsu_kmi_target *nextsu_kmi_targets(size_t *count)
{
	if (count)
		*count = sizeof(targets) / sizeof(targets[0]);
	return targets;
}

const struct nextsu_kmi_target *nextsu_kmi_find_target(const char *target)
{
	size_t i, n = sizeof(targets) / sizeof(targets[0]);

	if (!target)
		return NULL;
	for (i = 0; i < n; i++) {
		if (strcmp(targets[i].target, target) == 0)
			return &targets[i];
	}
	return NULL;
}

static int plausible_release(const char *s)
{
	int digits = 0;

	while (isdigit((unsigned char)*s)) {
		s++;
		digits++;
	}
	if (digits == 0 || *s != '.')
		return 0;
	s++;
	digits = 0;
	while (isdigit((unsigned char)*s)) {
		s++;
		digits++;
	}
	return digits > 0;
}

static void copy_release_token(const char *src, size_t avail,
			       char *out, size_t out_len)
{
	size_t i = 0;

	if (!out || out_len == 0)
		return;
	while (i < avail && i + 1 < out_len &&
	       src[i] && !isspace((unsigned char)src[i]) &&
	       src[i] != '\0') {
		out[i] = src[i];
		i++;
	}
	out[i] = '\0';
}

int nextsu_kmi_scan_kernel(const uint8_t *data, size_t len,
			   char *release, size_t release_len)
{
	static const char marker[] = "Linux version ";
	size_t mlen = sizeof(marker) - 1;
	size_t i;

	if (!data || !release || release_len == 0)
		return 0;
	release[0] = '\0';
	if (len < mlen)
		return 0;
	for (i = 0; i + mlen < len; i++) {
		if (data[i] == 'L' &&
		    memcmp(data + i, marker, mlen) == 0) {
			const char *s = (const char *)(data + i + mlen);
			size_t avail = len - i - mlen;

			if (plausible_release(s)) {
				copy_release_token(s, avail, release,
						   release_len);
				return 1;
			}
		}
	}
	return 0;
}

int nextsu_kmi_scan_hint(const char *hint, char *release, size_t release_len)
{
	static const char marker[] = "Linux version ";
	const char *p;
	size_t avail;

	if (!hint || !release || release_len == 0)
		return 0;
	release[0] = '\0';
	p = strstr(hint, marker);
	if (p) {
		p += sizeof(marker) - 1;
		avail = strlen(p);
		if (plausible_release(p)) {
			copy_release_token(p, avail, release, release_len);
			return 1;
		}
	}
	p = hint;
	while (*p && isspace((unsigned char)*p))
		p++;
	if (plausible_release(p)) {
		copy_release_token(p, strlen(p), release, release_len);
		return 1;
	}
	return 0;
}

static int parse_leading_series(const char *release, char *series,
				size_t series_len)
{
	const char *p = release;
	const char *start = p;
	unsigned long major, minor;
	char *end;

	while (isspace((unsigned char)*p))
		p++;
	if (!isdigit((unsigned char)*p))
		return 0;
	major = strtoul(p, &end, 10);
	if (end == p || *end != '.')
		return 0;
	p = end + 1;
	if (!isdigit((unsigned char)*p))
		return 0;
	minor = strtoul(p, &end, 10);
	if (end == p)
		return 0;
	(void)start;
	snprintf(series, series_len, "%lu.%lu", major, minor);
	return 1;
}

static int release_android_major(const char *release)
{
	const char *p = release;

	while ((p = strstr(p, "android")) != NULL) {
		p += 7;
		if (isdigit((unsigned char)*p)) {
			unsigned long v = strtoul(p, NULL, 10);

			if (v >= 9 && v <= 30)
				return (int)v;
		}
	}
	return 0;
}

void nextsu_kmi_from_release(const char *release,
			     char *series, size_t series_len,
			     char *target, size_t target_len)
{
	char ser[16] = "";
	int android;

	if (target && target_len)
		target[0] = '\0';
	if (series && series_len)
		series[0] = '\0';
	if (!release || !*release)
		return;
	if (!parse_leading_series(release, ser, sizeof(ser))) {
		if (series && series_len)
			snprintf(series, series_len, "%s", "");
		return;
	}
	if (series && series_len)
		snprintf(series, series_len, "%s", ser);
	android = release_android_major(release);

	if (!target || target_len == 0)
		return;
	if (strcmp(ser, "5.10") == 0) {
		snprintf(target, target_len, "%s",
			 android >= 13 ? "android13-5.10" : "android12-5.10");
	} else if (strcmp(ser, "5.15") == 0) {
		snprintf(target, target_len, "%s",
			 android >= 14 ? "android14-5.15" : "android13-5.15");
	} else if (strcmp(ser, "6.1") == 0) {
		snprintf(target, target_len, "%s", "android14-6.1");
	} else if (strcmp(ser, "6.6") == 0) {
		snprintf(target, target_len, "%s", "android15-6.6");
	} else if (strcmp(ser, "6.12") == 0) {
		snprintf(target, target_len, "%s", "android16-6.12");
	} else if (strcmp(ser, "6.18") == 0) {
		snprintf(target, target_len, "%s", "android17-6.18");
	}
}
