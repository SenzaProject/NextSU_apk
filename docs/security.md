# NextSU security model

NextSU is a root manager: a bug in this code, in the kernel module, or in the
manager signing key can compromise the device. This document explains what
v0.1.0 does and does not protect against. Read it before installing NextSU on
a daily-use device.

## Trust boundaries

| Component | Trust level | Notes |
| --- | --- | --- |
| Kernel module | Fully trusted | Runs in kernel context; can patch syscalls |
| Manager signing key | Fully trusted | Anyone holding it can build an authenticated manager |
| Manager APK | Trusted only after 3-factor authentication | Package name + uid registration + certificate pin |
| Allowlisted apps | Trusted for `su` | Receive the `su` redirect; see user/profile scope caveats |
| `nextsud` socket clients | Root | Socket is root-only (`0600`) on Android |
| Module ZIPs and scripts | Root-equivalent at install/run | Install only from sources you trust |
| Other apps | Untrusted | Can open a supercall fd, cannot use privileged ioctls |

## Manager authentication

A non-root caller is treated as the manager only when the kernel verifies all
three factors:

1. **Package name** equals `CONFIG_NEXTSU_MANAGER_PACKAGE`
   (default `com.nextsu.manager`).
2. **App ID registration**: `/data/system/packages.list` contains a line
   whose first field is exactly that package name and whose uid equals the
   caller's uid.
3. **Certificate pin**: the first signer certificate of the APK's APK
   Signature Scheme v2 block has SHA-256 equal to one of the configured
   `CONFIG_NEXTSU_MANAGER_CERT_SHA256` values. The APK path comes from
   `/data/system/packages.xml`.

Consequences:

* Building an APK with the same package name but a different signing key
  fails authentication. The pin must be changed in the kernel build, not on
  the device.
* Android's package manager verifies signatures at install/update time; the
  kernel independently parses the v2 block to confirm the pinned certificate
  is present in the installed artifact.
* The package list is cached for 5 seconds and the certificate check is
  memoised within that snapshot, bounding work an untrusted app can trigger.
* Authentication is cached on the supercall fd and bound to the uid, so
  sharing the fd across processes or uids does not extend privilege.
* Root (`uid 0`) is always privileged, regardless of manager configuration,
  for recovery and development.

Use a dedicated release keystore with a strong password, back it up offline,
and never commit it. If the key leaks, rebuild and redistribute the kernel
module with a new pin.

## Supercall interface

`prctl(NEXTSU_PRCTL_MAGIC, NEXTSU_PRCTL_INSTALL_FD, &fd, 0, 0)` is available
to every process and creates an anonymous-inode fd. The fd alone grants no
privilege:

* `GET_INFO` is unprivileged and exposes only version, feature bits, manager
  presence, allowlist count and the kernel release string.
* Allowlist and log ioctls require uid 0 or a verified manager.
* All userspace pointers are copied with checked `copy_from_user` /
  `copy_to_user` helpers, list and string lengths are bounded, and malformed
  counts/flags are rejected.

## Allowlist semantics

* Entries are keyed by Android app ID (`uid % 100000`); app ID 0 is rejected.
  Duplicate normalized app IDs, unknown flags and lists larger than 512
  entries are rejected atomically.
* Persistence writes `/data/adb/nextsu/allowlist` using kernel root
  credentials before swapping the live snapshot. If the write fails, the
  live allowlist is unchanged.
* **Caveat:** the kernel checks only the caller's uid (its app ID). Android
  may assign the same app ID to the same app across secondary users, work
  profiles, and the owner. NextSU v0.1 does not distinguish users or
  profiles. Do not install apps from untrusted users/profiles if you rely on
  per-user separation.

## `su` redirect and credentials

When a trusted uid executes `/system/bin/su`, the kernel builds credentials
from `init_task`, commits them for the exec, opens
`/data/adb/nextsu/bin/nextsu`, and calls the original `execveat` on that file
descriptor with the caller's argv/envp. If exec fails, the old credentials are
committed back and a `DENIED` log entry is emitted.

* Root credentials are scoped to the redirect and to short VFS operations
  (`override_creds()` around individual reads/writes), never left installed
  on return to userspace.
* The `nextsu` binary strips `LD_PRELOAD`, `LD_LIBRARY_PATH`, `LD_AUDIT` and
  related loader variables before spawning a shell.
* **SELinux limitation:** v0.1 does not inject policy or transition the
  process into a `su` domain. The redirected process runs with uid 0 but
  keeps the caller's SELinux domain, so enforcing policy still constrains
  what it can read or execute. This is the main security gap to close after
  v0.1.
* **seccomp limitation:** seccomp filters installed by the calling app remain
  active across exec. The su compatibility path does not disable them.
* `su` mode itself checks `geteuid() == 0`; the root credential is granted by
  the kernel redirect, not by the binary being setuid.

## `nextsud` and modules

* The control socket `<root>/run/nextsud.sock` is created root-only (`0600`)
  inside a `0700` `run` directory. It must never be exposed to apps or
  network sockets.
* Module management is intentionally not available in the manager app in
  v0.1; it is reachable only from root via `nextsu module` or the socket.
* Installing a ZIP runs `customize.sh` (if present) as root with the module
  directory as cwd. Enabling boot stages runs `post-fs-data.sh` and
  `service.sh` as root. Treat module archives as root code.
* ZIP extraction rejects path traversal, absolute paths, backslashes,
  symlinks/special files, encrypted entries, compression methods other than
  stored/deflate, ZIP64, entries over 128 MiB, archives over 512 MiB, and
  total inflated output over 1 GiB. See [modules.md](modules.md).
* The daemon runs in the foreground; no privilege dropping is attempted.
  Launch it only from a root init service.

## Out of scope / known gaps (v0.1.0)

* SELinux policy injection and domain transition for `su` callers.
* Disabling seccomp filters for `su`.
* Per-app root profiles and per-user/profile allowlist entries.
* Hiding the kernel module or its syscall patches from detection tools.
* Verified boot / AVB integration; flashing an unsigned or custom boot image
  may require unlocking your bootloader and will trip device integrity checks.
* Other architectures (only arm64 is supported).
* Automatic patching of stock vendor boot images.

## Reporting

This is an experimental open-source project with no security response team
yet. Until a private reporting channel is published in the repository, open
a minimal public issue asking for a private contact without including exploit
details.
