/* SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) 2026 Francis C Bullen - see LICENSE
 */
/* img.c - GEM .IMG reader for v_bit_image (PDF, PostScript and PCL) */
#include "img.h"
#include "heap.h"
#include "xstd.h"
#include "xos.h"
#include "gcache.h"
#include "xfix.h"

const u8 img_st16[16] = { 0, 2, 3, 6, 4, 7, 5, 8, 9, 10, 11, 14, 12, 15, 13, 1 };
const u8 img_st4[4] = { 0, 2, 3, 1 };

/* a print job comes first: the screen glyph cache gives memory back */
static void *i_alloc(s32 n, int clear)
{
    void *p = clear ? heap_calloc(n) : heap_alloc(n);
    while (!p && gc_shrink(n)) p = clear ? heap_calloc(n) : heap_alloc(n);
    return p;
}

static int rd(ImgRd *r)
{
    if (r->p >= r->n) {
        if (r->eof) return -1;
        r->n = xos_read(r->h, 512, r->buf);
        r->p = 0;
        if (r->n <= 0) { r->eof = 1; return -1; }
    }
    return r->buf[r->p++];
}

void img_close(ImgRd *r)
{
    if (!r) return;
    if (r->h >= 0) xos_close(r->h);
    if (r->line) heap_free(r->line);
    heap_free(r);
}

ImgRd *img_open(const char *fn)
{
    u8 hdr[16], tag[6];
    s32 i;
    int hi = 0, ximg = 0;
    ImgRd *r = (ImgRd *)i_alloc(sizeof(ImgRd), 1);
    if (!r) return NULL;
    r->h = xos_open(fn, 0);
    if (r->h < 0) { heap_free(r); return NULL; }
    for (i = 0; i < 16; i++) { int c = rd(r); hdr[i] = (u8)(c < 0 ? 0 : c); }
    r->plen = (hdr[2] << 8 | hdr[3]) * 2;
    r->planes = hdr[4] << 8 | hdr[5];
    r->patlen = hdr[6] << 8 | hdr[7];
    r->pw = hdr[8] << 8 | hdr[9];
    r->ph = hdr[10] << 8 | hdr[11];
    r->wd = hdr[12] << 8 | hdr[13];
    r->ht = hdr[14] << 8 | hdr[15];
    if (r->patlen < 1 || r->patlen > 64) r->patlen = 1;
    /* extended header: "XIMG", colour model 0 (RGB), then one red, green,
     * blue triplet (0-1000) per pixel value */
    for (i = 16; i < r->plen; i++) {
        int c = rd(r);
        if (c < 0) c = 0;
        if (i < 22) {
            tag[i - 16] = (u8)c;
            if (i == 21) ximg = tag[0] == 'X' && tag[1] == 'I' && tag[2] == 'M' && tag[3] == 'G'
                                && tag[4] == 0 && tag[5] == 0;
        } else if (ximg && i - 22 < 256 * 6) {
            if (!((i - 22) & 1)) hi = c;
            else {
                s32 v = (s32)(hi << 8 | c);
                if (v > 1000) v = 1000;
                r->pal[(i - 22) >> 1] = (u8)((v * 255 + 500) / 1000);
            }
        }
    }
    if (ximg && r->planes >= 2 && r->planes <= 8) {
        r->npal = (int)((r->plen - 22) / 6);
        if (r->npal > (1 << r->planes)) r->npal = 1 << r->planes;
        if (r->npal < 2) r->npal = 0;
    }
    if (r->wd <= 0 || r->ht <= 0 || r->planes < 1) { img_close(r); return NULL; }
    r->rb = (r->wd + 7) >> 3;
    r->line = (u8 *)i_alloc(r->rb * r->planes + (r->planes > 1 && r->planes <= 8 ? r->wd : 0), 0);
    if (!r->line) { img_close(r); return NULL; }
    r->ix = r->line + r->rb * r->planes;
    return r;
}

void img_blank(ImgRd *r)
{
    if (r->planes > 1 && r->planes <= 8) xmemset(r->ix, 0, r->wd);
    else xmemset(r->line, 0, r->rb);
}

int img_next(ImgRd *r)
{
    s32 rb = r->rb, x;
    int rep = 1, pl, c;
    xmemset(r->line, 0, rb * r->planes);
    for (pl = 0; pl < r->planes; pl++) {
        s32 pos = 0;
        u8 *L = r->line + pl * rb;
        while (pos < rb) {
            c = rd(r);
            if (c < 0) break;
            if (c == 0) {
                int cnt = rd(r), j;
                if (cnt == 0) { rd(r); rep = rd(r); if (rep < 1) rep = 1; continue; }
                for (j = 0; j < r->patlen; j++) r->pat[j] = (u8)rd(r);
                while (cnt-- > 0) for (j = 0; j < r->patlen && pos < rb; j++) L[pos++] = r->pat[j];
            } else if (c == 0x80) {
                int cnt = rd(r);
                while (cnt-- > 0) { int v = rd(r); if (pos < rb) L[pos++] = (u8)v; }
            } else {
                int cnt = c & 0x7f;
                u8 v = (c & 0x80) ? 0xff : 0;
                while (cnt-- > 0 && pos < rb) L[pos++] = v;
            }
        }
    }
    if (r->planes > 1 && r->planes <= 8) {
        for (x = 0; x < r->wd; x++) {
            int v = 0;
            for (pl = 0; pl < r->planes; pl++)
                v |= ((r->line[pl * rb + (x >> 3)] >> (7 - (x & 7))) & 1) << pl;
            if (!r->npal) {
                if (r->planes == 2) v = img_st4[v & 3];
                else if (v < 16) v = img_st16[v];
                else if (v == 255) v = 1;
            }
            r->ix[x] = (u8)v;
        }
    } else {
        /* more than 8 planes: no colour table, any set bit prints */
        for (pl = 1; pl < r->planes; pl++)
            for (x = 0; x < rb; x++) r->line[x] |= r->line[pl * rb + x];
    }
    return rep;
}

void img_place(const ImgRd *r, const s16 *ptsin, const s16 *intin,
               s32 *px, s32 *py, s32 *pw, s32 *ph)
{
    s32 x0 = XG_MIN(ptsin[0], ptsin[2]), x1 = XG_MAX(ptsin[0], ptsin[2]);
    s32 y0 = XG_MIN(ptsin[1], ptsin[3]), y1 = XG_MAX(ptsin[1], ptsin[3]);
    s32 dw = x1 - x0 + 1, dh = y1 - y0 + 1;
    if (intin[0]) {         /* keep aspect ratio */
        s32 pw0 = r->pw > 0 ? r->pw : 1, ph0 = r->ph > 0 ? r->ph : 1;
        s32 iw = r->wd * pw0, ih = r->ht * ph0;
        if ((s32)muldiv(dw, ih, iw) <= dh) { s32 nh = muldiv(dw, ih, iw);
            y0 += (intin[4] == 1) ? (dh - nh) / 2 : (intin[4] == 2) ? dh - nh : 0; dh = nh; }
        else { s32 nw = muldiv(dh, iw, ih);
            x0 += (intin[3] == 1) ? (dw - nw) / 2 : (intin[3] == 2) ? dw - nw : 0; dw = nw; }
    }
    *px = x0; *py = y0; *pw = dw; *ph = dh;
}
