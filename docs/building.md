# Building NextSU

This repository builds in four independent pieces:

| Piece | Command | Requirements |
| --- | --- | --- |
| Host userspace + tests | `make test` | C compiler, `make`, zlib, Python 3 |
| Host boot-image patcher | `make patcher` | C compiler, `make`, zlib |
| Boot loader init (arm64) | `make loader` / `./scripts/build-loader.sh` | Android NDK r27+ (clang) |
| Android arm64 userspace | `./scripts/build-userspace-android.sh` | Android NDK r27+ (clang), host `make`/`ar` fallback |
| Manager APK | `./scripts/build-manager.sh` | JDK, Android SDK (`android.jar`, `aapt2`, `zipalign`, `apksigner`, `d8.jar`), NDK (zlib is in the NDK sysroot) |
| Kernel module | `./scripts/build-module.sh` or in-tree | Prepared arm64 Linux 5.10–6.18 source tree and LLVM toolchain (`LLVM=1`) |
| Android kernel matrix | `./scripts/build-android-kernel.sh` | Kernel build tools (`bc`, `bison`, `flex`, `libelf-dev`, `libssl-dev`, Clang/LLD, `xz-utils`) and network access for `--fetch`; builds all nine ACK targets |

## Host build and tests

```sh
make            # libnextsu (static+shared), nextsu, nextsud under userspace/*/build/
make test       # builds userspace, patcher and loader tests and runs all host suites
make patcher    # host patcher library + CLI under patcher/build/
make loader     # arm64 freestanding loader init (requires the NDK)
make clean
```

The top-level `Makefile` wraps the component Makefiles. Outputs:

* `userspace/libnextsu/build/libnextsu.a`, `libnextsu.so`
* `userspace/nextsu/build/nextsu`
* `userspace/nextsud/build/nextsud`
* `patcher/build/libnextsu_patch.a`, `patcher/build/nextsu-boot-patch`
* `loader/build-android/nextsu-init` (after `make loader`)

If the repository lives on a `noexec` mount (common for Android shared
storage/Termux), `userspace/tests/run_tests.sh` copies test executables to a
temporary directory before running them.

## Build Android userspace

Requires an Android NDK (r27 or newer recommended; arm64 API 28+ sysroot).

```sh
export ANDROID_NDK_HOME=/path/to/android-ndk
./scripts/build-userspace-android.sh
```

Outputs:

* `userspace/nextsu/build-android/nextsu`
* `userspace/nextsud/build-android/nextsud`
* `userspace/libnextsu/build-android/libnextsu.a`

The binaries are linked with `-Wl,-z,max-page-size=16384` for 16 KB page-size
devices. `scripts/android-toolchain.sh` finds the NDK compiler and archiver.
On unusual hosts where the NDK's prebuilt x86_64 LLVM binaries cannot run
natively (for example an aarch64 Termux/proot environment), it falls back to
a host `clang --target=aarch64-linux-android28` wrapper with a generated
resource directory pointing at the NDK's arm64 `compiler-rt` builtins. In
that case `HOST_CLANG=/path/to/clang` can select the compiler.

## Build the boot loader init

The loader is a small freestanding AArch64 program (`loader/nextsu_init.c`)
that replaces `/init` in a patched ramdisk. It has no libc or dynamic
dependencies: it uses raw Linux syscalls to open `/nextsu/nextsu.ko`, call
`finit_module()`, write `/nextsu/loader.status` and `/dev/kmsg`, and then
`execve()` the preserved original init (`/init.nextsu.orig`, falling back to
`/init.orig`) with the original argv and environment. Module loading is
best-effort so the device still boots if the module is missing or rejected.

```sh
export ANDROID_NDK_HOME=/path/to/android-ndk
./scripts/build-loader.sh --out loader/build-android/nextsu-init
# or: make loader
```

`scripts/build-loader.sh` compiles with the NDK clang using
`-static -nostdlib -fno-pie -ffreestanding -Os`, a 16 KB max page size and no
build-id, then checks with `readelf`/`llvm-readelf` that the result is
AArch64 with no `PT_INTERP`. Host tests compile the same source for x86_64
with path overrides (`loader/tests/test_loader.sh`, included in `make test`).

## Build the boot image patcher

`patcher/` contains a clean-room boot image patcher library and CLI with no
external `mkbootimg`, `unpack_bootimg` or `lz4` tools. It is built with only a
C compiler, `make` and zlib:

```sh
make patcher
make -C patcher test
```

Outputs: `patcher/build/libnextsu_patch.a` and
`patcher/build/nextsu-boot-patch`. Features:

* parse and repack Android boot image headers **v0–v4** and `init_boot.img`,
  preserving kernel, second stage, recovery DTBO and DTB payloads, updating
  page alignment and offsets, recalculating the legacy SHA-1 `id` for v0–v2,
  and stripping v4 boot signatures (with a warning);
* unpack/repack ramdisks compressed with gzip (zlib), LZ4 legacy framing, or
  stored as uncompressed newc/crc cpio;
* KMI detection from the kernel version string inside the image (including
  gzip/LZ4-legacy compressed kernels), from a `/proc/version` hint string for
  `init_boot.img`, or from an explicit target; map the Linux series to the
  nine `scripts/android-kernel-targets.txt` names;
* reject unsupported or inconsistent targets (for example a 6.1 module for a
  6.12 image), validate that the loader is a static AArch64 ELF without
  `PT_INTERP` and the module is a relocatable AArch64 ELF, and refuse
  in-place output paths;
* inject the loader as `/init`, preserve the original init as
  `/init.nextsu.orig`, and install the module as `/nextsu/nextsu.ko`.
  Re-patching keeps the preserved original init and refreshes only the loader
  and module.

Host CLI:

```sh
patcher/build/nextsu-boot-patch targets
patcher/build/nextsu-boot-patch inspect [--hint-release STR] IMAGE
patcher/build/nextsu-boot-patch patch \
  --loader loader/build-android/nextsu-init \
  --module dist/kernels/nextsu-android16-6.12.ko \
  [--target android16-6.12] [--hint-release STR] INPUT OUTPUT
```

`inspect` and `patch` print `key=value` lines (header version, sizes, ramdisk
format, detected KMI, warnings, target). The same library is cross-compiled
into `libnextsu_jni.so` for the manager's Install screen. `patcher/build/` is
ignored by git.

## Build the manager APK

The app uses plain Java + JNI with no Gradle or AndroidX. Required tools:

* JDK with `javac`, `java`, `keytool` (source/target 8; JDK 17/21 tested);
* Android SDK platform `android.jar` (API 33 or newer accepted; API 35 used
  when available). Set `ANDROID_JAR` if auto-discovery fails;
* `aapt2`, `zipalign`, `apksigner` (from SDK build-tools or `PATH`);
* D8/R8 jar (`build-tools/*/lib/d8.jar`) — set `D8_JAR` or `R8_JAR`;
* Android NDK r27+ for the JNI library, loader and zlib
  (`ANDROID_NDK_HOME`).

```sh
export ANDROID_HOME=/path/to/android-sdk
export ANDROID_JAR=$ANDROID_HOME/platforms/android-35/android.jar
export R8_JAR=$ANDROID_HOME/build-tools/35.0.0/lib/d8.jar
export ANDROID_NDK_HOME=$ANDROID_HOME/ndk/27.2.12479018

./scripts/build-manager.sh
```

Environment overrides:

* `NEXTSU_MANAGER_BUILD`, `NEXTSU_MANAGER_OUT`;
* `NEXTSU_KEYSTORE`, `NEXTSU_KEYSTORE_PASS`, `NEXTSU_KEY_ALIAS`;
* `NEXTSU_MODULE_DIR` — directory containing `nextsu-<target>.ko` files to
  bundle as APK assets under `assets/kernels/` (default: `dist/kernels`);
  missing modules are skipped with a warning, and if none are found the APK
  still builds without bundled modules;
* `NEXTSU_LOADER_BIN` — use a prebuilt loader ELF instead of building one
  with the NDK (default: `$BUILD/loader/nextsu-init`);
* `HOST_CLANG` selects the host compiler when the toolchain fallback is used.

Output: `manager/build/NextSU-manager-0.1.0.apk` plus
`manager/build/manager-cert.sha256`.

The script:

1. builds the arm64 loader init with `scripts/build-loader.sh` (unless
   `NEXTSU_LOADER_BIN` is set) into `$BUILD/loader/nextsu-init`;
2. builds `lib/arm64-v8a/libnextsu_jni.so` from `nextsu_jni.c`,
   `libnextsu`'s `nextsu_client.c`, the `patcher/*.c` sources (with
   `-I patcher`) and `-lz`;
3. compiles resources with `aapt2` and links with the manifest;
4. compiles Java, dexes with D8 (`--min-api 28`), stages classes.dex, the JNI
   library, `assets/loader/nextsu-init` and the available
   `assets/kernels/nextsu-<target>.ko` modules, then packages the APK;
5. generates a development keystore on first use (`manager/keys/manager.p12`,
   ignored by git) unless `NEXTSU_KEYSTORE` points at an existing one;
6. signs with APK Signature Scheme **v2 only** (`v1`/`v3` disabled) via
   `apksigner`;
7. recomputes the first-signer certificate SHA-256 using
   `tools/cert-sha256.sh` and cross-checks it against `apksigner verify`.

The certificate pin depends only on the signing key, not on the bundled
modules. For a full local build with on-device patching support, build the
target modules with your pin first (`scripts/build-android-kernel.sh --out
dist/kernels`), then run `scripts/build-manager.sh` with the same keystore so
all nine modules and the loader are bundled. CI does this in the reverse
order: it extracts the pin from the keystore first, builds every kernel module
with that pin, then builds the APK with the resulting modules.

> **Note on `aapt2` versions:** some distro `aapt2` builds (for example
> `2.19-debian`) fail to link against newer API 34/35 `android.jar` resource
> tables. If you hit `RES_TABLE_TYPE_TYPE entry offsets overlap actual entry
> data`, point `ANDROID_JAR` at an API 33 `android.jar`; the APK still targets
> SDK 35 via `--target-sdk-version`.

### Signing keys

Never commit `manager/keys/`, `*.p12`, `*.jks`, or keystores. The generated
development key (alias `nextsu`, password `nextsu-dev-pass`) is for local
tests only. For a real build, generate your own keystore and export:

```sh
export NEXTSU_KEYSTORE=/secure/path/release.p12
export NEXTSU_KEYSTORE_PASS='...'
export NEXTSU_KEY_ALIAS=release
./scripts/build-manager.sh
```

The certificate pin printed by the build (and stored in
`manager/build/manager-cert.sha256`) must be embedded in the kernel.

An independent check is always available:

```sh
./tools/cert-sha256.sh manager/build/NextSU-manager-0.1.0.apk
```

`tools/cert_sha256.py` parses the APK Signing Block (`APK Sig Block 42`),
selects the v2 block (`0x7109871a`), and hashes the first signer's first
certificate. It is intentionally the same format the kernel parser expects.

## Build the kernel module

### External module

Use a kernel tree configured for arm64 with a build output directory. LLVM
is the default toolchain: `scripts/build-module.sh` uses
`LLVM=1 LLVM_IAS=1 CROSS_COMPILE=aarch64-linux-gnu-` for arm64 so Clang
receives `--target=aarch64-linux-gnu` on Linux 5.10 as well as newer
kernels, including when the build host is x86_64. Override
`NEXTSU_KERNEL_MAKE_ARGS` for other toolchains, e.g.
`NEXTSU_KERNEL_MAKE_ARGS="CROSS_COMPILE=aarch64-linux-gnu-"` for GCC
(omitting `LLVM=1` selects `$(CROSS_COMPILE)gcc`).

```sh
PIN=$(./tools/cert-sha256.sh manager/build/NextSU-manager-0.1.0.apk)

./scripts/build-module.sh \
  --kdir /path/to/kernel-src \
  --kout /path/to/kernel-build \
  --manager-package com.nextsu.manager \
  --cert-sha256 "$PIN" \
  --out nextsu.ko
```

The script copies `kernel/` and `include/` to a staging directory, writes a
small `kernel/nextsu_build_config.h` with `CONFIG_NEXTSU_MANAGER_PACKAGE`
and `CONFIG_NEXTSU_MANAGER_CERT_SHA256` when options are given, and runs the
kernel's external module build (`M=...`). Without Kconfig, external builds
default allowlist persistence and security logging to enabled (matching the
Kconfig defaults).

Useful options: `--arch arm64`, `--jobs N`, `--help`. Environment:
`NEXTSU_KERNEL_MAKE_ARGS`, `KBUILD_MODPOST_WARN` (set to `1` automatically
when no `Module.symvers` exists).

### All supported Android Common Kernel targets

To build `nextsu.ko` for the whole supported Android matrix without manually
fetching kernels, use `scripts/build-android-kernel.sh`. Targets live in
`scripts/android-kernel-targets.txt`:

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

```sh
./scripts/build-android-kernel.sh --list

PIN=$(./tools/cert-sha256.sh manager/build/NextSU-manager-0.1.0.apk)
./scripts/build-android-kernel.sh \
  --fetch \
  --manager-package com.nextsu.manager \
  --cert-sha256 "$PIN" \
  --out dist/kernels

# One target only (repeat --target to select several):
./scripts/build-android-kernel.sh --target android15-6.6 \
  --fetch --manager-package com.nextsu.manager \
  --cert-sha256 "$PIN" --out dist/kernels
```

Or via `make`:

```sh
make android-kernels ACK_FETCH=1 CERT_SHA256="$PIN"
make android-kernels ACK_TARGET=android16-6.12 ACK_FETCH=1 CERT_SHA256="$PIN"
```

Outputs are `--out`/`dist/kernels/nextsu-<target>.ko` (default output
directory is `./dist/kernels`). Options: `--src-root DIR` for extracted ACK
sources (default `/tmp/nextsu-ack-src`), `--work DIR` for build output
(default `/tmp/nextsu-ack-work`), `--jobs N`. Environment equivalents:
`NEXTSU_ACK_SRC`, `NEXTSU_ACK_WORK`, `NEXTSU_KERNEL_OUT`,
`NEXTSU_ACK_ARCHIVE_BASE`, `NEXTSU_KERNEL_MAKE_ARGS`.

Behaviour:

* `--fetch` downloads missing `refs/heads/<branch>` archives from
  `https://android.googlesource.com/kernel/common/+archive/refs/heads`
  into the source root, verifies the archive is a complete kernel tree,
  extracts atomically and caches the tarball/extracted tree. Without
  `--fetch`, existing complete source trees under `--src-root` are used and
  missing ones are an error.
* For each branch, the script runs `defconfig` with `ARCH=arm64` and
  `LLVM=1 LLVM_IAS=1 CROSS_COMPILE=aarch64-linux-gnu-`, enables `MODULES`,
  `MODULE_UNLOAD`, `KPROBES`, `KALLSYMS`, `KALLSYMS_ALL`, disables
  `MODVERSIONS` and `DEBUG_INFO_BTF`, runs `olddefconfig` and
  `modules_prepare`, then invokes `scripts/build-module.sh` with the same
  toolchain variables.
* Within one invocation a branch is built once even if multiple targets
  share it: `android15-6.12` and `android16-6.12` both use the
  `android16-6.12` branch, so selecting both produces byte-identical
  artifacts. Separate invocations (such as the CI matrix jobs) rebuild the
  same branch independently. Upstream Google ACK has no
  `android15-6.12` branch (Android 15 = 6.6, Android 16 = 6.12); the alias
  makes the requested target name available and always embeds the caller's
  configured pin.
* Every produced module is checked for the embedded manager package string
  and, when `--cert-sha256` is given, the exact certificate pin string.
* Disk/RAM: each extracted ACK tree plus its `O=` build directory needs
  roughly 1.5–2 GB; build sequentially or keep `--jobs` modest on small
  machines.
* `--cert-sha256` accepts the same comma-separated pins as
  `scripts/build-module.sh`. Branch tips are fetched at build time, so use
  the device's exact GKI/vendor tree for production releases.
* `modules_prepare` also builds host helpers that link against OpenSSL
  (`extract-cert`), so the host needs `libssl-dev` and a `pkg-config` that
  resolves the host OpenSSL. In a Termux proot container, where Termux's
  bionic `pkg-config` files can shadow the Ubuntu ones, export
  `PKG_CONFIG_LIBDIR=/usr/lib/aarch64-linux-gnu/pkgconfig:/usr/share/pkgconfig`
  before running the script.

### In-tree

Copy `kernel/` as `drivers/nextsu` (including `Kconfig` and `Kbuild`), add
`source "drivers/nextsu/Kconfig"` and `obj-$(CONFIG_NEXTSU) += nextsu/` to
`drivers/Kconfig`/`drivers/Makefile`. The in-tree Kconfig options are:

* `CONFIG_NEXTSU` (tristate);
* `CONFIG_NEXTSU_MANAGER_PACKAGE` (string);
* `CONFIG_NEXTSU_MANAGER_CERT_SHA256` (string, comma-separated pins, up to
  four);
* `CONFIG_NEXTSU_ALLOWLIST_PERSIST` (bool, default y);
* `CONFIG_NEXTSU_SECURITY_LOG` (bool, default y).

Selecting `NEXTSU` selects `KPROBES`, `KALLSYMS` and `KALLSYMS_ALL`. See
[installation.md](installation.md#step-2--build-the-kernel-with-the-pin-embedded).

### Toolchain notes

* NextSU uses Clang/LLVM builds for its checks; the code is standard C11
  kernel code and should build with GCC toolchains as well.
* Linux 5.10's top-level Makefile only adds a Clang `--target=` triple when
  `CROSS_COMPILE` is set, whereas Linux 5.15+ derives `aarch64-linux-gnu`
  from `ARCH=arm64`. The helper scripts therefore default arm64 builds to
  `LLVM=1 LLVM_IAS=1 CROSS_COMPILE=aarch64-linux-gnu-`. Integrated assembly
  avoids needing GNU aarch64 binutils on an x86_64 host, but `clang`,
  `ld.lld` and the LLVM binutils (`llvm-ar`, `llvm-nm`, `llvm-objcopy`, ...)
  must still be installed. Set `NEXTSU_KERNEL_MAKE_ARGS` to override the
  defaults.
* The module compiles cleanly against Linux 5.10 and 6.18 arm64 and against
  every supported Android Common Kernel branch (see
  [compatibility.md](compatibility.md)). A real device kernel is built from
  its own source tree/defconfig.
* External module builds against trees without `Module.symvers` produce
  expected modpost undefined-symbol warnings; a production module must be
  linked against the target kernel's full build tree.

## CI and automatic releases

`.github/workflows/ci.yml` runs on pushes to `main`/`master`, pull requests
and `workflow_dispatch`:

* `host-tests` — host `make test` on Ubuntu, which now includes userspace,
  patcher (including synthetic boot-image CLI patch tests) and loader tests;
* `prepare-signing` — selects the release keystore from repository secrets or
  generates a throwaway development keystore, exports its certificate SHA-256
  as the run's `cert_pin`, and uploads the development keystore as a
  short-lived artifact (`dev-signing`) when no release secret is configured;
* `plan-kernels` — builds the ACK matrix JSON from
  `scripts/android-kernel-targets.txt`;
* `android-build` — builds Android arm64 `nextsu`, `nextsud`, `libnextsu.a`;
* `kernel-targets` — one matrix job per ACK target; each downloads its
  branch from `android.googlesource.com`, runs
  `scripts/build-android-kernel.sh --fetch` with the run's `cert_pin`,
  verifies the embedded package/pin and uploads `nextsu-<target>.ko`;
* `manager-apk` — downloads all kernel modules and (if used) the development
  keystore, builds the manager APK with `NEXTSU_MODULE_DIR` pointing at the
  downloaded modules, and verifies that the APK certificate pin matches
  `cert_pin`, contains `assets/loader/nextsu-init`, and includes every
  `assets/kernels/nextsu-<target>.ko` byte-for-byte;
* `publish-release` — on a push to `main`/`master` (or manual dispatch) after
  all jobs pass, deletes/recreates the rolling `latest` prerelease and uploads
  the APK, `manager-cert.sha256`, arm64 binaries, all nine `.ko` files and
  `SHA256SUMS` using the built-in `GITHUB_TOKEN` (`contents: write`). PRs from
  forks never publish.

Optional repository secrets for signed CI releases:

* `NEXTSU_KEYSTORE_B64` — base64 of a PKCS#12 keystore;
* `NEXTSU_KEYSTORE_PASS` — keystore/key password;
* `NEXTSU_KEY_ALIAS` — key alias (default `nextsu`).

CI never stores production keys in the repository. Without the secrets it
uses a throwaway generated development keystore and embeds that run's
certificate pin into every kernel module and the APK. Because each run
generates a fresh development key, the rolling release APK/modules are
mutually consistent but not upgrade-compatible with earlier development-key
builds; configure the secrets for stable signing.

## Clean up

```sh
make clean             # host, patcher, loader and Android/manager build dirs
rm -rf dist out manager/keys
```
