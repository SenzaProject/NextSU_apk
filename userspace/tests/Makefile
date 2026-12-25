# SPDX-License-Identifier: GPL-2.0-only
# Host-side test suite for NextSU userspace and shared helpers.

CC ?= cc
CFLAGS ?= -O2 -g
WARN := -Wall -Wextra -Wshadow -Wformat=2
PYTHON ?= python3

BUILD := build
LIB := ../libnextsu/build/libnextsu.a
CLIENT_SRC := ../libnextsu/src/nextsu_client.c
CLIENT_INC := ../libnextsu/include/nextsu_client.h
UAPI_INC := ../../include/uapi/nextsu.h

all: $(BUILD)/test_nextsu_core $(BUILD)/test_nextsud_core

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/test_nextsu_core: test_nextsu_core.c ../../kernel/sha256.c ../../kernel/sha256.h $(LIB) $(UAPI_INC) | $(BUILD)
	$(CC) -std=gnu11 -DNEXTSU_HOST_TEST -I../libnextsu/include -I../../include/uapi -I../../kernel \
		$(CFLAGS) $(WARN) -o $@ test_nextsu_core.c ../../kernel/sha256.c $(LIB) \
		-Wl,--wrap=ioctl

$(BUILD)/test_nextsud_core: test_nextsud_core.c ../nextsud/src/util.c ../nextsud/src/module.c ../nextsud/src/zip.c ../nextsud/src/nextsud.h $(LIB) $(UAPI_INC) | $(BUILD)
	$(CC) -std=gnu11 -I../nextsud/src -I../libnextsu/include -I../../include/uapi \
		$(CFLAGS) $(WARN) -o $@ test_nextsud_core.c \
		../nextsud/src/util.c ../nextsud/src/module.c ../nextsud/src/zip.c \
		$(LIB) -lz

run: all
	PYTHON=$(PYTHON) sh ./run_tests.sh

clean:
	rm -rf $(BUILD)

.PHONY: all run clean
