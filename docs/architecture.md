# NextSU architecture

NextSU has four cooperating layers:

1. a small Linux kernel module (or in-tree driver) that owns privilege and
   policy decisions,
2. a root-only userspace daemon (`nextsud`) plus CLI/library (`nextsu`,
   `libnextsu`) for module management and scripted use,
3. an optional Android manager app (`com.nextsu.manager`) for status,
   allowlist editing, audit logs and boot-image installation, and
4. boot integration: a freestanding loader init injected into the boot
   ramdisk plus a clean-room boot-image patcher used by the manager's Install
   screen and the host CLI.

The kernel interface is defined in [`include/uapi/nextsu.h`](../include/uapi/nextsu.h).
It uses only a `prctl()` bootstrap and ioctls on an anonymous-inode fd; no
device node, proc file or netlink family is added.

```
┌──────────────────────────── userspace ─────────────────────────────┐
│                                                                    │
│  Manager APK ── JNI ── libnextsu ─┐                                │
│                                   ├── prctl + ioctl on anon fd ────┼──► kernel
│  nextsu CLI ───── libnextsu ──────┘                                │
│      │                                                             │
│      └── unix socket (0600) ── nextsud ── /data/adb/nextsu/…        │
│                                                                    │
└────────────────────────────────────────────────────────────────────┘
```

## Kernel module

Source: `kernel/`. Built either in-tree (`drivers/nextsu` or similar, selected
by `CONFIG_NEXTSU`) or as an external module via `scripts/build-module.sh`.
The current implementation targets arm64 Linux 5.10–6.18.

### Initialization order

`kernel/nextsu_main.c`:

1. `nextsu_log_init()` — zero the in-kernel audit ring.
2. `nextsu_allowlist_init()` — RCU pointer starts empty (or `NULL` with lazy
   file load when persistence is enabled).
3. `nextsu_manager_init()` — empty package cache.
4. `nextsu_memory_init()` — resolves `kallsyms_lookup_name` through a temporary
   kprobe, then resolves `__set_fixmap`, `init_mm`, `copy_to_kernel_nofault` and
   cache-maintenance symbols through it.
5. `nextsu_syscall_hooks_init()` — resolves `sys_call_table` and replaces the
   entries listed below.

Failure of step 4 or 5 fails module load. `nextsu_syscall_hooks_init()` rolls
back any entries already patched if a later hook fails.

### Symbol resolution and text patching (`memory.c`)

`kallsyms_lookup_name` is not exported to modules, so `memory.c` registers a
temporary kprobe on that symbol, saves `kp.addr`, and unregisters the probe.
This requires `CONFIG_KPROBES` and `CONFIG_KALLSYMS_ALL`; both are selected by
`kernel/Kconfig`. All later symbol lookups go through the resolved function.

`sys_call_table` is in read-only kernel memory. To replace an entry,
`nextsu_patch_pointer()` calls `stop_machine()` with a callback that:

1. translates the target kernel virtual address to a physical address by
   walking `init_mm` page tables,
2. maps that physical page at `FIX_TEXT_POKE0` with `__set_fixmap()`,
3. writes the new pointer using `copy_to_kernel_nofault()` when available,
4. unmaps the fixmap slot, and
5. flushes the data cache with `dcache_clean_inval_poc()` (or
   `__flush_dcache_area()` on older kernels).

`stop_machine()` guarantees no other CPU is executing a syscall while the
entry is being changed. The original function pointer is saved for rollback and
for delegation.

### Supercall fd (`supercall.c`)

Any process can execute:

```c
int fd;
syscall(SYS_prctl, NEXTSU_PRCTL_MAGIC, NEXTSU_PRCTL_INSTALL_FD, &fd, 0, 0);
```

The `prctl` hook matches the exact argument pattern and calls
`nextsu_install_supercall_fd()`, which:

* allocates a `struct nextsu_fd_priv` (`mutex`, `privileged`, `auth_uid`),
* takes a module reference with `try_module_get(THIS_MODULE)`,
* creates an `anon_inode_getfd("nextsu", &nextsu_supercall_fops, priv, O_RDWR | O_CLOEXEC)`,
* copies the descriptor to userspace.

On any failure the previous steps are unwound. On `close()` the release callback
destroys the mutex, frees the private data, and drops the module reference. This
keeps the module alive while userspace holds supercall fds, including across
module unload attempts.

#### Privilege decisions

* `NEXTSU_IOC_GET_INFO` is unprivileged: it reports version, ABI, feature bits,
  manager presence/app ID, allowlist count, kernel release and arch.
* All other ioctls call `nextsu_check_privileged()`:
  * real uid 0 is always allowed;
  * otherwise the fd's cached `(privileged, auth_uid)` state is used if already
    authenticated and the current uid matches;
  * otherwise `nextsu_manager_authenticate(uid)` is attempted and, only if it
    succeeds, the authenticated uid is cached on the fd (failures are retried
    on later calls so a manager installed or verified later can authenticate
    without reopening the fd).
* Because a process can fork, the cached authentication is bound to the uid, not
  to a pid; another uid using the inherited fd is rejected.

### Manager authentication (`manager.c`)

`CONFIG_NEXTSU_MANAGER_PACKAGE` (default `com.nextsu.manager`) and
`CONFIG_NEXTSU_MANAGER_CERT_SHA256` (comma-separated hex pins) configure the
trust anchor at build time.

Authentication for caller uid `U` requires all of:

1. **Package registration.** `/data/system/packages.list` is read with kernel
   root credentials (bounded 1 MiB) and scanned for a line whose first field is
   exactly the configured package name and whose uid field equals `U`. The
   package's app ID (`uid % 100000`) is recorded.
2. **APK location.** `/data/system/packages.xml` is read (bounded 8 MiB) and
   scanned for a `<package …>` element with matching `name`; its `path`
   attribute, or `codePath + "/base.apk"`, gives the APK path.
3. **Certificate pin.** The APK is opened and parsed:
   * locate the End of Central Directory record (ZIP64 not supported),
   * verify that the central directory immediately follows the APK Signing
     Block,
   * read the signing block footer (`APK Sig Block 42`), validate its size
     (max 4 MiB), iterate ID-value pairs and select the APK Signature Scheme v2
     block (`0x7109871a`),
   * parse the first signer → signed-data → digest sequence skip →
     certificate sequence → first certificate DER bytes,
   * SHA-256 the first certificate and compare against every configured pin
     (case-insensitive; `:`/whitespace ignored).

The package list is cached for 5 seconds (`HZ` based TTL). Within a cached
snapshot the certificate verification result is memoised per uid so an
unprivileged caller cannot force repeated multi-megabyte reads. The
authentication outcome is written to the audit ring (`NEXTSU_LOG_MANAGER` or
`NEXTSU_LOG_DENIED`).

The su/metadata hooks use a quieter helper, `nextsu_manager_uid_trusted(uid)`,
which performs the same checks without logging failures.

### Allowlist (`allowlist.c`)

* Stored as a list of `(appid, flags)` entries, max
  `NEXTSU_MAX_ALLOW_ENTRIES` (512).
* App ID is `uid % NEXTSU_PER_USER_RANGE` (`100000`). App ID 0 (root/system),
  zero flags and unknown flag bits are rejected; duplicates are rejected by
  `SET_ALLOWLIST`.
* Readers use an RCU-protected immutable snapshot. `SET_ALLOWLIST` builds a new
  snapshot, persists it first (if enabled), then atomically swaps the pointer
  and frees the old snapshot after `synchronize_rcu()`.
* With `CONFIG_NEXTSU_ALLOWLIST_PERSIST` (or an external module build, which
  defaults to enabled), the list is lazily loaded on first use from
  `/data/adb/nextsu/allowlist` (text lines `"<appid> <flags>"`, comments `#`
  allowed, bounded 64 KiB) and written back on every successful set with mode
  `0600` via kernel root credentials.
* `nextsu_uid_trusted(uid)` checks: uid 0 → trusted; app ID 0 → not trusted;
  allowlist contains app ID with `NEXTSU_ALLOW_ROOT` → trusted; verified manager
  uid → trusted.

### Credential helpers (`creds.c`)

`nextsu_prepare_root_cred()` returns `prepare_kernel_cred(&init_task)` (global
root with full capabilities and kernel SELinux context, as far as the LSM
allows). Two scopes are used:

* `nextsu_root_begin()` / `nextsu_root_end()` use `override_creds()` /
  `revert_creds()` around short VFS operations and drop the prepared cred
  reference afterwards. The reference-counting rules differ between 5.10 and
  6.18, so both are handled explicitly.
* The `su` redirect transfers credentials with `commit_creds()` and keeps an
  extra reference to the caller's old cred so it can restore it if `execveat`
  fails. On success the old credential reference is dropped; on failure the old
  cred is committed back and a log entry is emitted.

`nextsu_read_file()` / `nextsu_write_file()` are bounded, interrupt-aware
helpers using `kernel_read()` / `kernel_write()` inside a root scope.
`nextsu_close_fd()` resolves `close_fd` or the pre-5.11 `__close_fd` at runtime.

### Syscall hooks (`syscall_hook.c`)

The following arm64 syscall table entries are replaced:

| Syscall | Purpose |
| --- | --- |
| `prctl` | Supercall fd bootstrap (`NEXTSU_PRCTL_MAGIC`, `NEXTSU_PRCTL_INSTALL_FD`) |
| `execve` | Redirect direct `/system/bin/su` executions for trusted uids |
| `execveat` | Same, only `AT_FDCWD` with `flags == 0` and exact `/system/bin/su` |
| `faccessat` | Emulate `access` on `/system/bin/su` for trusted uids |
| `faccessat2` | Same, validating mode and flag bits |
| `newfstatat` | Redirect stat of `/system/bin/su` to `/data/adb/nextsu/bin/nextsu` |
| `statx` | Redirect statx of `/system/bin/su` to the NextSU binary |
| `readlinkat` | Return `-EINVAL` for `/system/bin/su` (it is not a symlink) |

Path comparison reads at most 64 bytes from userspace with
`strncpy_from_user()`. The emulated metadata calls construct a short-lived path
string just below the current user stack pointer (like the kernel's own
`copy_strings` technique) and invoke the original syscall with copied pt_regs.

#### `su` redirect

When a trusted uid executes `/system/bin/su`:

1. Build a root credential derived from `init_task`.
2. Take an extra reference on the old cred and `commit_creds(root)`.
3. `filp_open(NEXTSU_BIN_PATH, O_PATH, 0)`.
4. `get_unused_fd_flags(O_CLOEXEC)` and `fd_install()`.
5. Copy the caller's `pt_regs` and call the original `execveat()` with
   `AT_EMPTY_PATH`, fd as dirfd, empty path on the user stack, preserving the
   original argv/envp. This invokes `do_execveat_common` with a file reference
   (`struct file`) so the binary does not need to be re-opened by path under the
   caller's SELinux restrictions.
6. On failure: close fd, `commit_creds(old)` (the extra reference back), log the
   failure and return the error. On success: emit `NEXTSU_LOG_SU` and drop the
   old cred reference; the exec'ed process owns the new root creds.

Because the exec succeeds, the `nextsu` binary starts with euid 0 and sees the
original `argv`. If `argv[0]` is `su` or `/system/bin/su`, it enters su mode.

### Audit ring (`klog.c`)

A fixed ring of 128 `struct nextsu_log_entry` entries holds timestamp (real
time ns), pid, uid, type (`INFO`, `SU`, `ALLOW`, `MANAGER`, `DENIED`), `comm`
and a short message. Writes take a spinlock with IRQs saved. Reads copy the
newest entries in chronological order. Clearing resets counters.

When `CONFIG_NEXTSU_SECURITY_LOG` (external default: enabled) is set,
`SU`, `DENIED`, `ALLOW`, and `MANAGER` entries are also emitted to the kernel
log via `pr_info()`.

## Userspace components

### `libnextsu`

Small C library (`userspace/libnextsu`) exposing `nextsu_ctl_open/close`,
`nextsu_get_info`, `nextsu_get_allowlist`, `nextsu_set_allowlist`,
`nextsu_allow_uid`, `nextsu_revoke_uid`, `nextsu_get_logs`,
`nextsu_clear_logs`, plus version helpers. The allow/revoke helpers perform a
read-modify-write and normalize full UIDs to app IDs. It is built static and
shared; the manager JNI compiles `nextsu_client.c` directly into its `.so`.

### `nextsu` CLI and su mode

`userspace/nextsu` provides `info`, `status`, `allow`, `log`, `module` and `su`.
Module commands talk to `nextsud` over the Unix socket. `status` combines
`STATUS` (if the daemon is reachable) with local kernel `GET_INFO` when
available.

`su_mode_main()` handles `-c`, `-s`, `-l`, `-m`/`-p`, numeric users, `root`,
`shell`, and passwd lookups. It requires `geteuid() == 0`, strips loader
environment variables, resolves the shell, and executes the requested shell.

### `nextsud` daemon

`userspace/nextsud`:

* creates `<root>/run` (`0700`), `<root>/log` (`0700`), and the log file
  `<root>/log/nextsud.log`;
* binds `<root>/run/nextsud.sock` with mode `0600`;
* accepts one request per connection (see [protocol.md](protocol.md));
* implements module scanning, safe ZIP extraction, install with `customize.sh`,
  enable/disable, removal with `uninstall.sh`, and boot-stage execution
  (`post-fs-data.sh`, `service.sh`).

Default root is `/data/adb/nextsu`; tests use `--root`/`NEXTSU_ROOT`.

### Manager APK

`manager/` contains a plain Java Android app (`MainActivity`, `NextSuClient`,
`NextSuNative`) and JNI bridge (`jni/nextsu_jni.c`). The JNI layer opens a
supercall fd and returns JSON strings for info, allowlist and logs, and integer
error codes for mutations; it also exports `nativeGetTargetsJson`,
`nativeInspectBoot` and `nativePatchBoot` for the Install card, backed by the
patcher sources compiled into `libnextsu_jni.so`. Java parses JSON with
`org.json` (provided by Android), builds the entire UI programmatically (no
XML layouts, no AndroidX), and runs kernel calls and patching on separate
background executors. The APK is signed with APK Signature Scheme v2 only,
which is what the kernel pin parser expects, and bundles the loader and
available KMI modules under `assets/`. The only Android permission is
`WRITE_EXTERNAL_STORAGE` limited to `maxSdkVersion=28` for the Android 9 save
fallback; Android 10+ saves through MediaStore without permissions and the app
does not access the Internet.

## Boot flow and ramdisk injection

### Loader init

The patcher replaces the ramdisk's `/init` with `loader/nextsu_init.c`, a
freestanding static AArch64 ELF (raw syscalls only, no libc, no `PT_INTERP`,
16 KB max page size) built by `scripts/build-loader.sh`. The original init is
preserved as `/init.nextsu.orig`, and the selected module is placed at
`/nextsu/nextsu.ko`. At boot the loader:

1. opens `/nextsu/nextsu.ko` and calls `finit_module()`;
2. writes `module_loaded` or `module_open_failed`/`module_rejected` plus the
   positive errno value (for example `module_open_failed error=2`) to
   `/nextsu/loader.status` and best-effort to `/dev/kmsg` as
   `nextsu-loader: ...`;
3. calls `execve()` on `/init.nextsu.orig` (falling back to `/init.orig`)
   with the original argv and environment. If both fail, it records
   `exec_failed` and exits 127.

Module loading is deliberately best-effort: a missing, mismatched or
signature-rejected module never prevents the stock init from running. The
loader does not start `nextsud`, run module scripts, or alter init `.rc`
files; those remain the device integrator's responsibility.

### Boot image patcher (`patcher/`)

The patcher is a self-contained C library (`libnextsu_patch.a`) and host CLI
(`nextsu-boot-patch`), also compiled into the manager JNI library. It has no
dependency on `mkbootimg`, `unpack_bootimg` or `lz4`; gzip uses zlib.

* `bootimg.c` parses and streams Android boot image headers v0–v4, including
  `init_boot.img`. It preserves kernel, second stage, recovery DTBO and DTB
  payloads, recalculates the legacy SHA-1 `id` for v0–v2, updates offsets and
  page alignment, and strips v4 boot signatures while clearing
  `signature_size` and reporting a warning.
* `ramdisk.c` unpacks and repacks gzip, LZ4-legacy and uncompressed newc/crc
  cpio ramdisks. `nextsu_ramdisk_inject()` moves the original `init` to
  `init.nextsu.orig`, replaces `init` with the loader (mode 0755, uid/gid 0),
  creates `/nextsu` and writes `nextsu/nextsu.ko`. Re-patching an already
  patched ramdisk keeps the preserved original init and only refreshes the
  loader and module.
* `kmi.c` recognizes Linux version strings in the kernel image (including
  gzip/LZ4-legacy compressed kernels), parses a `/proc/version` hint for
  `init_boot.img`, extracts the Linux series and maps it to the supported
  target names from `scripts/android-kernel-targets.txt` (Android 12/5.10
  through Android 17/6.18).
* `patch.c` orchestrates inspection, validation and patching. It validates
  that the loader is a static AArch64 executable (rejecting `PT_INTERP`) and
  the module is a relocatable AArch64 ELF, rejects a target whose series
  disagrees with the detected kernel, refuses to overwrite the input file,
  and enforces size limits (1 GiB image, 4 MiB loader, 128 MiB module).
  Images without a ramdisk (Android 13+ `boot.img` on split-boot devices) or
  with unsupported ramdisk compression are reported as non-patchable rather
  than silently rewritten.

### Manager Install screen

`MainActivity` adds an Install card. It picks a file through the Storage
Access Framework (`ACTION_OPEN_DOCUMENT`), copies it to the app cache and
calls `nativeInspectBoot(path, /proc/version hint)`. The screen displays
header/ramdisk details, detected KMI and warnings, lets the user override the
KMI module with a dialog, and calls `nativePatchBoot(...)` with cached copies
of the bundled loader and module assets (`assets/loader/nextsu-init`,
`assets/kernels/nextsu-<target>.ko`). The patched image is written to
`Download/NextSU/` via MediaStore on API 29+ (with a permission-gated public
Downloads fallback on API 28). Patching runs on a separate single-thread
executor so it does not block kernel-status calls. The app never flashes the
image.

## Boot flow and module scripts

The loader handles early kernel module loading. Everything after that is
unchanged: the device integrator is responsible for starting the daemon and
running boot stages, e.g. from an init `.rc` service or a small boot script.
`nextsud --stage post-fs-data` and `nextsud --stage service` execute each
enabled module's script with working directory set to the module directory,
`MODPATH`/`NEXTSU_MODID` environment variables and the shell resolved from
`NEXTSU_SHELL` or `/system/bin/sh`.
