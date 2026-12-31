/*
 * cardflip.c -- triple buffering for the screen kind (2026-11-12,
 * docs/concept-triple-buffering.md). Linked last: GLQuake's hot code keeps
 * its places (the Makefile's notes on code layout).
 *
 * Without it the Radeon draws into a back buffer and the present copies
 * it onto the GL screen. With vertical sync the copy waits in the ring for
 * the beam, and the next flush's locks wait for the ring: the 68k waits
 * for the beam. Without vertical sync the copy lands wherever the beam is:
 * a tear.
 *
 * A program that asks for three buffers (mglChooseNumberOfBuffers(3):
 * GLQuake) gets a GL screen three times as tall, the display clipped to
 * one third. Each frame is drawn straight into a third that is neither
 * shown nor about to be; once it is known finished (the next flush settles
 * it), the display is panned onto it (RasInfo RyOffset + ScrollVPort:
 * Picasso96's SetPanning, the display's start address). The bitmap is on
 * the display all the time; that Picasso96 then never moves it is not
 * documented, so every flush still checks the address its lock returns
 * (card.c). No copy, no wait
 * in the ring. The third a switch left is drawn into again only a refresh
 * period after the switch (FLIP_SAFE_US), so the rate never passes the
 * refresh.
 *
 * MEASURED 2026-11-12 on the A4000D, the first version: separate screen
 * buffers through AllocScreenBuffer/ChangeScreenBuffer on the CUSTOMBITMAP
 * screen Picasso96 opens. ChangeScreenBuffer blocked the 68k ~11 ms a
 * switch (93 ms at most, unexplained), 245 of 980 frames were dropped, and
 * the exit crashed (guru 81000005). The audit the same day
 * (docs/p96-changescreenbuffer-audit.md) found both failures were ours:
 * buffer 0 wrapped scr->RastPort.BitMap -- on a CUSTOMBITMAP screen the
 * BitMap copy Intuition overwrites on every swap (NDK: "Do NOT pass
 * &(screenptr->BitMap)!"), so it aliased the buffer on display -- and our
 * bitmaps were freed before p96CloseScreen while one was still installed.
 * Not Picasso96 moving buffers (unmeasured). Panning one tall screen needs
 * no ScreenBuffers at all: one bitmap, nobody else's to free.
 *
 * The pan runs in a helper task ("RadeonGL triple buffering", one above the
 * game's priority): MEASURED at 1280 x 720, ScrollVPort waits ~7 ms for the
 * beam, which in the game's own task made triple buffering 15% slower than
 * the copy with vertical sync (26.0 against 30.7 fps, demo1). The game asks
 * and goes on; the helper's return from ScrollVPort marks the third it left
 * as off the display -- by the bookkeeping: the CRTC shows it until the next
 * blank (2026-11-14, cure B below: BeamNote, BeamRef, CardFlip_Beam). Without
 * the helper (it did not start)
 * the pan runs in the game's task, the left third safe 20 ms later.
 * 2026-11-13: the helper now runs ONE BELOW the game while panning
 * (RadeonGLHelperPri, EnvHelperPri): ScrollVPort's wait spins until the
 * card's engine has finished the frame, and above the game that spin came
 * out of the game's time. Below it, the pan happens while the game waits:
 * 32.1 fps at 1280 x 720 (vsync copy 29.9, the copy without vsync 32.2),
 * 30.6 at 1920 x 1080 (22.4, 28.7). ChangeScreenBuffer keeps one above.
 *
 * With supersampling (2026-12-28; card.h CARD_FLIP_RESOLVE) the core draws
 * into the doubled back buffer of its own, over one flush or several, and
 * the flush that carries the present filters it down into the third that
 * is neither shown nor about to be (rglss.c CardFlip_Present, src/core/
 * ssaa.c). The bookkeeping, the pan at the next flush's start and cure B
 * are the same; only that last flush may wait for the third. Up to 0.77
 * supersampling switched triple buffering off. 2026-12-30: with
 * RadeonGLFlip=csb and csbnowait too, into the screen buffer sm.draw; the
 * messages, the gate and the switch are the ones described below.
 *
 * RadeonGLFlip=csb (2026-11-12): the corrected ChangeScreenBuffer way, to
 * be measured against the panning on the card -- the NDK's documented
 * recipe (docs/p96-changescreenbuffer-audit.md, route 1):
 *  - the GL screen is opened by Intuition (OpenScreenTagList with the
 *    card's mode id): on 3.2 Intuition allocates the RTG bitmap itself, so
 *    the screen is not CUSTOMBITMAP; checked, else the copy path;
 *  - buffer 0 is AllocScreenBuffer(SB_SCREEN_BITMAP), buffers 1 and 2
 *    AllocScreenBuffer(NULL): Intuition owns all three bitmaps;
 *  - each DBufInfo's SafeMessage and DispMessage have a port, each message
 *    is taken back to its buffer; a switch waits until the last one was
 *    seen at least once (its DispMessage) and never reuses a DBufInfo with
 *    a message outstanding (graphics.doc ChangeVPBitMap);
 *  - ChangeScreenBuffer runs in the helper task (refused: tried again
 *    after a WaitTOF for a second, then given up and the bookkeeping turned
 *    back); the helper then waits for that switch's SafeMessage itself and
 *    only then reports the switch done, so the GL task never waits on a
 *    port, it only reads a flag (Tim's advice: the buffer wait in a helper
 *    too; his Balls demo, a single task, does the same protocol: Intuition
 *    screen, SB_SCREEN_BITMAP + two Intuition buffers, SafeMessage before
 *    drawing, WaitTOF between refused switches, FreeScreenBuffer x 3 and
 *    CloseScreen);
 *  - the end: the helper stopped, every message in, the input window
 *    closed (card.c: its layer is on the first bitmap), FreeScreenBuffer
 *    for all three, CloseScreen. A buffer whose message never came is not
 *    freed (counted as leaked, its ports kept);
 *  - every buffer's address at every lock is compared with its last one:
 *    the log says whether Picasso96 moved a screen buffer (unmeasured: the
 *    first version's "moves" were its own buffer-0 aliasing).
 *
 * 2026-11-13, RadeonGLFlip=csbnowait, pipelined (Tim's Balls scheme,
 * measured with docs/hw/a4000d/CsbBench PIPE): Radeon.card returns from
 * ChangeScreenBuffer at the blank where the switch took effect and sends
 * both messages a refresh later. Waiting for them (the DispMessage gate
 * above, and the helper's SafeMessage wait) made every switch cost two
 * refreshes: 30 a second at most. csbnowait counts a switch done when its
 * call returned; the next may follow at once, while the buffer it left
 * waits for its SafeMessage (cardflip_sm.h pipe). A DBufInfo is still never
 * reused with a message out. CsbBench, nothing drawn: 60.1 switches a
 * second at 1280 x 720 against 30.0.
 * UNSAFE (Thomas Richter, Picasso96, 2026-11-13): calling ChangeVPBitMap
 * again before the last DispMessage came is outside graphics.doc's
 * contract and not safe on Picasso96. So it is never the default: only a
 * program or user that asks for csbnowait gets it; csb keeps the gate.
 *
 * The cost: a frame is shown one flush later than the copy showed it.
 * RadeonGLBuffers=2 keeps the copy path for a program that asked for three
 * (the benchmarks: their series stay comparable); =3 gives three to one
 * that did not ask (its status bar may flicker: GLQuake redraws its bar
 * for as many frames as it believes there are buffers).
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/tasks.h>
#include <dos/dostags.h>
#include <devices/timer.h>
#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <intuition/screens.h>
#include <graphics/gfx.h>
#include <graphics/view.h>
#include <graphics/displayinfo.h>
#include <libraries/Picasso96.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/timer.h>
#include <proto/Picasso96.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "card.h"
#include "rglint.h"
#define FLIP_SM_FUNCTIONS
#include "cardflip.h"
#include "r200reg.h"
#include "r2pm4.h"
#include "r2emit.h"
#include "sprite.h"

#define NONE CARD_FLIP_NONE

ULONG Card_Buffers = 0;

static ULONG flip_freq = 709379;    /* the E clock's, from the open */

void Hook_mglChooseNumberOfBuffers(int number)
{
    Card_Buffers = (number == 2 || number == 3) ? (ULONG) number : 0UL;
}

/* --- the clock (as card.c's) ------------------------------------------------------------ */

static ULONG FlipTicks(void)
{
    struct EClockVal ev;

    ReadEClock(&ev);
    return ev.ev_lo;
}

static ULONG FlipUs(ULONG t)
{
    ULONG s;
    ULONG r;
    ULONG ms;
    ULONG rest;

    s = t / flip_freq;
    r = t - s * flip_freq;
    ms = (r * 1000UL) / flip_freq;
    rest = (r * 1000UL) - ms * flip_freq;
    return s * 1000000UL + ms * 1000UL + (rest * 1000UL) / flip_freq;
}

static void FlipWhy(struct CardFlip *f, const char *s)
{
    ULONG i;

    for (i = 0; s[i] != 0 && i + 1 < sizeof(f->why); i++)
        f->why[i] = s[i];
    f->why[i] = 0;
}

/* RadeonGLBuffers: 2 (or 1) the copy path, 3 three buffers; 0 unset */
static ULONG EnvBuffers(void)
{
    char flag[4];

    if (GetVar((STRPTR) "RadeonGLBuffers", (STRPTR) flag, sizeof(flag), 0) > 0)
    {
        if (flag[0] == '1' || flag[0] == '2')
            return 2;
        if (flag[0] == '3')
            return 3;
    }
    return 0;
}

/* RadeonGLFlip: "csb" (or "csbnowait") ChangeScreenBuffer, else the panning */
static ULONG EnvFlip(void)
{
    char flag[8];

    if (GetVar((STRPTR) "RadeonGLFlip", (STRPTR) flag, sizeof(flag), 0) > 0
        && (flag[0] == 'c' || flag[0] == 'C'))
        return CARD_FLIP_CSB;
    return CARD_FLIP_PAN;
}

/* RadeonGLFlip=csbnowait: ChangeScreenBuffer without waiting for the
 * DispMessage (pipelined; UNSAFE on Picasso96, above); csb: the gate */
static ULONG EnvCsbPipe(void)
{
    char flag[12];

    if (GetVar((STRPTR) "RadeonGLFlip", (STRPTR) flag, sizeof(flag), 0) > 3
        && (flag[0] == 'c' || flag[0] == 'C') && (flag[3] == 'n' || flag[3] == 'N'))
        return 1;
    return 0;
}

/* The program's wish now (2026-11-12, GLQuake's Buffering item switches it
 * live): RadeonGLBuffers, else mglChooseNumberOfBuffers; 0 = none said */
static ULONG Wish(void)
{
    ULONG w;

    w = EnvBuffers();
    if (w == 0)
        w = Card_Buffers;
    return w;
}

/* The state, once a program wants three buffers (else NULL) */
static struct CardFlip *Want(struct Card *k)
{
    struct CardFlip *f;
    struct EClockVal ev;
    ULONG want;

    f = k->flip;
    if (f != NULL)
        return f;
    want = EnvBuffers();
    if (want == 0)
        want = Card_Buffers;
    if (want != 3)
        return NULL;
    f = (struct CardFlip *) AllocVec(sizeof(*f), MEMF_ANY | MEMF_CLEAR);
    if (f == NULL)
        return NULL;
    k->flip = f;
    f->want = want;
    f->sig = -1;
    f->last_shown = NONE;
    flip_freq = ReadEClock(&ev);
    if (flip_freq == 0)
        flip_freq = 709379;
    return f;
}

/* --- the third a switch left ------------------------------------------------------------- */

/* Off the display by the bookkeeping once the helper's pan returned (on show
 * until the next blank: cure B guards the first frame drawn into it), or,
 * panning in the game's task, a refresh period after the switch */
static void Expire(struct CardFlip *f)
{
    if (f->sm.leave == NONE)
        return;
    if (f->helper != NULL ? (f->done == f->asked)
                          : (FlipUs(FlipTicks() - f->switched) >= FLIP_SAFE_US))
        FlipSm_Safe(&f->sm);
}

/* Wait for the helper's last pan, 100 ms at most */
static void WaitPan(struct Card *k, struct CardFlip *f)
{
    struct timerequest *t;

    if (f->done == f->asked || f->sig < 0)
        return;
    t = k->treq;
    t->tr_node.io_Command = TR_ADDREQUEST;
    t->tr_time.tv_secs = 0;
    t->tr_time.tv_micro = 100000;
    SendIO((struct IORequest *) t);
    while (f->done != f->asked && f->alive)
    {
        (void) Wait((1UL << f->sig) | (1UL << k->tport->mp_SigBit));
        if (CheckIO((struct IORequest *) t) != NULL)
            break;
    }
    if (CheckIO((struct IORequest *) t) == NULL)
        AbortIO((struct IORequest *) t);
    WaitIO((struct IORequest *) t);
}

/* The flush must draw into the third the last switch left before a
 * refresh period has passed: wait out the rest (timer.device) */
static void WaitSafe(struct Card *k, struct CardFlip *f)
{
    struct timerequest *t;
    ULONG t0;
    ULONG us;
    ULONG gone;

    f->safe_waits++;
    t0 = FlipTicks();
    gone = FlipUs(t0 - f->switched);
    if (f->helper != NULL)
        WaitPan(k, f);
    else if (gone < FLIP_SAFE_US)
    {
        t = k->treq;
        t->tr_node.io_Command = TR_ADDREQUEST;
        t->tr_time.tv_secs = 0;
        t->tr_time.tv_micro = FLIP_SAFE_US - gone;
        DoIO((struct IORequest *) t);
    }
    FlipSm_Safe(&f->sm);
    us = FlipUs(FlipTicks() - t0);
    if (us > f->wait_us_max)
        f->wait_us_max = us;
    f->wait_us_sum += us;
}

/* Where the beam is right after a pan (read only): CRTC_VLINE_CRNT_VLINE
 * (0x0210, bits 16-26) against the displayed lines (CRTC_V_TOTAL_DISP), and
 * CRTC_OFFSET's GUI_TRIG_OFFSET bit 30 (an offset update pending) */
#define CF_CRTC_VLINE      0x0210UL
#define CF_OFFSET_PENDING  (1UL << 30)

static void PanBeam(struct CardFlip *f)
{
    ULONG line;
    ULONG disp;

    line = (Card_ReadReg(f->card, CF_CRTC_VLINE) >> 16) & 0x7ffUL;
    if (Card_ReadReg(f->card, R_CRTC_OFFSET) & CF_OFFSET_PENDING)
        f->pan_pending++;
    disp = ((Card_ReadReg(f->card, R_CRTC_V_TOTAL_DISP) >> 16) & 0x7ffUL) + 1;
    if (line >= disp)
        f->pan_in_blank++;
    else
        f->pan_eighths[(line * 8) / disp]++;
}

/* The display onto third i */
static void Pan(struct Card *k, ULONG i)
{
    struct ViewPort *vp;

    vp = &k->scr->ViewPort;
    vp->RasInfo->RxOffset = 0;
    vp->RasInfo->RyOffset = (WORD) (i * k->show_h);     /* (k->height: twice that supersampled) */
    ScrollVPort(vp);
}

/* --- the beam after a pan (2026-11-14, docs/concept-panning-tear.md, cure B) ---------------- */

/*
 * MEASURED by eye 2026-11-14 on the A4000D (GLQuake demo1, 1024 x 768 and
 * 1280 x 720): with the helper one below the game the picture splits, with
 * it one above (RadeonGLHelperPri 1: the pan ~7 ms before the next kick) it
 * does not. The CRTC takes ScrollVPort's new offset at the next vertical
 * blank; until then the third the pan left is scanned out, and the next
 * frame was kicked into it ~2 ms after the pan. "The pan returned" never
 * meant "off the display".
 *
 * The cure: the first flush that draws into a third a pan left puts the
 * Radeon's own wait for the blank (R2E_WaitVline, the vsync copy's packets:
 * the engine's wait window and WAIT_UNTIL, nothing that changes the
 * picture) in front of its commands, unless a
 * blank is known to have passed since the pan (cardflip_sm.h, FlipBeam_*).
 * The 68k goes on; it waits (timer.device) only for a reference (the
 * helper's line was in the blank: 1 ms polls, at most CF_BEAM_POLLS) or,
 * with no beam at all, for the rest of FLIP_BEAM_AGED_US.
 */

#define CF_CRTC2_VLINE        0x0310UL
#define CF_CRTC2_OFFSET_CNTL  0x0328UL
/* CRTC_OFFSET's address bits (above them GUI_TRIG_OFFSET and its like) */
#define CF_OFFSET_MASK        0x07ffffffUL
/* 1 ms sleeps for a line in the picture (the longest blank the Radeon's
 * modes have is ~3 ms) */
#define CF_BEAM_POLLS         8
/* step R: 1 ms sleeps for the last frame's fence at the flush's start
 * before the pan is left to the next flush */
#define CF_FENCE_SLEEPS       100
/* step R: RadeonGLHelperPri unset (EnvHelperPri reads one digit, never
 * this): the GL task pans */
#define CF_PAN_HERE           100
/* step R: 1 ms sleeps a pan waits at most for the last pan's offset to be
 * taken (FLIP_BEAM_AGED_US ends it before) */
#define CF_PACE_SLEEPS        60
#define CF_CRTC_H_TOTAL       0x0200UL
#define CF_CRTC2_H_TOTAL      0x0300UL

/* The CRTC that scans the GL screen out, its displayed and total lines and
 * the beam's line now (read only; the CRTC chosen as card.c's VsyncWindow
 * chooses it). FALSE: no CRTC is on, or its lines do not fit the Radeon's
 * wait */
static BOOL BeamRead(struct Card *k, ULONG *crtc, ULONG *disp, ULONG *line, ULONG *vtot)
{
    ULONG v;
    ULONG c;

    if (Card_ReadReg(k, R_CRTC_GEN_CNTL) & R_CRTC_EN)
        c = 0;
    else if (Card_ReadReg(k, R_CRTC2_GEN_CNTL) & R_CRTC_EN)
        c = 1;
    else
        return FALSE;
    v = Card_ReadReg(k, c ? R_CRTC2_V_TOTAL_DISP : R_CRTC_V_TOTAL_DISP);
    *crtc = c;
    *disp = ((v >> R_CRTC_V_DISP_SHIFT) & R_CRTC_V_DISP_MASK) + 1;
    *vtot = (v & R_CRTC_V_DISP_MASK) + 1;       /* CRTC_V_TOTAL, bits 0-10 */
    *line = (Card_ReadReg(k, c ? CF_CRTC2_VLINE : CF_CRTC_VLINE) >> 16) & 0x7ffUL;
    return (BOOL) (*disp >= 2 && *disp <= R_TRIG_VLINE_LINE_MASK && *disp < *vtot);
}

/* us on timer.device (the flush's request: nothing else of it is out) */
static void FlipSleep(struct Card *k, ULONG us)
{
    struct timerequest *t;

    t = k->treq;
    t->tr_node.io_Command = TR_ADDREQUEST;
    t->tr_time.tv_secs = 0;
    t->tr_time.tv_micro = us;
    DoIO((struct IORequest *) t);
}

/* The rest of the beam's time rule since the E clock read since */
static void SleepRest(struct Card *k, ULONG since)
{
    ULONG gone;

    gone = FlipUs(FlipTicks() - since);
    if (gone < FLIP_BEAM_AGED_US)
        FlipSleep(k, FLIP_BEAM_AGED_US - gone);
}

/* The helper, right after its pan onto third to: the beam, as the
 * reference of the third the display was on; and whether ScrollVPort wrote
 * the offset before it returned (o1, o2: CRTC_OFFSET and CRTC2_OFFSET
 * before the call) -- the rule's premise, counted for the log */
static void BeamNote(struct CardFlip *f, ULONG to, ULONG o1, ULONG o2)
{
    ULONG crtc;
    ULONG disp;
    ULONG line;
    ULONG vtot;
    ULONG left;
    BOOL ok;

    crtc = 0;
    disp = 0;
    line = 0;
    vtot = 0;
    ok = BeamRead(f->card, &crtc, &disp, &line, &vtot);
    left = f->h_shown;
    f->h_shown = to;
    f->bn_left = NONE;
    if (left >= CARD_FLIP_N || left == to)
        return;
    f->h_ok[left] = (ok && FlipBeam_RefOk(line, disp)) ? 1UL : 0UL;
    f->h_line[left] = line;
    f->h_disp[left] = disp;
    f->h_crtc[left] = crtc;
    f->h_vtot[left] = vtot;
    f->h_htot[left] = ok ? Card_ReadReg(f->card, crtc ? CF_CRTC2_H_TOTAL : CF_CRTC_H_TOTAL) : 0UL;
    f->h_ticks[left] = FlipTicks();
    if (ok)
    {
        f->bn_left = left;
        f->pan_crtc = crtc;
        f->pan_off0 = crtc ? o2 : o1;
        f->pan_off1 = Card_ReadReg(f->card, crtc ? R_CRTC2_OFFSET : R_CRTC_OFFSET);
        f->pan_cntl = Card_ReadReg(f->card, crtc ? CF_CRTC2_OFFSET_CNTL : R_CRTC_OFFSET_CNTL);
        f->pan_cmp++;
        if (((f->pan_off0 ^ f->pan_off1) & CF_OFFSET_MASK) == 0)
            f->pan_same++;
    }
}

/* The Radeon's wait for the blank of this CRTC: built once a mode and, when
 * the checker runs, through it (the pair alone leaves the checker's state
 * as it was) */
static BOOL BeamPacket(struct Card *k, struct CardFlip *f, ULONG crtc, ULONG disp)
{
    struct R2Cs cs;
    struct R2ChkError err;

    if (f->pkt_ok && f->pkt_crtc == crtc && f->pkt_disp == disp)
        return TRUE;
    f->pkt_ok = 0;
    R2Cs_InitBuffer(&cs, f->beam_pkt, 4, 1);
    (void) R2E_WaitVline(&cs, crtc, 0, disp);
    if (cs.error != R2_OK || cs.ptr != f->beam_pkt + 4)
        return FALSE;
    if (k->check && R2Chk_Run(&k->cfg, &k->chk, f->beam_pkt, 4, 1, 0, &err) != R2CE_OK)
    {
        f->beam_refused++;
        return FALSE;
    }
    f->pkt_crtc = crtc;
    f->pkt_disp = disp;
    f->pkt_ok = 1;
    return TRUE;
}

/* Step R2 (2026-11-15, docs/step-r-design.md): a refresh measured from
 * the beam has gone by since the record of third d -- the blank that
 * takes its pan's offset has begun, in every latch model, so the Radeon
 * needs no wait and no reference. Only in the record's own mode (crtc,
 * displayed and total lines, horizontal total), and only once FlipLine
 * trusts its bound (FLIP_LINE_TRUST samples; FlipLine_SafeUs 0 before):
 * an upper bound on the line time, so the refresh it gives is no shorter
 * than the real one (test_flip: 0.95 T tears, the bound does not) */
static BOOL BeamRefreshed(struct CardFlip *f, ULONG d, ULONG us)
{
    if (d >= CARD_FLIP_N || f->h_disp[d] == 0)
        return FALSE;
    if (f->line.crtc != f->h_crtc[d] || f->line.disp != f->h_disp[d] || f->line.vtot != f->h_vtot[d]
        || f->line.htot != f->h_htot[d])
        return FALSE;
    return FlipBeam_Refresh(us, FlipLine_SafeUs(&f->line));
}

/* CardFlip_Safe: this flush draws into a third a pan left, no verdict
 * since. The reference -- the helper's line, or (it read in the blank) a
 * later one read here -- and the Radeon's wait, for CardFlip_Beam to decide
 * with at the kick; or the verdict now */
static void BeamRef(struct Card *k, struct CardFlip *f)
{
    ULONG d;
    ULONG crtc;
    ULONG disp;
    ULONG line;
    ULONG vtot;
    ULONG i;
    BOOL have;

    d = f->sm.draw;
    if ((LONG) (f->done - f->left_seq[d]) < 0)
    {
        /* its pan has not come back (WaitPan gave up): nothing is known,
         * the next flush asks again */
        f->beam_out++;
        return;
    }
    f->pan_ticks = f->h_ticks[d];
    if (FlipUs(FlipTicks() - f->pan_ticks) >= FLIP_BEAM_AGED_US)
    {
        f->beam_left &= ~(1UL << d);
        f->beam_aged++;
        return;
    }
    if (BeamRefreshed(f, d, FlipUs(FlipTicks() - f->pan_ticks)))
    {
        f->beam_left &= ~(1UL << d);    /* step R2: a refresh gone by, no reference needed */
        f->beam_refresh++;
        return;
    }
    crtc = f->h_crtc[d];
    disp = f->h_disp[d];
    line = f->h_line[d];
    have = (BOOL) (f->h_ok[d] != 0);
    if (!have)
    {
        f->beam_late++;
        for (i = 0; i < CF_BEAM_POLLS && !have; i++)
        {
            if (!BeamRead(k, &crtc, &disp, &line, &vtot))
                break;
            if (FlipBeam_RefOk(line, disp))
                have = TRUE;
            else
            {
                f->beam_polls++;
                FlipSleep(k, 1000);
            }
        }
    }
    if (have && !BeamPacket(k, f, crtc, disp))
        have = FALSE;
    if (!have)
    {
        /* no beam to go by: the refresh period, in this task */
        f->beam_timed++;
        SleepRest(k, f->pan_ticks);
        f->beam_left &= ~(1UL << d);
        return;
    }
    f->ref_line = line;
    f->beam_third = d;
    f->beam_go = 1;
}

/* --- step R1: the pan at the flush's start (2026-11-14, docs/step-r-design.md) ----------- */

/*
 * Without the helper the GL task pans, at the start of the flush, onto the
 * frame the last flush kicked, once none of this card's work is on the
 * engine: the fence packet flushes the destination caches and waits for
 * the 2D/3D engines before it writes the scratch register, so a passed
 * fence means the pixels are in video RAM, and Radeon.card's ScrollVPort
 * (which waits, spinning, for the engine) costs the idle engine's ~0.4 ms
 * -- the state 0.15's helper pans ran in (374-538 us). No Picasso96 lock
 * is held here, only card_sem, as around CardFlip_Open's pan. The picture
 * is a 68k frame younger than with the helper, and the third the pan
 * leaves rests a whole 68k frame before the Radeon draws into it; cure B
 * still guards it (about half the frames wait: B's line rule cannot count
 * refreshes -- R2's job).
 */

/* None of this card's work on the engine? Its last flush settled already
 * (a heap lock, a waited flush), or its fence passed (a register read, no
 * lock), or after 1 ms sleeps on timer.device, CF_FENCE_SLEEPS at most */
static BOOL EngineIdle(struct Card *k, struct CardFlip *f)
{
    ULONG i;
    ULONG t0;
    ULONG us;

    if (!k->pending)
    {
        f->fin_lock++;
        return TRUE;
    }
    if (R2Ring_FenceDone(&k->ring, k->pend_seq))
    {
        f->fin_fence++;
        return TRUE;
    }
    f->fence_waits++;
    t0 = FlipTicks();
    for (i = 0; i < CF_FENCE_SLEEPS; i++)
    {
        FlipSleep(k, 1000);
        f->fence_sleeps++;
        if (R2Ring_FenceDone(&k->ring, k->pend_seq))
            break;
    }
    us = FlipUs(FlipTicks() - t0);
    if (us > f->fence_us_max)
        f->fence_us_max = us;
    f->fence_us_sum += us;
    if (i == CF_FENCE_SLEEPS)
    {
        f->fence_gaveup++;          /* the lock settles it; the next flush pans */
        return FALSE;
    }
    return TRUE;
}

/* The pan onto third to, in the GL task: the left third's record for cure
 * B (BeamNote), and sample A of the line time for the kick */
static void PanNow(struct Card *k, struct CardFlip *f, ULONG to)
{
    ULONG o1;
    ULONG o2;
    ULONG t0;
    ULONG us;
    ULONG left;
    BOOL cp_on;

    cp_on = (BOOL) (k->pending != 0);           /* the CP left running, idle */
    o1 = Card_ReadReg(k, R_CRTC_OFFSET);
    o2 = Card_ReadReg(k, R_CRTC2_OFFSET);
    t0 = FlipTicks();
    Pan(k, to);
    f->a_ticks = FlipTicks();                   /* no earlier than the register write */
    us = FlipUs(f->a_ticks - t0);
    if (us > f->call_us_max)
        f->call_us_max = us;
    f->call_us_sum += us;
    if (cp_on)
    {
        f->pan_cp_on++;
        f->pan_cp_on_us += us;
    }
    else
    {
        f->pan_cp_off++;
        f->pan_cp_off_us += us;
    }
    PanBeam(f);
    BeamNote(f, to, o1, o2);
    left = FlipSm_Panned(&f->sm);
    f->switched = f->a_ticks;
    f->switches++;
    f->asked++;
    f->done = f->asked;                         /* synchronous: BeamRef's "pan not back" never */
    f->last_left = left;
    if (left < CARD_FLIP_N)
    {
        f->left_seq[left] = f->asked;
        f->beam_left |= 1UL << left;            /* on show until the blank after this pan */
        if (f->bn_left == left)     /* a good read: the kick reads again (sample B, a late reference) */
        {
            f->a_valid = 1;
            f->a_line = f->h_line[left];
            f->a_crtc = f->h_crtc[left];
            f->a_disp = f->h_disp[left];
            f->a_vtot = f->h_vtot[left];
            f->a_htot = f->h_htot[left];
        }
    }
}

/* One pan a refresh at most -- 0.15's helper capped so, and the first
 * concept chose to wait rather than draw frames nobody sees: the next pan
 * waits until the last pan's offset is taken, known by its age, by a
 * refresh measured from the beam (FlipLine), or by the beam back above its
 * record's reference -- through the whole blank: a beam merely in the
 * blank may still be before the point of it that takes the offset, and a
 * pan then would drop the frame before it (test_flip). Only a program
 * faster than the refresh waits
 * here (GLQuake's last pan is a 68k frame, ~32 ms, old). A bound too low
 * would only drop a frame: cure B, not this, keeps the Radeon out of a
 * third on show. 1 ms sleeps on timer.device.
 *
 * While FlipLine has no bound yet, the hold's own beam reads feed it: two
 * reads in the picture, in one mode, FLIP_LINE_SPAN lines apart or more,
 * with our screen in front at both, the E clock before the first and after
 * the second (FlipLine_Sample's pair). MEASURED 2026-11-19 (Zod, A4000D,
 * 640x480): its flushes (~1.7 ms) seldom gave BeamSampleB the 48 lines
 * between the pan and the kick -- 24 samples in 1950 frames -- so for the
 * first hundreds of frames every pan below the last reference slept out
 * half a refresh (324..1232 holds a 60 s run). */
static void PanPace(struct Card *k, struct CardFlip *f)
{
    ULONG lft;
    ULONG crtc;
    ULONG disp;
    ULONG line;
    ULONG vtot;
    ULONG us;
    ULONG safe;
    ULONG i;
    ULONG t0;
    ULONG t1;
    ULONG r;
    ULONG p_line;               /* a pair's first read: its line, */
    ULONG p_ticks;              /* ... the E clock before it, */
    ULONG p_crtc;               /* ... its mode */
    ULONG p_disp;
    ULONG p_vtot;
    BOOL ok;
    BOOL p_ok;

    lft = f->last_left;
    if (lft >= CARD_FLIP_N)
        return;                     /* no pan since the open */
    p_ok = FALSE;
    p_line = 0;
    p_ticks = 0;
    p_crtc = 0;
    p_disp = 0;
    p_vtot = 0;
    for (i = 0; ; i++)
    {
        us = FlipUs(FlipTicks() - f->h_ticks[lft]);
        if (us >= FLIP_BEAM_AGED_US)
            break;
        safe = 0;
        if (f->line.crtc == f->h_crtc[lft] && f->line.disp == f->h_disp[lft]
            && f->line.vtot == f->h_vtot[lft] && f->line.htot == f->h_htot[lft])
            safe = FlipLine_SafeUs(&f->line);
        if (FlipBeam_Refresh(us, safe))
            break;
        if (f->h_ok[lft] || safe == 0)
        {
            t0 = FlipTicks();
            ok = BeamRead(k, &crtc, &disp, &line, &vtot);
            t1 = FlipTicks();
            if (ok && safe == 0)
            {
                if (IntuitionBase->FirstScreen != k->scr || line >= disp)
                    p_ok = FALSE;   /* behind another screen, or in the blank: no pair through here */
                else if (p_ok && crtc == p_crtc && disp == p_disp && vtot == p_vtot
                         && line >= p_line + FLIP_LINE_SPAN)
                {
                    r = FlipLine_Sample(&f->line, crtc, disp, vtot,
                                        Card_ReadReg(k, crtc ? CF_CRTC2_H_TOTAL : CF_CRTC_H_TOTAL),
                                        p_line, line, FlipUs(t1 - p_ticks));
                    if (r == 1 || r == 2)
                    {
                        f->line_samples++;
                        f->pace_samples++;
                    }
                    if (r == 2 || r == 3)
                        f->line_resets++;
                    p_ok = FALSE;   /* the next pair starts at the next read */
                }
                else if (!p_ok || crtc != p_crtc || disp != p_disp || vtot != p_vtot || line < p_line)
                {
                    p_ok = TRUE;    /* a pair starts here (the first, or the beam wrapped) */
                    p_line = line;
                    p_ticks = t0;
                    p_crtc = crtc;
                    p_disp = disp;
                    p_vtot = vtot;
                }
            }
            if (ok && f->h_ok[lft] && crtc == f->h_crtc[lft] && disp == f->h_disp[lft]
                && line < f->h_line[lft])
                break;              /* back above the reference: through a whole blank */
        }
        if (i == 0)
            f->pace_waits++;
        if (i >= CF_PACE_SLEEPS)
        {
            f->pace_gaveup++;
            break;
        }
        FlipSleep(k, 1000);
        f->pace_sleeps++;
    }
}

/* At the kick of the flush that panned: sample B (a line-time pair with
 * the pan's read), and the line read here as the left third's reference
 * when the pan's read was none (still a picture line read after the
 * write; the record's E clock stays the age origin) */
static void BeamSampleB(struct Card *k, struct CardFlip *f)
{
    ULONG crtc;
    ULONG disp;
    ULONG line;
    ULONG vtot;
    ULONG htot;
    ULONG tb;
    ULONG lft;
    ULONG r;
    ULONG us;
    ULONG lam;
    ULONG d;

    f->a_valid = 0;
    if (IntuitionBase->FirstScreen != k->scr)
        return;                     /* another screen in front since the pan: its mode, perhaps */
    if (!BeamRead(k, &crtc, &disp, &line, &vtot))
        return;
    htot = Card_ReadReg(k, crtc ? CF_CRTC2_H_TOTAL : CF_CRTC_H_TOTAL);
    tb = FlipTicks();                           /* after the read */
    if (crtc != f->a_crtc || disp != f->a_disp || vtot != f->a_vtot || htot != f->a_htot || line >= disp)
        return;
    if (f->a_line < disp)
    {
        us = FlipUs(tb - f->a_ticks);
        /* the line the bound predicts (it under-counts lines: the beam is
         * at or past it), against the line read -- the bound tracks the
         * beam, or it is merely plausible */
        lam = FlipLine_Lam(&f->line);
        if (lam != 0 && f->line.crtc == crtc && f->line.disp == disp && f->line.vtot == vtot
            && f->line.htot == htot && us < FLIP_LINE_US_MAX)
        {
            d = (line + vtot - (f->a_line + (us * 256UL) / lam) % vtot) % vtot;
            if (d > vtot / 2)
                d = vtot - d;
            f->pred[d <= 32 ? 0 : (d <= 128 ? 1 : 2)]++;
        }
        r = FlipLine_Sample(&f->line, crtc, disp, vtot, htot, f->a_line, line, us);
        if (r == 1 || r == 2)
            f->line_samples++;
        if (r == 2 || r == 3)
            f->line_resets++;
    }
    lft = f->last_left;
    if (lft < CARD_FLIP_N && !f->h_ok[lft] && f->h_crtc[lft] == crtc && f->h_disp[lft] == disp
        && FlipBeam_RefOk(line, disp))
    {
        f->h_line[lft] = line;
        f->h_ok[lft] = 1;
        f->ref_kick++;
    }
}

/* --- the ChangeScreenBuffer way (RadeonGLFlip=csb) ------------------------------------------ */

/* The buffer a DBufInfo message belongs to (by its address), or NONE */
static ULONG BufOf(struct CardFlip *f, struct Message *m, BOOL safe)
{
    ULONG i;

    for (i = 0; i < CARD_FLIP_N; i++)
        if (f->sb[i] != NULL
            && m == (safe ? &f->sb[i]->sb_DBufInfo->dbi_SafeMessage : &f->sb[i]->sb_DBufInfo->dbi_DispMessage))
            return i;
    return NONE;
}

/* The replies that came: graphics.library sends them back to us, so they
 * are only taken off the port, never replied */
static void CollectSafe(struct CardFlip *f)
{
    struct Message *m;
    ULONG i;

    if (f->sport == NULL)
        return;
    while ((m = GetMsg(f->sport)) != NULL)
        if ((i = BufOf(f, m, TRUE)) != NONE)
            f->safe_out[i] = 0;
}

static void CollectDisp(struct CardFlip *f)
{
    struct Message *m;
    ULONG i;

    if (f->dport == NULL)
        return;
    while ((m = GetMsg(f->dport)) != NULL)
        if ((i = BufOf(f, m, FALSE)) != NONE)
            f->disp_out[i] = 0;
}

/* Show buffer i (the helper, or the GL task without one). First the gate:
 * the last switch seen at least once (its DispMessage: graphics.doc
 * AllocDBufInfo) and no message of buffer i's own DBufInfo outstanding
 * (never reuse one with a message out: ChangeVPBitMap NOTES). Intuition
 * refuses a switch while it is busy (menus, a window dragged): tried again
 * for about a second. TRUE: it took. */
static BOOL CsbShow(struct CardFlip *f, ULONG i)
{
    ULONG n;
    ULONG prev;
    ULONG t0;
    ULONG us;

    for (n = 0; n < 100 && !f->quit; n++)
    {
        CollectDisp(f);
        if (f->sm.pipe)
        {
            /* pipelined: only buffer i's own DBufInfo must be home */
            CollectSafe(f);
            if (!f->safe_out[i] && !f->disp_out[i])
                break;
            if (n == 0)
                f->disp_waits++;
            Delay(1);
            continue;
        }
        prev = f->last_shown;
        if ((prev == NONE || !f->disp_out[prev]) && !f->safe_out[i] && !f->disp_out[i])
            break;
        if (n == 0)
            f->disp_waits++;
        Delay(1);
    }
    if (n == 100 || f->quit)
        return FALSE;
    for (n = 0; n < 50 && !f->quit; n++)
    {
        /* outstanding before the call: the messages may come at once */
        f->safe_out[i] = 1;
        f->disp_out[i] = 1;
        t0 = FlipTicks();
        if (ChangeScreenBuffer(f->card->scr, f->sb[i]))
        {
            us = FlipUs(FlipTicks() - t0);
            if (us > f->call_us_max)
                f->call_us_max = us;
            f->call_us_sum += us;
            f->last_shown = i;
            return TRUE;
        }
        f->safe_out[i] = 0;         /* refused: no message will come */
        f->disp_out[i] = 0;
        f->retries++;
        WaitTOF();                  /* as Tim's Balls does */
    }
    return FALSE;
}

/* The buffer the last switch left: safe once that switch took and its
 * SafeMessage came (graphics.doc: "replied to when it is safe to write to
 * the old BitMap") */
static void CsbExpire(struct CardFlip *f)
{
    ULONG p;

    if (!f->adopted)
        CollectSafe(f);             /* else the helper takes the messages */
    if (f->sm.pipe)
    {
        if (!f->adopted)
            CollectDisp(f);
        /* the switch in flight: its call returned (or was given up) */
        if (f->sm.inflight && f->done == f->asked)
        {
            if (!f->csb_ok)
            {
                FlipSm_Unshow(&f->sm);
                f->given_up++;
            }
            else
                FlipSm_Done(&f->sm);
        }
        /* each left buffer: safe once the switch away from it is done and
         * that switch's SafeMessage came */
        for (p = 0; p < CARD_FLIP_N; p++)
            if ((f->sm.pend & (1UL << p)) != 0 && !(p == f->sm.leave && f->sm.inflight)
                && f->sm.freed_by[p] < CARD_FLIP_N && !f->safe_out[f->sm.freed_by[p]])
                FlipSm_SafeBuf(&f->sm, p);
        return;
    }
    if (f->sm.leave == NONE || f->done != f->asked)
        return;
    if (!f->csb_ok)
    {
        FlipSm_Unshow(&f->sm);      /* the display still on the buffer left */
        f->given_up++;
        return;
    }
    if (!f->safe_out[f->sm.show])
        FlipSm_Safe(&f->sm);
}

/* Wait for it: the helper's return and the SafeMessage. Given up after
 * 5 s (counted): the flush goes on, the DBufInfo stays outstanding and is
 * neither reused nor freed while its message is out. */
static void CsbWaitSafe(struct Card *k, struct CardFlip *f)
{
    struct timerequest *t;
    ULONG mask;
    ULONG t0;
    ULONG us;
    ULONG n;

    f->safe_waits++;
    t0 = FlipTicks();
    t = k->treq;
    mask = 1UL << k->tport->mp_SigBit;
    if (!f->adopted)
        mask |= 1UL << f->own_sbit;  /* the SafeMessage itself */
    if (f->sig >= 0)
        mask |= 1UL << f->sig;      /* the helper: the switch done and safe */
    for (n = 0; n < 50; n++)
    {
        CsbExpire(f);
        if (!FlipSm_MustWait(&f->sm))
            break;
        t->tr_node.io_Command = TR_ADDREQUEST;
        t->tr_time.tv_secs = 0;
        t->tr_time.tv_micro = 100000;
        SendIO((struct IORequest *) t);
        while (CheckIO((struct IORequest *) t) == NULL)
        {
            CsbExpire(f);
            if (!FlipSm_MustWait(&f->sm))
                break;
            (void) Wait(mask);
        }
        if (CheckIO((struct IORequest *) t) == NULL)
            AbortIO((struct IORequest *) t);
        WaitIO((struct IORequest *) t);
    }
    if (FlipSm_MustWait(&f->sm))
    {
        if (f->sm.pipe)
            FlipSm_SafeBuf(&f->sm, f->sm.draw);
        else
            FlipSm_Safe(&f->sm);
        f->safe_forced++;
    }
    us = FlipUs(FlipTicks() - t0);
    if (us > f->wait_us_max)
        f->wait_us_max = us;
    f->wait_us_sum += us;
}

/* The helper takes the ports over (their signals to it): it waits for the
 * SafeMessage itself. Without a signal of its own the ports stay the GL
 * task's (CsbExpire takes the messages, the helper only switches). */
static void Adopt(struct CardFlip *f)
{
    f->hsig = AllocSignal(-1);
    if (f->hsig < 0)
        return;
    Disable();                      /* a reply may come from an interrupt */
    f->sport->mp_SigTask = FindTask(NULL);
    f->sport->mp_SigBit = (UBYTE) f->hsig;
    f->dport->mp_SigTask = f->sport->mp_SigTask;
    f->dport->mp_SigBit = (UBYTE) f->hsig;
    Enable();
    f->adopted = 1;
}

/* ... and gives them back as it ends (DeleteMsgPort frees the GL task's
 * bits; a message from now on is taken by CsbUnbuffer, which polls) */
static void GiveBack(struct CardFlip *f)
{
    if (!f->adopted)
        return;
    Disable();
    f->sport->mp_SigTask = f->port_task;
    f->sport->mp_SigBit = (UBYTE) f->own_sbit;
    f->dport->mp_SigTask = f->port_task;
    f->dport->mp_SigBit = (UBYTE) f->own_dbit;
    Enable();
    f->adopted = 0;
    FreeSignal(f->hsig);
    f->hsig = -1;
}

/* The helper, after a switch to i took: its SafeMessage (the buffer it
 * left may be drawn into). No time limit: the GL task gives up after 5 s
 * (CsbWaitSafe), the quit (CTRL-C) ends the wait. */
static void HelperSafe(struct CardFlip *f, ULONG i)
{
    ULONG t0;
    ULONG us;

    t0 = FlipTicks();
    for (;;)
    {
        CollectSafe(f);
        CollectDisp(f);
        if (!f->safe_out[i] || f->quit)
            break;
        (void) Wait((1UL << f->hsig) | SIGBREAKF_CTRL_C);
    }
    us = FlipUs(FlipTicks() - t0);
    if (us > f->hsafe_us_max)
        f->hsafe_us_max = us;
    f->hsafe_us_sum += us;
    f->hsafe_n++;
}

/* A buffer's address at a lock against its last one */
static void Seen(struct CardFlip *f, ULONG i, ULONG gpu)
{
    if (f->last_gpu[i] != 0 && f->last_gpu[i] != gpu)
        f->moved[i]++;
    f->last_gpu[i] = gpu;
}

/* The helper: waits for CTRL-F (a pan asked for) or the quit; pans; marks
 * it done and signals the game. Started by CardFlip_Open, which sets
 * tc_UserData before the first CTRL-F. */
static void FlipTask(void)
{
    struct CardFlip *f;
    ULONG seq;
    ULONG t0;
    ULONG us;
    ULONG to;
    ULONG o1;
    ULONG o2;

    ULONG i;
    BOOL ok;

    (void) Wait(SIGBREAKF_CTRL_F);
    f = (struct CardFlip *) FindTask(NULL)->tc_UserData;
    if (f->mode == CARD_FLIP_CSB)
        Adopt(f);
    while (!f->quit)
    {
        while (!f->quit && (seq = f->asked) != f->done)
        {
            if (f->mode == CARD_FLIP_CSB)
            {
                i = f->pan_to;
                ok = CsbShow(f, i);         /* times itself */
                if (ok && f->adopted && !f->sm.pipe)
                    HelperSafe(f, i);       /* done = switched AND the left buffer safe */
                f->csb_ok = ok ? 1UL : 0UL; /* pipe: done = the call returned */
            }
            else
            {
                to = f->pan_to;
                o1 = Card_ReadReg(f->card, R_CRTC_OFFSET);
                o2 = Card_ReadReg(f->card, R_CRTC2_OFFSET);
                t0 = FlipTicks();
                Pan(f->card, to);
                us = FlipUs(FlipTicks() - t0);
                if (us > f->call_us_max)
                    f->call_us_max = us;
                f->call_us_sum += us;
                PanBeam(f);
                BeamNote(f, to, o1, o2);    /* before done: the game reads it then */
            }
            f->done = seq;
            Signal(f->owner, 1UL << f->sig);
        }
        if (!f->quit)
        {
            if (f->mode == CARD_FLIP_CSB && f->sm.pipe && f->adopted)
            {
                /* pipelined: the messages come while the helper idles; it
                 * takes them and wakes the GL task (CsbWaitSafe) */
                (void) Wait(SIGBREAKF_CTRL_F | SIGBREAKF_CTRL_C | (1UL << f->hsig));
                CollectSafe(f);
                CollectDisp(f);
                Signal(f->owner, 1UL << f->sig);
            }
            else
                (void) Wait(SIGBREAKF_CTRL_F | SIGBREAKF_CTRL_C);
        }
    }
    if (f->mode == CARD_FLIP_CSB)
        GiveBack(f);
    Forbid();                       /* gone before the owner frees f */
    f->alive = 0;
    Signal(f->owner, 1UL << f->sig);
}

/* RadeonGLHelperPri: the helper's priority against the GL task's, -9..9.
 * 2026-11-13: ChangeScreenBuffer spins ~6 ms a call (CsbBench CPU) and
 * ScrollVPort waits, spinning, for the card's engine to finish the frame
 * (6.9 ms at 1280 x 720, 15 ms at 1920 x 1080); a helper above the game
 * takes that from the game, one below it only gets the game's waits.
 * MEASURED (tb_fps6.log, GLQuake demo1): panning at -1 32.1 fps at
 * 1280 x 720 and 30.6 at 1920 x 1080 (+1: 26.6 and 21.9; the copy without
 * vsync 32.2 and 28.7), its ScrollVPort 0.4 ms; ChangeScreenBuffer at -1
 * 16.3 and 14.5 (+1: 21.6 and 17.0: its calls start late and miss blanks).
 * So the default: -1 panning, +1 ChangeScreenBuffer. */
static LONG EnvHelperPri(LONG dflt)
{
    char v[8];
    LONG n;
    LONG sign;
    int i;

    if (GetVar((STRPTR) "RadeonGLHelperPri", (STRPTR) v, sizeof(v), 0) <= 0)
        return dflt;
    i = 0;
    sign = 1;
    if (v[0] == '-' || v[0] == '+')
    {
        sign = (v[0] == '-') ? -1 : 1;
        i = 1;
    }
    if (v[i] < '0' || v[i] > '9')
        return dflt;
    n = v[i] - '0';
    return sign * n;
}

/* The helper and the owner's signal, once per context (the GL task) */
static void StartHelper(struct CardFlip *f)
{
    struct TagItem t[6];

    if (f->helper != NULL)
        return;
    f->owner = FindTask(NULL);
    if (f->sig < 0)
        f->sig = AllocSignal(-1);
    if (f->sig < 0)
        return;
    f->quit = 0;
    f->asked = 0;
    f->done = 0;
    t[0].ti_Tag = NP_Entry;     t[0].ti_Data = (ULONG) FlipTask;
    t[1].ti_Tag = NP_Name;      t[1].ti_Data = (ULONG) "RadeonGL triple buffering";
    f->helper_pri = EnvHelperPri((f->mode == CARD_FLIP_CSB) ? 1 : -1);
    t[2].ti_Tag = NP_Priority;  t[2].ti_Data = (ULONG) (LONG) (f->owner->tc_Node.ln_Pri + f->helper_pri);
    t[3].ti_Tag = NP_StackSize; t[3].ti_Data = 8192;
    t[4].ti_Tag = NP_Output;    t[4].ti_Data = 0;
    t[5].ti_Tag = TAG_DONE;     t[5].ti_Data = 0;
    f->alive = 1;
    f->helper = CreateNewProc(t);
    if (f->helper == NULL)
    {
        f->alive = 0;
        return;
    }
    f->helper->pr_Task.tc_UserData = (APTR) f;
    Signal(&f->helper->pr_Task, SIGBREAKF_CTRL_F);
}

/* The helper ends (the pan in flight first); the owner's signal back */
static void StopHelper(struct CardFlip *f)
{
    ULONG i;

    if (f->helper != NULL)
    {
        f->quit = 1;
        Signal(&f->helper->pr_Task, SIGBREAKF_CTRL_C);
        for (i = 0; i < 100 && f->alive; i++)
            Delay(1);
        f->helper = NULL;
    }
    if (f->sig >= 0 && FindTask(NULL) == f->owner)
    {
        FreeSignal(f->sig);
        f->sig = -1;
    }
}

/* --- open and close ---------------------------------------------------------------------- */

BOOL CardFlip_Tall(struct Card *k)
{
    struct CardFlip *f;

    f = Want(k);
    if (f == NULL)
        return FALSE;
    if (Wish() == 2)
    {
        f->mode = 0;                /* two buffers again (a live switch): the copy */
        FlipWhy(f, "the program switched to two buffers");
        return FALSE;
    }
    f->mode = CARD_FLIP_PAN;
    f->tall = 1;
    return TRUE;
}

BOOL CardFlip_Csb(struct Card *k)
{
    struct CardFlip *f;

    f = Want(k);
    if (f == NULL)
        return FALSE;
    if (Wish() == 2)
    {
        f->mode = 0;
        f->tall = 0;
        FlipWhy(f, "the program switched to two buffers");
        return FALSE;
    }
    f->mode = EnvFlip();
    f->tall = 0;
    return (BOOL) (f->mode == CARD_FLIP_CSB);
}

/* (CardFlip_Changed: rglss.c, a supersampled screen first) */
BOOL CardFlip_ChangedBase(struct Card *k)
{
    ULONG w;
    ULONG want;
    ULONG now;

    w = Wish();
    if (w == 0)
        w = (k->flip != NULL) ? k->flip->want : 2;
    want = (w == 3) ? EnvFlip() : 0;
    now = (k->flip != NULL && k->flip_on) ? k->flip->mode : 0;
    /* csb and csbnowait differ too: the screen reopens (the bookkeeping
     * starts over in the other way) */
    if (want == CARD_FLIP_CSB && now == CARD_FLIP_CSB && EnvCsbPipe() != k->flip->sm.pipe)
        return TRUE;
    return (BOOL) (want != now);
}

/* The depth Intuition's GL screen is asked for in mode id. A 32-bit mode's
 * P96IDA_DEPTH counts the alpha bits (Picasso96API.doc); asked for all of
 * them Intuition refused the screen (OSERR_TOODEEP, seen on the card with
 * 0.80, 2026-12-30), and csb was the copy on every 32-bit screen. So no more
 * than the mode's own MaxDepth (graphics.doc GetDisplayInfoData, DTAG_DIMS);
 * without an answer its colour bits (P96IDA_BITSPERPIXEL). 15 and 16 bits as
 * they are. Which format Intuition opens then is not in our hands: card.c
 * compares it with the mode's. */
ULONG CardFlip_CsbDepth(struct Card *k, ULONG id)
{
    struct DimensionInfo di;
    ULONG depth;
    ULONG max;

    depth = p96GetModeIDAttr(id, P96IDA_DEPTH);
    di.MaxDepth = 0;
    max = (GetDisplayInfoData(NULL, (UBYTE *) &di, sizeof(di), DTAG_DIMS, id) > 0) ? (ULONG) di.MaxDepth : 0UL;
    if (k->flip != NULL)
        k->flip->csb_max = max;
    if (depth > 16)
    {
        if (max == 0)
            max = p96GetModeIDAttr(id, P96IDA_BITSPERPIXEL);    /* (~0: not known) */
        if (max != 0 && max < depth)
            depth = max;
    }
    if (k->flip != NULL)
        k->flip->csb_depth = depth;
    return depth;
}

/* s, or a number, behind what is in f->why */
static void WhyMore(struct CardFlip *f, const char *s)
{
    ULONG i;

    for (i = 0; f->why[i] != 0; i++)
        ;
    while (*s != 0 && i + 1 < sizeof(f->why))
        f->why[i++] = *s++;
    f->why[i] = 0;
}

static void WhyNumber(struct CardFlip *f, ULONG v)
{
    char b[12];
    ULONG i;

    i = sizeof(b) - 1;
    b[i] = 0;
    do
    {
        b[--i] = (char) ('0' + v % 10);
        v /= 10;
    } while (v != 0);
    WhyMore(f, b + i);
}

void CardFlip_CsbFailed(struct Card *k, const char *why)
{
    struct CardFlip *f;

    f = k->flip;
    if (f == NULL)
        return;
    f->mode = 0;                    /* neither way: the copy path */
    FlipWhy(f, why);
    WhyMore(f, " (depth ");
    WhyNumber(f, f->csb_depth);
    WhyMore(f, ", the mode's MaxDepth ");
    if (f->csb_max != 0)
        WhyNumber(f, f->csb_max);
    else
        WhyMore(f, "not known");
    WhyMore(f, ")");
}

void CardFlip_TallFailed(struct Card *k)
{
    if (k->flip == NULL)
        return;
    k->flip->tall = 0;
    FlipWhy(k->flip, "a GL screen three times as tall did not open");
}

/* The end of the ChangeScreenBuffer way: the helper stopped, every message
 * in, FreeScreenBuffer for every buffer whose messages came (all three, the
 * one shown too: intuition.doc ChangeScreenBuffer NOTES), the ports. The
 * GL task, the Radeon idle, the input window closed (card.c), before
 * CloseScreen. */
static void CsbUnbuffer(struct Card *k, struct CardFlip *f)
{
    ULONG i;
    ULONG n;
    ULONG out;

    StopHelper(f);
    for (n = 0; n < 50; n++)
    {
        CollectSafe(f);
        CollectDisp(f);
        out = 0;
        for (i = 0; i < CARD_FLIP_N; i++)
            out |= f->safe_out[i] | f->disp_out[i];
        if (out == 0)
            break;
        Delay(1);
    }
    /* the installed bitmap survives its FreeScreenBuffer (CloseScreen frees
     * it): the screen's bitmap from now on, for the copy path or the close */
    if (f->last_shown != NONE && f->sb[f->last_shown] != NULL)
    {
        k->friend = f->sb[f->last_shown]->sb_BitMap;
        if (k->b[CARD_SCREEN].bm != NULL)
            k->b[CARD_SCREEN].bm = k->friend;
    }
    out = 0;
    for (i = 0; i < CARD_FLIP_N; i++)
    {
        if (f->sb[i] == NULL)
            continue;
        if (f->safe_out[i] || f->disp_out[i])
        {
            f->leaked++;            /* a message may still come: kept, with the ports */
            f->sb[i] = NULL;
            out = 1;
            continue;
        }
        if (k->scr != NULL)
            FreeScreenBuffer(k->scr, f->sb[i]);
        f->sb[i] = NULL;
    }
    if (f->adopted)
    {
        f->leaked++;                /* the helper did not end: its signal is on them */
        out = 1;
    }
    if (out == 0)
    {
        if (f->sport != NULL)
            DeleteMsgPort(f->sport);
        if (f->dport != NULL)
            DeleteMsgPort(f->dport);
    }
    f->sport = NULL;
    f->dport = NULL;
    f->last_shown = NONE;
    k->flip_on = 0;
}

/* The ChangeScreenBuffer way on the Intuition screen card.c opened: three
 * ScreenBuffers, checked for the Radeon (format, on the board, rows) */
static void CsbOpen(struct Card *k, struct CardFlip *f)
{
    struct BitMap *bm;
    struct RenderInfo ri;
    LONG lock;
    ULONG fmt;
    ULONG rows;
    ULONG r;
    ULONG i;
    BOOL on;

    if (!k->scr_intui)
    {
        FlipWhy(f, "the GL screen is not Intuition's");
        return;
    }
    /* a live switch from panning: CloseGLScreen left the pan helper
     * running, and a helper takes the ports only as it starts (FlipTask):
     * a new one, which adopts them (2026-11-13; before, the GL task kept
     * collecting the SafeMessages after such a switch) */
    if (f->helper != NULL && !f->adopted)
        StopHelper(f);
    f->adopted = 0;
    f->hsig = -1;
    f->sport = CreateMsgPort();
    f->dport = CreateMsgPort();
    if (f->sport == NULL || f->dport == NULL)
    {
        FlipWhy(f, "no message ports");
        CsbUnbuffer(k, f);
        return;
    }
    f->port_task = FindTask(NULL);
    f->own_sbit = f->sport->mp_SigBit;
    f->own_dbit = f->dport->mp_SigBit;
    fmt = p96GetBitMapAttr(k->scr->RastPort.BitMap, P96BMA_RGBFORMAT);
    rows = 0;
    for (i = 0; i < CARD_FLIP_N; i++)
    {
        f->safe_out[i] = 0;
        f->disp_out[i] = 0;
        f->last_gpu[i] = 0;
        f->sb[i] = NULL;
    }
    for (i = 0; i < CARD_FLIP_N; i++)
    {
        /* a screen that is not CUSTOMBITMAP: its own bitmap, then two that
         * Intuition allocates (intuition.doc AllocScreenBuffer) */
        f->sb[i] = AllocScreenBuffer(k->scr, NULL, (i == 0) ? SB_SCREEN_BITMAP : 0);
        if (f->sb[i] == NULL)
        {
            FlipWhy(f, (i == 0) ? "AllocScreenBuffer(SB_SCREEN_BITMAP) failed"
                                : "AllocScreenBuffer failed (memory, or a mode without double-buffering)");
            break;
        }
        f->sb[i]->sb_DBufInfo->dbi_SafeMessage.mn_ReplyPort = f->sport;
        f->sb[i]->sb_DBufInfo->dbi_DispMessage.mn_ReplyPort = f->dport;
        bm = f->sb[i]->sb_BitMap;
        if (i == 0)
        {
            /* the screen's actual bitmap: it outlives every FreeScreenBuffer
             * while installed, so the copy path can fall back on it */
            k->friend = bm;
            k->b[CARD_SCREEN].bm = bm;
        }
        if (!p96GetBitMapAttr(bm, P96BMA_ISP96) || p96GetBitMapAttr(bm, P96BMA_RGBFORMAT) != fmt
            || p96GetBitMapAttr(bm, P96BMA_BYTESPERPIXEL) != k->bpp)
        {
            FlipWhy(f, "a screen buffer is not in the GL screen's format");
            break;
        }
        lock = p96LockBitMap(bm, (UBYTE *) &ri, sizeof(ri));
        if (lock == 0)
        {
            p96UnlockBitMap(bm, lock);      /* every lock call matched (card.c LockBm) */
            FlipWhy(f, "a screen buffer could not be locked");
            break;
        }
        on = (BOOL) (ri.Memory != NULL && p96GetBitMapAttr(bm, P96BMA_ISONBOARD) != 0);
        r = (ULONG) ri.BytesPerRow;
        if (on && k->ap_size != 0 && k->membase != NULL)     /* at the first open: not yet */
            f->last_gpu[i] = k->fb_start + ((ULONG) ri.Memory - (ULONG) k->membase) % k->ap_size;
        p96UnlockBitMap(bm, lock);
        if (!on)
        {
            FlipWhy(f, "a screen buffer is not on the board");
            break;
        }
        /* the R200's colour buffer: 16-byte aligned, rows a multiple of 8
         * pixels, all three alike (card.c BitMapRows) */
        if ((f->last_gpu[i] & 15) != 0 || (r % k->bpp) != 0 || ((r / k->bpp) % 8) != 0
            || (i > 0 && r != rows))
        {
            FlipWhy(f, "a screen buffer's rows do not suit the Radeon");
            break;
        }
        rows = r;
    }
    if (i < CARD_FLIP_N)
    {
        CsbUnbuffer(k, f);
        return;
    }
    f->panel = 0;                   /* card.c TargetAt: the buffer's own address */
    f->rows = rows;
    k->pitch = rows / k->bpp;
    FlipSm_Init(&f->sm);            /* buffer 0 shown (installed: no switch, no message) */
    f->sm.pipe = EnvCsbPipe();
    f->last_shown = 0;
    f->presented = 0;
    f->why[0] = 0;
    f->card = k;
    k->b[CARD_SCREEN].bm = f->sb[f->sm.draw]->sb_BitMap;   /* card.c locks the one drawn into */
    StartHelper(f);                 /* none: the switches run in this task */
    f->asked = f->done;
    k->flip_on = 1;
}

/* CardFlip_OpenBase (2026-11-30: the name changed alone, so this object keeps its bytes; the
 * old name is supersampling's wrapper in rglss.c, linked last) */
void CardFlip_OpenBase(struct Card *k)
{
    struct CardFlip *f;
    struct BitMap *bm;
    struct RenderInfo ri;
    LONG lock;
    ULONG rows;
    BOOL on;

    k->flip_on = 0;
    f = k->flip;
    if (f != NULL && f->mode == CARD_FLIP_CSB)
    {
        CsbOpen(k, f);
        return;
    }
    if (f == NULL || !f->tall)
        return;
    bm = k->scr->RastPort.BitMap;
    if (GetBitMapAttr(bm, BMA_HEIGHT) < CARD_FLIP_N * k->height)
    {
        FlipWhy(f, "the GL screen's bitmap is not three times as tall");
        return;
    }
    lock = p96LockBitMap(bm, (UBYTE *) &ri, sizeof(ri));
    if (lock == 0)
    {
        p96UnlockBitMap(bm, lock);          /* every lock call matched (card.c LockBm) */
        FlipWhy(f, "the GL screen's bitmap could not be locked");
        return;
    }
    on = (BOOL) (ri.Memory != NULL && p96GetBitMapAttr(bm, P96BMA_ISONBOARD) != 0);
    rows = (ULONG) ri.BytesPerRow;
    p96UnlockBitMap(bm, lock);
    if (!on)
    {
        FlipWhy(f, "the GL screen's bitmap is not on the board");
        return;
    }
    /* the R200's colour buffer: first pixel 16-byte aligned, rows a
     * multiple of 8 pixels (as card.c BitMapRows) -- so every third starts
     * 16-byte aligned too */
    if (((ULONG) ri.Memory & 15) != 0 || (rows % k->bpp) != 0 || ((rows / k->bpp) % 8) != 0)
    {
        FlipWhy(f, "the GL screen's rows do not suit the Radeon");
        return;
    }
    f->panel = rows * k->height;
    f->rows = rows;
    FlipSm_Init(&f->sm);
    f->presented = 0;
    f->why[0] = 0;
    k->pitch = rows / k->bpp;
    f->card = k;
    /* step R: the GL task pans at the flush's start; the helper (0.15's
     * way) only when RadeonGLHelperPri is set -- a control and a fallback */
    if (EnvHelperPri(CF_PAN_HERE) != CF_PAN_HERE)
        StartHelper(f);
    f->asked = f->done;
    Pan(k, f->sm.show);             /* the top third (where it opened) */
    f->beam_left = 0;               /* no third left by a pan yet */
    f->beam_go = 0;
    f->pkt_ok = 0;                  /* the mode may be another */
    f->h_shown = f->sm.show;
    f->a_valid = 0;
    f->last_left = NONE;
    f->bn_left = NONE;
    FlipLine_Reset(&f->line);
    k->flip_on = 1;
}

void CardFlip_Quiet(struct Card *k)
{
    /* switching: CardFlip_Unbuffer stops the helper (a switch may take
     * seconds while Intuition refuses it) */
    if (k->flip != NULL && k->flip->helper != NULL && k->flip->mode != CARD_FLIP_CSB)
        WaitPan(k, k->flip);
}

BOOL CardFlip_Switching(struct Card *k)
{
    return (BOOL) (k->flip != NULL && k->flip->mode == CARD_FLIP_CSB && k->flip_on);
}

void CardFlip_Unbuffer(struct Card *k)
{
    struct CardFlip *f;

    f = k->flip;
    if (f != NULL && f->mode == CARD_FLIP_CSB)
    {
        CsbUnbuffer(k, f);
        return;
    }
    if (f != NULL)
        StopHelper(f);
    if (f != NULL && k->flip_on && k->scr != NULL)
        Pan(k, 0);
    k->flip_on = 0;
}

void CardFlip_Free(struct Card *k)
{
    struct CardFlip *f;

    if (k->counted)
        Card_Buffers = 0;           /* what one program chose is not the next one's */
    f = k->flip;
    if (f == NULL)
        return;
    CardFlip_Unbuffer(k);
    FreeVec(f);
    k->flip = NULL;
}

/* --- the log (rgl.c WriteCardLog) ------------------------------------------------------- */

/* Into the delete log's buffer (rgl.c, Rgl_LogPut: 2026-11-12, the log goes
 * out in 4 KB writes) */
static void LogPut(struct LogOut *f, const char *s)
{
    Rgl_LogPut(f, s);
}

static void LogX(struct LogOut *f, ULONG v)
{
    char b[12];
    int i;

    b[0] = '0';
    b[1] = 'x';
    for (i = 0; i < 8; i++)
        b[2 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
    b[10] = 0;
    LogPut(f, b);
}

static void LogU(struct LogOut *f, ULONG v)
{
    char b[12];
    int i;

    i = 11;
    b[i] = 0;
    do
    {
        b[--i] = (char) ('0' + v % 10);
        v /= 10;
    } while (v != 0 && i > 0);
    LogPut(f, b + i);
}

/* CardFlip_LogBase (2026-11-30: the name changed alone, so this object keeps its bytes; the
 * old name is supersampling's wrapper in rglss.c, linked last) */
void CardFlip_LogBase(struct LogOut *f, struct Card *k)
{
    struct CardFlip *fl;

    if (k->kind != CARD_KIND_SCREEN)
        return;
    fl = k->flip;
    LogPut(f, "triple buffering: ");
    if (fl == NULL)
    {
        if (EnvBuffers() == 2)
            LogPut(f, "off (RadeonGLBuffers=2)\n");
        else
            LogPut(f, "off (the program asked for fewer than three buffers; RadeonGLBuffers=3 forces it)\n");
        return;
    }
    if (!k->flip_on)
    {
        LogPut(f, "off (");
        LogPut(f, fl->why[0] != 0 ? fl->why : "?");
        LogPut(f, ")\n");
        return;
    }
    if (fl->mode == CARD_FLIP_CSB)
    {
        LogPut(f, fl->helper != NULL ? "on, ChangeScreenBuffer on an Intuition screen (in a helper task at the game's priority "
                                     : "on, ChangeScreenBuffer on an Intuition screen (in the GL task, ");
        if (fl->helper != NULL)
        {
            LogPut(f, fl->helper_pri < 0 ? "-" : "+");
            LogU(f, (ULONG) (fl->helper_pri < 0 ? -fl->helper_pri : fl->helper_pri));
            LogPut(f, ", ");
        }
        LogPut(f, fl->sm.pipe ? "csbnowait: no DispMessage wait, unsafe); switches " : "waiting for the DispMessage); switches ");
        LogU(f, fl->switches);
        LogPut(f, " (given up ");
        LogU(f, fl->given_up);
        LogPut(f, ", refused and tried again ");
        LogU(f, fl->retries);
        LogPut(f, fl->sm.pipe ? ", waited for the buffer's own messages " : ", waited for the last DispMessage ");
        LogU(f, fl->disp_waits);
        LogPut(f, "); ChangeScreenBuffer us: max ");
        LogU(f, fl->call_us_max);
        LogPut(f, ", mean ");
        LogU(f, fl->switches > fl->given_up ? fl->call_us_sum / (fl->switches - fl->given_up) : 0UL);
        LogPut(f, "\n  safe waits ");
        LogU(f, fl->safe_waits);
        LogPut(f, " (us max ");
        LogU(f, fl->wait_us_max);
        LogPut(f, ", mean ");
        LogU(f, fl->safe_waits != 0 ? fl->wait_us_sum / fl->safe_waits : 0UL);
        LogPut(f, ", given up after 5 s ");
        LogU(f, fl->safe_forced);
        LogPut(f, "), finished frames never shown ");
        LogU(f, fl->sm.dropped);
        LogPut(f, ", frames drawn into the shown buffer ");
        LogU(f, fl->on_shown);
        LogPut(f, ", put on show by glFinish ");
        LogU(f, fl->finishes);
        LogPut(f, "\n  the helper's SafeMessage waits ");
        LogU(f, fl->hsafe_n);
        LogPut(f, " (us max ");
        LogU(f, fl->hsafe_us_max);
        LogPut(f, ", mean ");
        LogU(f, fl->hsafe_n != 0 ? fl->hsafe_us_sum / fl->hsafe_n : 0UL);
        LogPut(f, fl->hsafe_n != 0 ? ")" : (fl->sm.pipe ? "; none: pipelined)" : "; none: the GL task took the messages)"));
        LogPut(f, "\n  buffer addresses changed between locks: ");
        LogU(f, fl->moved[0]);
        LogPut(f, " ");
        LogU(f, fl->moved[1]);
        LogPut(f, " ");
        LogU(f, fl->moved[2]);
        LogPut(f, "; off the board ");
        LogU(f, fl->offboard);
        LogPut(f, "; rows unfit ");
        LogU(f, fl->badrows);
        LogPut(f, "; ScreenBuffers kept for a late message ");
        LogU(f, fl->leaked);
        LogPut(f, "\n");
        return;
    }
    LogPut(f, fl->helper != NULL ? "on, panning a screen three times as tall (in a helper task at the game's priority "
                                 : "on, panning a screen three times as tall (in the GL task, at the flush's start); switches ");
    if (fl->helper != NULL)
    {
        LogPut(f, fl->helper_pri < 0 ? "-" : "+");
        LogU(f, (ULONG) (fl->helper_pri < 0 ? -fl->helper_pri : fl->helper_pri));
        LogPut(f, "); switches ");
    }
    LogU(f, fl->switches);
    LogPut(f, "; ScrollVPort us: max ");
    LogU(f, fl->call_us_max);
    LogPut(f, ", mean ");
    LogU(f, fl->switches != 0 ? fl->call_us_sum / fl->switches : 0UL);
    {
        ULONG i;

        LogPut(f, "\n  after ScrollVPort: beam in the blank ");
        LogU(f, fl->pan_in_blank);
        LogPut(f, ", offset update pending ");
        LogU(f, fl->pan_pending);
        LogPut(f, "; in the picture by eighths, top first:");
        for (i = 0; i < 8; i++)
        {
            LogPut(f, " ");
            LogU(f, fl->pan_eighths[i]);
        }
    }
    LogPut(f, "\n  safe waits ");
    LogU(f, fl->safe_waits);
    LogPut(f, " (us max ");
    LogU(f, fl->wait_us_max);
    LogPut(f, ", mean ");
    LogU(f, fl->safe_waits != 0 ? fl->wait_us_sum / fl->safe_waits : 0UL);
    LogPut(f, "), finished frames never shown ");
    LogU(f, fl->sm.dropped);
    LogPut(f, ", frames drawn into the shown third ");
    LogU(f, fl->on_shown);
    LogPut(f, ", put on show by glFinish ");
    LogU(f, fl->finishes);
    if (fl->helper == NULL)
    {
        /* step R1 (2026-11-14) */
        LogPut(f, "\n  the flush's start: the last frame settled already ");
        LogU(f, fl->fin_lock);
        LogPut(f, ", its fence passed ");
        LogU(f, fl->fin_fence);
        LogPut(f, ", waited for ");
        LogU(f, fl->fence_waits);
        LogPut(f, " (us max ");
        LogU(f, fl->fence_us_max);
        LogPut(f, ", mean ");
        LogU(f, fl->fence_waits != 0 ? fl->fence_us_sum / fl->fence_waits : 0UL);
        LogPut(f, "; 1 ms sleeps ");
        LogU(f, fl->fence_sleeps);
        LogPut(f, ", given up ");
        LogU(f, fl->fence_gaveup);
        LogPut(f, "); screen behind ");
        LogU(f, fl->pan_hidden);
        LogPut(f, "; ScrollVPort with the CP stopped ");
        LogU(f, fl->pan_cp_off);
        LogPut(f, " (us mean ");
        LogU(f, fl->pan_cp_off != 0 ? fl->pan_cp_off_us / fl->pan_cp_off : 0UL);
        LogPut(f, "), left running ");
        LogU(f, fl->pan_cp_on);
        LogPut(f, " (us mean ");
        LogU(f, fl->pan_cp_on != 0 ? fl->pan_cp_on_us / fl->pan_cp_on : 0UL);
        LogPut(f, "); pans held for the last pan's blank ");
        LogU(f, fl->pace_waits);
        LogPut(f, " (1 ms sleeps ");
        LogU(f, fl->pace_sleeps);
        LogPut(f, ", given up ");
        LogU(f, fl->pace_gaveup);
        LogPut(f, ")\n  a left third rests until the kick: us min ");
        LogU(f, fl->rest_us_min);
        LogPut(f, ", mean ");
        LogU(f, fl->rest_n != 0 ? fl->rest_us_sum / fl->rest_n : 0UL);
        LogPut(f, "; references taken at the kick ");
        LogU(f, fl->ref_kick);
        LogPut(f, "; no wait by the measured refresh (R2) ");
        LogU(f, fl->beam_refresh);
        LogPut(f, "\n  line time <= ns ");
        LogU(f, (FlipLine_Lam(&fl->line) * 125UL) / 32UL);
        LogPut(f, " (a refresh and the guard <= us ");
        LogU(f, FlipLine_SafeUs(&fl->line));
        LogPut(f, "), samples ");
        LogU(f, fl->line_samples);
        LogPut(f, " (from held pans ");
        LogU(f, fl->pace_samples);
        LogPut(f, ")");
        LogPut(f, ", started over ");
        LogU(f, fl->line_resets);
        LogPut(f, "; the line it predicts at the kick within 32 lines ");
        LogU(f, fl->pred[0]);
        LogPut(f, ", within 128 ");
        LogU(f, fl->pred[1]);
        LogPut(f, ", further ");
        LogU(f, fl->pred[2]);
    }
    {
        /* 2026-11-14: "the shown third" above is the bookkeeping's; what
         * the CRTC scans out follows the pan only at the next blank */
        LogPut(f, "\n  a left third until the blank: the Radeon waited for it ");
        LogU(f, fl->beam_waits);
        LogPut(f, ", no wait by the beam ");
        LogU(f, fl->beam_passed);
        LogPut(f, ", by the pan's age ");
        LogU(f, fl->beam_aged);
        LogPut(f, "; the pan's line no reference ");
        LogU(f, fl->beam_late);
        LogPut(f, " (1 ms polls ");
        LogU(f, fl->beam_polls);
        LogPut(f, "), the 68k waited instead ");
        LogU(f, fl->beam_timed);
        LogPut(f, " (wait refused by the checker ");
        LogU(f, fl->beam_refused);
        LogPut(f, "), pan not back ");
        LogU(f, fl->beam_out);
        LogPut(f, ", another mode at the kick ");
        LogU(f, fl->beam_mode);
        LogPut(f, ", odd lines ");
        LogU(f, fl->beam_odd);
        LogPut(f, "\n  ScrollVPort left the offset as it was ");
        LogU(f, fl->pan_same);
        LogPut(f, " of ");
        LogU(f, fl->pan_cmp);
        LogPut(f, fl->pan_crtc ? "; the last pan CRTC2_OFFSET " : "; the last pan CRTC_OFFSET ");
        LogX(f, fl->pan_off0);
        LogPut(f, " -> ");
        LogX(f, fl->pan_off1);
        LogPut(f, ", OFFSET_CNTL ");
        LogX(f, fl->pan_cntl);
    }
    LogPut(f, "\n");
}

/* --- the flush ------------------------------------------------------------------------------ */

/* Step R's pan: the Radeon has finished what was kicked, nothing is locked,
 * no switch is out (the flush's start, glFinish) */
static void PanReady(struct Card *k, struct CardFlip *f)
{
    ULONG to;

    to = FlipSm_StartPan(&f->sm, TRUE);
    if (to == NONE)
        return;
    if (IntuitionBase->FirstScreen == k->scr)
    {
        PanPace(k, f);
        if (IntuitionBase->FirstScreen == k->scr)
        {
            PanNow(k, f, to);
            return;
        }                           /* (went behind while the pan waited) */
    }
    /* behind another screen: shown when it is in front again */
    f->pan_hidden++;
    FlipLine_Reset(&f->line);
}

void CardFlip_Safe(struct Card *k)
{
    struct CardFlip *f;
    BOOL into;

    f = k->flip;
    /* does this flush draw into the third (the screen buffer)? Always when
     * the core draws straight into it; supersampled (CARD_FLIP_RESOLVE) only
     * the one with the present, whose last pass fills it: a flush in the
     * middle of a frame pans, and waits for nothing else */
    into = (BOOL) (!CARD_RESOLVE(k) || f->swap != 0);
    f->swap = 0;
    f->beam_go = 0;                 /* a flush that left before its kick decided nothing */
    f->a_valid = 0;
    if (f->mode == CARD_FLIP_CSB)
    {
        CsbExpire(f);
        if (into && FlipSm_MustWait(&f->sm))
            CsbWaitSafe(k, f);
        return;
    }
    if (f->helper != NULL)
    {
        /* 0.15's way (RadeonGLHelperPri set): the helper pans */
        Expire(f);
        if (into && FlipSm_MustWait(&f->sm))
            WaitSafe(k, f);
    }
    else if ((f->sm.kick != NONE || f->sm.ready != NONE) && EngineIdle(k, f))
        PanReady(k, f);             /* step R: the frame the last flush kicked, on the display now */
    /* the third drawn into, by the beam (cure B). The Radeon's wait goes
     * first in this flush's part of the ring with a resolve too, not right
     * in front of it: the engine is idle at the kick, so the CP is at the
     * wait before the blank the 68k saw coming. Behind the frame's drawing
     * it might get there after that blank, and would stand a whole refresh */
    if (into && f->sm.draw < CARD_FLIP_N && (f->beam_left & (1UL << f->sm.draw)) != 0)
        BeamRef(k, f);
}

/* The screen buffer sm.draw still belongs to the display: rglss.c Resolve
 * filters nothing into it. Either its SafeMessage is out -- never after
 * CardFlip_Safe in the flush with the present, a present that came another
 * way would find out here -- or it is the one shown: Intuition refused for a
 * second to switch away from it (FlipSm_Unshow). The frame ready then is
 * asked for again after this flush, and once that switch took, sm.draw is a
 * buffer left like any other. (Drawn into straight there is no such way out:
 * the core has begun its frame there; on_shown counts it.) */
BOOL CardFlip_Held(struct Card *k)
{
    struct CardFlip *f;

    f = k->flip;
    return (BOOL) (f->mode == CARD_FLIP_CSB && (FlipSm_MustWait(&f->sm) || f->sm.draw == f->sm.show));
}

void CardFlip_Beam(struct Card *k)
{
    struct CardFlip *f;
    ULONG crtc;
    ULONG disp;
    ULONG line;
    ULONG vtot;
    ULONG us;
    ULONG *p;

    f = k->flip;
    if (f == NULL)
        return;
    if (f->a_valid)
        BeamSampleB(k, f);          /* step R1: the line time, the late reference */
    if (!f->beam_go)
        return;
    f->beam_go = 0;
    f->beam_left &= ~(1UL << f->beam_third);
    us = FlipUs(FlipTicks() - f->pan_ticks);
    if (f->rest_n == 0 || us < f->rest_us_min)
        f->rest_us_min = us;
    if (f->rest_us_sum + us < f->rest_us_sum)
    {
        f->rest_us_sum /= 2;        /* hours of play: halve both */
        f->rest_n /= 2;
    }
    f->rest_us_sum += us;
    f->rest_n++;
    if (us >= FLIP_BEAM_AGED_US)
    {
        f->beam_aged++;
        return;
    }
    if (BeamRefreshed(f, f->beam_third, us))
    {
        f->beam_refresh++;          /* step R2: a refresh gone by since the record */
        return;
    }
    /* the mode the wait was built for, read here in the lock as the vsync
     * copy reads its window (a screen switch outside the lock -- a
     * non-present flush is not held back by the hidden-screen test --
     * would leave the CP waiting for a blank the new mode never reaches);
     * another mode, or none: the GL screen is not what that CRTC shows */
    if (!BeamRead(k, &crtc, &disp, &line, &vtot) || crtc != f->pkt_crtc || disp != f->pkt_disp)
    {
        f->beam_mode++;
        return;
    }
    if (line >= vtot)
        f->beam_odd++;
    if (!FlipBeam_MustWait(f->ref_line, us, line, disp, vtot))
    {
        f->beam_passed++;
        return;
    }
    /* the wait first in this flush's part of the ring, and to the CP at
     * once: the engine is idle (the lock), so it stands at the wait while
     * the beam is still before the blank the 68k saw coming -- reached
     * only after the blank, it would wait a whole refresh more (no room:
     * the error stays in the ring's stream, CopyCommands returns it) */
    p = R2Cs_Room(&k->ring.cs, 4);
    if (p == NULL)
        return;
    p[0] = f->beam_pkt[0];
    p[1] = f->beam_pkt[1];
    p[2] = f->beam_pkt[2];
    p[3] = f->beam_pkt[3];
    k->ring.cs.ptr = p + 4;
    (void) R2Ring_Commit(&k->ring);
    f->beam_waits++;
}

void CardFlip_Settled(struct Card *k)
{
    struct CardFlip *f;
    struct CardBm *b;

    f = k->flip;
    if (f->mode == CARD_FLIP_CSB)
    {
        /* the buffer drawn into, as this flush's lock found it */
        b = &k->b[CARD_SCREEN];
        Seen(f, f->sm.draw, b->gpu);
        if (b->bpr != f->rows || (b->gpu & 15) != 0)
            f->badrows++;
    }
    FlipSm_Settled(&f->sm);
}

/* (2026-12-28: rglss.c's CardFlip_Present is in front of it: supersampled,
 * the resolve first) */
void CardFlip_PresentBase(struct Card *k)
{
    struct CardFlip *f;
    struct BitMap *bm;
    struct RenderInfo ri;
    LONG lock;
    ULONG gpu;

    f = k->flip;
    /* the frame's pixels out of the destination cache and the engine idle
     * before its fence: the display may show them at the next blank */
    k->cs.end = k->cmd + CARD_CMD_DW;   /* the reserve */
    R2E_Reg(&k->cs, R_RB3D_DSTCACHE_CTLSTAT, R_RB3D_DC_FLUSH_ALL);
    R2E_Reg(&k->cs, R_WAIT_UNTIL, R_WAIT_3D_IDLECLEAN);
    if (f->mode == CARD_FLIP_CSB)
    {
        /* the next frame's buffer, its address from a lock now -- inside the
         * flush's locks (Picasso96API.doc asks to avoid that), but after the
         * kick a lock would wait for the frame, which is the overlap */
        CsbExpire(f);
        f->next = FlipSm_Choose(&f->sm);
        f->next_gpu = 0;
        bm = f->sb[f->next]->sb_BitMap;
        lock = p96LockBitMap(bm, (UBYTE *) &ri, sizeof(ri));
        if (lock != 0)
        {
            if (ri.Memory == NULL || !p96GetBitMapAttr(bm, P96BMA_ISONBOARD))
                f->offboard++;
            else if (k->ap_size != 0)
            {
                gpu = k->fb_start + ((ULONG) ri.Memory - (ULONG) k->membase) % k->ap_size;
                Seen(f, f->next, gpu);
                if ((ULONG) ri.BytesPerRow != f->rows || (gpu & 15) != 0)
                    f->badrows++;
                else
                    f->next_gpu = gpu;
            }
        }
        p96UnlockBitMap(bm, lock);          /* a lock of 0 too (card.c LockBm) */
        /* no fit buffer now: this frame is drawn over (never shown) and the
         * next one goes into the same buffer -- the bookkeeping unchanged */
        f->presented = (f->next_gpu != 0) ? 1UL : 0UL;
        if (f->next_gpu == 0)
            f->sm.dropped++;
        return;
    }
    /* the next frame's third (cardflip_sm.h), its address from this lock:
     * the screen's bitmap is b[CARD_SCREEN] */
    if (f->helper != NULL)
    {
        Expire(f);
        f->next = FlipSm_Choose(&f->sm);
    }
    else
        f->next = FlipSm_ChoosePan(&f->sm);     /* step R: shown at the next flush's start */
    f->next_gpu = k->b[CARD_SCREEN].gpu + f->next * f->panel;
    f->presented = 1;
}

void CardFlip_After(struct Card *k)
{
    struct CardFlip *f;
    struct Core *c;
    ULONG t0;
    ULONG us;
    ULONG old;
    ULONG show;
    BOOL presented;

    f = k->flip;
    presented = (BOOL) (f->presented != 0);
    f->presented = 0;
    if (k->lost != 0)
        return;
    if (presented)
    {
        /* the frame just run: kicked (the overlap), or finished already;
         * the next frame draws into the third the present chose */
        old = f->sm.draw;
        FlipSm_Ran(&f->sm, (BOOL) (k->pending != 0), f->next);
        if (f->sm.draw != old && f->mode == CARD_FLIP_CSB)
            k->b[CARD_SCREEN].bm = f->sb[f->sm.draw]->sb_BitMap;   /* the next flush locks it */
        if (f->sm.draw != old && !CARD_RESOLVE(k))      /* (a resolve: the core's target stays) */
        {
            k->color_gpu = f->next_gpu;
            c = k->core;
            c->target.color_gpu = f->next_gpu;
            c->dirty |= D_TARGET;
        }
    }
    if (f->mode != CARD_FLIP_CSB && f->helper == NULL)
    {
        /* step R: the finished frame goes on the display at the next
         * flush's start, with the engine idle -- no pan here */
        if (presented && f->sm.draw == f->sm.show)
            f->on_shown++;
        return;
    }
    /* a finished frame on the display, if the last switch is a refresh old */
    if (f->mode == CARD_FLIP_CSB)
        CsbExpire(f);
    else
        Expire(f);
    show = FlipSm_ToShow(&f->sm);
    if (show != NONE && f->helper == NULL && f->mode == CARD_FLIP_CSB)
    {
        /* no helper: the switch in this task */
        if (CsbShow(f, show))
        {
            f->csb_ok = 1;
            FlipSm_Shown(&f->sm);
            FlipSm_Done(&f->sm);    /* pipe: the call returned (a no-op without) */
            f->switches++;
        }
        else
            f->given_up++;
        show = NONE;
    }
    if (show != NONE && f->helper != NULL)
    {
        /* the helper pans (or switches); its return marks the left buffer
         * off the display by the bookkeeping (or, switching, its
         * SafeMessage does); a pan's left third is on show until the next
         * blank: cure B guards the first frame drawn into it */
        f->pan_to = show;
        f->switched = FlipTicks();
        f->asked++;
        Signal(&f->helper->pr_Task, SIGBREAKF_CTRL_F);
        FlipSm_Shown(&f->sm);
        f->switches++;
        if (f->mode != CARD_FLIP_CSB && f->sm.leave < CARD_FLIP_N)
        {
            /* on show until the blank after this pan (CardFlip_Safe) */
            f->left_seq[f->sm.leave] = f->asked;
            f->beam_left |= 1UL << f->sm.leave;
        }
    }
    else if (show != NONE)
    {
        t0 = FlipTicks();
        Pan(k, show);
        f->switched = FlipTicks();
        us = FlipUs(f->switched - t0);
        if (us > f->call_us_max)
            f->call_us_max = us;
        f->call_us_sum += us;
        FlipSm_Shown(&f->sm);
        f->switches++;
    }
    if (presented && f->sm.draw == f->sm.show)
        f->on_shown++;
}

/* glFinish (2026-12-31, found by GLBench on the card, state.ssu.csb and
 * state.ssu.idle): the frame presented last goes on show here, not at the next
 * flush. A program that draws one picture and then only waits (a pause menu, a
 * title page) has no next flush, and the picture before it stayed on show.
 * The caller holds card_sem as around a flush, the Radeon is idle, nothing is
 * locked: where CardFlip_Safe pans, so the same steps in the same order. The
 * frame kicked last may not be settled yet: with nothing drawn since, there was
 * no flush to do it.
 *
 * Panning in the GL task: the pan, held as ever until the last one's offset is
 * taken (PanPace). The next flush finds nothing to show and so has no pan-to-
 * kick pair for FlipLine. A program with a glFinish after every present would
 * never give it one, and without a bound PanPace holds pans that a refresh
 * measured lets go (test_ssflip: 32.8 ms a frame for 30.5). So a pair is taken
 * here until there is a bound (FLIP_LINE_TRUST pairs), 3.2 ms apart: 48 lines
 * of 64 us, the longest there are. Only after a pan in the upper half of the
 * picture: the second reading is in the picture then, too, and the pair is
 * good, or every glFinish could sleep here for nothing.
 *
 * The helper and ChangeScreenBuffer: the last switch waited for as the next
 * present would, and as long at most, then CardFlip_After asks. (FlipSm_MustWait
 * says whether one is out: with a frame ready, the buffer it left is sm.draw,
 * the only one of the three that remains.) */
void CardFlip_Finish(struct Card *k)
{
    struct CardFlip *f;
    ULONG n;

    f = k->flip;
    if (k->lost != 0 || k->pending)
        return;
    n = f->switches;
    if (f->mode != CARD_FLIP_CSB && f->helper == NULL)
    {
        f->a_valid = 0;
        PanReady(k, f);
        if (f->a_valid && f->a_line < f->a_disp / 2 && FlipLine_SafeUs(&f->line) == 0)
        {
            FlipSleep(k, 3200);
            BeamSampleB(k, f);
        }
    }
    else
    {
        FlipSm_Settled(&f->sm);
        if (f->sm.ready == NONE)
            return;
        if (FlipSm_MustWait(&f->sm))
        {
            if (f->mode == CARD_FLIP_CSB)
                CsbWaitSafe(k, f);
            else
                WaitSafe(k, f);
        }
        CardFlip_After(k);
    }
    f->finishes += f->switches - n;
}

/* --- several contexts, one Radeon (2026-12-31) ------------------------------------------------------
 *
 * The Radeon keeps its state -- the address it draws to, the scissor, the
 * stipple, the vertex program -- from one flush to the next, and a core sends
 * only what changed. So commands that run behind another card's must bring
 * the whole state (Core_Forget before the first of them was built).
 *
 * With more than one card open every flush ends with Core_Forget, and all the
 * cards' commands are whole. The gap was the card that was ALONE at its last
 * flush: what it builds from then on goes on from the state it left on the
 * Radeon. Up to 0.81 nobody told it when another card opened, drew and closed
 * before its next flush (GLBench state.contexts.left, MEASURED on Hamiller:
 * its clear and its quads were not in its buffer at all but, by the address
 * the closed screen left, in memory that was free again).
 *
 * There is one such card at most (it was the only one): card_rest. When
 * another card's commands run, its state is gone (core_gone_hook set), and:
 *
 *   - this task's own is flushed before the other card opens, in mid-frame
 *     too, and told (Card_Newcomer): it loses nothing.
 *   - another task's is left alone -- it may be building commands this very
 *     moment, and nothing here may write into its core or its buffer. It
 *     finds the hook itself: at its next glClear (Cleared, through
 *     core_gone_hook) or flush (Card_Turn), and is told if nothing is
 *     collected yet. Commands it has collected by then are run if they begin
 *     with a whole state all the same (Whole: behind a present that copies),
 *     else dropped, as when Picasso96 has moved a bitmap (card.c CardFlush
 *     2.): one batch, once for each time another program's context comes.
 *     Most often there is none: while the other context opens this one waits
 *     for card_sem at its flush, which then runs before the other's first,
 *     and is whole from there on. */
static struct Card *card_rest;      /* what this card builds goes on from its last flush's state */
static ULONG turn_flushes, turn_sent;

#define WHOLE_DW 64                 /* R2E_TclDefaults' room */
#define SENT(k) ((k)->dwords + (k)->cp_resets)      /* another number once the Radeon's state changed */

/* k's collected commands begin with every register (D_INIT: hwvalid.h; a wait
 * may come first: hangwait.c), and the context has nothing that D_INIT leaves
 * out and only Core_Forget sends again: a program's code, a fragment shader
 * (c->vp), the stipple's rows (core31.c's record, which Core31_Sprite finds) */
static BOOL Whole(const struct Card *k)
{
    struct R2Cs cs;
    ULONG buf[WHOLE_DW];
    const ULONG *p;
    ULONG i, n;

    if (k->core->vp != NULL || Core31_Sprite(k->core, 0) != NULL)
        return FALSE;
    R2Cs_InitBuffer(&cs, buf, WHOLE_DW, k->cs.swap);
    (void) R2E_TclDefaults(&cs);
    n = (ULONG) (cs.ptr - buf);
    p = k->cmd;
    if (*p == R2_OUT(&k->cs, R2_PKT0(R_WAIT_UNTIL, 0)))
        p += 2;
    if (cs.error != R2_OK || k->cs.ptr < p + n)
        return FALSE;
    for (i = 0; i < n; i++)
        if (p[i] != buf[i])
            return FALSE;
    return TRUE;
}

/* k's state is on the Radeon (NULL: nobody's) */
static void Rest(struct Card *k)
{
    card_rest = k;
    core_gone_hook = NULL;
}

/* core_gone_hook, glClear in the program's own task: most frames begin with
 * one, so that the frame is whole and not dropped */
static void Cleared(struct Core *c)
{
    Card_Obtain();
    if (card_rest != NULL && card_rest->core == c && card_rest->cs.ptr == card_rest->cmd)
    {
        Core_Forget(c);
        Rest(NULL);
    }
    Card_Release();
}

/* another card's commands ran, or the engine was reset for one */
static void Gone(void)
{
    Card_Alone = NULL;
    if (card_rest != NULL)
        core_gone_hook = Cleared;
}

/* (a flush that asks for one more meanwhile gets none: card.c CardFlush) */
void Card_Turn(struct Card *k)
{
    if (k->in_flush)
        return;
    turn_flushes = k->flushes;
    turn_sent = SENT(k);
    if (k != card_rest || core_gone_hook == NULL || k->core == NULL)
        return;
    if (k->cs.ptr == k->cmd)
        Core_Forget(k->core);
    else if (!Whole(k))
        k->drop_next = 1;
    Rest(NULL);
}

void Card_Ran(struct Card *k, ULONG users)
{
    if (k->in_flush)
        return;
    if (card_rest != k && SENT(k) != turn_sent)
        Gone();
    if (k->flushes == turn_flushes || k->core == NULL)
        return;                     /* nothing was collected */
    if (users > 1)
    {
        /* the next commands may follow another card's: whole (the
         * dropped-frame path) */
        Core_Forget(k->core);
        if (card_rest == k)
            Rest(NULL);
        return;
    }
    Rest(k);
    Card_Alone = k;
    Card_Task = SysBase->ThisTask;
}

/* Before the new card takes any memory (bitmaps may move for it). Only a
 * card this task flushed last: another task may be in the middle of a call
 * with any other. Whether the new one opens or not does no harm: the state
 * is sent once more. Left as they are, for Card_Turn: a context inside
 * glBegin, and one whose back buffer the program holds locked (mglLockBack;
 * a flush would give the lock back) with commands collected. */
void Card_Newcomer(void)
{
    struct Card *k;
    struct Rgl *r;

    k = card_rest;
    if (k == NULL || k->core == NULL || Card_Task != SysBase->ThisTask)
        return;
    r = (struct Rgl *) k->core;     /* its first member (rglint.h) */
    if (k->core->prim != CORE_NO_PRIM || (k->cs.ptr != k->cmd && r->lb_lock != 0))
        return;
    (void) Card_Flush(k, FALSE);
    Core_Forget(k->core);
    Rest(NULL);
    Card_Alone = NULL;
}

void Card_Came(struct Card *k)
{
    Card_Alone = NULL;
    if (k->cp_resets != 0)
        Gone();
}

void Card_Left(struct Card *k)
{
    if (card_rest == k)
        Rest(NULL);
    if (Card_Alone == k)
        Card_Alone = NULL;
    if (k->cp_resets != 0)
        Gone();                     /* (at the close, or it was refused after one) */
}

/* A filler, no code (2026-12-30): this object grew by 796 bytes for the depth
 * of a 32-bit screen, by 116 for supersampling with ChangeScreenBuffer, by 184
 * and 344 for glFinish and by 776 for several contexts (2026-12-31; the last two
 * together 4 more), and what is linked behind it (vprog.o, rglprog.o,
 * vpparam.o: the vertex program path) keeps its 68060 cache sets, which repeat
 * every 2 KB. tools/hot_layout.py warns when this number is wrong. */
const unsigned char CardFlip_Pad[2 * 2048 - 796 - 116 - 184 - 344 - 776 - 4] = { 0x52 };
