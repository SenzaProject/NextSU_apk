# SPDX-License-Identifier: GPL-2.0-only
# nextsu - userspace CLI and su compatibility binary.

CC ?= cc
CFLAGS ?= -O2 -g
WARN := -Wall -Wextra -Wshadow -Wformat=2
CPPFLAGS += -Isrc -I../libnextsu/include -I../../include/uapi
CFLAGS += $(WARN) -std=gnu11
LDFLAGS ?=

BUILD ?= build
LIB_BUILD ?= build
SRCS := src/main.c src/cli_mode.c src/su_mode.c src/daemon_ipc.c
OBJS := $(patsubst src/%.c,$(BUILD)/%.o,$(SRCS))
LIB := ../libnextsu/$(LIB_BUILD)/libnextsu.a
BIN := $(BUILD)/nextsu

all: $(BIN)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.c src/cli.h ../libnextsu/include/nextsu_client.h ../../include/uapi/nextsu.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

$(BIN): $(OBJS) $(LIB)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LIB) $(LDFLAGS)

$(LIB):
	$(MAKE) -C ../libnextsu BUILD=$(LIB_BUILD)

clean:
	rm -rf $(BUILD)

.PHONY: all clean
