PRNCAP.PRG - printer output to files
====================================

Put PRNCAP.PRG in the AUTO folder (plain TOS 1.02 or later, not with
MiNT, MultiTOS or MagiC) and restart. Whatever programs send to the
printer then goes into files instead:

    C:\PRNCAP\PRN00001.RAW, PRN00002.RAW, ...

one file a print job (a new file after GAP seconds of quiet). It catches
Bconout(0), Cprnout, Fwrite to PRN:, GDOS printer drivers, and the
desktop's screen dump (Alt-Help). The printer always looks ready, so
nothing waits for one that isn't connected. Programs that drive the
port's hardware themselves aren't caught.

The files hold the bytes exactly as sent: Epson ESC/P, HP PCL or
whatever the program's printer driver speaks.

Settings (optional), in \AUTO\PRNCAP.INF or \PRNCAP.INF on the boot drive:

    FOLDER=C:\PRNCAP\
    BUFFER=512        KB held in memory until written
    GAP=5             seconds of quiet that end a print job
    PASS=0            1: send it to the real printer as well

The data is written to disk when a program next calls GEMDOS or the
AES/VDI (never from inside the BIOS or an interrupt), usually within a
second; a screen dump appears once you use the desktop again. If the
buffer fills first, what didn't fit is noted in C:\PRNCAP\PRNCAP.LOG.

GPL-2.0, Copyright (c) 2026 Francis C Bullen (part of XGDOS).
