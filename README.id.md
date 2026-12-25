# NextSU

**NextSU** adalah *root manager* arm64 untuk kernel Android **5.10 hingga
6.18**, ditulis ulang dari nol (*clean-room*) dan terinspirasi oleh model
manajer berbasis kernel `su` seperti KernelSU. Proyek ini bukan fork
KernelSU dan tidak berbagi kode sumber dengannya.

[English](README.md) | **Bahasa Indonesia**

[![CI](https://github.com/SenzaProject/NextSU_apk/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/SenzaProject/NextSU_apk/actions/workflows/ci.yml)
· [github.com/SenzaProject/NextSU_apk](https://github.com/SenzaProject/NextSU_apk)

> **Status: v0.1.0, eksperimental.** Modul kernel, userspace, aplikasi manajer,
> dan test suite dapat dibangun serta lulus uji host. Pengujian kernel di
> perangkat dan integrasi boot image harus Anda lakukan sendiri (lihat
> [docs/installation.md](docs/installation.md)).

---

## Fitur utama

| Lapisan | Komponen | Fungsi |
| --- | --- | --- |
| Kernel | `nextsu.ko` (atau in-tree) | Supercall fd, allowlist app ID, autentikasi manajer dengan pin sertifikat, redirect `su`, log audit di kernel |
| Library | `libnextsu` | Pembungkus `prctl` dan ioctl supercall |
| CLI / `su` | `nextsu` | `info`, `status`, `allow`, `log`, `module`, dan mode kompatibilitas `su` |
| Daemon | `nextsud` | Socket kontrol khusus root, instalasi ZIP modul yang aman, enable/disable/remove, penjalan skrip boot |
| Aplikasi manajer | `NextSU Manager` (`com.nextsu.manager`) | UI status kernel, editor allowlist, penampil log audit |
| Tooling | `tools/`, `scripts/` | Ekstraktor pin sertifikat APK, builder APK, builder modul kernel dan userspace Android |
| Pengujian | `userspace/tests/` | Uji SHA-256, `libnextsu`, `nextsud`, hardening ZIP, CLI, dan protokol daemon |

### Cara kerja singkat

```
 Aplikasi manajer (com.nextsu.manager)      Terminal / adb / skrip root
        │ JNI libnextsu_jni.so                     │
        │                              ┌────────────┴────────────┐
        │                              │        nextsu CLI       │
        │                              └──────┬──────────┬───────┘
        │ prctl(NEXTSU_PRCTL_MAGIC, …)        │          │
        ▼                                     │          ▼
 ┌──────────────────────────────┐             │   nextsud (socket unix 0600)
 │  Modul kernel NextSU         │◄────────────┘     PING/STATUS/MODULE_*/LOG/STOP
 │  • prctl → anon-inode fd     │
 │  • ioctl: info/allow/log     │        upaya exec /system/bin/su
 │  • allowlist uid/app-ID      │◄─────────────── UID tepercaya atau manajer terverifikasi
 │  • verifikasi pin sertifikat │                 │
 │  • ring log audit kernel     │        redirect ke /data/adb/nextsu/bin/nextsu
 └──────────────────────────────┘        dengan kredensial root dari init_task
```

* Semua proses dapat membuat supercall fd, tetapi ioctl sensitif ditolak untuk
  aplikasi yang tidak tepercaya.
* Manajer diautentikasi hanya jika **nama paket**, **UID di
  `/data/system/packages.list`**, dan **SHA-256 sertifikat penanda pertama APK
  Signature Scheme v2 yang dipasang di kernel** semuanya cocok.
* Allowlist disimpan berdasarkan **app ID Android** (`uid % 100000`) dan
  dipersistensikan ke `/data/adb/nextsu/allowlist`.
* `execve`/`execveat` ke `/system/bin/su` dialihkan ke biner NextSU untuk
  pemanggil tepercaya (uid 0, app ID dalam allowlist, atau manajer
  terverifikasi). Syscall metadata (`access`, `faccessat`, `faccessat2`,
  `newfstatat`, `statx`, `readlinkat`) menyembunyikan dan mengemulasi biner
  NextSU bagi pemanggil tersebut.

Lihat [docs/architecture.md](docs/architecture.md) dan
[docs/protocol.md](docs/protocol.md).

---

## Struktur repositori

```
include/uapi/nextsu.h         ABI kernel/userspace, ioctl, protokol daemon
kernel/                       Modul kernel (Kconfig, Kbuild, sumber)
userspace/
  libnextsu/                  Library klien (static + shared)
  nextsu/                     CLI dan mode kompatibel su
  nextsud/                    Daemon root, installer modul, penjalan boot stage
  tests/                      Uji host (C, shell, Python)
manager/                      Aplikasi Android (Java murni + JNI, tanpa Gradle)
tools/                        Ekstraktor pin sertifikat penanda APK
scripts/                      Skrip build yang reprodusibel
docs/                         Arsitektur, protokol, keamanan, build, instalasi
.github/workflows/            Workflow CI
```

---

## Mulai cepat (host)

Kebutuhan: compiler C, `make`, header zlib, Python 3. Di Android/Termux
repositori bisa berada di penyimpanan bersama yang tidak mengizinkan eksekusi
biner di tempat; `userspace/tests/run_tests.sh` otomatis menyalin biner uji ke
direktori sementara.

```sh
make test                    # bangun nextsu, nextsud, libnextsu lalu jalankan uji
```

Keluaran akhir yang diharapkan:

```
test_nextsu_core: all tests passed
test_nextsud_core: all tests passed
test_daemon.py: all tests passed
```

### Membangun APK manajer

Aplikasi ditulis dengan Java murni + JNI dan dibangun **tanpa Gradle atau
AndroidX**.

Kebutuhan: JDK (`javac`, `java`, `keytool`), `android.jar` Android SDK (API 33
atau lebih baru), `aapt2`, `zipalign`, `apksigner`, jar `d8`/R8, dan Android
NDK r27+.

```sh
export JAVA_HOME=/path/to/jdk
export ANDROID_HOME=/path/to/android-sdk
export ANDROID_JAR=$ANDROID_HOME/platforms/android-33/android.jar
export R8_JAR=$ANDROID_HOME/build-tools/35.0.0/lib/d8.jar
export ANDROID_NDK_HOME=$ANDROID_HOME/ndk/27.2.12479018

./scripts/build-manager.sh
# Output: manager/build/NextSU-manager-0.1.0.apk
# Mencetak: Manager certificate SHA-256: <pin>
```

`scripts/gen-manager-key.sh` membuat keystore pengembangan pada build pertama
di `manager/keys/manager.p12` (diabaikan git). **Jangan pernah commit kunci
penandatangan.** Untuk rilis, atur `NEXTSU_KEYSTORE`, `NEXTSU_KEYSTORE_PASS`,
dan `NEXTSU_KEY_ALIAS`; pin sertifikat yang sama harus ditanam di kernel.

Pin dapat dihitung ulang secara independen:

```sh
./tools/cert-sha256.sh manager/build/NextSU-manager-0.1.0.apk
```

### Membangun modul kernel dengan pin sertifikat manajer

Siapkan pohon kernel (contoh di [docs/building.md](docs/building.md)), lalu:

```sh
PIN=$(./tools/cert-sha256.sh manager/build/NextSU-manager-0.1.0.apk)

./scripts/build-module.sh \
  --kdir /path/to/prepared/kernel \
  --kout /path/to/kernel-build-dir \
  --manager-package com.nextsu.manager \
  --cert-sha256 "$PIN" \
  --out nextsu.ko
```

`CONFIG_NEXTSU_MANAGER_CERT_SHA256` menerima satu atau beberapa SHA-256
dipisahkan koma. Modul juga bisa dibangun in-tree lewat `menuconfig`: aktifkan
`CONFIG_NEXTSU`, isi `CONFIG_NEXTSU_MANAGER_PACKAGE`,
`CONFIG_NEXTSU_MANAGER_CERT_SHA256`, dan biarkan
`CONFIG_NEXTSU_ALLOWLIST_PERSIST=y`.

### Build untuk semua target kernel Android

`scripts/android-kernel-targets.txt` mendaftar target Android Common Kernel
(ACK) yang didukung:

| Target | Branch ACK | Linux |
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

Google merilis Android 15 dengan kernel 6.6 dan Android 16 dengan kernel
6.12; tidak ada branch upstream `android15-6.12`. NextSU menyediakan
`android15-6.12` sebagai alias build ACK 6.12 agar nama target yang diminta
tetap memiliki artefak sendiri.

Build satu, beberapa, atau semua target dengan:

```sh
./scripts/build-android-kernel.sh --list          # tampilkan nama target

PIN=$(./tools/cert-sha256.sh manager/build/NextSU-manager-0.1.0.apk)
./scripts/build-android-kernel.sh \
  --fetch \
  --cert-sha256 "$PIN" \
  --out dist/kernels
# dist/kernels/nextsu-android12-5.10.ko ... nextsu-android17-6.18.ko
```

Gunakan `--target android15-6.6` (boleh diulang) untuk sebagian target,
`--src-root` dan `--work` untuk direktori cache, serta `--manager-package`
untuk mengganti nama paket manajer. Dengan `--fetch`, branch ACK yang belum
ada diunduh dari `android.googlesource.com` lalu di-cache; `make
android-kernels` adalah singkatan untuk skrip yang sama. Lihat
[docs/building.md](docs/building.md) dan [docs/compatibility.md](docs/compatibility.md).

### Cross-compile userspace untuk Android arm64

```sh
export ANDROID_NDK_HOME=/path/to/android-ndk
./scripts/build-userspace-android.sh
# userspace/nextsu/build-android/nextsu
# userspace/nextsud/build-android/nextsud
# userspace/libnextsu/build-android/libnextsu.a
```

### Yang perlu dilakukan di perangkat

1. Integrasikan/build kernel (in-tree atau modul) dengan pin sertifikat yang
   cocok dengan APK yang akan dipasang, lalu flash boot image dengan prosedur
   instalasi kernel perangkat Anda.
2. Pasang APK manajer yang sudah ditandatangani dan salin biner `nextsu` serta
   `nextsud` hasil cross-compile. NextSU mengharapkan:
   * `/data/adb/nextsu/bin/nextsu`
   * `/data/adb/nextsu/bin/nextsud`
   * `nextsu` dapat dieksekusi manajer/pemanggil `su` (biasanya mode `0755`)
   * `nextsud` khusus root, dijalankan oleh service init Anda
3. Aplikasi manajer membuka supercall, menampilkan status, dan mengubah
   allowlist. Manajemen modul tetap khusus root lewat `nextsu module` / `nextsud`.

Detail lengkap, contoh skrip boot, dan smoke test manual ada di
[docs/installation.md](docs/installation.md). **Penulis tidak dapat melakukan
flash atau menguji perangkat Anda; siapkan backup dan cara aman menghindari
bootloop.**

---

## Penggunaan

### Aplikasi manajer

* **Status kernel**: versi ABI, rilis kernel, registrasi manajer, jumlah entri
  allowlist, fitur aktif.
* **Allowlist UID**: tambah aplikasi dengan UID lengkap atau app ID (yang
  disimpan adalah app ID), hapus aplikasi.
* **Log audit**: lihat peristiwa kernel terbaru, muat ulang, atau bersihkan.
* **Dialog penyiapan**: menampilkan SHA-256 sertifikat penanda pertama APK agar
  bisa disalin ke konfigurasi build kernel.

Aplikasi tidak meminta izin Android apa pun. Ia hanya berkomunikasi dengan
supercall kernel NextSU melalui JNI.

### CLI `nextsu`

```sh
nextsu version
nextsu info
nextsu status
nextsu allow list
nextsu allow add UID|APPID [flags]      # flag default 1 (NEXTSU_ALLOW_ROOT)
nextsu allow remove UID|APPID
nextsu log [-n COUNT] [--clear]
nextsu module list [--json]
nextsu module install ZIP
nextsu module remove ID
nextsu module enable ID
nextsu module disable ID
nextsu su [args...]
```

`NEXTSU_ROOT` (atau `--root DIR`) mengganti `/data/adb/nextsu` untuk
pengembangan dan pengujian. Jika dipanggil dengan argv[0] berakhiran `su` (atau
`nextsu-su`), biner masuk mode kompatibilitas `su`:

```
su [-c COMMAND] [-s SHELL] [-l] [-m|-p] [user [shell-args...]]
```

`LD_PRELOAD`, `LD_LIBRARY_PATH`, `LD_AUDIT`, dan variabel loader berbahaya lain
dihapus sebelum menjalankan shell.

### Daemon `nextsud`

`nextsud` mendengarkan `/data/adb/nextsu/run/nextsud.sock`, mode `0600`, hanya
untuk root. Protokol: satu baris permintaan per koneksi, respons `OK\n<payload>`
atau `ERR <pesan>\n`, EOF mengakhiri respons.

| Perintah | Fungsi |
| --- | --- |
| `PING` | Cek hidup; membalas `PONG` |
| `STATUS` | Versi daemon, status SELinux, koneksi kernel, jumlah modul |
| `MODULE_LIST [json]` | Daftar modul (teks atau JSON) |
| `MODULE_INSTALL <zip-path>` | Validasi, ekstrak, dan pasang ZIP modul |
| `MODULE_REMOVE <id>` | Jalankan `uninstall.sh` jika ada, lalu hapus modul |
| `MODULE_ENABLE <id>` / `MODULE_DISABLE <id>` | Toggle `<module>/.disable` |
| `LOG [lines]` | Tail log daemon (default 100, maksimal 1000 baris) |
| `STOP` | Minta daemon berhenti |

Boot stage dijalankan dengan:

```sh
nextsud --stage post-fs-data      # menjalankan <module>/post-fs-data.sh modul aktif
nextsud --stage service           # menjalankan <module>/service.sh modul aktif
```

Modul adalah direktori di `/data/adb/nextsu/modules/<id>` dengan `module.prop`
(`id`, `name`, `version`, `versionCode`, `author`, `description`). ZIP boleh
berisi `customize.sh` (dijalankan sekali saat instalasi; exit non-nol
membatalkan instalasi), `uninstall.sh`, `post-fs-data.sh`, `service.sh`, dan
file modul lain. Ekstraksi ZIP menolak path traversal, path absolut, backslash,
symlink, file khusus, archive terenkripsi/metode kompresi tak didukung, ZIP64,
serta archive rusak atau terlalu besar. Lihat [docs/modules.md](docs/modules.md).

---

## Model keamanan (ringkas)

* **Autentikasi manajer** terdiri dari tiga faktor: nama paket
  (`com.nextsu.manager`), UID di `/data/system/packages.list`, dan SHA-256
  sertifikat penanda pertama dari APK Signing Block v2. UID 0 selalu
  istimewa untuk pengembangan/recovery.
* **Aplikasi tak tepercaya** dapat membuka supercall fd tetapi mendapat
  `-EACCES` untuk ioctl allowlist/log dan tidak dapat mengalihkan `su`.
* **Persistensi allowlist** menulis `/data/adb/nextsu/allowlist` dengan
  kredensial root init_task. Duplikat, app ID 0, flag tak dikenal, dan daftar
  terlalu besar ditolak.
* **Root scope** sempit: `override_creds()` hanya di sekitar operasi VFS dan
  jalur exec `su`; tidak ada override root yang ditahan saat kembali ke
  userspace.
* **SELinux**: v0.1 belum menyuntikkan policy atau berpindah domain `su`.
  `su` yang dialihkan mendapat uid 0 tetapi tetap di domain SELinux pemanggil,
  sehingga akses file tetap dibatasi domain tersebut. Dukungan domain SELinux
  adalah tugas keamanan utama setelah v0.1.
* **Peringatan**: ini adalah root manager. Memasang kunci penandatangan atau
  modul kernel dari sumber tak tepercaya menghapus seluruh jaminan di atas.

Baca [docs/security.md](docs/security.md) sebelum memakai NextSU sehari-hari.

---

## Kompatibilitas

* **Arsitektur**: arm64 (`ARCH=arm64`) saja pada v0.1.
* **Versi kernel**: Linux 5.10 sampai 6.18. Target Android Common Kernel yang
  didukung: `android12-5.10`, `android13-5.10`, `android13-5.15`,
  `android14-5.15`, `android14-6.1`, `android15-6.6`, `android15-6.12`
  (alias 6.12), `android16-6.12`, dan `android17-6.18`; masing-masing diuji
  kompilasi terhadap branch ACK-nya. Memerlukan `KALLSYMS_ALL` dan `KPROBES`
  (dipilih oleh Kconfig). Lihat [docs/compatibility.md](docs/compatibility.md).
* **Android**: userspace Android 9+ (API 28+); aplikasi manajer minSdk 28,
  targetSdk 35, JNI arm64-v8a dengan keselarasan halaman 16 KB.
* **Belum diimplementasikan**: injeksi policy/transisi domain SELinux,
  penonaktifan seccomp, profil per aplikasi, dukungan x86_64/riscv, mount overlay
  modul, manajemen modul dari aplikasi, dan patch otomatis boot image stok.

---

## Pengujian

```sh
make test
```

Cakupan uji host:

* SHA-256 terhadap vektor uji FIPS dan batas padding;
* `libnextsu` dengan intersepsi `ioctl`: info, validasi allowlist,
  tambah/ubah/hapus/penuh (`ENOSPC`), normalisasi UID, pembatasan log, propagasi
  error;
* validasi ID modul `nextsud`, escape JSON, ekstraksi ZIP dan penolakan archive
  berbahaya, instalasi/enable/disable/remove modul, pembersihan kegagalan
  `customize.sh`, eksekusi boot stage;
* uji end-to-end socket daemon dan CLI, termasuk izin direktori (`0700`) dan
  socket (`0600`), error protokol, fallback kernel stok, dan sanitasi
  environment `su`.

Perubahan kernel diverifikasi dengan kompilasi silang modul terhadap semua
branch ACK di `scripts/android-kernel-targets.txt`; pengujian di perangkat
tetap diperlukan untuk setiap target.

---

## CI dan rilis otomatis

`.github/workflows/ci.yml` berjalan pada setiap push ke `main`/`master`,
pull request, dan dispatch manual:

1. **Uji host** — `make test` di Ubuntu.
2. **Build Android** — membangun `nextsu`, `nextsud`, `libnextsu.a`, dan APK
   manajer (memakai kunci sementara kecuali secrets repositori menyediakan
   keystore rilis), lalu mengekspor pin sertifikat manajer.
3. **Matriks kernel** — satu job per target ACK membangun
   `nextsu-<target>.ko` dengan pin sertifikat manajer dari run tersebut.
4. **Rilis rolling otomatis** — setiap push ke `main`/`master` yang lulus
   semua job otomatis memperbarui prerelease `latest` berisi APK, biner
   arm64, kesembilan modul kernel, dan `SHA256SUMS`.

Pull request dari fork mendapat token read-only dan tidak pernah menerbitkan
rilis. Untuk memakai kunci produksi di CI, tambahkan secrets repositori
`NEXTSU_KEYSTORE_B64` (base64 dari keystore PKCS#12), `NEXTSU_KEYSTORE_PASS`,
dan opsional `NEXTSU_KEY_ALIAS`.

---

## Dokumentasi

* [Arsitektur](docs/architecture.md)
* [Protokol dan ABI](docs/protocol.md)
* [Model keamanan](docs/security.md)
* [Instalasi](docs/installation.md)
* [Building](docs/building.md)
* [Kompatibilitas](docs/compatibility.md)
* [Format modul](docs/modules.md)
* [Roadmap](docs/roadmap.md)

## Lisensi

NextSU dilisensikan di bawah **GNU General Public License v2.0** (GPL-2.0).
Lihat [LICENSE](LICENSE). File kernel memakai
`SPDX-License-Identifier: GPL-2.0-only`; header UAPI bersama memakai
`GPL-2.0 WITH Linux-syscall-note`.

NextSU adalah proyek clean-room independen dan tidak berafiliasi dengan atau
didukung oleh proyek KernelSU maupun penulisnya.
