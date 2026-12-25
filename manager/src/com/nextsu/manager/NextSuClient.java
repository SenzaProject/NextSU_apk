/* SPDX-License-Identifier: GPL-2.0-only */
package com.nextsu.manager;

import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.IOException;
import java.util.ArrayList;
import java.util.List;

/**
 * Java client for the NextSU supercall interface.  Each instance owns one
 * anonymous-inode fd created through the prctl() bootstrap.  Instances are
 * short-lived and used from a background thread.
 */
final class NextSuClient implements AutoCloseable {
    private static final String TAG = "NextSuClient";

    static final int FEATURE_SUCOMPAT = 1 << 0;
    static final int FEATURE_MANAGER_AUTH = 1 << 1;
    static final int FEATURE_LOGS = 1 << 2;
    static final int FEATURE_ALLOWLIST_PERSIST = 1 << 3;
    static final int FEATURE_SELINUX_DOMAIN = 1 << 4;

    static final int ALLOW_ROOT = 1;

    private int fd;

    private NextSuClient(int fd) {
        this.fd = fd;
    }

    static NextSuClient open() throws IOException {
        int fd = NextSuNative.nativeOpenCtl();
        if (fd < 0) {
            throw new NextSuException(fd, NextSuNative.nativeErrorString(fd));
        }
        return new NextSuClient(fd);
    }

    @Override
    public void close() {
        if (fd >= 0) {
            NextSuNative.nativeCloseCtl(fd);
            fd = -1;
        }
    }

    private void ensureOpen() throws IOException {
        if (fd < 0) {
            throw new IOException("supercall fd is already closed");
        }
    }

    private JSONObject parse(String json) throws IOException {
        if (json == null) {
            throw new IOException("native bridge returned no data");
        }
        try {
            JSONObject obj = new JSONObject(json);
            if (!obj.optBoolean("ok", false)) {
                int code = obj.optInt("error", -5);
                String msg = obj.optString("message", "kernel operation failed");
                throw new NextSuException(code, msg);
            }
            return obj;
        } catch (JSONException e) {
            throw new IOException("malformed response from native bridge", e);
        }
    }

    private static void checkResult(int ret) throws NextSuException {
        if (ret < 0) {
            throw new NextSuException(ret, NextSuNative.nativeErrorString(ret));
        }
    }

    Info getInfo() throws IOException {
        ensureOpen();
        JSONObject obj = parse(NextSuNative.nativeGetInfoJson(fd));
        Info info = new Info();
        info.versionCode = obj.optInt("versionCode", 0);
        info.version = obj.optString("version", "unknown");
        info.abiVersion = obj.optInt("abiVersion", 0);
        info.features = obj.optLong("features", 0);
        info.managerAppid = obj.optLong("managerAppid", 0xFFFFFFFFL);
        info.managerPresent = obj.optBoolean("managerPresent", false);
        info.allowCount = obj.optInt("allowCount", 0);
        info.kernelRelease = obj.optString("kernelRelease", "");
        info.arch = obj.optString("arch", "");
        return info;
    }

    List<AllowEntry> getAllowlist() throws IOException {
        ensureOpen();
        JSONObject obj = parse(NextSuNative.nativeGetAllowlistJson(fd));
        JSONArray array = obj.optJSONArray("entries");
        List<AllowEntry> out = new ArrayList<>();
        if (array != null) {
            for (int i = 0; i < array.length(); i++) {
                JSONObject item = array.optJSONObject(i);
                if (item == null) {
                    continue;
                }
                AllowEntry entry = new AllowEntry();
                entry.uid = item.optInt("uid", 0);
                entry.flags = item.optInt("flags", 0);
                out.add(entry);
            }
        }
        Log.d(TAG, "fetched " + out.size() + " allowlist entries");
        return out;
    }

    void allowUid(int appId, int flags) throws IOException {
        ensureOpen();
        checkResult(NextSuNative.nativeAllowUid(fd, appId, flags));
    }

    void revokeUid(int appId) throws IOException {
        ensureOpen();
        checkResult(NextSuNative.nativeRevokeUid(fd, appId));
    }

    List<LogEntry> getLogs(int maxCount) throws IOException {
        ensureOpen();
        JSONObject obj = parse(NextSuNative.nativeGetLogsJson(fd, maxCount));
        JSONArray array = obj.optJSONArray("entries");
        List<LogEntry> out = new ArrayList<>();
        if (array != null) {
            for (int i = 0; i < array.length(); i++) {
                JSONObject item = array.optJSONObject(i);
                if (item == null) {
                    continue;
                }
                LogEntry entry = new LogEntry();
                entry.tsMs = item.optLong("tsMs", 0);
                entry.pid = item.optInt("pid", 0);
                entry.uid = item.optInt("uid", 0);
                entry.type = item.optInt("type", 0);
                entry.comm = item.optString("comm", "");
                entry.msg = item.optString("msg", "");
                out.add(entry);
            }
        }
        return out;
    }

    void clearLogs() throws IOException {
        ensureOpen();
        checkResult(NextSuNative.nativeClearLogs(fd));
    }

    static final class NextSuException extends IOException {
        final int errorCode;

        NextSuException(int errorCode, String message) {
            super(message + " (error " + errorCode + ")");
            this.errorCode = errorCode;
        }
    }

    static final class Info {
        int versionCode;
        String version;
        int abiVersion;
        long features;
        long managerAppid;
        boolean managerPresent;
        int allowCount;
        String kernelRelease;
        String arch;

        boolean hasFeature(int feature) {
            return (features & feature) != 0;
        }
    }

    static final class AllowEntry {
        int uid;
        int flags;
    }

    static final class LogEntry {
        long tsMs;
        int pid;
        int uid;
        int type;
        String comm;
        String msg;
    }
}
