/* SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) 2026 Francis C Bullen - see LICENSE
 */
/* pcstubs.c - XGDOS's metafile and memory devices (and the software
 * renderer they use) aren't in the PC build: they'd cost conventional
 * memory a DOS machine is short of. Its PDF printer is (pdf.c). These keep
 * the VDI layer's calls to the others harmless.
 */
#include "vdi.h"
#include "text.h"
#include "soft.h"
#undef int

/* the PDF printer asks this only of memory workstations, which there aren't */
long soft_sysfont_metrics(Wk *w, struct TxtMetrics *m) { (void)w; (void)m; return 0; }   /* int is long in XGDOS's headers (XG_INT32) */
void meta_open(Wk *w, VDIPB *pb) { (void)w; pb->contrl[6] = 0; }
void meta_vdi(Wk *w, VDIPB *pb) { (void)w; (void)pb; }
void mem_open(Wk *w, VDIPB *pb) { (void)w; pb->contrl[6] = 0; }
long mem_open_virtual(Wk *phys, VDIPB *pb) { (void)phys; (void)pb; return 0; }
void mem_vdi(Wk *w, VDIPB *pb) { (void)w; (void)pb; }
