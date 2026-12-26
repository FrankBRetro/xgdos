/* SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) 2026 Francis C Bullen - see LICENSE
 */
/* fine.c - text for SpriNTtoMac, finer than the pixels of the screen (XG_FINE)
 *
 * There the windows are layers that the Mac keeps, and it can show letters with the
 * pixels of its own display.  So XGDOS lays text out as always, for the pixels that
 * programs know, and then draws each letter with two rows and six columns of samples
 * for each of them.  The Mac makes of these what its display can show, and puts the
 * mean into the pixel, which is what a program finds there. */
#include "vdi.h"
#include "xstd.h"

#ifdef XG_FINE

#define MV_FINE 43

static s32 feature;                 /* the native feature SPRINTTOMAC, 0: not there */

s32 fine_nfid(const char *name);
s32 fine_nf(s32 what, ...);
__asm__(
    ".text\n"
    "_fine_nfid:\n"
    "       .word   0x7300\n"
    "       rts\n"
    "_fine_nf:\n"
    "       .word   0x7301\n"
    "       rts\n"
);

void fine_init(void)
{
    const u32 *p = *(const u32 *const *)0x5a0L;
    for (; p && p[0]; p += 2)
        if (p[0] == 0x5F5F4E46UL)               /* '__NF' */
            feature = fine_nfid("SPRINTTOMAC");
}

int fine_there(Wk *w)
{
    return feature && w->ncol >= 256;
}

typedef struct {
    u32 screen;
    s16 x, y, w, h, stride, flags;
    u32 fg, bg;
    const u8 *cov;
} FineOp;

int fine_put(const u8 *cov, int stride, int x, int y, int bw, int bh, int opaque, u32 fg, u32 bg)
{
    FineOp op;
    op.screen = *(const volatile u32 *)0x44eL;  /* of the running program */
    op.x = (s16)x; op.y = (s16)y; op.w = (s16)bw; op.h = (s16)bh;
    op.stride = (s16)stride;
    op.flags = (s16)(opaque ? 1 : 0);
    op.fg = fg; op.bg = bg;
    op.cov = cov;
    return fine_nf(feature + MV_FINE, &op) != 0;
}

#endif
