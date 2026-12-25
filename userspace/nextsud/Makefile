# SPDX-License-Identifier: GPL-2.0-only
# nextsud - NextSU userspace daemon and boot-stage runner.

CC ?= cc
CFLAGS ?= -O2 -g
WARN := -Wall -Wextra -Wshadow -Wformat=2
CPPFLAGS += -Isrc -I../libnextsu/include -I../../include/uapi
CFLAGS += $(WARN) -std=gnu11
LDFLAGS ?=
LDLIBS ?= -lz

BUILD ?= build
LIB_BUILD ?= build
SRCS := src/main.c src/server.c src/module.c src/zip.c src/util.c
OBJS := $(patsubst src/%.c,$(BUILD)/%.o,$(SRCS))
LIB := ../libnextsu/$(LIB_BUILD)/libnextsu.a
BIN := $(BUILD)/nextsud

all: $(BIN)

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.c src/nextsud.h ../libnextsu/include/nextsu_client.h ../../include/uapi/nextsu.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ $<

$(BIN): $(OBJS) $(LIB)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LIB) $(LDLIBS) $(LDFLAGS)

$(LIB):
	$(MAKE) -C ../libnextsu BUILD=$(LIB_BUILD)

clean:
	rm -rf $(BUILD)

.PHONY: all clean
