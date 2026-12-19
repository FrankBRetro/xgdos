/* SPDX-License-Identifier: GPL-2.0-only
 * Copyright (c) 2026 Francis C Bullen - see LICENSE
 *
 * prncap.c - PRNCAP.PRG: what programs send to the printer, in files.
 *
 * An AUTO folder program for plain TOS (1.02 or later). Everything sent
 * to the printer port - Bconout(0), Cprnout, Fwrite to PRN:, GDOS printer
 * drivers, the desktop's screen dump (Alt-Help) - goes into
 * C:\PRNCAP\PRNnnnnn.RAW instead (or as well, with PASS=1), one file a
 * print job: a new file after a pause of GAP seconds. The printer is
 * always "ready", so nothing waits for one that isn't there.
 *
 * Optional settings in \AUTO\PRNCAP.INF or \PRNCAP.INF on the boot drive:
 *   FOLDER=C:\PRNCAP\     where the files go (made if missing)
 *   BUFFER=512            KB of memory to hold the data until it's written
 *   GAP=5                 seconds of quiet that end a print job
 *   PASS=0                1: send it on to the real printer as well
 *
 * Files are written when GEMDOS or the AES/VDI is called while GEMDOS
 * isn't busy and no interrupt is running (see hooks.S) - the desktop
 * drawing anything will do. Not with MiNT, MultiTOS or MagiC, which PRNCAP
 * leaves alone.
 */

typedef unsigned char  u8;
typedef short          s16;
typedef unsigned short u16;
typedef long           s32;
typedef unsigned long  u32;

typedef struct {
    u8  *p_lowtpa, *p_hitpa, *p_tbase;
    s32  p_tlen;
    u8  *p_dbase;
    s32  p_dlen;
    u8  *p_bbase;
    s32  p_blen;
} BASEPAGE;

s32 xtrap1(void *args, s32 bytes);
s32 xtrap14(void *args, s32 bytes);
char pc_stack[2048];

/* hooks.S */
extern u32 pc_wpos, pc_rpos, pc_size, pc_lost, pc_first, pc_last;
extern u8 *pc_buf;
extern u8 pc_pass, pc_job;
extern void *pc_old_out, *pc_old_lst, *pc_old_ost, *pc_old_lsto, *pc_old_trap1, *pc_old_trap2;
void pc_out(void), pc_lst(void), pc_ost(void), pc_lsto(void), pc_trap1(void), pc_trap2(void);

/* ----------------------------------------------------------- the OS */

#define PK struct __attribute__((packed))
static s32 Cconws(const char *s) { PK { s16 op; const char *s; } a = { 0x09, s }; return xtrap1(&a, sizeof a); }
static s32 Dcreate(const char *p) { PK { s16 op; const char *p; } a = { 0x39, p }; return xtrap1(&a, sizeof a); }
static s32 Fcreate(const char *n) { PK { s16 op; const char *n; s16 at; } a = { 0x3c, n, 0 }; return xtrap1(&a, sizeof a); }
static s32 Fopen(const char *n, s16 m) { PK { s16 op; const char *n; s16 m; } a = { 0x3d, n, m }; return xtrap1(&a, sizeof a); }
static s32 Fclose(s16 h) { PK { s16 op; s16 h; } a = { 0x3e, h }; return xtrap1(&a, sizeof a); }
static s32 Fread(s16 h, s32 n, void *b) { PK { s16 op; s16 h; s32 n; void *b; } a = { 0x3f, h, n, b }; return xtrap1(&a, sizeof a); }
static s32 Fwrite(s16 h, s32 n, const void *b) { PK { s16 op; s16 h; s32 n; const void *b; } a = { 0x40, h, n, b }; return xtrap1(&a, sizeof a); }
static s32 Fseek(s32 off, s16 h, s16 how) { PK { s16 op; s32 off; s16 h; s16 how; } a = { 0x42, off, h, how }; return xtrap1(&a, sizeof a); }
static s32 Ptermres(s32 keep, s16 rc) { PK { s16 op; s32 k; s16 rc; } a = { 0x31, keep, rc }; return xtrap1(&a, sizeof a); }
static s32 Pterm(s16 rc) { PK { s16 op; s16 rc; } a = { 0x4c, rc }; return xtrap1(&a, sizeof a); }
static s32 Supexec(s32 (*f)(void)) { PK { s16 op; s32 (*f)(void); } a = { 38, f }; return xtrap14(&a, sizeof a); }

void *memset(void *d, int c, unsigned long n) { u8 *p = d; while (n--) *p++ = (u8)c; return d; }
void *memcpy(void *d, const void *s, unsigned long n) { u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }

static int slen(const char *s) { int n = 0; while (s[n]) n++; return n; }
static void scpy(char *d, const char *s) { while ((*d++ = *s++) != 0) ; }
static void scat(char *d, const char *s) { scpy(d + slen(d), s); }
static int scmp(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a - *b; }
static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }

static void num(char *d, u32 v, int width)      /* width 0: as long as it is */
{
    char t[12];
    int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v || n < width);
    while (n) *d++ = t[--n];
    *d = 0;
}

/* ----------------------------------------------------------- settings */

static char folder[128];
static u32  gap_ticks = 5 * 200;            /* _hz_200 ticks */
static u32  bufkb = 512;
static int  bootdrv;
static int  tosver;
static int  multitask;                      /* MiNT or MagiC is there */

/* MiNT or MagiC (loaded since, too): then PRNCAP writes nothing (supervisor) */
static int multitasking(void)
{
    u32 *jar = *(u32 **)0x5a0;
    if (jar)
        for (; jar[0]; jar += 2)
            if (jar[0] == 0x4D694E54UL || jar[0] == 0x4D616758UL)     /* MiNT, MagX */
                return 1;
    return 0;
}

static s32 read_sys(void)                   /* (supervisor) */
{
    u8 *sys = *(u8 **)0x4f2;
    bootdrv = *(s16 *)0x446;
    tosver = *(u16 *)(*(u8 **)(sys + 8) + 2);   /* os_beg's version */
    multitask = multitasking();
    return 0;
}

static void settings(void)
{
    static char buf[512];
    static const char *const where[2] = { "\\AUTO\\PRNCAP.INF", "\\PRNCAP.INF" };
    char path[40];
    s32 n = -1;
    int i, k;
    folder[0] = (char)('A' + bootdrv);
    scpy(folder + 1, ":\\PRNCAP\\");
    for (k = 0; k < 2 && n < 0; k++) {
        s32 h;
        path[0] = (char)('A' + bootdrv);
        path[1] = ':';
        scpy(path + 2, where[k]);
        h = Fopen(path, 0);
        if (h >= 0) {
            n = Fread((s16)h, sizeof buf - 1, buf);
            Fclose((s16)h);
        }
    }
    if (n <= 0)
        return;
    buf[n] = 0;
    for (i = 0; buf[i]; ) {
        char key[12], val[128];
        int kn = 0, vn = 0;
        while (buf[i] == ' ' || buf[i] == '\t' || buf[i] == '\r' || buf[i] == '\n')
            i++;
        while (buf[i] && buf[i] != '=' && buf[i] != '\r' && buf[i] != '\n')
            if (kn < 11) key[kn++] = (char)upper(buf[i++]); else i++;
        key[kn] = 0;
        if (buf[i] == '=')
            i++;
        while (buf[i] && buf[i] != '\r' && buf[i] != '\n')
            if (vn < 120) val[vn++] = buf[i++]; else i++;
        while (vn && (val[vn - 1] == ' ' || val[vn - 1] == '\t'))
            vn--;
        val[vn] = 0;
        if (!key[0] || key[0] == '#' || key[0] == ';')
            continue;
        if (!vn)
            continue;
        if (!scmp(key, "FOLDER")) {
            scpy(folder, val);
            if (folder[slen(folder) - 1] != '\\')
                scat(folder, "\\");
        } else {
            u32 v = 0;
            for (k = 0; val[k] >= '0' && val[k] <= '9'; k++)
                v = v * 10 + (u32)(val[k] - '0');
            if (!scmp(key, "BUFFER") && v >= 16)
                bufkb = v;
            else if (!scmp(key, "GAP") && v >= 1)
                gap_ticks = v * 200;
            else if (!scmp(key, "PASS"))
                pc_pass = (u8)(v != 0);
        }
    }
}

/* ------------------------------------------------------- writing out */

static char fname[160];
static u32  next_no;                        /* 0: not looked for yet */
static u32  job_last;                       /* _hz_200 of the job's last byte */
static u32  lost_told;

static void make_name(u32 no)
{
    scpy(fname, folder);
    scat(fname, "PRN");
    num(fname + slen(fname), no, 5);
    scat(fname, ".RAW");
}

/* a new print job: the next PRNnnnnn.RAW that isn't there yet */
static int new_job(void)
{
    s32 h;
    if (!next_no) {
        char d[128];
        int n;
        scpy(d, folder);
        n = slen(d);
        if (n > 3 && d[n - 1] == '\\')
            d[n - 1] = 0;
        Dcreate(d);                         /* (fine if it is there) */
        next_no = 1;
    }
    for (; next_no < 100000; next_no++) {
        make_name(next_no);
        h = Fopen(fname, 0);
        if (h < 0)
            break;
        Fclose((s16)h);
    }
    h = Fcreate(fname);
    if (h < 0)
        return 0;
    Fclose((s16)h);
    next_no++;
    return 1;
}

static void note_lost(void)
{
    char line[200];
    s32 h;
    u32 lost = pc_lost;
    if (lost == lost_told)
        return;
    scpy(line, folder);
    scat(line, "PRNCAP.LOG");
    h = Fopen(line, 1);
    if (h < 0)
        h = Fcreate(line);
    if (h < 0)
        return;
    Fseek(0, (s16)h, 2);
    scpy(line, fname);
    scat(line, ": ");
    num(line + slen(line), lost - lost_told, 0);
    scat(line, " bytes lost (the buffer was full: BUFFER= in PRNCAP.INF)\r\n");
    Fwrite((s16)h, slen(line), line);
    Fclose((s16)h);
    lost_told = lost;
}

/* hooks.S, at a GEMDOS or AES/VDI call while GEMDOS isn't busy (in
   supervisor mode, on the caller's stack) */
void pc_flush(void)
{
    u32 now = *(volatile u32 *)0x4ba;
    u32 w = pc_wpos, r = pc_rpos, size = pc_size, avail;
    s32 h;
    if (multitask || multitasking()) {
        multitask = 1;
        return;
    }
    avail = w >= r ? w - r : size - r + w;
    if (!avail) {                           /* quiet long enough: the job ends */
        if (pc_job && now - job_last > gap_ticks)
            pc_job = 0;
        return;
    }
    /* still coming: wait for more, unless a lot is waiting */
    if (avail < 16384 && now - pc_last < 200 && avail < size / 2)
        return;
    if (pc_job && (s32)(pc_first - job_last) > (s32)gap_ticks)
        pc_job = 0;                         /* a pause before this data */
    if (!pc_job) {
        if (!new_job()) {
            pc_rpos = w;                    /* nowhere to write: let it go */
            return;
        }
        pc_job = 1;
    }
    h = Fopen(fname, 1);
    if (h >= 0) {
        Fseek(0, (s16)h, 2);
        if (w >= r)
            Fwrite((s16)h, w - r, pc_buf + r);
        else {
            Fwrite((s16)h, size - r, pc_buf + r);
            if (w)
                Fwrite((s16)h, w, pc_buf);
        }
        Fclose((s16)h);
    }
    pc_rpos = w;
    job_last = pc_last;
    if (pc_lost != lost_told)
        note_lost();
}

/* ------------------------------------------------------------ install */

static s32 install(void)                    /* (supervisor) */
{
    void **xcostat0 = (void **)0x55e, **xconout0 = (void **)0x57e;
    void **lsto = (void **)0x506, **lst = (void **)0x50a;
    void **trap1 = (void **)0x84, **trap2 = (void **)0x88;
    pc_old_ost = *xcostat0;  *xcostat0 = (void *)pc_ost;
    pc_old_out = *xconout0;  *xconout0 = (void *)pc_out;
    pc_old_lsto = *lsto;     *lsto = (void *)pc_lsto;
    pc_old_lst = *lst;       *lst = (void *)pc_lst;
    pc_old_trap1 = *trap1;   *trap1 = (void *)pc_trap1;
    pc_old_trap2 = *trap2;   *trap2 = (void *)pc_trap2;
    return 0;
}

void pc_main(BASEPAGE *bp)
{
    char t[200];
    u8 *buf;
    u32 size;
    Supexec(read_sys);
    Cconws("\r\nPRNCAP: printer output to files\r\n");
    if (multitask) {
        Cconws("  not with MiNT or MagiC - not installed\r\n");
        Pterm(1);
    }
    if (tosver < 0x0102) {
        Cconws("  needs TOS 1.02 or later - not installed\r\n");
        Pterm(1);
    }
    settings();
    size = bufkb * 1024;
    buf = (u8 *)(((u32)(bp->p_bbase + bp->p_blen) + 3) & ~3UL);
    if (buf + size + 8192 > bp->p_hitpa) {
        Cconws("  not enough memory for the buffer - not installed\r\n");
        Pterm(1);
    }
    pc_buf = buf;
    pc_size = size;
    pc_wpos = pc_rpos = 0;
    Supexec(install);
    scpy(t, "  to ");
    scat(t, folder);
    scat(t, "PRNnnnnn.RAW, ");
    num(t + slen(t), bufkb, 0);
    scat(t, " KB buffer");
    scat(t, pc_pass ? ", and to the printer\r\n" : "\r\n");
    Cconws(t);
    Ptermres((s32)(buf + size - (u8 *)bp), 0);
}
