#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Build nextsu, nextsud and libnextsu for Android arm64 (API 28+) with
# the NDK's clang.  Outputs go to userspace/*/build-android so host test
# artifacts are left untouched.
#
# Environment: ANDROID_NDK_HOME / ANDROID_NDK_ROOT (or SDK ndk/), NEXTSU_ANDROID_API.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
API=${NEXTSU_ANDROID_API:-28}
BUILD=${NEXTSU_ANDROID_BUILD:-build-android}

die() {
	echo "build-userspace-android: $*" >&2
	exit 1
}

NDK=${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}
if [ -z "$NDK" ]; then
	for base in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}" \
		/opt/android-sdk /opt/android-sdk-linux "${HOME:-}/Android/Sdk"; do
		[ -n "$base" ] || continue
		for d in "$base"/ndk/*; do
			[ -d "$d" ] && NDK=$d
		done
	done
fi
[ -n "$NDK" ] && [ -d "$NDK" ] ||
	die "Android NDK not found (set ANDROID_NDK_HOME)"

. "$ROOT/scripts/android-toolchain.sh"
nextsu_prepare_android_toolchain "$NDK" "$API" \
	"${TMPDIR:-/tmp}/nextsu-userspace-toolchain" ||
	die "could not prepare Android arm64 toolchain"

make -C "$ROOT/userspace/libnextsu" BUILD="$BUILD" \
	CC="$ANDROID_CC" AR="$ANDROID_AR" \
	LDFLAGS="-Wl,-z,max-page-size=16384"
make -C "$ROOT/userspace/nextsu" BUILD="$BUILD" LIB_BUILD="$BUILD" \
	CC="$ANDROID_CC" AR="$ANDROID_AR" \
	LDFLAGS="-Wl,-z,max-page-size=16384"
make -C "$ROOT/userspace/nextsud" BUILD="$BUILD" LIB_BUILD="$BUILD" \
	CC="$ANDROID_CC" AR="$ANDROID_AR" \
	LDFLAGS="-Wl,-z,max-page-size=16384"

READELF=$ANDROID_READELF
for bin in "$ROOT/userspace/nextsu/$BUILD/nextsu" \
	"$ROOT/userspace/nextsud/$BUILD/nextsud"; do
	[ -x "$bin" ] || die "missing output $bin"
	if [ -n "$READELF" ]; then
		"$READELF" -h "$bin" | grep -q 'AArch64' ||
			die "$bin is not an AArch64 ELF"
	fi
done

echo
echo "Android arm64 userspace binaries:"
echo "  $ROOT/userspace/nextsu/$BUILD/nextsu"
echo "  $ROOT/userspace/nextsud/$BUILD/nextsud"
echo "  $ROOT/userspace/libnextsu/$BUILD/libnextsu.a"
