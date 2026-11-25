/*
 * cardwait.c -- the waits for the Radeon's fence, sleeping (2026-11-15,
 * Herald). Linked late (the Makefile's notes on code layout): card.c calls
 * it from Settle and from the waited present.
 */

#include <stddef.h>
#include <exec/types.h>
#include <exec/ports.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/dos.h>

#include "card.h"
#include "core.h"
#include "coreint.h"
#include "r2emit.h"

/* RadeonGLWaitSleep: the sleep step in us (default 500; 0: the old spin),
 * read at the card's first wait -- here rather than in card.c's OpenTimer,
 * which sits in front of CardFlush */
static void WaitSetup(struct Card *k)
{
    char flag[12];
    LONG n;
    ULONG i;
    ULONG v;

    k->wait_init = 1;
    k->wait_spin_us = 200;
    k->wait_sleep_us = 500;
    n = GetVar((STRPTR) "RadeonGLWaitSleep", (STRPTR) flag, sizeof(flag), 0);
    if (n > 0)
    {
        for (i = 0, v = 0; i < (ULONG) n && flag[i] >= '0' && flag[i] <= '9'; i++)
            v = v * 10 + (ULONG) (flag[i] - '0');
        if (i > 0)
            k->wait_sleep_us = (v > 20000) ? 20000 : v;
    }
}

/* 2026-11-15 (Herald: a priority-0 task ran only every 115-160 ms while a
 * bitmap context's presents spun for the Radeon): R2Ring_WaitFence, but
 * after wait_spin_us without the fence it sleeps on timer.device between
 * the reads (the card's request -- nothing else of it is out during a
 * flush), so the other tasks of the same priority run meanwhile.
 * wait_sleep_us 0: the plain spin. In this file of its own, linked behind
 * the hot code, and through r2ring.h only: r2ring.o and CardFlush keep their
 * places (as a static in card.c GCC put it ahead of CardFlush: +356 bytes,
 * and GLQuake 0.4% slower in the A/B of 2026-11-15). */
#define WAIT_END_US 600         /* spun before a wait's guessed end */

LONG Card_WaitFenceSleep(struct R2Ring *r, ULONG seq)
{
    struct Card *k;
    struct timerequest *t;
    ULONG start;
    ULONG gone;
    ULONG end;
    ULONG slept;
    LONG err;

    k = (struct Card *) ((UBYTE *) r - offsetof(struct Card, ring));
    /* only with this task's own timer request: SettleOthers settles the
     * card another program left running (card_running), in THIS task --
     * a DoIO on that card's request would wait for a reply that goes to
     * its owner, holding a Picasso96 lock (found 2026-11-15, before it
     * bit). Not ours: spin, as before. The setting is read after this
     * test, so in the task that opened the card (as OpenTimer did) */
    if (k->tport == NULL || k->tport->mp_SigTask != (APTR) FindTask(NULL))
        return R2Ring_WaitFence(r, seq);
    if (!k->wait_init)
        WaitSetup(k);
    if (k->wait_sleep_us == 0)
        return R2Ring_WaitFence(r, seq);
    err = R2Ring_Commit(r);
    if (err != R2_OK)
        return err;
    if (R2Ring_FenceDone(r, seq))
        return R2_OK;
    r->stats.stalls++;
    start = k->hw.clock_us(k->hw.hw);
    /* 2026-11-15 (Herald: 500 us steps are coarse at the end of a ~6 ms
     * wait): the end the last wait had is the guess -- sleep until
     * WAIT_END_US before it, spin the rest; a wait that runs far past the
     * guess sleeps again */
    end = (k->wait_last_us > WAIT_END_US) ? k->wait_last_us - WAIT_END_US : 0;
    slept = 0;
    while (!R2Ring_FenceDone(r, seq))
    {
        gone = k->hw.clock_us(k->hw.hw) - start;
        if (gone > r->timeout_us)
            return R2_ETIMEOUT;
        if (gone >= k->wait_spin_us && (gone < end || gone > end + 2 * WAIT_END_US))
        {
            t = k->treq;
            t->tr_node.io_Command = TR_ADDREQUEST;
            t->tr_time.tv_secs = 0;
            t->tr_time.tv_micro = k->wait_sleep_us;
            DoIO((struct IORequest *) t);
            k->wait_sleeps++;
            slept = 1;
        }
    }
    if (slept)
    {
        gone = k->hw.clock_us(k->hw.hw) - start;
        if (end != 0 && gone >= end)
            k->wait_spun_end++;
        k->wait_last_us = gone;
    }
    return R2_OK;
}

/* a decimal environment variable, def when unset or not a number */
static ULONG EnvNum(const char *name, ULONG def)
{
    char v[16];
    ULONG n;
    ULONG i;

    if (GetVar((STRPTR) name, (STRPTR) v, sizeof(v), 0) <= 0)
        return def;
    for (i = 0, n = 0; v[i] >= '0' && v[i] <= '9'; i++)
        n = n * 10 + (ULONG) (v[i] - '0');
    return i > 0 ? n : def;
}

/* 2026-11-25: the switches of the R200 hang's fix and of the watchdog
 * (docs/audit-2026-11-24-r200-hang.md), read at the context's open in the
 * opening task (rgl.c CreateContext; k NULL without a card). Here, behind
 * the hot code: in rgl.c they moved its hooks by 1112 bytes.
 * RadeonGLPreWait=0: the old wait inside the P96 lock (no watchdog then);
 * RadeonGLSerial=1 a line on the serial port for every hang, 2 also a
 * heartbeat; RadeonGLWatchdog=N vblanks without fence progress before the
 * vertical-blank server resets a hung engine (default 50 = 1 s on PAL, 0
 * off); RadeonGLTestWatchdog=1 (test build) lets it fire on an idle
 * engine; RadeonGLPpWait, RadeonGLPpWaitNoClean, RadeonGLPpWaitBlend and
 * RadeonGLBlendWait: the fix (r2emit.h). With RGL_PROBES also the night's
 * probes (r2emit.h, texgen.c): RadeonGLIsync=1 the 2D/3D interlock,
 * RadeonGLDcLine, RadeonGLTclFlush, RadeonGLTamDebug, RadeonGLTexgenFix,
 * RadeonGLTclWait, RadeonGLMiscWait, RadeonGLNoDedup, RadeonGLTexFlush,
 * RadeonGLTc4, RadeonGLSepBlend. */
void Card_ReadSwitches(struct Card *k)
{
    char flag[4];

    if (k != NULL)
    {
        /* RadeonGLPreWait=0: a pending frame waited for inside the P96 lock
         * only, as up to 0.18 (card.c PreSettle); the watchdog needs it */
        k->prewait = (GetVar((STRPTR) "RadeonGLPreWait", (STRPTR) flag, sizeof(flag), 0) > 0
                      && flag[0] == '0') ? 0UL : 1UL;
        k->serial = EnvNum("RadeonGLSerial", 0);
#ifdef RGL_PROBES
        Card_WdArm(k, EnvNum("RadeonGLWatchdog", 50), EnvNum("RadeonGLTestWatchdog", 0),
                   EnvNum("RadeonGLIsync", 0));
        Card_DcLine(k, EnvNum("RadeonGLDcLine", 0xff));
#else
        Card_WdArm(k, EnvNum("RadeonGLWatchdog", 50), EnvNum("RadeonGLTestWatchdog", 0), 0);
#endif
    }
    R2E_PpWait = EnvNum("RadeonGLPpWait", 4);
    R2E_BlendMtWait = EnvNum("RadeonGLBlendWait", 1);
#ifdef RGL_PROBES
    R2E_PpWaitNoClean = EnvNum("RadeonGLPpWaitNoClean", 1);
    R2E_PpWaitBlend = EnvNum("RadeonGLPpWaitBlend", 0);
    R2E_TclFlushOn = EnvNum("RadeonGLTclFlush", 0);
    R2E_TamDebug = EnvNum("RadeonGLTamDebug", 0);
    Texgen_FixUnits = EnvNum("RadeonGLTexgenFix", 0);
    R2E_TclWait = EnvNum("RadeonGLTclWait", 0);
    R2E_MiscWait = EnvNum("RadeonGLMiscWait", 0);
    R2E_NoDedup = EnvNum("RadeonGLNoDedup", 0);
    R2E_TexFlush = EnvNum("RadeonGLTexFlush", 0);
    R2E_Tc4 = EnvNum("RadeonGLTc4", 0);
    R2E_SepBlend = EnvNum("RadeonGLSepBlend", 0);
#endif
}

/* ===================================================================================
 * From card.c (2026-11-25): the staged 3D reset, the wait before a lock and
 * the vertical-blank watchdog. In card.c these 2.8 KB sat in front of
 * CardFlush.part and ToVram (GCC emits the .part clones after every
 * function of a file, and ToVram's section follows the file's code) and
 * moved both: GLQuake +0.55 % frame time (ab_r019g). Here, behind the hot
 * code, they move nothing. The register and clock helpers are card.c's,
 * repeated (card.c keeps its own copies, so its code is unchanged).
 * =================================================================================== */

#include <hardware/intbits.h>
#include <proto/timer.h>
#include "r200reg.h"

#define TIMEOUT_US    500000UL      /* as card.c's: every wait of a flush */

/* RBBM_SOFT_RESET: the 3D blocks (Linux r100 names) */
#define SOFT_RESET_SE (1UL << 2)
#define SOFT_RESET_RE (1UL << 3)
#define SOFT_RESET_PP (1UL << 4)

static ULONG Swap32(ULONG v)
{
    return ((v >> 24) & 0xffUL) | ((v >> 8) & 0xff00UL) | ((v << 8) & 0xff0000UL) | (v << 24);
}

static ULONG HwRead(struct Card *k, ULONG reg)
{
    ULONG v;

    v = *(volatile ULONG *) ((UBYTE *) k->mmio + reg);
    return k->mmio_swap ? Swap32(v) : v;
}

static void HwWrite(struct Card *k, ULONG reg, ULONG val)
{
    *(volatile ULONG *) ((UBYTE *) k->mmio + reg) = k->mmio_swap ? Swap32(val) : val;
}

/* the E clock (card.c's Ticks); ReadEClock gives its frequency too */
static ULONG w_freq = 709379;

static ULONG Ticks(void)
{
    struct EClockVal ev;

    w_freq = ReadEClock(&ev);
    return ev.ev_lo;
}

static ULONG TicksUs(ULONG t)
{
    ULONG s;
    ULONG r;
    ULONG ms;
    ULONG rest;

    s = t / w_freq;
    r = t - s * w_freq;
    ms = (r * 1000UL) / w_freq;
    rest = (r * 1000UL) - ms * w_freq;
    return s * 1000000UL + ms * 1000UL + (rest * 1000UL) / w_freq;
}

/* microseconds since the flush (or the open) began, as card.c's HwClock */
static ULONG HwClock(struct Card *k)
{
    return TicksUs(Ticks() - k->clock_base);
}


/* 2026-11-24 (DevilutionX run 5 on Hamiller: a 3D hang -- RBBM_STATUS
 * 0x83f96100, the command FIFO full, the CP stream, RB3D, SE, RE, the
 * texture units and PB busy -- survived SE|RE|PP, and the next P96 lock
 * froze the machine in Radeon.card): Reset3D goes further when that is
 * not enough. Stage 2 as Linux's r100_asic_reset (SE|RE|PP|RB, then the
 * CP), stage 3 everything the old DRM's engine reset took
 * (CP|HI|SE|RE|PP|E2|RB). The render backend and the 2D engine are
 * Radeon.card's too, but a hung engine freezes every P96 lock and with it
 * the machine. */
#define SOFT_RESET_HI (1UL << 1)
#define SOFT_RESET_E2 (1UL << 5)
#define SOFT_RESET_RB (1UL << 6)

#ifdef RGL_TESTHANG
static ULONG test_reset_from = 0;   /* the test build: stages below it count as failed */
#endif

/* bits of RBBM_SOFT_RESET held us microseconds, then cleared */
static void ResetHold(struct Card *k, ULONG bits, ULONG us)
{
    ULONG t;

    HwWrite(k, R_RBBM_SOFT_RESET, bits);
    (void) HwRead(k, R_RBBM_SOFT_RESET);
    t = HwClock(k);
    while (HwClock(k) - t < us)
        ;
    HwWrite(k, R_RBBM_SOFT_RESET, 0);
    (void) HwRead(k, R_RBBM_SOFT_RESET);
}

/* the engine idle after stage n: RBBM_STATUS noted for the log */
static BOOL ResetDone(struct Card *k, ULONG n)
{
    BOOL idle;

    idle = (BOOL) (R2Cp_WaitIdle(&k->hw, TIMEOUT_US) == R2_OK);
    k->reset_stage = n;
    k->reset_status = HwRead(k, R_RBBM_STATUS);
#ifdef RGL_TESTHANG
    if (n < test_reset_from)
        idle = FALSE;
#endif
    return idle;
}

BOOL Card_Reset3D(struct Card *k)
{
    /* 1: the 3D blocks, held 200 us, as Linux does */
    ResetHold(k, SOFT_RESET_SE | SOFT_RESET_RE | SOFT_RESET_PP, 200);
    if (ResetDone(k, 1))
        return TRUE;
    /* 2: and the render backend, then the CP (Linux r100_asic_reset) */
    ResetHold(k, SOFT_RESET_SE | SOFT_RESET_RE | SOFT_RESET_PP | SOFT_RESET_RB, 10000);
    ResetHold(k, R_SOFT_RESET_CP, 10000);
    if (ResetDone(k, 2))
        return TRUE;
    /* 3: the whole engine (the old DRM's radeon_do_engine_reset) */
    ResetHold(k, R_SOFT_RESET_CP | SOFT_RESET_HI | SOFT_RESET_SE | SOFT_RESET_RE | SOFT_RESET_PP
                 | SOFT_RESET_E2 | SOFT_RESET_RB, 10000);
    return ResetDone(k, 3);
}

/* --- the wait before a lock (2026-11-24) ------------------------------------------------ */

/* RadeonGLSerial=1: exec's RawPutChar (LVO -516, as the trace build and
 * MuForce: a busy wait at 9600 baud, ~1 ms a character) -- a line or two
 * when a frame never ended, so a serial capture shows it at once. */
static void SerialChar(ULONG c)
{
    register ULONG d0 __asm("d0") = c;
    register struct ExecBase *a6 __asm("a6") = SysBase;

    __asm__ __volatile__ ("jsr -516(%%a6)"
                          : "+d" (d0)
                          : "a" (a6)
                          : "d1", "a0", "a1", "cc", "memory");
}

static void SerialStr(const char *s)
{
    while (*s != '\0')
        SerialChar((ULONG) (UBYTE) *s++);
}

static void SerialHex(ULONG v)
{
    int i;

    for (i = 28; i >= 0; i -= 4)
        SerialChar((ULONG) (UBYTE) "0123456789abcdef"[(v >> i) & 15]);
}

/* DevilutionX's fight freeze on Hamiller (2026-11-23: the game READY for
 * 17 minutes inside glTexSubImage2D) and Pelt's (2026-11-11: the trace
 * stopped inside p96LockBitMap): a P96 lock waits for the 3D engine with
 * NO timeout (Overlap probe B), so a kicked frame that never ended froze
 * the machine inside the lock -- Settle's own 500 ms timeout runs only
 * after the lock is granted. Here, before every lock while a frame is
 * pending (RadeonGLPreWait, on unless 0): its fence, waited for outside
 * the lock (a register read, as RadeonStat reads; sleeping on timer.device
 * after ~200 us, so the other tasks run). The fence follows a WAIT_UNTIL
 * 2D/3D idle-clean (R2E_Fence): once it is there, the engine was idle and
 * the lock does not wait. This waits no longer than the lock would have.
 * When it never comes: the CP stopped and the 3D engine reset right here,
 * outside the lock (P96 cannot use a hung engine; its own wait ends with
 * the reset), the frame given up and the commands built since dropped
 * (Settle's reset path) -- a lost frame and a log line instead of a
 * frozen machine. If the reset does not bring the engine back, StopCp
 * loses the context (CARD_LOST_CP): the picture stops, the machine runs. */
#ifdef RGL_TESTHANG
static ULONG test_hang_every = 0, test_hang_mode = 1, test_hang_n = 0;
static ULONG test_hang_seq = 0;     /* the frame counted last: the first lock of its round only */

/* RadeonGLTestHang="N M" (Card_Open: the opening task's variables) */
void Card_TestHangSetup(void)
{
    char v[24];
    ULONG i;

    test_hang_every = 0;
    test_hang_mode = 1;
    test_hang_n = 0;
    if (GetVar((STRPTR) "RadeonGLTestHang", (STRPTR) v, sizeof(v), 0) <= 0)
        return;
    for (i = 0; v[i] >= '0' && v[i] <= '9'; i++)
        test_hang_every = test_hang_every * 10 + (ULONG) (v[i] - '0');
    while (v[i] == ' ')
        i++;
    if (v[i] >= '2' && v[i] <= '4')
        test_hang_mode = (ULONG) (v[i] - '0');
}
#endif

void Card_PreSettle(struct Card *k)
{
    ULONG t0;
    ULONG us;
    ULONG st;
    LONG e;
    ULONG seq;
    ULONG fired;
    ULONG i;
#ifdef RGL_TESTHANG
    ULONG inject;
#endif

    seq = k->pend_seq;
#ifdef RGL_TESTHANG
    /* The test build (RGL_DEFS=-DRGL_TESTHANG): RadeonGLTestHang="N M"
     * gives up every Nth pending frame on purpose, at the first lock of
     * its round (no lock held, as in the real case) -- the wait is for a
     * fence 4096 past it, so the real 500 ms timeout runs out; M 2 also
     * resets the 3D engine as a hung one would be (M 1: the CP stop
     * only, the engine is idle). The frame itself has finished. */
    inject = 0;
    if (test_hang_every != 0 && k->pend_seq != test_hang_seq
        && (test_hang_seq = k->pend_seq, ++test_hang_n % test_hang_every == 0))
    {
        inject = test_hang_mode;
        seq += 0x1000;
    }
    else
#endif
    if (!k->wd_fired && R2Ring_FenceDone(&k->ring, seq))
        return;
    WHERE(46, seq);
    k->pre_waits++;
    t0 = HwClock(k);
    if (k->wd_fired)
        e = R2_ETIMEOUT;            /* the watchdog gave the frame up already */
#ifdef RGL_TESTHANG
    else if (inject && k->wd_test && k->wd_on)
    {
        /* RadeonGLTestWatchdog=1: wait longer than the watchdog (3 s)
         * for the injected fence, so that the server fires first, as for
         * a task starved by a spinner */
        k->wd_kick = k->pend_seq;   /* taken up: the server keeps the injected fence */
        k->wd_seq = seq;
        for (i = 0; i < 150 && !k->wd_fired; i++)
            Delay(1);
        e = R2_ETIMEOUT;
    }
#endif
    else
        e = Card_WaitFenceSleep(&k->ring, seq);
    us = HwClock(k) - t0;
    if (us > k->pre_us_max)
        k->pre_us_max = us;
    WHERE(47, us);
    if (e == R2_OK)
        return;                     /* the lock finds the engine idle; Settle stops the CP under it */
    /* 2026-11-24, tam-1 (TaskWatch): the third hang's own recovery was
     * preempted inside StopCp's timed spin by a CON (pri 5) spinning in
     * Radeon.card's untimed wait for the hung engine -- and the server had
     * been told to keep off (wd_hold): priority inversion, the machine
     * froze (everything at pri 0 starved, the USB network too). So the
     * reset is the interrupt's job, which no task can starve: ask it for
     * one now and SLEEP until it has run (or 2 s, when the engine turns
     * out idle and the server declines); only then the bookkeeping below,
     * on an idle engine, with the server held off. */
    if (k->wd_on && !k->wd_fired)
    {
        k->wd_now = 1;
        for (i = 0; i < 100 && !k->wd_fired; i++)
            Delay(1);
        k->wd_now = 0;
    }
    k->wd_hold = 1;                 /* from here the engine is ours: the server keeps off */
    fired = k->wd_fired;            /* read after the hold: it cannot fire in between */
    st = fired ? k->wd_status : HwRead(k, R_RBBM_STATUS);
    k->hang_status = st;
    k->hangs++;
    k->pending = 0;
    if (Card_StopCp(k, (BOOL) (k->closing != 0)) && !k->closing)
        k->drop_next = 1;
    if (fired)
    {
        /* the server's stage-2 reset discarded the 3D state: as StopCp's
         * reset path */
        k->cp_resets++;
        k->reset_stage = 2;
        k->reset_status = k->wd_after;
        if (!k->closing)
        {
            Core_Forget(k->core);
            R2Chk_Reset(&k->chk);
            k->drop_next = 1;
        }
        k->reload_ucode = 1;
    }
#ifdef RGL_TESTHANG
    if (inject >= 2 && k->lost == 0 && !fired)
    {
        /* StopCp's reset path, which an idle engine does not take; M 3
         * and 4 run stages 2 and 3 as if the ones before had failed */
        k->cp_resets++;
        test_reset_from = inject - 1;
        if (!Card_Reset3D(k))
            k->lost = CARD_LOST_CP;
        test_reset_from = 0;
        if (!k->closing)
        {
            Core_Forget(k->core);
            R2Chk_Reset(&k->chk);
            k->drop_next = 1;
        }
        k->reload_ucode = 1;
    }
#endif
    WHERE(48, k->lost);
    if (k->serial)
    {
        SerialStr("RadeonGL: a frame never ended (fence ");
        SerialHex(k->pend_seq);
        SerialStr(", done ");
        SerialHex(k->ring.fence_done);
        SerialStr(", RBBM_STATUS ");
        SerialHex(st);
        SerialStr(k->lost != 0 ? "): CP stopped, the 3D reset FAILED, context lost"
                               : fired ? "): the WATCHDOG reset the 3D engine, frame dropped"
                                       : "): CP stopped, 3D engine reset, frame dropped");
        SerialStr("; reset stage ");
        SerialHex(k->reset_stage);
        SerialStr(", RBBM_STATUS after it ");
        SerialHex(k->reset_status);
        SerialStr("\n");
    }
    k->wd_fired = 0;
    k->wd_hold = 0;
}

/* 2026-11-24 (DevilutionX run 5: after a reset that failed, the game's
 * next GL call took a P96 lock, and Radeon.card waited for the hung
 * engine for ever): with the context lost, a lock first sees the engine
 * idle -- a register read with a timeout of our own (0.1 s, room for a
 * P96 blit of another task) -- tries the reset again when it is not, and
 * is refused when that fails too. The program draws nothing more but
 * keeps running and can be quit; anything else drawing on the board
 * still meets the hung engine in Radeon.card. */
BOOL Card_EngineIdle(struct Card *k)
{
    k->clock_base = Ticks();
    if (R2Cp_WaitIdle(&k->hw, 100000UL) == R2_OK)
        return TRUE;
    k->hangs++;
    if (Card_Reset3D(k))
    {
        k->cp_resets++;
        k->reload_ucode = 1;
        if (k->serial)
        {
            SerialStr("RadeonGL: the engine was still hung at a lock; reset stage ");
            SerialHex(k->reset_stage);
            SerialStr(" brought it back\n");
        }
        return TRUE;
    }
    k->hang_status = HwRead(k, R_RBBM_STATUS);
    if (k->serial)
    {
        SerialStr("RadeonGL: the engine is still hung (RBBM_STATUS ");
        SerialHex(k->hang_status);
        SerialStr("): the lock refused\n");
    }
    return FALSE;
}

/* --- the vertical-blank watchdog (branch hang-watchdog, 2026-11-24) ----------------
 * prewait (PreSettle) recovers a hung frame only when THIS task reaches its
 * next lock first. Twice tonight (GLMix 0.2, GLBench Pelt) a hang after
 * several recovered ones froze the machine with no serial line: another
 * task (a CON handler, Workbench, input.device's rendering) met the hung
 * engine in Radeon.card's untimed engine wait (0:2006-201E, from
 * rtg.library) and, above our priority, never let PreSettle run. The
 * server runs in every vertical blank (50 Hz on PAL, whatever the RTG
 * screen does) in interrupt context: while a kicked frame is pending and
 * neither PreSettle nor the flush is touching the engine, it reads the
 * fence; when the fence stands still for wd_limit vblanks and RBBM_STATUS
 * shows the engine busy, it stops the CSQ and runs the stage-2 reset
 * (SE|RE|PP|RB, then CP: tonight's 38/38) with 2 ms holds -- the spinning
 * task's wait then sees the engine idle and goes on. The task's next
 * PreSettle sees wd_fired and drops the frame as for its own reset. Only
 * register accesses and ReadEClock (interrupt-safe) here, no serial
 * output (9600 baud would hold the interrupt for 100 ms): PreSettle
 * prints the line. */
#define WD_HOLD_US 2000

static void SerialChar(ULONG c);
static void SerialStr(const char *s);
static void SerialHex(ULONG v);

ULONG Card_WdCheck(struct Card *k) __attribute__((noinline, used));
ULONG Card_WdCheck(struct Card *k)
{
    ULONG f;
    ULONG st;

    /* not k->in_flush: the flush's own PreSettle waits inside it, and that
     * wait is what a spinning task starves. While the flush touches the
     * CP, pending is 0 (PreSettle or Settle cleared it) or the frame has
     * ended (Settle after a PreSettle that found the fence done). */
    /* the diagnostics (wd-1 froze after 24 recovered hangs with no line):
     * with RadeonGLSerial=2 a '.' every 5 s shows the CPU still running;
     * with RadeonGLSerial set, an engine busy for 2 s with nothing of ours
     * pending (Radeon.card's 2D wedged by our RB reset?) is reported once
     * a stretch, straight from here (60 characters at 9600 baud: 60 ms) */
    if (k->serial >= 2 && ++k->wd_beat >= 250)
    {
        k->wd_beat = 0;
        SerialChar('.');
    }
    /* not k->closing either (2026-11-24, ham-clk-1 and ham-snd-2 froze at
     * the END of a fight: the game quit with its last frame hung, and a
     * task drawing in 2D -- Intuition for the close gadget, a console --
     * met the hung engine; Card_Close's SettleAlone/PreSettle was starved).
     * PreSettle's drop handles closing (no Core_Forget), and WdStop comes
     * only after the last frame is settled. */
    if (!k->pending || k->wd_hold || k->wd_fired || k->lost != 0)
    {
        k->wd_ticks = 0;
        if (k->serial && !k->pending && !k->wd_hold && !k->closing)
        {
            st = HwRead(k, R_RBBM_STATUS);
            if (!(st & R_RBBM_ACTIVE))
            {
                k->wd_busy = 0;
                k->wd_busy_said = 0;
            }
            else if (++k->wd_busy >= 100 && !k->wd_busy_said)
            {
                k->wd_busy_said = 1;
                SerialStr("\nRadeonGL WD: engine busy 2 s, no frame of ours pending: RBBM_STATUS ");
                SerialHex(st);
                SerialStr("\n");
            }
        }
        return 0;
    }
    f = HwRead(k, k->ring.fence_reg);
    /* a frame kicked since the last look: its fence is the one to watch
     * (2026-11-25: taken up here, no longer in the flush, whose three
     * stores moved CardFlush.part; at most one vblank later) */
    if (k->pend_seq != k->wd_kick)
    {
        k->wd_kick = k->pend_seq;
        k->wd_seq = k->pend_seq;
        k->wd_last = f;
        k->wd_ticks = 0;
        return 0;
    }
    if ((LONG) (f - k->wd_seq) >= 0)
    {
        k->wd_ticks = 0;            /* the frame ended: the task settles it */
        return 0;
    }
    if (f != k->wd_last)
    {
        k->wd_last = f;
        k->wd_ticks = 0;
        return 0;
    }
    if (++k->wd_ticks < k->wd_limit && !k->wd_now)
        return 0;
    k->wd_ticks = 0;
    k->wd_now = 0;
    st = HwRead(k, R_RBBM_STATUS);
    if (!(st & R_RBBM_ACTIVE) && !k->wd_test)
        return 0;                   /* idle: a fence late for another reason, not a hang */
    k->wd_status = st;
    HwWrite(k, R_CP_CSQ_MODE, 0);
    HwWrite(k, R_CP_CSQ_CNTL, R_CSQ_PRIDIS_INDDIS);
    ResetHold(k, SOFT_RESET_SE | SOFT_RESET_RE | SOFT_RESET_PP | SOFT_RESET_RB, WD_HOLD_US);
    ResetHold(k, R_SOFT_RESET_CP, WD_HOLD_US);
    k->wd_after = HwRead(k, R_RBBM_STATUS);
    /* 2026-11-24 night (s8-all: every probe switch on): a hang the short
     * stage 2 did not clear -- RBBM_STATUS 83f8613d after it, the same
     * frame reset again and again, the machine frozen. Escalate as
     * Reset3D does: stage 2 with its 10 ms holds, then stage 3 (the whole
     * engine, E2 and HI too; this morning's forced stage 3 left the
     * Workbench drawing). ~30 ms more in the interrupt, only then. */
    if (k->wd_after & R_RBBM_ACTIVE)
    {
        ResetHold(k, SOFT_RESET_SE | SOFT_RESET_RE | SOFT_RESET_PP | SOFT_RESET_RB, 10000);
        ResetHold(k, R_SOFT_RESET_CP, 10000);
        k->wd_after = HwRead(k, R_RBBM_STATUS);
        k->wd_stage3 += (k->wd_after & R_RBBM_ACTIVE) ? 1 : 0;
        if (k->wd_after & R_RBBM_ACTIVE)
        {
            ResetHold(k, R_SOFT_RESET_CP | SOFT_RESET_HI | SOFT_RESET_SE | SOFT_RESET_RE | SOFT_RESET_PP
                         | SOFT_RESET_E2 | SOFT_RESET_RB, 10000);
            k->wd_after = HwRead(k, R_RBBM_STATUS);
        }
    }
    k->wd_resets++;
    k->wd_fired = 1;
    if (k->serial)
    {
        /* straight away: the task's own line follows only if it runs again */
        SerialStr("\nRadeonGL WD: reset ");
        SerialHex(st);
        SerialStr(" -> ");
        SerialHex(k->wd_after);
        SerialStr("\n");
    }
    return 0;
}

/* exec's server entry: A1 = is_Data; GCC's callee-saved registers kept,
 * D0 = 0 with Z set (the chain goes on) */
void Card_WdStub(void);
__asm__(
    "\t.text\n"
    "\t.align\t2\n"
    "\t.globl\t_Card_WdStub\n"
    "_Card_WdStub:\n"
    "\tmovem.l d2-d7/a2-a6,-(sp)\n"
    "\tmove.l a1,-(sp)\n"
    "\tjsr _Card_WdCheck\n"
    "\taddq.l #4,sp\n"
    "\tmovem.l (sp)+,d2-d7/a2-a6\n"
    "\tmoveq #0,d0\n"
    "\trts\n");

static void WdStart(struct Card *k)
{
    if (k->wd_on || k->wd_limit == 0 || !k->prewait)
        return;
    k->wd_fired = 0;
    k->wd_hold = 0;
    k->wd_ticks = 0;
    k->wd_int.is_Node.ln_Type = NT_INTERRUPT;
    k->wd_int.is_Node.ln_Pri = -10;
    k->wd_int.is_Node.ln_Name = (char *) "RadeonGL watchdog";
    k->wd_int.is_Data = (APTR) k;
    k->wd_int.is_Code = (VOID (*)()) Card_WdStub;
    AddIntServer(INTB_VERTB, &k->wd_int);
    k->wd_on = 1;
}

void Card_WdStop(struct Card *k)
{
    if (!k->wd_on)
        return;
    RemIntServer(INTB_VERTB, &k->wd_int);
    k->wd_on = 0;
}

/* after the settings are read (rgl.c, once the card opened): the watchdog
 * in unless limit is 0 or prewait is off; the interlock switch */
void Card_WdArm(struct Card *k, ULONG limit, ULONG test, ULONG isync)
{
    k->wd_limit = limit;
    k->wd_test = test;
    k->isync = isync;
    WdStart(k);
}

#ifdef RGL_PROBES
/* RadeonGLDcLine (branch hang-probe): at the open, the engine idle */
void Card_DcLine(struct Card *k, ULONG line)
{
    k->dc_line = line;
    if (line > 3 || k->dc_have)
        return;
    k->dc_saved = HwRead(k, R_RB3D_DSTCACHE_MODE);
    k->dc_have = 1;
    HwWrite(k, R_RB3D_DSTCACHE_MODE, (k->dc_saved & ~0xcUL) | (line << 2));
}

/* RadeonGLIsync=1: the 2D/3D interlock while the CP runs (Radeon.card's
 * value noted once, put back at every stop) */
void Card_IsyncOn(struct Card *k)
{
    if (!k->isync)
        return;
    if (!k->isync_have)
    {
        k->isync_saved = HwRead(k, R_ISYNC_CNTL);
        k->isync_have = 1;
    }
    HwWrite(k, R_ISYNC_CNTL, 0x33UL);   /* ANY2D_IDLE3D ANY3D_IDLE2D WAIT_IDLEGUI CPSCRATCH_IDLEGUI */
}

void Card_IsyncOff(struct Card *k)
{
    if (k->isync && k->isync_have)
        HwWrite(k, R_ISYNC_CNTL, k->isync_saved);
}
#endif /* RGL_PROBES */
