# Installing NextSU on a device

> **Important:** NextSU is experimental (v0.1.0). The project ships source,
> build tooling, a boot-image patcher and test results — not a prebuilt boot
> image for your phone. You are responsible for backing up your data, knowing
> how to restore your stock boot image, and avoiding a bootloop. No device
> materials were used to test this release on hardware, so treat the first
> install as a bring-up exercise (see the smoke test below).

## Overview

NextSU needs these pieces on the device:

1. **Kernel support** — the NextSU kernel module built into your kernel or
   loaded early from the ramdisk as `nextsu.ko` (requires a kernel that permits
   the module and has `CONFIG_KPROBES`, `CONFIG_KALLSYMS_ALL`).
2. **Boot integration** — a tiny loader installed as `/init` in the boot
   ramdisk. It loads `/nextsu/nextsu.ko` with `finit_module()` and then
   executes the original init (`/init.nextsu.orig`). You can let the Manager
   app's **Install** screen patch `boot.img`/`init_boot.img` for you.
3. **Root daemon and binaries** — `nextsu` and `nextsud` cross-compiled for
   Android arm64 (API 28+).
4. **Manager APK** — `com.nextsu.manager`, signed with the same certificate
   whose SHA-256 is pinned in the kernel build. CI release APKs also bundle the
   loader and all nine matching kernel modules as assets.

The loader only loads the kernel module. v0.1 still does not patch an
`init.rc` service, so `nextsud` and module boot stages must be started from
your own init integration (or manually from a root shell).

## Prerequisites

* An arm64 Android device with an unlocked bootloader (or another way to
  flash a boot/init_boot image).
* A kernel source tree matching your device (Linux 5.10 through 6.18). For
  GKI devices use the matching GKI branch and your vendor modules; for
  non-GKI devices use your vendor kernel source. NextSU's automated `latest`
  release includes `nextsu.ko` builds for `android12-5.10`,
  `android13-5.10`, `android13-5.15`, `android14-5.15`, `android14-6.1`,
  `android15-6.6`, `android15-6.12` (6.12 alias), `android16-6.12` and
  `android17-6.18`, and the release APK bundles the loader plus all nine
  modules.
* A working kernel build environment and the device's standard boot-image
  flashing instructions.
* A stock `boot.img` (Android 12 and older) or `init_boot.img` (Android 13+
  split boot) matching your current firmware, backed up somewhere safe. Some
  devices keep the generic ramdisk in `vendor_boot.img` instead; NextSU's
  patcher does not support `vendor_boot` images.
* `adb` in recovery/root mode to push files, or a flashable ZIP your recovery
  supports.
* A signed manager APK built by you and its certificate SHA-256 pin. The APK
  published in the automated `latest` release matches the pin embedded in
  that release's kernel modules; if you build your own signed APK, rebuild
  the kernel with your pin.

If you have no kernel source or cannot build/flash a kernel or module, NextSU
cannot be installed on that device.

## Step 1 — Build the signed manager APK

Follow [building.md](building.md#build-the-manager-apk) or use the APK you
already built. Note the printed certificate pin:

```sh
PIN=$(./tools/cert-sha256.sh manager/build/NextSU-manager-0.1.0.apk)
echo "$PIN"
```

Keep the keystore (`manager/keys/manager.p12` or your release keystore)
private. To update the app later, sign updates with the same key or rebuild
the kernel with the new pin.

If you already have kernel modules built with this pin (for example in
`dist/kernels/`), build the APK with them bundled so the on-device Install
screen can use them:

```sh
NEXTSU_MODULE_DIR=$PWD/dist/kernels ./scripts/build-manager.sh
```

With the same keystore the pin does not change. Otherwise continue with
Step 2 and rebuild the APK with the modules after they are built.

## Step 2 — Build the kernel with the pin embedded

### Option A — in-tree (recommended for production)

1. Add this repository as `drivers/nextsu` in your kernel tree (copy the
   directory; do not copy `.git`).
2. Wire it into the build:
   * add `source "drivers/nextsu/Kconfig"` to the relevant Kconfig (for
     example `drivers/Kconfig`),
   * add `obj-$(CONFIG_NEXTSU) += nextsu/` to `drivers/Makefile`.
3. Configure the kernel:

   ```sh
   export ARCH=arm64
   export CROSS_COMPILE=aarch64-linux-gnu-
   # use your device defconfig or GKI fragment
   make O=out your_defconfig
   ./scripts/config --file out/.config \
     -e NEXTSU \
     -e NEXTSU_ALLOWLIST_PERSIST \
     -e NEXTSU_SECURITY_LOG \
     --set-str NEXTSU_MANAGER_PACKAGE "com.nextsu.manager" \
     --set-str NEXTSU_MANAGER_CERT_SHA256 "$PIN"
   make O=out olddefconfig
   make O=out -j"$(nproc)" Image
   ```

   `KernelSU`-style setups often use `menuconfig` instead; both work.
4. Verify the built kernel contains the pin string:

   ```sh
   grep -a -o "$PIN" out/vmlinux | head -n 1
   ```

5. Integrate the new kernel image into your device's boot image using the
   normal procedure for your device. Every device is different — use your
   device community's kernel installation guide and backup your stock boot
   partition first. With an in-tree module you do not need the loader or the
   Install screen; the kernel is already present.

### Option B — external module loaded by the boot loader

If your device kernel supports loadable modules accepted by your setup, build
`nextsu.ko` against the exact kernel tree/config:

```sh
./scripts/build-module.sh \
  --kdir /path/to/kernel \
  --kout /path/to/kernel-out \
  --manager-package com.nextsu.manager \
  --cert-sha256 "$PIN" \
  --out nextsu.ko
```

This repository's own checks compile the module against every supported
Android Common Kernel branch (Android 12/5.10 through Android 17/6.18) with
Clang/LLVM. To build all target modules (or one with `--target`) from ACK
archives:

```sh
./scripts/build-android-kernel.sh --list
./scripts/build-android-kernel.sh \
  --fetch --manager-package com.nextsu.manager \
  --cert-sha256 "$PIN" --out dist/kernels
# dist/kernels/nextsu-android12-5.10.ko ... nextsu-android17-6.18.ko
```

Then rebuild the manager APK so the modules are bundled as assets:

```sh
NEXTSU_MODULE_DIR=$PWD/dist/kernels ./scripts/build-manager.sh
```

Rebuild with the same keystore — the certificate pin stays `$PIN`. The patched
boot ramdisk will contain the loader plus the single matching
`/nextsu/nextsu.ko` selected in the Install screen. See
[building.md](building.md) for details on building the loader and modules.

> Stock GKI kernels normally reject unsigned external modules. If
> `finit_module()` is rejected, the loader records the error and still boots
> Android; use an in-tree kernel build or a vendor setup that accepts your
> module signature. The loader is best-effort by design.

## Step 3 — Install userspace binaries and the APK

Build the Android arm64 binaries:

```sh
export ANDROID_NDK_HOME=/path/to/android-ndk
./scripts/build-userspace-android.sh
```

On the device (as root, for example via `adb root`/`adb shell` with `su` on
the stock firmware or via recovery):

```sh
adb shell 'mkdir -p /data/adb/nextsu/bin /data/adb/nextsu/run /data/adb/nextsu/log /data/adb/nextsu/modules'
adb push userspace/nextsu/build-android/nextsu   /data/adb/nextsu/bin/nextsu
adb push userspace/nextsud/build-android/nextsud /data/adb/nextsu/bin/nextsud
adb shell 'chmod 755 /data/adb/nextsu/bin/nextsu /data/adb/nextsu/bin/nextsud'
adb install -r manager/build/NextSU-manager-0.1.0.apk
```

The kernel redirects `/system/bin/su` to `/data/adb/nextsu/bin/nextsu`, so
that path and filename are mandatory. The manager app talks to the kernel
through its own JNI library and does not need these files, but `nextsu` does.

The manager app is installed with `adb install` here; if you use another
installer make sure the final package is `com.nextsu.manager` and signed by
the pinned key.

## Step 4 — Patch and flash the boot image

The manager APK includes an **Install** card that patches a boot image
on-device:

1. Copy the matching stock image to shared storage (for example
   `adb push boot.img /sdcard/Download/`). Use `init_boot.img` on Android 13+
   split-boot devices; `boot.img` on those devices usually has no ramdisk and
   the installer rejects it with a hint.
2. Open **NextSU Manager** and tap **Choose boot / init_boot image**. Pick the
   image with the system file picker. The app copies it to its cache and
   inspects it.
3. Review the details: boot header version, page size, kernel/ramdisk sizes,
   ramdisk compression and entry count, plus the detected KMI from the kernel
   version string (or from the running device's `/proc/version` for
   `init_boot.img`). The matching target module is selected automatically;
   use the module selector to choose another target if detection was
   inconclusive. A module whose Linux series disagrees with the detected
   kernel is refused.
4. Tap **Patch and save to Download**. The patcher injects:
   * `/init` — the NextSU loader (`nextsu-init`),
   * `/init.nextsu.orig` — the original init, preserved verbatim,
   * `/nextsu/nextsu.ko` — the selected kernel module.
5. The patched image is saved as
   `Download/NextSU/nextsu-<name>-patched.img` (Android 10+ uses MediaStore
   and needs no permission; Android 9 asks for storage permission). The app
   never flashes anything.
6. Flash the patched image with your device's normal method (`fastboot flash
   boot ...`, `fastboot flash init_boot ...`, a custom recovery, or your
   vendor tool). Verify you are flashing the same partition you selected
   (`boot` vs `init_boot`), keep the stock image available for rollback, and
   be aware that Android Verified Boot (AVB) may refuse an unsigned boot image
   unless you re-sign it with your device key or disable verification with the
   usual `vbmeta` flags. The patcher strips a v4 boot signature and warns you
   when it does so; it does not create a new AVB signature.

### What the loader does at boot

`/init` is a static, freestanding AArch64 ELF built with raw syscalls only. It
does not depend on `/system`, libc or SELinux policy. On every boot it:

1. opens `/nextsu/nextsu.ko` and calls `finit_module()`,
2. writes the outcome to `/nextsu/loader.status` and (best-effort) to
   `/dev/kmsg` as `nextsu-loader: ...`,
3. executes `/init.nextsu.orig` with the original argv and environment (or
   `/init.orig` if that exists), preserving normal Android boot.

Module loading is best-effort: a missing module, mismatched `vermagic`,
module signature rejection or missing symbol never blocks the original init.
Look at `dmesg | grep nextsu-loader` or `cat /nextsu/loader.status` to see
`module_loaded` or a failure reason with the errno value (for example
`module_open_failed error=2`, where 2 is `ENOENT`).

Re-patching an already patched image keeps the existing
`/init.nextsu.orig` and only refreshes the loader and module, so you can
switch KMI targets without losing the stock init.

### Offline alternative (host CLI)

You can also patch on a computer with the same clean-room patcher library:

```sh
make patcher loader
./patcher/build/nextsu-boot-patch inspect boot.img
./patcher/build/nextsu-boot-patch patch \
  --loader loader/build-android/nextsu-init \
  --module dist/kernels/nextsu-android16-6.12.ko \
  --target android16-6.12 \
  boot.img boot-nextsu.img
```

For `init_boot.img` add `--hint-release "$(adb shell cat /proc/version)"` so
the KMI can be detected without a kernel inside the image. The CLI and app use
the same patcher code and produce equivalent images. Supported input formats
are Android boot header v0–v4 (including `init_boot.img`), with gzip,
LZ4-legacy or uncompressed newc/crc cpio ramdisks.

## Step 5 — Start the daemon and boot stages

Even with the kernel module auto-loaded, `nextsud` must be started at boot for
module scripts. Create/adapt an init service in your device ramdisk (or run
manually for a first test):

```sh
/data/adb/nextsu/bin/nextsud --stage post-fs-data
/data/adb/nextsu/bin/nextsud &
# optional: /data/adb/nextsu/bin/nextsud --stage service
```

An init `.rc` service typically looks like:

```text
service nextsud /data/adb/nextsu/bin/nextsud
    class late_start
    user root
    group root
    oneshot
    disabled
```

and a hook that runs the boot stages at the appropriate Android boot phases
(`post-fs-data` after `/data` is mounted, `service` later). The loader does
not modify init scripts or start `nextsud`; how you schedule these is
device-specific. If your device runs Android with SELinux enforcing, the init
service and binary contexts must also be permitted by your device policy;
v0.1 does not add SELinux rules.

> Tip: for a first bring-up, run the daemon manually from a root shell and
> run stages manually. Only wire init automation after the kernel and CLI
> respond correctly.

## Step 6 — Verify (smoke test)

From a root shell on the device:

```sh
/data/adb/nextsu/bin/nextsu --root /data/adb/nextsu info
/data/adb/nextsu/bin/nextsu --root /data/adb/nextsu status
/data/adb/nextsu/bin/nextsu --root /data/adb/nextsu allow list
cat /nextsu/loader.status 2>/dev/null || true
dmesg | grep nextsu-loader || true
```

Expected `info` output includes `abi 1`, `version 0.1.0`, the kernel release,
`arm64`, and feature flags including `manager-auth` and `logs`. If `prctl`
fails with an error, the kernel module is not loaded/active, or you are not
running the matching kernel.

Then test the manager app:

1. Open **NextSU Manager**. The status card should show the kernel version,
   ABI, allowlist count and logs available.
2. Open the **Setup** dialog (certificate pin) and confirm the SHA-256 shown
   matches the kernel pin (`$PIN`).
3. Add an app by UID or app ID, confirm it appears in the list, remove it,
   and confirm removal. Inspect the audit log to see `ALLOW`/`MANAGER`
   events.

Test the `su` redirect from an allowlisted app or root shell:

```sh
/system/bin/su -c id
```

If `/system/bin/su` exists on your stock firmware, NextSU redirects it to
`/data/adb/nextsu/bin/nextsu` for trusted callers; you can verify with
`nextsu log` and `ls -l /data/adb/nextsu/bin/nextsu`.

## Rollback / uninstall

* Restore your stock `boot`/`init_boot` image (the one you backed up before
  flashing). This removes the loader and the kernel module packaged in the
  ramdisk (or the in-tree kernel).
* Remove `/data/adb/nextsu` and uninstall `com.nextsu.manager`.
* If you added an init service, remove that `.rc` entry.

Always keep a known-good boot image and a way to enter fastboot/recovery.

## Troubleshooting

| Symptom | Likely cause |
| --- | --- |
| `nextsu info`: prctl returns `EINVAL`/`ENODEV` | Kernel lacks NextSU or syscall hooks failed to init; check `cat /nextsu/loader.status`, `dmesg` for `nextsu-loader`/`nextsu:` lines |
| Loader status `module_open_failed error=…` | `/nextsu/nextsu.ko` missing from the patched ramdisk or image not built with the loader; re-patch the image |
| Loader status `module_rejected error=…` | Kernel rejected `finit_module()`: wrong KMI/vermagic, unsigned module on a signature-enforcing kernel, missing symbols, or modules disabled; use the exact module/in-tree build |
| Loader status `exec_failed error=…` | `/init.nextsu.orig` missing/corrupt, meaning the ramdisk was not patched as expected; flash the stock image |
| Bootloop after flashing | Restore stock boot/init_boot via fastboot/recovery; review the loader status and init integration before retrying |
| Install screen says image has no ramdisk | Android 13+ split boot: select `init_boot.img` instead of `boot.img` |
| Install screen says ramdisk format unsupported | Ramdisk uses zstd or a vendor format; the patcher supports gzip, LZ4-legacy and uncompressed cpio only |
| Install screen says `/init` missing or not a regular file | Vendor ramdisk has a different layout (for example `first_stage_ramdisk` or vendor_boot); patching that image is not supported |
| Install screen says bundled payload missing | APK was built without modules; build with `NEXTSU_MODULE_DIR=dist/kernels` or use the CI release APK |
| Manager shows "not authenticated" / permission denied | Package name differs, APK not registered in `packages.list`, wrong signing key/pin, or kernel pin not rebuilt |
| `su` runs stock behavior | Caller uid not allowlisted, manager not verified, `/data/adb/nextsu/bin/nextsu` missing/non-executable, or exec denied by SELinux domain (see `dmesg`/`nextsu log`) |
| `nextsud` fails to start | Port/socket permissions, missing directory, or SELinux denial; check `/data/adb/nextsu/log/nextsud.log` |
| Module install fails | ZIP format rejected (see [modules.md](modules.md)), invalid `module.prop`, or `customize.sh` exited non-zero |

## What is intentionally not provided

* Prebuilt flashable boot images for specific phones.
* Automatic flashing, AVB/vbmeta re-signing, or `vendor_boot`/`recovery`
  patching.
* Zstd or OEM-proprietary ramdisk compression support.
* SELinux policy patches or init `.rc` service injection.
* A guarantee that your vendor kernel exports the symbols NextSU needs or
  accepts the module; see [compatibility.md](compatibility.md).
