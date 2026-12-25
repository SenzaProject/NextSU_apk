#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""End-to-end tests for nextsud's control socket and the nextsu CLI."""

import json
import os
import shutil
import socket
import stat
import subprocess
import sys
import tempfile
import time
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
NEXTSUD = os.environ.get("NEXTSUD_BIN", os.path.join(ROOT, "nextsud", "build", "nextsud"))
NEXTSU = os.environ.get("NEXTSU_BIN", os.path.join(ROOT, "nextsu", "build", "nextsu"))

failures = 0


def check(cond, msg):
    global failures
    if not cond:
        print("FAIL:", msg, file=sys.stderr)
        failures += 1


def check_eq(actual, expected, msg):
    check(actual == expected, f"{msg}: got {actual!r}, expected {expected!r}")


def request(sock_path, line, timeout=10.0):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(timeout)
    s.connect(sock_path)
    if not line.endswith("\n"):
        line += "\n"
    s.sendall(line.encode())
    s.shutdown(socket.SHUT_WR)
    chunks = []
    while True:
        data = s.recv(65536)
        if not data:
            break
        chunks.append(data)
    s.close()
    return b"".join(chunks).decode(errors="replace")


def ok_payload(resp, msg):
    check(resp.startswith("OK\n"), f"{msg}: expected OK, got {resp[:120]!r}")
    return resp[3:] if resp.startswith("OK\n") else ""


def err_resp(resp, msg):
    check(resp.startswith("ERR "), f"{msg}: expected ERR, got {resp[:120]!r}")
    return resp[4:].strip() if resp.startswith("ERR ") else ""


def make_zip(path, entries):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as zf:
        for name, data in entries:
            if isinstance(data, tuple):
                payload, ext_attr = data
                zi = zipfile.ZipInfo(name)
                zi.create_system = 3
                zi.external_attr = ext_attr
                zf.writestr(zi, payload)
            else:
                zf.writestr(name, data)


def wait_for_socket(path, proc, timeout=8.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if proc.poll() is not None:
            return False
        if os.path.exists(path):
            try:
                if stat.S_ISSOCK(os.lstat(path).st_mode):
                    return True
            except FileNotFoundError:
                pass
        time.sleep(0.05)
    return False


def run(cmd, **kwargs):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=30, **kwargs)


def main():
    for binary in (NEXTSUD, NEXTSU):
        if not os.access(binary, os.X_OK):
            print(f"missing binary: {binary}", file=sys.stderr)
            return 2

    root = tempfile.mkdtemp(prefix="nextsu-daemon-test-")
    sock_path = os.path.join(root, "run", "nextsud.sock")
    log_path = os.path.join(root, "log", "nextsud.log")
    proc = None
    try:
        # ---------------- CLI basic behaviour ----------------
        r = run([NEXTSU, "version"])
        check_eq(r.returncode, 0, "nextsu version rc")
        check_eq(r.stdout.strip(), "NextSU 0.1.0", "nextsu version output")

        r = run([NEXTSU, "help"])
        check_eq(r.returncode, 0, "nextsu help rc")
        check("Usage: nextsu" in r.stdout, "nextsu help text")

        r = run([NEXTSU, "definitely-not-a-command"])
        check_eq(r.returncode, 2, "unknown command rc")
        check("unknown command" in r.stderr, "unknown command message")

        r = run([NEXTSU, "su", "--version"])
        check_eq(r.returncode, 0, "nextsu su --version rc")
        check_eq(r.stdout.strip(), "NextSU su 0.1.0", "su version output")

        # su fallback: works only when already root (stock kernel denies
        # everybody else).  Verify env sanitisation when it does run.
        env = os.environ.copy()
        env["LD_PRELOAD"] = "/nonexistent/libpreload.so"
        env["LD_LIBRARY_PATH"] = "/nonexistent"
        env.pop("NEXTSU_ROOT", None)
        if os.geteuid() == 0:
            r = run([NEXTSU, "--root", root, "su", "-c",
                     'printf "%s|%s|%s|%s" "$LD_PRELOAD" "$LD_LIBRARY_PATH" "$NEXTSU" "$NEXTSU_ROOT"'],
                    env=env)
            check_eq(r.returncode, 0, f"su -c rc (stderr={r.stderr!r})")
            check_eq(r.stdout, f"||1|{root}", "su env sanitisation")
        else:
            r = run([NEXTSU, "--root", root, "su", "-c", "echo nope"], env=env)
            check_eq(r.returncode, 1, "su non-root rc")
            check("permission denied" in r.stderr, "su non-root denial message")

        # Ensure argv[0] == "su" dispatches to su mode.
        su_link = os.path.join(root, "su")
        os.symlink(NEXTSU, su_link)
        r = run([su_link, "--help"])
        check_eq(r.returncode, 0, "argv0 su --help rc")
        check("NextSU su - execute" in r.stdout, "argv0 su help")

        # Stock-kernel CLI error paths.
        r = run([NEXTSU, "info"])
        kernel_present = (r.returncode == 0)
        if not kernel_present:
            check_eq(r.returncode, 1, "info on stock kernel rc")
            check("cannot open kernel supercall fd" in r.stderr,
                  "info stock kernel error")
        r = run([NEXTSU, "allow", "list"])
        if not kernel_present:
            check_eq(r.returncode, 1, "allow list on stock kernel rc")
            check("cannot open kernel supercall fd" in r.stderr,
                  "allow list stock kernel error")

        # ---------------- daemon startup ----------------
        proc = subprocess.Popen([NEXTSUD, "--root", root, "--foreground"],
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                text=True)
        check(wait_for_socket(sock_path, proc),
              "nextsud did not create control socket")
        if failures and proc.poll() is not None:
            out, err = proc.communicate(timeout=5)
            print("daemon output:", out, err, file=sys.stderr)
            return 1

        st = os.stat(sock_path)
        check_eq(stat.S_IMODE(st.st_mode), 0o600, "socket mode")
        rd = os.stat(os.path.join(root, "run"))
        check_eq(stat.S_IMODE(rd.st_mode), 0o700, "run dir mode")
        check(os.path.isfile(log_path), "daemon log created under log/")
        if os.path.isfile(log_path):
            logtxt = open(log_path, "r", encoding="utf-8", errors="replace").read()
            check("nextsud 0.1.0 starting" in logtxt, "log has startup line")

        # PING
        check_eq(request(sock_path, "PING"), "OK\npong\n", "PING response")
        # Empty request closes without response.
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.connect(sock_path)
        s.shutdown(socket.SHUT_WR)
        check_eq(s.recv(16), b"", "empty request")
        s.close()

        # STATUS
        status = ok_payload(request(sock_path, "STATUS"), "STATUS")
        fields = dict(line.split("=", 1) for line in status.splitlines() if "=" in line)
        check_eq(fields.get("version"), "0.1.0", "status version")
        check_eq(fields.get("protocol"), "1", "status protocol")
        check_eq(fields.get("root"), root, "status root")
        check_eq(fields.get("kernel_connected"), "no" if not kernel_present else "yes",
                 "status kernel_connected")
        check_eq(fields.get("module_count"), "0", "status module_count")
        check_eq(fields.get("module_enabled"), "0", "status module_enabled")
        check("selinux" in fields, "status has selinux field")
        check("pid" in fields, "status has pid field")

        # MODULE_LIST empty
        check_eq(request(sock_path, "MODULE_LIST json"), "OK\n[]\n",
                 "empty module list json")
        check_eq(request(sock_path, "MODULE_LIST text"), "OK\n",
                 "empty module list text")
        check_eq(request(sock_path, "MODULE_LIST"), "OK\n",
                 "empty module list default")

        # Errors
        e = err_resp(request(sock_path, "MODULE_INSTALL"), "install no path")
        check("requires a zip path" in e, f"install no path msg: {e!r}")
        e = err_resp(request(sock_path, "MODULE_REMOVE"), "remove no id")
        check("requires a module id" in e, f"remove no id msg: {e!r}")
        e = err_resp(request(sock_path, "MODULE_REMOVE ../evil"),
                     "remove invalid id")
        check("invalid module id" in e, f"remove invalid id msg: {e!r}")
        e = err_resp(request(sock_path, "FROBNICATE"), "unknown command")
        check("unknown command" in e, f"unknown command msg: {e!r}")

        # LOG output and last-N line trimming
        logresp = ok_payload(request(sock_path, "LOG 100"), "LOG")
        check("nextsud 0.1.0 starting" in logresp, "LOG contains startup")
        check("listening on" in logresp, "LOG contains listening")
        logresp1 = ok_payload(request(sock_path, "LOG 1"), "LOG 1")
        lines1 = [ln for ln in logresp1.splitlines() if ln.strip()]
        check_eq(len(lines1), 1, "LOG 1 returns exactly one line")
        logresp2 = ok_payload(request(sock_path, "LOG 2"), "LOG 2")
        lines2 = [ln for ln in logresp2.splitlines() if ln.strip()]
        check_eq(len(lines2), 2, "LOG 2 returns exactly two lines")
        check(logresp2.endswith(logresp1), "LOG 2 suffix matches LOG 1")

        # MODULE_INSTALL via socket
        good_zip = os.path.join(root, "good-module.zip")
        make_zip(good_zip, [
            ("module.prop",
             "id=daemonmod\nname=Daemon Module\nversion=v2.0\nversionCode=200\n"
             "author=Bob\n"),
            ("system/file.txt", "payload-data"),
        ])
        p = ok_payload(request(sock_path, f"MODULE_INSTALL {good_zip}"),
                       "MODULE_INSTALL valid")
        check("Installed module daemonmod" in p, f"install payload: {p!r}")

        lst = json.loads(ok_payload(request(sock_path, "MODULE_LIST json"),
                                    "MODULE_LIST after install"))
        check_eq(len(lst), 1, "one module installed")
        if lst:
            m = lst[0]
            check_eq(m.get("id"), "daemonmod", "module id")
            check_eq(m.get("name"), "Daemon Module", "module name")
            check_eq(m.get("version"), "v2.0", "module version")
            check_eq(m.get("versionCode"), "200", "module versionCode")
            check_eq(m.get("author"), "Bob", "module author")
            check_eq(m.get("enabled"), True, "module enabled")

        txt = ok_payload(request(sock_path, "MODULE_LIST text"), "list text")
        check(txt.startswith("daemonmod\tDaemon Module\tv2.0\t200\tBob\t\t1\n"),
              f"module text list: {txt!r}")

        # Duplicate install fails.
        e = err_resp(request(sock_path, f"MODULE_INSTALL {good_zip}"),
                     "duplicate install")
        check("already installed" in e, f"duplicate msg: {e!r}")

        # Disable/enable via socket.
        ok_payload(request(sock_path, "MODULE_DISABLE daemonmod"), "disable")
        lst = json.loads(ok_payload(request(sock_path, "MODULE_LIST json"),
                                    "list after disable"))
        check_eq(lst[0].get("enabled"), False, "module disabled")
        txt = ok_payload(request(sock_path, "MODULE_LIST text"), "list text off")
        check(txt.rstrip().endswith("\t0"), f"module text default off: {txt!r}")
        ok_payload(request(sock_path, "MODULE_ENABLE daemonmod"), "enable")
        lst = json.loads(ok_payload(request(sock_path, "MODULE_LIST json"),
                                    "list after enable"))
        check_eq(lst[0].get("enabled"), True, "module re-enabled")

        # Malicious archives via socket: traversal and symlink.
        bad_zip = os.path.join(root, "traversal.zip")
        make_zip(bad_zip, [
            ("module.prop", "id=evilmod\nname=Evil\n"),
            ("../escaped.txt", "escape"),
        ])
        e = err_resp(request(sock_path, f"MODULE_INSTALL {bad_zip}"),
                     "traversal install")
        check("zip:" in e or "module.prop" in e, f"traversal msg: {e!r}")
        check(not os.path.exists(os.path.join(root, "escaped.txt")),
              "no escaped file after traversal zip")

        sym_zip = os.path.join(root, "symlink.zip")
        make_zip(sym_zip, [
            ("module.prop", "id=symmod\nname=Sym\n"),
            ("evil-link", ("/etc/passwd", (stat.S_IFLNK | 0o777) << 16)),
        ])
        e = err_resp(request(sock_path, f"MODULE_INSTALL {sym_zip}"),
                     "symlink install")
        check("symbolic links" in e, f"symlink msg: {e!r}")

        # MODULE_REMOVE via socket.
        p = ok_payload(request(sock_path, "MODULE_REMOVE daemonmod"),
                       "MODULE_REMOVE")
        check("Removed module daemonmod" in p, f"remove payload: {p!r}")
        check_eq(ok_payload(request(sock_path, "MODULE_LIST json"), "list empty"),
                 "[]\n", "module list empty after remove")

        # ---------------- CLI talking to the running daemon ----------------
        r = run([NEXTSU, "--root", root, "module", "install", good_zip])
        check_eq(r.returncode, 0, f"CLI module install rc: {r.stderr}")
        check("Installed module daemonmod" in r.stdout, "CLI install output")
        r = run([NEXTSU, "--root", root, "module", "list", "--json"])
        check_eq(r.returncode, 0, "CLI module list --json rc")
        check_eq(json.loads(r.stdout)[0]["id"], "daemonmod", "CLI list json")
        r = run([NEXTSU, "--root", root, "module", "list"])
        check_eq(r.returncode, 0, "CLI module list text rc")
        check("[on ] daemonmod  Daemon Module  (200)  v2.0" in r.stdout,
              f"CLI list text: {r.stdout!r}")
        check("by Bob" in r.stdout, f"CLI list author: {r.stdout!r}")
        r = run([NEXTSU, "--root", root, "module", "disable", "daemonmod"])
        check_eq(r.returncode, 0, "CLI module disable rc")
        check("disabled" in r.stdout, "CLI disable output")
        r = run([NEXTSU, "--root", root, "module", "enable", "daemonmod"])
        check_eq(r.returncode, 0, "CLI module enable rc")
        r = run([NEXTSU, "--root", root, "module", "remove", "daemonmod"])
        check_eq(r.returncode, 0, "CLI module remove rc")
        check("Removed module daemonmod" in r.stdout, "CLI remove output")
        r = run([NEXTSU, "--root", root, "module", "install",
                 os.path.join(root, "does-not-exist.zip")])
        check_eq(r.returncode, 1, "CLI install missing zip rc")
        check("No such file" in r.stderr, "CLI install missing zip msg")

        r = run([NEXTSU, "--root", root, "status"])
        check("nextsud status:" in r.stdout, "CLI status shows daemon status")
        check("kernel interface:" in r.stdout, "CLI status shows kernel heading")
        check("version=0.1.0" in r.stdout, "CLI status daemon version")
        if not kernel_present:
            check_eq(r.returncode, 1, "CLI status stock kernel rc")
        r = run([NEXTSU, "--root", root, "log"])
        if not kernel_present:
            check_eq(r.returncode, 1, "CLI log stock kernel rc")
            check("cannot open kernel supercall fd" in r.stderr,
                  "CLI log stock kernel error")
        else:
            check_eq(r.returncode, 0, "CLI log rc")

        # ---------------- shutdown ----------------
        check_eq(request(sock_path, "STOP"), "OK\nstopping\n", "STOP response")
        try:
            rc = proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            rc = -9
        check_eq(rc, 0, "nextsud exit code after STOP")
        check(not os.path.exists(sock_path), "socket removed on shutdown")
        if os.path.isfile(log_path):
            logtxt = open(log_path, "r", encoding="utf-8", errors="replace").read()
            check("nextsud stopping" in logtxt, "log has shutdown line")
    finally:
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
        shutil.rmtree(root, ignore_errors=True)

    if failures:
        print(f"{failures} test(s) failed", file=sys.stderr)
        return 1
    print("test_daemon.py: all tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
