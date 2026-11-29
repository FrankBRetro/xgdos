/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (c) 2026 the XGDOS contributors - see LICENSE
 */
/* pcl.c - VDI printer device writing PCL 5 files for LaserJet printers
 *
 * PRINTER = PCL: every v_opnwk on a printer device (21-30) prints to
 * PDFPATH\PRNnnnn.PCL. The page is drawn into a one plane bitmap by the
 * software renderer (soft.c), Speedo text included, at the PCL resolution
 * nearest PDFDPI at or below it (600, 300, 150, 100 or 75 dpi; halved
 * while the program's memory cannot hold the page). Each page is sent as
 * TIFF (mode 2) compressed raster rows, blank rows skipped. The system
 * font prints in the printer's own Courier, as on the PDF device.
 */
#include "soft.h"
#include "text.h"
#include "heap.h"
#include "xstd.h"
#include "xos.h"

#define CONTRL pb->contrl
#define INTIN  pb->intin
#define PTSIN  pb->ptsin
#define INTOUT pb->intout
#define PTSOUT pb->ptsout

#define WBUF 8192

typedef struct PclDev {
    SoftDev sd;
    s32 dpi;
    int lx;                 /* pixels left of the PCL logical page */
    char path[XG_PATHLEN];
    u8  *wbuf; s32 wn;
    s16 created, err, dirty, updated, pages;
    char *txt; s32 tlen, tcap;      /* printer font text of this page */
    u8  *row;               /* one shifted row, then its compressed form */
} PclDev;

/* The device's buffers are the program's memory, like the page: the XGDOS
 * heap holds the fonts and the glyph cache, and the renderer needs what is
 * left of it for paths (a wide outline takes several KB in one piece). */
static void *p_alloc(s32 n) { return xos_alloc(n); }

/* ---------------- file output ---------------- */

static void wflush(PclDev *d)
{
    s32 h;
    if (!d->wn || d->err) { d->wn = 0; return; }
    if (!d->created) {
        prn_make_path(d->path, ".PCL");
        h = xos_create(d->path);
        if (h >= 0) { d->created = 1; XLOG("printing to "); XLOG(d->path); XLOG("\r\n"); }
    } else {
        h = xos_open(d->path, 1);
        if (h >= 0) xos_seek(h, 0, 2);
    }
    if (h < 0) { d->err = 1; d->wn = 0; return; }
    if (xos_write(h, d->wn, d->wbuf) != d->wn) d->err = 1;
    xos_close(h);
    d->wn = 0;
}

static void wbytes(PclDev *d, const void *p, s32 n)
{
    const u8 *s = (const u8 *)p;
    while (n > 0) {
        s32 k = WBUF - d->wn;
        if (k > n) k = n;
        xmemcpy(d->wbuf + d->wn, s, k);
        d->wn += k; s += k; n -= k;
        if (d->wn == WBUF) wflush(d);
    }
}

/* ESC <s> <number> <c>: a PCL command with one value */
static void cmd(PclDev *d, const char *s, s32 v, char c)
{
    char b[24];
    int n = 0;
    b[n++] = 27;
    while (*s) b[n++] = *s++;
    n += xitoa(b + n, v);
    b[n++] = c;
    wbytes(d, b, n);
}

/* text commands go into a buffer and out after the page's raster */
static void tput(PclDev *d, const char *s, s32 n)
{
    if (d->tlen + n > d->tcap) {
        s32 nc = d->tcap ? d->tcap * 2 : 1024;
        char *q;
        while (nc < d->tlen + n) nc *= 2;
        q = (char *)p_alloc(nc);
        if (!q) { d->err = 1; return; }
        if (d->txt) { xmemcpy(q, d->txt, d->tlen); xos_free(d->txt); }
        d->txt = q; d->tcap = nc;
    }
    xmemcpy(d->txt + d->tlen, s, n);
    d->tlen += n;
}
static void tcmd(PclDev *d, const char *s, s32 v, char c)
{
    char b[24];
    int n = 0;
    b[n++] = 27;
    while (*s) b[n++] = *s++;
    n += xitoa(b + n, v);
    b[n++] = c;
    tput(d, b, n);
}

/* ---------------- pages ---------------- */

/* PCL paper size codes; left edge of the logical page in 1/300 inch */
static int paper_code(int paper, int *lx300)
{
    switch (paper) {
    case PAPER_A5:     *lx300 = 71; return 25;
    case PAPER_LETTER: *lx300 = 75; return 2;
    case PAPER_LEGAL:  *lx300 = 75; return 3;
    default:           *lx300 = 71; return 26;
    }
}

static void job_begin(PclDev *d)
{
    int lx300;
    wbytes(d, "\033E", 2);                         /* reset */
    cmd(d, "&l", paper_code(xg_cfg.paper, &lx300), 'A');
    wbytes(d, "\033&l0o0e0L", 9);                  /* portrait, no top margin, no perforation skip */
    /* move the logical page to the paper's left edge (left offset
     * registration, decipoints), so the page bitmap and the paper line
     * up and only the printer's own margin is lost */
    cmd(d, "&l", -(s32)lx300 * 12 / 5, 'U');
}

/* TIFF PackBits, as PCL compression mode 2 */
static s32 packbits(const u8 *s, s32 n, u8 *o)
{
    s32 i = 0, k = 0;
    while (i < n) {
        s32 run = 1;
        while (i + run < n && run < 128 && s[i + run] == s[i]) run++;
        if (run >= 2) {
            o[k++] = (u8)(257 - run); o[k++] = s[i];
            i += run;
        } else {
            s32 start = k++, c = 0;
            while (i < n && c < 128 && !(i + 1 < n && s[i] == s[i + 1])) { o[k++] = s[i++]; c++; }
            o[start] = (u8)(c - 1);
        }
    }
    return k;
}

static void page_out(PclDev *d)
{
    Surf *s = &d->sd.s;
    s32 nb = (s->w - d->lx + 7) >> 3, y, skip = 0, i;
    int sh = d->lx & 7;
    const u8 *base = s->bits + (d->lx >> 3);
    u8 *row = d->row, *cmp = d->row + nb + 1;
    if (!d->pages) job_begin(d);
    cmd(d, "*t", d->dpi, 'R');
    wbytes(d, "\033*p0x0Y\033*r1A\033*b2M", 17);  /* top of the logical page, mode 2 */
    for (y = 0; y < s->h; y++) {
        const u8 *src = base + y * s->rb;
        s32 n;
        if (sh) {
            const u8 *end = s->bits + (y + 1) * s->rb;     /* rows are padded to words */
            for (i = 0; i < nb; i++)
                row[i] = (u8)((src[i] << sh) | (src + i + 1 < end ? src[i + 1] >> (8 - sh) : 0));
        } else xmemcpy(row, src, nb);
        if ((s->w - d->lx) & 7) row[nb - 1] &= (u8)(0xff << (8 - ((s->w - d->lx) & 7)));
        for (n = nb; n > 0 && !row[n - 1]; n--) ;
        if (!n) { skip++; continue; }
        if (skip) { cmd(d, "*b", skip, 'Y'); skip = 0; }
        n = packbits(row, n, cmp);
        cmd(d, "*b", n, 'W');
        wbytes(d, cmp, n);
    }
    wbytes(d, "\033*rC", 4);
    if (d->tlen) wbytes(d, d->txt, d->tlen);
    wbytes(d, "\f", 1);
    d->tlen = 0;
    d->pages++;
    d->dirty = d->updated = 0;
    soft_clear(&d->sd);
}

/* ---------------- printer font text ---------------- */

static void printer_text(Wk *w, int x, int y, const s16 *codes, int n, int jlen)
{
    PclDev *d = (PclDev *)w->xdev;
    TxtMetrics m;
    fix adv, ax = 0, c = fixcos(w->t.rot), s = fixsin(w->t.rot), px, py, pt;
    int ay, i, k, rot, eff = w->t.effects;
    char b[64];
    if (n <= 0 || !w->t.color) return;              /* white text: nothing on paper */
    pdf_builtin_metrics(w, &m);
    adv = INT2FIX(n * m.cellw);
    if (jlen > 0) adv = INT2FIX(jlen);
    if (w->t.halign == 1) ax = -adv / 2; else if (w->t.halign == 2) ax = -adv;
    ay = txt_valign(w, &m);
    px = INT2FIX(x) + fixmul(ax, c) + fixmul(INT2FIX(ay), s);
    py = INT2FIX(y) - fixmul(ax, s) + fixmul(INT2FIX(ay), c);
    if (w->clip_on && (FIX2INT(px) < w->clip[0] || FIX2INT(px) > w->clip[2] ||
                       FIX2INT(py) < w->clip[1] || FIX2INT(py) > w->clip[3])) return;
    d->dirty = 1;
    /* Courier: pitch 120 / points; positions in 1/300 inch (any PCL 5 printer) */
    pt = muldiv(m.emy, 72, d->dpi);
    if (pt < FIX_ONE) pt = FIX_ONE;
    tput(d, "\033(0N\033(s0p", 9);           /* ISO Latin 1, fixed pitch */
    i = xftoa(b, fixdiv(INT2FIX(120), pt)); b[i++] = 'h'; tput(d, b, i);
    i = xftoa(b, pt); b[i++] = 'v'; tput(d, b, i);
    i = xitoa(b, (eff & 4) ? 1 : 0); b[i++] = 's'; tput(d, b, i);
    i = xitoa(b, (eff & 1) ? 3 : 0); b[i++] = 'b'; tput(d, b, i);
    tput(d, "4099T", 5);
    if (jlen > 0) {                                 /* spread the characters: HMI in 1/120 inch */
        tput(d, "\033&k", 3);
        i = xftoa(b, muldiv(INT2FIX(jlen), 120, (s32)n * d->dpi)); b[i++] = 'H'; tput(d, b, i);
    }
    /* the cursor first: PCL turns its axes with the print direction */
    tcmd(d, "*p", muldiv(FIX2INT(px) - d->lx, 300, d->dpi), 'x');
    i = xitoa(b, muldiv(FIX2INT(py), 300, d->dpi)); b[i++] = 'Y'; tput(d, b, i);
    rot = ((w->t.rot + 450) / 900 % 4) * 90;
    if (rot) tcmd(d, "&a", rot, 'P');
    if (eff & 8) tput(d, "\033&d0D", 5);
    tcmd(d, "&p", n, 'X');                          /* the bytes print as characters */
    for (i = 0; i < n; i += k) {
        for (k = 0; k < 64 && i + k < n; k++) {
            int ch = prn_ansi(codes[i + k]);
            b[k] = (char)(ch >= 0x80 && ch < 0xa0 ? '?' : ch);   /* not in Latin 1 */
        }
        tput(d, b, k);
    }
    if (eff & 8) tput(d, "\033&d@", 4);
    if (jlen > 0) tput(d, "\033&k0H", 5);
    if (rot) tput(d, "\033&a0P", 5);
}

/* ---------------- open ---------------- */

static void work_out(Wk *w, VDIPB *pb)
{
    int i;
    for (i = 0; i < 45; i++) INTOUT[i] = 0;
    INTOUT[0] = w->xres; INTOUT[1] = w->yres;
    INTOUT[3] = w->pw; INTOUT[4] = w->ph;
    INTOUT[6] = 7; INTOUT[8] = 6;
    INTOUT[10] = 1;                 /* faces before vst_load_fonts */
    INTOUT[13] = 2;                 /* black and white */
    INTOUT[14] = 10;
    for (i = 0; i < 10; i++) INTOUT[15 + i] = (s16)(i + 1);
    INTOUT[25] = 3; INTOUT[26] = 0; INTOUT[27] = 3; INTOUT[28] = 3; INTOUT[29] = 3;
    INTOUT[30] = 0; INTOUT[31] = 3; INTOUT[32] = 0; INTOUT[33] = 3; INTOUT[34] = 2;
    INTOUT[36] = 1;                 /* text rotation in 90 degree steps */
    INTOUT[37] = 1;
    INTOUT[39] = 2;
    INTOUT[44] = 0;                 /* output only */
    for (i = 0; i < 12; i++) PTSOUT[i] = 0;
    PTSOUT[0] = 1; PTSOUT[1] = 1;
    PTSOUT[2] = (s16)(w->xres + 1); PTSOUT[3] = (s16)(w->yres + 1);
    PTSOUT[4] = 1; PTSOUT[6] = (s16)(w->yres + 1);
    PTSOUT[8] = 1; PTSOUT[9] = 1; PTSOUT[10] = (s16)(w->yres + 1); PTSOUT[11] = (s16)(w->yres + 1);
    CONTRL[2] = 6;
    CONTRL[4] = 45;
}

static void dev_free(PclDev *d)
{
    if (d->sd.s.bits) xos_free(d->sd.s.bits);
    if (d->wbuf) xos_free(d->wbuf);
    if (d->txt) xos_free(d->txt);
    if (d->row) xos_free(d->row);
    heap_free(d);
}

void pcl_open(Wk *w, VDIPB *pb)
{
    PclDev *d = (PclDev *)heap_calloc(sizeof(PclDev));
    s16 wmm, hmm;
    s32 dpi, wd, ht, rb, h;
    int lx300;
    CONTRL[6] = 0;
    if (!d) return;
    d->wbuf = (u8 *)p_alloc(WBUF);
    if (!d->wbuf) { dev_free(d); return; }
    cfg_paper_size(xg_cfg.paper, &wmm, &hmm);
    dpi = xg_cfg.pdfdpi >= 600 ? 600 : xg_cfg.pdfdpi >= 300 ? 300 : xg_cfg.pdfdpi >= 150 ? 150 :
          xg_cfg.pdfdpi >= 100 ? 100 : 75;
    /* the page bitmap is the program's memory, like the memory device's */
    for (;;) {
        wd = muldiv(wmm, dpi, 254);
        ht = muldiv(hmm, dpi, 254);
        rb = ((wd + 15) >> 4) << 1;
        d->sd.s.bits = (u8 *)xos_alloc(rb * ht);
        if (d->sd.s.bits || dpi <= 75) break;
        dpi = dpi == 600 ? 300 : dpi == 300 ? 150 : dpi == 150 ? 75 : 75;
    }
    if (!d->sd.s.bits) { XLOG("PCL printer: no memory for the page\r\n"); dev_free(d); return; }
    paper_code(xg_cfg.paper, &lx300);
    d->lx = 0;          /* job_begin moves the logical page to the paper edge */
    d->row = (u8 *)p_alloc(2 * (rb + 8));
    if (!d->row) { dev_free(d); return; }
    xmemset(d->sd.s.bits, 0, rb * ht);
    d->sd.s.rb = rb; d->sd.s.w = (int)wd; d->sd.s.h = (int)ht;
    d->dpi = dpi;
    /* as on the PDF device: check now that the folder takes files */
    prn_make_path(d->path, ".PCL");
    h = xos_create(d->path);
    if (h < 0) { XLOG("cannot create "); XLOG(d->path); XLOG("\r\n"); dev_free(d); return; }
    xos_close(h);
    xos_delete(d->path);
    w->xdev = d;
    w->pw = w->ph = (s16)(25400 / dpi);
    w->ppix = w->ppiy = INT2FIX(dpi);
    w->xres = (s16)(wd - 1);
    w->yres = (s16)(ht - 1);
    w->ncol = 2;
    w->rom_nfonts = 1;
    w->t.pt = INT2FIX(10);
    ga_init(&d->sd.a, w, INTIN);
    /* line styles and markers the size the PDF device gives them, not
     * screen pixels, which vanish at printer resolution */
    d->sd.punit = (int)(dpi >= 150 ? dpi / 100 : 1);
    d->sd.a.m_height = (s16)(dpi / 12);
    work_out(w, pb);
    CONTRL[6] = w->handle;
}

/* ---------------- dispatcher ---------------- */

void pcl_vdi(Wk *w, VDIPB *pb)
{
    PclDev *d = (PclDev *)w->xdev;
    int op = CONTRL[0];
    CONTRL[2] = 0;
    CONTRL[4] = 0;
    if (!d) return;
    switch (op) {
    case 2:     /* v_clswk */
        if (d->dirty || d->updated) page_out(d);
        if (d->pages) { wbytes(d, "\033E", 2); wflush(d); }
        else XLOG("printer closed without output: no PCL written\r\n");
        dev_free(d);
        w->xdev = NULL;
        wk_free(w);
        return;
    case 3:     /* v_clrwk: new page (a printed blank page is kept) */
        if (d->dirty || d->updated) page_out(d);
        return;
    case 4:     /* v_updwk */
        d->updated = 1;
        return;
    case 5:
        switch (CONTRL[5]) {
        case 1: {   /* vq_chcells */
            TxtMetrics t;
            pdf_builtin_metrics(w, &t);
            INTOUT[0] = (s16)((w->yres + 1) / (t.cellh > 0 ? t.cellh : 1));
            INTOUT[1] = (s16)((w->xres + 1) / (t.cellw > 0 ? t.cellw : 1));
            CONTRL[4] = 2;
            break;
        }
        case 20: if (d->dirty || d->updated) page_out(d); break;     /* v_form_adv */
        case 22: soft_clear(&d->sd); d->tlen = 0; d->dirty = 0; break;  /* v_clear_disp_list */
        }
        return;
    case 102:   /* vq_extnd */
        if (INTIN[0]) {
            int i;
            for (i = 0; i < 45; i++) INTOUT[i] = 0;
            INTOUT[0] = 0; INTOUT[1] = 2; INTOUT[4] = 1; INTOUT[5] = 1;
            INTOUT[6] = 1000; INTOUT[8] = 2; INTOUT[9] = 4;
            INTOUT[19] = w->clip_on;
            for (i = 0; i < 12; i++) PTSOUT[i] = 0;
            PTSOUT[0] = w->clip[0]; PTSOUT[1] = w->clip[1]; PTSOUT[2] = w->clip[2]; PTSOUT[3] = w->clip[3];
            CONTRL[2] = 6; CONTRL[4] = 45;
        } else work_out(w, pb);
        return;
    case 8:     /* system font text: the printer's Courier */
    case 241:
        if (w->t.fi < 0) { printer_text(w, PTSIN[0], PTSIN[1], INTIN, CONTRL[3], 0); return; }
        break;
    case 11:
        if (CONTRL[5] == 10 && w->t.fi < 0) {
            printer_text(w, PTSIN[0], PTSIN[1], INTIN + 2, CONTRL[3] - 2, PTSIN[2]);
            return;
        }
        break;
    }
    if (soft_vdi(&d->sd, w, pb)) {
        if (op == 6 || op == 7 || op == 8 || op == 9 || op == 11 || op == 103 || op == 109 ||
            op == 114 || op == 121 || op == 241) d->dirty = 1;
        return;
    }
    if (xg_text_op(w, pb)) return;
    if (ga_op(&d->sd.a, w, pb)) return;
    pdf_builtin_query(w, pb);
}
