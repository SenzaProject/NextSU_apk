# SPDX-License-Identifier: GPL-2.0-only
# libnextsu - userspace client library for the NextSU kernel interface.

CC ?= cc
AR ?= ar
CFLAGS ?= -O2 -g
WARN := -Wall -Wextra -Wshadow -Wformat=2
CPPFLAGS += -Iinclude -I../../include/uapi
CFLAGS += $(WARN) -fPIC -std=gnu11
LDFLAGS ?=

BUILD ?= build
OBJ := $(BUILD)/nextsu_client.o
LIB := $(BUILD)/libnextsu.a
SOLIB := $(BUILD)/libnextsu.so

all: $(LIB) $(SOLIB)

$(BUILD):
	mkdir -p $(BUILD)

$(OBJ): src/nextsu_client.c include/nextsu_client.h ../../include/uapi/nextsu.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c -o $@ src/nextsu_client.c

$(LIB): $(OBJ)
	$(AR) rcs $@ $^

$(SOLIB): src/nextsu_client.c include/nextsu_client.h ../../include/uapi/nextsu.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(CFLAGS) -shared -o $@ src/nextsu_client.c $(LDFLAGS)

clean:
	rm -rf $(BUILD)

.PHONY: all clean
