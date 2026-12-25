/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef NEXTSU_PATCH_KMI_H
#define NEXTSU_PATCH_KMI_H

#include <stddef.h>
#include <stdint.h>

#define NEXTSU_KMI_MAX_TARGETS 16

struct nextsu_kmi_target {
	const char *target;
	const char *series;
	const char *note;
};

const struct nextsu_kmi_target *nextsu_kmi_targets(size_t *count);
const struct nextsu_kmi_target *nextsu_kmi_find_target(const char *target);

/*
 * Extract a Linux release token ("6.12.52-android16-...") from a kernel image
 * or hint string.  Returns 1 if found, 0 otherwise.
 */
int nextsu_kmi_scan_kernel(const uint8_t *data, size_t len,
			   char *release, size_t release_len);
int nextsu_kmi_scan_hint(const char *hint, char *release, size_t release_len);

/*
 * Parse a release token into kernel series ("6.12") and the best matching
 * ACK target from the supported manifest.  Either output may be NULL.
 */
void nextsu_kmi_from_release(const char *release,
			     char *series, size_t series_len,
			     char *target, size_t target_len);

#endif
