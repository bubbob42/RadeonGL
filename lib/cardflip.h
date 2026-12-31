/*
 * cardflip.h -- triple buffering for the screen kind (cardflip.c, linked
 * last; docs/concept-triple-buffering.md).
 */

#ifndef RADEONGL_CARDFLIP_H
#define RADEONGL_CARDFLIP_H

#include <exec/types.h>
#include <exec/tasks.h>
#include <dos/dosextens.h>
#include <intuition/screens.h>
#include <dos/dos.h>

#include "card.h"
#include "cardflip_sm.h"

#define CARD_FLIP_N    FLIP_N
#define CARD_FLIP_NONE FLIP_NONE

/* How the three buffers are shown (RadeonGLFlip) */
#define CARD_FLIP_PAN  1        /* one screen three times as tall, panned (the default) */
#define CARD_FLIP_CSB  2        /* ChangeScreenBuffer on an Intuition screen (=csb) */

struct CardFlip
{
    ULONG want;                 /* 3: the program asked for three buffers (or RadeonGLBuffers=3) */
    ULONG tall;                 /* the GL screen opened three times as tall (OpenGLScreen) */
    ULONG panel;                /* bytes from one third of its bitmap to the next */
    struct FlipSm sm;           /* which third is what (cardflip_sm.h) */
    ULONG next, next_gpu;       /* a present's choice for the next frame, from its lock */
    ULONG presented;            /* this flush presented (CardFlip_Present) */
    ULONG switched;             /* E clock of the last switch: the third it left is safe a refresh later */
    char why[112];              /* off: why (the log) */

    /* The pan in a helper task (2026-11-12: ScrollVPort waits ~7 ms for
     * the beam on Radeon.card -- in the game's task that cost 15%) */
    struct Card *card;          /* for the helper */
    struct Task *owner;         /* the GL task: it flushes, it waits on sig */
    struct Process *helper;     /* NULL: the pans run in the GL task */
    LONG sig;                   /* the owner's signal: a pan is done; -1 none */
    volatile ULONG asked;       /* pans asked for (a sequence) */
    volatile ULONG done;        /* ... done: ScrollVPort returned; the left third is off the display by */
                                /* the bookkeeping, on show until the next blank (cure B: beam_*) */
    volatile ULONG pan_to;      /* the third the next pan shows */
    volatile ULONG quit;        /* the helper is to end */
    volatile ULONG alive;       /* the helper runs */
    LONG helper_pri;            /* its priority against the GL task's (RadeonGLHelperPri; default -1 panning, +1 csb) */

    /* 2026-11-12, the corrected ChangeScreenBuffer way (RadeonGLFlip=csb;
     * docs/p96-changescreenbuffer-audit.md): an Intuition screen in the
     * card's mode, not CUSTOMBITMAP, its three ScreenBuffers Intuition's */
    ULONG mode;                 /* CARD_FLIP_PAN or CARD_FLIP_CSB */
    struct ScreenBuffer *sb[CARD_FLIP_N];   /* [0] SB_SCREEN_BITMAP, [1] [2] allocated by Intuition */
    struct MsgPort *sport;      /* their SafeMessages (created by the GL task; the helper takes them
                                 * over while it runs: Tim's advice, the buffer wait in the helper) */
    struct MsgPort *dport;      /* their DispMessages (the same) */
    struct Task *port_task;     /* the GL task: the ports' own signal task, */
    ULONG own_sbit;             /* ... and their own signal bits, back when the helper ends */
    ULONG own_dbit;
    LONG hsig;                  /* the helper's signal for both ports (-1: none) */
    volatile ULONG adopted;     /* the helper has the ports (it takes every message) */
    ULONG hsafe_n;              /* SafeMessage waits in the helper, */
    ULONG hsafe_us_max;         /* ... the longest (us) */
    ULONG hsafe_us_sum;
    volatile ULONG safe_out[CARD_FLIP_N];   /* a SafeMessage of that buffer's DBufInfo outstanding */
    volatile ULONG disp_out[CARD_FLIP_N];   /* ... a DispMessage */
    volatile ULONG last_shown;  /* the buffer of the last ChangeScreenBuffer that took */
    volatile ULONG csb_ok;      /* the asked switch took (FALSE: refused until given up) */
    volatile ULONG retries;     /* ChangeScreenBuffer refused, tried again */
    volatile ULONG disp_waits;  /* switches that waited for the last one's DispMessage */
    ULONG given_up;             /* switches refused for good (the bookkeeping turned back) */
    ULONG safe_forced;          /* safe waits given up after 5 s (the DBufInfo kept outstanding) */
    ULONG leaked;               /* ScreenBuffers not freed: a message never came */
    ULONG last_gpu[CARD_FLIP_N];    /* each buffer's address at its last lock */
    ULONG moved[CARD_FLIP_N];   /* ... how often it differed from the lock before */
    ULONG offboard;             /* a buffer's lock found it off the board */
    ULONG badrows;              /* a buffer's lock found rows or alignment unfit */

    /* for the log */
    ULONG switches;             /* ScrollVPort / ChangeScreenBuffer calls */
    ULONG safe_waits;           /* flushes that waited for the third the last switch left */
    ULONG on_shown;             /* frames drawn into the shown third (never, by the bookkeeping) */
    ULONG call_us_max, call_us_sum;     /* ScrollVPort's time */
    /* 2026-11-12, does the pan tear? The beam line read (read only) right
     * after each helper ScrollVPort, and CRTC_OFFSET's update-pending bit:
     * returns in the blank = a beam wait; spread out with nothing pending =
     * the offset took effect at once, mid-scan (a horizontal tear); pending
     * = latched to the next blank, the left third still on show */
    ULONG pan_in_blank;         /* ScrollVPort returned with the beam in the blank */
    ULONG pan_pending;          /* ... with the offset update still pending */
    ULONG pan_eighths[8];       /* the return lines by eighths of the displayed lines */
    ULONG wait_us_max, wait_us_sum;     /* the safe waits' */

    /* 2026-11-14, the panning tear's cure (docs/concept-panning-tear.md,
     * B; the rule: cardflip_sm.h FlipBeam_*): the third a helper pan left
     * is on show until the next blank, so the first flush that draws into
     * it lets the Radeon wait for that blank, unless one is known to have
     * passed since the pan */
    ULONG beam_left;            /* bit n = third n left by a pan, no verdict since */
    ULONG left_seq[CARD_FLIP_N];    /* ... by the pan of this number (asked) */
    ULONG beam_go;              /* this flush: CardFlip_Beam decides at the kick, */
    ULONG beam_third;           /* ... for this third */
    /* the helper's, from the pan that took the display off third n (it
     * keeps the third the display is on itself: a pan it never ran, the
     * game asking again after WaitPan's 100 ms, leaves no false record) */
    volatile ULONG h_shown;     /* the third the display was last panned onto */
    volatile ULONG h_ok[CARD_FLIP_N];       /* the beam line after the pan is a reference, */
    volatile ULONG h_line[CARD_FLIP_N];     /* ... the line, */
    volatile ULONG h_disp[CARD_FLIP_N];     /* ... the lines displayed, */
    volatile ULONG h_crtc[CARD_FLIP_N];     /* ... of CRTC (0) or CRTC2 (1), */
    volatile ULONG h_ticks[CARD_FLIP_N];    /* ... and the E clock after the read */
    ULONG ref_line;             /* this flush's verdict: the reference, */
    ULONG pan_ticks;            /* ... its pan's E clock (no earlier than the register write) */
    ULONG beam_pkt[4];          /* the Radeon's wait (R2E_WaitVline), in the ring's byte order, */
    ULONG pkt_ok;               /* ... built and through the checker for */
    ULONG pkt_crtc, pkt_disp;   /* ... this CRTC and these lines */
    /* for the log */
    ULONG beam_waits;           /* flushes the Radeon waited for the blank */
    ULONG beam_passed;          /* no wait: a blank had passed since the pan (by the beam) */
    ULONG beam_aged;            /* no wait: the pan was a refresh period old */
    ULONG beam_late;            /* the helper's line was no reference (in the blank or its last */
                                /* FLIP_BEAM_GUARD lines, or no CRTC): polled for one */
    ULONG beam_polls;           /* ... 1 ms sleeps of those polls */
    ULONG beam_timed;           /* the 68k waited out the refresh period instead (no reference, */
                                /* no CRTC, the wait refused) */
    ULONG beam_refused;         /* the Radeon's wait did not pass the checker */
    ULONG beam_out;             /* the pan had not come back (WaitPan's 100 ms): no verdict */
    ULONG beam_mode;            /* at the kick the CRTC's mode was another (or none): no wait */
    ULONG beam_odd;             /* at the kick a line no counter gives: waited */
    volatile ULONG pan_cmp;     /* pans whose CRTC(2)_OFFSET was compared (a CRTC was on) */
    volatile ULONG pan_same;    /* ... unchanged when ScrollVPort returned (the write is not in the */
                                /* call: the rule's premise fails) */
    volatile ULONG pan_crtc;    /* the last compared pan's CRTC (0, 1 = CRTC2), */
    volatile ULONG pan_off0, pan_off1;  /* ... its offset before and after, */
    volatile ULONG pan_cntl;    /* ... and its OFFSET_CNTL after */

    /* 2026-11-14, step R1 (docs/step-r-design.md): without a helper the GL
     * task pans at the flush's start, once the engine is idle. Appended
     * here: card.c reads only panel and sm.draw, card.o stays as it was */
    struct FlipLine line;       /* the beam's line time, an upper bound (R1: the log only) */
    ULONG a_valid;              /* this flush's pan read the beam: the kick reads it again */
    ULONG a_line, a_ticks;      /* ... that line (sample A when in the picture), the E clock before it */
    ULONG a_crtc, a_disp, a_vtot, a_htot;   /* ... in this mode */
    ULONG last_left;            /* the third this flush's pan left: its record may take the kick's line */
    volatile ULONG bn_left;     /* BeamNote filed a record with a good read for this third, or NONE */
    volatile ULONG h_vtot[CARD_FLIP_N];     /* a record's total lines */
    volatile ULONG h_htot[CARD_FLIP_N];     /* ... and CRTC(2)_H_TOTAL_DISP */
    /* for the log */
    ULONG fin_lock;             /* the last frame settled already (a heap lock, a waited flush, none) */
    ULONG fin_fence;            /* ... its fence had passed */
    ULONG fence_waits;          /* ... the GL task slept for its fence */
    ULONG fence_sleeps;         /* ... 1 ms sleeps */
    ULONG fence_us_max, fence_us_sum;
    ULONG fence_gaveup;         /* ... 100 ms and still not done: no pan this flush */
    ULONG pan_hidden;           /* a pan due while the GL screen was behind another: not made */
    ULONG pan_cp_off, pan_cp_off_us;    /* ScrollVPort with the CP stopped: calls, us summed */
    ULONG pan_cp_on, pan_cp_on_us;      /* ... with the CP left running, idle */
    ULONG ref_kick;             /* a record's reference taken at the kick (the pan's line was none) */
    ULONG beam_refresh;         /* step R2: no wait, a refresh measured from the beam had gone by */
    ULONG line_samples, line_resets;
    ULONG rest_n, rest_us_min, rest_us_sum;  /* a left third, the pan to the kick into it */
    ULONG pred[3];              /* the line predicted at the kick from sample A: within 32, 128, more */
    ULONG pace_waits;           /* pans held until the last pan's offset was taken (faster than the refresh) */
    ULONG pace_sleeps;          /* ... 1 ms sleeps */
    ULONG pace_gaveup;          /* ... CF_PACE_SLEEPS and still not known: panned anyway */
    ULONG pace_samples;         /* ... line-time pairs their reads gave FlipLine (no bound yet) */

    /* 2026-12-28, supersampling with panning, 2026-12-30 with
     * ChangeScreenBuffer too (card.h CARD_FLIP_RESOLVE): sm.draw is the third
     * (the screen buffer) the present filters the doubled back buffer into,
     * not the core's target. Appended, as step R's */
    ULONG swap;                 /* the flush about to come carries the present (rglss.c) */
    ULONG resolves;             /* presents filtered into a third or buffer (the log) */

    /* 2026-12-30: the last Intuition screen asked for (CardFlip_CsbDepth) */
    ULONG csb_depth;            /* its SA_Depth, 0: none yet */
    ULONG csb_max;              /* the mode's DimensionInfo.MaxDepth, 0: not known */
    ULONG rows;                 /* bytes a row of the thirds or buffers (k->pitch is the */
                                /* target's: supersampled the doubled back buffer's) */
    /* 2026-12-31 */
    ULONG finishes;             /* switches CardFlip_Finish made (the log) */
};

/* mglChooseNumberOfBuffers: the next screen context's wish (reset when a
 * card that opened closes) */
extern ULONG Card_Buffers;

/* OpenGLScreen, before the screen opens: TRUE = open an Intuition screen
 * in the card's mode for ChangeScreenBuffer (three buffers asked for and
 * RadeonGLFlip=csb); CsbFailed: it did not open as needed, the Picasso96
 * screen and the copy path follow */
BOOL CardFlip_Csb(struct Card *k);
/* ... the SA_Depth for a screen in mode id */
ULONG CardFlip_CsbDepth(struct Card *k, ULONG id);
void CardFlip_CsbFailed(struct Card *k, const char *why);

/* The program's buffering wish (RadeonGLBuffers or mglChooseNumberOfBuffers,
 * RadeonGLFlip) differs from what the GL screen does now: a resize to the
 * same size reopens it (2026-11-12, a live switch from the program's menu) */
BOOL CardFlip_Changed(struct Card *k);          /* rglss.c: a supersampled screen too */
BOOL CardFlip_ChangedBase(struct Card *k);

/* ChangeScreenBuffer buffers on the GL screen now: card.c frees them
 * (CardFlip_Unbuffer) after the input window and before the screen closes */
BOOL CardFlip_Switching(struct Card *k);
/* OpenGLScreen, before the screen opens: TRUE = open it three times as
 * tall, the display clipped to the top third (the program asked for three
 * buffers); TallFailed: that open failed, the normal one follows */
BOOL CardFlip_Tall(struct Card *k);
void CardFlip_TallFailed(struct Card *k);
/* The GL screen just opened: if it is the tall one and suits the Radeon,
 * k->flip_on and k->pitch (its rows); anything else leaves the copy path.
 * Base takes k->width and height for the screen's: rglss.c doubles them for
 * supersampling after it */
void CardFlip_Open(struct Card *k);                          /* rglss.c, then: */
void CardFlip_OpenBase(struct Card *k);
/* The GL screen goes (resize, close): the display back on the top third,
 * k->flip_on 0 */
void CardFlip_Unbuffer(struct Card *k);
/* Card_Close: everything */
void CardFlip_Free(struct Card *k);

/* The flush (card.c CardFlush). Safe: before anything -- panning without
 * the helper (step R), the frame the last flush kicked shown once the
 * engine is idle (the GL task may sleep for its fence, 1 ms steps, 100 at
 * most); with the helper, the third drawn into off the display by the
 * bookkeeping -- and, for a third a pan left (cure B), the beam's
 * reference for Beam: may sleep on timer.device, 1 ms polls for a
 * reference, at most 8, or without a beam the rest of FLIP_BEAM_AGED_US. Settled: in the lock, after the last frame was
 * settled. Present: in the lock, the frame's end and the next frame's
 * third. After: after the unlock, the next frame retargeted and the
 * finished frame shown.
 * Supersampled (CARD_FLIP_RESOLVE) only the present's flush draws into the
 * third: Safe waits for it, and prepares Beam, in that flush alone; Present
 * filters the back buffer into it first; After retargets nothing (switching
 * it hands the next flush the next screen buffer to lock). Held: switching,
 * sm.draw may not be drawn into (its SafeMessage is out, or it is on show
 * since a switch was refused for good): no resolve. */
void CardFlip_Safe(struct Card *k);
void CardFlip_Settled(struct Card *k);
void CardFlip_Present(struct Card *k);          /* rglss.c, then: */
void CardFlip_PresentBase(struct Card *k);      /* cardflip.c */
BOOL CardFlip_Held(struct Card *k);
void CardFlip_After(struct Card *k);
/* glFinish (rglss.c), the Radeon idle, in the same hold of card_sem: the frame
 * presented last shown, though no flush may follow. Waits for the pan before
 * it to be taken (a refresh), or for that switch, 5 s at most */
void CardFlip_Finish(struct Card *k);
/* Beam: in the lock, right before the frame's commands go into the ring.
 * Acts on Safe's preparation only: a flush that draws into a third a pan
 * left while the beam has not been through a blank since puts the
 * Radeon's wait for the blank first (four dwords, committed to the CP at
 * once; the 68k does not wait here) -- if the CRTC still shows the mode
 * the wait was built for (read here, in the lock) */
void CardFlip_Beam(struct Card *k);

/* The GL screen is about to close (resize): no pan in flight */
void CardFlip_Quiet(struct Card *k);

/* The log's lines (rgl.c WriteCardLog) */
/* (rgl.c's delete log: a 4 KB buffer, one Write per 4 KB) */
struct LogOut;
void Rgl_LogPut(struct LogOut *f, const char *s);
struct Core;
void Rgl_LineNow(struct Core *c, const char *s);        /* rgl31.c: into the program's log at once */
ULONG Rgl_TexLost(struct Core *c, ULONG *back);         /* rgl31.c: textures lost so far; loaded again */
void Rgl_HeapLoss(struct Core *c, BOOL another);        /* rgl31.c: the texture heap is gone; another: replaced */
void CardFlip_Log(struct LogOut *f, struct Card *k);         /* rglss.c, then: */
void CardFlip_LogBase(struct LogOut *f, struct Card *k);

#endif /* RADEONGL_CARDFLIP_H */
