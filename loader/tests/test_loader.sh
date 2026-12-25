#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Host test for the NextSU boot-time loader init.  Compiles the freestanding
# loader for x86_64 with test paths and verifies that it:
#   - tries finit_module() on the configured module path,
#   - records a status line without aborting on failure/error,
#   - chains to the original init preserving argv/envp,
#   - falls back to /init.orig when /init.nextsu.orig is missing.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
CC=${CC:-cc}
TMP=$(mktemp -d "${TMPDIR:-/tmp}/nextsu-loader-test.XXXXXX")
cleanup() {
	rm -rf "$TMP"
}
trap cleanup EXIT

compile_loader() {
	out=$1
	orig=$2
	fallback=$3
	module=$4
	status=$5
	# shellcheck disable=SC2086
	"$CC" -static -nostdlib -fno-pie -ffreestanding -fno-builtin \
		-fno-stack-protector -fno-asynchronous-unwind-tables \
		-fno-unwind-tables -Os -Wall -Wextra -Wshadow -Wformat=2 \
		-Wl,--build-id=none -Wl,-e,_start \
		-DNEXTSU_LOADER_ORIG_PATH="\"$orig\"" \
		-DNEXTSU_LOADER_FALLBACK_ORIG_PATH="\"$fallback\"" \
		-DNEXTSU_LOADER_MODULE_PATH="\"$module\"" \
		-DNEXTSU_LOADER_STATUS_PATH="\"$status\"" \
		"$ROOT/loader/nextsu_init.c" -o "$out"
}

make_orig_init() {
	cat > "$1" <<'SCRIPT'
#!/bin/sh
{
	echo "env=$TEST_ENV"
	echo "argc=$#"
	i=1
	for a in "$@"; do
		echo "arg$i=$a"
		i=$((i + 1))
	done
} > "$TEST_OUT"
SCRIPT
	chmod 755 "$1"
}

mkdir -p "$TMP/nextsu"

# Case 1: missing module -> status notes open failure, original init runs.
make_orig_init "$TMP/orig-init"
compile_loader "$TMP/loader1" "$TMP/orig-init" "$TMP/missing-fallback" \
	"$TMP/nextsu/nextsu.ko" "$TMP/nextsu/loader.status"
TEST_ENV=preserved TEST_OUT="$TMP/out1" \
	"$TMP/loader1" alpha "two words"
[ -f "$TMP/out1" ] || { echo "original init did not run (case 1)" >&2; exit 1; }
grep -q '^env=preserved$' "$TMP/out1"
grep -q '^argc=2$' "$TMP/out1"
grep -q '^arg1=alpha$' "$TMP/out1"
grep -q '^arg2=two words$' "$TMP/out1"
grep -q '^module_open_failed error=2$' "$TMP/nextsu/loader.status" || {
	echo "unexpected status (case 1):" >&2
	cat "$TMP/nextsu/loader.status" >&2
	exit 1
}

# Case 2: invalid module present -> finit_module rejects it, init still runs.
printf 'not a kernel module' > "$TMP/nextsu/nextsu.ko"
TEST_ENV=preserved TEST_OUT="$TMP/out2" "$TMP/loader1" beta
[ -f "$TMP/out2" ] || { echo "original init did not run (case 2)" >&2; exit 1; }
grep -q '^arg1=beta$' "$TMP/out2"
grep -q '^module_rejected error=[0-9]' "$TMP/nextsu/loader.status" || {
	echo "unexpected status (case 2):" >&2
	cat "$TMP/nextsu/loader.status" >&2
	exit 1
}

# Case 3: missing /init.nextsu.orig -> chain to fallback original init.
make_orig_init "$TMP/fallback-init"
rm -f "$TMP/nextsu/nextsu.ko" "$TMP/nextsu/loader.status"
compile_loader "$TMP/loader3" "$TMP/does-not-exist" "$TMP/fallback-init" \
	"$TMP/nextsu/nextsu.ko" "$TMP/nextsu/loader.status"
TEST_ENV=fallback TEST_OUT="$TMP/out3" "$TMP/loader3" gamma
[ -f "$TMP/out3" ] || { echo "fallback init did not run (case 3)" >&2; exit 1; }
grep -q '^env=fallback$' "$TMP/out3"
grep -q '^arg1=gamma$' "$TMP/out3"
# Loader wrote module failure first, then the fallback exec succeeded, so the
# final status should still be the module failure (no exec_failed overwrite).
grep -q '^module_open_failed error=2$' "$TMP/nextsu/loader.status"

echo "loader host tests: all passed"
