/*
 * test_ssflip.c -- supersampling with triple buffering by panning
 * (2026-12-28) and by ChangeScreenBuffer (2026-12-30), and what stands beside
 * it: the library's own card.c, cardflip.c, cardwait.c, cardmem.c, rglss.c,
 * rglread.c and the core on a model of the board.
 *
 * The model: video RAM with an allocator behind Picasso96's calls; a command
 * processor that takes the ring's packets one by one, each at its time, and
 * draws them (r200sim); a CRTC whose beam runs, whose offset ScrollVPort
 * writes and a blank takes; a clock every wait of the library reads. The
 * registers are plain memory, brought up to date whenever the clock is read.
 *
 * Every picture carries its number. Asked of every frame that is shown:
 * whole, unchanged while the beam goes through it, none drawn into
 * meanwhile, in their order. Asked of the ring: a wait for the blank only
 * in the flush that draws into the third. Asked of ChangeScreenBuffer: no
 * DBufInfo used again with a message out, none before the last switch's
 * DispMessage (csb), nothing drawn into a buffer before its SafeMessage.
 * Asked of glFinish: three blanks later the last frame is on show.
 *
 * The library keeps pointers in longwords (tag lists): program, heap and
 * stack must lie below 4 GB (-no-pie, a stack of our own): Linux alone.
 */

#ifndef __linux__

#include <stdio.h>
int main(void)
{
    printf("test_ssflip: runs on Linux only, not run\n");
    return 0;
}

#else

#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <ucontext.h>

#include "libmock.h"
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "backend.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "card.h"
#include "cardflip.h"
#include "rglint.h"
#include "r200reg.h"
#include "r2pm4.h"
#include "r2cp.h"
#include "r200sim.h"
#include "testkit.h"

/* (built against a library from before CARD_FLIP_RESOLVE, to see what it
 * failed: 0 everywhere) */
#ifndef CARD_FLIP_RESOLVE
#define CARD_FLIP_RESOLVE 0x80000000UL
#define CARD_FLIP_DIRECT  1UL
#define CARD_RESOLVE(k)   ((LONG) (k)->flip_on < 0)
#define CARD_DIRECT(k)    ((LONG) (k)->flip_on > 0)
#endif

static int verbose;

/* --- time, the CRTC, the command processor ------------------------------------------------ */

#define FB          0x10000000UL        /* MC_FB_LOCATION */
#define VRAM_SIZE   (48UL << 20)
#define AP_SIZE     0x08000000UL
#define NEVER       1e30

static UBYTE vram[VRAM_SIZE] __attribute__((aligned(4096)));
static UBYTE seen[VRAM_SIZE] __attribute__((aligned(4096)));    /* a locked bitmap as the 68k reads it */
static ULONG mmio[0x10000 / 4];
#define REG(r)      mmio[(r) / 4]
static struct Sim sim;

static double now;                      /* us */
static double T_ = 16667.0;             /* the refresh, us */
static ULONG disp_lines = 480, tot_lines = 525;
static ULONG latch_late;                /* the offset taken at the blank's end, not its start */

static struct Screen *scr;              /* the GL screen, NULL none */
static struct Screen wb;
static struct IntuitionBase ibase;
struct IntuitionBase *IntuitionBase = &ibase;

/* what the program does, for the checks */
static double cost_draw = 300.0, cost_resolve = 1500.0;     /* a draw's time on the engine */
static ULONG watch;                     /* the display is panned or switched: look at what it shows */
static ULONG tears, changed, gaps, back, broken, stray, midwait, latewait, shown_n;
static ULONG reused, ungated, unsafe;   /* ChangeScreenBuffer's rules broken */
static ULONG shown_id;                  /* the number last shown, ~0 none */
static double vwait_max;

struct Write { ULONG gpu; double t0, t1; };
#define NWRITE 64
static struct Write wr[NWRITE];
static ULONG wr_n;

static struct
{
    ULONG on;
    ULONG gpu, size, rptr, wptr;
    double t;                           /* when it takes the next packet */
    double kicked;                      /* the last write to CP_RB_WPTR */
    double eng;                         /* the engine is busy until */
    ULONG trig;                         /* CRTC_GUI_TRIG_VLINE */
    ULONG waited;                       /* this flush waited for the blank, no draw into the screen yet */
    ULONG vwaits;
} cp;

static struct
{
    ULONG n;                            /* pictures begun */
    ULONG inside;                       /* the beam is in the picture */
    ULONG reg, on_show;                 /* CRTC_OFFSET as written; as taken */
    double t0;                          /* the picture's start */
} crt = { 0, 1, 0, 0, 0.0 };

static ULONG Swap(ULONG v)
{
    return (v >> 24) | ((v >> 8) & 0xff00U) | ((v << 8) & 0xff0000U) | (v << 24);
}

static double PicTime(void) { return T_ * (double) disp_lines / (double) tot_lines; }
static ULONG LineAt(double t)
{
    double f;

    f = t / T_;
    f -= (double) (long) f;
    return (ULONG) (f * (double) tot_lines);
}
static double BeamNext(void)            /* the picture's end, or the next one's start */
{
    return crt.inside ? crt.t0 + PicTime() : crt.t0 + T_;
}

/* --- a picture and its number ------------------------------------------------------------- */

#define IDS 32
static ULONG W, H;                      /* the program's size */
static ULONG depth = 32;
static ULONG Grey(ULONG id) { return id * 255 / 31; }       /* as r200sim reads five bits */
static ULONG Rgb(ULONG id, ULONG other)
{
    ULONG g;

    g = other ? 255 : 0;
    return (Grey(id) << 16) | (g << 8) | Grey(IDS - 1 - id);
}

static BOOL Near(ULONG a, ULONG b, ULONG by)
{
    ULONG i;
    int d;

    for (i = 0; i < 24; i += 8)
    {
        d = (int) ((a >> i) & 255) - (int) ((b >> i) & 255);
        if (d > (int) by || d < -(int) by)
            return FALSE;
    }
    return TRUE;
}

static struct Rgl ctx;
#define K (&ctx.rad)
#define X ((GLcontext) &ctx)
#define core (ctx.core)

/* the picture at gpu, the screen's size: number id, its left half one
 * colour, its right the other, a block of the other at the bottom left. The
 * edges run through the middle of a pixel where supersampling has two
 * samples there: that pixel is the mean */
static BOOL Picture(ULONG gpu, ULONG pitch, ULONG id)
{
    ULONG a, b, m, x, half, f, rx2, ry2;

#define PIX(x, y) Sim_Pixel(&sim, gpu, pitch, f, (x), H - 1 - (y))
    f = K->show_format;
    a = Rgb(id, 0);
    b = Rgb(id, 1);
    m = (a & 0xff00ffUL) | 0x8000UL;
    half = W / 2;
    rx2 = (K->width == 2 * K->show_w);
    ry2 = (K->height == 2 * K->show_h);
    if (PIX(0, H - 1) != a || PIX(half - 1, H / 2) != a || PIX(half + 1, H / 2) != b || PIX(W - 1, 0) != b
        || PIX(W - 1, H - 1) != b || PIX(0, 0) != b || PIX(15, 7) != b || PIX(0, 9) != a || PIX(17, 0) != a)
        return FALSE;
    x = PIX(half, H / 2);
    if (rx2 ? !Near(x, m, 8) : x != b)
        return FALSE;
    x = PIX(3, 8);
    return ry2 ? Near(x, m, 8) : (BOOL) (x == a);
}

static ULONG IdAt(ULONG gpu, ULONG pitch)
{
    return ((Sim_Pixel(&sim, gpu, pitch, K->show_format, 0, 0) >> 16) & 255) >> 3;
}

static ULONG ScreenPitch(void) { return scr->RastPort.BitMap->w; }

static BOOL Drawn(ULONG gpu)            /* something was drawn there since the open */
{
    ULONG i;

    for (i = 0; i < NWRITE && i < wr_n; i++)
        if (wr[i].gpu == gpu)
            return TRUE;
    return FALSE;
}

static ULONG scan_id;                   /* the number of the picture being shown, ~0 not looked at */

static void ScanStart(void)
{
    ULONG id;

    scan_id = ~0U;
    if (!watch || scr == NULL || ibase.FirstScreen != scr || !Drawn(crt.on_show))
        return;
    id = IdAt(crt.on_show, ScreenPitch());
    if (!Picture(crt.on_show, ScreenPitch(), id))
    {
        broken++;
        if (verbose)
            printf("  broken: 0x%08lx at %.0f, id %lu\n", (unsigned long) crt.on_show, now, (unsigned long) id);
        return;
    }
    scan_id = id;
    shown_n++;
    if (shown_id != ~0U && id != shown_id && id != (shown_id + 1) % IDS)
        gaps++;
    if (shown_id != ~0U && (id + IDS - shown_id) % IDS > IDS / 2)
        back++;                         /* an older one than before */
    shown_id = id;
}

static void ScanEnd(double t)
{
    ULONG i;

    if (!watch || scr == NULL || ibase.FirstScreen != scr)
        return;
    for (i = 0; i < NWRITE && i < wr_n; i++)
        if (wr[i].gpu == crt.on_show && wr[i].t0 < t && wr[i].t1 > crt.t0)
        {
            tears++;
            if (verbose)
                printf("  tear: 0x%08lx drawn %.0f..%.0f, shown %.0f..%.0f\n", (unsigned long) wr[i].gpu, wr[i].t0,
                       wr[i].t1, crt.t0, t);
        }
    if (scan_id != ~0U && !Picture(crt.on_show, ScreenPitch(), scan_id))
        changed++;
}

static void BeamStep(void)
{
    double t;

    t = BeamNext();
    if (crt.inside)
    {
        ScanEnd(t);
        crt.inside = 0;
        if (!latch_late)
            crt.on_show = crt.reg;
        return;
    }
    if (latch_late)
        crt.on_show = crt.reg;
    crt.inside = 1;
    crt.n++;
    crt.t0 = (double) crt.n * T_;
    ScanStart();
}

static void Period(double us)           /* a mode with another refresh, no screen open */
{
    CHECK(scr == NULL);
    T_ = us;
    crt.n = (ULONG) (now / T_) + 1;
    now = crt.t0 = (double) crt.n * T_;
    crt.inside = 1;
}

/* one packet of the ring, at cp.t */
static struct BitMap *BmAt(ULONG gpu);
static BOOL OnScreen(struct BitMap *bm);
static BOOL Unsafe(struct BitMap *bm, double t);
static void Post(void);
static void CpStep(void)
{
    ULONG *ring;
    ULONG h, len, i, reg, v, tris, gpu, line;
    double t0, t;
    struct BitMap *bm;

    ring = (ULONG *) (void *) (vram + (cp.gpu - FB));
    h = Swap(ring[cp.rptr]);
    len = (R2_PKT_TYPE(h) == 2) ? 1 : 2 + R2_PKT_COUNT(h);
    CHECK(cp.rptr + len <= cp.size);
    tris = sim.tris;
    if (R2_PKT_TYPE(h) == 0)
        for (i = 0; i + 1 < len; i++)
        {
            reg = R2_PKT0_ONE_REG_WR(h) ? R2_PKT0_REG(h) : R2_PKT0_REG(h) + 4 * i;
            v = Swap(ring[cp.rptr + 1 + i]);
            if (reg == R_CRTC_GUI_TRIG_VLINE)
                cp.trig = v;
            else if (reg == R_WAIT_UNTIL)
            {
                if ((v & (R_WAIT_3D_IDLECLEAN | R_WAIT_2D_IDLECLEAN)) && cp.t < cp.eng)
                    cp.t = cp.eng;
                if (v & R_WAIT_CRTC_VLINE)
                {
                    line = LineAt(cp.t);
                    CHECK(cp.trig & R_TRIG_VLINE_INV);
                    cp.vwaits++;
                    cp.waited = watch;
                    if (cp.t - cp.kicked > 200.0)
                        latewait += watch;      /* not first in its part of the ring */
                    if (line >= (cp.trig & 0x7ff) && line < ((cp.trig >> 16) & 0x7ff))
                    {
                        t = (double) (long) (cp.t / T_) * T_ + PicTime();
                        if (t - cp.t > vwait_max)
                            vwait_max = t - cp.t;
                        cp.t = t;
                    }
                }
            }
            else if (reg == R_SCRATCH_REG2)
            {
                REG(reg) = v;
                midwait += cp.waited;           /* waited, and nothing went into the screen */
                cp.waited = 0;
            }
            else if (reg == R_PP_TFACTOR_0)
                REG(reg) = v;
        }
    Sim_Run(&sim, ring + cp.rptr, len);
    if (sim.tris != tris)
    {
        gpu = sim.reg[R_RB3D_COLOROFFSET / 4];
        bm = BmAt(gpu);
        t0 = (cp.t > cp.eng) ? cp.t : cp.eng;
        if (bm == NULL || (bm != K->b[CARD_TARGET].bm && !OnScreen(bm)))
            stray++;
        else if (OnScreen(bm))
        {
            unsafe += Unsafe(bm, t0);
            cp.waited = 0;
            cp.eng = t0 + (CARD_DIRECT(K) ? cost_draw : cost_resolve);
            i = wr_n++ % NWRITE;
            wr[i].gpu = gpu;
            wr[i].t0 = t0;
            wr[i].t1 = cp.eng;
        }
        else
            cp.eng = t0 + cost_draw;
    }
    cp.rptr = (cp.rptr + len) & (cp.size - 1);
    cp.t += 0.2;
}

/* everything up to t, in its order */
static void To(double t)
{
    double c, b;

    if (cp.on && REG(R_CP_RB_WPTR) != cp.wptr)
    {
        cp.wptr = REG(R_CP_RB_WPTR);
        cp.kicked = now;
        if (cp.t < now)
            cp.t = now;
    }
    for (;;)
    {
        c = (cp.on && cp.rptr != cp.wptr) ? cp.t : NEVER;
        b = BeamNext();
        if (c <= b && c <= t)
            CpStep();
        else if (b <= t)
            BeamStep();
        else
            break;
    }
    if (t > now)
        now = t;
    REG(R_CP_RB_RPTR) = cp.rptr;
    REG(0x0210) = LineAt(now) << 16;            /* CRTC_VLINE_CRNT_VLINE */
    REG(R_CRTC_OFFSET) = crt.reg;
    REG(R_RBBM_STATUS) = (cp.rptr != cp.wptr || cp.eng > now) ? R_RBBM_ACTIVE : 64UL;
    Post();
}

static BOOL Busy(void) { return (BOOL) ((cp.on && cp.rptr != cp.wptr) || cp.eng > now); }

static void Helper(void);
static void IdleWait(void)              /* the 3D engine done: a Picasso96 lock, ScrollVPort */
{
    ULONG i;

    To(now);
    for (i = 0; Busy() && i < 1000000; i++)
        To((cp.eng > now && cp.eng < now + 50.0) ? cp.eng : now + 50.0);
    CHECK(!Busy());
}

/* --- src/r200/r2cp.h ---------------------------------------------------------------------- */

const ULONG R2Cp_Microcode[R2CP_UCODE_DWORDS];
void R2Cp_Save(const struct R2Hw *hw, struct R2CpSaved *s) { (void) hw; memset(s, 0, sizeof(*s)); }
BOOL R2Cp_InUse(const struct R2CpSaved *s) { (void) s; return FALSE; }
LONG R2Cp_Reclaim(const struct R2Hw *hw, struct R2CpSaved *s, ULONG us, ULONG *r) { (void) hw; (void) s; (void) us; (void) r; return R2_OK; }
LONG R2Cp_WaitIdle(const struct R2Hw *hw, ULONG us) { (void) hw; (void) us; IdleWait(); return R2_OK; }
void R2Cp_LoadMicrocode(const struct R2Hw *hw, const ULONG *u) { (void) hw; (void) u; }
ULONG R2Cp_CheckMicrocode(const struct R2Hw *hw, const ULONG *u) { (void) hw; (void) u; return 0; }
LONG R2Cp_Start(const struct R2Hw *hw, ULONG gpu, ULONG dw, ULONG flags)
{
    (void) hw;
    (void) flags;
    To(now);
    CHECK(!Busy());
    cp.on = 1;
    cp.gpu = gpu;
    cp.size = dw;
    cp.rptr = cp.wptr = 0;
    REG(R_CP_RB_RPTR) = REG(R_CP_RB_WPTR) = 0;
    return R2_OK;
}
LONG R2Cp_Stop(const struct R2Hw *hw, const struct R2CpSaved *s, ULONG us, ULONG *reset)
{
    (void) hw;
    (void) s;
    (void) us;
    IdleWait();
    cp.on = 0;
    *reset = 0;
    return R2_OK;
}

/* --- video RAM and Picasso96 --------------------------------------------------------------- */

#define NBM 24
static struct BitMap bms[NBM];
static struct Library p96lib;
static ULONG small_board;               /* the largest free block Picasso96 names, 0 the truth */
static ULONG room_left;                 /* ... this, less Intuition's two more screen buffers */
static ULONG no_tall;                   /* a screen three times as tall does not open */
static ULONG no_buffer;                 /* AllocScreenBuffer's call of this number (1 .. 3) fails */
static ULONG visitor;                   /* a window keeps the screen open */
/* Intuition's screen: what SA_Depth it was asked for, the deepest it opens
 * (24: no alpha bits), a format of its own instead of the mode's, a screen
 * buffer (1, 2) in another format; the mode's MaxDepth, 0 no answer, and
 * whether Picasso96 knows its colour bits */
static ULONG intui_asked, intui_max = 24, intui_odd, buffer_odd;
static ULONG dims = 24, colour_bits = 1;
static ULONG opens;                     /* screens opened */

static struct BitMap *BmAt(ULONG gpu)
{
    ULONG i;

    for (i = 0; i < NBM; i++)
        if (bms[i].live && bms[i].board && gpu >= FB + bms[i].off && gpu < FB + bms[i].off + bms[i].lost)
            return &bms[i];
    return NULL;
}

/* the first gap of size (rounded to 64 KB), ~0 none; the largest one */
static ULONG Place(ULONG size, ULONG *largest)
{
    ULONG at, end, i, found, big;

    found = ~0U;
    big = 0;
    for (at = 0; at < VRAM_SIZE; )
    {
        end = VRAM_SIZE;
        for (i = 0; i < NBM; i++)
            if (bms[i].live && bms[i].board && bms[i].off + bms[i].lost > at && bms[i].off < end)
                end = bms[i].off;
        if (end > at)
        {
            if (found == ~0U && size != 0 && end - at >= size)
                found = at;
            if (end - at > big)
                big = end - at;
        }
        for (i = 0; i < NBM; i++)
            if (bms[i].live && bms[i].board && bms[i].off == end)
                break;
        if (i == NBM)
            break;
        at = bms[i].off + bms[i].lost;
    }
    if (largest != NULL)
        *largest = big;
    return found;
}

/* (BitMap.lost: its size on the board, for this mock) */
static struct BitMap *Make(ULONG w, ULONG h, ULONG bpp)
{
    ULONG i, size;
    struct BitMap *b;

    for (i = 0; i < NBM && bms[i].live; i++)
        ;
    CHECK(i < NBM);
    b = &bms[i];
    memset(b, 0, sizeof(*b));
    b->w = (w * bpp + 63) / 64 * 64 / bpp;      /* a row: whole 64 bytes */
    b->h = h;
    b->bpp = bpp;
    size = (b->w * h * bpp + 0xffff) & ~0xffffU;
    b->off = Place(size, NULL);
    b->board = (b->off != ~0U);
    if (!b->board)
        b->off = 0;
    b->lost = size;
    b->live = 1;
    return b;
}

static void Gone(struct BitMap *b)
{
    if (b == NULL)
        return;
    CHECK(b->live);
    CHECK_INT(b->locks, 0);
    b->live = 0;
}

struct BitMap *AllocBitMap(ULONG w, ULONG h, ULONG d, ULONG flags, struct BitMap *friend)
{ (void) d; (void) flags; return Make(w, h, friend->bpp); }
void FreeBitMap(struct BitMap *b) { Gone(b); }
struct BitMap *p96AllocBitMap(ULONG w, ULONG h, ULONG d, ULONG flags, struct BitMap *friend, ULONG fmt)
{ (void) flags; (void) friend; (void) fmt; return Make(w, h, d / 8); }
void p96FreeBitMap(struct BitMap *b) { Gone(b); }
ULONG GetBitMapAttr(struct BitMap *b, ULONG a) { return a == BMA_HEIGHT ? b->h : a == BMA_WIDTH ? b->w : b->bpp * 8; }
ULONG p96GetBitMapAttr(struct BitMap *b, ULONG a)
{
    switch (a)
    {
        case P96BMA_WIDTH:          return b->w;
        case P96BMA_HEIGHT:         return b->h;
        case P96BMA_BYTESPERPIXEL:  return b->bpp;
        case P96BMA_BYTESPERROW:    return b->w * b->bpp;
        case P96BMA_ISP96:          return 1;
        case P96BMA_ISONBOARD:      return b->board;
        case P96BMA_RGBFORMAT:      return b->bpp == 2 ? RGBFB_R5G6B5PC : RGBFB_B8G8R8A8;
        case P96BMA_BOARDMEMBASE:   return (ULONG) (size_t) vram;
        case P96BMA_BOARDMEMIOBASE: return (ULONG) (size_t) mmio;
    }
    return 0;
}

LONG p96LockBitMap(struct BitMap *b, UBYTE *ri, ULONG size)
{
    struct RenderInfo *i;

    (void) size;
    CHECK(b->live);
    IdleWait();
    To(now + 15.0);
    i = (struct RenderInfo *) (void *) ri;
    i->Memory = vram + b->off;
    i->BytesPerRow = (WORD) (b->w * b->bpp);
    b->locks++;
    return 1;
}
void p96UnlockBitMap(struct BitMap *b, LONG lock) { if (lock != 0) b->locks--; CHECK(b->locks >= 0); }

/* rglread.c's lock (the Makefile gives it this name): the pixels as bytes,
 * as the 68k finds them */
LONG ReadLockBitMap(struct BitMap *b, UBYTE *ri, ULONG size)
{
    ULONG i;
    LONG lock;

    lock = p96LockBitMap(b, ri, size);
    for (i = 0; i < b->lost / 4; i++)
        ((ULONG *) (void *) (seen + b->off))[i] = Swap(((ULONG *) (void *) (vram + b->off))[i]);
    ((struct RenderInfo *) (void *) ri)->Memory = seen + b->off;
    return lock;
}

/* the modes: each size in both formats */
static const UWORD modes[][2] = { { 48, 32 }, { 64, 48 }, { 80, 60 }, { 96, 72 }, { 1280, 96 }, { 64, 1088 } };
#define NMODES (sizeof(modes) / sizeof(modes[0]))
#define MODE(i, bpp) (0x50001000UL + (i) * 16 + (bpp))
ULONG NextDisplayInfo(ULONG id)
{
    ULONG i;

    if (id == (ULONG) INVALID_ID)
        return MODE(0, 2);
    if ((id & 15) == 2)
        return id + 2;
    i = (id - 0x50001000UL) / 16 + 1;
    return i < NMODES ? MODE(i, 2) : (ULONG) INVALID_ID;
}
ULONG ModeNotAvailable(ULONG id) { (void) id; return 0; }
ULONG p96GetModeIDAttr(ULONG id, ULONG a)
{
    ULONG i;

    i = (id - 0x50001000UL) / 16;
    if (i >= NMODES)
        return 0;
    switch (a)
    {
        case P96IDA_WIDTH:          return modes[i][0];
        case P96IDA_HEIGHT:         return modes[i][1];
        case P96IDA_DEPTH:          return (id & 15) * 8;
        case P96IDA_ISP96:          return 1;
        case P96IDA_RGBFORMAT:      return (id & 15) == 2 ? RGBFB_R5G6B5PC : RGBFB_B8G8R8A8;
        case P96IDA_COMPATIBLEFORMATS: return RGBFF_R5G6B5PC;
        case P96IDA_BITSPERPIXEL:   return !colour_bits ? ~0U : (id & 15) == 2 ? 16 : 24;
    }
    return 0;
}
ULONG p96BestModeIDTagList(struct TagItem *t) { (void) t; return (ULONG) INVALID_ID; }
static struct ScreenBuffer sbs[3];
ULONG GetVPModeID(struct ViewPort *vp) { return vp->mode; }
void p96GetBoardDataTagList(ULONG board, struct TagItem *t)
{
    ULONG big;

    (void) board;
    (void) Place(0, &big);
    for (; t->ti_Tag != TAG_DONE; t++)
        if (t->ti_Tag == P96BD_ChipName)
            *(const char **) (size_t) t->ti_Data = "Radeon R200";
        else if (t->ti_Tag == P96BD_BoardName)
            *(const char **) (size_t) t->ti_Data = "model";
        else
            *(ULONG *) (size_t) t->ti_Data = (small_board != 0) ? small_board : (room_left == 0) ? big
                : room_left - (sbs[1].sb_BitMap != NULL ? sbs[1].sb_BitMap->lost : 0)
                            - (sbs[2].sb_BitMap != NULL ? sbs[2].sb_BitMap->lost : 0);
}

/* --- Intuition's screens and windows ------------------------------------------------------- */

static double safe_at[3];               /* screen buffer i was left: its SafeMessage comes then */
static struct Screen the_scr;
static struct RasInfo the_ras;
static struct Window the_win;

static struct Screen *ScreenOf(ULONG id, ULONG w, ULONG h)
{
    struct Screen *s;

    CHECK(scr == NULL);
    s = &the_scr;
    memset(s, 0, sizeof(*s));
    s->RastPort.BitMap = Make(w, h, id & 15);
    if (!s->RastPort.BitMap->board)
    {
        Gone(s->RastPort.BitMap);
        return NULL;
    }
    s->ViewPort.mode = id;
    s->ViewPort.RasInfo = &the_ras;
    the_ras.RxOffset = the_ras.RyOffset = 0;
    s->Width = (WORD) w;
    s->Height = (WORD) h;
    s->NextScreen = &wb;
    To(now + 1000.0);
    scr = s;
    ibase.FirstScreen = s;
    crt.reg = crt.on_show = FB + s->RastPort.BitMap->off;
    opens++;
    wr_n = 0;                           /* nothing drawn into this one */
    safe_at[0] = safe_at[1] = safe_at[2] = 0.0;
    shown_id = ~0U;
    scan_id = ~0U;
    return s;
}
static ULONG Tag(const struct TagItem *t, ULONG tag)
{
    for (; t->ti_Tag != TAG_DONE; t++)
        if (t->ti_Tag == tag)
            return t->ti_Data;
    return 0;
}
struct Screen *p96OpenScreenTagList(struct TagItem *t)
{
    ULONG h;

    h = Tag(t, P96SA_Height);
    if (no_tall && Tag(t, P96SA_DClip) != 0)
        return NULL;
    return ScreenOf(Tag(t, P96SA_DisplayID), Tag(t, P96SA_Width), h);
}
struct Screen *OpenScreenTagList(APTR ns, struct TagItem *t)
{
    struct Screen *s;

    (void) ns;
    intui_asked = Tag(t, SA_Depth);
    if (intui_asked > intui_max)
    {
        *(ULONG *) (size_t) Tag(t, SA_ErrorCode) = OSERR_TOODEEP;
        return NULL;
    }
    s = ScreenOf(Tag(t, SA_DisplayID), Tag(t, SA_Width), Tag(t, SA_Height));
    if (intui_odd)
        s->RastPort.BitMap->bpp ^= 6;       /* 2 for 4, 4 for 2 */
    return s;
}
BOOL CloseScreen(struct Screen *s)
{
    CHECK(s == scr);
    if (visitor)
        return FALSE;
    IdleWait();
    Gone(s->RastPort.BitMap);
    scr = NULL;
    ibase.FirstScreen = &wb;
    return TRUE;
}
BOOL p96CloseScreen(struct Screen *s) { return CloseScreen(s); }
struct Window *OpenWindowTagList(APTR nw, struct TagItem *t)
{
    (void) nw;
    /* Intuition opens none wider than its screen */
    if (Tag(t, WA_Width) > (ULONG) scr->Width || Tag(t, WA_Height) > (ULONG) scr->Height)
        return NULL;
    the_win.Width = (WORD) Tag(t, WA_Width);
    the_win.WScreen = scr;
    return &the_win;
}
struct Window *OpenWindowTags(APTR nw, ...) { (void) nw; return NULL; }
void CloseWindow(struct Window *w) { (void) w; }
void ModifyIDCMP(struct Window *w, ULONG f) { (void) w; (void) f; }
void SetPointer(struct Window *w, UWORD *p, WORD h, WORD wd, WORD x, WORD y) { (void) w; (void) p; (void) h; (void) wd; (void) x; (void) y; }
void ClearPointer(struct Window *w) { (void) w; }
struct Screen *LockPubScreen(STRPTR n) { (void) n; return NULL; }
void UnlockPubScreen(STRPTR n, struct Screen *s) { (void) n; (void) s; }
ULONG LockIBase(ULONG w) { (void) w; return 0; }
void UnlockIBase(ULONG l) { (void) l; }
LONG EasyRequest(struct Window *w, struct EasyStruct *es, ULONG *idcmp, ...) { (void) w; (void) es; (void) idcmp; return 0; }
void SetWindowTitles(struct Window *w, UBYTE *a, UBYTE *b) { (void) w; (void) a; (void) b; }

/* the pan: Radeon.card waits for the engine and writes the offset */
static ULONG pans;
void ScrollVPort(struct ViewPort *vp)
{
    CHECK(scr != NULL && vp == &scr->ViewPort);
    IdleWait();
    To(now + 300.0);
    crt.reg = FB + scr->RastPort.BitMap->off
            + (ULONG) vp->RasInfo->RyOffset * scr->RastPort.BitMap->w * scr->RastPort.BitMap->bpp;
    pans++;
    To(now + 80.0);
}

/* ChangeScreenBuffer: refused the next refuse times; returns at the blank that
 * took it, both messages msg_late refreshes later (Radeon.card: one, measured
 * 2026-11-13; 0: there already), or never */
static struct DBufInfo dbi[3];
static ULONG refuse, msg_late, msg_never;
static ULONG freed;                     /* FreeScreenBuffer calls */
#define NDUE 16
static struct { struct Message *m; struct MsgPort *p; double at; BOOL told; } due[NDUE];
static ULONG due_n;
static BOOL Out(struct Message *m)      /* sent or on its way, not taken yet */
{
    ULONG i;

    for (i = 0; i < due_n; i++)
        if (due[i].m == m)
            return TRUE;
    return FALSE;
}
static void Send(struct Message *m, double at)
{
    CHECK(due_n < NDUE && !Out(m));
    if (due_n == NDUE)
        return;
    due[due_n].m = m;
    due[due_n].p = m->mn_ReplyPort;
    due[due_n].told = FALSE;
    due[due_n++].at = at;
}
static void Post(void)                  /* what has come by now signals its port's task */
{
    ULONG i;

    for (i = 0; i < due_n; i++)
        if (!due[i].told && due[i].at <= now)
        {
            due[i].told = TRUE;
            Signal(due[i].p->mp_SigTask, 1UL << due[i].p->mp_SigBit);
        }
}
static BOOL Unsafe(struct BitMap *bm, double t)
{
    ULONG i;

    for (i = 0; i < 3; i++)
        if (sbs[i].sb_BitMap == bm && t < safe_at[i])
            return TRUE;
    return FALSE;
}
struct ScreenBuffer *AllocScreenBuffer(struct Screen *s, struct BitMap *bm, ULONG flags)
{
    ULONG i;

    (void) bm;
    for (i = 0; i < 3 && sbs[i].sb_BitMap != NULL; i++)
        ;
    CHECK(i < 3);
    if (no_buffer == i + 1)
        return NULL;
    sbs[i].sb_BitMap = (flags & SB_SCREEN_BITMAP) ? s->RastPort.BitMap
                                                  : Make((ULONG) s->Width, (ULONG) s->Height, s->RastPort.BitMap->bpp);
    if (i != 0 && i == buffer_odd)
        sbs[i].sb_BitMap->bpp ^= 6;
    memset(&dbi[i], 0, sizeof(dbi[i]));
    sbs[i].sb_DBufInfo = &dbi[i];
    return &sbs[i];
}
void FreeScreenBuffer(struct Screen *s, struct ScreenBuffer *sb)
{
    CHECK(!Out(&sb->sb_DBufInfo->dbi_SafeMessage) && !Out(&sb->sb_DBufInfo->dbi_DispMessage));
    if (sb->sb_BitMap != s->RastPort.BitMap)
        Gone(sb->sb_BitMap);
    sb->sb_BitMap = NULL;
    freed++;
}
static BOOL OnScreen(struct BitMap *bm)
{
    return (BOOL) (scr != NULL && (bm == scr->RastPort.BitMap || bm == sbs[0].sb_BitMap || bm == sbs[1].sb_BitMap
                                   || bm == sbs[2].sb_BitMap));
}
ULONG ChangeScreenBuffer(struct Screen *s, struct ScreenBuffer *sb)
{
    double at;
    ULONG i;

    if (refuse != 0)
    {
        refuse--;
        return FALSE;
    }
    reused += Out(&sb->sb_DBufInfo->dbi_SafeMessage) || Out(&sb->sb_DBufInfo->dbi_DispMessage);
    for (i = 0; i < 3; i++)
    {
        if (!K->flip->sm.pipe && Out(&dbi[i].dbi_DispMessage))
            ungated++;                  /* csb: the last switch not seen yet */
        if (sbs[i].sb_BitMap == s->RastPort.BitMap)
            safe_at[i] = NEVER;
    }
    IdleWait();
    crt.reg = FB + sb->sb_BitMap->off;
    do
        To(BeamNext());
    while (crt.on_show != crt.reg || !crt.inside);
    at = msg_never ? NEVER : now + (double) msg_late * T_;
    for (i = 0; i < 3; i++)
        if (sbs[i].sb_BitMap == s->RastPort.BitMap)
            safe_at[i] = at;
    s->RastPort.BitMap = sb->sb_BitMap;
    Send(&sb->sb_DBufInfo->dbi_SafeMessage, at);
    Send(&sb->sb_DBufInfo->dbi_DispMessage, at);
    pans++;
    return TRUE;
}
struct Message *GetMsg(struct MsgPort *p)
{
    ULONG i;
    struct Message *m;

    for (i = 0; i < due_n; i++)
        if (due[i].p == p && due[i].at <= now)
        {
            m = due[i].m;
            due_n--;
            memmove(due + i, due + i + 1, (due_n - i) * sizeof(due[0]));
            return m;
        }
    return NULL;
}

/* --- exec and dos: the clock, two tasks, the environment ------------------------------------ */

static struct ExecBase eb;
struct ExecBase *SysBase = &eb;
static struct Process me, help;         /* the program, cardflip.c's helper */
static struct Task *running = &me.pr_Task;
static ULONG sig_me, sig_help, sig_free = 0x00ff0000UL;
static ucontext_t uc_main, uc_test, uc_help;
static ULONG help_live, help_done;
static ULONG help_mask;
static char help_stack[256 << 10] __attribute__((aligned(16)));
static void (*help_entry)(void);
static ULONG io_out;                    /* the timer request SendIO started, */
static double io_end;                   /* ... until */

ULONG ReadEClock(struct EClockVal *ev)
{
    To(now + 1.0);
    ev->ev_hi = 0;
    ev->ev_lo = (ULONG) (unsigned long) (now * 0.709379);
    return 709379;
}
struct Task *FindTask(STRPTR n) { (void) n; return running; }

static void HelpMain(void)
{
    help_entry();
    help_done = 1;
    help_live = 0;
    running = &me.pr_Task;
    swapcontext(&uc_help, &uc_test);
}
struct Process *CreateNewProc(struct TagItem *t)
{
    help_entry = (void (*)(void)) (size_t) Tag(t, NP_Entry);
    getcontext(&uc_help);
    uc_help.uc_stack.ss_sp = help_stack;
    uc_help.uc_stack.ss_size = sizeof(help_stack);
    uc_help.uc_link = NULL;
    makecontext(&uc_help, HelpMain, 0);
    help_live = 1;
    help_mask = ~0U;
    sig_help = 1;                       /* it starts */
    return &help;
}
/* the helper's turn: whenever the program waits (it runs one below it) */
static void Helper(void)
{
    if (running != &me.pr_Task)
        return;
    while (help_live && (sig_help & help_mask) != 0)
    {
        running = &help.pr_Task;
        swapcontext(&uc_test, &uc_help);
    }
}
ULONG Wait(ULONG mask)
{
    ULONG got;

    if (running == &help.pr_Task)
    {
        sig_help &= ~1U;
        help_mask = mask;
        while ((sig_help & mask) == 0)
        {
            running = &me.pr_Task;
            swapcontext(&uc_help, &uc_test);
        }
        got = sig_help & mask;
        sig_help &= ~got;
        return got;
    }
    for (;;)
    {
        if (io_out && now >= io_end)
            sig_me |= 1UL << K->tport->mp_SigBit;
        if ((got = sig_me & mask) != 0)
            break;
        Helper();
        if ((sig_me & mask) == 0)
            To(now + 100.0);
    }
    sig_me &= ~got;
    return got;
}
void Signal(struct Task *t, ULONG mask)
{
    if (t == &help.pr_Task)
        sig_help |= mask;
    else
        sig_me |= mask;
}
static double slept;                    /* us the program slept on timer.device */
LONG DoIO(struct IORequest *r)
{
    struct timerequest *t;
    double end;

    t = (struct timerequest *) r;
    end = now + (double) t->tr_time.tv_secs * 1e6 + (double) t->tr_time.tv_micro + 60.0;
    slept += end - now;
    Helper();
    To(end > now ? end : now);
    return 0;
}
void SendIO(struct IORequest *r)
{
    struct timerequest *t;

    t = (struct timerequest *) r;
    io_out = 1;
    io_end = now + (double) t->tr_time.tv_micro;
}
struct IORequest *CheckIO(struct IORequest *r) { To(now + 1.0); return (!io_out || now >= io_end) ? r : NULL; }
void AbortIO(struct IORequest *r) { (void) r; io_end = now; }
LONG WaitIO(struct IORequest *r) { (void) r; if (io_out && now < io_end) To(io_end); io_out = 0; return 0; }
void Delay(LONG ticks)
{
    double end;

    /* the helper runs meanwhile, when a message comes in the middle too */
    for (end = now + (double) ticks * 20000.0; Helper(), now < end; )
        To(end - now > 1000.0 ? now + 1000.0 : end);
}
void WaitTOF(void) { To(BeamNext() + 1.0); }
BYTE AllocSignal(LONG n)
{
    ULONG i;

    (void) n;
    for (i = 0; i < 32; i++)
        if (sig_free & (1UL << i))
        {
            sig_free &= ~(1UL << i);
            if (running == &me.pr_Task)
                sig_me &= ~(1UL << i);
            else
                sig_help &= ~(1UL << i);
            return (BYTE) i;
        }
    return -1;
}
void FreeSignal(LONG n) { if (n >= 0) sig_free |= 1UL << n; }
static struct MsgPort ports[8];
static ULONG port_used;
struct MsgPort *CreateMsgPort(void)
{
    ULONG i;

    for (i = 0; port_used & (1U << i); i++)
        ;
    CHECK(i < 8);
    port_used |= 1U << i;
    ports[i].mp_SigTask = running;
    ports[i].mp_SigBit = (UBYTE) AllocSignal(-1);
    return &ports[i];
}
void DeleteMsgPort(struct MsgPort *p) { FreeSignal(p->mp_SigBit); port_used &= ~(1U << (p - ports)); }
static struct timerequest the_req;
static struct Device timer_dev;
struct IORequest *CreateIORequest(struct MsgPort *p, ULONG size) { (void) p; (void) size; memset(&the_req, 0, sizeof(the_req)); return &the_req.tr_node; }
void DeleteIORequest(struct IORequest *r) { (void) r; }
LONG OpenDevice(STRPTR n, ULONG u, struct IORequest *r, ULONG f) { (void) n; (void) u; (void) f; r->io_Device = &timer_dev; return 0; }
void CloseDevice(struct IORequest *r) { (void) r; }
struct Library *OpenLibrary(const char *n, ULONG v) { (void) n; (void) v; return &p96lib; }
void CloseLibrary(struct Library *l) { (void) l; }
void InitSemaphore(struct SignalSemaphore *s) { (void) s; }
static LONG held;
void ObtainSemaphore(struct SignalSemaphore *s) { (void) s; held++; }
void ReleaseSemaphore(struct SignalSemaphore *s) { (void) s; held--; CHECK(held >= 0); }
void AddIntServer(ULONG n, struct Interrupt *i) { (void) n; (void) i; }
void RemIntServer(ULONG n, struct Interrupt *i) { (void) n; (void) i; }
void Card_WdEntryStub(void) { }
void Disable(void) { }
void Enable(void) { }
void Forbid(void) { }
void Permit(void) { }
void WaitBlit(void) { }
LONG BltBitMap(struct BitMap *s, WORD sx, WORD sy, struct BitMap *d, WORD dx, WORD dy, WORD w, WORD h, UBYTE m, UBYTE k, UWORD *t)
{ (void) s; (void) sx; (void) sy; (void) d; (void) dx; (void) dy; (void) w; (void) h; (void) m; (void) k; (void) t; return 1; }
void BltBitMapRastPort(struct BitMap *s, WORD sx, WORD sy, struct RastPort *rp, WORD dx, WORD dy, WORD w, WORD h, UBYTE m)
{ (void) s; (void) sx; (void) sy; (void) rp; (void) dx; (void) dy; (void) w; (void) h; (void) m; }
void InitRastPort(struct RastPort *rp) { rp->BitMap = NULL; }
void p96RectFill(struct RastPort *rp, UWORD a, UWORD b, UWORD c, UWORD d, ULONG argb) { (void) rp; (void) a; (void) b; (void) c; (void) d; (void) argb; }
ULONG AvailMem(ULONG f) { (void) f; return 256UL << 20; }
struct DateStamp *DateStamp(struct DateStamp *d) { d->ds_Days = 1; d->ds_Minute = 0; d->ds_Tick = (LONG) (now / 20000.0); return d; }
ULONG GetDisplayInfoData(APTR h, UBYTE *b, ULONG s, ULONG t, ULONG id)
{
    (void) h;
    if (t != DTAG_DIMS || dims == 0)
        return 0;
    CHECK_INT(s, sizeof(struct DimensionInfo));
    ((struct DimensionInfo *) (void *) b)->MaxDepth = (UWORD) ((id & 15) == 2 ? (dims < 16 ? dims : 16) : dims);
    return s;
}
struct MsgPort *FindPort(STRPTR n) { (void) n; return NULL; }
void CurrentTime(ULONG *s, ULONG *us) { *s = 1; *us = 0; }
void CopyMem(const void *a, void *b, ULONG n) { memcpy(b, a, n); }

static LONG vecs;
APTR AllocVec(ULONG size, ULONG flags)
{
    APTR p;

    p = malloc(size);
    if (p == NULL)
        return NULL;
    CHECK((size_t) p + size < 0x100000000UL);
    memset(p, (flags & MEMF_CLEAR) ? 0 : 0xa5, size);
    vecs++;
    return p;
}
void FreeVec(APTR p) { if (p != NULL) vecs--; free(p); }
/* (the pointer's blank image, kept for good behind a public semaphore) */
APTR AllocMem(ULONG size, ULONG flags) { (void) flags; return calloc(1, size); }
void FreeMem(APTR p, ULONG size) { (void) size; free(p); }
static struct SignalSemaphore *named;
struct SignalSemaphore *FindSemaphore(STRPTR n) { (void) n; return named; }
void AddSemaphore(struct SignalSemaphore *s) { named = s; }

/* the environment (RadeonGL*) */
static const char *env_ss, *env_flip, *env_buf, *env_pri;
LONG GetVar(STRPTR name, STRPTR buf, LONG size, LONG flags)
{
    const char *n, *v;

    (void) flags;
    n = (const char *) name;
    v = strcmp(n, "RadeonGLSupersample") == 0 ? env_ss : strcmp(n, "RadeonGLFlip") == 0 ? env_flip
      : strcmp(n, "RadeonGLBuffers") == 0 ? env_buf : strcmp(n, "RadeonGLHelperPri") == 0 ? env_pri : NULL;
    if (v == NULL)
        return -1;
    strncpy((char *) buf, v, (size_t) size - 1);
    buf[size - 1] = 0;
    return (LONG) strlen((char *) buf);
}

static UBYTE file[160 * 120 * 3 + 64];
static ULONG file_len;
BPTR Open(STRPTR n, LONG m) { (void) n; file_len = 0; return m == MODE_NEWFILE; }
LONG Seek(BPTR f, LONG at, LONG m) { (void) f; (void) at; (void) m; return 0; }
LONG VFPrintf(BPTR f, STRPTR s, const void *a) { (void) f; (void) s; (void) a; return 0; }
LONG Close(BPTR f) { (void) f; return 1; }
LONG Write(BPTR f, const void *b, LONG n)
{
    (void) f;
    CHECK(file_len + (ULONG) n <= sizeof(file));
    memcpy(file + file_len, b, (size_t) n);
    file_len += (ULONG) n;
    return n;
}

/* --- the rest of the library ----------------------------------------------------------------- */

extern GLcontext Rgl_CurrentContext;
const char Rglc_Extensions[] = "GL_first GL_second";
static char log_[8192];
void Rgl_LogPut(struct LogOut *f, const char *s) { (void) f; strncat(log_, s, sizeof(log_) - strlen(log_) - 1); }
void Port_Flushed(void) { }
void Port_Refused(struct Rgl *r, ULONG n) { (void) r; (void) n; }
void Port_Live(struct Rgl *r) { (void) r; }
void Port_Count(void) { }
ULONG Port_List(char *o, ULONG l, ULONG *x) { (void) o; (void) l; *x = 0; return 0; }
void Rgl_VramLine(struct Rgl *r) { (void) r; }

/* --- the program --------------------------------------------------------------------------------- */

static ULONG check_on = 1, overlap = 1;
static ULONG buffers;                   /* mglChooseNumberOfBuffers: for the next context */
static ULONG frame_id;                  /* the number of the frame to draw next */
static LONG vecs_before;

static APTR EnvA(APTR e, ULONG n) { (void) e; return calloc(1, n); }
static void EnvF(APTR e, APTR m, ULONG n) { (void) e; (void) n; free(m); }
static LONG EnvI(APTR e) { return Card_WaitIdle(&((struct Rgl *) e)->rad); }
static ULONG *EnvB(APTR e) { return Card_VramBegin(&((struct Rgl *) e)->rad); }
static void EnvE(APTR e) { Card_VramEnd(&((struct Rgl *) e)->rad); }

static void Reset(void)                 /* the counters */
{
    tears = changed = gaps = back = broken = stray = midwait = latewait = shown_n = 0;
    reused = ungated = unsafe = 0;
    vwait_max = 0.0;
}

static void OpenAt(ULONG w, ULONG h)
{
    struct CoreTarget t;
    struct CoreEnv e;
    char why[128];

    memset(&ctx, 0, sizeof(ctx));
    W = w;
    H = h;
    watch = 0;
    vecs_before = vecs;
    Card_Buffers = buffers;
    CHECK_INT(Card_Open(K, w, h, depth, 0, check_on, why, sizeof(why)), CARD_OK);
    if (K->scr == NULL)
    {
        printf("Card_Open: %s\n", why);
        exit(1);
    }
    ctx.real = 1;
    ctx.kind = CARD_KIND_SCREEN;
    ctx.owner = &me.pr_Task;
    K->overlap = overlap;
    Card_ReadSwitches(K);
    Card_Target(K, &t);
    e.alloc = EnvA;
    e.alloc_raw = NULL;
    e.free = EnvF;
    e.wait_idle = EnvI;
    e.env = &ctx;
    CHECK_INT(Core_Init(&core, &K->cs, &e, &t, K->heap_gpu, NULL, K->heap_size), GL_NO_ERROR);
    Rgl_ViewsAttach(&ctx);
    Card_Attach(K, &core);
    Core_SetVram(&core, EnvB, EnvE, K->staging);
    rgl_list = &ctx;
    Rgl_CurrentContext = X;
    Core_Enable(&core, GL_DITHER, 0);
    Hook_GLViewport(X, 0, 0, (GLsizei) w, (GLsizei) h);
    frame_id = 0;
    Reset();
}

static void CloseIt(void)
{
    ULONG i;

    watch = 0;
    visitor = 0;
    rgl_list = NULL;
    Core_Free(&core);
    Card_Close(K);
    CHECK_INT(K->lost, 0);
    CHECK(scr == NULL);
    for (i = 0; i < NBM; i++)
        CHECK_INT(bms[i].live, 0);
    CHECK_INT(vecs, vecs_before);
    CHECK_INT(held, 0);
    CHECK_INT(port_used, 0);
    CHECK_INT(sig_free, 0x00ff0000UL);
    CHECK_INT(due_n, 0);
}

/* a rectangle in the back buffer's own pixels, y from the bottom */
static void Rect(ULONG x0, ULONG y0, ULONG x1, ULONG y1, ULONG rgb)
{
    float w, h;

    w = (float) core.target.width / 2.0f;
    h = (float) core.target.height / 2.0f;
    Core_Color4f(&core, (float) ((rgb >> 16) & 255) / 255.0f, (float) ((rgb >> 8) & 255) / 255.0f,
                 (float) (rgb & 255) / 255.0f, 1.0f);
    Core_Begin(&core, GL_QUADS);
    Core_Vertex4f(&core, (float) x0 / w - 1.0f, (float) y0 / h - 1.0f, 0.0f, 1.0f);
    Core_Vertex4f(&core, (float) x1 / w - 1.0f, (float) y0 / h - 1.0f, 0.0f, 1.0f);
    Core_Vertex4f(&core, (float) x1 / w - 1.0f, (float) y1 / h - 1.0f, 0.0f, 1.0f);
    Core_Vertex4f(&core, (float) x0 / w - 1.0f, (float) y1 / h - 1.0f, 0.0f, 1.0f);
    Core_End(&core);
}

static double build = 200.0;            /* the 68k's time for a part of a frame, us */

/* all of cure B's verdicts and waits so far: a flush that draws into no
 * third must leave them alone */
static ULONG Verdicts(void)
{
    struct CardFlip *f;

    f = K->flip;
    if (f == NULL)
        return 0;
    return f->beam_waits + f->beam_passed + f->beam_aged + f->beam_late + f->beam_polls + f->beam_timed
         + f->beam_refused + f->beam_out + f->beam_mode + f->beam_refresh + f->safe_waits;
}

/* a flush in the middle of the frame: supersampled it waits for no third */
static void Mid(void)
{
    ULONG v;

    v = Verdicts();
    CHECK_INT(Card_Flush(K, FALSE), R2_OK);
    if (CARD_RESOLVE(K))
        CHECK_INT(Verdicts(), v);
}

/* the picture's parts, part 0 .. 2 */
static void Part(ULONG part)
{
    ULONG w, h, rx, ry, c;

    w = core.target.width;
    h = core.target.height;
    rx = w / W;
    ry = h / H;
    c = Rgb(frame_id, 0);
    if (part == 0)
    {
        Core_ClearColor(&core, (float) ((c >> 16) & 255) / 255.0f, 0.0f, (float) (c & 255) / 255.0f, 1.0f);
        Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    }
    else if (part == 1)
        Rect(w / 2 + rx - 1, 0, w, h, Rgb(frame_id, 1));
    else
        Rect(0, 0, 16 * rx, 8 * ry + ry - 1, Rgb(frame_id, 1));
}

/* a frame with mids flushes in its middle (0 .. 3), and shown */
static void Draw_(ULONG mids)
{
    ULONG i;

    for (i = 0; i < 3; i++)
    {
        To(now + build);
        Part(i);
        if (i < mids)
            Mid();
    }
}
static void Swap_(void)
{
    struct CardFlip *f;
    ULONG draw, dropped, res, no;

    f = K->flip;
    no = K->noscreen;
    draw = (f != NULL) ? f->sm.draw : 0;
    res = (K->flip_on && K->b[CARD_SCREEN].bm != NULL) ? FB + K->b[CARD_SCREEN].bm->off + draw * f->panel : 0;
    dropped = K->dropped + K->hidden;
    Rgl_SwitchDisplay(X);
    CHECK_INT(K->lost, 0);
    if (CARD_RESOLVE(K) && check_on && dropped == K->dropped + K->hidden && no == K->noscreen)
    {
        /* the checker let the present into this third (this screen buffer)
         * and no other */
        CHECK_HEX(K->cfg.range[3].gpu, res);
        CHECK_INT(K->cfg.range[3].size, ScreenPitch() * K->bpp * K->show_h);
        CHECK_INT(K->cfg.range[3].kinds, R2K_COLOR);
    }
    if (K->flip_on && f->mode == CARD_FLIP_CSB)     /* the next flush locks the next one */
        CHECK(K->b[CARD_SCREEN].bm == f->sb[f->sm.draw]->sb_BitMap);
    frame_id = (frame_id + 1) % IDS;
}
static void Frame(ULONG mids)
{
    Draw_(mids);
    Swap_();
}

/* what the watched frames must have been like */
static void Clean(const char *what)
{
    CHECK_INT(tears, 0);
    CHECK_INT(changed, 0);
    CHECK_INT(broken, 0);
    CHECK_INT(stray, 0);
    CHECK_INT(midwait, 0);
    CHECK_INT(latewait, 0);
    CHECK_INT(back, 0);
    CHECK_INT(reused, 0);
    CHECK_INT(ungated, 0);
    CHECK_INT(unsafe, 0);
    if (tears + changed + broken + stray + midwait + latewait + back + reused + ungated + unsafe != 0)
        printf("  ... %s: tears %lu, changed %lu, broken %lu, stray %lu, waits in mid-frame %lu, late waits %lu, back %lu,"
               " a DBufInfo reused %lu, before the DispMessage %lu, before the SafeMessage %lu\n", what,
               (unsigned long) tears, (unsigned long) changed, (unsigned long) broken, (unsigned long) stray,
               (unsigned long) midwait, (unsigned long) latewait, (unsigned long) back, (unsigned long) reused,
               (unsigned long) ungated, (unsigned long) unsafe);
}

/* --- the states ---------------------------------------------------------------------------------- */

struct Ask { ULONG buffers; const char *flip; const char *ss; };
static const struct Ask asks[] = {
    { 2, NULL, NULL },  { 2, NULL, "1x2" },  { 2, NULL, "2x2" },
    { 3, NULL, NULL },  { 3, NULL, "1x2" },  { 3, NULL, "2x2" },
    { 3, "csb", NULL }, { 3, "csb", "1x2" }, { 3, "csb", "2x2" },
    { 3, "csbnowait", NULL }, { 3, "csbnowait", "1x2" }, { 3, "csbnowait", "2x2" }
};
#define NASK (sizeof(asks) / sizeof(asks[0]))
static const char *Name(const struct Ask *a)
{
    static char b[2][64];
    static ULONG n;

    n ^= 1;
    sprintf(b[n], "%lu buffers%s%s, supersampling %s", (unsigned long) a->buffers, a->flip ? " " : "",
            a->flip ? a->flip : "", a->ss ? a->ss : "off");
    return b[n];
}

static void Set(const struct Ask *a)
{
    Card_Buffers = buffers = a->buffers;
    env_flip = a->flip;
    env_ss = a->ss;
}

static const char *Text(void)
{
    log_[0] = 0;
    CardFlip_Log(NULL, K);
    return log_;
}

/* csb after a resize that was refused: its screen buffers are made again, so
 * the first flush finds the core's address stale and is dropped (as in 0.77),
 * supersampled it is the back buffer's and is not; csb or csbnowait is what is
 * asked for by then */
static BOOL reopened;

/* is the screen what a asks for, w x h? off: supersampling was refused */
static void Is(const struct Ask *a, ULONG w, ULONG h, BOOL off)
{
    ULONG rx, ry, flip, fails;
    const char *t, *want;
    struct BitMap *tb, *sb;

    fails = (ULONG) tk_fail;
    rx = (!off && a->ss != NULL && a->ss[0] == '2') ? 2 : 1;
    ry = (!off && a->ss != NULL) ? 2 : 1;
    flip = (a->buffers != 3) ? 0 : (ry == 1) ? CARD_FLIP_DIRECT : CARD_FLIP_RESOLVE;
    CHECK_HEX(K->flip_on, flip);
    if (flip != 0)
    {
        CHECK_INT(K->flip->mode, a->flip != NULL ? CARD_FLIP_CSB : CARD_FLIP_PAN);
        t = reopened ? env_flip : a->flip;
        CHECK_INT(K->flip->sm.pipe != 0, a->flip != NULL && t != NULL && strcmp(t, "csbnowait") == 0);
        CHECK_INT(K->flip->rows, K->b[CARD_SCREEN].bm->w * K->bpp);
        CHECK_INT(K->flip->panel, a->flip != NULL ? 0 : K->flip->rows * h);
    }
    CHECK_INT(K->show_w, w);
    CHECK_INT(K->show_h, h);
    CHECK_INT(K->width, w * rx);
    CHECK_INT(K->height, h * ry);
    CHECK_INT(core.target.width, w * rx);
    CHECK_INT(core.target.height, h * ry);
    CHECK_INT(core.target.color_pitch, K->pitch);
    CHECK_HEX(core.target.color_gpu, K->color_gpu);
    CHECK_HEX(core.target.depth_gpu, K->depth_gpu);
    CHECK(K->win == &the_win);
    CHECK_INT(the_win.Width, w);
    tb = K->b[CARD_TARGET].bm;
    sb = K->b[CARD_SCREEN].bm;
    if (flip == CARD_FLIP_DIRECT)
    {
        /* straight into the screen, its rows; the back buffer is depth alone */
        CHECK(BmAt(K->color_gpu) == sb || (reopened && a->flip != NULL));
        CHECK_INT(K->pitch, sb->w);
        CHECK_INT(K->color_bytes, sb->w * h * K->bpp);
        CHECK(K->b[CARD_TARGET].bytes < K->depth_bytes + 16384);
    }
    else
    {
        /* a back buffer of its own, colour and depth in it, its own rows */
        CHECK(BmAt(K->color_gpu) == tb);
        CHECK_INT(K->pitch, (w * rx + 15) & ~15U);
        CHECK_INT(K->color_bytes, K->pitch * h * ry * K->bpp);
        CHECK(K->depth_gpu >= K->color_gpu + K->color_bytes);
    }
    CHECK(K->depth_gpu + K->depth_bytes <= FB + tb->off + tb->lost);
    CHECK_INT(sb->h, (a->buffers == 3 && a->flip == NULL && !no_tall) ? 3 * h : h);
    t = (const char *) SsHook_GLGetString(X, GL_RGL_SUPERSAMPLE);
    want = off ? "off: " : (rx == 2) ? "2x2" : (ry == 2) ? "1x2" : "off";
    CHECK(off ? strncmp(t, want, 5) == 0 : strcmp(t, want) == 0);
    t = Text();
    CHECK((strstr(t, "supersampling") != NULL) == (a->ss != NULL));
    CHECK((strstr(t, "into the hidden third") != NULL) == (flip == CARD_FLIP_RESOLVE && a->flip == NULL));
    CHECK((strstr(t, "into the triple buffering's hidden screen buffer") != NULL)
          == (flip == CARD_FLIP_RESOLVE && a->flip != NULL));
    CHECK(strstr(t, "not used with it") == NULL);
    CHECK((strstr(t, "on, panning") != NULL) == (flip != 0 && a->flip == NULL));
    CHECK((strstr(t, "on, ChangeScreenBuffer") != NULL) == (flip != 0 && a->flip != NULL));
    CHECK((strstr(t, "off (?)") != NULL) == 0);
    if ((ULONG) tk_fail != fails)
        printf("  ... %s, %lu x %lu; the log:\n%s\n", Name(a), (unsigned long) w, (unsigned long) h, t);
}

/* a frame begun, and what there is of it flushed */
static void Begun(void)
{
    Core_ClearColor(&core, 0.0f, 0.0f, 0.0f, 1.0f);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT);
    CHECK_INT(Card_Flush(K, FALSE), R2_OK);
}

/* what was drawn so far shown, or lost */
static void Settle(void)
{
    ULONG i;

    for (i = 0; i < 3; i++)
    {
        Begun();
        Delay(3);
        To(now + 2.0 * T_);
    }
}

/* some frames: shown in turn, or on the one screen at the end */
static void Go(const struct Ask *a, ULONG n)
{
    ULONG i, fails, want;

    fails = (ULONG) tk_fail;
    Reset();
    shown_id = ~0U;
    pans = 0;
    watch = (K->flip_on != 0);
    want = (frame_id + n - 1) % IDS;
    for (i = 0; i < n; i++)
        Frame(i % 4);
    CHECK_INT(Card_Flush(K, FALSE), R2_OK);         /* (nothing built: nothing done) */
    if (K->flip_on == 0)
    {
        IdleWait();
        CHECK(Picture(FB + scr->RastPort.BitMap->off, ScreenPitch(), want));
        CHECK_INT(pans, 0);
    }
    else
    {
        /* the last but one is on the display, the last one waits for the
         * next flush */
        Begun();
        Delay(3);                       /* csb: its helper switches while the program waits */
        To(now + 3.0 * T_);
        if (msg_late != 0)
        {
            Begun();                    /* the switch before that one had its messages out */
            Delay(3);
            To(now + 3.0 * T_);
        }
        CHECK_INT(shown_id, want);
        CHECK(pans >= n - 1);
        CHECK_INT(gaps, 0);
    }
    Clean(Name(a));
    watch = 0;
    CHECK_INT(K->flip != NULL ? K->flip->on_shown : 0, 0);
    if ((ULONG) tk_fail != fails)
        printf("  ... frames of %s\n", Name(a));
}

static void test_states(void)
{
    ULONG i, d;

    for (d = 16; d <= 32; d += 16)
        for (i = 0; i < NASK; i++)
        {
            depth = d;
            Set(&asks[i]);
            OpenAt(64, 48);
            Is(&asks[i], 64, 48, FALSE);
            Go(&asks[i], 9);
            CloseIt();
        }
    depth = 32;
}

/* the depth Intuition's screen is asked for (2026-12-30: a 32-bit mode's
 * without its alpha bits; up to 0.80 every one was refused), and the copy with
 * a word in the log when it does not come or its buffers do not fit */
static void Depth(ULONG d, ULONG max, ULONG bits, ULONG deepest, ULONG asked, const char *why)
{
    static const struct Ask csb = { 3, "csb", NULL };
    ULONG fails;

    fails = (ULONG) tk_fail;
    depth = d;
    dims = max;
    colour_bits = bits;
    intui_max = deepest;
    Set(&csb);
    OpenAt(64, 48);
    CHECK_INT(intui_asked, asked);
    CHECK_INT(K->bpp, d / 8);
    if (why == NULL)
        Is(&csb, 64, 48, FALSE);
    else
    {
        CHECK_INT(K->flip_on, 0);
        CHECK(strstr(Text(), why) != NULL);
        CHECK(strstr(Text(), "triple buffering: off (") != NULL);
    }
    Go(&csb, 6);
    CloseIt();
    if ((ULONG) tk_fail != fails)
        printf("  ... %lu bits, MaxDepth %lu, colour bits %lu, Intuition takes %lu\n", (unsigned long) d,
               (unsigned long) max, (unsigned long) bits, (unsigned long) deepest);
    depth = 32;
    dims = 24;
    colour_bits = 1;
    intui_max = 24;
}

static void test_depth(void)
{
    ULONG d;

    /* 16 bits as ever, whatever the mode says */
    Depth(16, 24, 1, 24, 16, NULL);
    Depth(16, 15, 1, 24, 16, NULL);
    Depth(16, 0, 1, 24, 16, NULL);
    Depth(16, 0, 0, 24, 16, NULL);
    /* 32: MaxDepth; no answer: the colour bits */
    Depth(32, 24, 1, 24, 24, NULL);
    Depth(32, 24, 0, 24, 24, NULL);
    Depth(32, 0, 1, 24, 24, NULL);
    Depth(32, 32, 1, 32, 32, NULL);
    /* refused all the same: both numbers in the log */
    Depth(32, 32, 1, 24, 32, "too deep for Intuition (depth 32, the mode's MaxDepth 32)");
    Depth(32, 24, 1, 16, 24, "too deep for Intuition (depth 24, the mode's MaxDepth 24)");
    Depth(32, 0, 0, 24, 32, "too deep for Intuition (depth 32, the mode's MaxDepth not known)");
    /* another format than the mode's: the screen, or one of the two buffers */
    for (d = 16; d <= 32; d += 16)
    {
        intui_odd = 1;
        Depth(d, 24, 1, 24, d == 16 ? 16 : 24, "not in the mode's pixel format (depth ");
        intui_odd = 0;
        for (buffer_odd = 1; buffer_odd < 3; buffer_odd++)
            Depth(d, 24, 1, 24, d == 16 ? 16 : 24, "a screen buffer is not in the GL screen's format");
        buffer_odd = 0;
    }
}

/* every state to every other, at the same size and at another one */
static void test_live(void)
{
    ULONG i, j, k, was;
    static const UWORD to[3][2] = { { 48, 32 }, { 64, 48 }, { 80, 60 } };

    for (i = 0; i < NASK; i++)
        for (j = 0; j < NASK; j++)
            for (k = 0; k < 3; k++)
            {
                Set(&asks[i]);
                OpenAt(48, 32);
                Go(&asks[i], 3);
                Set(&asks[j]);
                was = opens;
                CHECK_INT(Rgl_ResizeContext(X, to[k][0], to[k][1]), GL_TRUE);
                /* the same size and the same wish: nothing to do */
                if (i == j && k == 0 && asks[i].ss == NULL)
                    CHECK_INT(opens, was);
                else
                    CHECK_INT(opens, was + 1);
                W = to[k][0];
                H = to[k][1];
                Hook_GLViewport(X, 0, 0, (GLsizei) W, (GLsizei) H);
                Is(&asks[j], W, H, FALSE);
                Go(&asks[j], 5);
                /* and back */
                Set(&asks[i]);
                CHECK_INT(Rgl_ResizeContext(X, 48, 32), GL_TRUE);
                W = 48;
                H = 32;
                Hook_GLViewport(X, 0, 0, 48, 32);
                Is(&asks[i], 48, 32, FALSE);
                Go(&asks[i], 3);
                CloseIt();
            }
}

/* a resize that is refused -- no such mode, a window that keeps the screen
 * open -- leaves everything as it was, and the frames go on */
static void test_refused(void)
{
    ULONG i, j;

    for (i = 0; i < NASK; i++)
        for (j = 0; j < NASK; j++)
        {
            Set(&asks[i]);
            OpenAt(64, 48);
            Go(&asks[i], 4);
            Set(&asks[j]);              /* another wish by then */
            CHECK_INT(Rgl_ResizeContext(X, 100, 100), GL_FALSE);
            visitor = 1;
            CHECK_INT(Rgl_ResizeContext(X, 80, 60), GL_FALSE);
            CHECK_INT(K->lost, 0);
            /* (the log and the program's question speak of the screen there is) */
            reopened = TRUE;
            Is(&asks[i], 64, 48, FALSE);
            reopened = FALSE;
            if (asks[i].flip != NULL)
                Settle();
            Go(&asks[i], 5);
            CloseIt();
        }
}

/* no room for the doubled back buffer, or it would be too large: three
 * buffers without it. Asked again nothing changes, and once there is room
 * the next resize takes it */
static void test_noroom(void)
{
    static const struct Ask a = { 3, NULL, "2x2" };
    static const struct Ask b = { 3, NULL, "1x2" };
    static const struct Ask c = { 3, "csb", "2x2" };
    static const struct Ask two = { 2, NULL, "2x2" };
    ULONG was, i;

    small_board = 18UL << 20;           /* the heap, not the back buffer too */
    small_board -= 1UL << 20;
    Set(&a);
    OpenAt(64, 48);
    Is(&a, 64, 48, TRUE);
    CHECK(strstr(Text(), "not enough room on the card") != NULL);
    Go(&a, 8);
    was = opens;
    CHECK_INT(Rgl_ResizeContext(X, 64, 48), GL_TRUE);
    CHECK_INT(opens, was);
    small_board = 0;
    CHECK_INT(Rgl_ResizeContext(X, 80, 60), GL_TRUE);
    W = 80;
    H = 60;
    Hook_GLViewport(X, 0, 0, 80, 60);
    Is(&a, 80, 60, FALSE);
    Go(&a, 8);
    small_board = 17UL << 20;           /* and none again */
    CHECK_INT(Rgl_ResizeContext(X, 64, 48), GL_TRUE);
    W = 64;
    H = 48;
    Hook_GLViewport(X, 0, 0, 64, 48);
    Is(&a, 64, 48, TRUE);
    Go(&a, 8);
    CloseIt();
    Set(&two);
    OpenAt(64, 48);
    Is(&two, 64, 48, TRUE);
    Go(&two, 4);
    CloseIt();
    small_board = 0;

    /* ChangeScreenBuffer's two more buffers come out of the same memory: just
     * enough without them is not enough, with panning's one tall screen it is */
    for (i = 0; i < 3; i++)
    {
        room_left = (17UL << 20) + 128 * 96 * 4 + 4096 + 128 * 96 * 2 + 8192 + (i == 2 ? 0x20000UL : 0UL);
        Set(&c);
        if (i == 0)
            env_flip = NULL;
        OpenAt(64, 48);
        Is(i == 0 ? &a : &c, 64, 48, (BOOL) (i == 1));
        Go(i == 0 ? &a : &c, 6);
        CloseIt();
    }
    room_left = 0;

    /* the Radeon's 2048 pixels: 2 x 2 becomes 1 x 2, and that is refused */
    Set(&a);
    OpenAt(1280, 96);
    Is(&b, 1280, 96, FALSE);
    CHECK(strstr(Text(), "wider than 2048 pixels: 1x2") != NULL);
    Go(&a, 5);
    CloseIt();
    OpenAt(64, 1088);
    Is(&a, 64, 1088, TRUE);
    CHECK(strstr(Text(), "beyond the Radeon's 2048 pixels") != NULL);
    Go(&a, 3);
    CloseIt();

    /* no screen three times as tall: supersampled, the copy */
    no_tall = 1;
    Set(&a);
    OpenAt(64, 48);
    CHECK_INT(K->flip_on, 0);
    CHECK_INT(K->width, 128);
    CHECK_INT(K->height, 96);
    CHECK(strstr(Text(), "three times as tall did not open") != NULL);
    CHECK(strstr(Text(), "hidden third") == NULL);
    Go(&a, 5);
    CloseIt();
    no_tall = 0;
}

/* no screen buffers, or none that fit: the copy, supersampled if it was asked
 * for; at the next size they may be there. A screen that a refused resize
 * reopens without them: the copy too, from the back buffer it had */
static void test_nobuffers(void)
{
    ULONG i, n;

    for (i = 6; i < NASK; i++)
        for (n = 1; n < 6; n++)
        {
            no_buffer = (n < 4) ? n : 0;
            buffer_odd = (n < 4) ? 0 : n - 3;
            Set(&asks[i]);
            OpenAt(64, 48);
            CHECK_INT(K->flip_on, 0);
            CHECK_INT(K->width, asks[i].ss != NULL && asks[i].ss[0] == '2' ? 128 : 64);
            CHECK_INT(K->height, asks[i].ss != NULL ? 96 : 48);
            CHECK(strstr(Text(), n < 4 ? "AllocScreenBuffer" : "not in the GL screen's format") != NULL);
            CHECK(strstr(Text(), "hidden") == NULL);
            CHECK_INT(due_n, 0);
            Go(&asks[i], 5);
            no_buffer = buffer_odd = 0;
            CHECK_INT(Rgl_ResizeContext(X, 80, 60), GL_TRUE);
            W = 80;
            H = 60;
            Hook_GLViewport(X, 0, 0, 80, 60);
            Is(&asks[i], 80, 60, FALSE);
            Go(&asks[i], 5);
            if (asks[i].ss != NULL && n < 4)
            {
                visitor = 1;
                no_buffer = n;
                CHECK_INT(Rgl_ResizeContext(X, 64, 48), GL_FALSE);
                visitor = no_buffer = 0;
                CHECK_INT(K->flip_on, 0);
                CHECK_INT(K->height, 120);
                CHECK_INT(K->pitch, (K->width + 15) & ~15U);
                Go(&asks[i], 5);
            }
            CloseIt();
        }
}

/* --- the present and the beam ---------------------------------------------------------------------- */

/* n frames in a mode of its own at one set of speeds: the Radeon's time for a
 * pass, for the resolve, the 68k's for a part of a frame, all in us */
static void Speed(const char *what, double period, double draw, double resolve, double part, ULONG mids, ULONG n)
{
    ULONG i, fails;
    struct CardFlip *f;

    fails = (ULONG) tk_fail;
    Period(period);
    OpenAt(48, 32);
    cost_draw = draw;
    cost_resolve = resolve;
    build = part;
    Reset();
    cp.vwaits = 0;
    watch = 1;
    f = K->flip;
    CHECK_INT(f->helper != NULL, env_pri != NULL);
    for (i = 0; i < n; i++)
        Frame(mids > 3 ? (i * 7) % 4 : mids);
    Clean(what);
    CHECK(vwait_max <= PicTime());      /* the CP waits for the rest of this picture, never for another */
    /* the pan's pace, in the GL task: one a refresh, no frame lost (the
     * helper's pans are not held back, a fast program's frames go unseen) */
    if (env_pri == NULL)
    {
        CHECK_INT(gaps, 0);
        CHECK_INT(f->sm.dropped, 0);
    }
    CHECK_INT(f->on_shown, 0);
    CHECK_INT(f->beam_timed, 0);
    CHECK_INT(f->beam_refused, 0);
    if (verbose || (ULONG) tk_fail != fails)
        printf("  %-36s %s, %lu flushes (0: 1 to 4), latch %s, overlap %lu, helper %s: %lu waits for the blank in %lu frames"
               " (longest %.1f ms), gaps %lu, by the refresh %lu\n", what, CARD_RESOLVE(K) ? "resolve" : "direct ",
               (unsigned long) (mids > 3 ? 0 : mids + 1), latch_late ? "late" : "early", (unsigned long) overlap, env_pri ? "yes" : "no",
               (unsigned long) cp.vwaits, (unsigned long) n, vwait_max / 1000.0,
               (unsigned long) gaps, (unsigned long) f->beam_refresh);
    CloseIt();
}

static void test_beam(void)
{
    static const struct Ask on[] = { { 3, NULL, "2x2" }, { 3, NULL, NULL } };
    ULONG i, m, late, ov, pri;

    for (i = 0; i < 2; i++)
        for (late = 0; late < 2; late++)
            for (ov = 0; ov < 2; ov++)
                for (pri = 0; pri <= ov; pri++)       /* the helper: with the overlap alone */
                    for (m = 0; m < 5; m += 2)
                    {
                        latch_late = late;
                        overlap = ov;
                        env_pri = pri ? "-1" : NULL;
                        Set(&on[i]);
                        Speed("a slow 68k", 16667.0, 1000.0, 1500.0, 9000.0, m, 16);
                        Speed("near the refresh", 16667.0, 1500.0, 2000.0, 5200.0, m, 24);
                        Speed("a fast program, 60 Hz", 16667.0, 200.0, 900.0, 300.0, m, 24);
                        Speed("a fast program, 85 Hz", 11765.0, 700.0, 1500.0, 700.0, m, 24);
                        Speed("a slow Radeon", 13333.0, 7000.0, 9000.0, 1000.0, m, 16);
                        Speed("a resolve of half a refresh, 50 Hz", 20000.0, 400.0, 10000.0, 1000.0, m, 16);
                    }
    latch_late = 0;
    overlap = 1;
    env_pri = NULL;
    Period(16667.0);
    cost_draw = 300.0;
    cost_resolve = 1500.0;
    build = 200.0;
}

/* --- ChangeScreenBuffer's messages ------------------------------------------------------------------ */

/* n frames whose messages come late refreshes after the switch: Clean's rules,
 * and the display goes on. pace: the 68k's time for a part of a frame, us */
static void Late(const struct Ask *a, ULONG late, double draw, double resolve, double pace, ULONG mids, ULONG n)
{
    ULONG i, fails;
    struct CardFlip *f;
    double t;

    fails = (ULONG) tk_fail;
    Set(a);
    OpenAt(48, 32);
    cost_draw = draw;
    cost_resolve = resolve;
    build = pace;
    msg_late = late;
    pans = 0;
    watch = 1;
    t = now;
    f = K->flip;
    CHECK(K->flip_on != 0 && f->helper != NULL);
    for (i = 0; i < n; i++)
        Frame(mids > 3 ? (i * 7) % 4 : mids);
    Clean(Name(a));
    CHECK_INT(f->on_shown, 0);
    CHECK_INT(f->safe_forced, 0);
    CHECK_INT(f->given_up, 0);
    CHECK_INT(f->badrows + f->offboard, 0);
    CHECK_INT(K->noscreen, 0);
    CHECK_INT(K->presents, n);
    CHECK_INT(f->resolves, CARD_RESOLVE(K) ? n : 0);
    CHECK(pans >= n / 4 && shown_n > n / 4);
    if (verbose || (ULONG) tk_fail != fails)
        printf("  %-40s messages %lu late, %5.0f us a part, %lu flushes (0: 1 to 4): %lu switches in %lu frames,"
               " %lu never shown, %lu safe waits, %.1f ms a frame\n", Name(a), (unsigned long) late, pace,
               (unsigned long) (mids > 3 ? 0 : mids + 1), (unsigned long) pans, (unsigned long) n,
               (unsigned long) f->sm.dropped, (unsigned long) f->safe_waits, (now - t) / 1000.0 / n);
    CloseIt();                              /* (the last messages may be out) */
}

static void test_messages(void)
{
    static const double speed[][3] = {      /* a pass, the resolve, the 68k's part of a frame */
        { 300.0, 1500.0, 200.0 }, { 1500.0, 2000.0, 5200.0 }, { 7000.0, 9000.0, 1000.0 }, { 400.0, 10000.0, 9000.0 }
    };
    ULONG i, late, s, m;

    for (i = 6; i < NASK; i++)
        for (late = 0; late < 4; late++)
            for (s = 0; s < 4; s++)
                for (m = 0; m < 5; m += 2)
                    Late(&asks[i], late, speed[s][0], speed[s][1], speed[s][2], m, 20);
    cost_draw = 300.0;
    cost_resolve = 1500.0;
    build = 200.0;
    msg_late = 0;
}

/* Intuition refuses the switch: tried again; for more than a second: given
 * up, the frame ready again. Supersampled nothing is filtered into the buffer
 * the display then still shows, and it goes on when the switch takes */
static void test_busy(void)
{
    ULONG i, n, r, ups;

    for (i = 6; i < NASK; i++)
        for (r = 1; r < 200; r = r * 5 + 2)
        {
            if (r > 40 && asks[i].ss == NULL)
                continue;               /* straight into it: as ever (on_shown counts it) */
            Set(&asks[i]);
            OpenAt(64, 48);
            msg_late = 1;
            Go(&asks[i], 5);
            ups = 0;
            for (n = 0; n < 4; n++)
            {
                refuse = r;
                Reset();
                watch = 1;
                Frame(n);
                Frame(1);
                Settle();
                Frame(2);
                Clean(Name(&asks[i]));
                ups = K->flip->given_up;
                watch = 0;
            }
            CHECK((ups != 0) == (r > 50));
            CHECK_INT(K->flip->on_shown, 0);
            refuse = 0;
            Settle();
            Settle();
            Go(&asks[i], 8);
            CloseIt();
            msg_late = 0;
        }
}

/* the end when the last switch's messages never come */
static void CloseNever(void)
{
    ULONG was, n;

    was = freed;
    rgl_list = NULL;
    Core_Free(&core);
    Card_Close(K);
    CHECK(scr == NULL);
    CHECK_INT(freed, was + 2);
    CHECK_INT(due_n, 2);
    CHECK_INT(vecs, vecs_before);
    CHECK(port_used == 3 || port_used == 6);    /* the two of them, Card_Open's gone */
    for (n = 0; n < NBM; n++)
        CHECK_INT(bms[n].live, 0);
    /* (this model's own tidying) */
    for (n = 0; n < 3; n++)
        sbs[n].sb_BitMap = NULL;
    due_n = 0;
    port_used = 0;
    sig_free = 0x00ff0000UL;
    msg_never = 0;
}

/* the end, or another size, with messages out: they are waited for; one that
 * never comes: its buffer is not freed, nor are the ports it may come to */
static void test_exit(void)
{
    ULONG i, late, n, was, out;

    out = 0;
    for (i = 6; i < NASK; i++)
    {
        for (late = 1; late < 8; late += 3)
            for (n = 1; n < 5; n++)
            {
                Set(&asks[i]);
                OpenAt(64, 48);
                msg_late = late;
                Draw_(1);
                for (was = 0; was < n; was++)
                    Frame(was % 3);
                Mid();
                Delay(1);               /* the helper switches now */
                out += (due_n != 0);
                was = freed;
                if (n & 1)
                {
                    CHECK_INT(Rgl_ResizeContext(X, 80, 60), GL_TRUE);
                    CHECK_INT(freed, was + 3);
                    CHECK_INT(due_n, 0);
                    W = 80;
                    H = 60;
                    Hook_GLViewport(X, 0, 0, 80, 60);
                    Is(&asks[i], 80, 60, FALSE);
                    msg_late = 0;
                    Go(&asks[i], 4);
                    was += 3;
                }
                CloseIt();
                CHECK_INT(freed, was + 3);
                msg_late = 0;
            }
        /* never */
        Set(&asks[i]);
        OpenAt(64, 48);
        Go(&asks[i], 4);
        msg_never = 1;
        Frame(0);
        Mid();
        Begun();
        Delay(3);
        CHECK_INT(due_n, 2);
        CloseNever();
    }
    CHECK(out >= 6 * 8);                /* of 6 x 12 */
}

/* --- glFinish (2026-12-31) --------------------------------------------------------------------------- */

/*
 * A run of frames as a game draws them, nothing waited for; then the next
 * one's glClear, glFinish and three WaitTOF: the last frame is on show, though
 * no flush comes any more. On the card the one before it stayed there
 * (GLBench's state.ssu.csb, 1 x 2 and 2 x 2): the last one was finished by
 * glFinish's flush, but the switch before it was out still.
 */

/* n vertical blanks go by, as with WaitTOF; the helper has its turns */
static void Blanks(ULONG n)
{
    for (; n != 0; n--)
    {
        while (!crt.inside)
        {
            Helper();
            To(now + 100.0);
        }
        while (crt.inside)
        {
            Helper();
            To(now + 100.0);
        }
    }
}

/* everything so far drawn, for the library itself (a texture changed, pixels
 * read back): as Mid, no wait for a third */
static ULONG outstanding;               /* ... asked while a switch was out */
static void Hazard(void)
{
    ULONG v;

    v = Verdicts();
    if (CARD_RESOLVE(K) && K->flip->sm.leave != CARD_FLIP_NONE && K->flip->sm.leave == K->flip->sm.draw)
        outstanding++;
    CHECK_INT(Card_WaitIdle(K), R2_OK);
    if (CARD_RESOLVE(K))
        CHECK_INT(Verdicts(), v);
}

/* glFinish; panning in the program's task it waits for no beam. Its time */
static double fin_max, fin_sum;
static ULONG fin_n;
static void Finish(void)
{
    double t;
    ULONG v;

    v = Verdicts();
    t = now;
    Hook_GLFinish(X);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(K->lost, 0);
    if (CARD_RESOLVE(K) && K->flip->mode == CARD_FLIP_PAN && K->flip->helper == NULL)
        CHECK_INT(Verdicts(), v);
    t = now - t;
    fin_sum += t;
    fin_n++;
    if (t > fin_max)
        fin_max = t;
}

/* frame id on show, blanks after a glFinish? */
static BOOL OnShow(ULONG id, ULONG blanks)
{
    Blanks(blanks);
    To(now + 1.0);
    return Picture(crt.on_show, ScreenPitch(), id);
}

/* n frames, the next one begun, glFinish: TRUE, the last one is shown. how:
 * 0 nothing in the frames' middle, 1 glFinish after the clear, 2 twice later,
 * 3 the library's own flush after the clear; 4 added: that flush before the
 * last glFinish too, which has nothing left to draw then. no: so many times
 * Intuition refuses to show the last frame but one */
static BOOL Run(ULONG n, ULONG how, double phase, ULONG no)
{
    ULONG i, last;
    BOOL ok;

    To(now + phase);
    last = frame_id;
    for (i = 0; i < n; i++)
    {
        last = frame_id;
        To(now + build);
        Part(0);
        if ((how & 3) == 1)
            Finish();
        else if ((how & 3) == 3)
            Hazard();
        To(now + build);
        Part(1);
        if ((how & 3) == 2)
            Finish();
        To(now + build);
        Part(2);
        if ((how & 3) == 2)
            Finish();
        if (i + 1 == n)
            refuse = no;
        Swap_();
    }
    To(now + build);
    Part(0);
    if (how & 4)
        Hazard();
    Finish();
    ok = OnShow(last, 3);
    if (!ok && verbose)
        printf("    %lu frames, way %lu, phase %.0f: %lu is on show, not %lu\n", (unsigned long) n, (unsigned long) how,
               phase, (unsigned long) IdAt(crt.on_show, ScreenPitch()), (unsigned long) last);
    /* the frame begun: finished and shown like any other */
    Part(1);
    Part(2);
    Swap_();
    return ok;
}

/* three buffers in every way, the pan in a helper too (pri) */
static const struct { ULONG ask; const char *pri; } three[] = {
    { 3, NULL }, { 4, NULL }, { 5, NULL }, { 3, "-1" }, { 4, "-1" }, { 5, "-1" },
    { 6, NULL }, { 7, NULL }, { 8, NULL }, { 9, NULL }, { 10, NULL }, { 11, NULL }
};
#define NTHREE (sizeof(three) / sizeof(three[0]))

static void test_finish(void)
{
    /* a pass, the resolve, the 68k's part of a frame, us; the messages so many
     * refreshes late; so many refused switches */
    static const struct { double draw, resolve, part; ULONG late, no; } at[] = {
        { 300.0, 1500.0, 200.0, 0, 0 },    { 300.0, 1500.0, 200.0, 1, 0 },    { 300.0, 1500.0, 200.0, 3, 0 },
        { 60.0, 400.0, 50.0, 1, 0 },       { 60.0, 400.0, 50.0, 1, 1 },       { 60.0, 400.0, 50.0, 0, 3 },
        { 60.0, 1500.0, 2500.0, 1, 0 },    { 60.0, 1500.0, 2500.0, 0, 1 },
        { 1500.0, 2000.0, 5200.0, 1, 0 },  { 1500.0, 2000.0, 5200.0, 2, 2 },  { 7000.0, 9000.0, 1000.0, 1, 0 },
        { 7000.0, 9000.0, 1000.0, 3, 1 },  { 400.0, 1500.0, 12000.0, 1, 0 }
    };
    static const ULONG len[] = { 1, 2, 3, 12, 5, 4, 11, 6 };
    ULONG i, s, r, wrong, all_wrong, all_runs;
    const struct Ask *a;

    outstanding = 0;
    for (i = 0; i < NTHREE; i++)
    {
        a = &asks[three[i].ask];
        all_wrong = all_runs = 0;
        fin_max = fin_sum = 0.0;
        fin_n = 0;
        for (s = 0; s < sizeof(at) / sizeof(at[0]); s++)
        {
            if (a->flip == NULL && (at[s].late > 1 || at[s].no != 0))
                continue;                   /* panning knows neither */
            env_pri = three[i].pri;
            Set(a);
            OpenAt(48, 32);
            cost_draw = at[s].draw;
            cost_resolve = at[s].resolve;
            build = at[s].part;
            msg_late = at[s].late;
            watch = 1;
            wrong = 0;
            for (r = 0; r < 8; r++)
                wrong += !Run(len[r], (r + s) % 8, (double) ((r * 5 + s * 3) % 8) * T_ / 8.0, at[s].no);
            Clean(Name(a));
            if (env_pri == NULL)
                CHECK_INT(gaps, 0);         /* (the helper's pans are not held back: test_beam) */
            CHECK_INT(K->flip->on_shown, 0);
            CHECK_INT(K->flip->safe_forced, 0);
            CHECK_INT(K->flip->given_up, 0);
            CHECK(K->flip->safe_waits <= K->presents);  /* a switch is waited for once */
            CHECK_INT(wrong, 0);
            if (wrong != 0)
                printf("  ... %s, line %lu\n", Name(a), (unsigned long) s);
            all_wrong += wrong;
            all_runs += r;
            CloseIt();
        }
        if (verbose || all_wrong != 0)
            printf("  %s%s: in %lu of %lu runs another frame than the last on show after glFinish and three blanks;"
                   " glFinish %.1f ms, %.1f at most\n", Name(a), three[i].pri != NULL ? ", pan in the helper" : "",
                   (unsigned long) all_wrong, (unsigned long) all_runs, fin_sum / fin_n / 1000.0, fin_max / 1000.0);
    }
    CHECK(outstanding != 0);
    env_pri = NULL;
    cost_draw = 300.0;
    cost_resolve = 1500.0;
    build = 200.0;
    msg_late = 0;
}

/* ... and where there is nothing to wait for, or nothing that comes */
static void test_finish_not(void)
{
    ULONG i, v, last;
    double t;

    Hook_GLFinish(NULL);
    cost_draw = 60.0;                       /* no wait for the Radeon in which the helper would run */
    build = 2500.0;
    for (i = 0; i < NASK; i++)
    {
        Set(&asks[i]);
        OpenAt(48, 32);
        msg_late = (asks[i].flip != NULL);
        Frame(0);
        Frame(1);
        Frame(0);
        /* nothing drawn since the present: the frame waits for a flush, as
         * ever, and glFinish for nothing */
        v = Verdicts();
        Finish();
        CHECK_INT(Verdicts(), v);
        last = (frame_id + IDS - 1) % IDS;
        Part(0);
        Finish();
        CHECK(OnShow(last, 3));             /* (two buffers: the copy has shown it) */
        Part(1);
        Part(2);
        Swap_();
        if (CARD_RESOLVE(K) && asks[i].flip != NULL)
        {
            /* the card lost: no wait either */
            Frame(0);
            To(now + build);
            Part(0);
            Hazard();
            CHECK(K->flip->sm.ready != CARD_FLIP_NONE);
            v = Verdicts();
            K->lost = CARD_LOST_CP;
            Hook_GLFinish(X);
            K->lost = 0;
            CHECK_INT(Verdicts(), v);
            Finish();
            CHECK_INT(K->flip->sm.ready, CARD_FLIP_NONE);
            Part(1);
            Part(2);
            Swap_();
            /* Intuition refuses for more than a second: that switch is given
             * up, the last frame shown as soon as it takes one */
            Frame(0);
            Delay(3);                       /* (the switch before that one took) */
            last = frame_id;
            Draw_(0);
            refuse = 60;
            Swap_();
            Part(0);
            Finish();
            CHECK_INT(K->flip->given_up, 1);
            CHECK(OnShow(last, 3 + refuse));
            CHECK_INT(refuse, 0);
        }
        msg_late = 0;
        CloseIt();
        if (asks[i].ss == NULL || asks[i].flip == NULL)
            continue;
        /* a message that never comes: 5 seconds, as the present */
        Set(&asks[i]);
        OpenAt(48, 32);
        Frame(0);
        msg_never = 1;
        Frame(0);
        To(now + build);
        Part(0);
        t = now;
        Finish();
        CHECK(now - t > 4.5e6 && now - t < 5.5e6);
        CHECK_INT(K->flip->safe_forced, 1);
        CloseNever();
    }
    cost_draw = 300.0;
    build = 200.0;
}

/* behind another screen: no frame is drawn or shown, and it goes on after */
static void test_behind(void)
{
    static const struct Ask on[] = { { 3, NULL, "2x2" }, { 3, "csb", "2x2" }, { 3, "csbnowait", "1x2" } };
    ULONG i, n, j;

    for (j = 0; j < 3; j++)
    {
        Set(&on[j]);
        OpenAt(64, 48);
        Go(&on[j], 6);
        ibase.FirstScreen = &wb;
        n = K->hidden;
        pans = 0;
        for (i = 0; i < 3; i++)
            Frame(i);
        CHECK_INT(K->hidden, n + 3);
        CHECK_INT(pans, 0);
        ibase.FirstScreen = scr;
        Frame(1);                       /* (the hidden frames' numbers are not missed) */
        Settle();
        Go(&on[j], 8);
        CloseIt();
    }
}

/* --- what the program reads ------------------------------------------------------------------------ */

static void Read(ULONG id, const char *what)
{
    static UBYTE px[64 * 48 * 4];
    ULONG a, b;
    const UBYTE *p;

    memset(px, 0x77, sizeof(px));
    SsHook_GLReadPixels(X, 0, 0, 64, 48, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    a = Rgb(id, 0);
    b = Rgb(id, 1);
#define AT(x, y) (p = px + ((y) * 64 + (x)) * 4, ((ULONG) p[0] << 16) | ((ULONG) p[1] << 8) | p[2])
    CHECK_HEX(AT(0, 47), a);
    CHECK_HEX(AT(31, 20), a);
    CHECK_HEX(AT(63, 0), b);
    CHECK_HEX(AT(33, 47), b);
    CHECK_HEX(AT(0, 0), b);
    CHECK_HEX(AT(0, 9), a);
    CHECK(K->width == 64 ? AT(32, 20) == b : Near(AT(32, 20), (a & 0xff00ffU) | 0x8000U, 2));
    if (AT(0, 47) != a)
        printf("  ... %s\n", what);
}

static void test_readback(void)
{
    ULONG i, m, id;
    const UBYTE *p;

    for (i = 0; i < NASK; i++)
        for (m = 0; m < 4; m++)
        {
            Set(&asks[i]);
            OpenAt(64, 48);
            Go(&asks[i], 4);
            /* the frame being built, flushed or not */
            id = frame_id;
            Draw_(m);
            Read(id, Name(&asks[i]));
            /* the shot between two frames: the one just finished */
            Swap_();
            if (CARD_DIRECT(K) && asks[i].flip != NULL)
            {
                /* not asked of csb: as in 0.77 it gets the buffer the next
                 * frame goes into, an older frame (rglread.c FrameThird
                 * knows thirds, not screen buffers) */
                CloseIt();
                continue;
            }
            file_len = 0;
            Hook_MGLWriteShotPPM(X, "shot");
            CHECK_INT(file_len, 13 + 64 * 48 * 3);
            CHECK(memcmp(file, "P6\n64 48\n255\n", 13) == 0);
            p = file + 13;
            CHECK_HEX(((ULONG) p[0] << 16) | ((ULONG) p[1] << 8) | p[2], Rgb(id, 0));
            p += (47 * 64 + 63) * 3;
            CHECK_HEX(((ULONG) p[0] << 16) | ((ULONG) p[1] << 8) | p[2], Rgb(id, 1));
            /* supersampled, or with the copy, the back buffer still has it */
            if (!CARD_DIRECT(K))
                Read(id, "after the present");
            Go(&asks[i], 4);
            CloseIt();
        }
}

/* --- a bitmap that moved ----------------------------------------------------------------------------- */

static void Move(struct BitMap *b)
{
    ULONG to, was;

    IdleWait();
    was = b->off;
    to = Place(b->lost, NULL);
    CHECK(to != ~0U && to != was);
    memcpy(vram + to, vram + was, b->lost);
    memset(vram + was, 0x5a, b->lost);
    b->off = to;
    if (b == scr->RastPort.BitMap)
    {
        crt.reg += to - was;            /* the display goes with it */
        crt.on_show += to - was;
        for (was = 0; was < NWRITE; was++)
            wr[was].gpu = 0;
        scan_id = ~0U;
    }
}

static void test_moved(void)
{
    static const struct Ask on[] = { { 3, NULL, "2x2" }, { 3, NULL, "1x2" }, { 3, NULL, NULL }, { 2, NULL, "2x2" },
                                     { 3, "csb", "2x2" }, { 3, "csbnowait", "1x2" } };
    struct BitMap *sb;
    ULONG i, m, when, dropped, id;

    for (i = 0; i < 6; i++)
        for (m = 0; m < 2; m++)
            for (when = 0; when < 3; when++)
            {
                Set(&on[i]);
                OpenAt(64, 48);
                Go(&on[i], 5);
                dropped = K->moved;
                Reset();
                id = frame_id;
                Part(0);
                if (when == 1)
                    Mid();              /* the first half of the frame is drawn already */
                Move(m ? K->b[CARD_SCREEN].bm : K->b[CARD_TARGET].bm);
                if (when == 2)
                    Mid();
                Part(1);
                Part(2);
                sb = K->b[CARD_SCREEN].bm;      /* (csb: the one this present fills) */
                Swap_();
                /* the addresses the core draws to have changed: that flush is
                 * dropped. The screen's alone, supersampled or copied: no,
                 * the present takes it from its own lock */
                CHECK_INT(K->moved, dropped + ((m == 0 || i == 2) ? 1 : 0));
                IdleWait();
                if (m == 1 && i != 2)
                    CHECK(Picture(FB + sb->off + (K->flip_on ? K->flip->sm.kick * K->flip->panel : 0), ScreenPitch(), id));
                if (K->flip_on && K->flip->mode == CARD_FLIP_CSB)
                    CHECK_INT(K->flip->moved[0] + K->flip->moved[1] + K->flip->moved[2], m);
                CHECK_INT(stray, 0);
                Settle();
                Frame(0);                   /* the display off what was half drawn */
                Settle();
                Go(&on[i], 6);
                CloseIt();
            }
}

/* --- the checker --------------------------------------------------------------------------------------- */

/* after a present the ranges still are that flush's: a pass like it into
 * another third would have been refused */
static void test_checker(void)
{
    static const struct Ask a = { 3, NULL, "2x2" };
    static const struct Ask b = { 3, "csb", "1x2" };
    struct R2Cs cs;
    struct R2ChkState st;
    struct R2ChkError err;
    static ULONG buf[4096];
    struct CoreScreen s;
    struct Core c;
    ULONG n, i, third, base;

    Set(&a);
    OpenAt(64, 48);
    Go(&a, 6);
    for (n = 0; n < 6; n++)
    {
        third = K->flip->sm.draw;
        Frame(n % 3);
        base = FB + K->b[CARD_SCREEN].bm->off;
        CHECK_HEX(K->cfg.range[3].gpu, base + third * K->flip->panel);
        for (i = 0; i < 4; i++)
        {
            c = core;                   /* a present of our own, into third i (3: past the screen) */
            R2Cs_InitBuffer(&cs, buf, 4096, 1);
            c.cs = &cs;
            c.sync = 0;
            s.gpu = base + i * K->flip->panel;
            s.pitch = ScreenPitch();
            s.format = K->show_format;
            s.width = 64;
            s.height = 48;
            Core_Present(&c, &s, 0, 0);
            CHECK_INT(cs.error, R2_OK);
            R2Chk_Reset(&st);
            CHECK((R2Chk_Run(&K->cfg, &st, buf, (ULONG) (cs.ptr - buf), 1, 0, &err) == R2CE_OK) == (i == third));
        }
    }
    CloseIt();
    /* the same of the screen buffers, each a bitmap of its own (3: none's) */
    Set(&b);
    OpenAt(64, 48);
    Go(&b, 6);
    for (n = 0; n < 6; n++)
    {
        third = K->flip->sm.draw;
        Frame(n % 3);
        for (i = 0; i < 4; i++)
        {
            c = core;
            R2Cs_InitBuffer(&cs, buf, 4096, 1);
            c.cs = &cs;
            c.sync = 0;
            s.gpu = (i < 3) ? FB + K->flip->sb[i]->sb_BitMap->off : FB + VRAM_SIZE - 0x10000UL;
            s.pitch = ScreenPitch();
            s.format = K->show_format;
            s.width = 64;
            s.height = 48;
            Core_Present(&c, &s, 0, 0);
            CHECK_INT(cs.error, R2_OK);
            R2Chk_Reset(&st);
            CHECK((R2Chk_Run(&K->cfg, &st, buf, (ULONG) (cs.ptr - buf), 1, 0, &err) == R2CE_OK) == (i == third));
        }
    }
    CloseIt();
    /* and without the checker the same frames */
    check_on = 0;
    Set(&a);
    OpenAt(64, 48);
    Go(&a, 12);
    CloseIt();
    Set(&b);
    OpenAt(64, 48);
    Go(&b, 12);
    CloseIt();
    check_on = 1;
}

/* a screen the Radeon cannot draw into (its address no multiple of 16):
 * that frame is not shown, it is counted, no third is used up, and it goes
 * on as soon as the screen suits again */
static void test_noscreen(void)
{
    static const struct Ask on[] = { { 3, NULL, "2x2" }, { 3, "csb", "2x2" }, { 3, "csbnowait", "1x2" } };
    struct BitMap *b;
    struct FlipSm sm;
    ULONG no, pr, off, j, i;

    for (j = 0; j < 3; j++)
    {
        Set(&on[j]);
        OpenAt(64, 48);
        Go(&on[j], 6);
        Settle();
        sm = K->flip->sm;
        no = K->noscreen;
        pr = K->presents;
        b = K->b[CARD_SCREEN].bm;
        off = b->off;
        pans = 0;
        b->off = off + 8;
        Draw_(1);
        Rgl_SwitchDisplay(X);
        b->off = off;
        CHECK_INT(K->lost, 0);
        CHECK_INT(K->noscreen, no + 1);
        CHECK_INT(K->presents, pr);
        CHECK(K->b[CARD_SCREEN].bm == b);
        CHECK_INT(sm.kick, CARD_FLIP_NONE);
        CHECK(memcmp(&sm, &K->flip->sm, sizeof(sm)) == 0);
        Settle();
        CHECK_INT(pans, 0);
        Go(&on[j], 6);
        CloseIt();
    }

    /* csb: this one may be drawn into, but none for the next frame: this one
     * is not shown and the next goes into the same buffer */
    for (j = 1; j < 3; j++)
        for (i = 0; i < 2; i++)
        {
            Set(&on[j]);
            OpenAt(64, 48);
            Go(&on[j], 6);
            Settle();
            sm = K->flip->sm;
            b = K->b[CARD_SCREEN].bm;
            for (no = 0; no < 3; no++)
                if (sbs[no].sb_BitMap != b)
                {
                    if (i == 0)
                        sbs[no].sb_BitMap->board = 0;
                    else
                        sbs[no].sb_BitMap->w += 16;
                }
            pans = 0;
            Draw_(1);
            Rgl_SwitchDisplay(X);
            for (no = 0; no < 3; no++)
                if (sbs[no].sb_BitMap != b)
                {
                    if (i == 0)
                        sbs[no].sb_BitMap->board = 1;
                    else
                        sbs[no].sb_BitMap->w -= 16;
                }
            CHECK(K->b[CARD_SCREEN].bm == b);
            CHECK_INT(K->flip->sm.draw, sm.draw);
            CHECK_INT(K->flip->sm.show, sm.show);
            CHECK_INT(K->flip->sm.kick, CARD_FLIP_NONE);
            CHECK_INT(K->flip->sm.ready, CARD_FLIP_NONE);
            CHECK_INT(K->flip->sm.dropped, sm.dropped + 1);
            Settle();
            CHECK_INT(pans, 0);
            Go(&on[j], 6);
            CloseIt();
        }
}

/* a present that did not come through mglSwitchDisplay has waited for no
 * SafeMessage: nothing is drawn into a buffer whose message is out, and the
 * bookkeeping stays (the library has no such present) */
static void test_held(void)
{
    static const struct Ask on[] = { { 3, "csb", "2x2" }, { 3, "csbnowait", "1x2" } };
    struct FlipSm sm;
    ULONG j, i, seen_, no;

    for (j = 0; j < 2; j++)
    {
        Set(&on[j]);
        OpenAt(64, 48);
        msg_late = 6;
        seen_ = 0;
        watch = 1;
        for (i = 0; i < 24; i++)
        {
            Draw_(0);
            no = K->noscreen;
            sm = K->flip->sm;
            CHECK_INT(Card_Flush(K, TRUE), R2_OK);
            if (K->noscreen != no)
            {
                seen_++;
                CHECK_INT(K->flip->sm.draw, sm.draw);
                CHECK_INT(K->flip->sm.kick, CARD_FLIP_NONE);
            }
            else
                frame_id = (frame_id + 1) % IDS;
            if (i % 3 == 2)
                Delay(1);
        }
        CHECK(seen_ != 0);
        CHECK_INT(unsafe, 0);
        CHECK_INT(tears, 0);
        CHECK_INT(K->flip->safe_waits, 0);
        watch = 0;
        Settle();
        Settle();
        msg_late = 0;
        Go(&on[j], 6);
        CloseIt();
    }
}

/* mglEnableSync does nothing to a panned or switched screen: the resolve goes
 * into a third nobody shows, in one piece and with no wait of the copy's */
static void test_sync(void)
{
    static const struct Ask on[] = { { 3, NULL, "2x2" }, { 3, "csb", "2x2" }, { 3, "csbnowait", "1x2" } };
    ULONG n, j;

    for (j = 0; j < 3; j++)
    {
        Set(&on[j]);
        OpenAt(64, 48);
        core.sync = 1;
        n = wr_n;
        Go(&on[j], 20);
        CHECK_INT(wr_n - n, 20);        /* one draw into the screen a frame, no bands */
        CHECK_INT(core.sync, 1);
        CHECK_INT(K->vsyncs, 0);
        CHECK_INT(K->vsync_off, 0);
        CloseIt();
    }
}

/* the extensions, each a word of its own (GLQuake's Makefile and its search
 * of the string want these names) */
static void test_names(void)
{
    static const struct Ask a = { 3, NULL, NULL };
    static const char *const word[] = { "GL_second", "GL_RGL_supersample", "GL_RGL_supersample_flip",
                                        "GL_RGL_supersample_csb" };
    const char *s, *p, *last;
    ULONG i, n;

    Set(&a);
    OpenAt(64, 48);
    s = (const char *) SsHook_GLGetString(X, GL_EXTENSIONS);
    CHECK(strncmp(s, "GL_first GL_second", 18) == 0);
    last = s;
    for (i = 0; i < 4; i++)
    {
        n = 0;
        for (p = s; (p = strstr(p, word[i])) != NULL; p++)
            if ((p == s || p[-1] == ' ') && (p[strlen(word[i])] == 0 || p[strlen(word[i])] == ' '))
            {
                n++;
                CHECK(p > last);
                last = p;
            }
        CHECK_INT(n, 1);
    }
    CloseIt();
}

/* --- all of it ------------------------------------------------------------------------------------------- */

static int result;
static char low_stack[4 << 20] __attribute__((aligned(16)));

static const struct { const char *name; void (*fn)(void); } all[] = {
    { "states", test_states }, { "depth", test_depth }, { "names", test_names }, { "live", test_live }, { "refused", test_refused },
    { "noroom", test_noroom }, { "nobuffers", test_nobuffers }, { "beam", test_beam }, { "messages", test_messages },
    { "busy", test_busy }, { "exit", test_exit }, { "behind", test_behind }, { "readback", test_readback },
    { "moved", test_moved }, { "checker", test_checker }, { "noscreen", test_noscreen }, { "held", test_held },
    { "sync", test_sync }, { "finish", test_finish }, { "finish_not", test_finish_not }
};
static const char *only;                /* test_ssflip NAME: that one, and more of it told */

static void Tests(void)
{
    ULONG i;
    int fails;

    for (i = 0; i < sizeof(all) / sizeof(all[0]); i++)
        if (only == NULL || strcmp(only, all[i].name) == 0)
        {
            fails = tk_fail;
            all[i].fn();
            if (tk_fail != fails)
                printf("  ... all in: %s\n", all[i].name);
        }
    result = tk_done("test_ssflip");
    swapcontext(&uc_test, &uc_main);
}

int main(int argc, char **argv)
{
    only = (argc > 1) ? argv[1] : NULL;
    verbose = (only != NULL);
    if ((size_t) vram > 0xf0000000UL)
    {
        printf("test_ssflip: the program lies above 4 GB, not run\n");
        return 0;
    }
#ifdef M_MMAP_MAX
    mallopt(M_MMAP_MAX, 0);             /* the heap behind the program, below 4 GB */
    mallopt(M_TRIM_THRESHOLD, 256 << 20);
#endif
    ibase.FirstScreen = &wb;
    REG(0x0f00) = 0x514c1002UL;         /* an R200 QL */
    REG(R_MC_FB_LOCATION) = 0x12ff1000UL;
    REG(R_CONFIG_APER_SIZE) = AP_SIZE;
    REG(R_CRTC_GEN_CNTL) = R_CRTC_EN;
    REG(R_CRTC_V_TOTAL_DISP) = ((disp_lines - 1) << 16) | (tot_lines - 1);
    REG(0x0200) = 0x004f0063UL;         /* CRTC_H_TOTAL_DISP */
    Sim_Init(&sim, (ULONG *) (void *) vram, FB, VRAM_SIZE, 1, 1);
    sim.bilinear = 1;
    Card_HeapMax = 4;
    Card_Init();
    getcontext(&uc_test);
    uc_test.uc_stack.ss_sp = low_stack;
    uc_test.uc_stack.ss_size = sizeof(low_stack);
    uc_test.uc_link = NULL;
    makecontext(&uc_test, Tests, 0);
    swapcontext(&uc_main, &uc_test);
    return result;
}

#endif /* __linux__ */
