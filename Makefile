# XGDOS - re-entrant Speedo GDOS replacement for Atari ST/STE/TT/Falcon
# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Francis C Bullen - see LICENSE
# Build with the MiNT cross toolchain (works with GNU make 3.81):
#   make            -> XGDOS.PRG, XGDOSLOG.PRG (logs to C:\XGDOS.LOG), XGDOSCFG.PRG,
#                      XGDOSHI.PRG (smoothed text on 256/true colour screens)
#   make CROSS=m68k-atari-mintelf-     for the newer ELF based toolchain
#   make host-test  -> renders test output on the build machine
#
# Do not add -mshort: XGDOS assumes 32 bit int.

CROSS   ?= m68k-atari-mint-
CC       = $(CROSS)gcc
STRIP    = $(CROSS)strip
PRGFLAGS = $(CROSS)flags
# XGDOS stays resident and every program calls into it, so under MiNT with
# memory protection (68030) its memory must be global. Without the flags
# tool, set the bits in the program header (byte 25) directly.
SETGLOBAL = perl -e 'open(F,"+<",$$ARGV[0]) or die; binmode F; seek F,25,0; read F,$$b,1; seek F,25,0; print F chr((ord($$b) & ~0x30) | 0x10); close F'

CPU     ?= -m68000
CFLAGS   = $(CPU) -O2 -fomit-frame-pointer -ffreestanding -fno-builtin \
           -fno-tree-loop-distribute-patterns -fno-strict-aliasing \
           -Wall -Wno-misleading-indentation
ASFLAGS  = $(CPU)
LDFLAGS  = $(CPU) -nostdlib -nostartfiles
LIBS     = -lgcc

CORE = xfix sintab charmap spd raster xstd heap config fontmgr gcache \
       text vdi pdf fnt drv lock xos_tos main soft mem meta sysfont
CFG  = gem xgdoscfg
SHARED_FOR_CFG = spd config xstd xos_tos xfix sintab

OBJ     = build/crt0.o build/atari.o build/traps.o $(addprefix build/,$(addsuffix .o,$(CORE)))
HIOBJ   = build/hi/crt0.o build/hi/atari.o build/hi/traps.o $(addprefix build/hi/,$(addsuffix .o,$(CORE)))
MACOBJ  = $(patsubst build/hi/%,build/mac/%,$(HIOBJ)) build/mac/fine.o
LOGOBJ  = build/crt0.o build/atari.o build/traps.o $(addprefix build/log/,$(addsuffix .o,$(CORE)))
CFGOBJ  = build/crt0app.o build/traps.o $(addprefix build/cfg/,$(addsuffix .o,$(CFG))) \
          $(addprefix build/,$(addsuffix .o,$(SHARED_FOR_CFG)))

all: XGDOS.PRG XGDOSLOG.PRG XGDOSCFG.PRG XGDOSHI.PRG XGDOSMAC.PRG prncap

# prncap/PRNCAP.PRG: printer output to files, to see what old programs send
prncap:
	$(MAKE) -C prncap CROSS=$(CROSS)

XGDOS.PRG: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $(OBJ) $(LIBS)
	-$(STRIP) $@
	$(PRGFLAGS) --mglobal $@ 2>/dev/null || $(SETGLOBAL) $@

# the high end build: smoothed (anti-aliased) screen text. 68000 code:
# built for the 68020 it misdrew text under MagicOnLinux
HICPU = -m68000
XGDOSHI.PRG: $(HIOBJ)
	$(CC) $(HICPU) -nostdlib -nostartfiles -o $@ $(HIOBJ) $(LIBS)
	-$(STRIP) $@
	$(PRGFLAGS) --mglobal $@ 2>/dev/null || $(SETGLOBAL) $@

# for SpriNTtoMac (the Atari in a window of the Mac): text with the resolution of
# the Mac's display, src/fine.c. Elsewhere it does what XGDOSHI.PRG does
XGDOSMAC.PRG: $(MACOBJ)
	$(CC) $(HICPU) -nostdlib -nostartfiles -o $@ $(MACOBJ) $(LIBS)
	-$(STRIP) $@
	$(PRGFLAGS) --mglobal $@ 2>/dev/null || $(SETGLOBAL) $@

XGDOSLOG.PRG: $(LOGOBJ)
	$(CC) $(LDFLAGS) -o $@ $(LOGOBJ) $(LIBS)
	$(PRGFLAGS) --mglobal $@ 2>/dev/null || $(SETGLOBAL) $@

XGDOSCFG.PRG: $(CFGOBJ)
	$(CC) $(LDFLAGS) -o $@ $(CFGOBJ) $(LIBS)
	-$(STRIP) $@

build/%.o: src/%.c src/*.h
	@mkdir -p build
	$(CC) $(CFLAGS) -c $< -o $@

build/log/%.o: src/%.c src/*.h
	@mkdir -p build/log
	$(CC) $(CFLAGS) -DXG_LOG -c $< -o $@

build/hi/%.o: src/%.c src/*.h
	@mkdir -p build/hi
	$(CC) $(filter-out $(CPU),$(CFLAGS)) $(HICPU) -DXG_SMOOTH -c $< -o $@

build/mac/%.o: src/%.c src/*.h
	@mkdir -p build/mac
	$(CC) $(filter-out $(CPU),$(CFLAGS)) $(HICPU) -DXG_SMOOTH -DXG_FINE -c $< -o $@

build/mac/%.o: src/%.S
	@mkdir -p build/mac
	$(CC) $(HICPU) -DXG_FINE -c $< -o $@

build/hi/%.o: src/%.S
	@mkdir -p build/hi
	$(CC) $(HICPU) -c $< -o $@

build/cfg/%.o: cfg/%.c cfg/*.h src/*.h
	@mkdir -p build/cfg
	$(CC) $(CFLAGS) -c $< -o $@

build/%.o: src/%.S
	@mkdir -p build
	$(CC) $(ASFLAGS) -c $< -o $@

build/crt0app.o: cfg/crt0app.S
	@mkdir -p build
	$(CC) $(ASFLAGS) -c $< -o $@

# ---- tests on the build machine (needs a native cc; uses the attached
#      free Bitstream Charter fonts from GEMSYS, copied to host/hostfs/C/FONTS) ----
HOSTSRC = $(addprefix src/,$(addsuffix .c,xfix sintab charmap spd raster xstd heap config fontmgr gcache text vdi pdf soft mem meta sysfont))
host-test:
	cp GEMSYS/FONT0648.SPD GEMSYS/FONT0709.SPD host/hostfs/C/FONTS/
	cc -O1 -DXG_HOST -w -o host/test_vdi host/test_vdi.c host/xos_host.c host/hostvdi.c $(HOSTSRC)
	cd host && ./test_vdi
	cc -O1 -DXG_HOST -w -o host/test_dev host/test_dev.c host/xos_host.c host/hostvdi.c $(HOSTSRC)
	cd host && ./test_dev

clean:
	rm -rf build XGDOS.PRG XGDOSLOG.PRG XGDOSCFG.PRG XGDOSHI.PRG XGDOSMAC.PRG host/test_vdi host/test_dev
	$(MAKE) -C prncap clean

.PHONY: all clean host-test prncap
