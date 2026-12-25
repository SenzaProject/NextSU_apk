# SPDX-License-Identifier: GPL-2.0-only
# NextSU top-level convenience Makefile.

CC ?= cc
KDIR ?=
KOUT ?=
KO_OUT ?= ./nextsu.ko
ARCH ?= arm64
MANAGER_PACKAGE ?= com.nextsu.manager
CERT_SHA256 ?=

all: userspace

userspace:
	$(MAKE) -C userspace/libnextsu
	$(MAKE) -C userspace/nextsu
	$(MAKE) -C userspace/nextsud

test: userspace
	$(MAKE) -C userspace/tests run
	$(MAKE) -C patcher test
	sh loader/tests/test_loader.sh

# Build the freestanding boot loader init for Android arm64.
loader:
	sh scripts/build-loader.sh

# Build the host boot image patcher library and CLI.
patcher:
	$(MAKE) -C patcher all

# Build and sign the Android manager APK (requires SDK + NDK; see docs/building.md).
manager:
	sh scripts/build-manager.sh

# Cross-compile nextsu, nextsud and libnextsu for Android arm64 (requires NDK).
android-userspace:
	sh scripts/build-userspace-android.sh

# Build nextsu.ko for Android Common Kernel targets (ACK_TARGET=... for one,
# ACK_FETCH=1 to download missing branches, CERT_SHA256=<pin> to embed).
android-kernels:
	sh scripts/build-android-kernel.sh \
		$(if $(ACK_TARGET),--target "$(ACK_TARGET)") \
		$(if $(ACK_FETCH),--fetch) \
		$(if $(CERT_SHA256),--cert-sha256 "$(CERT_SHA256)") \
		$(if $(ACK_OUT),--out "$(ACK_OUT)") \
		$(if $(JOBS),--jobs "$(JOBS)")

# Build the kernel module against a prepared kernel tree:
#   make module KDIR=/path/to/android-kernel KOUT=/path/to/kbuild \
#       CERT_SHA256=<sha256>
module:
	@test -n "$(KDIR)" || (echo "Set KDIR=/path/to/prepared/kernel" >&2; exit 2)
	sh scripts/build-module.sh --kdir "$(KDIR)" \
		$(if $(KOUT),--kout "$(KOUT)") \
		$(if $(CERT_SHA256),--cert-sha256 "$(CERT_SHA256)") \
		$(if $(MANAGER_PACKAGE),--manager-package "$(MANAGER_PACKAGE)") \
		--out "$(KO_OUT)"

clean:
	$(MAKE) -C userspace/tests clean
	$(MAKE) -C userspace/nextsud clean
	$(MAKE) -C userspace/nextsu clean
	$(MAKE) -C userspace/libnextsu clean
	$(MAKE) -C patcher clean
	rm -rf manager/build userspace/nextsu/build-android \
		userspace/nextsud/build-android userspace/libnextsu/build-android \
		loader/build-android

# Optional external kernel module build against a prepared kernel tree.
# Kept for compatibility; scripts/build-module.sh adds config/pin support.
kernel:
	@test -n "$(KDIR)" || (echo "Set KDIR=/path/to/prepared/kernel" >&2; exit 2)
	$(MAKE) -C kernel KDIR=$(KDIR) ARCH=$(ARCH) CC=$(CC)

.PHONY: all userspace test loader patcher manager android-userspace android-kernels module clean kernel
