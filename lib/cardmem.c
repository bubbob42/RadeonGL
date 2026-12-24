/*
 * cardmem.c -- the board's memory without a copy in fast RAM (2026-12-24,
 * Picasso96 3.7.0 on Hamiller; src/probe/bmmem.c, branch p96-mem-probe).
 *
 * Picasso96 keeps a copy in fast RAM of every screen and bitmap that it may
 * have to take off the board. For the GL screen that copy is worth nothing:
 * each frame is drawn anew. MEASURED (BmMem): a screen of 1280 x 720 x 16
 * takes 1805 KB of fast RAM, with P96SA_NoMemory 5 KB; three times as tall
 * (triple buffering) it is three times that.
 *
 * RadeonGLNoMemory, read at each open: 0 = everything with its copy, as up
 * to 0.75; else the sum of
 *   1   the GL screen (P96SA_NoMemory: Picasso96 3.6.0 or newer; an older
 *       one does not know the tag and makes the copy)
 *   2   the back buffer, colour and depth, of a GL screen (BMF_NOMEMORY:
 *       Picasso96API.library 3.10 or newer, P96 3.7.0)
 * Not set: all of them.
 *
 * What such a screen loses: behind another screen it is off the board with
 * nothing kept, and comes back with undefined contents. With triple
 * buffering it is locked at each flush, and the lock fails then: such a
 * frame counts as not drawn (as for a copied one, card.c 1c.), and the
 * program waits a little instead of spinning (Card_OffBoard).
 *
 * A BMF_NOMEMORY bitmap can be lost for good: P96 throws it away when a
 * screen needs its memory, and each lock gives 0 then; it can only be freed
 * (Picasso96API.doc). The flush that finds it so (Card_OffBoard) allocates
 * another in its place, with a copy: a board that ran short once may do so
 * again. A back buffer holds nothing that outlives a frame, so the frames
 * dropped meanwhile are the whole loss. Window and bitmap contexts keep the
 * copy: nothing says when their screen is in front again.
 *
 * Linked behind everything (RGL31_LAST in the Makefile): nothing in here
 * moves the hot code. Nothing in here runs while frames are being drawn.
 */

#include <exec/types.h>
#include <utility/tagitem.h>
#include <graphics/gfx.h>
#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <libraries/Picasso96.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/Picasso96.h>

#include "card.h"
#include "cardflip.h"               /* Rgl_LogPut */

#define SCREEN_TAGS 16

/* Picasso96.h of 3.7.0; for p96AllocBitMap only */
#ifndef BMF_NOMEMORY
#define BMF_NOMEMORY    0x10000UL   /* no copy in fast RAM */
#endif
#ifndef BMF_LOADBITMAP
#define BMF_LOADBITMAP  0x20000UL   /* on the board at once */
#endif

/* RadeonGLNoMemory, or all */
static ULONG Wanted(void)
{
    char v[12];
    ULONG n;
    ULONG i;

    if (GetVar((STRPTR) "RadeonGLNoMemory", (STRPTR) v, sizeof(v), 0) <= 0)
        return CARD_NOMEM_ALL;
    n = 0;
    for (i = 0; v[i] >= '0' && v[i] <= '9'; i++)
        n = n * 10 + (ULONG) (v[i] - '0');
    return i > 0 ? (n & CARD_NOMEM_ALL) : CARD_NOMEM_ALL;
}

/* p96OpenScreenTagList for the GL screen, without P96's copy unless that is
 * switched off -- or fails, then with it */
struct Screen *Card_OpenScreen(struct Card *k, struct TagItem *tags)
{
    struct TagItem t[SCREEN_TAGS];
    struct Screen *s;
    ULONG n;

    k->scr_nomem = 0;
    if (Wanted() & CARD_NOMEM_SCREEN)
    {
        for (n = 0; tags[n].ti_Tag != TAG_DONE && n < SCREEN_TAGS - 2; n++)
            t[n] = tags[n];
        t[n].ti_Tag = P96SA_NoMemory;   t[n].ti_Data = TRUE;
        t[n + 1].ti_Tag = TAG_DONE;     t[n + 1].ti_Data = 0;
        if (tags[n].ti_Tag == TAG_DONE)
        {
            s = p96OpenScreenTagList(t);
            if (s != NULL)
            {
                k->scr_nomem = 1;
                return s;
            }
        }
    }
    return p96OpenScreenTagList(tags);
}

/* bm is locked for a moment: is it on the board? Every lock is matched, one
 * of 0 too (card.c LockBm). No frame of ours may be pending. */
static BOOL Here(struct BitMap *bm)
{
    struct RenderInfo ri;
    LONG lock;
    BOOL here;

    ri.Memory = NULL;
    lock = p96LockBitMap(bm, (UBYTE *) &ri, sizeof(ri));
    here = (BOOL) (lock != 0 && ri.Memory != NULL && p96GetBitMapAttr(bm, P96BMA_ISONBOARD) != 0);
    p96UnlockBitMap(bm, lock);
    return here;
}

/* Bitmap i, at least bytes in rows of row bytes, a friend of the GL screen;
 * TRUE when it is on the board (nothing is kept else). copy: an ordinary
 * one. The bitmap k->b[i] had is the caller's. */
static BOOL AllocHere(struct Card *k, ULONG i, ULONG bytes, ULONG row, BOOL copy)
{
    struct BitMap *bm;
    ULONG flags;

    flags = BMF_MINPLANES;
    if (!copy)
        flags |= BMF_NOMEMORY | BMF_LOADBITMAP;
    bm = p96AllocBitMap(row / k->bpp, (bytes + row - 1) / row, k->bpp * 8, flags, k->friend, RGBFB_NONE);
    if (bm == NULL)
        return FALSE;
    if (!p96GetBitMapAttr(bm, P96BMA_ISP96) || p96GetBitMapAttr(bm, P96BMA_BYTESPERPIXEL) != k->bpp
        || !Here(bm))
    {
        p96FreeBitMap(bm);
        return FALSE;
    }
    k->b[i].bm = bm;
    k->b[i].bytes = bytes;
    k->b[i].bpp = k->bpp;
    k->b[i].p96 = 1;
    return TRUE;
}

/* May a bitmap go without its copy? which: CARD_NOMEM_* */
static BOOL MayNoMem(struct Card *k, ULONG which)
{
    return (BOOL) (k->kind == CARD_KIND_SCREEN && k->nomem_lost == 0 && (Wanted() & which) != 0
                   && (P96Base->lib_Version > 3
                       || (P96Base->lib_Version == 3 && P96Base->lib_Revision >= 10)));
}

/* The back buffer's bitmap (card.c AllocTarget, which looks whether it is on
 * the board) */
BOOL Card_AllocTarget(struct Card *k, ULONG bytes)
{
    struct CardBm *b;

    k->tgt_nomem = 0;
    if (MayNoMem(k, CARD_NOMEM_TARGET) && AllocHere(k, CARD_TARGET, bytes, CARD_ROW, FALSE))
    {
        k->tgt_nomem = 1;
        return TRUE;
    }
    /* with a copy, as card.c AllocData */
    b = &k->b[CARD_TARGET];
    b->bytes = bytes;
    b->bpp = k->bpp;
    b->p96 = 0;
    b->bm = AllocBitMap(CARD_ROW / k->bpp, (bytes + CARD_ROW - 1) / CARD_ROW,
                        GetBitMapAttr(k->friend, BMA_DEPTH), BMF_MINPLANES, k->friend);
    if (b->bm != NULL && !p96GetBitMapAttr(b->bm, P96BMA_ISP96))
    {
        FreeBitMap(b->bm);
        b->bm = NULL;
    }
    return (BOOL) (b->bm != NULL);
}

/* The GL screen is in front, a bitmap was off the board: another one with a
 * copy for each that is lost. The lost bitmap stays in its slot until there
 * is one -- a lock of it gives 0, a slot without a bitmap would crash a
 * reader. The next flush finds the new address (card.c CardFlush 2.) and
 * drops one more frame, the one after it is drawn. */
static void Replace(struct Card *k)
{
    struct BitMap *old;

    if (k->tgt_nomem && !Here(k->b[CARD_TARGET].bm))
    {
        old = k->b[CARD_TARGET].bm;
        if (AllocHere(k, CARD_TARGET, k->b[CARD_TARGET].bytes, CARD_ROW, TRUE))
        {
            p96FreeBitMap(old);
            k->tgt_nomem = 0;
            k->nomem_lost++;
        }
    }
}

/* A flush found a bitmap off the board (card.c CardFlush 1.; the frame is
 * dropped, nothing is locked). Behind another screen that is the way of a GL
 * screen without a copy: not drawn, and the program waits, as in 1c. */
void Card_OffBoard(struct Card *k)
{
    k->drop_next = 0;
    if (k->kind == CARD_KIND_SCREEN && k->scr != NULL && IntuitionBase->FirstScreen != k->scr)
    {
        k->dropped--;               /* counted on its own */
        k->hidden++;
        Delay(2);
        return;
    }
    k->offboard++;
    if (k->lost == 0 && k->kind == CARD_KIND_SCREEN)
        Replace(k);
}

void Card_MemLog(struct LogOut *f, struct Card *k)
{
    CardView_Log(f, k);
    if (k->kind != CARD_KIND_SCREEN || k->scr_intui)
        return;
    Rgl_LogPut(f, "Picasso96's copy in fast RAM (RadeonGLNoMemory): GL screen ");
    Rgl_LogPut(f, k->scr_nomem ? "none" : "kept");
    Rgl_LogPut(f, ", back buffer ");
    Rgl_LogPut(f, k->tgt_nomem ? "none" : "kept");
    if (k->nomem_lost != 0)
        Rgl_LogPut(f, " (P96 threw one without a copy off the board; replaced)");
    Rgl_LogPut(f, "\n");
}
