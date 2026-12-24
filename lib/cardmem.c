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
 *   4   the texture heap of a GL screen, likewise -- if the board has room
 *       to spare (below)
 * Not set: 3, the screen and the back buffer -- what they lose the next
 * frame draws again. The texture heap is for whoever asks for it (7): what
 * it loses only the program can give back. A program that knows how sets
 * the variable for itself (SetVar, a local one: GetVar looks there before
 * ENV:) before mglCreateContext.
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
 * again -- or, where fast RAM has no room for one, without (Another). A back
 * buffer holds nothing that outlives a frame, so the frames dropped
 * meanwhile are the whole loss. Window and bitmap contexts keep the
 * copy: nothing says when their screen is in front again.
 *
 * The texture heap is another matter: its textures are the program's, and
 * nobody else has them. (Copies of our own at each upload cost GLQuake 6 to
 * 11 %, branch vram-experimental.) So it goes without P96's copy only where
 * a loss is unlikely: beside it the board must keep a free block of two
 * Workbench screens and 4 MB. MEASURED (BmMem PURGE): with a full board P96
 * takes a screen that has a copy off first. Is the heap lost all the same,
 * another one with a copy takes its place at the next flush in front, or at
 * the next upload: every texture is grey until the program loads it anew,
 * later uploads work, glGetError says GL_OUT_OF_MEMORY once, and the log
 * says what happened.
 *
 * MEASURED (GLQuake on Hamiller, 2026-12-24): the copy of a 30 MB heap wants
 * 30 MB of fast RAM IN ONE PIECE. 72 MB were free, the largest piece had 25:
 * every try failed, took 0.2 s, and GLQuake drew into nothing for ever. So
 * AvailMem is asked first, a try that failed is not repeated for two
 * seconds, and what cannot be had is said: GL_OUT_OF_MEMORY at each upload
 * and, after a second without a frame, at each flush; a line in the log at
 * once. (Drawing without the textures is no way out: the vertices and
 * indices are in the heap as well.)
 *
 * Linked behind everything (RGL31_LAST in the Makefile): nothing in here
 * moves the hot code. Nothing in here runs while frames are being drawn.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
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
#include "core.h"

#define SCREEN_TAGS 16
#define HEAP_ROW    8192UL              /* the heap's rows (card.c HeapTry) */
#define HEAP_MAX    (30UL << 20)        /* P96 puts no larger bitmap on the board */
#define HEAP_SPARE  (4UL << 20)
#define FAST_SPARE  (1UL << 20)         /* fast RAM a copy must leave in its piece */
#define TRY_AGAIN   100UL               /* 1/50 s between two tries that failed */
#define STUCK       50UL                /* 1/50 s of dropped flushes until it is said */
#define HEAP_GREY   0xBFBFBFBFUL        /* a lost heap: light grey, and a harmless float */

/* Picasso96.h of 3.7.0; for p96AllocBitMap only */
#ifndef BMF_NOMEMORY
#define BMF_NOMEMORY    0x10000UL   /* no copy in fast RAM */
#endif
#ifndef BMF_LOADBITMAP
#define BMF_LOADBITMAP  0x20000UL   /* on the board at once */
#endif

/* RadeonGLNoMemory, or the parts whose loss nobody sees */
static ULONG Wanted(void)
{
    char v[12];
    ULONG n;
    ULONG i;

    if (GetVar((STRPTR) "RadeonGLNoMemory", (STRPTR) v, sizeof(v), 0) <= 0)
        return CARD_NOMEM_DEFAULT;
    n = 0;
    for (i = 0; v[i] >= '0' && v[i] <= '9'; i++)
        n = n * 10 + (ULONG) (v[i] - '0');
    return i > 0 ? (n & CARD_NOMEM_ALL) : CARD_NOMEM_DEFAULT;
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
    return (BOOL) (k->kind == CARD_KIND_SCREEN && (Wanted() & which) != 0
                   && (P96Base->lib_Version > 3
                       || (P96Base->lib_Version == 3 && P96Base->lib_Revision >= 10)));
}

/* The back buffer's bitmap (card.c AllocTarget, which looks whether it is on
 * the board) */
BOOL Card_AllocTarget(struct Card *k, ULONG bytes)
{
    struct CardBm *b;
    struct BitMap *bm;
    BOOL may;

    k->tgt_nomem = 0;
    k->tgt_failed = 0;
    may = MayNoMem(k, CARD_NOMEM_TARGET);
    if (may && k->nomem_lost == 0 && AllocHere(k, CARD_TARGET, bytes, CARD_ROW, FALSE))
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
    /* a resize after a loss, and no copy to be had: without one */
    if (may && k->nomem_lost != 0 && (b->bm == NULL || !Here(b->bm)))
    {
        bm = b->bm;
        if (AllocHere(k, CARD_TARGET, bytes, CARD_ROW, FALSE))
        {
            if (bm != NULL)
                FreeBitMap(bm);
            k->tgt_nomem = 1;
        }
    }
    return (BOOL) (b->bm != NULL);
}

/* The texture heap without a copy: k->heap_top bytes (30 MB at most), if the
 * board keeps room for others beside it. FALSE: card.c OpenRest goes its
 * old ways, with a copy. */
BOOL Card_HeapNoMem(struct Card *k)
{
    struct Screen *wb;
    struct BitMap *bm;
    ULONG size;
    ULONG room;
    ULONG total;
    ULONG freemem;
    ULONG largest;

    k->heap_nomem = CARD_HEAPMEM_COPY;
    if (Card_HeapNarrow || k->nomem_lost != 0 || !MayNoMem(k, CARD_NOMEM_HEAP))
        return FALSE;
    room = HEAP_SPARE;
    wb = LockPubScreen(NULL);
    if (wb != NULL)
    {
        bm = wb->RastPort.BitMap;
        if (p96GetBitMapAttr(bm, P96BMA_ISP96))
            room += 2 * p96GetBitMapAttr(bm, P96BMA_BYTESPERROW) * p96GetBitMapAttr(bm, P96BMA_HEIGHT);
        UnlockPubScreen(NULL, wb);
    }
    size = (k->heap_top > HEAP_MAX) ? HEAP_MAX : k->heap_top;
    /* nothing may have to go for it: that could be our own back buffer */
    Card_BoardMem(k, &total, &freemem, &largest);
    k->heap_room = largest >> 10;
    if (largest < size + HEAP_ROW || freemem < size + HEAP_ROW + room)
    {
        k->heap_nomem = CARD_HEAPMEM_TIGHT;
        return FALSE;
    }
    if (!AllocHere(k, CARD_HEAP, size + HEAP_ROW, HEAP_ROW, FALSE))
        return FALSE;
    Card_BoardMem(k, &total, &freemem, &largest);
    k->heap_room = largest >> 10;
    if (largest < room)
    {
        p96FreeBitMap(k->b[CARD_HEAP].bm);
        k->b[CARD_HEAP].bm = NULL;
        k->heap_nomem = CARD_HEAPMEM_TIGHT;
        return FALSE;
    }
    if (k->heap_try_n < CARD_HEAP_TRIES)
        k->heap_try[k->heap_try_n++] = (UBYTE) (((size >> 20) << 3) | (CARD_HEAP_WIDE << 1) | 1);
    k->heap_size = size;
    k->heap_way = CARD_HEAP_WIDE;
    k->heap_nomem = CARD_HEAPMEM_NONE;
    return TRUE;
}

/* --- after a loss ------------------------------------------------------------ */

/* 1/50 s, never 0 */
static ULONG Now(void)
{
    struct DateStamp d;

    DateStamp(&d);
    return (((ULONG) d.ds_Days * 1440UL + (ULONG) d.ds_Minute) * 3000UL + (ULONG) d.ds_Tick) | 1UL;
}

/* A try that failed at failed (0: none did): time for the next? A failing
 * p96AllocBitMap of 30 MB took 0.2 s, and several flushes make a frame. */
static BOOL Due(ULONG failed)
{
    return (BOOL) (failed == 0 || Now() - failed >= TRY_AGAIN);
}

static BOOL InFront(struct Card *k)
{
    return (BOOL) (k->scr != NULL && IntuitionBase->FirstScreen == k->scr);
}

/* Bitmap i, one without a copy, is lost: another in its place. With a copy
 * if fast RAM has the piece for it (it may lie there then, off the board);
 * else without one again, on the board -- P96 makes room there for a bitmap
 * whose screen is in front, and only then. The lost one stays in its slot
 * until there is another: a lock of it gives 0, a slot without a bitmap
 * would crash a reader. FALSE: nothing to be had now. */
static BOOL Another(struct Card *k, ULONG i, ULONG row, ULONG *failed, BOOL *copy)
{
    struct BitMap *old;
    struct BitMap *bm;
    ULONG rows;

    old = k->b[i].bm;
    rows = (k->b[i].bytes + row - 1) / row;
    *copy = (BOOL) (AvailMem(MEMF_FAST | MEMF_LARGEST) >= rows * row + FAST_SPARE);
    if ((!*copy && !InFront(k)) || !Due(*failed))
        return FALSE;
    bm = NULL;
    if (*copy)
        bm = p96AllocBitMap(row / k->bpp, rows, k->bpp * 8, BMF_MINPLANES, k->friend, RGBFB_NONE);
    if (bm != NULL
        && (!p96GetBitMapAttr(bm, P96BMA_ISP96) || p96GetBitMapAttr(bm, P96BMA_BYTESPERPIXEL) != k->bpp))
    {
        p96FreeBitMap(bm);
        bm = NULL;
    }
    if (bm != NULL)
    {
        k->b[i].bm = bm;
        k->b[i].p96 = 1;
    }
    else
    {
        *copy = FALSE;
        if (!InFront(k) || !AllocHere(k, i, k->b[i].bytes, row, FALSE))
        {
            *failed = Now();
            return FALSE;
        }
    }
    p96FreeBitMap(old);
    *failed = 0;
    k->nomem_lost++;
    return TRUE;
}

/* Bitmap i has a copy and is off the board; the GL screen is in front: a
 * blit from the screen moves it there, as card.c's AllocHeapScreen does with
 * a new one. One pixel, the bitmap's last: the target, the ring and the heap
 * end before it (each has 4 KB or a row to spare for its alignment,
 * Align4k). */
static void PullBack(struct Card *k, ULONG i, ULONG *failed)
{
    struct BitMap *bm;

    bm = k->b[i].bm;
    if (bm == NULL || Here(bm) || !Due(*failed))
        return;
    BltBitMap(k->friend, 0, 0, bm, (WORD) (p96GetBitMapAttr(bm, P96BMA_WIDTH) - 1),
              (WORD) (p96GetBitMapAttr(bm, P96BMA_HEIGHT) - 1), 1, 1, 0xc0, 0xff, NULL);
    WaitBlit();
    if (Here(bm))
    {
        *failed = 0;
        k->pulled++;
    }
    else
        *failed = Now();
}

/* The texture heap, if it is lost: another one, all grey. With a copy it may
 * lie in fast RAM (another screen in front): an upload can write it there, a
 * flush wants it on the board. TRUE: there is a new one. Called with nothing
 * locked. */
static BOOL HeapLost(struct Card *k)
{
    struct RenderInfo ri;
    struct RastPort rp;
    struct BitMap *bm;
    ULONG gpu;
    LONG lock;
    BOOL copy;

    if (k->heap_nomem != CARD_HEAPMEM_NONE || k->lost != 0 || Here(k->b[CARD_HEAP].bm))
        return FALSE;
    if (!Another(k, CARD_HEAP, HEAP_ROW, &k->heap_failed, &copy))
    {
        Rgl_HeapLoss(k->core, FALSE);
        return FALSE;
    }
    k->heap_nomem = copy ? CARD_HEAPMEM_LOST : CARD_HEAPMEM_NONE;
    k->heap_losses++;
    bm = k->b[CARD_HEAP].bm;
    InitRastPort(&rp);
    rp.BitMap = bm;
    p96RectFill(&rp, 0, 0, (UWORD) (p96GetBitMapAttr(bm, P96BMA_WIDTH) - 1),
                (UWORD) (p96GetBitMapAttr(bm, P96BMA_HEIGHT) - 1), HEAP_GREY);
    WaitBlit();
    if (copy && InFront(k) && !Here(bm))
    {
        /* a blit from the board moves it there (card.c AllocHeapScreen) */
        BltBitMap(k->friend, 0, 0, bm, 0, 0, 1, 1, 0xc0, 0xff, NULL);
        WaitBlit();
    }
    /* 4 KB aligned on the board, as at the open. An address in fast RAM says
     * nothing: P96 puts a bitmap on the board on 32 bytes at least, which is
     * what the textures need (card.c CardFlush 2.) */
    k->heap_delta = 0;
    ri.Memory = NULL;
    lock = p96LockBitMap(bm, (UBYTE *) &ri, sizeof(ri));
    if (lock != 0 && ri.Memory != NULL && p96GetBitMapAttr(bm, P96BMA_ISONBOARD))
    {
        gpu = k->fb_start + ((ULONG) ri.Memory - (ULONG) k->membase) % k->ap_size;
        k->heap_delta = ((gpu + 4095UL) & ~4095UL) - gpu;
    }
    p96UnlockBitMap(bm, lock);
    k->drop_next = 1;               /* the commands and the stream belong to the lost one */
    Rgl_HeapLoss(k->core, TRUE);
    Core_Error(k->core, GL_OUT_OF_MEMORY);
    return TRUE;
}

/* s behind what is in why[], never past len - 1 */
static void Add(char *why, ULONG len, const char *s)
{
    ULONG n;

    for (n = 0; n < len && why[n] != 0; n++)
        ;
    while (*s != 0 && n + 1 < len)
        why[n++] = *s++;
    if (n < len)
        why[n] = 0;
}

static void AddU(char *why, ULONG len, ULONG v)
{
    char d[12];
    ULONG n;

    n = sizeof(d) - 1;
    d[n] = 0;
    do
    {
        d[--n] = (char) ('0' + v % 10);
        v /= 10;
    } while (v != 0);
    Add(why, len, &d[n]);
}

/* Nothing can be drawn, or an upload went nowhere: a line in the log, once
 * and at once -- the program may never get to its end */
static void Say(struct Card *k)
{
    char t[280];
    ULONG total;
    ULONG freemem;
    ULONG largest;

    if (k->off_said)
        return;
    k->off_said = 1;
    t[0] = 0;
    Card_BoardMem(k, &total, &freemem, &largest);
    if (k->heap_nomem == CARD_HEAPMEM_NONE && !Here(k->b[CARD_HEAP].bm))
    {
        Add(t, sizeof(t), "the texture heap is lost and there is no room for another: ");
        AddU(t, sizeof(t), k->b[CARD_HEAP].bytes >> 10);
        Add(t, sizeof(t), " KB in one piece wanted, fast RAM has ");
        AddU(t, sizeof(t), AvailMem(MEMF_FAST | MEMF_LARGEST) >> 10);
        Add(t, sizeof(t), " KB, the board ");
    }
    else
        Add(t, sizeof(t), "Picasso96 keeps a bitmap of the GL screen off the board, whose largest free piece has ");
    AddU(t, sizeof(t), largest >> 10);
    Add(t, sizeof(t), " KB. Nothing is drawn until that changes, textures loaded meanwhile may be lost\n");
    Rgl_LineNow(k->core, t);
}

/* An upload found the heap gone (card.c Card_VramBegin): TRUE when there is
 * another one to write into. Else the texels go nowhere, and glGetError says
 * so after each such call. */
BOOL Card_HeapAgain(struct Card *k)
{
    if (HeapLost(k))
        return TRUE;
    if (k->lost == 0)
    {
        Core_Error(k->core, GL_OUT_OF_MEMORY);
        Say(k);
    }
    return FALSE;
}

/* The back buffer, if it is lost: another one. The next flush finds the new
 * address (card.c CardFlush 2.) and drops one more frame, the one after it is
 * drawn. At the open too: the heap's tries (OpenRest) may have thrown it off
 * a tight board. */
void Card_TargetAgain(struct Card *k)
{
    BOOL copy;

    if (!k->tgt_nomem || Here(k->b[CARD_TARGET].bm)
        || !Another(k, CARD_TARGET, CARD_ROW, &k->tgt_failed, &copy))
        return;
    k->tgt_nomem = copy ? 0UL : 1UL;
    if (copy && InFront(k))
        PullBack(k, CARD_TARGET, &k->tgt_failed);
}

/* A flush found a bitmap off the board (card.c CardFlush 1.; the frame is
 * dropped, nothing is locked). Behind another screen that is the way of a GL
 * screen without a copy: not drawn, and the program waits, as in 1c. */
void Card_OffBoard(struct Card *k)
{
    ULONG now;

    k->drop_next = 0;
    if (k->kind == CARD_KIND_SCREEN && k->scr != NULL && !InFront(k))
    {
        k->dropped--;               /* counted on its own */
        k->hidden++;
        Delay(2);
        return;
    }
    k->offboard++;
    if (k->lost != 0 || k->kind != CARD_KIND_SCREEN)
        return;
    Card_TargetAgain(k);
    (void) HeapLost(k);
    if (!k->tgt_nomem)
        PullBack(k, CARD_TARGET, &k->tgt_failed);
    PullBack(k, CARD_RING, &k->tgt_failed);
    if (k->heap_nomem != CARD_HEAPMEM_NONE)
        PullBack(k, CARD_HEAP, &k->heap_failed);
    now = Now();
    if (k->off_since == 0 || k->flushes != k->off_last + 1)
        k->off_since = now;         /* the first one in a row */
    k->off_last = k->flushes;
    if (now - k->off_since < STUCK)
        Delay(1);                   /* not back at once: no spinning */
    else
    {
        Core_Error(k->core, GL_OUT_OF_MEMORY);
        Say(k);
        Delay(4);
    }
}

void Card_MemLog(struct LogOut *f, struct Card *k)
{
    char n[280];
    ULONG back;

    CardView_Log(f, k);
    if (k->kind != CARD_KIND_SCREEN)
        return;
    Rgl_LogPut(f, "Picasso96's copy in fast RAM (RadeonGLNoMemory): GL screen ");
    Rgl_LogPut(f, k->scr_intui ? "Intuition's" : k->scr_nomem ? "none" : "kept");
    Rgl_LogPut(f, ", back buffer ");
    Rgl_LogPut(f, k->tgt_nomem ? "none" : "kept");
    Rgl_LogPut(f, ", texture heap ");
    Rgl_LogPut(f, k->heap_nomem == CARD_HEAPMEM_NONE ? "none"
                  : k->heap_nomem == CARD_HEAPMEM_TIGHT ? "kept (too little room on the board)"
                  : "kept");
    n[0] = 0;
    if (k->nomem_lost != 0)
    {
        Add(n, sizeof(n), "; bitmaps without one that P96 threw away, replaced: ");
        AddU(n, sizeof(n), k->nomem_lost);
    }
    if (k->heap_losses != 0)
    {
        Add(n, sizeof(n), ", texture heaps among them: ");
        AddU(n, sizeof(n), k->heap_losses);
        Add(n, sizeof(n), " -- THE TEXTURES IN THEM ARE LOST (");
        AddU(n, sizeof(n), Rgl_TexLost(k->core, &back));
        Add(n, sizeof(n), ", loaded again by the program: ");
        AddU(n, sizeof(n), back);
        Add(n, sizeof(n), ")");
    }
    if (k->heap_failed != 0)
        Add(n, sizeof(n), "; at the end the texture heap was off the board, WITH NO ROOM FOR IT");
    Rgl_LogPut(f, n);
    if (k->pulled != 0)
        Rgl_LogPut(f, "; bitmaps with one asked back onto the board");
    Rgl_LogPut(f, "\n");
}

/* Why a bitmap's format cannot take GL: its format named (the A4000D's
 * 24-bit Workbench, 2026-11-07, was the first one refused). Here since
 * 2026-12-24: what card.c lost in front of CardFlush makes room for the
 * calls into this file (Card_LayoutPad). */
void Card_FormatWhy(char *why, ULONG len, const char *whose, struct BitMap *bm)
{
    ULONG fmt;

    if (why == NULL || len == 0)
        return;
    fmt = p96GetBitMapAttr(bm, P96BMA_ISP96) ? p96GetBitMapAttr(bm, P96BMA_RGBFORMAT) : RGBFB_NONE;
    why[0] = 0;
    Add(why, len, whose);
    Add(why, len, (fmt == RGBFB_CLUT) ? " is 8 bit (CLUT)"
                  : (fmt == RGBFB_R8G8B8 || fmt == RGBFB_B8G8R8) ? " is 24 bit (R8G8B8 or B8G8R8)"
                  : (fmt == RGBFB_NONE) ? " is not a Picasso96 bitmap (planar)"
                  : " has a byte order the Radeon does not render");
    Add(why, len, ": the Radeon renders 15, 16 and 32 bit (R5G5B5PC, R5G6B5PC, B8G8R8A8)");
}
