# SPDX-License-Identifier: GPL-2.0-only
# Host build for the clean-room boot image patcher library and CLI.

CC ?= cc
CFLAGS ?= -O2 -g
WARN := -Wall -Wextra -Wshadow -Wformat=2
BUILD := build

LIB_SRCS := sha1.c lz4.c ramdisk.c bootimg.c kmi.c patch.c
LIB_OBJS := $(addprefix $(BUILD)/,$(LIB_SRCS:.c=.o))

all: $(BUILD)/libnextsu_patch.a $(BUILD)/nextsu-boot-patch

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: %.c sha1.h lz4.h ramdisk.h bootimg.h kmi.h patch.h | $(BUILD)
	$(CC) -std=gnu11 -I. $(CFLAGS) $(WARN) -c $< -o $@

$(BUILD)/libnextsu_patch.a: $(LIB_OBJS)
	$(AR) rcs $@ $(LIB_OBJS)

$(BUILD)/nextsu-boot-patch: nextsu_boot_patch.c $(BUILD)/libnextsu_patch.a | $(BUILD)
	$(CC) -std=gnu11 -I. $(CFLAGS) $(WARN) -o $@ nextsu_boot_patch.c \
		$(BUILD)/libnextsu_patch.a -lz

$(BUILD)/test_patcher: tests/test_patcher.c $(BUILD)/libnextsu_patch.a | $(BUILD)
	$(CC) -std=gnu11 -I. $(CFLAGS) $(WARN) -o $@ tests/test_patcher.c \
		$(BUILD)/libnextsu_patch.a -lz

test: $(BUILD)/test_patcher $(BUILD)/nextsu-boot-patch
	sh tests/run_tests.sh

clean:
	rm -rf $(BUILD)

.PHONY: all test clean
