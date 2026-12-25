# NextSU protocol and ABI

This document describes the source-level ABI in
[`include/uapi/nextsu.h`](../include/uapi/nextsu.h), the kernel supercall
interface, and the `nextsud` control socket protocol. All integers are
little-endian on arm64; structs use natural alignment. ABI version is `1`
(`NEXTSU_ABI_VERSION`).

## Version constants

| Macro | Value |
| --- | --- |
| `NEXTSU_VERSION_MAJOR` / `MINOR` / `PATCH` | `0` / `1` / `0` |
| `NEXTSU_VERSION_STR` | `"0.1.0"` |
| `NEXTSU_VERSION_CODE` | `MAJOR * 10000 + MINOR * 100 + PATCH` = `100` |
| `NEXTSU_ABI_VERSION` | `1` |

## Supercall fd bootstrap

```c
#define NEXTSU_PRCTL_MAGIC      0x4E53554FU /* "NSUO" */
#define NEXTSU_PRCTL_INSTALL_FD 0x4E535501U

int fd = -1;
long ret = syscall(SYS_prctl,
                   (unsigned long)NEXTSU_PRCTL_MAGIC,
                   (unsigned long)NEXTSU_PRCTL_INSTALL_FD,
                   (unsigned long)&fd, 0UL, 0UL);
```

The kernel matches all five `prctl` arguments exactly:
`option == MAGIC`, `arg2 == INSTALL_FD`, non-NULL `&fd`, `arg4 == 0`,
`arg5 == 0`. On success it writes a new descriptor (with `O_CLOEXEC`) to `fd`
and returns `0`. On a stock kernel the call falls through to the normal
`prctl` implementation and fails with `-EINVAL`, leaving `fd` unchanged.

Any process may obtain a supercall fd. Privileged ioctls are checked against
uid 0 or a manager authenticated by the kernel.

The fd must be closed when done. While open it keeps a reference on the kernel
module.

## IOCTLs

| Request | Number encoding | Direction | Argument |
| --- | --- | --- | --- |
| `NEXTSU_IOC_GET_INFO` | `_IOWR('N', 0x01, struct nextsu_info)` | read/write | `struct nextsu_info *` |
| `NEXTSU_IOC_GET_ALLOWLIST` | `_IOWR('N', 0x02, struct nextsu_allowlist)` | read/write | `struct nextsu_allowlist *` |
| `NEXTSU_IOC_SET_ALLOWLIST` | `_IOW('N', 0x03, struct nextsu_allowlist)` | write | `const struct nextsu_allowlist *` |
| `NEXTSU_IOC_GET_LOGS` | `_IOWR('N', 0x10, struct nextsu_log_query)` | read/write | `struct nextsu_log_query *` |
| `NEXTSU_IOC_CLEAR_LOGS` | `_IO('N', 0x11)` | none | ignored |

Errors are returned as negative errno values from `ioctl` (`-EACCES` for
unauthenticated callers, `-EINVAL` for malformed data, `-ENOMEM`, `-EFAULT`,
`-ENOTTY` for unknown requests, etc.).

### `struct nextsu_info` — `GET_INFO` (unprivileged)

```c
struct nextsu_info {
    __u32 version_code;      /* NEXTSU_VERSION_CODE */
    __u32 abi_version;       /* NEXTSU_ABI_VERSION */
    __u64 features;          /* feature bit mask */
    __u32 manager_appid;     /* app ID of manager, or 0xffffffff if absent */
    __u32 manager_present;   /* 1 if configured package is in packages.list */
    __u32 allow_count;       /* number of allowlist entries */
    __u32 reserved;          /* zero */
    char  kernel_release[64];/* UTS_RELEASE */
    char  arch[16];          /* "arm64" */
};
```

Feature bits:

| Bit | Mask | Meaning |
| --- | --- | --- |
| 0 | `NEXTSU_FEATURE_SUCOMPAT` | `su` exec redirect and metadata emulation |
| 1 | `NEXTSU_FEATURE_MANAGER_AUTH` | manager package + cert pin configured |
| 2 | `NEXTSU_FEATURE_LOGS` | in-kernel audit ring |
| 3 | `NEXTSU_FEATURE_ALLOWLIST_PERSIST` | allowlist file persistence enabled |
| 4 | `NEXTSU_FEATURE_SELINUX_DOMAIN` | reserved for v0.1 (not set) |

`manager_present` only means the package exists in `packages.list`; it does not
prove the caller is authenticated as the manager. The app ID is the uid from
packages.list modulo 100000.

### `struct nextsu_allowlist` — `GET_ALLOWLIST` / `SET_ALLOWLIST`

```c
#define NEXTSU_MAX_ALLOW_ENTRIES 512
#define NEXTSU_PER_USER_RANGE    100000U
#define NEXTSU_ALLOW_ROOT        (1U << 0)
#define NEXTSU_ALLOW_MASK        NEXTSU_ALLOW_ROOT

struct nextsu_allow_entry {
    __u32 uid;    /* Android app ID: uid % 100000 */
    __u32 flags;  /* NEXTSU_ALLOW_ROOT only in ABI v1 */
};

struct nextsu_allowlist {
    __u32 count;
    __u32 reserved;
    struct nextsu_allow_entry entries[NEXTSU_MAX_ALLOW_ENTRIES];
};
```

* Requires privilege (`GET_ALLOWLIST` and `SET_ALLOWLIST`).
* `GET_ALLOWLIST` fills `count` and the first `count` entries; the kernel sets
  `reserved` and unused entries to zero.
* `SET_ALLOWLIST` validates the whole list before applying it:
  * `count <= 512`;
  * each entry's `uid % 100000` must be non-zero (app ID 0 rejected);
  * `flags` must be non-zero and contain only known bits
    (`NEXTSU_ALLOW_ROOT`);
  * normalized app IDs must be unique.
* On success the new list is persisted first (when enabled) and then atomically
  installed. If persistence fails, the live list is unchanged and an error is
  returned.
* Full UIDs sent to `SET_ALLOWLIST` are normalized by the kernel to app IDs.
  The libnextsu helpers normalize as well, so `allow add`/`remove` accept
  either form.
* Persistence file: `/data/adb/nextsu/allowlist`, text lines
  `<appid> <flags>\n`; mode `0600`; comments (`#`) and blank lines are ignored
  on load; max 64 KiB on load.

The file is loaded lazily on first kernel use (module init starts empty). A
failed load yields an empty list and a warning, not a fatal error.

### `struct nextsu_log_query` — `GET_LOGS`

```c
#define NEXTSU_MAX_LOG_ENTRIES 128
#define NEXTSU_LOG_MSG_LEN     96
#define NEXTSU_LOG_COMM_LEN    16

enum nextsu_log_type {
    NEXTSU_LOG_INFO    = 0,
    NEXTSU_LOG_SU      = 1,
    NEXTSU_LOG_ALLOW   = 2,
    NEXTSU_LOG_MANAGER = 3,
    NEXTSU_LOG_DENIED  = 4,
};

struct nextsu_log_entry {
    __u64 timestamp_ns;              /* realtime clock, nanoseconds */
    __u32 pid;
    __u32 uid;
    __u32 type;
    __u32 reserved;
    char  comm[16];                  /* task comm, NUL padded */
    char  msg[96];                   /* NUL terminated when shorter */
};

struct nextsu_log_query {
    __u32 max_count; /* input: requested entries, clamped to 128 */
    __u32 count;     /* output: entries actually returned (<= max_count) */
    __u64 entries;   /* input: userspace pointer to array of max_count entries */
};
```

* Requires privilege.
* The newest `min(max_count, 128)` entries are returned in chronological order
  (oldest first among the selected tail).
* If `max_count == 0`, `entries` may be NULL and only `count` is returned.
* Copying to `entries` uses the caller's pointer; no partial copy is reported
  as success.
* Logs are in-memory only; they are cleared on module unload/reload or reboot.
* `NEXTSU_IOC_CLEAR_LOGS` requires privilege and empties the ring.

Log types are emitted for module load (`INFO`), su redirects (`SU`), su/manager
denials (`DENIED`), allowlist updates (`ALLOW`), and manager authentication
success/failure (`MANAGER`/`DENIED`).

## Kernel path and socket conventions

| Path | Mode | Notes |
| --- | --- | --- |
| `/data/adb/nextsu/allowlist` | `0600` | Text allowlist file |
| `/data/adb/nextsu/bin/nextsu` | executable | Su redirect target |
| `/data/adb/nextsu/bin/nextsud` | executable | Daemon |
| `/data/adb/nextsu/run/nextsud.sock` | `0600` | Control socket |
| `/data/adb/nextsu/run/nextsud.pid` | `0600` | Daemon PID file while running |
| `/data/adb/nextsu/log/nextsud.log` | `0600` | Daemon log |
| `/data/adb/nextsu/modules/<id>/` | — | Installed module directories |
| `/data/adb/nextsu/modules/<id>/.disable` | — | Presence disables the module |

The `nextsu` CLI and `nextsud` daemon honor `NEXTSU_ROOT` (and `--root DIR`)
to relocate all of these paths for testing.

The kernel reads `/data/system/packages.list` (max 1 MiB) and
`/data/system/packages.xml` (max 8 MiB) with kernel root credentials, and the
manager APK (< 4 MiB signing block, file size cap 16 GiB).

## `nextsud` control socket protocol

Transport: `AF_UNIX`, `SOCK_STREAM`, path `<root>/run/nextsud.sock`, mode
`0600`. One request per connection; the server reads until newline (max 4095
bytes) or EOF, handles one command, writes the response, and closes.

```text
request  := COMMAND [SP argument] LF
response := "OK" LF [payload] | "ERR" SP message LF
```

* `OK\n` may be followed by a payload; EOF terminates the payload.
* `ERR <message>\n` is a single line; newlines in the message are flattened to
  spaces.
* Unknown commands return `ERR unknown command`.
* Arguments are the remainder of the line after one or more spaces, with no
  quoting; `MODULE_INSTALL` takes a filesystem path.
* `payload` strings below are UTF-8 text unless noted.

| Request | Privilege | Success payload (`OK\n` + payload) |
| --- | --- | --- |
| `PING` | any socket client (socket is root-only anyway) | `pong\n` |
| `STATUS` | same | `key=value\n` lines: `version`, `protocol`, `root`, `pid`, `selinux` (`enforcing`/`permissive`/`unknown`), `kernel_connected` (`yes`/`no`), `kernel_version`, `kernel_release`, `kernel_arch`, `kernel_error` (when disconnected), `module_count`, `module_enabled` |
| `MODULE_LIST` | same | Text: one line per module, 7 tab-separated fields `id, name, version, versionCode, author, description, enabled(0/1)`, newline-terminated |
| `MODULE_LIST json` | same | JSON array; each object has string fields `id`, `name`, `version`, `versionCode`, `author`, `description` and boolean `enabled`; trailing `\n` |
| `MODULE_INSTALL <zip>` | same | `Installed module <id> (<name>) version <version>\n` |
| `MODULE_REMOVE <id>` | same | `Removed module <id>\n` |
| `MODULE_ENABLE <id>` | same | `Module <id> enabled\n` |
| `MODULE_DISABLE <id>` | same | `Module <id> disabled\n` |
| `LOG [lines]` | same | Last `lines` lines of `<root>/log/nextsud.log` (default 100, clamped 1–1000); if none: `(no daemon log yet)\n` |
| `STOP` | same | `stopping\n`; daemon sets a stop flag and exits after closing the connection |

`MODULE_LIST --json` is accepted by the CLI as a convenience; the CLI sends
`MODULE_LIST json` on the wire.

### Module ID rules

An ID must be 1–63 characters, start with an ASCII alphanumeric, and otherwise
contain only ASCII alphanumerics, `_`, `-` or `.`. This prevents path traversal
through IDs in `REMOVE`/`ENABLE`/`DISABLE` and during scan.

### Errors

Common error messages include `invalid module id`, `module not found`,
`module <id> is already installed`, `invalid or missing module.prop (bad id?)`,
`zip extraction failed` with details, `customize.sh failed (exit N)…`,
`cannot disable module`, etc. Exact strings may evolve; clients should treat
any `ERR` as failure.

The daemon rejects malformed or truncated requests safely. A request line has
no quoting, so paths containing newlines are not supported. The socket is
created with umask `0077` and explicitly `chmod 0600`; the directory
`<root>/run` is created `0700`.

## Stock-kernel behavior

On a kernel without NextSU:

* `prctl` returns `-EINVAL`; `nextsu_ctl_open()` returns `-ENODEV`/`-EINVAL`.
* `nextsu info`, `allow`, and `log` print a clear error and exit non-zero.
* `nextsu status` still works if `nextsud` is running and prints
  `kernel_connected=no` plus `kernel_error`; the daemon's module management is
  independent of the kernel supercall.
* `su` mode refuses with a permission error unless `euid == 0`.
