/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _NEXTSU_SHA256_H
#define _NEXTSU_SHA256_H

#ifdef NEXTSU_HOST_TEST
#include <stddef.h>
#include <stdint.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
#else
#include <linux/types.h>
#endif

#define NEXTSU_SHA256_DIGEST_SIZE 32

void nextsu_sha256(const u8 *data, size_t len, u8 out[NEXTSU_SHA256_DIGEST_SIZE]);

#endif /* _NEXTSU_SHA256_H */
