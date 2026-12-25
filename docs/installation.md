# Installing NextSU on a device

> **Important:** NextSU is experimental (v0.1.0). The project ships source,
> build tooling and test results — not a prebuilt boot image for your phone.
> You are responsible for backing up your data, knowing how to restore your
> stock boot image, and avoiding a bootloop. No device materials were used
> to test this release on hardware, so treat the first install as a bring-up
> exercise (see the smoke test below).

## Overview

NextSU needs three things on the device:

1. **Kernel support** — the NextSU module built into your kernel or loaded as
   a signed kernel module (requires a kernel that permits the module and has
   `CONFIG_KPROBES`, `CONFIG_KALLSYMS_ALL`).
2. **Root daemon and binaries** — `nextsu` and `nextsud` cross-compiled for
   Android arm64 (API 28+).
3. **Manager APK** — `com.nextsu.manager`, signed with the same certificate
   whose SHA-256 is pinned in the kernel build.

NextSU v0.1 does not patch `init` or install an `init.rc` service. You must
start `nextsud` and the boot stages from your own init integration (or a
root script) on your device.

## Prerequisites

* An arm64 Android device with an unlocked bootloader (or another way to
  flash a kernel/boot image).
* A kernel source tree matching your device (Linux 5.10 through 6.18). For
  GKI devices use the matching GKI branch and your vendor modules; for
  non-GKI devices use your vendor kernel source. NextSU's automated `latest`
  release includes `nextsu.ko` test builds for `android12-5.10`,
  `android13-5.10`, `android13-5.15`, `android14-5.15`, `android14-6.1`,
  `android15-6.6`, `android15-6.12` (6.12 alias), `android16-6.12` and
  `android17-6.18`.
* A working kernel build environment and the device's standard boot-image
  packaging tools/instructions.
* `adb` in recovery/root mode to push files, or a flashable ZIP your recovery
  supports.
* A signed manager APK built by you and its certificate SHA-256 pin. The APK
  published in the automated `latest` release matches the pin embedded in
  that release's kernel modules; if you build your own signed APK, rebuild
  the kernel with your pin.

If you have no kernel source or cannot build/flash a kernel, NextSU cannot
be installed on that device.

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
   partition first.

### Option B — external module (development / bring-up)

If your device kernel supports loadable modules signed/allowed by your setup,
build `nextsu.ko` against the exact kernel tree/config:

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

See [building.md](building.md) for details. Loading an external module
usually requires `CONFIG_MODULES=y`, module signature handling compatible with
your key, and a way to load it early (for example from a vendor ramdisk
`init` hook). Stock GKI devices normally reject unsigned external modules, so
in-tree integration is the practical route.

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

## Step 4 — Start the daemon and boot stages

Create/adapt an init service in your device ramdisk (or run manually for a
first test):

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
(`post-fs-data` after `/data` is mounted, `service` later). Because v0.1 does
not ship an init patch, how you schedule these is device-specific. If your
device runs Android with SELinux enforcing, the init service and binary
contexts must also be permitted by your device policy; v0.1 does not add
SELinux rules.

> Tip: for a first bring-up, run the daemon manually from a root shell and
> run stages manually. Only wire init automation after the kernel and CLI
> respond correctly.

## Step 5 — Verify (smoke test)

From a root shell on the device:

```sh
/data/adb/nextsu/bin/nextsu --root /data/adb/nextsu info
/data/adb/nextsu/bin/nextsu --root /data/adb/nextsu status
/data/adb/nextsu/bin/nextsu --root /data/adb/nextsu allow list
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

* Restore your stock `boot`/`vendor_boot` image (the one you backed up
  before flashing). This removes the kernel module.
* Remove `/data/adb/nextsu` and uninstall `com.nextsu.manager`.
* If you added an init service, remove that `.rc` entry.

Always keep a known-good boot image and a way to enter fastboot/recovery.

## Troubleshooting

| Symptom | Likely cause |
| --- | --- |
| `nextsu info`: prctl returns `EINVAL`/`ENODEV` | Kernel lacks NextSU or syscall hooks failed to init; check `dmesg` for `nextsu:` lines |
| Manager shows "not authenticated" / permission denied | Package name differs, APK not registered in `packages.list`, wrong signing key/pin, or kernel pin not rebuilt |
| `su` runs stock behavior | Caller uid not allowlisted, manager not verified, `/data/adb/nextsu/bin/nextsu` missing/non-executable, or exec denied by SELinux domain (see `dmesg`/`nextsu log`) |
| `nextsud` fails to start | Port/socket permissions, missing directory, or SELinux denial; check `/data/adb/nextsu/log/nextsud.log` |
| Module install fails | ZIP format rejected (see [modules.md](modules.md)), invalid `module.prop`, or `customize.sh` exited non-zero |
| Bootloop after flashing | Restore stock boot image via fastboot/recovery; review init integration before retrying |

## What is intentionally not provided

* Prebuilt flashable kernel images or patchers for specific phones.
* Automatic boot-image patching.
* SELinux policy patches.
* A guarantee that your vendor kernel exports the symbols NextSU needs; see
  [compatibility.md](compatibility.md).
