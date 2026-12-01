/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (c) 2026 the XGDOS contributors - see LICENSE
 */
/* prntest.c - a printer test page for any GDOS (XGDOS, SpeedoGDOS, NVDI)
 *
 *   PRNTEST.PRG [device]      device 21 (the first printer) by default
 *
 * Everything is placed in millimetres from the paper's top left corner,
 * from the page size and pixel size the printer driver reports, so the
 * same page comes out on any printer and resolution:
 *   rulers on all four edges from 0 at the paper edge (where the ticks
 *   start is where the printer starts printing), corner crosses, a 100 mm
 *   scale bar; line types, widths and ends; markers; fill patterns and
 *   hatches; the 16 colours and grey and hue ramps; the VDI shapes; every
 *   font in its own face, a size ramp, effects, rotation, alignment and
 *   justified text; a bitmap copied at 1:1 and GEM .IMG files, one plane
 *   and colour, scaled.
 */
#include <gem.h>
#include <gemx.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <osbind.h>
#include <math.h>

static short h, um_x, um_y, pw, ph, ncol, nfonts;

/* vq_gdos as the GDOS answers it: '_FSM', '_SPD', ... (-2 = none) */
static long gdos_id(void)
{
    register long r __asm__("d0");
    __asm__ volatile("moveq #-2,d0\n\ttrap #2" : "=r"(r) : : "d1", "d2", "a0", "a1", "a2", "memory");
    return r;
}
static short fid[64];
static char fname[64][34];

/* tenths of a millimetre -> device pixels */
static short X(long mm10) { return (short)(mm10 * 100 / um_x); }
static short Y(long mm10) { return (short)(mm10 * 100 / um_y); }

static void line2(long x0, long y0, long x1, long y1)
{
    short p[4];
    p[0] = X(x0); p[1] = Y(y0); p[2] = X(x1); p[3] = Y(y1);
    v_pline(h, 2, p);
}

static void rect(long x0, long y0, long x1, long y1)
{
    short p[4];
    p[0] = X(x0); p[1] = Y(y0); p[2] = X(x1); p[3] = Y(y1);
    v_bar(h, p);
}

/* system font text at mm10 position, in points */
static void stext(long x, long y, int pt, const char *s)
{
    short d;
    vst_font(h, 1);
    vst_point(h, pt, &d, &d, &d, &d);
    v_gtext(h, X(x), Y(y), (char *)s);
}

/* outline (or any) font text, arbitrary size */
static void ftext(long x, long y, int font, int pt, const char *s)
{
    short d;
    vst_font(h, fid[font]);
    if (font > 0) { vst_arbpt(h, pt, &d, &d, &d, &d); v_ftext(h, X(x), Y(y), s); }
    else { vst_point(h, pt, &d, &d, &d, &d); v_gtext(h, X(x), Y(y), (char *)s); }
}

static void heading(long x, long y, const char *s)
{
    vst_effects(h, 1);
    ftext(x, y, nfonts > 1 ? 1 : 0, 11, s);
    vst_effects(h, 0);
}

/* ---------------- rulers, crosses, scale ---------------- */

static void rulers(void)
{
    long W = (long)pw * um_x / 100, H = (long)ph * um_y / 100, m;   /* paper in mm10 */
    short d;
    char b[8];
    vsl_type(h, 1); vsl_width(h, 1); vsl_color(h, 1);
    vst_alignment(h, 1, 5, &d, &d);   /* centred, top */
    for (m = 0; m <= W; m += 10) {          /* top and bottom, every mm */
        long t = m % 100 == 0 ? 40 : m % 50 == 0 ? 25 : 15;
        line2(m, 0, m, t); line2(m, H, m, H - t);
        if (m % 100 == 0 && m) { sprintf(b, "%ld", m / 10); stext(m, 45, 7, b); }
    }
    vst_alignment(h, 0, 2, &d, &d);   /* left, half line */
    for (m = 0; m <= H; m += 10) {          /* left and right */
        long t = m % 100 == 0 ? 40 : m % 50 == 0 ? 25 : 15;
        line2(0, m, t, m); line2(W, m, W - t, m);
        if (m % 100 == 0 && m) { sprintf(b, "%ld", m / 10); stext(45, m, 7, b); }
    }
    vst_alignment(h, 0, 0, &d, &d);
    {   /* corner crosses 10 mm in from each corner */
        static const int cx[2] = { 0, 1 }, cy[2] = { 0, 1 };
        int i, j;
        for (i = 0; i < 2; i++) for (j = 0; j < 2; j++) {
            long x = cx[i] ? W - 100 : 100, y = cy[j] ? H - 100 : 100;
            line2(x - 40, y, x + 40, y); line2(x, y - 40, x, y + 40);
            v_arc(h, X(x), Y(y), X(30), 0, 3600);
        }
    }
    {   /* 100 mm scale bar at the bottom */
        long x0 = (W - 1000) / 2, y = H - 140, k;
        short e;
        vsf_interior(h, 1); vsf_color(h, 1);
        for (k = 0; k < 10; k++) {
            vsf_interior(h, k & 1 ? 0 : 1); vsf_perimeter(h, 1);
            rect(x0 + k * 100, y, x0 + (k + 1) * 100, y + 20);
        }
        vst_alignment(h, 1, 0, &e, &e);
        stext(W / 2, y - 20, 7, "This bar should measure 100 mm. The ruler ticks start where the printer starts printing.");
        vst_alignment(h, 0, 0, &e, &e);
    }
}

/* ---------------- lines and markers ---------------- */

static void lines(long x, long y)
{
    static const char *nm[7] = { "solid", "long dash", "dot", "dash dot", "dash", "dash dot dot", "user" };
    long mm[4] = { 0, 3, 10, 20 };   /* widths in mm10, 0 = one pixel */
    short d;
    int i;
    heading(x, y, "Lines");
    vsl_udsty(h, (short)0xCCF0);
    for (i = 0; i < 7; i++) {
        vsl_type(h, i + 1); vsl_width(h, 1);
        line2(x, y + 50 + i * 35, x + 450, y + 50 + i * 35);
        stext(x + 470, y + 60 + i * 35, 7, nm[i]);
    }
    vsl_type(h, 1);
    for (i = 0; i < 4; i++) {
        char b[24];
        short wpx = mm[i] ? X(mm[i]) : 1;
        vsl_width(h, wpx);
        vsl_ends(h, i == 2 ? 1 : i == 3 ? 2 : 0, i == 2 ? 1 : i == 3 ? 2 : 0);
        line2(x + 20, y + 320 + i * 45, x + 430, y + 320 + i * 45);
        sprintf(b, i ? "%ld.%ld mm%s" : "1 pixel", mm[i] / 10, mm[i] % 10,
                i == 2 ? ", arrows" : i == 3 ? ", round" : "");
        stext(x + 470, y + 330 + i * 45, 7, b);
    }
    vsl_ends(h, 0, 0); vsl_width(h, 1);
    (void)d;
}

static void markers(long x, long y)
{
    short p[2], d;
    int i, s;
    heading(x, y, "Markers");
    vsm_color(h, 1);
    for (s = 0; s < 2; s++) {
        vsm_height(h, Y(s ? 60 : 25));
        for (i = 0; i < 6; i++) {
            vsm_type(h, i + 1);
            p[0] = X(x + 30 + i * 90); p[1] = Y(y + 60 + s * 80);
            v_pmarker(h, 1, p);
        }
    }
    (void)d;
}

/* ---------------- fills and colours ---------------- */

static void fills(long x, long y)
{
    int i;
    char b[8];
    heading(x, y, "Fill patterns and hatches");
    vsf_color(h, 1); vsf_perimeter(h, 1);
    for (i = 0; i < 36; i++) {
        long cx = x + (i % 12) * 75, cy = y + 40 + (i / 12) * 95;
        if (i < 24) { vsf_interior(h, 2); vsf_style(h, i + 1); }
        else { vsf_interior(h, 3); vsf_style(h, i - 23); }
        rect(cx, cy, cx + 65, cy + 55);
        sprintf(b, "%c%d", i < 24 ? 'P' : 'H', i < 24 ? i + 1 : i - 23);
        stext(cx, cy + 80, 6, b);
    }
}

static void colours(long x, long y)
{
    int i;
    char b[8];
    short rgb[3];
    heading(x, y, "Colours");
    vsf_interior(h, 1); vsf_perimeter(h, 1);
    for (i = 0; i < 16 && i < ncol; i++) {
        vsf_color(h, i);
        rect(x + i * 50, y + 40, x + i * 50 + 45, y + 100);
        sprintf(b, "%d", i);
        stext(x + i * 50 + 8, y + 125, 7, b);
    }
    if (ncol >= 56) {           /* grey and hue ramps on colours 16..55 */
        vsf_perimeter(h, 0);
        for (i = 0; i < 20; i++) {
            rgb[0] = rgb[1] = rgb[2] = (short)(i * 1000 / 19);
            vs_color(h, 16 + i, rgb);
            vsf_color(h, 16 + i);
            rect(x + i * 40, y + 150, x + i * 40 + 40, y + 200);
        }
        for (i = 0; i < 20; i++) {  /* red, yellow, green, cyan, blue, magenta */
            int seg = i * 6 / 20, f = (i * 6 % 20) * 1000 / 20;
            static const short r[7] = { 1000, 1000, 0, 0, 0, 1000, 1000 }, g[7] = { 0, 1000, 1000, 1000, 0, 0, 0 },
                               bl[7] = { 0, 0, 0, 1000, 1000, 1000, 0 };
            rgb[0] = (short)(r[seg] + (r[seg + 1] - r[seg]) * f / 1000);
            rgb[1] = (short)(g[seg] + (g[seg + 1] - g[seg]) * f / 1000);
            rgb[2] = (short)(bl[seg] + (bl[seg + 1] - bl[seg]) * f / 1000);
            vs_color(h, 36 + i, rgb);
            vsf_color(h, 36 + i);
            rect(x + i * 40, y + 205, x + i * 40 + 40, y + 255);
        }
        vsf_perimeter(h, 1);
    } else stext(x, y + 180, 7, "(fewer than 56 colours: no ramps)");
}

/* ---------------- shapes ---------------- */

static void shapes(long x, long y)
{
    short p[20];
    int i;
    heading(x, y, "Shapes");
    vsl_color(h, 1); vsl_width(h, 1); vsl_type(h, 1);
    vsf_perimeter(h, 1); vsf_interior(h, 1);
    vsf_color(h, 2); v_circle(h, X(x + 100), Y(y + 130), X(80));
    vsf_color(h, 3); v_ellipse(h, X(x + 280), Y(y + 130), X(90), Y(60));
    vsl_width(h, X(3) | 1);             /* outlines 0.3 mm, as visible as the fills */
    v_arc(h, X(x + 470), Y(y + 130), X(80), 300, 2400);
    vsl_width(h, 1);
    vsf_color(h, 4); v_pieslice(h, X(x + 660), Y(y + 130), X(80), 450, 3150);
    vsl_width(h, X(3) | 1);
    v_ellarc(h, X(x + 100), Y(y + 330), X(80), Y(50), 0, 2700);
    vsl_width(h, 1);
    vsf_color(h, 5); v_ellpie(h, X(x + 280), Y(y + 330), X(80), Y(50), 900, 3600);
    p[0] = X(x + 380); p[1] = Y(y + 280); p[2] = X(x + 520); p[3] = Y(y + 380);
    vsl_width(h, X(3) | 1);
    v_rbox(h, p);
    vsl_width(h, 1);
    vsf_color(h, 6);
    p[0] = X(x + 545); p[1] = Y(y + 280); p[2] = X(x + 685); p[3] = Y(y + 380);
    v_rfbox(h, p);
    for (i = 0; i < 10; i++) {      /* five-pointed star, even-odd */
        int a = i * 360, r = i & 1 ? 25 : 60;
        double ra = a * 3.14159265 / 1800.0;
        p[2 * i] = X(x + 800 + (long)(r * sin(ra)));
        p[2 * i + 1] = Y(y + 330 - (long)(r * cos(ra)));
    }
    vsf_color(h, 7); v_fillarea(h, 10, p);
    {   /* what each one is: the arcs are open on purpose */
        static const struct { short dx, dy; const char *a, *b; } lb[9] = {
            { 100, 250, "v_circle", "" }, { 280, 250, "v_ellipse", "" },
            { 470, 250, "v_arc", "30-240\370" }, { 660, 250, "v_pieslice", "45-315\370" },
            { 100, 420, "v_ellarc", "0-270\370" }, { 280, 420, "v_ellpie", "90-360\370" },
            { 450, 420, "v_rbox", "" }, { 615, 420, "v_rfbox", "" }, { 800, 420, "v_fillarea", "" } };
        short d;
        vst_alignment(h, 1, 0, &d, &d);
        for (i = 0; i < 9; i++) {
            stext(x + lb[i].dx, y + lb[i].dy, 6, lb[i].a);
            if (*lb[i].b) stext(x + lb[i].dx, y + lb[i].dy + 25, 6, lb[i].b);
        }
        vst_alignment(h, 0, 0, &d, &d);
    }
}

/* ---------------- text ---------------- */

static void text(long x, long y)
{
    short d, ext[8];
    int i, f = nfonts > 1 ? 1 : 0;
    char b[80];
    static const short sizes[9] = { 6, 8, 10, 12, 16, 20, 28, 36, 48 };
    long yy, xx;
    heading(x, y, "Fonts");
    vst_color(h, 1);
    yy = y + 60;
    for (i = 0; i < nfonts && i < 10; i++) {
        sprintf(b, "%d  %.32s  \x84\x94\x81\x9e", fid[i], fname[i]);
        ftext(x, yy, i, 10, b);
        yy += 46;
    }
    yy = y + 550;
    heading(x, yy, "Sizes");
    xx = x;
    for (i = 0; i < 9; i++) {
        sprintf(b, "%d", sizes[i]);
        ftext(xx, yy + 180, f, sizes[i], "Ag");
        stext(xx, yy + 220, 6, b);
        xx += sizes[i] * 6 + 40;
    }
    yy += 280;
    heading(x, yy, "Effects"); yy += 60;
    {
        static const char *en[6] = { "normal", "bold", "light", "italic", "underlined", "outlined" };
        xx = x;
        for (i = 0; i < 6; i++) {
            vst_effects(h, i ? 1 << (i - 1) : 0);
            ftext(xx, yy, f, 14, en[i]);
            vqt_f_extent(h, en[i], ext);
            xx += (long)(ext[2] - ext[0]) * um_x / 100 + 60;
        }
        vst_effects(h, 0);
        yy += 40;
        for (i = 0; i < 6; i++) {   /* the same in the system font */
            vst_effects(h, i ? 1 << (i - 1) : 0);
            stext(x + i * 250, yy + 20, 10, en[i]);
        }
        vst_effects(h, 0);
    }
    (void)d;
}

static void rotation(long x, long y)
{
    int a;
    short d;
    heading(x - 550, y - 200, "Rotation and alignment");
    for (a = 0; a < 3600; a += 300) {
        vst_rotation(h, a);
        ftext(x, y, nfonts > 1 ? 1 : 0, 9, "     rotated");
    }
    vst_rotation(h, 0);
    vsl_color(h, 3);
    line2(x - 20, y, x + 20, y); line2(x, y - 20, x, y + 20);
    vsl_color(h, 1);
    {   /* alignment against a marked point */
        static const char *an[3] = { "left", "centre", "right" };
        int i;
        long ax = x - 380, ay = y - 140;
        vsl_color(h, 2); line2(ax, ay - 45, ax, ay + 110); vsl_color(h, 1);
        for (i = 0; i < 3; i++) {
            vst_alignment(h, i, 0, &d, &d);
            ftext(ax, ay + i * 45, nfonts > 1 ? 1 : 0, 11, an[i]);
        }
        vst_alignment(h, 0, 0, &d, &d);
    }
}

static void justified(long x, long y)
{
    static const char t[] = "Justified: these words are spread out to exactly 80 mm.";
    short d;
    heading(x, y, "Justified");
    vst_font(h, fid[nfonts > 1 ? 1 : 0]);
    vst_arbpt(h, 10, &d, &d, &d, &d);
    v_justified(h, X(x), Y(y + 60), (char *)t, X(800), 1, 0);
    vsl_color(h, 2);
    line2(x, y + 75, x, y + 95); line2(x + 800, y + 75, x + 800, y + 95);
    vsl_color(h, 1);
}

/* ---------------- bitmaps ---------------- */

#define BW 64
static unsigned short bmp[BW * BW / 16];

static void make_rings(void)
{
    int x, y;
    memset(bmp, 0, sizeof bmp);
    for (y = 0; y < BW; y++)
        for (x = 0; x < BW; x++) {
            int dx = x - BW / 2, dy = y - BW / 2, r2 = dx * dx + dy * dy;
            int ring = 0, k;
            for (k = 0; k * k <= r2; k++) ring = k;
            if ((ring / 4) & 1 || x == 0 || y == 0 || x == BW - 1 || y == BW - 1)
                bmp[y * (BW / 16) + x / 16] |= (unsigned short)(0x8000 >> (x & 15));
        }
}

static void put16(FILE *f, int v) { fputc((v >> 8) & 255, f); fputc(v & 255, f); }

/* a GEM .IMG: the rings (one plane), or 16 colour bars with an XIMG palette */
static int write_img(const char *fn, int colour)
{
    FILE *f = fopen(fn, "wb");
    int planes = colour ? 4 : 1, w = colour ? 128 : BW, ht = colour ? 32 : BW, rb = w / 8, y, p, x;
    static const short pal[16][3] = {
        {1000,1000,1000},{0,0,0},{1000,0,0},{0,1000,0},{0,0,1000},{0,1000,1000},{1000,1000,0},{1000,0,1000},
        {750,750,750},{500,500,500},{500,0,0},{0,500,0},{0,0,500},{0,500,500},{500,500,0},{500,0,500} };
    if (!f) return 0;
    put16(f, 1); put16(f, colour ? 8 + 3 + 48 : 8); put16(f, planes); put16(f, 1);
    put16(f, 85); put16(f, 85); put16(f, w); put16(f, ht);
    if (colour) {
        fputs("XIMG", f); put16(f, 0);
        for (p = 0; p < 16; p++) { put16(f, pal[p][0]); put16(f, pal[p][1]); put16(f, pal[p][2]); }
    }
    for (y = 0; y < ht; y++)
        for (p = 0; p < planes; p++) {
            fputc(0x80, f); fputc(rb, f);           /* a literal run of the whole row */
            for (x = 0; x < rb; x++) {
                unsigned char v = 0;
                if (colour) {
                    int bit;
                    for (bit = 0; bit < 8; bit++) {
                        int c = (x * 8 + bit) / 8;  /* 16 bars of 8 pixels */
                        if ((c >> p) & 1) v |= (unsigned char)(0x80 >> bit);
                    }
                } else v = (unsigned char)(x & 1 ? bmp[y * 4 + x / 2] & 255 : bmp[y * 4 + x / 2] >> 8);
                fputc(v, f);
            }
        }
    fclose(f);
    return 1;
}

static void bitmaps(long x, long y)
{
    MFDB src, dst;
    short p[8], c[2] = { 1, 0 };
    char b[64];
    heading(x, y, "Bitmaps");
    make_rings();
    src.fd_addr = bmp; src.fd_w = BW; src.fd_h = BW; src.fd_wdwidth = BW / 16;
    src.fd_stand = 0; src.fd_nplanes = 1; src.fd_r1 = src.fd_r2 = src.fd_r3 = 0;
    memset(&dst, 0, sizeof dst);
    p[0] = 0; p[1] = 0; p[2] = BW - 1; p[3] = BW - 1;
    p[4] = X(x); p[5] = Y(y + 40); p[6] = p[4] + BW - 1; p[7] = p[5] + BW - 1;
    vrt_cpyfm(h, MD_TRANS, p, &src, &dst, c);
    sprintf(b, "1:1, %ld.%ld mm", (long)BW * um_x / 1000, (long)BW * um_x / 100 % 10);
    stext(x, y + 150, 6, b);
    if (write_img("PRNTEST1.IMG", 0)) {
        p[0] = X(x + 250); p[1] = Y(y + 40); p[2] = X(x + 400); p[3] = Y(y + 190);
        v_bit_image(h, "PRNTEST1.IMG", 1, 0, 0, 0, 0, p);
        stext(x + 250, y + 220, 6, ".IMG, 15 mm");
    }
    if (write_img("PRNTEST2.IMG", 1)) {
        p[0] = X(x + 450); p[1] = Y(y + 40); p[2] = X(x + 850); p[3] = Y(y + 140);
        v_bit_image(h, "PRNTEST2.IMG", 0, 0, 0, 0, 0, p);
        stext(x + 450, y + 170, 6, "colour .IMG, 40 x 10 mm");
    }
}

/* ---------------- main ---------------- */

int main(int argc, char **argv)
{
    short wi[11], wo[57], i, d;
    int dev = argc > 1 ? atoi(argv[1]) : 21;
    char b[160];
    long W, H;

    appl_init();
    if (gdos_id() == -2) { form_alert(1, "[3][No GDOS is installed.][ Quit ]"); appl_exit(); return 1; }
    for (i = 0; i < 10; i++) wi[i] = 1;
    wi[0] = (short)dev; wi[10] = 2;
    v_opnwk(wi, &h, wo);
    if (h <= 0) {
        sprintf(b, "[3][Device %d did not open.|Is it in ASSIGN.SYS?][ Quit ]", dev);
        form_alert(1, b); appl_exit(); return 1;
    }
    pw = wo[0] + 1; ph = wo[1] + 1; um_x = wo[3]; um_y = wo[4]; ncol = wo[13];
    nfonts = (short)(wo[10] + vst_load_fonts(h, 0));
    if (nfonts > 64) nfonts = 64;
    for (i = 0; i < nfonts; i++) {
        fid[i] = vqt_name(h, i + 1, fname[i]);
        fname[i][32] = 0;
    }
    W = (long)pw * um_x / 100; H = (long)ph * um_y / 100;

    rulers();
    vst_color(h, 1);
    ftext(200, 250, nfonts > 1 ? 1 : 0, 26, "GDOS printer test page");
    sprintf(b, "Device %d: %d x %d pixels of %d x %d um (%ld dpi), page %ld.%ld x %ld.%ld mm",
            dev, pw, ph, um_x, um_y, (25400L + um_x / 2) / um_x, W / 10, W % 10, H / 10, H % 10);
    stext(200, 310, 7, b);
    sprintf(b, "%d colours, %d fonts, GDOS id %08lx", ncol, nfonts, (unsigned long)gdos_id());
    stext(200, 345, 7, b);

    lines(200, 410);
    markers(1150, 410);
    colours(1150, 630);
    fills(200, 920);
    shapes(1100, 920);
    text(200, 1350);
    rotation(1720, 1620);
    justified(200, 2380);
    bitmaps(1100, 2360);

    v_updwk(h);
    v_clswk(h);
    Fdelete("PRNTEST1.IMG");
    Fdelete("PRNTEST2.IMG");
    form_alert(1, "[1][The test page has been printed.][ OK ]");
    appl_exit();
    (void)d;
    return 0;
}
