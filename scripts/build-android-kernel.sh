#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Build nextsu.ko for one or more Android Common Kernel (ACK) targets listed
# in scripts/android-kernel-targets.txt.
#
# Usage:
#   scripts/build-android-kernel.sh [options]
#
# Options:
#   --target NAME            build one target (repeatable; default: all)
#   --list                   list supported targets and exit
#   --src-root DIR           ACK source root (default: /tmp/nextsu-ack-src)
#                            expects DIR/<ack-branch>/Makefile
#   --work DIR               kernel build output root (default: /tmp/nextsu-ack-work)
#   --out DIR                output directory (default: ./dist/kernels)
#   --fetch                  download missing ACK branches from android.googlesource.com
#   --manager-package NAME   CONFIG_NEXTSU_MANAGER_PACKAGE (default: com.nextsu.manager)
#   --cert-sha256 HEX[,HEX]  CONFIG_NEXTSU_MANAGER_CERT_SHA256 pin(s)
#   --jobs N                 parallel build jobs
#   -h, --help
#
# Environment:
#   NEXTSU_ACK_ARCHIVE_BASE  archive URL base
#                            (default: https://android.googlesource.com/kernel/common/+archive/refs/heads)
#   NEXTSU_ACK_SRC           same as --src-root
#   NEXTSU_ACK_WORK          same as --work
#   NEXTSU_KERNEL_OUT        same as --out
#   NEXTSU_KERNEL_MAKE_ARGS  forwarded to scripts/build-module.sh and the
#                            preparation make calls (default: LLVM=1 LLVM_IAS=1
#                            CROSS_COMPILE=aarch64-linux-gnu- so Linux 5.10
#                            targets correctly even on x86_64 hosts)
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
MANIFEST="$ROOT/scripts/android-kernel-targets.txt"
ACK_BASE=${NEXTSU_ACK_ARCHIVE_BASE:-https://android.googlesource.com/kernel/common/+archive/refs/heads}
SRC_ROOT=${NEXTSU_ACK_SRC:-/tmp/nextsu-ack-src}
WORK=${NEXTSU_ACK_WORK:-/tmp/nextsu-ack-work}
OUT=${NEXTSU_KERNEL_OUT:-"$ROOT/dist/kernels"}
PKG=com.nextsu.manager
CERT=
JOBS=
MAKEARGS=${NEXTSU_KERNEL_MAKE_ARGS:-LLVM=1 LLVM_IAS=1 CROSS_COMPILE=aarch64-linux-gnu-}
FETCH=0
TARGETS=
WANT_LIST=0

usage() {
	sed -n '3,32p' "$0" | sed 's/^# \{0,1\}//'
}

die() {
	echo "build-android-kernel: $*" >&2
	exit 1
}

list_targets() {
	awk -F '\t' '
		/^#/ || NF < 3 || $1 == "" { next }
		{ printf "%-18s %-18s %-5s %s\n", $1, $2, $3, $4 }
	' "$MANIFEST"
}

while [ $# -gt 0 ]; do
	case "$1" in
	--target)
		[ $# -ge 2 ] || die "--target needs a value"
		TARGETS="${TARGETS}$2
"
		shift 2
		;;
	--list) WANT_LIST=1; shift ;;
	--src-root) [ $# -ge 2 ] || die "--src-root needs a value"; SRC_ROOT=$2; shift 2 ;;
	--work) [ $# -ge 2 ] || die "--work needs a value"; WORK=$2; shift 2 ;;
	--out) [ $# -ge 2 ] || die "--out needs a value"; OUT=$2; shift 2 ;;
	--fetch) FETCH=1; shift ;;
	--manager-package)
		[ $# -ge 2 ] || die "--manager-package needs a value"; PKG=$2; shift 2 ;;
	--cert-sha256)
		[ $# -ge 2 ] || die "--cert-sha256 needs a value"; CERT=$2; shift 2 ;;
	--jobs) [ $# -ge 2 ] || die "--jobs needs a value"; JOBS=$2; shift 2 ;;
	-h|--help) usage; exit 0 ;;
	*) die "unknown argument: $1" ;;
	esac
done

if [ "$WANT_LIST" = 1 ]; then
	echo "Supported NextSU ACK targets (target / ACK branch / Linux / note):"
	list_targets
	exit 0
fi

[ -f "$MANIFEST" ] || die "missing target manifest: $MANIFEST"
if [ -n "$CERT" ]; then
	case "$CERT" in
	*[!0-9A-Fa-f:,[:space:]]*) die "invalid certificate pin list" ;;
	esac
fi
case "$PKG" in
""|*[!A-Za-z0-9_.]*) die "invalid package name: $PKG" ;;
esac
if [ -z "$JOBS" ]; then
	JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)
fi

target_field() {
	awk -F '\t' -v want="$1" -v col="$2" '
		/^#/ || NF < 3 { next }
		$1 == want { print $col; found = 1; exit }
		END { if (!found) exit 1 }
	' "$MANIFEST"
}

if [ -z "$TARGETS" ]; then
	TARGETS=$(awk -F '\t' '!/^#/ && NF >= 3 && $1 != "" { print $1 }' "$MANIFEST")
fi

validate_list=
for t in $TARGETS; do
	target_field "$t" 2 >/dev/null || die "unknown target: $t (use --list)"
	case "
$validate_list
" in
	*"
$t
"*)
		die "duplicate target requested: $t"
		;;
	esac
	validate_list="${validate_list}$t
"
done

fetch_branch() {
	branch=$1
	src="$SRC_ROOT/$branch"
	if [ -f "$src/.nextsu-ack-ready" ] && [ -f "$src/Makefile" ]; then
		return 0
	fi
	if [ "$FETCH" != 1 ]; then
		if [ -f "$src/Makefile" ] && [ -f "$src/scripts/Kbuild.include" ]; then
			return 0
		fi
		die "source for ACK branch $branch not found at $src (pass --fetch to download it)"
	fi
	command -v curl >/dev/null 2>&1 || die "curl is required for --fetch"
	command -v tar >/dev/null 2>&1 || die "tar is required for --fetch"
	mkdir -p "$SRC_ROOT"
	tgz="$SRC_ROOT/$branch.tar.gz"
	if [ ! -s "$tgz" ]; then
		echo "==> Downloading ACK branch $branch" >&2
		rm -f "$tgz.part"
		curl -fL --retry 3 --retry-delay 2 --connect-timeout 30 -sS \
			-o "$tgz.part" "$ACK_BASE/$branch.tar.gz"
		mv "$tgz.part" "$tgz"
	fi
	tmp="$src.extract.$$"
	rm -rf "$tmp"
	mkdir -p "$tmp"
	echo "==> Extracting $branch to $src" >&2
	if ! tar -xzf "$tgz" -C "$tmp"; then
		rm -rf "$tmp"
		die "failed to extract $tgz"
	fi
	if [ ! -f "$tmp/Makefile" ] || [ ! -f "$tmp/scripts/Kbuild.include" ]; then
		rm -rf "$tmp"
		rm -f "$tgz"
		die "archive for $branch is incomplete or not a kernel source tree"
	fi
	rm -rf "$src"
	mv "$tmp" "$src"
	: > "$src/.nextsu-ack-ready"
}

# Branches built as real GKI modules (MODVERSIONS + CFI + official CRCs).
# Other branches are still only compile checks.
is_gki_kmi() {
	[ "$1" = android12-5.10 ]
}

prepare_kernel() {
	ksrc=$1
	kout=$2
	branch=$3
	if [ -f "$kout/.nextsu-prepared" ]; then
		return 0
	fi
	[ -f "$ksrc/scripts/config" ] || die "source tree for $branch is incomplete: $ksrc"
	rm -rf "$kout"
	mkdir -p "$kout"
	echo "==> Configuring kernel build tree for $branch ($kout)" >&2
	log="$kout/nextsu-prepare.log"
	defconfig=defconfig
	if is_gki_kmi "$branch"; then
		defconfig=gki_defconfig
	fi
	# Extra make variables are intentionally word-split, as in build-module.sh.
	# shellcheck disable=SC2086
	if ! make -C "$ksrc" O="$kout" ARCH=arm64 $MAKEARGS "$defconfig" >"$log" 2>&1; then
		tail -n 60 "$log" >&2
		die "defconfig failed for $branch"
	fi
	if is_gki_kmi "$branch"; then
		# Keep every ABI-relevant option of the shipping GKI kernel. ThinLTO
		# only lowers build memory; CFI and struct layouts are unchanged.
		"$ksrc/scripts/config" --file "$kout/.config" \
			-d LTO_CLANG_FULL -e LTO_CLANG_THIN -d DEBUG_INFO
	else
		"$ksrc/scripts/config" --file "$kout/.config" \
			-e MODULES -e MODULE_UNLOAD -e KPROBES -e KALLSYMS \
			-e KALLSYMS_ALL -d MODVERSIONS -d DEBUG_INFO_BTF
	fi
	# shellcheck disable=SC2086
	if ! make -C "$ksrc" O="$kout" ARCH=arm64 $MAKEARGS olddefconfig >>"$log" 2>&1; then
		tail -n 60 "$log" >&2
		die "olddefconfig failed for $branch"
	fi
	echo "==> Running modules_prepare for $branch" >&2
	# shellcheck disable=SC2086
	if ! make -C "$ksrc" O="$kout" ARCH=arm64 $MAKEARGS -j"$JOBS" \
		modules_prepare >>"$log" 2>&1; then
		tail -n 80 "$log" >&2
		die "modules_prepare failed for $branch (full log: $log)"
	fi
	if is_gki_kmi "$branch"; then
		grep -q '^CONFIG_CFI_CLANG=y' "$kout/.config" ||
			die "CFI got disabled for $branch; check the clang version"
		python3 "$ROOT/tools/gki_symvers.py" \
			"$ksrc/android/abi_gki_aarch64.xml" "$kout/Module.symvers" ||
			die "could not generate Module.symvers for $branch"
	fi
	: > "$kout/.nextsu-prepared"
}

STAGE=$(mktemp -d "${TMPDIR:-/tmp}/nextsu-ack-build.XXXXXX")
cleanup() {
	rm -rf "$STAGE"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

mkdir -p "$OUT"
for t in $TARGETS; do
	branch=$(target_field "$t" 2)
	series=$(target_field "$t" 3)
	note=$(target_field "$t" 4 || true)
	state="$STAGE/$branch.ko"
	out="$OUT/nextsu-$t.ko"

	if [ -f "$state" ]; then
		echo "==> Reusing $branch build for $t (Linux $series)"
	else
		fetch_branch "$branch"
		src="$SRC_ROOT/$branch"
		kout="$WORK/$branch"
		if is_gki_kmi "$branch"; then
			# Same define as the official GKI build.config.
			export KCFLAGS=-D__ANDROID_COMMON_KERNEL__
		else
			unset KCFLAGS
		fi
		prepare_kernel "$src" "$kout" "$branch"
		echo "==> Building $t: nextsu.ko against $branch (Linux $series)"
		if [ -n "$CERT" ]; then
			NEXTSU_KERNEL_MAKE_ARGS="$MAKEARGS" \
			sh "$ROOT/scripts/build-module.sh" \
				--kdir "$src" --kout "$kout" --arch arm64 \
				--manager-package "$PKG" \
				--cert-sha256 "$CERT" \
				--jobs "$JOBS" --out "$state"
		else
			NEXTSU_KERNEL_MAKE_ARGS="$MAKEARGS" \
			sh "$ROOT/scripts/build-module.sh" \
				--kdir "$src" --kout "$kout" --arch arm64 \
				--manager-package "$PKG" \
				--jobs "$JOBS" --out "$state"
		fi
	fi

	if ! grep -a -F -q "$PKG" "$state"; then
		die "built module for $t does not contain package name $PKG"
	fi
	if [ -n "$CERT" ] && ! grep -a -F -q "$CERT" "$state"; then
		die "built module for $t does not contain the certificate pin"
	fi
	cp "$state" "$out"
	echo "Built $out ($branch, Linux $series)"
	if [ -n "$note" ]; then
		echo "    $note"
	fi
done

echo
echo "NextSU kernel modules:"
for t in $TARGETS; do
	echo "  $OUT/nextsu-$t.ko"
done
