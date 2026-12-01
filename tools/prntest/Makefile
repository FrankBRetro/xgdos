# PRNTEST.PRG - printer test page for any GDOS
# SPDX-License-Identifier: GPL-2.0-or-later
# Needs the MiNT cross toolchain with mintlib and gemlib (unlike XGDOS itself).
CROSS ?= m68k-atari-mint-
PRNTEST.PRG: prntest.c
	$(CROSS)gcc -O2 -Wall -o $@ prntest.c -lgem -lm
	-$(CROSS)strip $@
clean:
	rm -f PRNTEST.PRG
.PHONY: clean
