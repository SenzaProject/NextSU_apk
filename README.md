# NextSU

**NextSU** is a clean-room, device-agnostic root manager for arm64 Android
kernels **5.10 through 6.18**, written from scratch and inspired by the
kernel-based `su`/manager model popularised by KernelSU. It is not a fork of
KernelSU and shares no source code with it.

**English** | [Bahasa Indonesia](README.id.md)

[![CI](https://github.com/SenzaProject/NextSU_apk/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/SenzaProject/NextSU_apk/actions/workflows/ci.yml)
· [github.com/SenzaProject/NextSU_apk](https://github.com/SenzaProject/NextSU_apk)

> **Status: v0.1.0, experimental.** The kernel module, userspace tools,
> boot loader, boot-image patcher, Android manager and test suite build and
> pass host tests. The manager's **Install** screen can detect the KMI and
> patch a `boot.img`/`init_boot.img` into `Download/NextSU` on-device, but no
> physical device boot or flashing validation has been performed. On-device
> testing and backups are your responsibility (see
> [docs/installation.md](docs/installation.md)).

---

## What NextSU provides

| Layer | Component | Purpose |
| --- | --- | --- |
| Kernel | `nextsu.ko` (or in-tree) | Supercall fd, app-ID allowlist, cert-pinned manager authentication, `su` redirect, in-kernel audit ring |
| Boot loader | `nextsu-init` (APK asset, ramdisk `/init`) | Freestanding static AArch64 ELF: loads `/nextsu/nextsu.ko` with `finit_module()` at boot, logs status, then `execve`s preserved `/init.nextsu.orig` |
| Boot image patcher | `patcher/`, Manager **Install** screen, `nextsu-boot-patch` CLI | Detects KMI, injects loader + module into `boot.img`/`init_boot.img` ramdisk, repacks; host CLI and JNI library |
| Userspace client | `libnextsu` | Small C library wrapping the `prctl` bootstrap and supercall ioctls |
| CLI / `su` | `nextsu` | `info`, `status`, `allow`, `log`, `module`, and `su` compatibility mode |
| Daemon | `nextsud` | Root-only control socket, safe module ZIP install, enable/disable/remove, boot-stage runner |
| Manager app | `NextSU Manager` (`com.nextsu.manager`) | Android UI for kernel status, allowlist editing, audit log viewing and on-device boot-image installation |
| Tooling | `tools/`, `scripts/` | APK signing-certificate pin extractor, APK builder, kernel module, loader and Android userspace builders |
| Tests | `userspace/tests/`, `patcher/tests/`, `loader/tests/` | Host tests for SHA-256, `libnextsu`, `nextsud`, ZIP hardening, CLI/daemon protocol, boot image patching and loader boot chaining |

### How it works in one picture

```
 Manager app (com.nextsu.manager)        Terminal / adb / root scripts
        │ JNI libnextsu_jni.so                     │
        │                              ┌────────────┴────────────┐
        │                              │        nextsu CLI       │
        │                              └──────┬──────────┬───────┘
        │ prctl(NEXTSU_PRCTL_MAGIC, …)        │          │
        ▼                                     │          ▼
 ┌──────────────────────────────┐             │   nextsud (0600 unix socket)
 │  NextSU kernel module        │◄────────────┘     PING/STATUS/MODULE_*/LOG/STOP
 │  • prctl → anon-inode fd     │
 │  • ioctl: info/allow/logs    │        /system/bin/su exec attempt
 │  • uid/app-ID allowlist      │◄─────────────── trusted UID or verified manager
 │  • APK v2 cert pin check     │                 │
 │  • in-kernel audit ring      │        redirect to /data/adb/nextsu/bin/nextsu
 └──────────────────────────────┘        with root credentials from init_task
```

* Untrusted apps can install a supercall fd but privileged ioctls are denied.
* The manager is authenticated only when **package name**, **uid registration in
  `/data/system/packages.list`**, and the **APK Signature Scheme v2 first-signer
  certificate SHA-256 pinned in the kernel** all match.
* The allowlist is keyed by **Android app ID** (`uid % 100000`) and persisted to
  `/data/adb/nextsu/allowlist`.
* `execve`/`execveat` of `/system/bin/su` is redirected to the NextSU binary for
  trusted callers (uid 0, allowlisted app IDs, or the verified manager). Metadata
  syscalls (`access`, `faccessat`, `faccessat2`, `newfstatat`, `statx`,
  `readlinkat`) hide and emulate the NextSU binary for those callers.
* If you flash a patched boot image, the ramdisk's `/init` becomes the NextSU
  loader: it best-effort loads `/nextsu/nextsu.ko` with `finit_module()`, writes
  `/nextsu/loader.status` / `/dev/kmsg`, and always executes the preserved
  `/init.nextsu.orig` so Android still boots.

See [docs/architecture.md](docs/architecture.md) and
[docs/protocol.md](docs/protocol.md) for the full design.

---

## Repository layout

```
include/uapi/nextsu.h         Shared kernel/userspace ABI, ioctls, daemon protocol
kernel/                       Kernel module (Kconfig, Kbuild, sources)
userspace/
  libnextsu/                  Client library (static + shared)
  nextsu/                     CLI and su-compatible mode
  nextsud/                    Root daemon, module installer, boot-stage runner
  tests/                      Host-side C, shell and Python tests
manager/                      Android manager app (plain Java + JNI, no Gradle)
loader/                       Freestanding arm64 boot loader init + host tests
patcher/                      Clean-room boot image patcher library, CLI, host tests
tools/                        APK signing-certificate pin extractor
scripts/                      Reproducible build helpers
docs/                         Architecture, protocol, security, building, installation
.github/workflows/            CI workflow
```

---

## Quick start (host)

Requirements: C compiler, `make`, zlib headers, Python 3. On Android/Termux
the repository may live on shared storage where executables cannot run in place;
`userspace/tests/run_tests.sh` copies test binaries to a temporary directory
automatically.

```sh
make test                    # build nextsu, nextsud, libnextsu and run host tests
```

Expected output ends with:

```
test_nextsu_core: all tests passed
test_nextsud_core: all tests passed
test_daemon.py: all tests passed
patcher tests: all passed
patcher CLI tests: all passed
loader host tests: all passed
```

### Build the manager APK

The app is plain Java + JNI and is built **without Gradle or AndroidX**.

Required tools: JDK (`javac`, `java`, `keytool`), Android SDK `android.jar`
(API 33 or newer), `aapt2`, `zipalign`, `apksigner`, `d8`/R8 jar, and Android
NDK r27+.

```sh
export JAVA_HOME=/path/to/jdk
export ANDROID_HOME=/path/to/android-sdk       # platforms/android-35, build-tools/35.*, ndk/27.*
export ANDROID_JAR=$ANDROID_HOME/platforms/android-33/android.jar
export R8_JAR=$ANDROID_HOME/build-tools/35.0.0/lib/d8.jar
export ANDROID_NDK_HOME=$ANDROID_HOME/ndk/27.2.12479018

./scripts/build-manager.sh
# Output: manager/build/NextSU-manager-0.1.0.apk
# Prints: Manager certificate SHA-256: <pin>
```

`scripts/gen-manager-key.sh` creates a development keystore on first build at
`manager/keys/manager.p12` (ignored by git). **Never commit signing keys.**
For release builds provide `NEXTSU_KEYSTORE`, `NEXTSU_KEYSTORE_PASS` and
`NEXTSU_KEY_ALIAS`; the same certificate pin must then be embedded in the kernel.

The APK build also compiles the boot image patcher into the JNI library,
builds the arm64 loader init with the NDK, and bundles
`assets/loader/nextsu-init` plus any `nextsu-<target>.ko` files found in
`NEXTSU_MODULE_DIR` (default `dist/kernels/`). Missing modules are skipped
with a warning; the CI release APK bundles all nine. To rebuild locally with
all target modules:

```sh
NEXTSU_MODULE_DIR=$PWD/dist/kernels ./scripts/build-manager.sh
```

The pin can be recomputed independently at any time:

```sh
./tools/cert-sha256.sh manager/build/NextSU-manager-0.1.0.apk
```

### Build the kernel module with a pinned manager certificate

Prepare a kernel tree (for examples see [docs/building.md](docs/building.md)), then:

```sh
PIN=$(./tools/cert-sha256.sh manager/build/NextSU-manager-0.1.0.apk)

./scripts/build-module.sh \
  --kdir /path/to/prepared/kernel \
  --kout /path/to/kernel-build-dir \
  --manager-package com.nextsu.manager \
  --cert-sha256 "$PIN" \
  --out nextsu.ko
```

`CONFIG_NEXTSU_MANAGER_CERT_SHA256` accepts one or more comma-separated
SHA-256 values. The kernel module can also be built in-tree with `menuconfig`:
enable `CONFIG_NEXTSU`, set `CONFIG_NEXTSU_MANAGER_PACKAGE`, set
`CONFIG_NEXTSU_MANAGER_CERT_SHA256` to the pin, and keep
`CONFIG_NEXTSU_ALLOWLIST_PERSIST=y`.

### Build for all Android kernel targets

`scripts/android-kernel-targets.txt` lists the supported Android Common
Kernel (ACK) targets:

| Target | ACK branch | Linux |
| --- | --- | --- |
| `android12-5.10` | `android12-5.10` | 5.10 |
| `android13-5.10` | `android13-5.10` | 5.10 |
| `android13-5.15` | `android13-5.15` | 5.15 |
| `android14-5.15` | `android14-5.15` | 5.15 |
| `android14-6.1` | `android14-6.1` | 6.1 |
| `android15-6.6` | `android15-6.6` | 6.6 |
| `android15-6.12` | `android16-6.12` (alias) | 6.12 |
| `android16-6.12` | `android16-6.12` | 6.12 |
| `android17-6.18` | `android17-6.18` | 6.18 |

Google publishes Android 15 on 6.6 and Android 16 on 6.12; there is no
upstream `android15-6.12` branch. NextSU keeps `android15-6.12` as an alias
of the 6.12 ACK build so the requested target name has its own artifact.

Build one, several or all targets with:

```sh
./scripts/build-android-kernel.sh --list          # show target names

PIN=$(./tools/cert-sha256.sh manager/build/NextSU-manager-0.1.0.apk)
./scripts/build-android-kernel.sh \
  --fetch \
  --cert-sha256 "$PIN" \
  --out dist/kernels
# dist/kernels/nextsu-android12-5.10.ko ... nextsu-android17-6.18.ko
```

Use `--target android15-6.6` (repeatable) to build a subset, `--src-root`
and `--work` to choose cache directories, and `--manager-package` to change
the manager package. With `--fetch`, missing ACK branches are downloaded
from `android.googlesource.com` and cached; `make android-kernels` is a
shorthand for the same script. See [docs/building.md](docs/building.md) and
[docs/compatibility.md](docs/compatibility.md).

### Build the boot loader and boot-image patcher

```sh
make loader                     # loader/build-android/nextsu-init (needs NDK)
make patcher                    # patcher/build/libnextsu_patch.a + nextsu-boot-patch
make -C patcher test            # patcher host tests (also run by make test)
```

Host-side patch of a boot image (same library as the APK Install screen):

```sh
./patcher/build/nextsu-boot-patch targets
./patcher/build/nextsu-boot-patch inspect boot.img
./patcher/build/nextsu-boot-patch patch \
  --loader loader/build-android/nextsu-init \
  --module dist/kernels/nextsu-android16-6.12.ko \
  --target android16-6.12 boot.img boot-nextsu.img
```

Supported inputs are Android boot headers v0–v4 and `init_boot.img`, with
gzip, LZ4-legacy or uncompressed newc/crc cpio ramdisks. The patcher validates
the loader/module ELF formats, checks target series consistency, preserves the
original init as `/init.nextsu.orig`, installs `/nextsu/nextsu.ko`, strips v4
boot signatures with a warning, and refuses in-place overwrites. See
[docs/building.md](docs/building.md#build-the-boot-image-patcher).

### Cross-compile userspace for Android arm64

```sh
export ANDROID_NDK_HOME=/path/to/android-ndk
./scripts/build-userspace-android.sh
# userspace/nextsu/build-android/nextsu
# userspace/nextsud/build-android/nextsud
# userspace/libnextsu/build-android/libnextsu.a
```

### What to do on a device

There are two ways to get the kernel side onto the device:

* **In-tree kernel** — integrate the module into your kernel build with the
  certificate pin matching the APK, then flash the resulting boot image with
  your device's normal kernel installation process. No loader or Install screen
  patching is needed on this path.
* **External module + patched ramdisk** — build `nextsu.ko` with your pin,
  rebuild the APK with those modules bundled (`NEXTSU_MODULE_DIR=dist/kernels`),
  install the APK and push `nextsu`/`nextsud`. Open the **Install** card, pick
  the stock `boot.img` (Android 12 and older) or `init_boot.img` (Android 13+
  split boot), confirm the detected KMI/module, and patch it. The result is
  saved to `Download/NextSU/`; flash it manually with fastboot/recovery. The
  loader at `/init` loads `/nextsu/nextsu.ko` best-effort and then runs the
  original init. Back up your stock image; AVB may need re-signing or
  verification disabled, and stock GKI kernels may reject unsigned modules
  (check `/nextsu/loader.status` or `dmesg | grep nextsu-loader`).

NextSU expects these userspace files on the device:

* `/data/adb/nextsu/bin/nextsu`
* `/data/adb/nextsu/bin/nextsud`
* `nextsu` executable by the manager/su caller (typically mode `0755`)
* `nextsud` root-only, started by your init service (the loader does not start
  the daemon or run module scripts)

The manager opens the kernel supercall, displays status, edits the allowlist,
and can patch boot images. Module management stays root-only via `nextsu
module` / `nextsud`. The host `nextsu-boot-patch` CLI works offline too (see above).

Full details, boot-script snippets and a manual smoke test are in
[docs/installation.md](docs/installation.md). **The authors cannot flash or test
your device for you; a bootloop-safe installation and backup are your
responsibility.**

---

## Usage

### Manager app

* **Kernel status**: ABI/version, kernel release, manager registration,
  allowlist count, enabled features.
* **UID allowlist**: add an app by full UID or app ID (the app ID is stored),
  remove an allowlisted app.
* **Audit log**: view the most recent in-kernel events, reload, or clear them.
* **Boot image installer**: pick a `boot.img`/`init_boot.img` via the system
  file picker, inspect header/ramdisk details and auto-detected KMI, optionally
  choose another KMI target, patch with the bundled loader and module, and save
  the result to `Download/NextSU/`. It never flashes the device.
* **Setup dialog**: shows this APK's first-signer certificate SHA-256 so it can
  be copied into the kernel build configuration.

The only Android permission is `WRITE_EXTERNAL_STORAGE` with
`maxSdkVersion=28`, used on Android 9 to save patched images; Android 10+ uses
MediaStore without permissions. The app has no network access. All kernel and
patcher calls run on background executors via JNI.

### `nextsu` CLI

```sh
nextsu version
nextsu info
nextsu status
nextsu allow list
nextsu allow add UID|APPID [flags]      # flags default 1 (NEXTSU_ALLOW_ROOT)
nextsu allow remove UID|APPID
nextsu log [-n COUNT] [--clear]
nextsu module list [--json]
nextsu module install ZIP
nextsu module remove ID
nextsu module enable ID
nextsu module disable ID
nextsu su [args...]                     # same as invoking the binary as su
```

`NEXTSU_ROOT` (or `--root DIR`) overrides `/data/adb/nextsu` for development
and tests. Invoking the binary with argv[0] ending in `su` (or `nextsu-su`)
enters `su` compatibility mode:

```
su [-c COMMAND] [-s SHELL] [-l] [-m|-p] [user [shell-args...]]
```

`LD_PRELOAD`, `LD_LIBRARY_PATH`, `LD_AUDIT` and related loader variables are
stripped before running the shell.

### `nextsud` daemon and root socket

`nextsud` listens on `/data/adb/nextsu/run/nextsud.sock`, mode `0600`. It is
not exposed to apps. Protocol: one line request per connection, `OK\n<payload>`
or `ERR <message>\n` response, EOF terminates.

| Command | Purpose |
| --- | --- |
| `PING` | Liveness; returns `PONG` |
| `STATUS` | Daemon version, SELinux status, kernel connection, module counts |
| `MODULE_LIST [json]` | List installed modules (text or JSON) |
| `MODULE_INSTALL <zip-path>` | Validate, extract and install a module ZIP |
| `MODULE_REMOVE <id>` | Run `uninstall.sh` if present, then delete the module |
| `MODULE_ENABLE <id>` / `MODULE_DISABLE <id>` | Toggle `<module>/.disable` |
| `LOG [lines]` | Tail the daemon log (default 100, max 1000 lines) |
| `STOP` | Ask the daemon to exit |

Boot stages run once with:

```sh
nextsud --stage post-fs-data      # runs <module>/post-fs-data.sh for enabled modules
nextsud --stage service           # runs <module>/service.sh for enabled modules
```

Modules are directories under `/data/adb/nextsu/modules/<id>` with a
`module.prop` (`id`, `name`, `version`, `versionCode`, `author`,
`description`). A ZIP may additionally contain `customize.sh` (run once during
install; non-zero exit aborts install), `uninstall.sh`, `post-fs-data.sh`,
`service.sh` and arbitrary module files. ZIP extraction rejects path traversal,
absolute paths, backslashes, symlinks, special files, encrypted/unsupported
compression methods, ZIP64, and oversized or malformed archives. See
[docs/modules.md](docs/modules.md).

---

## Security model (short version)

* **Manager authentication** is three-factor: package name
  (`com.nextsu.manager` by default) + uid in `/data/system/packages.list` +
  SHA-256 of the first signer certificate from the APK Signing Block v2. Root
  uid 0 is always privileged for development/recovery.
* **Untrusted apps** can open a supercall fd but receive `-EACCES` from allowlist
  and log ioctls; they also cannot redirect `su`.
* **Allowlist persistence** writes `/data/adb/nextsu/allowlist` through kernel
  root-scoped credentials (init_task credentials). Only app IDs and flags are
  stored; duplicates, app ID 0, unknown flags and oversized lists are rejected.
* **Root scope** is narrow: `override_creds()` around individual VFS operations
  and the `su` exec path; no root override is held across returning to userspace.
* **SELinux**: v0.1 does not inject policy or switch a process into a `su`
  domain. A redirected `su` gets uid 0 credentials but remains in the caller's
  SELinux domain, so filesystem access is still constrained by that domain.
  Full SELinux domain support is the main post-v0.1 security task.
* **Developer warning**: this is a root manager; installing a signing key or
  kernel module from untrusted sources removes all guarantees above.

Read [docs/security.md](docs/security.md) before using NextSU on a daily device.

---

## Compatibility

* **Architecture**: arm64 (`ARCH=arm64`) only in v0.1.
* **Kernel versions**: Linux 5.10 through 6.18. Supported Android Common
  Kernel targets are `android12-5.10`, `android13-5.10`, `android13-5.15`,
  `android14-5.15`, `android14-6.1`, `android15-6.6`, `android15-6.12`
  (6.12 alias), `android16-6.12` and `android17-6.18`, each compile-tested
  against its ACK branch. Requires `KALLSYMS_ALL` and `KPROBES` (selected by
  Kconfig). See [docs/compatibility.md](docs/compatibility.md).
* **Android**: Android 9+ userspace (API 28+); manager app minSdk 28, targetSdk
  35, JNI compiled for arm64-v8a with 16 KB page-size ELF alignment.
* **Boot image patching**: Android boot header v0–v4 and `init_boot.img` with
  gzip, LZ4-legacy or uncompressed newc/crc cpio ramdisks; arm64 static loader
  and relocatable module. `vendor_boot`/recovery images and zstd ramdisks are
  not supported, and the app does not flash or re-sign AVB.
* **Not yet implemented**: SELinux policy injection/domain transition, seccomp
  disabling, per-app profiles, x86_64/riscv support, module overlay mounting,
  manager-side module management, automatic flashing or AVB signing.

---

## Testing

```sh
make test
```

The host suite covers:

* SHA-256 against FIPS test vectors and padding boundaries;
* `libnextsu` using `ioctl` interposition: info, allowlist validation,
  add/update/remove/full (`ENOSPC`), UID normalization, log clamping, error
  propagation;
* `nextsud` module ID validation, JSON escaping, ZIP extraction and malicious
  archive rejection, module install/enable/disable/remove, `customize.sh`
  success/failure cleanup, boot-stage execution;
* end-to-end daemon socket and CLI tests, including permissions (`0700`
  run/log directories, `0600` socket), protocol errors, stock-kernel fallback
  and `su` environment sanitisation;
* boot-image patcher tests: SHA-1, gzip/LZ4-legacy/uncompressed ramdisk
  round-trips and corrupt-input rejection, cpio newc/crc handling, boot headers
  v0–v4 including DTBO/DTB/SHA-1/v4 signatures, KMI detection (plain and
  gzip/LZ4-legacy compressed kernels, init_boot hint), ELF/target/in-place
  error paths, and a synthetic end-to-end CLI patch test;
* loader host tests (x86_64 build with path overrides): module load status,
  missing/rejected module fallback, init chaining with argv/envp preservation.

Kernel changes are verified by cross-compiling the module against every ACK
branch in `scripts/android-kernel-targets.txt`; on-device tests are still
required for each target kernel/device.

---

## Continuous integration and automatic releases

`.github/workflows/ci.yml` runs on every push to `main`/`master`, on pull
requests, and on manual dispatch:

1. **Host tests** — `make test` on Ubuntu, covering userspace, patcher and
   loader host suites.
2. **Prepare signing** — selects a release keystore from repository secrets,
   or generates a throwaway development keystore artifact for the run, and
   exports its certificate SHA-256 as the run's pin.
3. **Android build** — builds `nextsu`, `nextsud` and `libnextsu.a` for arm64.
4. **Kernel matrix** — one job per supported ACK target builds
   `nextsu-<target>.ko` with that run's certificate pin embedded and verifies
   the embedded package/pin strings.
5. **Manager APK** — builds the APK with the downloaded modules bundled as
   assets (plus the loader), and verifies the signing pin, loader asset and
   every bundled module byte-for-byte.
6. **Automatic rolling release** — when a push to `main`/`master` passes all
   jobs, CI automatically refreshes the `latest` prerelease with the APK,
   `manager-cert.sha256`, arm64 binaries, all nine kernel modules and
   `SHA256SUMS`.

Fork pull requests get read-only tokens and never publish releases. To use a
production signing key in CI, add repository secrets `NEXTSU_KEYSTORE_B64`
(base64 of a PKCS#12 keystore), `NEXTSU_KEYSTORE_PASS` and optionally
`NEXTSU_KEY_ALIAS`.

---

## Documentation

* [Architecture](docs/architecture.md)
* [Protocol and ABI](docs/protocol.md)
* [Security model](docs/security.md)
* [Installation](docs/installation.md)
* [Building](docs/building.md)
* [Compatibility](docs/compatibility.md)
* [Module format](docs/modules.md)
* [Roadmap](docs/roadmap.md)

## License

NextSU is licensed under the **GNU General Public License v2.0** (GPL-2.0).
See [LICENSE](LICENSE). Kernel source files carry
`SPDX-License-Identifier: GPL-2.0-only`; the shared UAPI header carries
`GPL-2.0 WITH Linux-syscall-note`.

NextSU is an independent clean-room project and is not affiliated with or
endorsed by the KernelSU project or its authors.
