#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
BUILD="$DIR/../build"
TEST="$BUILD/test_patcher"
BIN="$BUILD/nextsu-boot-patch"

# Shared storage and some FUSE mounts are noexec; always run test binaries
# from a temporary directory.
RUN=$(mktemp -d "${TMPDIR:-/tmp}/nextsu-patcher-tests.XXXXXX")
trap 'rm -rf "$RUN"' EXIT
cp "$TEST" "$BIN" "$RUN/"
chmod +x "$RUN/test_patcher" "$RUN/nextsu-boot-patch"
TEST="$RUN/test_patcher"
BIN="$RUN/nextsu-boot-patch"

"$TEST"

"$BIN" targets | grep -q '^android12-5.10'
"$BIN" targets | grep -q '^android17-6.18'
TARGET_COUNT=$("$BIN" targets | grep -c '^android')
[ "$TARGET_COUNT" -eq 9 ] || {
	echo "expected 9 targets, got $TARGET_COUNT" >&2
	exit 1
}
if "$BIN" inspect /nonexistent/nextsu-boot.img >/dev/null 2>&1; then
	echo "inspect unexpectedly succeeded on nonexistent file" >&2
	exit 1
fi

# End-to-end CLI test on a synthetic boot v4 image.
FIX="$RUN/fixture"
mkdir -p "$FIX"
"$TEST" --emit-fixture "$FIX"
OUT=$("$BIN" inspect "$FIX/boot.img")
printf '%s\n' "$OUT" | grep -qx 'header_version=4'
printf '%s\n' "$OUT" | grep -qx 'detected_kmi=android16-6.12'
printf '%s\n' "$OUT" | grep -qx 'patchable=1'
printf '%s\n' "$OUT" | grep -qx 'already_patched=0'
printf '%s\n' "$OUT" | grep -qx 'ramdisk_format=gzip'
PATCH_OUT=$("$BIN" patch --loader "$FIX/loader" --module "$FIX/module.ko" \
	"$FIX/boot.img" "$FIX/patched.img")
printf '%s\n' "$PATCH_OUT" | grep -qx 'target=android16-6.12'
printf '%s\n' "$PATCH_OUT" | grep -qx 'already_patched=0'
[ -s "$FIX/patched.img" ] || { echo "CLI patch produced no output" >&2; exit 1; }
AFTER=$("$BIN" inspect "$FIX/patched.img")
printf '%s\n' "$AFTER" | grep -qx 'detected_kmi=android16-6.12'
printf '%s\n' "$AFTER" | grep -qx 'patchable=1'
printf '%s\n' "$AFTER" | grep -qx 'already_patched=1'

# In-place patch must fail and leave the input untouched.
cp "$FIX/boot.img" "$FIX/boot.before"
if "$BIN" patch --loader "$FIX/loader" --module "$FIX/module.ko" \
	"$FIX/boot.img" "$FIX/boot.img" >"$RUN/inplace.log" 2>&1; then
	echo "in-place CLI patch unexpectedly succeeded" >&2
	exit 1
fi
cmp "$FIX/boot.img" "$FIX/boot.before"

# Target series mismatch must fail without leaving an output file.
if "$BIN" patch --target android14-6.1 --loader "$FIX/loader" \
	--module "$FIX/module.ko" "$FIX/boot.img" "$FIX/bad.img" \
	>"$RUN/mismatch.log" 2>&1; then
	echo "mismatched target CLI patch unexpectedly succeeded" >&2
	exit 1
fi
[ ! -e "$FIX/bad.img" ] || { echo "failed patch left output" >&2; exit 1; }

echo "patcher CLI tests: all passed"
