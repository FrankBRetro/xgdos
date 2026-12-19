# PRNCAP.PRG - printer output to files (AUTO folder, plain TOS)
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Francis C Bullen - see LICENSE

CROSS  ?= m68k-atari-mint-
CC      = $(CROSS)gcc
STRIP   = $(CROSS)strip
CFLAGS  = -m68000 -O2 -fomit-frame-pointer -ffreestanding -fno-builtin \
          -fno-tree-loop-distribute-patterns -Wall
LDFLAGS = -m68000 -nostdlib -nostartfiles

all: PRNCAP.PRG

# hooks.o first: it has the start
PRNCAP.PRG: build/hooks.o build/prncap.o
	$(CC) $(LDFLAGS) -o $@ $^ -lgcc
	$(STRIP) $@

build/%.o: %.c | build
	$(CC) $(CFLAGS) -c -o $@ $<

build/%.o: %.S | build
	$(CC) $(CFLAGS) -c -o $@ $<

build:
	mkdir -p build

clean:
	rm -rf build PRNCAP.PRG

.PHONY: all clean
