# NextSU

**NextSU** adalah *root manager* arm64 untuk kernel Android **5.10 hingga
6.18**, ditulis ulang dari nol (*clean-room*) dan terinspirasi oleh model
manajer berbasis kernel `su` seperti KernelSU. Proyek ini bukan fork
KernelSU dan tidak berbagi kode sumber dengannya.

[English](README.md) | **Bahasa Indonesia**

[![CI](https://github.com/SenzaProject/NextSU_apk/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/SenzaProject/NextSU_apk/actions/workflows/ci.yml)
· [github.com/SenzaProject/NextSU_apk](https://github.com/SenzaProject/NextSU_apk)

> **Status: v0.1.0, eksperimental.** Modul kernel, userspace, boot loader,
> boot-image patcher, aplikasi manajer, dan test suite dapat dibangun serta
> lulus uji host. Layar **Install** manajer dapat mendeteksi KMI dan menambal
> `boot.img`/`init_boot.img` ke `Download/NextSU` di perangkat, tetapi belum
> ada validasi boot atau flashing di perangkat fisik. Pengujian di perangkat
> dan pencadangan menjadi tanggung jawab Anda (lihat
> [docs/installation.md](docs/installation.md)).

---

## Fitur utama

| Lapisan | Komponen | Fungsi |
| --- | --- | --- |
| Kernel | `nextsu.ko` (atau in-tree) | Supercall fd, allowlist app ID, autentikasi manajer dengan pin sertifikat, redirect `su`, log audit di kernel |
| Boot loader | `nextsu-init` (aset APK, ramdisk `/init`) | ELF AArch64 statis freestanding: memuat `/nextsu/nextsu.ko` dengan `finit_module()` saat boot, menulis status, lalu `execve` `/init.nextsu.orig` yang dipertahankan |
| Boot image patcher | `patcher/`, layar **Install** manajer, CLI `nextsu-boot-patch` | Mendeteksi KMI, menyuntikkan loader + modul ke ramdisk `boot.img`/`init_boot.img`, repack; CLI host dan pustaka JNI |
| Library | `libnextsu` | Pembungkus `prctl` dan ioctl supercall |
| CLI / `su` | `nextsu` | `info`, `status`, `allow`, `log`, `module`, dan mode kompatibilitas `su` |
| Daemon | `nextsud` | Socket kontrol khusus root, instalasi ZIP modul yang aman, enable/disable/remove, penjalan skrip boot |
| Aplikasi manajer | `NextSU Manager` (`com.nextsu.manager`) | UI status kernel, editor allowlist, penampil log audit, dan pemasang boot image di perangkat |
| Tooling | `tools/`, `scripts/` | Ekstraktor pin sertifikat APK, builder APK, modul kernel, loader, dan userspace Android |
| Pengujian | `userspace/tests/`, `patcher/tests/`, `loader/tests/` | Uji SHA-256, `libnextsu`, `nextsud`, hardening ZIP, CLI/protokol daemon, penambalan boot image, dan rantai boot loader |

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
* Jika Anda mem-flash boot image hasil tambalan, `/init` di ramdisk menjadi
  loader NextSU: ia memuat `/nextsu/nextsu.ko` dengan `finit_module()`
  (best-effort), menulis `/nextsu/loader.status` / `/dev/kmsg`, lalu selalu
  menjalankan `/init.nextsu.orig` agar Android tetap boot.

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
loader/                       Boot loader init arm64 freestanding + uji host
patcher/                      Pustaka boot image patcher clean-room, CLI, uji host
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
patcher tests: all passed
patcher CLI tests: all passed
loader host tests: all passed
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

Build APK juga mengompilasi boot image patcher ke pustaka JNI, membangun
loader init arm64 dengan NDK, dan mengemas `assets/loader/nextsu-init` serta
file `nextsu-<target>.ko` yang ditemukan di `NEXTSU_MODULE_DIR` (default
`dist/kernels/`). Modul yang hilang dilewati dengan peringatan; APK rilis CI
mengemas kesembilannya. Untuk build ulang lokal dengan semua target modul:

```sh
NEXTSU_MODULE_DIR=$PWD/dist/kernels ./scripts/build-manager.sh
```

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

### Membangun boot loader dan boot-image patcher

```sh
make loader                     # loader/build-android/nextsu-init (butuh NDK)
make patcher                    # patcher/build/libnextsu_patch.a + nextsu-boot-patch
make -C patcher test            # uji host patcher (juga dijalankan make test)
```

Menambal boot image dari host (pustaka yang sama dengan layar Install APK):

```sh
./patcher/build/nextsu-boot-patch targets
./patcher/build/nextsu-boot-patch inspect boot.img
./patcher/build/nextsu-boot-patch patch \
  --loader loader/build-android/nextsu-init \
  --module dist/kernels/nextsu-android16-6.12.ko \
  --target android16-6.12 boot.img boot-nextsu.img
```

Input yang didukung: header boot Android v0–v4 dan `init_boot.img`, dengan
ramdisk gzip, LZ4 legacy, atau cpio newc/crc tak terkompresi. Patcher
memvalidasi format ELF loader/modul, memeriksa kecocokan seri target,
mempertahankan init asli sebagai `/init.nextsu.orig`, memasang
`/nextsu/nextsu.ko`, menghapus tanda tangan boot v4 dengan peringatan, dan
menolak penulisan ke file input yang sama. Lihat
[docs/building.md](docs/building.md#build-the-boot-image-patcher).

### Cross-compile userspace untuk Android arm64

```sh
export ANDROID_NDK_HOME=/path/to/android-ndk
./scripts/build-userspace-android.sh
# userspace/nextsu/build-android/nextsu
# userspace/nextsud/build-android/nextsud
# userspace/libnextsu/build-android/libnextsu.a
```

### Yang perlu dilakukan di perangkat

Ada dua cara memasang sisi kernel ke perangkat:

* **Kernel in-tree** — integrasikan modul ke build kernel dengan pin sertifikat
  yang cocok dengan APK, lalu flash boot image dengan prosedur instalasi kernel
  perangkat Anda. Jalur ini tidak memerlukan loader atau penambalan lewat
  layar Install.
* **Modul eksternal + ramdisk tertambal** — bangun `nextsu.ko` dengan pin
  Anda, build ulang APK dengan modul dikemas (`NEXTSU_MODULE_DIR=dist/kernels`),
  pasang APK dan salin `nextsu`/`nextsud`. Buka kartu **Install**, pilih
  `boot.img` stok (Android 12 ke bawah) atau `init_boot.img` (split boot
  Android 13+), periksa KMI/modul yang terdeteksi, lalu tambal. Hasilnya
  disimpan ke `Download/NextSU/`; flash secara manual dengan fastboot/recovery.
  Loader di `/init` memuat `/nextsu/nextsu.ko` secara best-effort lalu
  menjalankan init asli. Cadangkan image stok; AVB mungkin perlu ditandatangani
  ulang atau verifikasi dinonaktifkan, dan kernel GKI stok dapat menolak modul
  tanpa tanda tangan (periksa `/nextsu/loader.status` atau
  `dmesg | grep nextsu-loader`).

NextSU mengharapkan file userspace berikut di perangkat:

* `/data/adb/nextsu/bin/nextsu`
* `/data/adb/nextsu/bin/nextsud`
* `nextsu` dapat dieksekusi manajer/pemanggil `su` (biasanya mode `0755`)
* `nextsud` khusus root, dijalankan oleh service init Anda (loader tidak
  menjalankan daemon atau skrip modul)

Aplikasi manajer membuka supercall, menampilkan status, mengubah allowlist,
dan dapat menambal boot image. Manajemen modul tetap khusus root lewat
`nextsu module` / `nextsud`. CLI host `nextsu-boot-patch` juga dapat dipakai
offline (lihat di atas).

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
* **Pemasang boot image**: pilih `boot.img`/`init_boot.img` lewat pemilih file
  sistem, periksa detail header/ramdisk dan KMI yang terdeteksi otomatis,
  opsional pilih target KMI lain, tambal dengan loader dan modul bawaan, lalu
  simpan hasil ke `Download/NextSU/`. Aplikasi tidak pernah melakukan flash.
* **Dialog penyiapan**: menampilkan SHA-256 sertifikat penanda pertama APK agar
  bisa disalin ke konfigurasi build kernel.

Satu-satunya izin Android adalah `WRITE_EXTERNAL_STORAGE` dengan
`maxSdkVersion=28`, dipakai di Android 9 untuk menyimpan image tertambal;
Android 10+ memakai MediaStore tanpa izin. Aplikasi tidak memiliki akses
jaringan. Semua panggilan kernel dan patcher berjalan di executor latar
belakang melalui JNI.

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
* **Penambalan boot image**: header boot Android v0–v4 dan `init_boot.img`
  dengan ramdisk gzip, LZ4 legacy, atau cpio newc/crc tak terkompresi; loader
  arm64 statis dan modul relokatable. Image `vendor_boot`/recovery dan ramdisk
  zstd tidak didukung, dan aplikasi tidak melakukan flash atau menandatangani
  ulang AVB.
* **Belum diimplementasikan**: injeksi policy/transisi domain SELinux,
  penonaktifan seccomp, profil per aplikasi, dukungan x86_64/riscv, mount overlay
  modul, manajemen modul dari aplikasi, serta flash otomatis atau penandatanganan
  AVB.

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
  environment `su`;
* uji boot-image patcher: SHA-1, round-trip ramdisk gzip/LZ4 legacy/tak
  terkompresi dan penolakan input rusak, penanganan cpio newc/crc, header boot
  v0–v4 termasuk DTBO/DTB/SHA-1/tanda tangan v4, deteksi KMI (kernel biasa dan
  terkompresi, hint init_boot), jalur error ELF/target/in-place, serta uji
  penambalan CLI end-to-end sintetis;
* uji host loader (build x86_64 dengan override path): status pemuatan modul,
  fallback modul hilang/ditolak, rantai init dengan argv/envp terjaga.

Perubahan kernel diverifikasi dengan kompilasi silang modul terhadap semua
branch ACK di `scripts/android-kernel-targets.txt`; pengujian di perangkat
tetap diperlukan untuk setiap target.

---

## CI dan rilis otomatis

`.github/workflows/ci.yml` berjalan pada setiap push ke `main`/`master`,
pull request, dan dispatch manual:

1. **Uji host** — `make test` di Ubuntu, mencakup userspace, patcher, dan
   loader.
2. **Penyiapan tanda tangan** — memilih keystore rilis dari secrets
   repositori, atau membuat keystore pengembangan sementara untuk run tersebut,
   lalu mengekspor SHA-256 sertifikatnya sebagai pin run.
3. **Build Android** — membangun `nextsu`, `nextsud`, dan `libnextsu.a` arm64.
4. **Matriks kernel** — satu job per target ACK membangun
   `nextsu-<target>.ko` dengan pin sertifikat run tersebut dan memverifikasi
   string paket/pin yang tertanam.
5. **APK manajer** — membangun APK dengan modul yang diunduh dikemas sebagai
   aset (plus loader), lalu memverifikasi pin sertifikat, aset loader, dan
   setiap modul yang dikemas byte-per-byte.
6. **Rilis rolling otomatis** — setiap push ke `main`/`master` yang lulus
   semua job otomatis memperbarui prerelease `latest` berisi APK,
   `manager-cert.sha256`, biner arm64, kesembilan modul kernel, dan
   `SHA256SUMS`.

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
