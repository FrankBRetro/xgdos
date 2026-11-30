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
 *
 * PRINTER = PCL5C: colour, for PCL 5c printers. Nothing is drawn here:
 * lines, fills, shapes and Speedo glyphs (as filled outlines) go to the
 * printer as HP-GL/2 vectors in the device's coordinates, colours from a
 * 256 entry palette; bitmaps go as scaled colour raster. No page bitmap,
 * so it prints from any machine. Same files: PRNnnnn.PCL.
 */
#include "soft.h"
#include "text.h"
#include "heap.h"
#include "xstd.h"
#include "xos.h"
#include "img.h"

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
    /* PCL 5c */
    s16 color;              /* PRINTER = PCL5C */
    s16 inhp, begun;        /* in HP-GL/2 mode; page set up */
    s16 curpen, ul8, cl_on, cl[4];
    s16 pal[256][3];        /* VDI colours, 0..1000 */
    s16 pcache[256][3];     /* what the printer's palette holds, 0..255, -1 unknown */
    s32 *pts; s32 npts, cappts;     /* polygon points (x, y pairs) */
    s32 *cst; s32 ncst, capcst;     /* where each contour starts */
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
    if (d->color) { wbytes(d, s, n); return; }     /* PCL 5c: everything in order */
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
    if (!d->color) cmd(d, "&l", -(s32)lx300 * 12 / 5, 'U');
    /* PCL 5c: not moved. HP-GL/2 draws only inside the logical page, so
     * moving it left would cut 12 mm off the right; centred, about 6 mm
     * at each side stays blank (d->lx) */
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

/* ================ PCL 5c: HP-GL/2 vectors, in colour ================ */

static const s16 c_defpal[16][3] = {
    {1000,1000,1000},{0,0,0},{1000,0,0},{0,1000,0},{0,0,1000},{0,1000,1000},
    {1000,1000,0},{1000,0,1000},{752,752,752},{501,501,501},{501,0,0},{0,501,0},
    {0,0,501},{0,501,501},{501,501,0},{501,0,501}
};
static const u16 c_lstyle[6] = { 0xffff, 0xfff0, 0xc0c0, 0xff18, 0xff00, 0xf191 };   /* as soft.c */

static void hp(PclDev *d) { if (!d->inhp) { wbytes(d, "\033%0B", 4); d->inhp = 1; } }
static void pclm(PclDev *d) { if (d->inhp) { wbytes(d, "\033%0A", 4); d->inhp = 0; } }
static void hs(PclDev *d, const char *s) { wbytes(d, s, xstrlen(s)); }
static void hn(PclDev *d, s32 v) { char b[12]; wbytes(d, b, xitoa(b, v)); }
static void hf(PclDev *d, fix v) { char b[20]; wbytes(d, b, xftoa(b, v)); }
static void hxy(PclDev *d, s32 x, s32 y) { hn(d, x); wbytes(d, ",", 1); hn(d, y); }
static void hmm(PclDev *d, s32 px) { hf(d, muldiv(INT2FIX(px), 254, d->dpi * 10)); }   /* device px in mm */

/* palette entry idx = c (0..1000 per primary), in whichever mode we are in */
static void c_setpal(PclDev *d, int idx, const s16 *c)
{
    s16 v[3];
    int k;
    for (k = 0; k < 3; k++) v[k] = (s16)((XG_MAX(0, XG_MIN(1000, c[k])) * 255 + 500) / 1000);
    if (d->pcache[idx][0] == v[0] && d->pcache[idx][1] == v[1] && d->pcache[idx][2] == v[2]) return;
    if (d->inhp) {
        hs(d, "PC"); hn(d, idx); hs(d, ","); hn(d, v[0]); hs(d, ","); hn(d, v[1]); hs(d, ","); hn(d, v[2]); hs(d, ";");
    } else {
        hs(d, "\033*v"); hn(d, v[0]); hs(d, "a"); hn(d, v[1]); hs(d, "b"); hn(d, v[2]); hs(d, "c"); hn(d, idx); hs(d, "I");
    }
    for (k = 0; k < 3; k++) d->pcache[idx][k] = v[k];
}

static void c_forget_palette(PclDev *d)
{
    int i;
    for (i = 0; i < 256; i++) d->pcache[i][0] = d->pcache[i][1] = d->pcache[i][2] = -1;
    d->curpen = -1;
}

/* HP-GL/2 pen 0 means "no pen" to some printers: white goes to pen 255 */
static void c_pen(PclDev *d, int col)
{
    int p = (col & 0xff) ? (col & 0xff) : 255;
    hp(d);
    c_setpal(d, p, d->pal[col & 0xff]);
    if (d->curpen != p) { hs(d, "SP"); hn(d, p); hs(d, ";"); d->curpen = (s16)p; }
}

/* a line style as an HP-GL/2 user pattern: runs in percent, drawn first */
static void c_ul(PclDev *d, int idx, u16 pat)
{
    int i, rot, cur = 1, len = 0;
    if (pat == 0xffff || !pat) return;
    for (rot = 0; rot < 16 && !((pat & 0x8000) && !(pat & 1)); rot++) pat = (u16)((pat << 1) | (pat >> 15));
    hs(d, "UL"); hn(d, idx);
    for (i = 15; i >= 0; i--) {
        int b = (pat >> i) & 1;
        if (b == cur) len++;
        else { hs(d, ","); hf(d, INT2FIX(len * 100) / 16); cur = b; len = 1; }
    }
    hs(d, ","); hf(d, INT2FIX(len * 100) / 16); hs(d, ";");
}

/* a page: the HP-GL/2 picture frame is the whole paper, its units the
 * device pixels, y down as in the VDI */
static void c_begin(PclDev *d)
{
    Surf *s = &d->sd.s;
    int t;
    if (d->begun) return;
    if (!d->pages) job_begin(d);
    pclm(d);
    hs(d, "\033*p0x0Y\033*c0T\033*c"); hf(d, muldiv(INT2FIX(s->w - 2 * d->lx), 720, d->dpi));
    hs(d, "x"); hf(d, muldiv(INT2FIX(s->h), 720, d->dpi)); hs(d, "Y");
    hp(d);
    /* the frame is the logical page: x from d->lx to the width less d->lx */
    hs(d, "IN;NP256;CR0,255,0,255,0,255;SC"); hn(d, d->lx); hs(d, ","); hn(d, s->w - d->lx);
    hs(d, ","); hn(d, s->h); hs(d, ",0;TR0;");
    for (t = 2; t <= 6; t++) c_ul(d, t, c_lstyle[t - 1]);
    c_forget_palette(d);
    d->ul8 = -1;
    d->cl_on = -1;
    d->begun = 1;
}

static void c_clip(PclDev *d, Wk *w)
{
    if (d->cl_on == w->clip_on && (!w->clip_on || (d->cl[0] == w->clip[0] && d->cl[1] == w->clip[1] &&
                                                    d->cl[2] == w->clip[2] && d->cl[3] == w->clip[3]))) return;
    hp(d);
    if (w->clip_on) {
        hs(d, "IW"); hxy(d, w->clip[0], w->clip[3] + 1); hs(d, ","); hxy(d, w->clip[2] + 1, w->clip[1]); hs(d, ";");
    } else hs(d, "IW;");
    d->cl_on = w->clip_on;
    d->cl[0] = w->clip[0]; d->cl[1] = w->clip[1]; d->cl[2] = w->clip[2]; d->cl[3] = w->clip[3];
}

static void c_line(PclDev *d, Wk *w, int col)
{
    GAttr *a = &d->sd.a;
    int t = a->l_type;
    c_pen(d, col);
    hs(d, "PW"); hmm(d, XG_MAX(1, a->l_width)); hs(d, ";");
    if (t == 7) {
        if (d->ul8 != (s16)a->l_udsty) { c_ul(d, 8, a->l_udsty); d->ul8 = (s16)a->l_udsty; }
        hs(d, a->l_udsty == 0xffff ? "LT;" : "LT8,");
        if (a->l_udsty != 0xffff) { hmm(d, 16 * (d->dpi >= 150 ? d->dpi / 100 : 1)); hs(d, ",1;"); }
    } else if (t >= 2 && t <= 6) {
        hs(d, "LT"); hn(d, t); hs(d, ","); hmm(d, 16 * (d->dpi >= 150 ? d->dpi / 100 : 1)); hs(d, ",1;");
    } else hs(d, "LT;");
    hs(d, (a->l_beg == 2 || a->l_end == 2) ? "LA1,4,2,4;" : "LA1,1,2,1;");
}

static void c_perim(PclDev *d)
{
    c_pen(d, d->sd.a.f_color);
    hs(d, "PW"); hmm(d, 1); hs(d, ";LT;LA1,1,2,1;");
}

/* 0 if the interior is hollow; tints for patterns, as the PDF device */
static int c_fill(PclDev *d, int col)
{
    GAttr *a = &d->sd.a;
    int pct = 0;
    switch (a->f_interior) {
    case 0: return 0;
    case 1: break;
    case 2: pct = (a->f_style >= 1 && a->f_style <= 8) ? (a->f_style == 8 ? 100 : a->f_style * 11) : 50; break;
    case 3: pct = 30; break;
    default: pct = 50; break;
    }
    c_pen(d, col);
    if (pct) { hs(d, "FT10,"); hn(d, pct); hs(d, ";"); } else hs(d, "FT1;");
    return 1;
}

/* ---- point lists ---- */

static int c_grow(s32 **p, s32 *cap, s32 need)
{
    s32 nc;
    s32 *q;
    if (need <= *cap) return 1;
    nc = *cap ? *cap * 2 : 256;
    while (nc < need) nc *= 2;
    q = (s32 *)xos_alloc(nc * 4);
    if (!q) return 0;
    if (*p) { xmemcpy(q, *p, *cap * 4); xos_free(*p); }
    *p = q; *cap = nc;
    return 1;
}
static void c_reset(PclDev *d) { d->npts = 0; d->ncst = 0; }
static void c_contour(PclDev *d)
{
    if (c_grow(&d->cst, &d->capcst, d->ncst + 1)) d->cst[d->ncst++] = d->npts;
}
static void c_pt(PclDev *d, s32 x, s32 y)
{
    if (d->ncst && d->npts > d->cst[d->ncst - 1] &&
        d->pts[2 * d->npts - 2] == x && d->pts[2 * d->npts - 1] == y) return;   /* the same point again */
    if (!c_grow(&d->pts, &d->cappts, 2 * d->npts + 2)) { d->err = 1; return; }
    d->pts[2 * d->npts] = x; d->pts[2 * d->npts + 1] = y;
    d->npts++;
}

/* the points as "PD x,y,x,y...;" (from the second point of a contour) */
static void c_pd(PclDev *d, s32 from, s32 to)
{
    s32 i;
    for (i = from; i < to; i++) {
        if ((i - from) % 32 == 0) hs(d, i == from ? "PD" : ";PD"); else hs(d, ",");
        hxy(d, d->pts[2 * i], d->pts[2 * i + 1]);
    }
    if (to > from) hs(d, ";");
}

static void c_polyline(PclDev *d)
{
    s32 c;
    hp(d);
    for (c = 0; c < d->ncst; c++) {
        s32 a = d->cst[c], b = c + 1 < d->ncst ? d->cst[c + 1] : d->npts;
        if (b - a < 2) continue;
        hs(d, "PU"); hxy(d, d->pts[2 * a], d->pts[2 * a + 1]); hs(d, ";");
        c_pd(d, a + 1, b);
    }
}

/* the points as the polygon buffer: then FP (fill) and/or EP (edge) */
static int c_polygon(PclDev *d)
{
    s32 c, any = 0;
    hp(d);              /* after printer font text the printer is in PCL mode */
    for (c = 0; c < d->ncst; c++) {
        s32 a = d->cst[c], b = c + 1 < d->ncst ? d->cst[c + 1] : d->npts;
        if (b - a < 2) continue;
        if (!any) { hs(d, "PU"); hxy(d, d->pts[2 * a], d->pts[2 * a + 1]); hs(d, ";PM0;"); }
        else { hs(d, "PM1;PU"); hxy(d, d->pts[2 * a], d->pts[2 * a + 1]); hs(d, ";"); }
        c_pd(d, a + 1, b);
        any = 1;
    }
    if (any) hs(d, "PM2;");
    return (int)any;
}

/* filled shape from the points: interior, then the perimeter */
static void c_shape(PclDev *d, int evenodd)
{
    int f;
    if (!c_polygon(d)) return;
    f = c_fill(d, d->sd.a.f_color);
    if (f) hs(d, evenodd ? "FP0;" : "FP1;");
    if (d->sd.a.f_perim) { c_perim(d); hs(d, "EP;"); }
}

/* elliptical arc, angles in 1/10 degree counterclockwise, y down */
static void c_arc(PclDev *d, s32 cx, s32 cy, s32 rx, s32 ry, s32 a0, s32 a1)
{
    s32 span, n, i, r = XG_MAX(rx, ry);
    while (a1 <= a0) a1 += 3600;
    span = XG_MIN(a1 - a0, 3600);
    n = r * span / 3600 / 4;                /* a segment for about every 6 pixels of arc */
    n = XG_MAX(8, XG_MIN(720, n));
    for (i = 0; i <= n; i++) {
        s32 a = a0 + span * i / n;
        c_pt(d, cx + FIXROUND(rx * fixcos(a)), cy - FIXROUND(ry * fixsin(a)));
    }
}

static void c_rbox(PclDev *d, const s16 *p)
{
    s32 x0 = XG_MIN(p[0], p[2]), x1 = XG_MAX(p[0], p[2]), y0 = XG_MIN(p[1], p[3]), y1 = XG_MAX(p[1], p[3]);
    s32 r = XG_MIN(x1 - x0, y1 - y0) / 4;
    if (r > d->dpi / 10) r = d->dpi / 10;
    c_contour(d);
    c_arc(d, x1 - r, y0 + r, r, r, 0, 900);
    c_arc(d, x0 + r, y0 + r, r, r, 900, 1800);
    c_arc(d, x0 + r, y1 - r, r, r, 1800, 2700);
    c_arc(d, x1 - r, y1 - r, r, r, 2700, 3600);
    c_pt(d, d->pts[2 * d->cst[d->ncst - 1]], d->pts[2 * d->cst[d->ncst - 1] + 1]);
}

static void c_gdp(Wk *w, VDIPB *pb)
{
    PclDev *d = (PclDev *)w->xdev;
    s16 *p = PTSIN;
    c_reset(d);
    hp(d);
    switch (CONTRL[5]) {
    case 1: {   /* v_bar */
        s32 x0 = XG_MIN(p[0], p[2]), x1 = XG_MAX(p[0], p[2]), y0 = XG_MIN(p[1], p[3]), y1 = XG_MAX(p[1], p[3]);
        int f = c_fill(d, d->sd.a.f_color);
        hp(d);
        hs(d, "PU"); hxy(d, x0, y0); hs(d, ";");
        if (f) { hs(d, "RA"); hxy(d, x1 + 1, y1 + 1); hs(d, ";"); }
        if (d->sd.a.f_perim) { c_perim(d); hs(d, "EA"); hxy(d, x1, y1); hs(d, ";"); }
        return;
    }
    case 2:     /* v_arc */
        c_contour(d); c_arc(d, p[0], p[1], p[6], p[6], INTIN[0], INTIN[1]);
        c_line(d, w, d->sd.a.l_color); c_polyline(d);
        return;
    case 3:     /* v_pieslice */
        c_contour(d); c_pt(d, p[0], p[1]); c_arc(d, p[0], p[1], p[6], p[6], INTIN[0], INTIN[1]);
        c_shape(d, 1);
        return;
    case 4:     /* v_circle */
        c_contour(d); c_arc(d, p[0], p[1], p[4], p[4], 0, 3600);
        c_shape(d, 1);
        return;
    case 5:     /* v_ellipse */
        c_contour(d); c_arc(d, p[0], p[1], p[2], p[3], 0, 3600);
        c_shape(d, 1);
        return;
    case 6:     /* v_ellarc */
        c_contour(d); c_arc(d, p[0], p[1], p[2], p[3], INTIN[0], INTIN[1]);
        c_line(d, w, d->sd.a.l_color); c_polyline(d);
        return;
    case 7:     /* v_ellpie */
        c_contour(d); c_pt(d, p[0], p[1]); c_arc(d, p[0], p[1], p[2], p[3], INTIN[0], INTIN[1]);
        c_shape(d, 1);
        return;
    case 8:     /* v_rbox */
        c_rbox(d, p);
        c_line(d, w, d->sd.a.l_color); c_polyline(d);
        return;
    case 9:     /* v_rfbox */
        c_rbox(d, p);
        c_shape(d, 1);
        return;
    }
}

static void c_markers(PclDev *d, const s16 *p, int n)
{
    GAttr *a = &d->sd.a;
    s32 h = XG_MAX(a->m_height, 3) / 2, i;
    c_pen(d, a->m_color);
    hs(d, "PW"); hmm(d, XG_MAX(1, d->dpi / 150)); hs(d, ";LT;LA1,1,2,1;FT1;");
    for (i = 0; i < n; i++) {
        s32 x = p[2 * i], y = p[2 * i + 1];
        switch (a->m_type) {
        case 1: hs(d, "PU"); hxy(d, x - h / 4, y - h / 4); hs(d, ";RA"); hxy(d, x + h / 4 + 1, y + h / 4 + 1); hs(d, ";"); break;
        case 2: hs(d, "PU"); hxy(d, x - h, y); hs(d, ";PD"); hxy(d, x + h, y); hs(d, ";PU"); hxy(d, x, y - h); hs(d, ";PD"); hxy(d, x, y + h); hs(d, ";"); break;
        case 3: hs(d, "PU"); hxy(d, x - h, y); hs(d, ";PD"); hxy(d, x + h, y); hs(d, ";PU"); hxy(d, x, y - h); hs(d, ";PD"); hxy(d, x, y + h);
                hs(d, ";PU"); hxy(d, x - h, y - h); hs(d, ";PD"); hxy(d, x + h, y + h); hs(d, ";PU"); hxy(d, x - h, y + h); hs(d, ";PD"); hxy(d, x + h, y - h); hs(d, ";"); break;
        case 4: hs(d, "PU"); hxy(d, x - h, y - h); hs(d, ";EA"); hxy(d, x + h, y + h); hs(d, ";"); break;
        case 5: hs(d, "PU"); hxy(d, x - h, y - h); hs(d, ";PD"); hxy(d, x + h, y + h); hs(d, ";PU"); hxy(d, x - h, y + h); hs(d, ";PD"); hxy(d, x + h, y - h); hs(d, ";"); break;
        default: hs(d, "PU"); hxy(d, x, y - h); hs(d, ";PD"); hxy(d, x + h, y); hs(d, ","); hxy(d, x, y + h); hs(d, ","); hxy(d, x - h, y); hs(d, ","); hxy(d, x, y - h); hs(d, ";"); break;
        }
    }
}

/* ---- Speedo glyphs as filled outlines ---- */

typedef struct CSink {
    SpdSink s;
    PclDev *d;
    fix a, b, c, e, ox, oy;     /* orus -> device px, as the PDF device's text matrix */
    fix cu, cv;                 /* current point, orus */
    int nseg;
} CSink;

static void cs_put(CSink *k, fix u, fix v)
{
    c_pt(k->d, FIXROUND(k->ox + fixmul(k->a, u) + fixmul(k->c, v)), FIXROUND(k->oy + fixmul(k->b, u) + fixmul(k->e, v)));
    k->cu = u; k->cv = v;
}
static void cs_move(SpdSink *s, fix x, fix y) { c_contour(((CSink *)s)->d); cs_put((CSink *)s, x, y); }
static void cs_line(SpdSink *s, fix x, fix y) { cs_put((CSink *)s, x, y); }
static void cs_curve(SpdSink *s, fix x1, fix y1, fix x2, fix y2, fix x3, fix y3)
{
    CSink *k = (CSink *)s;
    fix x0 = k->cu, y0 = k->cv;
    int i;
    for (i = 1; i <= k->nseg; i++) {
        fix t = INT2FIX(i) / k->nseg, mt = FIX_ONE - t;
        fix b0 = fixmul(fixmul(mt, mt), mt), b1 = 3 * fixmul(fixmul(mt, mt), t);
        fix b2 = 3 * fixmul(fixmul(mt, t), t), b3 = fixmul(fixmul(t, t), t);
        cs_put(k, fixmul(b0, x0) + fixmul(b1, x1) + fixmul(b2, x2) + fixmul(b3, x3),
                  fixmul(b0, y0) + fixmul(b1, y1) + fixmul(b2, y2) + fixmul(b3, y3));
    }
}
static void cs_close(SpdSink *s) { (void)s; }

static void c_outline_text(Wk *w, int x, int y, const s16 *codes, int n, int frac,
                           int jlen, int wordsp, int charsp, const s16 *offs)
{
    PclDev *d = (PclDev *)w->xdev;
    TxtMetrics m;
    TxtGlyph *g;
    fix adv, ax = 0, c, s;
    int ay, i, eff = w->t.effects;
    CSink k;
    SpdXform xf;
    if (!txt_metrics(w, &m)) return;
    if (txt_layout(w, &m, codes, n, frac, &g, &adv) <= 0) return;
    if (jlen > 0) txt_justify(g, n, &adv, INT2FIX(jlen), wordsp, charsp);
    if (w->t.halign == 1) ax = -adv / 2; else if (w->t.halign == 2) ax = -adv;
    ay = txt_valign(w, &m);
    c = fixcos(w->t.rot); s = fixsin(w->t.rot);
    xmemset(&k, 0, sizeof k);
    k.s.move = cs_move; k.s.line = cs_line; k.s.curve = cs_curve; k.s.close = cs_close;
    k.d = d;
    k.nseg = XG_MAX(2, XG_MIN(8, FIX2INT(m.emy) / 60 + 2));
    k.a = fixmul(m.sx, c); k.b = -fixmul(m.sx, s);
    k.c = fixmul(fixmul(m.sy, m.skew), c) - fixmul(m.sy, s);
    k.e = -fixmul(fixmul(m.sy, m.skew), s) - fixmul(m.sy, c);
    xmemset(&xf, 0, sizeof xf);
    xf.raw = 1; xf.sx = xf.sy = FIX_ONE;
    c_clip(d, w);
    for (i = 0; i < n; i++) {
        fix tx = ax + g[i].x;
        if (g[i].idx < 0) continue;
        k.ox = INT2FIX(x) + fixmul(tx, c) + fixmul(INT2FIX(ay), s);
        k.oy = INT2FIX(y) - fixmul(tx, s) + fixmul(INT2FIX(ay), c);
        if (offs) { k.ox += INT2FIX(offs[2 * i]); k.oy += INT2FIX(offs[2 * i + 1]); }
        c_reset(d);
        spd_char_outline(&m.f->spd, g[i].idx, &xf, &k.s);
        if (!c_polygon(d)) continue;
        c_pen(d, w->t.color);
        if (!(eff & 16)) {
            if (eff & 2) hs(d, "FT10,50;"); else hs(d, "FT1;");
            hs(d, "FP1;");
        }
        if (eff & (1 | 16)) {           /* bold, outlined: the edge too */
            hs(d, "PW"); hmm(d, XG_MAX(1, FIX2INT(m.emy) / ((eff & 1) ? 18 : 40))); hs(d, ";LT;LA1,4,2,4;EP;");
        }
    }
    if (eff & 8) {                      /* underline: a thin box along the baseline */
        fix ut = XG_MAX(FIX_ONE, m.f->spd.ul_thk * m.sy), uy = INT2FIX(-ay) + m.f->spd.ul_pos * m.sy;
        fix u0[4], v0[4];
        int j;
        u0[0] = ax; v0[0] = uy - ut; u0[1] = ax + adv; v0[1] = uy - ut;
        u0[2] = ax + adv; v0[2] = uy; u0[3] = ax; v0[3] = uy;
        c_reset(d); c_contour(d);
        for (j = 0; j < 4; j++)      /* text space is y up from the baseline */
            c_pt(d, FIXROUND(INT2FIX(x) + fixmul(u0[j], c) - fixmul(v0[j], s)),
                    FIXROUND(INT2FIX(y) - fixmul(u0[j], s) - fixmul(v0[j], c)));
        if (c_polygon(d)) { c_pen(d, w->t.color); hs(d, "FT1;FP0;"); }
    }
    heap_free(g);
}

/* ---- bitmaps: colour raster, scaled by the printer ---- */

/* a raster of wd x ht pixels, one palette index byte each, printed
 * dw x dh device pixels at x, y; the rows follow (mode 2) */
static void c_raster_begin(PclDev *d, int transparent, s32 x, s32 y, s32 wd, s32 ht, s32 dw, s32 dh)
{
    hs(d, transparent ? "\033*v0N" : "\033*v1N");           /* white is transparent, or not */
    hs(d, "\033&a"); hf(d, muldiv(INT2FIX(x - d->lx), 720, d->dpi)); hs(d, "h");
    hf(d, muldiv(INT2FIX(y), 720, d->dpi)); hs(d, "V");
    hs(d, "\033*r"); hn(d, wd); hs(d, "s"); hn(d, ht); hs(d, "T");
    hs(d, "\033*t"); hf(d, muldiv(INT2FIX(dw), 720, d->dpi)); hs(d, "h");
    hf(d, muldiv(INT2FIX(dh), 720, d->dpi)); hs(d, "V");
    hs(d, "\033*r3A\033*b2M");                               /* scaled, at the cursor; mode 2 */
}

static void c_raster_row(PclDev *d, const u8 *row, s32 wd, u8 *cmp)
{
    s32 n = packbits(row, wd, cmp);
    hs(d, "\033*b"); hn(d, n); hs(d, "W");
    wbytes(d, cmp, n);
}

static void c_cpyfm(Wk *w, VDIPB *pb, int transparent)
{
    PclDev *d = (PclDev *)w->xdev;
    MFDB *src = (MFDB *)GETPTR(CONTRL, 7), *dst = (MFDB *)GETPTR(CONTRL, 9);
    s16 *p = PTSIN;
    s32 sx0, sy0, wd, ht, srb, r, x, plsize;
    int planes, i, fg;
    u8 *row, *cmp;
    if (!src || !src->fd_addr || (dst && dst->fd_addr)) return;     /* only memory -> device */
    sx0 = XG_MIN(p[0], p[2]); sy0 = XG_MIN(p[1], p[3]);
    wd = XG_ABS(p[2] - p[0]) + 1; ht = XG_ABS(p[3] - p[1]) + 1;
    planes = src->fd_nplanes;
    srb = (s32)src->fd_wdwidth * 2;
    plsize = srb * src->fd_h;
    if (wd <= 0 || ht <= 0 || planes < 1 || planes > 8) return;
    row = (u8 *)xos_alloc(2 * wd + 16);
    if (!row) return;
    cmp = row + wd + 4;
    pclm(d);
    /* a palette of 256 colours, one byte per pixel; it replaces the pens' */
    wbytes(d, "\033*v6W\000\001\010\010\010\010", 11);
    c_forget_palette(d);
    fg = transparent ? INTIN[1] & 0xff : 1;
    c_setpal(d, 0, d->pal[0]);
    if (planes == 1) c_setpal(d, fg, d->pal[fg]);
    else for (i = 0; i < (1 << planes) && i < 256; i++) c_setpal(d, i, d->pal[i]);
    c_raster_begin(d, transparent, p[4], p[5], wd, ht, wd, ht);
    for (r = 0; r < ht; r++) {
        for (x = 0; x < wd; x++) {
            int v = 0, pl;
            for (pl = 0; pl < planes; pl++) {
                const u8 *sp = (const u8 *)src->fd_addr + pl * plsize + (sy0 + r) * srb;
                v |= ((sp[(sx0 + x) >> 3] >> (7 - ((sx0 + x) & 7))) & 1) << pl;
            }
            if (planes == 1) v = v ? fg : 0;
            else if (planes == 2) v = img_st4[v & 3];
            else if (v < 16) v = img_st16[v];
            else if (v == 255) v = 1;
            row[x] = (u8)v;
        }
        if (!transparent && planes == 1 && INTIN[0] == 12) for (x = 0; x < wd; x++) row[x] = (u8)(row[x] ? 0 : fg);
        c_raster_row(d, row, wd, cmp);
    }
    hs(d, "\033*rC\033*v1N");
    xos_free(row);
}

/* v_bit_image: the file's own colours (XIMG), the workstation palette,
 * or black and white; opaque, like the PDF device */
static void c_bit_image(Wk *w, VDIPB *pb)
{
    PclDev *d = (PclDev *)w->xdev;
    char fn[XG_PATHLEN];
    ImgRd *r;
    s32 i, n = CONTRL[3] - 5, y, x, px, py, dw, dh;
    u8 *row, *cmp;
    int col, rep;
    if (n <= 0) return;
    for (i = 0; i < n && i < XG_PATHLEN - 1; i++) fn[i] = (char)INTIN[5 + i];
    fn[i] = 0;
    r = img_open(fn);
    if (!r) return;
    row = (u8 *)xos_alloc(2 * r->wd + 16);
    if (!row) { img_close(r); return; }
    cmp = row + r->wd + 4;
    col = r->planes > 1 && r->planes <= 8;
    img_place(r, PTSIN, INTIN, &px, &py, &dw, &dh);
    c_begin(d);
    pclm(d);
    wbytes(d, "\033*v6W\000\001\010\010\010\010", 11);
    c_forget_palette(d);
    if (!col) {
        static const s16 wh[3] = { 1000, 1000, 1000 }, bl[3] = { 0, 0, 0 };
        c_setpal(d, 0, wh); c_setpal(d, 1, bl);
    } else if (r->npal) {
        for (i = 0; i < r->npal; i++) {
            s16 v[3];
            int k;
            for (k = 0; k < 3; k++) v[k] = (s16)((r->pal[i * 3 + k] * 1000 + 127) / 255);
            c_setpal(d, (int)i, v);
        }
    } else for (i = 0; i < 256; i++) c_setpal(d, (int)i, d->pal[i]);
    c_raster_begin(d, 0, px, py, r->wd, r->ht, dw, dh);
    y = 0;
    while (y < r->ht) {
        rep = img_next(r);
        if (!col) for (x = 0; x < r->wd; x++) row[x] = (u8)((r->line[x >> 3] >> (7 - (x & 7))) & 1);
        else xmemcpy(row, r->ix, r->wd);
        while (rep-- > 0 && y < r->ht) { c_raster_row(d, row, r->wd, cmp); y++; }
        if (r->eof) {
            xmemset(row, 0, r->wd);
            while (y < r->ht) { c_raster_row(d, row, r->wd, cmp); y++; }
        }
    }
    hs(d, "\033*rC");
    img_close(r);
    xos_free(row);
    d->dirty = 1;
}

static void c_page_out(PclDev *d)
{
    c_begin(d);                 /* a blank page printed on purpose */
    pclm(d);
    wbytes(d, "\f", 1);
    d->pages++;
    d->dirty = d->updated = 0;
    d->begun = 0;
}

static void work_out(Wk *w, VDIPB *pb);

static void pclc_vdi(Wk *w, VDIPB *pb)
{
    PclDev *d = (PclDev *)w->xdev;
    GAttr *a = &d->sd.a;
    int op = CONTRL[0], n, i;
    switch (op) {
    case 2:     /* v_clswk */
        if (d->dirty || d->updated) c_page_out(d);
        if (d->pages) { pclm(d); wbytes(d, "\033E", 2); wflush(d); }
        else XLOG("printer closed without output: no PCL written\r\n");
        if (d->pts) xos_free(d->pts);
        if (d->cst) xos_free(d->cst);
        d->pts = d->cst = NULL;
        return;                 /* pcl_vdi frees the rest */
    case 3:
        if (d->dirty || d->updated) c_page_out(d);
        return;
    case 4:
        d->updated = 1;
        return;
    case 5:
        switch (CONTRL[5]) {
        case 1: {
            TxtMetrics t;
            pdf_builtin_metrics(w, &t);
            INTOUT[0] = (s16)((w->yres + 1) / (t.cellh > 0 ? t.cellh : 1));
            INTOUT[1] = (s16)((w->xres + 1) / (t.cellw > 0 ? t.cellw : 1));
            CONTRL[4] = 2;
            break;
        }
        case 20: if (d->dirty || d->updated) c_page_out(d); break;
        case 23: c_bit_image(w, pb); break;
        }
        return;
    case 102:
        if (INTIN[0]) {
            for (i = 0; i < 45; i++) INTOUT[i] = 0;
            INTOUT[1] = 256; INTOUT[2] = 0x3f; INTOUT[4] = 8; INTOUT[5] = 1;
            INTOUT[6] = 1000; INTOUT[8] = 2; INTOUT[9] = 4;
            INTOUT[19] = w->clip_on;
            for (i = 0; i < 12; i++) PTSOUT[i] = 0;
            PTSOUT[0] = w->clip[0]; PTSOUT[1] = w->clip[1]; PTSOUT[2] = w->clip[2]; PTSOUT[3] = w->clip[3];
            CONTRL[2] = 6; CONTRL[4] = 45;
        } else work_out(w, pb);
        return;
    case 14:    /* vs_color: 256 colours */
        if (INTIN[0] >= 0 && INTIN[0] < 256)
            for (i = 0; i < 3; i++) d->pal[INTIN[0]][i] = (s16)XG_MAX(0, XG_MIN(1000, INTIN[1 + i]));
        return;
    case 26:    /* vq_color */
        i = INTIN[0] & 0xff;
        INTOUT[0] = INTIN[0];
        INTOUT[1] = d->pal[i][0]; INTOUT[2] = d->pal[i][1]; INTOUT[3] = d->pal[i][2];
        CONTRL[4] = 4;
        return;
    case 6:     /* v_pline */
        n = CONTRL[1];
        if (n < 2) return;
        c_begin(d); c_clip(d, w); c_reset(d); c_contour(d);
        for (i = 0; i < n; i++) c_pt(d, PTSIN[2 * i], PTSIN[2 * i + 1]);
        c_line(d, w, a->l_color); c_polyline(d);
        d->dirty = 1;
        return;
    case 7:     /* v_pmarker */
        c_begin(d); c_clip(d, w);
        c_markers(d, PTSIN, CONTRL[1]);
        d->dirty = 1;
        return;
    case 9:     /* v_fillarea */
        n = CONTRL[1];
        if (n < 2) return;
        c_begin(d); c_clip(d, w); c_reset(d); c_contour(d);
        for (i = 0; i < n; i++) c_pt(d, PTSIN[2 * i], PTSIN[2 * i + 1]);
        c_shape(d, 1);
        d->dirty = 1;
        return;
    case 114: { /* vr_recfl */
        s16 *p = PTSIN;
        c_begin(d); hp(d); c_clip(d, w);
        if (c_fill(d, a->f_color)) {
            hs(d, "PU"); hxy(d, XG_MIN(p[0], p[2]), XG_MIN(p[1], p[3]));
            hs(d, ";RA"); hxy(d, XG_MAX(p[0], p[2]) + 1, XG_MAX(p[1], p[3]) + 1); hs(d, ";");
        }
        d->dirty = 1;
        return;
    }
    case 11:
        c_begin(d); c_clip(d, w);
        if (CONTRL[5] == 10) {
            if (w->t.fi >= 0) c_outline_text(w, PTSIN[0], PTSIN[1], INTIN + 2, CONTRL[3] - 2, 0, PTSIN[2], INTIN[0], INTIN[1], NULL);
            else { pclm(d); c_setpal(d, w->t.color & 0xff, d->pal[w->t.color & 0xff]); hs(d, "\033*v"); hn(d, w->t.color & 0xff); hs(d, "S");
                   printer_text(w, PTSIN[0], PTSIN[1], INTIN + 2, CONTRL[3] - 2, PTSIN[2]); }
        } else c_gdp(w, pb);
        d->dirty = 1;
        return;
    case 8:
    case 241:
        c_begin(d);
        if (w->t.fi >= 0) {
            c_outline_text(w, PTSIN[0], PTSIN[1], INTIN, CONTRL[3], op == 241, 0, 0, 0,
                           op == 241 && CONTRL[1] > 1 ? PTSIN + 2 : NULL);
        } else {
            pclm(d);
            c_setpal(d, w->t.color & 0xff, d->pal[w->t.color & 0xff]);
            hs(d, "\033*v"); hn(d, w->t.color & 0xff); hs(d, "S");     /* text in this colour */
            printer_text(w, PTSIN[0], PTSIN[1], INTIN, CONTRL[3], 0);
        }
        d->dirty = 1;
        return;
    case 109:
    case 121:
        c_begin(d);
        c_cpyfm(w, pb, op == 121);
        d->dirty = 1;
        return;
    case 105:   /* v_get_pixel: nothing to read back */
        INTOUT[0] = INTOUT[1] = 0; CONTRL[4] = 2;
        return;
    }
    if (xg_text_op(w, pb)) return;
    if (ga_op(a, w, pb)) return;
    pdf_builtin_query(w, pb);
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
    INTOUT[13] = w->ncol;           /* 2: black and white; PCL 5c: 256 */
    INTOUT[35] = w->ncol > 2;       /* colour */
    INTOUT[14] = 10;
    for (i = 0; i < 10; i++) INTOUT[15 + i] = (s16)(i + 1);
    INTOUT[25] = 3; INTOUT[26] = 0; INTOUT[27] = 3; INTOUT[28] = 3; INTOUT[29] = 3;
    INTOUT[30] = 0; INTOUT[31] = 3; INTOUT[32] = 0; INTOUT[33] = 3; INTOUT[34] = 2;
    INTOUT[36] = w->ncol > 2 ? 2 : 1;   /* outline text at any angle on PCL 5c, else 90 degree steps */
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
    if (d->pts) xos_free(d->pts);
    if (d->cst) xos_free(d->cst);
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
    if (w->kind == WK_PCLC) {
        /* vectors: any resolution, no page bitmap */
        int i;
        d->color = 1;
        dpi = xg_cfg.pdfdpi;
        d->sd.s.w = (int)muldiv(wmm, dpi, 254);
        d->sd.s.h = (int)muldiv(hmm, dpi, 254);
        for (i = 0; i < 256; i++) {
            if (i < 16) { d->pal[i][0] = c_defpal[i][0]; d->pal[i][1] = c_defpal[i][1]; d->pal[i][2] = c_defpal[i][2]; }
            else d->pal[i][0] = d->pal[i][1] = d->pal[i][2] = (s16)(1000 - (i - 16) * 1000 / 239);
        }
        wd = d->sd.s.w; ht = d->sd.s.h;
        paper_code(xg_cfg.paper, &lx300);
        d->lx = (int)muldiv(lx300, dpi, 300);       /* the logical page stays where it is */
        goto opened;
    }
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
opened:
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
    w->ncol = d->color ? 256 : 2;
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

/* v_bit_image on the page bitmap: scaled to the box, opaque; colour
 * images are dithered (4x4 ordered) by brightness */
static void m_bit_image(Wk *w, VDIPB *pb)
{
    PclDev *d = (PclDev *)w->xdev;
    static const u8 bayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
    Surf *s = &d->sd.s;
    char fn[XG_PATHLEN];
    ImgRd *r;
    u8 grey[256];
    s32 i, n = CONTRL[3] - 5, y, dy, dx, px, py, dw, dh, x0, x1;
    int col, rep;
    if (n <= 0) return;
    for (i = 0; i < n && i < XG_PATHLEN - 1; i++) fn[i] = (char)INTIN[5 + i];
    fn[i] = 0;
    r = img_open(fn);
    if (!r) return;
    col = r->planes > 1 && r->planes <= 8;
    img_place(r, PTSIN, INTIN, &px, &py, &dw, &dh);
    if (dw <= 0 || dh <= 0) { img_close(r); return; }
    soft_clip(&d->sd, w);
    /* brightness 0-255 of each pixel value (ITU-R 601 weights) */
    if (col) for (i = 0; i < 256; i++) {
        s32 R, G, B;
        if (r->npal) { R = r->pal[i * 3]; G = r->pal[i * 3 + 1]; B = r->pal[i * 3 + 2]; }
        else if (i < 16) { R = d->sd.a.pal[i][0] * 255 / 1000; G = d->sd.a.pal[i][1] * 255 / 1000;
                           B = d->sd.a.pal[i][2] * 255 / 1000; }
        else R = G = B = 0;
        grey[i] = (u8)((R * 299 + G * 587 + B * 114) / 1000);
    }
    x0 = XG_MAX(px, d->sd.cx0); x1 = XG_MIN(px + dw - 1, d->sd.cx1);
    y = 0; dy = 0;
    while (y < r->ht && dy < dh) {
        rep = img_next(r);
        for (;;) {
            if (rep > r->ht - y) rep = (int)(r->ht - y);
            /* the device rows whose source row falls in [y, y + rep) */
            while (dy < dh && muldiv(dy, r->ht, dh) < y + rep) {
                s32 ty = py + dy;
                if (ty >= d->sd.cy0 && ty <= d->sd.cy1) {
                    u8 *row = s->bits + ty * s->rb;
                    for (dx = x0; dx <= x1; dx++) {
                        s32 sx = muldiv(dx - px, r->wd, dw);
                        int on;
                        if (col) on = grey[r->ix[sx]] < bayer[(ty & 3) * 4 + (dx & 3)] * 16 + 8;
                        else on = (r->line[sx >> 3] >> (7 - (sx & 7))) & 1;
                        if (on) row[dx >> 3] |= (u8)(0x80 >> (dx & 7));
                        else row[dx >> 3] &= (u8)~(0x80 >> (dx & 7));
                    }
                }
                dy++;
            }
            y += rep;
            if (!r->eof || y >= r->ht) break;
            img_blank(r); rep = (int)(r->ht - y);     /* the rest is background */
        }
    }
    img_close(r);
}

/* ---------------- dispatcher ---------------- */

void pcl_vdi(Wk *w, VDIPB *pb)
{
    PclDev *d = (PclDev *)w->xdev;
    int op = CONTRL[0];
    CONTRL[2] = 0;
    CONTRL[4] = 0;
    if (!d) return;
    if (d->color) {
        pclc_vdi(w, pb);
        if (op == 2) { dev_free(d); w->xdev = NULL; wk_free(w); }
        return;
    }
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
        case 23: m_bit_image(w, pb); d->dirty = 1; break;              /* v_bit_image */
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
