# Roadmap

This is an independent, clean-room project. Priorities are ordered by
usefulness for real devices and security, not by parity with any other
project.

## v0.1.0 (current, experimental)

Done:

* arm64 kernel module (`nextsu.ko` / in-tree) for Linux 5.10–6.18 with:
  * clean external-module builds for Android Common Kernel targets
    `android12-5.10`, `android13-5.10`, `android13-5.15`,
    `android14-5.15`, `android14-6.1`, `android15-6.6`, `android15-6.12`
    (alias of `android16-6.12`), `android16-6.12` and `android17-6.18`;
  * `prctl` supercall fd + ioctls,
  * app-ID allowlist with persistence and atomic RCU snapshots,
  * three-factor manager authentication (package, uid registration, APK
    Signature Scheme v2 certificate pin),
  * `/system/bin/su` redirect and metadata syscall emulation,
  * in-kernel audit ring and optional kernel log output;
* `libnextsu` client library, `nextsu` CLI with `su` compatibility mode;
* `nextsud` root daemon (0600 Unix socket), safe ZIP module installer,
  enable/disable/remove, boot-stage runner;
* plain-Java manager app (`com.nextsu.manager`) with kernel status,
  allowlist editor, audit log viewer and certificate-pin setup dialog;
* tooling: APK v2 certificate pin extractor, Gradle-free APK build script,
  Android arm64 userspace builder, per-target Android Common Kernel matrix
  builder, host test suite;
* GitHub Actions CI that runs host tests, builds Android userspace and the
  manager APK, compiles all nine kernel targets, and automatically refreshes
  the rolling `latest` prerelease on every successful push to `main`/`master`;
* documentation (EN + ID README, architecture, protocol, security,
  installation, building, compatibility, modules).

Known gaps carried into v0.1.0:

* No on-device kernel validation was performed by the authors; bring-up
  testing is required per device.
* SELinux policy injection / domain transition for `su` is not implemented.
* seccomp filters are not disabled for `su` callers.
* Only arm64 is supported.
* Module management is root CLI/daemon only (not in the manager app).
* No overlay/magic-mount support for module files.
* No automatic boot-image patching.

## v0.2 — device bring-up and SELinux

* Add an SELinux policy injection mechanism (runtime policy patch or
  sepolicy rules plus a `su` domain transition) and document per-device
  requirements.
* Disable seccomp for trusted `su` transitions.
* Validate the `packages.list` / `packages.xml` parser against Android 9–16
  layouts and OEM variants.
* Provide an optional `init` integration patch/script for common boot
  flows (post-fs-data, service stages).
* Expand host tests around credential/refcount helpers and add static
  analysis targets.
* Add real-device smoke-test reports and a bring-up checklist.

## v0.3 — manager and profiles

* Per-app root profiles and flags beyond `NEXTSU_ALLOW_ROOT`
  (e.g. mount namespace, SELinux domain choices), extending the allowlist
  ABI with backwards-compatible versioning.
* Per-user/profile-aware allowlist entries for shared devices.
* Manager app: module list, enable/disable, install/remove trigger via a
  root-brokered interface with explicit consent; log export.
* Improve UX/i18n (more locales) while keeping the no-AndroidX, no-Gradle
  build.

## v0.4 — modules

* Overlay/magic-mount style module file trees for `system/` replacements.
* Module update/replace flow and signature/integrity metadata for modules.
* Script API compatibility helpers (`KSU`-style variables where sensible)
  documented in [modules.md](modules.md).
* Resource limits/timeouts for module scripts and log rotation controls.

## Longer term

* Additional architectures (x86_64 emulator images, riscv64) behind build
  flags.
* Real-device / GKI config matrix on hardware; per-branch ACK compile checks
  already run in CI.
* Automated boot-image integration tooling for developer workflows (never
  bundled vendor blobs).
* Security hardening: audit review, fuzzing of APK/package parsers and ZIP
  extractor, reproducible build verification.

## Non-goals

* Bundling device boot images, vendor kernels, or prebuilt flashable zips.
* Hiding from detection or bypassing Play Integrity/attestation.
* Supporting locked bootloaders or bypassing module signature enforcement.
* Copying code from other root managers.
