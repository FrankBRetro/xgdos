/* SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) 2026 Francis C Bullen - see LICENSE
 */
/* img.h - GEM .IMG reader for v_bit_image, shared by the printer devices */
#ifndef IMG_H
#define IMG_H
#include "vdi.h"

typedef struct ImgRd {
    s32 h; u8 buf[512]; s32 n, p; int eof;
    s32 wd, ht, planes, rb, plen, patlen, pw, ph;
    int npal; u8 pal[256 * 3];  /* XIMG palette, 0-255 per component */
    u8 *line;                   /* the planes of a scanline, rb bytes each */
    u8 *ix;                     /* 2-8 planes: one colour index per pixel */
    u8 pat[64];
} ImgRd;

/* the file's header; NULL if it can't be read or isn't an image */
ImgRd *img_open(const char *fn);
/* decode the next scanline and return how many rows it stands for.
 * 2-8 planes: ix[] holds the pixel values (the XIMG palette's indexes,
 * or else VDI colour indexes); otherwise line[] holds one plane where
 * any set bit prints. After the end of the data (eof) the rest of the
 * image is background: img_blank() clears the row. */
int  img_next(ImgRd *r);
void img_blank(ImgRd *r);
void img_close(ImgRd *r);
/* where v_bit_image puts it: x, y, width and height in device pixels */
void img_place(const ImgRd *r, const s16 *ptsin, const s16 *intin,
               s32 *x, s32 *y, s32 *w, s32 *h);

/* ST pixel values to VDI colour indexes */
extern const u8 img_st16[16], img_st4[4];

#endif
