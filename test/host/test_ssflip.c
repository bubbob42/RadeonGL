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
 * Asked of several contexts (2026-12-31): every draw goes into a bitmap of
 * the context whose ring it is in, and the pictures are the ones that context
 * draws when it is alone.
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

/* further contexts, of this program or of another (test_others) */
#define NMORE 2
static struct Rgl more[NMORE];
static ULONG more_on;                   /* bit i: more[i] is open */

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

static void Blank(void);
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
    Blank();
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
static void Above(void);
static BOOL Preempts(void);
static void Drew(struct Rgl *r);
static void Wrote(ULONG reg, ULONG v);

/* the context the ring belongs to (one is opened: it may have none yet) */
static struct Rgl *RingOf(void)
{
    struct BitMap *bm;
    ULONG i;

    bm = BmAt(cp.gpu);
    for (i = 0; i < NMORE; i++)
        if ((more_on & (1UL << i)) && bm != NULL && bm == more[i].rad.b[CARD_RING].bm)
            return &more[i];
    return &ctx;
}

/* the engine hangs behind the next open's canary: a reset, which takes the registers */
static ULONG stuck, stuck_next, resets, broken;
static void Garbage(void);

static void CpStep(void)
{
    ULONG *ring;
    ULONG h, len, i, reg, v, tris, gpu, line, tf;
    double t0, t;
    struct BitMap *bm;
    struct Rgl *r;

    ring = (ULONG *) (void *) (vram + (cp.gpu - FB));
    h = Swap(ring[cp.rptr]);
    len = (R2_PKT_TYPE(h) == 2) ? 1 : 2 + R2_PKT_COUNT(h);
    CHECK(cp.rptr + len <= cp.size);
    tris = sim.tris;
    tf = 0;
    if (R2_PKT_TYPE(h) == 0)
        for (i = 0; i + 1 < len; i++)
        {
            reg = R2_PKT0_ONE_REG_WR(h) ? R2_PKT0_REG(h) : R2_PKT0_REG(h) + 4 * i;
            v = Swap(ring[cp.rptr + 1 + i]);
            Wrote(reg, v);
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
            {
                REG(reg) = v;
                if (v == 0xa5c3c3a5UL)
                {
                    tf = v;
                    stuck |= stuck_next;
                    stuck_next = 0;
                    if (broken)
                        REG(reg) = ~v;          /* (it reads back wrong: the open is refused) */
                }
            }
        }
    v = sim.reg[R_PP_TFACTOR_0 / 4];
    Sim_Run(&sim, ring + cp.rptr, len);
    if (tf != 0)
        sim.reg[R_PP_TFACTOR_0 / 4] = v;        /* the open's canary: card.c puts the old value back */
    if (sim.tris != tris)
    {
        gpu = sim.reg[R_RB3D_COLOROFFSET / 4];
        bm = BmAt(gpu);
        t0 = (cp.t > cp.eng) ? cp.t : cp.eng;
        r = RingOf();
        Drew(r);
        if (r != &ctx)                  /* its back buffer, its screen or bitmap */
        {
            stray += (bm == NULL || (bm != r->rad.b[CARD_TARGET].bm && bm != r->rad.b[CARD_SCREEN].bm));
            cp.eng = t0 + cost_draw;
        }
        else if (bm == NULL || (bm != K->b[CARD_TARGET].bm && !OnScreen(bm)))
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

/* everything up to t, in its order; a helper above the program comes in
 * between */
static void To(double t)
{
    double c, b;

    while (Preempts() && t - now > 101.0)
        To(now + 100.0);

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
    Above();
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
static BOOL Yield(void);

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
    if (stuck)
    {
        stuck = 0;
        resets++;
        Garbage();
        return R2_ETIMEOUT;
    }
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

static struct Card *nested;                     /* this card's flushes ask for another one inside */
static ULONG nested_n;

LONG p96LockBitMap(struct BitMap *b, UBYTE *ri, ULONG size)
{
    struct RenderInfo *i;

    (void) size;
    CHECK(b->live);
    if (nested != NULL && nested->in_flush)
    {
        nested_n++;
        CHECK_INT(Card_Flush(nested, FALSE), R2_OK);    /* (a buffer full inside a flush: core Need) */
    }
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
/* further ones, in front of it while they are open: what they show nobody
 * looks at, the first one's offset waits (behind_reg) */
static struct Screen more_scr[NMORE];
static struct RasInfo more_ras[NMORE];
static struct Window more_win[NMORE];
static ULONG more_scr_on;
static ULONG behind_reg;
static void Front(void)                 /* one opened or closed: who is in front? */
{
    ULONG i;
    struct Screen *f;

    f = (scr != NULL) ? scr : &wb;
    for (i = 0; i < NMORE; i++)
        if (more_scr_on & (1UL << i))
            f = &more_scr[i];
    if (f == scr && ibase.FirstScreen != f)
        crt.reg = crt.on_show = behind_reg;
    ibase.FirstScreen = f;
}
/* the Workbench in front, and the GL screen again: in the blank, as Intuition
 * changes screens, what the GL screen shows from the next picture on */
static void Behind(void)
{
    behind_reg = crt.reg;
    ibase.FirstScreen = &wb;
}
static void InFront(void)
{
    while (crt.inside)
        To(BeamNext());
    Front();
}
static struct Screen *MoreScreen(ULONG id, ULONG w, ULONG h)
{
    struct Screen *s;
    ULONG i;

    for (i = 0; i < NMORE && (more_scr_on & (1UL << i)); i++)
        ;
    CHECK(i < NMORE);
    s = &more_scr[i];
    memset(s, 0, sizeof(*s));
    s->RastPort.BitMap = Make(w, h, id & 15);
    if (!s->RastPort.BitMap->board)
    {
        Gone(s->RastPort.BitMap);
        return NULL;
    }
    s->ViewPort.mode = id;
    s->ViewPort.RasInfo = &more_ras[i];
    more_ras[i].RxOffset = more_ras[i].RyOffset = 0;
    s->Width = (WORD) w;
    s->Height = (WORD) h;
    s->NextScreen = &wb;
    To(now + 1000.0);
    if (more_scr_on == 0)
        behind_reg = crt.reg;
    more_scr_on |= 1UL << i;
    crt.reg = crt.on_show = FB + s->RastPort.BitMap->off;
    Front();
    return s;
}

static struct Screen *ScreenOf(ULONG id, ULONG w, ULONG h)
{
    struct Screen *s;

    if (scr != NULL)
        return MoreScreen(id, w, h);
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
    if (s != scr)
    {
        CHECK(s >= more_scr && s < more_scr + NMORE && (more_scr_on & (1UL << (s - more_scr))));
        IdleWait();
        Gone(s->RastPort.BitMap);
        more_scr_on &= ~(1UL << (s - more_scr));
        Front();
        return TRUE;
    }
    if (visitor)
        return FALSE;
    IdleWait();
    Gone(s->RastPort.BitMap);
    scr = NULL;
    Front();
    return TRUE;
}
BOOL p96CloseScreen(struct Screen *s) { return CloseScreen(s); }
struct Window *OpenWindowTagList(APTR nw, struct TagItem *t)
{
    struct Screen *s;
    struct Window *w;

    (void) nw;
    s = (struct Screen *) (size_t) Tag(t, WA_CustomScreen);
    CHECK(s == scr || (s >= more_scr && s < more_scr + NMORE));
    /* Intuition opens none wider than its screen */
    if (Tag(t, WA_Width) > (ULONG) s->Width || Tag(t, WA_Height) > (ULONG) s->Height)
        return NULL;
    w = (s == scr) ? &the_win : &more_win[s - more_scr];
    w->Width = (WORD) Tag(t, WA_Width);
    w->WScreen = s;
    return w;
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
static LONG held;                       /* the card semaphore */
void ScrollVPort(struct ViewPort *vp)
{
    CHECK(scr != NULL && vp == &scr->ViewPort);
    if (watch && K->flip->helper == NULL)
        CHECK(held > 0);                /* no other context's flush comes in between */
    IdleWait();
    To(now + 300.0);
    *(ibase.FirstScreen == scr ? &crt.reg : &behind_reg) = FB + scr->RastPort.BitMap->off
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
    if (ibase.FirstScreen != s)
        behind_reg = FB + sb->sb_BitMap->off;
    else
    {
        crt.reg = FB + sb->sb_BitMap->off;
        do
            if (!Yield())
                To(BeamNext());
        while (crt.on_show != crt.reg || !crt.inside);
    }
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

static struct Process me, help;         /* the program, cardflip.c's helper, */
static struct Process other;            /* another program */
static struct ExecBase eb = { 0, &me.pr_Task };
struct ExecBase *SysBase = &eb;
#define running (eb.ThisTask)
static ULONG sig_me, sig_help, sig_free = 0x00ff0000UL;
static ucontext_t uc_main, uc_test, uc_help;
static ULONG help_live, help_done;
static ULONG help_mask;
static char help_stack[256 << 10] __attribute__((aligned(16)));
static void (*help_entry)(void);
static ULONG io_out;                    /* the timer request SendIO started, */
static double io_end;                   /* ... until, */
static struct MsgPort *io_port;         /* ... its port */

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
    sig_help = 1U;                      /* it starts (with the program's next wait) */
    return &help;
}
/* the helper's turn: whenever the program waits (it runs one below it), or
 * (high, ChangeScreenBuffer's: one above) as soon as it has something to do */
static ULONG help_high;
#define SIG_BLANK 2U                    /* (this model's own) */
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
/* a helper above the program sleeps until a blank has ended, the program
 * runs meanwhile. FALSE: it is not that one */
static BOOL Yield(void)
{
    if (!help_high || running != &help.pr_Task)
        return FALSE;
    sig_help &= ~SIG_BLANK;
    help_mask = SIG_BLANK;
    running = &me.pr_Task;
    swapcontext(&uc_help, &uc_test);
    return TRUE;
}
static void Blank(void) { sig_help |= SIG_BLANK; }
static BOOL Preempts(void) { return (BOOL) (help_high && running == &me.pr_Task); }
static void Above(void)
{
    if (Preempts())
        Helper();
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
            sig_me |= 1UL << io_port->mp_SigBit;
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
    {
        sig_help |= mask;
        Above();
    }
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
    io_port = r->io_Message.mn_ReplyPort;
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
static struct timerequest reqs[2 + NMORE];
static ULONG req_used;
static struct Device timer_dev;
struct IORequest *CreateIORequest(struct MsgPort *p, ULONG size)
{
    ULONG i;

    (void) size;
    for (i = 0; req_used & (1UL << i); i++)
        ;
    CHECK(i < 2 + NMORE);
    req_used |= 1UL << i;
    memset(&reqs[i], 0, sizeof(reqs[i]));
    reqs[i].tr_node.io_Message.mn_ReplyPort = p;
    return &reqs[i].tr_node;
}
void DeleteIORequest(struct IORequest *r) { req_used &= ~(1UL << ((struct timerequest *) (void *) r - reqs)); }
LONG OpenDevice(STRPTR n, ULONG u, struct IORequest *r, ULONG f) { (void) n; (void) u; (void) f; r->io_Device = &timer_dev; return 0; }
void CloseDevice(struct IORequest *r) { (void) r; }
struct Library *OpenLibrary(const char *n, ULONG v) { (void) n; (void) v; return &p96lib; }
void CloseLibrary(struct Library *l) { (void) l; }
void InitSemaphore(struct SignalSemaphore *s) { (void) s; }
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
    CHECK_INT(req_used, 0);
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

/*
 * A program that has drawn its picture, shows it and then only waits (a pause
 * menu, a title page): glFinish right after mglSwitchDisplay puts that picture
 * on show, though nothing was drawn since. On the card the one before it
 * stayed (GLBench's state.ssu.idle.ftof and .fdelay, 2026-12-31).
 */

/* n frames, glFinish, the pause: TRUE, the last one is on show. how: 0
 * glFinish, 1 twice, 2 after a flush of the library's own that had nothing to
 * draw, 3 with a pause before it. Then more frames, looked at as ever */
static BOOL Idle(ULONG n, ULONG how, double phase, ULONG more)
{
    ULONG i, last, sw, fin;
    BOOL ok, one;
    double t;

    To(now + phase);
    last = frame_id;
    for (i = 0; i < n; i++)
    {
        last = frame_id;
        Frame((i + how) % 4);
    }
    if (how == 2)
        CHECK_INT(Card_WaitIdle(K), R2_OK);
    else if (how == 3)
        Blanks(4);
    one = (BOOL) (K->flip->mode == CARD_FLIP_PAN && K->flip->helper == NULL);
    sw = K->flip->switches;
    fin = K->flip->finishes;
    Finish();
    if (one)
    {
        /* the pan is made when glFinish returns, once, and counted */
        CHECK_INT(K->flip->switches, sw + 1);
        CHECK_INT(K->flip->finishes, fin + 1);
        CHECK_INT(crt.reg, FB + K->b[CARD_SCREEN].bm->off + K->flip->sm.show * K->flip->panel);
    }
    CHECK_INT(K->flip->sm.kick, CARD_FLIP_NONE);
    CHECK_INT(K->flip->sm.ready, CARD_FLIP_NONE);
    if (how == 1)
    {
        sw = K->flip->asked;
        t = now;
        Finish();
        CHECK_INT(K->flip->asked, sw);          /* the second has nothing to do ... */
        CHECK(now - t < 300.0);                 /* ... and does not wait */
    }
    ok = OnShow(last, 3);
    CHECK_INT(shown_id, last);
    if (!ok && verbose)
        printf("    %lu frames, way %lu, phase %.0f: %lu is on show, not %lu\n", (unsigned long) n, (unsigned long) how,
               phase, (unsigned long) IdAt(crt.on_show, ScreenPitch()), (unsigned long) last);
    /* the Radeon's next third is not the one on show */
    CHECK(K->flip->sm.draw != K->flip->sm.show);
    for (i = 0; i < more; i++)
        Frame((i + how) % 4);
    return ok;
}

static void test_idle(void)
{
    static const struct { double draw, resolve, part; ULONG late; } at[] = {
        { 300.0, 1500.0, 200.0, 0 },  { 300.0, 1500.0, 200.0, 1 },   { 60.0, 400.0, 50.0, 0 },
        { 60.0, 1500.0, 2500.0, 0 },  { 1500.0, 2000.0, 5200.0, 1 }, { 7000.0, 9000.0, 1000.0, 0 },
        { 400.0, 1500.0, 12000.0, 0 }
    };
    static const ULONG len[] = { 1, 2, 3, 12, 5, 4, 11, 6 };
    ULONG i, s, r, h, wrong, all_wrong, all_runs;
    const struct Ask *a;

    for (i = 0; i < NTHREE; i++)
        for (h = 0; h < 2; h++)
        {
            a = &asks[three[i].ask];
            if (h != 0 && a->flip == NULL)
                continue;                   /* (the pan's helper runs below the program) */
            all_wrong = all_runs = 0;
            fin_max = fin_sum = 0.0;
            fin_n = 0;
            for (s = 0; s < sizeof(at) / sizeof(at[0]); s++)
            {
                if (a->flip == NULL && at[s].late != 0)
                    continue;
                env_pri = three[i].pri;
                help_high = h;
                Set(a);
                OpenAt(48, 32);
                cost_draw = at[s].draw;
                cost_resolve = at[s].resolve;
                build = at[s].part;
                msg_late = at[s].late;
                watch = 1;
                wrong = 0;
                for (r = 0; r < 16; r++)
                    wrong += !Idle(len[r % 8], (r + r / 8 + s) % 4, (double) ((r * 5 + s * 3) % 16) * T_ / 16.0, r % 5);
                Clean(Name(a));
                if (env_pri == NULL)
                    CHECK_INT(gaps, 0);
                CHECK_INT(K->flip->on_shown, 0);
                CHECK_INT(K->flip->safe_forced, 0);
                CHECK_INT(K->flip->given_up, 0);
                CHECK_INT(K->flip->sm.dropped, 0);
                CHECK_INT(wrong, 0);
                if (wrong != 0)
                    printf("  ... %s, line %lu\n", Name(a), (unsigned long) s);
                all_wrong += wrong;
                all_runs += r;
                CloseIt();
                help_high = 0;
            }
            if (verbose || all_wrong != 0)
                printf("  %s%s: in %lu of %lu runs another frame than the last on show after glFinish and a pause;"
                       " glFinish %.1f ms, %.1f at most\n", Name(a),
                       three[i].pri != NULL ? ", pan in the helper" : (h ? ", helper above" : ""),
                       (unsigned long) all_wrong, (unsigned long) all_runs, fin_sum / fin_n / 1000.0, fin_max / 1000.0);
        }
    env_pri = NULL;
    cost_draw = 300.0;
    cost_resolve = 1500.0;
    build = 200.0;
    msg_late = 0;
}

/* glFinish that shows nothing: no pan, no switch asked for, none counted */
static void Nothing(void)
{
    ULONG a, s, f;

    a = K->flip->asked;
    s = K->flip->switches;
    f = K->flip->finishes;
    Finish();
    CHECK_INT(K->flip->asked, a);
    CHECK_INT(K->flip->switches, s);
    CHECK_INT(K->flip->finishes, f);
}

/* glFinish before the first present, in the middle of a frame, inside glBegin,
 * between mglLockBack and mglUnlockDisplay, behind another screen, after
 * another size, with mglEnableSync, and with a Radeon that takes too long */
static void test_finish_edge(void)
{
    MGLLockInfo li;
    ULONG i, last, sw, h;
    double t;

    for (i = 0; i < NTHREE; i++)
        for (h = 0; h < 2; h++)
        {
            if (h != 0 && asks[three[i].ask].flip == NULL)
                continue;
            env_pri = three[i].pri;
            help_high = h;
            Set(&asks[three[i].ask]);
            OpenAt(64, 48);
            watch = 1;
            /* before any present, nothing drawn and something drawn; the
             * line a flush read that left before its kick is not taken up */
            K->flip->a_valid = 1;
            K->flip->a_line = 0;
            K->flip->a_disp = 480;
            t = now;
            Nothing();
            CHECK(now - t < 300.0);
            K->flip->a_valid = 0;
            Part(0);
            Nothing();
            Part(1);
            Part(2);
            CHECK_INT(shown_id, ~0U);
            last = frame_id;
            Swap_();
            Finish();
            CHECK(OnShow(last, 3));
            /* the middle of a frame: the one before it is shown already, the
             * half drawn one is not */
            Frame(0);
            last = frame_id;
            Frame(1);
            Part(0);
            Finish();
            CHECK(OnShow(last, 3));
            Part(1);
            Nothing();
            CHECK(OnShow(last, 2));
            Part(2);
            /* inside glBegin, the Radeon idle: an error and nothing else */
            last = frame_id;
            Swap_();
            CHECK_INT(Card_WaitIdle(K), R2_OK);
            sw = K->flip->asked;
            CHECK_INT(core.prim, CORE_NO_PRIM);
            core.prim = GL_TRIANGLES;
            Hook_GLFinish(X);
            core.prim = CORE_NO_PRIM;
            CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
            CHECK_INT(K->flip->asked, sw);
            CHECK(!OnShow(last, 3));
            Finish();
            CHECK(OnShow(last, 3));
            /* inside a flush Card_WaitIdle does nothing: no pan either */
            last = frame_id;
            Frame(0);
            CHECK(K->pending != 0);
            K->in_flush = 1;
            Nothing();
            K->in_flush = 0;
            Finish();
            CHECK(OnShow(last, 3));
            /* the program holds a Picasso96 lock */
            last = frame_id;
            Frame(2);
            CHECK_INT(Hook_MGLLockBack(X, &li), GL_TRUE);
            CHECK(ctx.lb_lock != 0);
            Nothing();
            Hook_MGLUnlockDisplay(X);
            CHECK_INT(ctx.lb_lock, 0);
            Finish();
            CHECK(OnShow(last, 3));
            /* behind another screen: no pan there; shown when in front again */
            Frame(0);
            last = frame_id;
            Frame(0);
            Behind();
            pans = 0;
            t = now;
            Finish();
            CHECK(now - t < 2.0 * T_ + 40000.0);
            if (asks[three[i].ask].flip == NULL && env_pri == NULL)
                CHECK_INT(pans, 0);
            InFront();
            Finish();
            CHECK(OnShow(last, 3));
            /* mglEnableSync does nothing to three buffers */
            core.sync = (GLboolean) !core.sync;
            Frame(0);
            last = frame_id;
            Frame(3);
            Finish();
            CHECK(OnShow(last, 3));
            for (last = 0; last < 5; last++)
                Frame(last % 4);
            Clean(Name(&asks[three[i].ask]));
            CHECK_INT(K->flip->on_shown, 0);
            /* another size: nothing presented there yet */
            watch = 0;
            CHECK_INT(Rgl_ResizeContext(X, 80, 60), GL_TRUE);
            W = 80;
            H = 60;
            Hook_GLViewport(X, 0, 0, 80, 60);
            Reset();
            shown_id = ~0U;
            watch = 1;
            Nothing();
            last = frame_id;
            Frame(1);
            Finish();
            CHECK(OnShow(last, 3));
            for (last = 0; last < 5; last++)
                Frame(last % 4);
            Clean(Name(&asks[three[i].ask]));
            CloseIt();
            help_high = 0;
        }
    env_pri = NULL;
}

/* what glFinish after every present costs: no more than waiting for the Radeon
 * there, which is what it did before (pan in the program's task, whose pans wait for each other) */
static double Pace(BOOL finish, double draw, double resolve, double part)
{
    double t;
    ULONG i;

    OpenAt(48, 32);
    do
        To(BeamNext());
    while (!crt.inside);
    cost_draw = draw;
    cost_resolve = resolve;
    build = part;
    t = 0.0;
    for (i = 0; i < 80; i++)
    {
        if (i == 20)
        {
            t = now;
            Reset();
            shown_id = ~0U;
            watch = 1;
        }
        Frame(0);
        if (finish)
            Finish();
        else
            CHECK_INT(Card_WaitIdle(K), R2_OK);
    }
    t = (now - t) / 60000.0;
    Clean("pace");
    CHECK_INT(gaps, 0);
    CloseIt();
    return t;
}

/* pans low in the picture, each a little higher than the last: none is held,
 * and there is never a line-time pair to be had. glFinish does not wait for
 * one there, time after time */
static void Low(const struct Ask *a)
{
    ULONG i;
    double t;

    Set(a);
    OpenAt(48, 32);
    watch = 1;
    for (i = 0; i < 16; i++)
    {
        Blanks(2);
        while (!crt.inside)
            To(BeamNext());
        To(crt.t0 + PicTime() * (0.93 - 0.008 * (double) i) - 2500.0);
        Frame(0);
        t = now;
        Finish();
        CHECK(now - t < 3200.0);
        CHECK(crt.inside && now - crt.t0 > PicTime() * 0.6);
    }
    Clean(Name(a));
    CHECK_INT(K->flip->line_samples, 0);
    CloseIt();
}

static void test_finish_pace(void)
{
    static const struct { double draw, resolve, part; } at[] = {
        { 60.0, 400.0, 400.0 },     { 300.0, 1500.0, 4000.0 }, { 1000.0, 2000.0, 5200.0 },
        { 1000.0, 1500.0, 9000.0 }, { 7000.0, 2500.0, 1000.0 }, { 5000.0, 7000.0, 8000.0 }
    };
    ULONG i, s;
    double a, b;

    for (i = 0; i < NASK; i++)
    {
        if (asks[i].buffers != 3 || asks[i].flip != NULL)
            continue;
        cost_draw = 100.0;
        cost_resolve = 400.0;
        build = 100.0;
        Low(&asks[i]);
        for (s = 0; s < sizeof(at) / sizeof(at[0]); s++)
        {
            Set(&asks[i]);
            a = Pace(FALSE, at[s].draw, at[s].resolve, at[s].part);
            b = Pace(TRUE, at[s].draw, at[s].resolve, at[s].part);
            CHECK(b < a + 0.3);
            if (verbose || b >= a + 0.3)
                printf("  %s, line %lu: %.1f ms a frame with the wait alone, %.1f with glFinish\n", Name(&asks[i]),
                       (unsigned long) s, a, b);
        }
    }
    cost_draw = 300.0;
    cost_resolve = 1500.0;
    build = 200.0;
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
        Behind();
        n = K->hidden;
        pans = 0;
        for (i = 0; i < 3; i++)
            Frame(i);
        CHECK_INT(K->hidden, n + 3);
        CHECK_INT(pans, 0);
        InFront();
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

/* --- several contexts on the one Radeon (2026-12-31) --------------------------------------------------
 *
 * The chip keeps its state from one context's commands to the next one's. The
 * first context draws a frame in two halves; between them another context is
 * opened, draws and is closed again, in every way that differs for the
 * library. What the first one draws then must be what it draws when nobody
 * comes: the picture in its buffer pixel by pixel, the picture on the screen,
 * and at each draw every register it depends on -- behind another context's
 * commands each register and each vector on the chip holds garbage here, as
 * if that context had used all of them. */

#include "sprite.h"
#include "fshader.h"
#include "r2pvs.h"
#include "r2afs.h"

/* (core is the first context's) */
#define CORE_OF(r) ((struct Core *) (void *) (r))      /* its first member (rglint.h) */

static struct BitMap *more_bm[NMORE];           /* a bitmap context's */
static struct Screen wb_scr;                    /* a screen on the Radeon with the program's window on it */
static struct Window wb_win;

/* the registers a context wrote so far, and what it left in them; the
 * stipple's rows go in through an address register */
static UBYTE wrote[0x8000 / 4];
static ULONG stip[32], stip_at;

static void Wrote(ULONG reg, ULONG v)
{
    if (reg >= 0x8000)
        return;
    wrote[reg / 4] = 1;
    if (reg == 0x1cc8)                          /* RE_STIPPLE_ADDR, _DATA */
        stip_at = v;
    else if (reg == 0x1ccc)
        stip[stip_at++ & 31] = v;
}

static ULONG garbage;                           /* 0: the chip as the other context left it */
static ULONG g0_vec[0x200 * 4];                 /* the vectors as a run finds them */
static ULONG rnd_;
static ULONG Rnd(void) { rnd_ = rnd_ * 1664525U + 1013904223U; return rnd_ ^ (rnd_ >> 13); }

static void Garbage(void)
{
    ULONG i;

    for (i = 0; i < 0x8000 / 4; i++)
        if (wrote[i])
            sim.reg[i] = Rnd();
    for (i = 0; i < 0x200 * 4; i++)
    {
        sim.vecraw[i] = Rnd();
        sim.vec[i] = (float) (LONG) sim.vecraw[i] / 65536.0f;
    }
    for (i = 0; i < 32; i++)
        stip[i] = Rnd();
}

/* (core31.c's, vprog.c's own) */
#define O_STIPPLE_ADDR  0x1cc8
#define O_STIPPLE_DATA  0x1ccc
#define O_STIPPLE_ON    0x1UL                   /* RE_CNTL */
#define O_ROP_ON        (1UL << 6)              /* RB3D_CNTL */
#define O_FOG_ON        (1UL << 22)             /* PP_CNTL */
#define O_PROGRAM_ON    R2PVS_VAP_PROG_VTX_SHADER_ENABLE /* SE_VAP_CNTL */

/* the draws of the first context: the chip's state at each */
#define NDRAW 48
struct Seen_ { ULONG reg[0x8000 / 4]; ULONG vec[0x200 * 4]; ULONG stip[32]; };
static struct Seen_ alone[NDRAW], here[NDRAW];
static struct Seen_ *rec;                       /* where Drew puts them, NULL nowhere */
static ULONG rec_n, alone_n;

static void Drew(struct Rgl *r)
{
    if (r != &ctx || rec == NULL)
        return;
    if (rec_n < NDRAW)
    {
        memcpy(rec[rec_n].reg, sim.reg, sizeof(sim.reg));
        memcpy(rec[rec_n].vec, sim.vecraw, sizeof(sim.vecraw));
        memcpy(rec[rec_n].stip, stip, sizeof(stip));
    }
    rec_n++;
}

/* --- what the first context draws: the state set once, before the first frame */

static struct CoreVProg o_prog;
static struct CoreFShader o_fs;
static UBYTE o_blob[1024];
static ULONG o_len;

static void Dw(ULONG v)
{
    o_blob[o_len++] = (UBYTE) (v >> 24);
    o_blob[o_len++] = (UBYTE) (v >> 16);
    o_blob[o_len++] = (UBYTE) (v >> 8);
    o_blob[o_len++] = (UBYTE) v;
}

#define O_SRC(i, cls) ((ULONG) R2PVS_MAKE_SRC(i, R2PVS_SEL_X, R2PVS_SEL_Y, R2PVS_SEL_Z, R2PVS_SEL_W, \
                                              R2PVS_IN_CLASS_##cls, 0))
#define O_DST(cls, mask) ((ULONG) R2PVS_MAKE_OP(0, R2PVS_OUT_CLASS_##cls, 0, mask))

/* the position through the matrix, the colour times program.env[3] */
static void Programs(void)
{
    static const ULONG mask[4] = { R2PVS_OUT_WRITE_X, R2PVS_OUT_WRITE_Y, R2PVS_OUT_WRITE_Z, R2PVS_OUT_WRITE_W };
    static const float konst[4] = { 0.75f, 0.5f, 1.0f, 1.0f };
    const char *why;
    struct CoreFSArg a[2];
    ULONG i;

    o_len = 0;
    Dw(RVP_MAGIC);
    Dw(((ULONG) RVP_VERSION << 16) | RVP_HDR_SIZE);
    Dw((5UL << 16) | 5);
    Dw((3UL << 16) | 5);
    Dw(0);
    Dw(RVP_IN_POS | RVP_IN_COLOR0);
    Dw(RVP_OUT_POS | RVP_OUT_COLOR0);
    while (o_len < RVP_HDR_SIZE)
        Dw(0);
    for (i = 0; i < 4; i++)
    {
        Dw(O_DST(POS, mask[i]) | R2PVS_OP_DOT);
        Dw(O_SRC(i, PARAM));
        Dw(O_SRC(R2PVS_IN_POS, ATTR));
        Dw((ULONG) R2PVS_UNUSED(O_SRC(R2PVS_IN_POS, ATTR)));
    }
    Dw(O_DST(COLOR, R2PVS_OUT_WRITE_ALL) | R2PVS_OP_MUL);
    Dw(O_SRC(R2PVS_IN_COLOR0, ATTR));
    Dw(O_SRC(4, PARAM));
    Dw((ULONG) R2PVS_UNUSED(O_SRC(4, PARAM)));
    for (i = 0; i < 4; i++)
    {
        Dw((i << 16) | RVP_BIND_MATRIX);
        Dw(((ULONG) RVP_MTX_MVP << 16) | i);
    }
    Dw((4UL << 16) | RVP_BIND_ENV);
    Dw(3UL << 16);
    memset(&o_prog, 0, sizeof(o_prog));
    CHECK_INT(VProg_Load(&o_prog, o_blob, o_len, &why), 0);

    /* the colour times a constant */
    a[0].index = GL_PRIMARY_COLOR;
    a[0].rep = GL_NONE;
    a[0].mod = 0;
    a[1] = a[0];
    a[1].index = R2AFS_GL_CON_0_ATI;
    FShader_Init(&o_fs);
    CHECK_INT(FShader_Begin(&o_fs), 0);
    CHECK_INT(FShader_SetConstant(&o_fs, R2AFS_GL_CON_0_ATI, konst), 0);
    CHECK_INT(FShader_ColorOp(&o_fs, R2AFS_GL_MUL_ATI, R2AFS_GL_REG_0_ATI, GL_NONE, 0, 2, a), 0);
    CHECK_INT(FShader_AlphaOp(&o_fs, R2AFS_GL_MUL_ATI, R2AFS_GL_REG_0_ATI, 0, 2, a), 0);
    CHECK_INT(FShader_End(&o_fs), 0);
}

static void Checks(struct Core *c, ULONG name, ULONG a, ULONG b)
{
    ULONG t[64], i;

    for (i = 0; i < 64; i++)
        t[i] = ((i ^ (i >> 3)) & 1) ? a : b;
    Core_BindTexture(c, GL_TEXTURE_2D, name);
    Core_TexParameteri(c, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(c, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_TexImage2D(c, GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
}

enum { S_PLAIN, S_TEXTURE, S_UNITS, S_LIGHT, S_PROGRAM, S_POINTS, S_MASKS, S_STENCIL, NSCENE };
static const char *const scene_name[NSCENE] = { "plain", "texture", "two units", "light and fog", "program and shader",
                                                "point sprites", "stipple, logic op, clip plane", "stencil" };

static void Scene(struct Rgl *r, ULONG scene)
{
    static const float pos[4] = { 0.3f, 0.4f, 1.0f, 0.0f }, half[4] = { 0.5f, 0.75f, 0.25f, 1.0f };
    static const float env3[4] = { 0.5f, 1.0f, 0.75f, 1.0f }, plane[4] = { 1.0f, 0.0f, 0.0f, 0.5f };
    static const float dens[1] = { 0.4f };
    static const double cplane[4] = { 1.0, 0.5, 0.0, 0.4 };
    struct Core *c;
    UBYTE rows[128];
    ULONG i;

    c = CORE_OF(r);
    switch (scene)
    {
    case S_TEXTURE:
        Checks(c, 1, 0xff30c0ffUL, 0x20ff4010UL);
        Core_Enable(c, GL_TEXTURE_2D, 1);
        Core_TexEnvi(c, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        Core_Enable(c, GL_BLEND, 1);
        Core_BlendFunc(c, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        Core_Enable(c, GL_ALPHA_TEST, 1);
        Core_AlphaFunc(c, GL_GREATER, 0.05f);
        Core_Enable(c, GL_DEPTH_TEST, 1);
        Core_DepthFunc(c, GL_LEQUAL);
        Core_DepthRange(c, 0.1, 0.9);
        Core_Enable(c, GL_SCISSOR_TEST, 1);
        Core_Scissor(c, 3, 5, (LONG) c->target.width - 9, (LONG) c->target.height - 11);
        Core_ColorMask(c, 1, 1, 0, 1);
        Core_Enable(c, GL_CULL_FACE, 1);
        Core_CullFace(c, GL_BACK);
        Core_Enable(c, GL_POLYGON_OFFSET_FILL, 1);
        Core_PolygonOffset(c, 1.0f, 2.0f);
        Core_MatrixMode(c, GL_PROJECTION);
        Core_Frustum(c, -1.0, 1.0, -1.0, 1.0, 1.0, 8.0);
        Core_MatrixMode(c, GL_MODELVIEW);
        Core_Translatef(c, 0.1f, 0.0f, -1.6f);
        break;
    case S_UNITS:
        Checks(c, 1, 0xffffffffUL, 0xff404040UL);
        Checks(c, 2, 0xff00ffffUL, 0xffff8000UL);
        Core_BindTexture(c, GL_TEXTURE_2D, 1);
        Core_Enable(c, GL_TEXTURE_2D, 1);
        Core_ActiveTexture(c, GL_TEXTURE1_ARB);
        Core_BindTexture(c, GL_TEXTURE_2D, 2);
        Core_Enable(c, GL_TEXTURE_2D, 1);
        Core_TexEnvi(c, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_BLEND);
        Core_TexEnvfv(c, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, half);
        Core_ActiveTexture(c, GL_TEXTURE0_ARB);
        Core_Enable(c, GL_BLEND, 1);
        Core_BlendFuncSeparate(c, GL_ONE, GL_ONE, GL_ZERO, GL_ONE);
        Core_ShadeModel(c, GL_FLAT);
        break;
    case S_LIGHT:
        Core_Enable(c, GL_LIGHTING, 1);
        Core_Enable(c, GL_LIGHT0, 1);
        Core_Lightfv(c, GL_LIGHT0, GL_POSITION, pos, 4);
        Core_Lightfv(c, GL_LIGHT0, GL_DIFFUSE, half, 4);
        Core_LightModelfv(c, GL_LIGHT_MODEL_AMBIENT, half, 4);
        Core_Materialfv(c, GL_FRONT_AND_BACK, GL_AMBIENT, half, 4);
        Core_Materialfv(c, GL_FRONT_AND_BACK, GL_SPECULAR, half, 4);
        Core_Enable(c, GL_NORMALIZE, 1);
        Core_Enable(c, GL_FOG, 1);
        Core_Fogfv(c, GL_FOG_COLOR, half, 4);
        Core_Fogfv(c, GL_FOG_DENSITY, dens, 1);
        Checks(c, 1, 0xffffffffUL, 0xff804020UL);
        Core_Enable(c, GL_TEXTURE_2D, 1);
        Core_TexGeni(c, GL_S, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
        Core_TexGenfv(c, GL_S, GL_OBJECT_PLANE, plane, 4);
        Core_TexGenEnable(c, GL_TEXTURE_GEN_S, 1);
        break;
    case S_PROGRAM:
        VProg_Env(c, 3, env3);
        VProg_Bind(c, &o_prog);
        VProg_Enable(c, 1);
        VProg_FsBind(c, &o_fs);
        VProg_FsEnable(c, 1);
        break;
    case S_POINTS:
        Checks(c, 1, 0xff00ff00UL, 0xffff00ffUL);
        Core_Enable(c, GL_TEXTURE_2D, 1);
        Core_PointSize(c, 9.0f);
        CHECK_INT(Core31_Enable(c, GL_POINT_SPRITE_ARB, 1), 1);
        Core_TexEnvi(c, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, 1);
        break;
    case S_MASKS:
        for (i = 0; i < 128; i++)
            rows[i] = (UBYTE) (0x35 * i + (i >> 2));
        Core31_PolygonStipple(c, rows);
        Core_Enable(c, GL_POLYGON_STIPPLE, 1);
        Core31_LogicOp(c, GL_XOR);
        Core_Enable(c, GL_COLOR_LOGIC_OP, 1);
        Core31_ClipPlane(c, GL_CLIP_PLANE0, cplane);
        CHECK_INT(Core31_Enable(c, GL_CLIP_PLANE0, 1), 1);
        break;
    case S_STENCIL:
        CHECK_INT(Core31_Z24(c), GL_NO_ERROR);
        Core_Enable(c, GL_STENCIL_TEST, 1);
        Core31_StencilCap(c);
        Core31_StencilFunc(c, GL_NOTEQUAL, 3, 0x7f);
        Core31_StencilOp(c, GL_KEEP, GL_INCR, GL_REPLACE);
        Core31_StencilMask(c, 0x3f);
        Core_Enable(c, GL_DEPTH_TEST, 1);
        break;
    }
    CHECK_INT(Core_GetError(c), GL_NO_ERROR);
}

/* one draw as the library's hooks make it (rgl31.c's V31_Prep and V31_Post, a program's part) */
static void Shot(struct Rgl *r, ULONG mode, float x0, float y0, float x1, float y1, float z, ULONG rgba)
{
    struct Core *c;
    ULONG i, n;
    float x, y;

    c = CORE_OF(r);
    if (Sprite_Active(c) || Core31_Active(c))
    {
        Sprite_Sync(c);
        (void) Core31_Prep(c);
        Sprite_Points(c, mode);
    }
    if (VProg_Enabled(c))
        CHECK_INT(VProg_Prepare(c), 0);
    n = (mode == GL_POINTS) ? 1 : 4;
    Core_Begin(c, mode);
    for (i = 0; i < n; i++)
    {
        x = (i == 1 || i == 2) ? x1 : x0;
        y = (i >= 2) ? y1 : y0;
        Core_Color4ub(c, (rgba >> 24) & 255, (rgba >> 16) & 255, (rgba >> 8) & 255, rgba & 255);
        Core_Normal3f(c, x * 0.5f, 0.2f, 0.8f);
        Core_MultiTexCoord2f(c, GL_TEXTURE1_ARB, y, x);
        Core_TexCoord2f(c, x, y);
        Core_Vertex3f(c, x, y, z);
    }
    Core_End(c);
    Sprite_Post(c);
    Core31_Post(c);
}

static void Clear_(struct Rgl *r, float g, ULONG more_)
{
    VProg_Quiet(CORE_OF(r), 1);                   /* (rgltable.c) */
    Core_ClearColor(CORE_OF(r), 0.2f, g, 0.4f, 1.0f);
    Core_Clear(CORE_OF(r), GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | more_);
    VProg_Quiet(CORE_OF(r), 0);
}

static void Half_(struct Rgl *r, ULONG scene, ULONG half)
{
    ULONG mode;

    mode = (scene == S_POINTS) ? GL_POINTS : GL_QUADS;
    if (half == 0)
    {
        Clear_(r, 0.3f, scene == S_STENCIL ? GL_STENCIL_BUFFER_BIT : 0);
        Shot(r, mode, -0.8f, -0.7f, 0.2f, 0.4f, 0.1f, 0xff8040ffUL);
        Shot(r, mode, -0.3f, -0.2f, 0.6f, 0.9f, -0.1f, 0x40c0ff80UL);
    }
    else
    {
        Shot(r, mode, -0.5f, 0.1f, 0.8f, 0.7f, 0.2f, 0x20ff60ffUL);
        Shot(r, mode, 0.0f, -0.9f, 0.9f, 0.0f, -0.2f, 0xe0e020c0UL);
    }
}

/* --- the other contexts */

enum { O_SCREEN, O_BITMAP, O_WINDOW };

static ULONG MoreAsk(ULONG i, ULONG kind, ULONG w, ULONG h)
{
    struct CardOpts o;
    char why[128];
    ULONG res;

    memset(&more[i], 0, sizeof(more[i]));
    o.heap_top = 0;
    Card_Buffers = 2;
    env_flip = env_ss = NULL;
    if (kind == O_SCREEN)
        res = Card_Open(&more[i].rad, w, h, depth, 0, 1, why, sizeof(why));
    else if (kind == O_BITMAP)
    {
        more_bm[i] = Make(w, h, depth / 8);
        res = Card_OpenBitMap(&more[i].rad, more_bm[i], &o, 1, why, sizeof(why));
    }
    else
    {
        memset(&wb_scr, 0, sizeof(wb_scr));
        memset(&wb_win, 0, sizeof(wb_win));
        more_bm[i] = wb_scr.RastPort.BitMap = Make(w + 32, h + 32, depth / 8);
        wb_scr.ViewPort.mode = 0x50001000UL + depth / 8;
        wb_scr.Width = (WORD) (w + 32);
        wb_scr.Height = (WORD) (h + 32);
        wb_win.WScreen = &wb_scr;
        wb_win.RPort = &wb_scr.RastPort;
        wb_win.Width = (WORD) (w + 8);
        wb_win.Height = (WORD) (h + 8);
        wb_win.BorderLeft = wb_win.BorderTop = wb_win.BorderRight = wb_win.BorderBottom = 4;
        res = Card_OpenWindow(&more[i].rad, &wb_win, &o, 1, why, sizeof(why));
    }
    if (verbose && res != CARD_OK)
        printf("  not opened: %s\n", why);
    return res;
}

static void MoreOpen(ULONG i, ULONG kind)
{
    struct CoreTarget t;
    struct CoreEnv e;
    struct Rgl *r;

    r = &more[i];
    CHECK_INT(MoreAsk(i, kind, 80, 60), CARD_OK);
    more_on |= 1UL << i;
    r->real = 1;
    r->kind = r->rad.kind;
    r->owner = running;
    r->rad.overlap = overlap;
    Card_ReadSwitches(&r->rad);
    Card_Target(&r->rad, &t);
    e.alloc = EnvA;
    e.alloc_raw = NULL;
    e.free = EnvF;
    e.wait_idle = EnvI;
    e.env = r;
    CHECK_INT(Core_Init(CORE_OF(r), &r->rad.cs, &e, &t, r->rad.heap_gpu, NULL, r->rad.heap_size), GL_NO_ERROR);
    Rgl_ViewsAttach(r);
    Card_Attach(&r->rad, CORE_OF(r));
    Core_SetVram(CORE_OF(r), EnvB, EnvE, r->rad.staging);
    r->next = rgl_list;
    rgl_list = r;
    Core_Enable(CORE_OF(r), GL_DITHER, 0);
    Core_Viewport(CORE_OF(r), 0, 0, (LONG) t.width, (LONG) t.height);
}

static void MoreClose(ULONG i)
{
    struct Rgl **p;
    struct Rgl *r;

    r = &more[i];
    for (p = &rgl_list; *p != NULL && *p != r; p = &(*p)->next)
        ;
    CHECK(*p == r);
    *p = r->next;
    VProg_Free(CORE_OF(r));
    Core31_Free(CORE_OF(r));
    Core_Free(CORE_OF(r));
    Card_Close(&r->rad);
    CHECK_INT(r->rad.lost, 0);
    more_on &= ~(1UL << i);
    if (more_bm[i] != NULL)
        Gone(more_bm[i]);
    more_bm[i] = NULL;
    memset(r, 0xee, sizeof(*r));                /* freed (rgl.c) */
}

/* it draws a frame of its own with much of the state, and shows it; the
 * chip then holds what it left, and garbage everywhere */
static void MoreDraw(ULONG i, ULONG swap)
{
    ULONG d;

    d = more[i].rad.dwords;
    if (more[i].frame++ == 0)
        Scene(&more[i], S_MASKS);               /* (GLBench: the closed screen's stipple was still on) */
    Clear_(&more[i], 0.9f, 0);
    Shot(&more[i], GL_QUADS, -0.9f, -0.9f, 0.9f, 0.9f, 0.0f, 0xffffffffUL);
    if (swap)
    {
        CHECK_INT(Card_Flush(&more[i].rad, TRUE), R2_OK);
        Core_GpuIdle(CORE_OF(&more[i]));
    }
    else
        CHECK_INT(Card_Flush(&more[i].rad, FALSE), R2_OK);
    CHECK_INT(more[i].rad.lost, 0);
    CHECK(more[i].rad.dwords != d);
    IdleWait();
    if (garbage)
        Garbage();
}

enum { E_NONE, E_SCREEN, E_BITMAP, E_WINDOW, E_NOSWAP, E_FLUSHED, E_FULL, E_UNDRAWN, E_REFUSED, E_REFUSED_THEN,
       E_TWO, E_TWO_BACK, E_STAYS, E_BEGIN, E_LOCKED, E_TASK, E_TASK_IDLE, E_TASK_UNDRAWN, E_TASK_OPEN, E_TASK_RESET, E_TASK_RESET_OPEN,
       E_TASK_BROKEN, E_TASK_FULL, E_TASK_FLUSH, E_HANDED, NEVENT };
static const char *const event_name[NEVENT] = {
    "nobody", "a screen opened, drew, closed", "a bitmap's", "a window's", "... drew without showing it",
    "... the first context's commands flushed before", "... the first context drew while it was open",
    "opened and closed, nothing drawn", "refused", "refused, then another one",
    "two, the first closed first", "two, the last closed first", "one stays open", "opened inside glBegin", "opened under mglLockBack",
    "another program's", "another program's, nothing collected",
    "another program's, nothing drawn", "another program's stays open", "another program's reset the engine, nothing drawn",
    "another program's reset the engine and stays open", "another program's reset the engine and was refused",
    "another program's, the first context drew while it was open",
    "another program's between two flushes with nothing to do", "opened by a task that no longer draws with the first"
};

/* what may be lost of the frame it comes in (cardflip.c says why): commands
 * collected when another program's context draws (whole: they began with the
 * whole state, behind a present that copies), or begun behind it without a
 * glClear; the same inside glBegin. Nothing before the frame's glClear (at 1). */
static BOOL Loses(ULONG event, ULONG at, BOOL whole)
{
    switch (event)
    {
    case E_BEGIN:
        return (BOOL) !whole;
    case E_LOCKED:
    case E_TASK:
    case E_TASK_OPEN:
    case E_TASK_RESET:
    case E_TASK_RESET_OPEN:
    case E_TASK_BROKEN:
        return (BOOL) (at == 0 && !whole);
    case E_TASK_IDLE:
    case E_HANDED:
        return (BOOL) (at == 0);
    }
    return FALSE;
}

/* another task never writes into the first context's core, nor its commands */
static struct Core core_was;
static ULONG *cs_was;
static void Other(void)
{
    running = &other.pr_Task;
    memcpy(&core_was, &core, sizeof(core));
    cs_was = K->cs.ptr;
}
static void Back(void)
{
    CHECK(memcmp(&core_was, &core, sizeof(core)) == 0);
    CHECK(cs_was == K->cs.ptr);
    running = &me.pr_Task;
}

static void Event(ULONG event)
{
    struct RenderInfo ri;
    struct Seen_ *was;
    LONG lock;

    switch (event)
    {
    case E_NONE:
        break;
    case E_SCREEN:
    case E_BITMAP:
    case E_WINDOW:
        MoreOpen(0, event == E_SCREEN ? O_SCREEN : event == E_BITMAP ? O_BITMAP : O_WINDOW);
        MoreDraw(0, 1);
        MoreDraw(0, 1);
        MoreClose(0);
        break;
    case E_NOSWAP:
        MoreOpen(0, O_SCREEN);
        MoreDraw(0, 0);
        MoreClose(0);
        break;
    case E_FLUSHED:
        CHECK_INT(Card_Flush(K, FALSE), R2_OK);
        MoreOpen(0, O_SCREEN);
        MoreDraw(0, 1);
        MoreClose(0);
        break;
    case E_FULL:                                /* (its buffer full: a flush in the middle) */
        MoreOpen(0, O_BITMAP);
        CHECK_INT(Card_Flush(K, FALSE), R2_OK);
        MoreDraw(0, 1);
        was = rec;
        rec = NULL;                             /* (a draw more than alone, nothing in sight) */
        Shot(&ctx, GL_QUADS, 5.0f, 5.0f, 6.0f, 6.0f, 0.0f, 0);
        nested = K;
        nested_n = 0;
        CHECK_INT(Card_Flush(K, FALSE), R2_OK);
        CHECK(nested_n != 0);
        nested = NULL;
        IdleWait();
        rec = was;
        MoreDraw(0, 1);
        MoreClose(0);
        break;
    case E_UNDRAWN:
        MoreOpen(0, O_SCREEN);
        MoreClose(0);
        break;
    case E_REFUSED:
        /* no mode of this size */
        CHECK(MoreAsk(0, O_SCREEN, 1000, 1000) != CARD_OK);
        break;
    case E_REFUSED_THEN:
        CHECK(MoreAsk(0, O_SCREEN, 1000, 1000) != CARD_OK);
        Core_Enable(&core, GL_DITHER, 1);
        Core_Enable(&core, GL_DITHER, 0);
        CHECK_INT(Core_Validate(&core), R2_OK);
        CHECK_INT(Card_Flush(K, FALSE), R2_OK);
        MoreOpen(0, O_SCREEN);
        MoreDraw(0, 1);
        MoreClose(0);
        break;
    case E_TWO:
    case E_TWO_BACK:
        MoreOpen(0, O_SCREEN);
        MoreDraw(0, 1);
        MoreOpen(1, O_BITMAP);
        MoreDraw(1, 1);
        MoreDraw(0, 1);
        MoreClose(event == E_TWO ? 0 : 1);
        MoreDraw(event == E_TWO ? 1 : 0, 1);
        MoreClose(event == E_TWO ? 1 : 0);
        break;
    case E_STAYS:
        MoreOpen(0, O_BITMAP);
        MoreDraw(0, 1);
        break;
    case E_BEGIN:
        Core_Begin(&core, GL_TRIANGLES);
        MoreOpen(0, O_SCREEN);
        MoreDraw(0, 1);
        MoreClose(0);
        Core_End(&core);
        break;
    case E_LOCKED:                              /* (rglread.c Hook_MGLLockBack) */
        lock = p96LockBitMap(K->b[CARD_TARGET].bm, (UBYTE *) &ri, sizeof(ri));
        K->b[CARD_TARGET].lock = ctx.lb_lock = lock;
        MoreOpen(0, O_SCREEN);
        MoreDraw(0, 1);
        MoreClose(0);
        CHECK_INT(K->b[CARD_TARGET].lock, lock);        /* still the program's */
        p96UnlockBitMap(K->b[CARD_TARGET].bm, lock);
        K->b[CARD_TARGET].lock = ctx.lb_lock = 0;
        break;
    case E_TASK_IDLE:
        CHECK_INT(Card_Flush(K, FALSE), R2_OK);
        /* fall through */
    case E_TASK:
        Other();
        MoreOpen(0, O_SCREEN);
        MoreDraw(0, 1);
        MoreClose(0);
        Back();
        break;
    case E_TASK_FULL:
        Other();
        MoreOpen(0, O_SCREEN);
        Back();
        CHECK_INT(Card_WaitIdle(K), R2_OK);      /* (glFinish) */
        Other();
        MoreDraw(0, 1);
        MoreClose(0);
        Back();
        break;
    case E_TASK_FLUSH:                          /* (glFlush, glFinish behind one another) */
        CHECK_INT(Card_Flush(K, FALSE), R2_OK);
        Other();
        MoreOpen(0, O_SCREEN);
        MoreDraw(0, 1);
        MoreClose(0);
        Back();
        CHECK_INT(Card_Flush(K, FALSE), R2_OK);
        break;
    case E_HANDED:                              /* (the first context's flushes come from another task) */
        running = &other.pr_Task;
        Core_Enable(&core, GL_DITHER, 1);
        Core_Enable(&core, GL_DITHER, 0);
        CHECK_INT(Core_Validate(&core), R2_OK);
        CHECK_INT(Card_Flush(K, FALSE), R2_OK);
        Other();
        running = &me.pr_Task;
        MoreOpen(0, O_SCREEN);
        MoreDraw(0, 1);
        MoreClose(0);
        Back();
        break;
    case E_TASK_RESET:
        stuck_next = 1;
        resets = 0;
        /* fall through */
    case E_TASK_UNDRAWN:
        Other();
        MoreOpen(0, O_SCREEN);
        MoreClose(0);
        Back();
        CHECK_INT(event == E_TASK_RESET ? resets : 1, 1);
        break;
    case E_TASK_RESET_OPEN:
        stuck_next = 1;
        resets = 0;
        Other();
        MoreOpen(0, O_BITMAP);
        Back();
        CHECK_INT(resets, 1);
        break;
    case E_TASK_BROKEN:
        stuck_next = broken = 1;
        resets = 0;
        Other();
        CHECK(MoreAsk(0, O_SCREEN, 80, 60) != CARD_OK);
        Back();
        broken = 0;
        CHECK_INT(resets, 1);
        break;
    case E_TASK_OPEN:
        Other();
        MoreOpen(0, O_BITMAP);
        MoreDraw(0, 1);
        Back();
        break;
    }
}

/* a register that takes no part in this draw (s: the draw alone) */
#define COMB_CONST(u) (R_PP_TXCBLEND_0 + (u) * R_PP_TXBLEND_STRIDE)
static BOOL Constant(const struct Seen_ *s, ULONG n)        /* does a stage read PP_TFACTOR_n? */
{
    ULONG u, i, a, arg, sel;

    for (u = 0; u < 8; u++)
    {
        if (u < 6 && !(s->reg[R_PP_CNTL / 4] & (R_TEX_BLEND_0_ENABLE << u)) && s->reg[R_PP_CNTL_X / 4] == 0)
            continue;
        for (a = 0; a < 2; a++)
        {
            sel = s->reg[(COMB_CONST(u) + 8 * a + 4) / 4];
            for (i = 0; i < 3; i++)
            {
                arg = (s->reg[(COMB_CONST(u) + 8 * a) / 4] >> (5 * i)) & 31;
                if (((arg == 8 || arg == 9) && ((sel >> R_TXC_TFACTOR_SEL_SHIFT) & 7) == n)
                    || ((arg == 26 || arg == 27) && ((sel >> 4) & 7) == n))
                    return TRUE;
            }
        }
    }
    return FALSE;
}

static BOOL Apart(const struct Seen_ *s, ULONG reg)
{
    ULONG u, pp;
    BOOL clear;

    if (reg == R_WAIT_UNTIL || reg == R_RB3D_DSTCACHE_CTLSTAT || reg == R_RB3D_ZCACHE_CTLSTAT || reg == R_SCRATCH_REG2
        || reg == R_CRTC_GUI_TRIG_VLINE || reg == R_SE_TCL_STATE_FLUSH || reg == R_SE_TCL_VECTOR_INDX_REG
        || reg == R_SE_TCL_VECTOR_DATA_REG || reg == R_SE_TCL_SCALAR_INDX_REG || reg == R_SE_TCL_SCALAR_DATA_REG
        || reg == O_STIPPLE_ADDR || reg == O_STIPPLE_DATA)
        return TRUE;                            /* no state */
    if (reg == R_RB3D_COLOROFFSET)
        return TRUE;                            /* one of three buffers: stray and the picture look after it */
    clear = (BOOL) !(s->reg[R_SE_VAP_CNTL / 4] & R_VAP_TCL_ENABLE);
    pp = s->reg[R_PP_CNTL / 4];
    if (reg == R_PP_FOG_COLOR)
        return (BOOL) !(pp & O_FOG_ON);
    if (reg == R_RE_MISC)
        return (BOOL) (clear || !(s->reg[R_RE_CNTL / 4] & O_STIPPLE_ON));
    if (reg == R_RB3D_ROPCNTL)
        return (BOOL) !(s->reg[R_RB3D_CNTL / 4] & O_ROP_ON);
    if (reg == R_SE_TCL_UCP_VERT_BLEND_CTL)
        return clear;
    if (reg == 0x22d0 || reg == 0x22d4)         /* VAP_PVS_CNTL */
        return (BOOL) !(s->reg[R_SE_VAP_CNTL / 4] & O_PROGRAM_ON);
    if (reg >= R_PP_TFACTOR_0 && reg < R_PP_TFACTOR_0 + 8 * R_PP_TFACTOR_STRIDE)
        return (BOOL) !Constant(s, (reg - R_PP_TFACTOR_0) / R_PP_TFACTOR_STRIDE);
    /* a texture unit that is off, a combiner that is off */
    for (u = 0; u < 6; u++)
    {
        if (!(pp & (R_TEX_0_ENABLE << u))
            && ((reg >= R_PP_TXFILTER_0 + u * R_PP_TXUNIT_STRIDE && reg < R_PP_TXFILTER_0 + (u + 1) * R_PP_TXUNIT_STRIDE)
                || reg == R_PP_TXOFFSET_0 + u * R_PP_TXOFFSET_STRIDE))
            return TRUE;
        if (!(pp & (R_TEX_BLEND_0_ENABLE << u)) && s->reg[R_PP_CNTL_X / 4] == 0
            && reg >= R_PP_TXCBLEND_0 + u * R_PP_TXBLEND_STRIDE && reg < R_PP_TXCBLEND_0 + (u + 1) * R_PP_TXBLEND_STRIDE)
            return TRUE;
    }
    return FALSE;
}

/* the chip's state at draw n of the frame, against the one alone */
static ULONG Differs(ULONG n, const char *what)
{
    ULONG i, bad, x;

    bad = 0;
    for (i = 0; i < 0x8000 / 4; i++)
        if (wrote[i] && (x = here[n].reg[i] ^ alone[n].reg[i]) != 0 && !Apart(&alone[n], i * 4))
        {
            /* RE_CNTL's stipple stays on for a clear behind a stippled draw, unless the whole
             * state went between them */
            if (i == R_RE_CNTL / 4 && x == O_STIPPLE_ON && !(alone[n].reg[R_SE_VAP_CNTL / 4] & R_VAP_TCL_ENABLE))
                continue;
            if (bad++ < 40 && verbose)
                printf("    draw %lu, %s: register 0x%04lx = 0x%08lx, alone 0x%08lx\n", (unsigned long) n, what,
                       (unsigned long) i * 4, (unsigned long) here[n].reg[i], (unsigned long) alone[n].reg[i]);
        }
    if (alone[n].reg[R_SE_VAP_CNTL / 4] & R_VAP_TCL_ENABLE)
        for (i = 0; i < 0x200 * 4; i++)         /* matrices, lights, the program: what the context sent alone */
            if (alone[n].vec[i] != g0_vec[i] && here[n].vec[i] != alone[n].vec[i] && bad++ < 40 && verbose)
                printf("    draw %lu, %s: vector 0x%03lx.%lu = 0x%08lx, alone 0x%08lx\n", (unsigned long) n, what,
                       (unsigned long) i / 4, (unsigned long) i & 3, (unsigned long) here[n].vec[i],
                       (unsigned long) alone[n].vec[i]);
    if ((alone[n].reg[R_RE_CNTL / 4] & O_STIPPLE_ON) && (alone[n].reg[R_SE_VAP_CNTL / 4] & R_VAP_TCL_ENABLE))
        for (i = 0; i < 32; i++)
            if (here[n].stip[i] != alone[n].stip[i] && bad++ < 40 && verbose)
                printf("    draw %lu, %s: stipple row %lu = 0x%08lx, alone 0x%08lx\n", (unsigned long) n, what,
                       (unsigned long) i, (unsigned long) here[n].stip[i], (unsigned long) alone[n].stip[i]);
    return bad;
}

struct Pic { ULONG px[96 * 2 * 72 * 2]; ULONG n; };
static struct Pic pic_alone[2], pic_here[2];
static void Take(struct Pic *p, ULONG gpu, ULONG pitch, ULONG w, ULONG h)
{
    ULONG x, y;

    p->n = 0;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            p->px[p->n++] = Sim_Pixel(&sim, gpu, pitch, core.target.color_format, x, y);
}
static ULONG Unlike(const struct Pic *a, const struct Pic *b)
{
    ULONG i, n;

    CHECK_INT(a->n, b->n);
    for (i = n = 0; i < a->n && i < b->n; i++)
        n += (a->px[i] != b->px[i]);
    return n;
}

/* A program with this scene: two frames, the event in the third's middle
 * (at 0, before its first command at 1), then one more. The third frame and
 * the last are looked at in the buffer they were drawn into; the draws' state
 * goes to seen. */
static void Play(const struct Ask *a, ULONG scene, ULONG event, ULONG at, struct Seen_ *seen_, struct Pic *pic)
{
    ULONG n, i;

    Set(a);
    rnd_ = 1;                                   /* the chip as it was found: the same each time */
    Garbage();
    memcpy(g0_vec, sim.vecraw, sizeof(g0_vec));
    OpenAt(64, 48);
    Scene(&ctx, scene);
    for (n = 0; n < 4; n++)
    {
        if (n == 2)
        {
            IdleWait();
            stray = 0;
            rec = seen_;
            rec_n = 0;
        }
        if (n == 2 && at == 1)
            Event(event);
        Half_(&ctx, scene, 0);
        if (n == 2 && at == 0)
            Event(event);
        Half_(&ctx, scene, 1);
        if (n >= 2)
        {
            CHECK_INT(Card_WaitIdle(K), R2_OK);
            Take(&pic[n - 2], core.target.color_gpu, core.target.color_pitch, core.target.width, core.target.height);
        }
        Rgl_SwitchDisplay(X);
        CHECK_INT(K->lost, 0);
    }
    IdleWait();
    rec = NULL;
    for (i = 0; i < NMORE; i++)
        if (more_on & (1UL << i))
            MoreClose(i);
    VProg_Free(&core);
    Core31_Free(&core);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CloseIt();
}

/* the event in this scene, and what must be as if nobody had come */
static void Meet(const struct Ask *a, ULONG scene, ULONG event, ULONG at)
{
    ULONG i, fails, bad, un, un2;
    BOOL loses;

    loses = Loses(event, at, (BOOL) (a->buffers == 2 && scene <= S_LIGHT));
    fails = (ULONG) tk_fail;
    Play(a, scene, event, at, here, pic_here);
    CHECK_INT(stray, 0);
    /* the frame the other one came in, and the one behind it */
    un = Unlike(&pic_here[0], &pic_alone[0]);
    un2 = Unlike(&pic_here[1], &pic_alone[1]);
    if (!loses)
        CHECK_INT(un, 0);
    CHECK_INT(un2, 0);
    /* the draws (a frame that lost some has fewer) */
    CHECK(rec_n <= alone_n);
    if (!loses)
        CHECK_INT(rec_n, alone_n);
    bad = 0;
    if (rec_n == alone_n)
        for (i = 0; i < rec_n; i++)
            bad += Differs(i, event_name[event]);
    CHECK_INT(bad, 0);
    if ((ULONG) tk_fail != fails)
        printf("  ... %s, %s, %s%s%s: %lu of %lu draws into other memory, pixels unlike %lu and %lu of %lu, registers %lu\n",
               Name(a), scene_name[scene], event_name[event], at ? " (between frames)" : "",
               garbage ? " and left garbage" : "", (unsigned long) stray, (unsigned long) rec_n, (unsigned long) un,
               (unsigned long) un2, (unsigned long) pic_alone[0].n, (unsigned long) bad);
}

/* one closed, then the next: nothing may look into the first one's memory,
 * which is freed */
static void Behind_(const struct Ask *a)
{
    Set(a);
    OpenAt(64, 48);
    Half_(&ctx, S_PLAIN, 0);
    Rgl_SwitchDisplay(X);
    Half_(&ctx, S_PLAIN, 0);
    CHECK_INT(Card_Flush(K, FALSE), R2_OK);
    CHECK(Card_Alone == K);
    CloseIt();
    CHECK(Card_Alone == NULL);
    memset(&ctx, 0xee, sizeof(ctx));
    MoreOpen(0, O_SCREEN);
    MoreDraw(0, 0);
    MoreDraw(0, 0);
    CHECK(Card_Alone == &more[0].rad);
    MoreClose(0);
    CHECK(Card_Alone == NULL);
    memset(&ctx, 0, sizeof(ctx));
}

static void test_others(void)
{
    static const struct Ask on[] = { { 2, NULL, NULL }, { 3, NULL, NULL }, { 3, "csb", NULL }, { 3, "csbnowait", NULL },
                                     { 2, NULL, "2x2" }, { 3, "csb", "1x2" } };
    ULONG a, scene, event, at;

    CHECK_INT(more_on, 0);
    Programs();
    memset(wrote, 0, sizeof(wrote));
    for (a = 0; a < 2; a++)                     /* what each scene writes, for Garbage */
        for (scene = 0; scene < NSCENE; scene++)
            Play(&on[a], scene, E_NONE, 0, here, pic_here);
    for (a = 0; a < sizeof(on) / sizeof(on[0]); a++)
        for (scene = 0; scene < NSCENE; scene++)
        {
            if (a >= 3 && scene != S_PLAIN && scene != S_PROGRAM)
                continue;
            Play(&on[a], scene, E_NONE, 0, alone, pic_alone);
            alone_n = rec_n;
            CHECK_INT(stray, 0);
            CHECK(alone_n >= 2 && alone_n <= NDRAW);
            for (garbage = 0; garbage < 2; garbage++)
                for (at = 0; at < 2; at++)
                    for (event = 1; event < NEVENT; event++)
                        if (garbage || scene == S_PLAIN)
                            Meet(&on[a], scene, event, at);
        }
    Behind_(&on[0]);
    Behind_(&on[2]);
}

/* --- all of it ------------------------------------------------------------------------------------------- */

static int result;
static char low_stack[4 << 20] __attribute__((aligned(16)));

static const struct { const char *name; void (*fn)(void); } all[] = {
    { "states", test_states }, { "depth", test_depth }, { "names", test_names }, { "live", test_live }, { "refused", test_refused },
    { "noroom", test_noroom }, { "nobuffers", test_nobuffers }, { "beam", test_beam }, { "messages", test_messages },
    { "busy", test_busy }, { "exit", test_exit }, { "behind", test_behind }, { "readback", test_readback },
    { "moved", test_moved }, { "checker", test_checker }, { "noscreen", test_noscreen }, { "held", test_held },
    { "sync", test_sync }, { "finish", test_finish }, { "idle", test_idle }, { "finish_edge", test_finish_edge },
    { "finish_pace", test_finish_pace }, { "finish_not", test_finish_not },
    { "others", test_others }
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
