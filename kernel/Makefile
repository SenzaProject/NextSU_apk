# SPDX-License-Identifier: GPL-2.0-only
# Development wrapper for building NextSU as an external kernel module.
#
#   make                          # build for KDIR (default: host /lib/modules)
#   make KDIR=~/android-kernel    # build against a prepared arm64 kernel tree
#   make CROSS_COMPILE=aarch64-linux-gnu- ARCH=arm64 ...
#
# For production Android kernels build NextSU in-tree; see docs/building.md.

ifneq ($(KERNELRELEASE),)
obj-$(CONFIG_NEXTSU) += nextsu.o
nextsu-y := nextsu_main.o memory.o klog.o allowlist.o manager.o supercall.o \
	    creds.o syscall_hook.o sha256.o
ifneq ($(wildcard $(src)/nextsu_build_config.h),)
ccflags-y += -include $(src)/nextsu_build_config.h
endif
ccflags-y += -I$(src)/../include -I$(src)
else

KDIR ?= /lib/modules/$(shell uname -r)/build
ARCH ?= arm64
CROSS_COMPILE ?= aarch64-linux-gnu-

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) clean

.PHONY: all clean
endif
