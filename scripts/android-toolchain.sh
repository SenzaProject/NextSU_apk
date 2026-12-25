# SPDX-License-Identifier: GPL-2.0-only
# shellcheck shell=sh
#
# Locate an Android NDK and prepare an arm64 (API 28+) compiler command.
# Source this file, then call:
#
#   nextsu_prepare_android_toolchain /path/to/ndk 28 /path/to/scratch
#
# On success the following variables are set and exported:
#   ANDROID_CC        compiler executable (NDK clang or a generated wrapper)
#   ANDROID_AR        archiver executable
#   ANDROID_READELF   ELF reader executable (optional, may be empty)
#   ANDROID_SYSROOT   NDK sysroot path
#
# On x86_64 hosts with a normal NDK installation the NDK's own clang wrapper
# is used directly.  If the NDK's prebuilt binaries cannot execute on the
# host (for example an aarch64 host with an x86_64 NDK), the function falls
# back to a host clang with --target/--sysroot and a tiny resource directory
# that points at the NDK's arm64 compiler-rt builtins.

nextsu_prepare_android_toolchain() {
	_ndk=$1
	_api=$2
	_work=$3

	if [ -z "$_ndk" ] || [ ! -d "$_ndk" ]; then
		echo "android-toolchain: NDK directory not found: $_ndk" >&2
		return 1
	fi

	_prebuilt=
	for _d in "$_ndk"/toolchains/llvm/prebuilt/*; do
		if [ -d "$_d/sysroot" ]; then
			_prebuilt=$_d
			break
		fi
	done
	if [ -z "$_prebuilt" ]; then
		echo "android-toolchain: no NDK LLVM prebuilt found under $_ndk" >&2
		return 1
	fi
	ANDROID_SYSROOT=$_prebuilt/sysroot

	ANDROID_CC=
	_cand=$_prebuilt/bin/aarch64-linux-android${_api}-clang
	if [ -x "$_cand" ] && "$_cand" --version >/dev/null 2>&1; then
		ANDROID_CC=$_cand
	else
		_host_clang=${HOST_CLANG:-}
		if [ -z "$_host_clang" ]; then
			_host_clang=$(command -v clang 2>/dev/null || true)
		fi
		if [ -z "$_host_clang" ] || ! "$_host_clang" --version >/dev/null 2>&1; then
			echo "android-toolchain: NDK clang cannot run here and no host clang was found (set HOST_CLANG)" >&2
			return 1
		fi
		_host_res=$("$_host_clang" -print-resource-dir)
		_builtins=
		for _b in "$_prebuilt"/lib/clang/*/lib/linux/libclang_rt.builtins-aarch64-android.a; do
			if [ -f "$_b" ]; then
				_builtins=$_b
			fi
		done
		if [ -z "$_builtins" ]; then
			echo "android-toolchain: arm64 compiler-rt builtins not found in $_prebuilt" >&2
			return 1
		fi
		mkdir -p "$_work"
		_res=$_work/android-resource
		_rt=$_res/lib/aarch64-unknown-linux-android${_api}
		mkdir -p "$_rt"
		ln -sfn "$_host_res/include" "$_res/include"
		ln -sfn "$_builtins" "$_rt/libclang_rt.builtins.a"
		_cc=$_work/android-cc
		cat > "$_cc" <<EOF
#!/bin/sh
exec "$_host_clang" --target=aarch64-linux-android${_api} \\
	--sysroot="$_prebuilt/sysroot" -resource-dir="$_res" \\
	-rtlib=compiler-rt "\$@"
EOF
		chmod +x "$_cc"
		ANDROID_CC=$_cc
	fi

	ANDROID_AR=
	_ar=$_prebuilt/bin/llvm-ar
	if [ -x "$_ar" ] && "$_ar" --version >/dev/null 2>&1; then
		ANDROID_AR=$_ar
	else
		for _cand in llvm-ar ar; do
			if command -v "$_cand" >/dev/null 2>&1 &&
				"$_cand" --version >/dev/null 2>&1; then
				ANDROID_AR=$(command -v "$_cand")
				break
			fi
		done
	fi
	if [ -z "$ANDROID_AR" ]; then
		echo "android-toolchain: no usable archiver (llvm-ar or ar) found" >&2
		return 1
	fi

	ANDROID_READELF=
	_cand=$_prebuilt/bin/llvm-readelf
	if [ -x "$_cand" ] && "$_cand" --version >/dev/null 2>&1; then
		ANDROID_READELF=$_cand
	else
		for _cand in llvm-readelf readelf; do
			if command -v "$_cand" >/dev/null 2>&1 &&
				"$_cand" --version >/dev/null 2>&1; then
				ANDROID_READELF=$(command -v "$_cand")
				break
			fi
		done
	fi

	export ANDROID_CC ANDROID_AR ANDROID_READELF ANDROID_SYSROOT
	return 0
}
