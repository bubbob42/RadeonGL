/*
 * cardheap.c -- the words when no texture heap fits on the board
 * (2026-11-18, Herald's blank cards under VRAM pressure). Linked late:
 * card.c calls it once, when a context is refused for lack of a heap.
 */

#include <exec/types.h>
#include <utility/tagitem.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <intuition/screens.h>
#include <libraries/Picasso96.h>
#include <proto/Picasso96.h>
#include <proto/intuition.h>
#include <proto/graphics.h>

#include "card.h"

/* s into why[] from *pos on, never past len - 1; why[] stays terminated */
static void Put(char *why, ULONG len, ULONG *pos, const char *s)
{
    while (*s != 0 && *pos + 1 < len)
        why[(*pos)++] = *s++;
    why[*pos] = 0;
}

/* n KB (or MB from 1024 KB on, whole) as text */
static void PutKB(char *why, ULONG len, ULONG *pos, ULONG bytes)
{
    char d[12];
    ULONG n;
    int i;

    n = bytes >> 10;
    if (n >= 1024)
        n >>= 10;
    i = 11;
    d[i] = 0;
    do
    {
        d[--i] = (char) ('0' + n % 10);
        n /= 10;
    } while (n != 0 && i > 0);
    Put(why, len, pos, &d[i]);
    Put(why, len, pos, ((bytes >> 10) >= 1024) ? " MB" : " KB");
}

/* what + " (Picasso96: 14 MB free, the largest block 1 MB)".
 * P96BD_FreeMemory and _LargestFreeMemory change
 * constantly (P96API autodoc): a picture of the moment, not a promise. */
void Card_HeapWhy(struct Card *k, char *why, ULONG whylen, const char *what)
{
    struct TagItem t[3];
    ULONG freemem;
    ULONG largest;
    ULONG pos;

    if (why == NULL || whylen == 0)
        return;
    freemem = 0;
    largest = 0;
    t[0].ti_Tag = P96BD_FreeMemory;         t[0].ti_Data = (ULONG) &freemem;
    t[1].ti_Tag = P96BD_LargestFreeMemory;  t[1].ti_Data = (ULONG) &largest;
    t[2].ti_Tag = TAG_DONE;                 t[2].ti_Data = 0;
    p96GetBoardDataTagList(k->board, t);
    pos = 0;
    why[0] = 0;
    Put(why, whylen, &pos, what);
    if (freemem != 0)
    {
        Put(why, whylen, &pos, " (Picasso96: ");
        PutKB(why, whylen, &pos, freemem);
        Put(why, whylen, &pos, " free, the largest block ");
        PutKB(why, whylen, &pos, largest);
        Put(why, whylen, &pos, ")");
    }
}

/* 2026-12-02 (docs/concept-vram-2026-12.md): the board's memory, all, free
 * and the largest free block -- a picture of the moment */
void Card_BoardMem(struct Card *k, ULONG *total, ULONG *freemem, ULONG *largest)
{
    struct TagItem t[4];

    *total = *freemem = *largest = 0;
    t[0].ti_Tag = P96BD_TotalMemory;        t[0].ti_Data = (ULONG) total;
    t[1].ti_Tag = P96BD_FreeMemory;         t[1].ti_Data = (ULONG) freemem;
    t[2].ti_Tag = P96BD_LargestFreeMemory;  t[2].ti_Data = (ULONG) largest;
    t[3].ti_Tag = TAG_DONE;                 t[3].ti_Data = 0;
    p96GetBoardDataTagList(k->board, t);
}

/* 2026-12-04, vram-experimental (docs/concept-texture-memory-2026-12.md, A;
 * the user: "picasso96 will move screens to fastram if card memory runs
 * low. so double Workbench plus a little headroom seems reasonable"). A
 * game's texture heap, RadeonGLHeapMax unset: the largest free block left
 * after twice the Workbench screen (when it is on this board) and 4 MB of
 * headroom, up to half the card; at least 0.60's 16 MB, at most 32 MB (one
 * heap bitmap of 8,192-byte rows is 4,096 rows at 32 MB: more only after
 * the measurement of how tall a bitmap Picasso96 keeps on the board, step
 * B). Called with the GL screen and its buffers already allocated, so the
 * free memory is what is left for the heap. The ladder steps down from it
 * when the board refuses. */
ULONG Card_HeapAuto(struct Card *k)
{
    ULONG total, freemem, largest, wb, reserve, top;
    struct Screen *s;
    struct BitMap *bm;
    ULONG id;

    Card_BoardMem(k, &total, &freemem, &largest);
    wb = 0;
    s = LockPubScreen(NULL);
    if (s != NULL)
    {
        id = GetVPModeID(&s->ViewPort);
        bm = s->RastPort.BitMap;
        if (id != (ULONG) INVALID_ID && p96GetModeIDAttr(id, P96IDA_ISP96)
            && p96GetModeIDAttr(id, P96IDA_BOARDNUMBER) == k->board && bm != NULL)
            wb = p96GetBitMapAttr(bm, P96BMA_BYTESPERROW) * p96GetBitMapAttr(bm, P96BMA_HEIGHT);
        UnlockPubScreen(NULL, s);
    }
    reserve = 2 * wb + (4UL << 20);
    top = (largest > reserve) ? largest - reserve : 0;
    if (total != 0 && top > total / 2)
        top = total / 2;
    /* 30, not 32: Picasso96 refuses any bitmap from 31.75 MB up on the board
     * (HeapFit 0.2 on Hamiller, 2026-12-04: 3,840 rows of 8,192 bytes ON,
     * 4,064 refused; a size cap, not a row cap) */
    if (top > (30UL << 20))
        top = 30UL << 20;
    if (top < (16UL << 20))
        top = 16UL << 20;
    top &= ~((2UL << 20) - 1);
    k->auto_total = total;
    k->auto_wb = wb;
    k->auto_largest = largest;
    k->auto_top = top;
    return top;
}
