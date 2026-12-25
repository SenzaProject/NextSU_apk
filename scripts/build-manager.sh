#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
#
# Build and sign the NextSU Android manager APK without Gradle.
#
# Required tools:
#   - JDK (javac, java, keytool)
#   - Android SDK platform android.jar (API 35)
#   - Android SDK build-tools (aapt2, zipalign, apksigner, d8.jar) or R8_JAR
#   - Android NDK r27+ (arm64-v8a JNI library)
#
# Environment:
#   ANDROID_HOME / ANDROID_SDK_ROOT   SDK location
#   ANDROID_JAR                       explicit android.jar path
#   ANDROID_NDK_HOME / ANDROID_NDK_ROOT
#   R8_JAR or D8_JAR                  explicit r8/d8 jar
#   NEXTSU_KEYSTORE                   signing keystore (default: manager/keys/manager.p12)
#   NEXTSU_KEYSTORE_PASS              keystore/key password (default: nextsu-dev-pass)
#   NEXTSU_KEY_ALIAS                  key alias (default: nextsu)
#   NEXTSU_MANAGER_OUT                output APK path
#   NEXTSU_MODULE_DIR                 directory with nextsu-<target>.ko modules
#                                     to bundle in assets/kernels (default:
#                                     <repo>/dist/kernels; missing modules are
#                                     skipped with a warning)
#   NEXTSU_LOADER_BIN                 prebuilt loader init ELF (default: build
#                                     loader/nextsu-init with the NDK)
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
VERSION=$(sed -n 's/^#define NEXTSU_VERSION_STR "\(.*\)"$/\1/p' \
	"$ROOT/include/uapi/nextsu.h")
VERSION=${VERSION:-0.1.0}
VERSION_CODE=${NEXTSU_VERSION_CODE:-1}
MIN_SDK=28
TARGET_SDK=35
BUILD=${NEXTSU_MANAGER_BUILD:-"$ROOT/manager/build"}
OUT_OVERRIDE=${NEXTSU_MANAGER_OUT:-}

die() {
	echo "build-manager: $*" >&2
	exit 1
}

find_android_jar() {
	for base in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}" \
		/usr/lib/android-sdk /opt/android-sdk /opt/android-sdk-linux \
		"${HOME:-}/Android/Sdk"; do
		[ -n "$base" ] || continue
		for api in 35 36 34 33; do
			p="$base/platforms/android-$api/android.jar"
			if [ -f "$p" ]; then
				printf '%s\n' "$p"
				return 0
			fi
		done
	done
	return 1
}

SORT_VERSION=
if printf '' | sort -V >/dev/null 2>&1; then
	SORT_VERSION=1
fi

sorted_tail() {
	if [ -n "$SORT_VERSION" ]; then
		sort -V | tail -n 1
	else
		sort | tail -n 1
	fi
}

find_build_tool() {
	tool=$1
	for base in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}" \
		/usr/lib/android-sdk /opt/android-sdk /opt/android-sdk-linux \
		"${HOME:-}/Android/Sdk"; do
		[ -n "$base" ] || continue
		p=$(ls -1 "$base"/build-tools/*/"$tool" 2>/dev/null |
			sorted_tail || true)
		if [ -n "$p" ] && [ -x "$p" ]; then
			printf '%s\n' "$p"
			return 0
		fi
	done
	command -v "$tool" 2>/dev/null || return 1
}

find_d8_jar() {
	if [ -n "${D8_JAR:-}" ]; then
		printf '%s\n' "$D8_JAR"
		return 0
	fi
	if [ -n "${R8_JAR:-}" ]; then
		printf '%s\n' "$R8_JAR"
		return 0
	fi
	for base in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}" \
		/usr/lib/android-sdk /opt/android-sdk /opt/android-sdk-linux \
		"${HOME:-}/Android/Sdk"; do
		[ -n "$base" ] || continue
		p=$(ls -1 "$base"/build-tools/*/lib/d8.jar 2>/dev/null |
			sorted_tail || true)
		if [ -n "$p" ] && [ -f "$p" ]; then
			printf '%s\n' "$p"
			return 0
		fi
	done
	return 1
}

find_ndk() {
	for base in "${ANDROID_NDK_HOME:-}" "${ANDROID_NDK_ROOT:-}"; do
		if [ -n "$base" ] && [ -d "$base" ]; then
			printf '%s\n' "$base"
			return 0
		fi
	done
	for base in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}" \
		/opt/android-sdk /opt/android-sdk-linux "${HOME:-}/Android/Sdk"; do
		[ -n "$base" ] || continue
		p=$(ls -1d "$base"/ndk/* 2>/dev/null | sorted_tail || true)
		if [ -n "$p" ] && [ -d "$p" ]; then
			printf '%s\n' "$p"
			return 0
		fi
	done
	return 1
}

[ -f "$ROOT/manager/AndroidManifest.xml" ] || die "manager sources missing"
JAVAC=${JAVAC:-$(command -v javac || true)}
JAVA=${JAVA:-$(command -v java || true)}
KEYTOOL=${KEYTOOL:-$(command -v keytool || true)}
ZIP=${ZIP:-$(command -v zip || true)}
[ -n "$JAVAC" ] || die "javac not found"
[ -n "$JAVA" ] || die "java not found"
[ -n "$KEYTOOL" ] || die "keytool not found"
[ -n "$ZIP" ] || die "zip not found"

if [ -n "${ANDROID_JAR:-}" ]; then
	:
else
	ANDROID_JAR=$(find_android_jar || true)
fi
[ -n "${ANDROID_JAR:-}" ] && [ -f "$ANDROID_JAR" ] ||
	die "android.jar not found (set ANDROID_JAR or ANDROID_HOME)"

AAPT2=${AAPT2:-$(find_build_tool aapt2 || true)}
ZIPALIGN=${ZIPALIGN:-$(find_build_tool zipalign || true)}
APKSIGNER=${APKSIGNER:-$(find_build_tool apksigner || true)}
D8_JAR=$(find_d8_jar || true)
[ -n "$AAPT2" ] || die "aapt2 not found"
[ -n "$ZIPALIGN" ] || die "zipalign not found"
[ -n "$APKSIGNER" ] || die "apksigner not found"
[ -n "$D8_JAR" ] && [ -f "$D8_JAR" ] ||
	die "d8/r8 jar not found (set D8_JAR, R8_JAR or ANDROID_HOME)"

NDK=$(find_ndk || true)
[ -n "$NDK" ] || die "Android NDK not found (set ANDROID_NDK_HOME)"
case "$BUILD" in
/*) ;;
*) BUILD="$PWD/$BUILD" ;;
esac
OUT=${OUT_OVERRIDE:-"$BUILD/NextSU-manager-$VERSION.apk"}
. "$ROOT/scripts/android-toolchain.sh"
nextsu_prepare_android_toolchain "$NDK" "$MIN_SDK" \
	"${TMPDIR:-/tmp}/nextsu-manager-toolchain" ||
	die "could not prepare Android arm64 toolchain"

KEYSTORE=${NEXTSU_KEYSTORE:-"$ROOT/manager/keys/manager.p12"}
KEYSTORE_PASS=${NEXTSU_KEYSTORE_PASS:-nextsu-dev-pass}
KEY_ALIAS=${NEXTSU_KEY_ALIAS:-nextsu}

echo "==> Building loader init (arm64)"
LOADER_BIN=${NEXTSU_LOADER_BIN:-}
if [ -z "$LOADER_BIN" ]; then
	LOADER_BIN="$BUILD/loader/nextsu-init"
	ANDROID_NDK_HOME="$NDK" ANDROID_NDK_ROOT="$NDK" \
		sh "$ROOT/scripts/build-loader.sh" --out "$LOADER_BIN" ||
		die "could not build loader init"
fi
[ -s "$LOADER_BIN" ] || die "loader init not found: $LOADER_BIN"

echo "==> Building JNI library (arm64-v8a, API $MIN_SDK)"
rm -rf "$BUILD/classes" "$BUILD/gen" "$BUILD/dex" "$BUILD/lib" \
	"$BUILD/apk-stage" "$BUILD/resources.apk" "$BUILD/app-unaligned.apk" \
	"$BUILD/app-aligned.apk" "$BUILD/res.zip" "$BUILD/sources.txt" \
	"$BUILD/classes.txt"
mkdir -p "$BUILD/gen" "$BUILD/classes" "$BUILD/dex" \
	"$BUILD/lib/arm64-v8a" "$BUILD/apk-stage/lib/arm64-v8a"

"$ANDROID_CC" -shared -fPIC -O2 -std=gnu11 \
	-Wall -Wextra -Wshadow -Wformat=2 \
	-I"$ROOT/include/uapi" -I"$ROOT/userspace/libnextsu/include" \
	-I"$ROOT/patcher" \
	-Wl,-z,relro,-z,now,-z,noexecstack,-z,max-page-size=16384 \
	-Wl,-soname,libnextsu_jni.so \
	"$ROOT/manager/jni/nextsu_jni.c" \
	"$ROOT/userspace/libnextsu/src/nextsu_client.c" \
	"$ROOT/patcher/sha1.c" "$ROOT/patcher/lz4.c" \
	"$ROOT/patcher/ramdisk.c" "$ROOT/patcher/bootimg.c" \
	"$ROOT/patcher/kmi.c" "$ROOT/patcher/patch.c" \
	-lz \
	-o "$BUILD/lib/arm64-v8a/libnextsu_jni.so"

echo "==> Compiling resources"
"$AAPT2" compile --dir "$ROOT/manager/res" -o "$BUILD/res.zip"
"$AAPT2" link \
	-o "$BUILD/resources.apk" \
	-I "$ANDROID_JAR" \
	--manifest "$ROOT/manager/AndroidManifest.xml" \
	"$BUILD/res.zip" \
	--java "$BUILD/gen" \
	--min-sdk-version "$MIN_SDK" \
	--target-sdk-version "$TARGET_SDK" \
	--version-code "$VERSION_CODE" \
	--version-name "$VERSION"

echo "==> Compiling Java sources"
find "$ROOT/manager/src" "$BUILD/gen" -name '*.java' -print > "$BUILD/sources.txt"
"$JAVAC" -encoding UTF-8 -source 8 -target 8 -Xlint:-options \
	-bootclasspath "$ANDROID_JAR" -classpath "$ANDROID_JAR" \
	-d "$BUILD/classes" @"$BUILD/sources.txt"

echo "==> Dexing with D8"
find "$BUILD/classes" -name '*.class' -print > "$BUILD/classes.txt"
"$JAVA" -cp "$D8_JAR" com.android.tools.r8.D8 --release \
	--min-api "$MIN_SDK" --lib "$ANDROID_JAR" \
	--output "$BUILD/dex" @"$BUILD/classes.txt"

echo "==> Staging APK payload (loader + kernel modules)"
cp "$BUILD/resources.apk" "$BUILD/app-unaligned.apk"
cp "$BUILD/dex/classes.dex" "$BUILD/apk-stage/classes.dex"
cp "$BUILD/lib/arm64-v8a/libnextsu_jni.so" \
	"$BUILD/apk-stage/lib/arm64-v8a/libnextsu_jni.so"
mkdir -p "$BUILD/apk-stage/assets/loader" \
	"$BUILD/apk-stage/assets/kernels"
cp "$LOADER_BIN" "$BUILD/apk-stage/assets/loader/nextsu-init"

MODULE_DIR=${NEXTSU_MODULE_DIR:-"$ROOT/dist/kernels"}
MODULE_COUNT=0
MISSING_MODULES=
if [ -d "$MODULE_DIR" ]; then
	while IFS=$(printf '\t') read -r target branch series note; do
		case "$target" in ''|'#'*) continue ;; esac
		src="$MODULE_DIR/nextsu-$target.ko"
		if [ -f "$src" ]; then
			cp "$src" "$BUILD/apk-stage/assets/kernels/nextsu-$target.ko"
			MODULE_COUNT=$((MODULE_COUNT + 1))
		else
			MISSING_MODULES="$MISSING_MODULES $target"
		fi
	done < "$ROOT/scripts/android-kernel-targets.txt"
fi
if [ "$MODULE_COUNT" -gt 0 ]; then
	echo "Bundled $MODULE_COUNT kernel module(s) from $MODULE_DIR"
	if [ -n "$MISSING_MODULES" ]; then
		echo "Warning: modules not found for:$MISSING_MODULES" >&2
	fi
else
	echo "Warning: no kernel modules found in $MODULE_DIR;" \
		"APK will build without bundled modules (set NEXTSU_MODULE_DIR)" >&2
fi

echo "==> Packaging APK"
(cd "$BUILD/apk-stage" && "$ZIP" -q -r -X "$BUILD/app-unaligned.apk" .)
"$ZIPALIGN" -f 4 "$BUILD/app-unaligned.apk" "$BUILD/app-aligned.apk"

if [ ! -f "$KEYSTORE" ]; then
	echo "==> No keystore found; generating development key"
	NEXTSU_KEYSTORE="$KEYSTORE" \
	NEXTSU_KEYSTORE_PASS="$KEYSTORE_PASS" \
	NEXTSU_KEY_ALIAS="$KEY_ALIAS" \
		sh "$ROOT/scripts/gen-manager-key.sh"
fi

echo "==> Signing APK (APK Signature Scheme v2)"
mkdir -p "$(dirname -- "$OUT")"
"$APKSIGNER" sign \
	--ks "$KEYSTORE" --ks-type PKCS12 --ks-key-alias "$KEY_ALIAS" \
	--ks-pass "pass:$KEYSTORE_PASS" --key-pass "pass:$KEYSTORE_PASS" \
	--v1-signing-enabled false --v2-signing-enabled true \
	--v3-signing-enabled false \
	--out "$OUT" "$BUILD/app-aligned.apk"

"$APKSIGNER" verify --verbose --print-certs "$OUT" \
	> "$BUILD/apksigner-verify.txt"
APKSIGNER_SHA=$(tr -d '\r' < "$BUILD/apksigner-verify.txt" |
	sed -n 's/^Signer #1 certificate SHA-256 digest: //p' | head -n 1)
PIN=$(sh "$ROOT/tools/cert-sha256.sh" "$OUT")
if [ -n "$APKSIGNER_SHA" ] && [ "$APKSIGNER_SHA" != "$PIN" ]; then
	die "certificate parser mismatch: apksigner=$APKSIGNER_SHA parser=$PIN"
fi
printf '%s\n' "$PIN" > "$BUILD/manager-cert.sha256"

echo
echo "APK:                         $OUT"
echo "Manager certificate SHA-256: $PIN"
echo "Kernel pin:                  CONFIG_NEXTSU_MANAGER_CERT_SHA256=\"$PIN\""
