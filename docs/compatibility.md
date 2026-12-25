# Compatibility

## Supported targets (v0.1.0)

| Dimension | Support |
| --- | --- |
| Architecture | `arm64` only |
| Kernel versions | Linux **5.10 through 6.18**, every Android Common Kernel target below |
| Android userspace | Android 9+ (API 28+) |
| Manager app | `minSdk 28`, `targetSdk 35`, arm64-v8a JNI, 16 KB page aligned |
| Page sizes | 4 KB and 16 KB (`-Wl,-z,max-page-size=16384`, ELF segments aligned) |
| Boot image patching | Android boot header v0–v4 and `init_boot.img`; gzip, LZ4-legacy or uncompressed cpio ramdisks |
| Boot loader | Freestanding static AArch64 ELF, raw syscalls, no libc/`PT_INTERP` |

Other architectures (x86_64, riscv64, 32-bit arm) are not implemented in
v0.1.0.

## Android Common Kernel targets

`scripts/android-kernel-targets.txt` is the single source of truth used by
`scripts/build-android-kernel.sh`, `make android-kernels`, the CI matrix and
the automatic rolling release.

| Target artifact | ACK branch | Linux | Notes |
| --- | --- | --- | --- |
| `nextsu-android12-5.10.ko` | `android12-5.10` | 5.10 | Android 12, 5.10 ACK |
| `nextsu-android13-5.10.ko` | `android13-5.10` | 5.10 | Android 13, 5.10 ACK |
| `nextsu-android13-5.15.ko` | `android13-5.15` | 5.15 | Android 13, 5.15 ACK |
| `nextsu-android14-5.15.ko` | `android14-5.15` | 5.15 | Android 14, 5.15 ACK |
| `nextsu-android14-6.1.ko` | `android14-6.1` | 6.1 | Android 14, 6.1 ACK |
| `nextsu-android15-6.6.ko` | `android15-6.6` | 6.6 | Android 15, 6.6 ACK |
| `nextsu-android15-6.12.ko` | `android16-6.12` | 6.12 | Alias of the 6.12 ACK build |
| `nextsu-android16-6.12.ko` | `android16-6.12` | 6.12 | Android 16, 6.12 ACK |
| `nextsu-android17-6.18.ko` | `android17-6.18` | 6.18 | Android 17, 6.18 ACK |

Upstream Google ACK has no `android15-6.12` branch: Android 15 uses 6.6 and
Android 16 uses 6.12. NextSU keeps `android15-6.12` as an alias of the
`android16-6.12` build so a module with the requested target name exists;
`nextsu-android15-6.12.ko` and `nextsu-android16-6.12.ko` are identical builds
from the same 6.12 branch.

The script downloads pristine ACK branch archives from
`android.googlesource.com/kernel/common`, configures each branch with
`defconfig` (`ARCH=arm64 LLVM=1 LLVM_IAS=1 CROSS_COMPILE=aarch64-linux-gnu-`)
plus `MODULES`, `MODULE_UNLOAD`, `KPROBES`, `KALLSYMS`, `KALLSYMS_ALL`
(with `MODVERSIONS` and `DEBUG_INFO_BTF` disabled for the external compile
check), runs `modules_prepare`, and builds `nextsu.ko` with
`scripts/build-module.sh`. Branch tips move over time; each CI run and release
records the build in its workflow log. Reproducible/production builds should
use the device's exact matching vendor/GKI source tree.

## Boot loader and image patcher compatibility

The bundled loader and Install screen target standard Android boot images:

| Item | Supported | Notes |
| --- | --- | --- |
| Boot image headers | v0, v1, v2, v3, v4 | Includes `boot.img` and `init_boot.img` layouts |
| Split boot (Android 13+) | `init_boot.img` | `boot.img` has no ramdisk on split-boot GKI devices; the patcher reports it as non-patchable |
| Ramdisk formats | gzip, LZ4 legacy, uncompressed newc/crc cpio | zstd and vendor-specific formats are reported as unsupported |
| Preserved fields | kernel, second, recovery DTBO, DTB | Offsets, sizes and page alignment are recalculated |
| Legacy boot ID | SHA-1 for v0–v2 | Recalculated over repacked components |
| Boot signature | v4 signature stripped | Warning returned; AVB/`vbmeta` re-signing or verification disable is the user's responsibility |
| Loader target | arm64 | Static raw-syscall ELF; patcher rejects non-AArch64 or dynamic ELF |
| Kernel module | relocatable AArch64 ELF | Injected as `/nextsu/nextsu.ko`, loaded with `finit_module()` |
| `vendor_boot` / recovery ramdisks | not supported | Contains vendor fragments or different ramdisk layouts |
| KMI detection | kernel string, compressed kernel string, `/proc/version` hint, manual selector | Mapping uses `scripts/android-kernel-targets.txt` |
| Manager APK save location | `Download/NextSU/` | MediaStore on API 29+; `WRITE_EXTERNAL_STORAGE` (maxSdk 28) on Android 9 |

The patcher validates that a selected module's Linux series matches the
kernel series detected in the image or `/proc/version` hint (for example a
6.1 module is refused for a 6.12 kernel). The loader calls `finit_module()`
with no flags and treats failure as non-fatal: kernels with
`CONFIG_MODULES=n`, enforced module signatures, lockdown, or a mismatched
`vermagic`/symbol set will reject the module while Android still boots. The
error is visible in `/nextsu/loader.status` and the kernel log.

## Kernel requirements

The module requires:

* `CONFIG_ARM64=y`
* `CONFIG_MODULES` (for the module build; selected by Kconfig when built
  in-tree as `=m`)
* `CONFIG_KPROBES` and `CONFIG_KALLSYMS` / `CONFIG_KALLSYMS_ALL` — selected
  automatically by the `NEXTSU` Kconfig entry. `KALLSYMS_ALL` is required
  because `sys_call_table` and several helper symbols are not exported to
  modules and are resolved via a temporary kprobe on `kallsyms_lookup_name`.

At load time the module resolves symbols dynamically:

| Symbol purpose | Resolved names | Fallbacks |
| --- | --- | --- |
| Address lookup | `kallsyms_lookup_name` (via temporary kprobe) | — |
| Text patching | `__set_fixmap`, `init_mm`, `copy_to_kernel_nofault`, `dcache_clean_inval_poc` | `copy_to_kernel_nofault` optional (direct write), `__flush_dcache_area` on older kernels |
| Credentials | `prepare_kernel_cred`, `commit_creds`, `override_creds`, `revert_creds`, `init_task` | — |
| FD / VFS | `filp_open`, `fput`, `fd_install`, `get_unused_fd_flags`, `kernel_read`, `kernel_write`, `close_fd` | `__close_fd` (pre-5.11), `ksys_close` / raw VFS helpers where applicable |
| Syscall table | `sys_call_table`, `prctl`, `execve`, `execveat`, `faccessat`, `faccessat2`, `newfstatat`, `statx`, `readlinkat` | Hook initialization fails and rolls back if a required entry is missing |

The arm64 syscall wrappers used as hook points are stable across 5.10–6.18;
the code accounts for known API drift, notably:

* `__close_fd(files, fd)` was renamed to `close_fd(fd)` in Linux 5.11 —
  resolved at runtime with fallback;
* `__flush_dcache_area` was replaced by `dcache_clean_inval_poc` in newer
  kernels — both are resolved;
* `copy_to_kernel_nofault` availability differs — used when present;
* credential refcounting differences between 5.10 and 6.18 are handled
  explicitly in `creds.c` / `syscall_hook.c`;
* `faccessat2` exists from Linux 5.8 (so present across the supported range);
* `statx` exists from Linux 4.11.

`kernel/` has been compiled cleanly (no warnings) against Linux 5.10 and
Linux 6.18 arm64 sources and against every ACK target branch in the table
above via `scripts/build-android-kernel.sh`. That is a **source compatibility**
check only: each device's actual kernel (vendor patches, config, GKI branch,
CFI/LTO, module signing, SELinux policy) must be tested on hardware.

## Vendor kernels and GKI

* **GKI 5.10 / 6.x devices:** build NextSU in-tree against the matching GKI
  source and combine with the device's vendor modules, or use your device's
  established kernel build workflow. External unsigned modules are usually
  rejected by stock GKI module signing.
* **Non-GKI devices:** use the vendor kernel source matching your build.
  Out-of-tree symbols may be absent or patched; the runtime symbol resolver
  returns errors and module init fails cleanly if required symbols are
  missing.
* **CFI / LTO / KASAN / debug kernels:** the module uses `__nocfi` where
  relevant and resolves hooks at runtime; these configurations are untested
  and may restrict patching (`rodata` protections, `CONFIG_STRICT_KERNEL_RWX`
  is expected to work via fixmap, but vendor hardening could differ).
* **Kernel lockdown / module signature enforcement:** follow your device's
  requirements; in-tree builds are the safest.

## Android / SELinux compatibility

* The manager app targets API 28+. Its only Android permission is
  `WRITE_EXTERNAL_STORAGE` with `maxSdkVersion=28`, used only on Android 9 to
  save patched images to `Download/NextSU`; Android 10+ uses MediaStore and
  requests no permission. The app does not use the network.
* On enforcing-SELinux devices, the kernel module grants uid-0 credentials
  derived from `init_task`, but v0.1 does **not** inject SELinux policy or
  transition a redirected `su` process into a `su` domain. In practice this
  means an allowlisted app calling `su` gets uid 0 while remaining in its
  original SELinux domain, so many privileged operations may still be denied.
  Full SELinux support is the primary post-v0.1 item (see
  [roadmap.md](roadmap.md)).
* `nextsud` and kernel module operations that access `/data/adb/nextsu`,
  `/data/system/packages.list` and `/data/system/packages.xml` may require
  permissive policy or additional allow rules depending on the device. The
  kernel reads those files under kernel credentials; userspace `nextsud`
  must be started from a domain permitted to use its socket and logs.
* Boot scripts run in the daemon's SELinux domain (normally started from
  init as root).

## Userspace compatibility

* Host tests pass on Linux (glibc).
* Android binaries are cross-compiled against NDK API 28 and should run on
  Android 9+.
* The manager APK is signed with APK Signature Scheme v2 only; Android 11+
  accepts v2-only APKs, and minSdk 28 (Android 9) also supports v2.
* The zip parser is self-contained and needs only zlib (present on Android).

## Feature matrix

| Feature | Supported range | Notes |
| --- | --- | --- |
| `prctl` supercall fd | yes | Exact 5-argument match |
| Allowlist + persistence | yes | Requires `/data/adb/nextsu` writable by kernel-root |
| Manager auth (packages.list/xml + cert pin) | yes | Exact `packages.xml` format of your Android version should be verified on device |
| Audit ring + security log | yes | In-memory ring, 128 entries |
| `su` redirect + metadata emulation | yes | Subject to SELinux domain limitation above |
| Manager Install screen and host patcher CLI | yes | Boot v0–v4 / `init_boot.img`, gzip/LZ4-legacy/uncompressed ramdisks, no flashing |
| Boot loader init loading `nextsu.ko` | yes | Best-effort `finit_module()`, always chains to the original init |
| Kernel status/allowlist/log UI | yes | Manager APK |
| SELinux policy injection / domain switch | no | Roadmap |
| seccomp disabling for `su` | no | Roadmap |
| Per-app profiles | no | Roadmap |
| `vendor_boot`/recovery patching, zstd ramdisks | no | Out of scope for v0.1 |
| Kernel module signature bypass, AVB re-signing | no | Never attempted |

## What "verified" means here

* All host-side tests pass (`make test`), including patcher tests for every
  boot header version, ramdisk compressor, malformed input handling and a
  synthetic end-to-end CLI patch, plus loader host tests for module load,
  status reporting and init chaining.
* Kernel module compiles without warnings against every supported ACK target
  branch (Android 12/5.10 through Android 17/6.18).
* Android manager APK and arm64 userspace build with the documented
  toolchains, including 16 KB page alignment; CI verifies the APK bundles the
  loader and all nine matching modules and that its certificate pin matches.
* **Not verified:** booting a patched image on a physical phone, flashing,
  loader/module acceptance by vendor kernels, vendor kernel hooks, real
  SELinux policies, real package manager file layouts across OEM Android
  versions. Those require a device and are left to the integrator.
