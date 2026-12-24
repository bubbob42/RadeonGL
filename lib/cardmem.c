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
 * Not set: all of them.
 *
 * What such a screen loses: behind another screen it is off the board with
 * nothing kept, and comes back with undefined contents. With triple
 * buffering it is locked at each flush, and the lock fails then: such a
 * frame counts as not drawn (as for a copied one, card.c 1c.), and the
 * program waits a little instead of spinning (Card_OffBoard).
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
#include <proto/intuition.h>
#include <proto/Picasso96.h>

#include "card.h"
#include "cardflip.h"               /* Rgl_LogPut */

#define SCREEN_TAGS 16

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
}

void Card_MemLog(struct LogOut *f, struct Card *k)
{
    CardView_Log(f, k);
    if (k->kind != CARD_KIND_SCREEN || k->scr_intui)
        return;
    Rgl_LogPut(f, "Picasso96's copy in fast RAM (RadeonGLNoMemory): GL screen ");
    Rgl_LogPut(f, k->scr_nomem ? "none" : "kept");
    Rgl_LogPut(f, "\n");
}
