/* SPDX-License-Identifier: GPL-2.0-only */
package com.nextsu.manager;

/** Thin JNI binding to libnextsu (see manager/jni/nextsu_jni.c). */
final class NextSuNative {
    static {
        System.loadLibrary("nextsu_jni");
    }

    private NextSuNative() {
    }

    static native int nativeOpenCtl();

    static native void nativeCloseCtl(int fd);

    static native String nativeGetInfoJson(int fd);

    static native String nativeGetAllowlistJson(int fd);

    static native int nativeAllowUid(int fd, int uid, int flags);

    static native int nativeRevokeUid(int fd, int uid);

    static native String nativeGetLogsJson(int fd, int maxCount);

    static native int nativeClearLogs(int fd);

    static native String nativeErrorString(int code);
}
