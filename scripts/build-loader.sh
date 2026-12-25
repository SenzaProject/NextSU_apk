#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Build the freestanding NextSU boot loader init (arm64 Android, static ELF).
#
# Usage:
#   scripts/build-loader.sh [--out FILE]
#
# Environment:
#   ANDROID_NDK_HOME / ANDROID_NDK_ROOT   Android NDK location
#   HOST_CLANG                           fallback host clang (see android-toolchain.sh)
#   NEXTSU_LOADER_OUT                    output path
#   NEXTSU_LOADER_CC                     explicit compiler (host testing)
#
# Default output: loader/build-android/nextsu-init
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=${NEXTSU_LOADER_OUT:-"$ROOT/loader/build-android/nextsu-init"}
CC_OVERRIDE=${NEXTSU_LOADER_CC:-}

die() {
	echo "build-loader: $*" >&2
	exit 1
}

if [ $# -gt 0 ]; then
	case "$1" in
	--out) [ $# -ge 2 ] || die "--out needs a value"; OUT=$2; shift 2 ;;
	-h|--help) echo "Usage: scripts/build-loader.sh [--out FILE]"; exit 0 ;;
	*) die "unknown argument: $1" ;;
	esac
fi

if [ -n "$CC_OVERRIDE" ]; then
	CC=$CC_OVERRIDE
else
	NDK=${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}
	if [ -z "$NDK" ]; then
		for base in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}" \
			/opt/android-sdk /opt/android-sdk-linux \
			"${HOME:-}/Android/Sdk"; do
			[ -n "$base" ] || continue
			for d in "$base"/ndk/*; do
				[ -d "$d" ] && NDK=$d
			done
		done
	fi
	[ -n "$NDK" ] && [ -d "$NDK" ] ||
		die "Android NDK not found (set ANDROID_NDK_HOME)"
	. "$ROOT/scripts/android-toolchain.sh"
	nextsu_prepare_android_toolchain "$NDK" 28 \
		"${TMPDIR:-/tmp}/nextsu-loader-toolchain" ||
		die "could not prepare Android arm64 toolchain"
	CC=$ANDROID_CC
fi

mkdir -p "$(dirname -- "$OUT")"
# shellcheck disable=SC2086
"$CC" \
	-static -nostdlib -fno-pie \
	-ffreestanding -fno-builtin -fno-stack-protector \
	-fno-asynchronous-unwind-tables -fno-unwind-tables \
	-Os -Wall -Wextra -Wshadow -Wformat=2 \
	-Wl,--build-id=none -Wl,-e,_start -Wl,-z,max-page-size=16384 \
	"$ROOT/loader/nextsu_init.c" \
	-o "$OUT"

READELF=
if [ -n "${ANDROID_READELF:-}" ]; then
	READELF=$ANDROID_READELF
elif command -v llvm-readelf >/dev/null 2>&1; then
	READELF=llvm-readelf
elif command -v readelf >/dev/null 2>&1; then
	READELF=readelf
fi
if [ -n "$READELF" ]; then
	if ! "$READELF" -h "$OUT" | grep -q 'AArch64'; then
		die "$OUT is not an AArch64 ELF"
	fi
	if "$READELF" -l "$OUT" | grep -q 'INTERP'; then
		die "$OUT must be a static executable (PT_INTERP found)"
	fi
fi
echo "Built loader init: $OUT"
