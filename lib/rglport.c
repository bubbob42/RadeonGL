/*
 * rglport.c -- the public port "RadeonGL" (rglport.h): how many contexts
 * draw on the Radeon, how many of them are games, and when the last flush
 * went to the card (Herald's request R3, 2026-11-13).
 *
 * Linked behind the hot code. The port lives in the library's data from
 * Back_Init to Back_Expunge; its numbers change under Forbid, so a reader
 * under Forbid sees each one whole.
 */

#include <exec/types.h>
#include <exec/ports.h>
#include <exec/nodes.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/timer.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "backend.h"
#include "core.h"
#include "coreint.h"
#include "r2ring.h"
#include "nullcard.h"
#include "card.h"
#include "rglint.h"
#include "rglport.h"
#include "rglprog.h"

extern struct Device *TimerBase;    /* card.c: set while a Radeon context is open */

static struct RglPort rgl_port;
static BOOL rgl_port_added = FALSE;

/* Once, from Back_Init. A port of that name already there (a second
 * copy of the library?) is left alone and this one not added. */
void Port_Add(void)
{
    struct MsgPort *mp;

    mp = &rgl_port.rp_Port;
    mp->mp_Node.ln_Type = NT_MSGPORT;
    mp->mp_Node.ln_Pri = 0;
    mp->mp_Node.ln_Name = (char *) RGLPORT_NAME;
    mp->mp_Flags = PA_IGNORE;
    mp->mp_SigBit = 0;
    mp->mp_SigTask = NULL;
    /* NewList by hand: the library links no amiga.lib */
    mp->mp_MsgList.lh_Head = (struct Node *) &mp->mp_MsgList.lh_Tail;
    mp->mp_MsgList.lh_Tail = NULL;
    mp->mp_MsgList.lh_TailPred = (struct Node *) &mp->mp_MsgList.lh_Head;
    mp->mp_MsgList.lh_Type = NT_MESSAGE;
    rgl_port.rp_Version = RGLPORT_VERSION;
    rgl_port.rp_Lost = 0;
    rgl_port.rp_Size = sizeof(rgl_port);
    rgl_port.rp_IdString = Back_IdString;
    rgl_port.rp_Contexts = 0;
    rgl_port.rp_ScreenContexts = 0;
    rgl_port.rp_Flushes = 0;
    rgl_port.rp_LastFlush.ev_hi = 0;
    rgl_port.rp_LastFlush.ev_lo = 0;
    rgl_port.rp_Refused = 0;
    rgl_port.rp_RefusedBy[0] = 0;
    rgl_port.rp_NCtx = 0;
    rgl_port.rp_Programs = RglProg_Iface();     /* version 3: r200shaders.library's door */
    Forbid();
    if (FindPort((STRPTR) RGLPORT_NAME) == NULL)
    {
        AddPort(mp);
        rgl_port_added = TRUE;
    }
    Permit();
}

/* From Back_Expunge (no context is left then) */
void Port_Remove(void)
{
    if (!rgl_port_added)
        return;
    RemPort(&rgl_port.rp_Port);
    rgl_port_added = FALSE;
}

/* After the context list changed: counted anew from it (rgl.c). Under
 * Forbid, or called under it (Back_ClientGone). */
static void Snapshot(void);

void Port_Count(void)
{
    struct Rgl *r;
    ULONG n;
    ULONG games;

    n = 0;
    games = 0;
    Forbid();
    for (r = rgl_list; r != NULL; r = r->next)
    {
        if (r->prio_game)
            games++;                /* 2026-12-02: the games the rule protects (rglread.c) */
        if (!r->real)
            continue;               /* the null card: nothing on the Radeon */
        n++;
    }
    rgl_port.rp_Contexts = n;
    rgl_port.rp_ScreenContexts = games;
    Snapshot();
    Permit();
}

/* --- version 2: video memory (2026-12-02, docs/concept-vram-2026-12.md) ---------------- */

static struct Rgl *snap_rgl[RGLPORT_MAXCTX];    /* rp_Ctx[i] is snap_rgl[i]'s */

/* what a context holds on the board: its target (colour + depth), ring and
 * texture heap, a screen's buffers (three with triple buffering), a
 * window's own show bitmap; a bitmap context's colour buffer is the
 * program's. The screen at its own size: supersampling doubles the target
 * alone (up to 0.77 it was counted at the target's) */
static ULONG CtxBytes(struct Rgl *r)
{
    struct Card *k;
    ULONG n;

    if (!r->real)
        return 0;
    k = &r->rad;
    n = k->b[CARD_TARGET].bytes + k->b[CARD_RING].bytes + k->b[CARD_HEAP].bytes;
    if (k->kind == CARD_KIND_SCREEN)
        n += k->show_w * k->show_h * k->bpp * (k->flip_on ? 3UL : 1UL);
    else if (k->kind == CARD_KIND_WINDOW)
        n += k->b[CARD_SCREEN].bytes;
    return n;
}

static void Fill(struct RglPortCtx *c, struct Rgl *r)
{
    ULONG i;

    for (i = 0; i < sizeof(c->rc_Name) - 1 && r->prio_name[i] != 0; i++)
        c->rc_Name[i] = r->prio_name[i];
    c->rc_Name[i] = 0;
    c->rc_Kind = (UWORD) r->kind;
    c->rc_Radeon = (UWORD) (r->real ? 1 : 0);
    c->rc_Bytes = CtxBytes(r);
    c->rc_Heap = r->core.heap.size;
    c->rc_HeapUsed = r->core.heap.used;
    c->rc_Refused = r->vram_tex;
}

/* the list anew, oldest first (under Forbid) */
static void Snapshot(void)
{
    struct Rgl *r;
    struct Rgl *v[RGLPORT_MAXCTX];
    ULONG n;
    ULONG i;

    n = 0;
    for (r = rgl_list; r != NULL && n < RGLPORT_MAXCTX; r = r->next)
        v[n++] = r;                 /* newest first in the list */
    for (i = 0; i < n; i++)
    {
        snap_rgl[i] = v[n - 1 - i];
        Fill(&rgl_port.rp_Ctx[i], snap_rgl[i]);
    }
    rgl_port.rp_NCtx = n;
}

/* its heap use now (rglread.c, every 50th frame end and at a refusal) */
void Port_Live(struct Rgl *r)
{
    ULONG i;

    Forbid();
    for (i = 0; i < rgl_port.rp_NCtx; i++)
        if (snap_rgl[i] == r)
        {
            rgl_port.rp_Ctx[i].rc_HeapUsed = r->core.heap.used;
            rgl_port.rp_Ctx[i].rc_Refused = r->vram_tex;
        }
    Permit();
}

void Port_Refused(struct Rgl *r, ULONG n)
{
    ULONG i;

    Forbid();
    rgl_port.rp_Refused += n;
    for (i = 0; i < sizeof(rgl_port.rp_RefusedBy) - 1 && r->prio_name[i] != 0; i++)
        rgl_port.rp_RefusedBy[i] = r->prio_name[i];
    rgl_port.rp_RefusedBy[i] = 0;
    Permit();
    Port_Live(r);
}

/* "GLQuake 27.0 MB, Reflector 9.2 MB" into out (the contexts on the Radeon);
 * returns their bytes together */
ULONG Port_List(char *out, ULONG len, ULONG *ours)
{
    ULONG i, j, pos, sum, mb10;
    const struct RglPortCtx *c;
    char d[12];
    int k;

    pos = 0;
    sum = 0;
    out[0] = 0;
    Forbid();
    for (i = 0; i < rgl_port.rp_NCtx; i++)
    {
        c = &rgl_port.rp_Ctx[i];
        if (!c->rc_Radeon)
            continue;
        sum += c->rc_Bytes;
        if (pos != 0 && pos + 2 < len)
        {
            out[pos++] = ',';
            out[pos++] = ' ';
        }
        for (j = 0; c->rc_Name[j] != 0 && pos + 1 < len; j++)
            out[pos++] = c->rc_Name[j];
        mb10 = (c->rc_Bytes * 10UL + (1UL << 19)) >> 20;    /* tenths of a MB */
        k = 11;
        d[k] = 0;
        d[--k] = (char) ('0' + mb10 % 10);
        d[--k] = '.';
        mb10 /= 10;
        do
        {
            d[--k] = (char) ('0' + mb10 % 10);
            mb10 /= 10;
        } while (mb10 != 0 && k > 1);
        d[--k] = ' ';
        for (j = (ULONG) k; d[j] != 0 && pos + 1 < len; j++)
            out[pos++] = d[j];
        for (j = 0; " MB"[j] != 0 && pos + 1 < len; j++)
            out[pos++] = " MB"[j];
        out[pos] = 0;
    }
    Permit();
    if (ours != NULL)
        *ours = sum;
    return sum;
}

/* Every flush to the Radeon (card.c CardFlush): a count and the time */
void Port_Flushed(void)
{
    struct EClockVal ev;

    if (TimerBase != NULL)
        (void) ReadEClock(&ev);
    else
    {
        ev.ev_hi = 0;
        ev.ev_lo = 0;
    }
    Forbid();
    rgl_port.rp_Flushes++;
    rgl_port.rp_LastFlush = ev;
    Permit();
}
