/* SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) 2026 Francis C Bullen - see LICENSE
 *
 * hooks.S - PRNCAP.PRG: start-up, the printer hooks and the trap hooks.
 *
 * The printer side (BIOS xconout/xcostat for device 0, and the screen
 * dump's prv_lst/prv_lsto) only puts bytes in a ring buffer: it may run
 * inside the BIOS or from the VBL interrupt (Alt-Help). Files are written
 * only from pc_flush(), called when trap #1 (GEMDOS) or trap #2 (AES/VDI)
 * is entered while GEMDOS isn't running (pc_tdepth: every GEMDOS call that
 * returns is followed in and out) and no interrupt is (IPL 3 or lower).
 * That includes the AES and the ROM desktop, which call GEMDOS and the VDI
 * in supervisor mode - so a screen dump is written as soon as the desktop
 * draws anything.
 */
#ifdef __ELF__
#define C(x) x
#else
#define C(x) _##x
#endif

    .text
    .globl  C(_start)
C(_start):
    move.l  4(%sp),%a0              /* basepage */
    lea     C(pc_stack)+2048,%sp
    move.l  %a0,-(%sp)
    jsr     C(pc_main)
    clr.w   -(%sp)                  /* (pc_main ends in Ptermres or Pterm) */
    trap    #1

/* long xtrap1(void *args, long bytes) / xtrap14: copy the argument block
   to the stack and trap; D3/A3 keep our stack (GEMDOS may change D0-D2,
   A0-A2) */
    .globl  C(xtrap1)
C(xtrap1):
    movem.l %d3/%a3,-(%sp)
    move.l  12(%sp),%a0
    move.l  16(%sp),%d0
    move.l  %sp,%a3
    add.l   %d0,%a0
1:  move.w  -(%a0),-(%sp)
    subq.l  #2,%d0
    bgt.s   1b
    trap    #1
    move.l  %a3,%sp
    movem.l (%sp)+,%d3/%a3
    rts

    .globl  C(xtrap14)
C(xtrap14):
    movem.l %d3/%a3,-(%sp)
    move.l  12(%sp),%a0
    move.l  16(%sp),%d0
    move.l  %sp,%a3
    add.l   %d0,%a0
1:  move.w  -(%a0),-(%sp)
    subq.l  #2,%d0
    bgt.s   1b
    trap    #14
    move.l  %a3,%sp
    movem.l (%sp)+,%d3/%a3
    rts

/* ------------------------------------------------- printer output */

/* one byte into the ring: D0.b the byte. Only this code moves pc_wpos,
   only pc_flush() moves pc_rpos, so no locking is needed. */
store:
    movem.l %d1-%d2/%a0,-(%sp)
    move.l  C(pc_wpos),%d1
    move.l  %d1,%d2
    addq.l  #1,%d2
    cmp.l   C(pc_size),%d2
    bcs.s   1f
    moveq   #0,%d2
1:  cmp.l   C(pc_rpos),%d2          /* full: the byte is lost */
    bne.s   2f
    addq.l  #1,C(pc_lost)
    bra.s   3f
2:  cmp.l   C(pc_rpos),%d1          /* was empty: when this data began */
    bne.s   4f
    move.l  0x4ba,C(pc_first)
4:  move.l  C(pc_buf),%a0
    move.b  %d0,0(%a0,%d1.l)
    move.l  %d2,C(pc_wpos)
3:  move.l  0x4ba,C(pc_last)        /* _hz_200 */
    movem.l (%sp)+,%d1-%d2/%a0
    rts

/* the BIOS's output routine for device 0 (Bconout, Cprnout, GDOS
   drivers): the byte at 6(sp); returns -1 (sent) */
    .even
    .long   0x58425241              /* 'XBRA' */
    .long   0x50434150              /* 'PCAP' */
    .globl  C(pc_old_out)
C(pc_old_out):
    .long   0
    .globl  C(pc_out)
C(pc_out):
    move.w  6(%sp),%d0
    bsr     store
    tst.b   C(pc_pass)
    beq.s   1f
    move.l  C(pc_old_out),-(%sp)    /* and on to the printer */
    rts
1:  moveq   #-1,%d0
    rts

/* the screen dump's (Alt-Help) output vector prv_lst: the same */
    .even
    .long   0x58425241
    .long   0x50434150
    .globl  C(pc_old_lst)
C(pc_old_lst):
    .long   0
    .globl  C(pc_lst)
C(pc_lst):
    move.w  6(%sp),%d0
    bsr     store
    tst.b   C(pc_pass)
    beq.s   1f
    move.l  C(pc_old_lst),-(%sp)
    rts
1:  moveq   #-1,%d0
    rts

/* printer status (Bcostat(0), Cprnos, prv_lsto): always ready, unless
   the data goes on to a real printer too */
    .even
    .long   0x58425241
    .long   0x50434150
    .globl  C(pc_old_ost)
C(pc_old_ost):
    .long   0
    .globl  C(pc_ost)
C(pc_ost):
    tst.b   C(pc_pass)
    beq.s   1f
    move.l  C(pc_old_ost),-(%sp)
    rts
1:  moveq   #-1,%d0
    rts

    .even
    .long   0x58425241
    .long   0x50434150
    .globl  C(pc_old_lsto)
C(pc_old_lsto):
    .long   0
    .globl  C(pc_lsto)
C(pc_lsto):
    tst.b   C(pc_pass)
    beq.s   1f
    move.l  C(pc_old_lsto),-(%sp)
    rts
1:  moveq   #-1,%d0
    rts

/* ------------------------------------------------- the trap hooks */

/* a program enters GEMDOS: write out what's waiting first, if GEMDOS
   isn't busy; then, for calls that return, change the frame's return
   address so we see GEMDOS leave (pc_tdepth). Pterm, Ptermres, Pexec
   (the child runs meanwhile) and Super (it rewrites the frame) are passed
   on untouched. A GEMDOS call can't happen inside another, except through
   the critical error handler, which pc_tdepth also covers. */
    .even
    .long   0x58425241
    .long   0x50434150
    .globl  C(pc_old_trap1)
C(pc_old_trap1):
    .long   0
    .globl  C(pc_trap1)
C(pc_trap1):
    bsr     maybe_flush
    tst.b   C(pc_busy)              /* our own calls: not followed */
    bne.s   t1_pass
    movem.l %d0/%a0-%a1,-(%sp)      /* the frame is at 12(sp) */
    btst    #5,12(%sp)
    bne.s   1f
    move.l  %usp,%a0                /* from user mode: arguments on USP */
    bra.s   2f
1:  lea     12+6(%sp),%a0           /* from supervisor: after the frame */
    tst.w   0x59e                   /* _longframe (68010+) */
    beq.s   2f
    addq.l  #2,%a0
2:  move.w  (%a0),%d0               /* the function */
    beq.s   t1_untracked            /* Pterm0 */
    cmp.w   #0x20,%d0               /* Super */
    beq.s   t1_untracked
    cmp.w   #0x31,%d0               /* Ptermres */
    beq.s   t1_untracked
    cmp.w   #0x4b,%d0               /* Pexec */
    beq.s   t1_untracked
    cmp.w   #0x4c,%d0               /* Pterm */
    beq.s   t1_untracked
    move.w  C(pc_tdepth),%d0
    cmp.w   #8,%d0
    bcc.s   t1_untracked
    add.w   %d0,%d0
    add.w   %d0,%d0
    lea     C(pc_tpc),%a1
    move.l  12+2(%sp),0(%a1,%d0.w)  /* the caller's return address */
    lea     t1_back(%pc),%a0
    move.l  %a0,12+2(%sp)           /* GEMDOS returns to us instead */
    addq.w  #1,C(pc_tdepth)
t1_untracked:
    movem.l (%sp)+,%d0/%a0-%a1
t1_pass:
    move.l  C(pc_old_trap1),-(%sp)
    rts

/* GEMDOS is done (in the caller's mode, user or supervisor): on to the
   caller. D1, D2 and A0-A2 are GEMDOS's to change, D0 is its result. */
t1_back:
    subq.w  #1,C(pc_tdepth)
    move.w  C(pc_tdepth),%d1
    add.w   %d1,%d1
    add.w   %d1,%d1
    lea     C(pc_tpc),%a0
    move.l  0(%a0,%d1.w),-(%sp)
    rts

    .even
    .long   0x58425241
    .long   0x50434150
    .globl  C(pc_old_trap2)
C(pc_old_trap2):
    .long   0
    .globl  C(pc_trap2)
C(pc_trap2):
    bsr     maybe_flush
    move.l  C(pc_old_trap2),-(%sp)
    rts

/* 4(sp): the trap's exception frame (its SR first). Every register is
   kept: trap #2 takes its arguments in D0/D1. */
maybe_flush:
    tst.b   C(pc_busy)              /* our own GEMDOS calls */
    bne.s   9f
    tst.w   C(pc_tdepth)            /* GEMDOS is busy */
    bne.s   9f
    move.l  %d0,-(%sp)
    move.w  4+4(%sp),%d0            /* the caller's SR: in an interrupt? */
    and.w   #0x0700,%d0
    cmp.w   #0x0300,%d0
    movem.l (%sp)+,%d0              /* (movem: the flags stay) */
    bhi.s   9f
    movem.l %d0-%d2/%a0-%a2,-(%sp)
    move.l  C(pc_wpos),%d0          /* nothing waiting, no job open */
    cmp.l   C(pc_rpos),%d0
    bne.s   1f
    tst.b   C(pc_job)
    beq.s   8f
1:  st      C(pc_busy)
    jsr     C(pc_flush)
    sf      C(pc_busy)
8:  movem.l (%sp)+,%d0-%d2/%a0-%a2
9:  rts

    .data
    .globl  C(pc_wpos), C(pc_rpos), C(pc_size), C(pc_buf), C(pc_lost)
    .globl  C(pc_first), C(pc_last), C(pc_pass), C(pc_busy), C(pc_job)
    .even
C(pc_wpos):  .long 0
C(pc_rpos):  .long 0
C(pc_size):  .long 0
C(pc_buf):   .long 0
C(pc_lost):  .long 0
C(pc_first): .long 0
C(pc_last):  .long 0
C(pc_pass):  .byte 0
C(pc_busy):  .byte 0
C(pc_job):   .byte 0
    .even
    .globl  C(pc_tdepth), C(pc_tpc)
C(pc_tdepth): .word 0                /* GEMDOS calls in progress */
C(pc_tpc):   .long 0,0,0,0,0,0,0,0   /* their return addresses */
