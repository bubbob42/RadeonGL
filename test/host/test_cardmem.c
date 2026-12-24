/*
 * test_cardmem.c -- lib/cardmem.c (bitmaps without Picasso96's copy in fast
 * RAM) against a model of the board, 2026-12-24.
 *
 * The model follows what BmMem measured under P96 3.7.0 and what
 * Picasso96API.doc says: a BMF_NOMEMORY bitmap needs a friend that is on the
 * board; thrown away it stays lost, each lock of it gives 0; every lock is
 * matched by an unlock, one of 0 too -- a bitmap freed without that FROZE the
 * machine and fails here. A bitmap with a copy that is off the board comes
 * back only by a blit from one that is on it (the harder case for us).
 *
 * A copy wants its fast RAM in ONE PIECE (Hamiller, 2026-12-24: 72 MB free,
 * 25 MB the largest piece, no 30 MB copy to be had), and an allocation that
 * fails takes 0.2 s: the model has a clock, which Delay moves as well.
 */

#include <string.h>
#include <stdlib.h>
#include "testkit.h"
#include "p96mock.h"
#include "core.h"
#include "card.h"
#include "cardflip.h"

#define MB 0x100000UL

static struct IntuitionBase ibase;
struct IntuitionBase *IntuitionBase = &ibase;
static struct Library lib = { 3, 10 };
struct Library *P96Base = &lib;
ULONG Card_HeapNarrow = 0;

static char env[8];                 /* RadeonGLNoMemory in ENV:, "" = not set */
static char local[8];               /* ... the process's own variable */
static ULONG board_total, board_used, next_off;
static ULONG frag;                  /* the largest free block is this much less than all of it */
static ULONG fast_piece;            /* the largest piece of fast RAM: a copy must fit in */
static BOOL fast_lies;              /* AvailMem says more than P96 gets */
static ULONG clock50;               /* 1/50 s */
static int alloc_fails;             /* p96AllocBitMap calls that gave nothing: 0.2 s each */
static struct BitMap *thief;        /* on the board, with a copy: P96 takes it off for another */
static char linetext[512];
static int tex_gone, tex_lost;      /* Rgl_HeapLoss calls: no other heap, another one */
static int lines;
static int scr_fails;               /* the next n screens do not open */
static BOOL scr_nomem_tag, flags_seen;
static int live, held, delays, blits;
static ULONG glerr;
static struct BitMap scr_bm, wb_bm;
static struct Screen scr, wb;
static struct Card card;
static struct Core core;
static char logtext[2048];

LONG GetVar(STRPTR name, STRPTR buf, LONG size, LONG flags)
{
    const char *v;

    CHECK(strcmp((const char *) name, "RadeonGLNoMemory") == 0);
    /* dos.doc: 0x100 GVF_GLOBAL_ONLY, 0x200 GVF_LOCAL_ONLY, else the local one first */
    v = (local[0] != 0 && !(flags & 0x100)) ? local : (flags & 0x200) ? "" : env;
    if (v[0] == 0)
        return -1;
    strncpy((char *) buf, v, (size_t) size);
    return (LONG) strlen(v);
}
void Delay(LONG ticks) { CHECK_INT(held, 0); delays++; clock50 += (ULONG) ticks; }
struct DateStamp *DateStamp(struct DateStamp *d)
{
    d->ds_Days = 17000;             /* midnight comes at 50 * 60 ticks */
    d->ds_Minute = 1439 + (LONG) (clock50 / 3000);
    if (d->ds_Minute >= 1440) { d->ds_Days += d->ds_Minute / 1440; d->ds_Minute %= 1440; }
    d->ds_Tick = (LONG) (clock50 % 3000);
    return d;
}
ULONG AvailMem(ULONG flags) { CHECK_HEX(flags, 0x20004UL); return fast_lies ? 100 * MB : fast_piece; }
void Rgl_LineNow(struct Core *c, const char *s)
{
    CHECK(c == &core && s[strlen(s) - 1] == '\n');
    lines++;
    strcpy(linetext, s);
}
struct Screen *LockPubScreen(STRPTR name) { (void) name; return &wb; }
void UnlockPubScreen(STRPTR name, struct Screen *s) { (void) name; CHECK(s == &wb); }
void InitRastPort(struct RastPort *rp) { rp->BitMap = NULL; }
void WaitBlit(void) { }
void Rgl_HeapLoss(struct Core *c, BOOL another)
{
    CHECK(c == &core);
    if (another) tex_lost++; else tex_gone++;
}
ULONG Rgl_TexLost(struct Core *c, ULONG *back) { CHECK(c == &core); *back = 7; return 35; }
void Core_Error(struct Core *c, ULONG err) { CHECK(c == &core); glerr = err; }
void CardView_Log(struct LogOut *f, struct Card *k) { (void) f; (void) k; }
void Rgl_LogPut(struct LogOut *f, const char *s) { (void) f; strcat(logtext, s); }

static ULONG Bytes(struct BitMap *bm) { return bm->w * bm->bpp * bm->h; }

static void OffBoard(struct BitMap *bm);

static BOOL ToBoard(struct BitMap *bm)
{
    if (board_used + Bytes(bm) > board_total && thief != NULL && thief->board && thief != bm)
        OffBoard(thief);
    if (board_used + Bytes(bm) > board_total)
        return FALSE;
    board_used += Bytes(bm);
    bm->board = 1;
    bm->off = next_off;
    next_off += Bytes(bm) + 1024;   /* so 4 KB aligned is not given */
    return TRUE;
}

static void OffBoard(struct BitMap *bm)
{
    if (!bm->board)
        return;
    board_used -= Bytes(bm);
    bm->board = 0;
    if (bm->nomem)
        bm->lost = 1;
}

struct BitMap *p96AllocBitMap(ULONG w, ULONG h, ULONG depth, ULONG flags, struct BitMap *friend, ULONG fmt)
{
    struct BitMap *bm;

    (void) fmt;
    CHECK_INT(held, 0);
    if (flags & 0x30000UL)
    {
        flags_seen = TRUE;
        CHECK(lib.lib_Version > 3 || (lib.lib_Version == 3 && lib.lib_Revision >= 10));
    }
    if ((!(flags & 0x10000UL) && w * h * (depth / 8) > fast_piece)
        || ((flags & 0x10000UL) && (friend == NULL || !friend->board)))
    {
        alloc_fails++;
        clock50 += 10;
        return NULL;
    }
    bm = calloc(1, sizeof(*bm));
    bm->w = w; bm->h = h; bm->bpp = depth / 8;
    bm->nomem = (flags & 0x10000UL) != 0;
    bm->live = 1;
    live++;
    if (friend != NULL && friend->board)
        (void) ToBoard(bm);
    if (!bm->board && bm->nomem)
    {
        alloc_fails++;
        clock50 += 10;
        bm->lost = 1;               /* (the harder way: a bitmap, but a lost one) */
    }
    return bm;
}
void p96FreeBitMap(struct BitMap *bm)
{
    CHECK(bm != NULL && bm->live);
    CHECK_INT(bm->locks, 0);        /* else: the freeze of 2026-12-24 */
    if (bm->board)
        board_used -= Bytes(bm);
    memset(bm, 0, sizeof(*bm));     /* (kept, so that a use after it shows) */
    live--;
}
struct BitMap *AllocBitMap(ULONG w, ULONG h, ULONG depth, ULONG flags, struct BitMap *friend)
{
    CHECK_HEX(flags, BMF_MINPLANES);
    return p96AllocBitMap(w, h, depth, flags, friend, 0);
}
void FreeBitMap(struct BitMap *bm) { p96FreeBitMap(bm); }
ULONG GetBitMapAttr(struct BitMap *bm, ULONG attr) { (void) attr; return bm->bpp * 8; }
ULONG p96GetBitMapAttr(struct BitMap *bm, ULONG attr)
{
    CHECK(bm != NULL && bm->live);
    switch (attr)
    {
        case P96BMA_WIDTH: return bm->w;
        case P96BMA_HEIGHT: return bm->h;
        case P96BMA_BYTESPERPIXEL: return bm->bpp;
        case P96BMA_BYTESPERROW: return bm->bpp * bm->w;
        case P96BMA_ISP96: return 1;
        case P96BMA_ISONBOARD: return bm->board;
        default: return RGBFB_R8G8B8;
    }
}
LONG p96LockBitMap(struct BitMap *bm, UBYTE *ri, ULONG size)
{
    (void) size;
    CHECK(bm != NULL && bm->live);
    bm->locks++;
    held++;
    if (bm->lost)
        return 0;
    ((struct RenderInfo *) ri)->Memory = (APTR) (size_t) (bm->board ? 0x40000000UL + bm->off : 0x08000010UL);
    return 7;
}
void p96UnlockBitMap(struct BitMap *bm, LONG lock)
{
    CHECK_INT(lock, bm->lost ? 0 : 7);
    bm->locks--;
    held--;
    CHECK(bm->locks >= 0);
}
LONG BltBitMap(struct BitMap *s, WORD sx, WORD sy, struct BitMap *d, WORD dx, WORD dy, WORD w, WORD h,
               UBYTE minterm, UBYTE mask, UWORD *temp)
{
    (void) sx; (void) sy; (void) minterm; (void) mask; (void) temp;
    CHECK_INT(held, 0);
    CHECK(s->board && !s->lost && !d->lost);
    CHECK_INT(w, 1); CHECK_INT(h, 1);
    CHECK(dx >= 0 && dy >= 0 && (ULONG) dx < d->w && (ULONG) dy < d->h);
    blits++;
    if (!d->board)
        (void) ToBoard(d);
    return 1;
}
void p96RectFill(struct RastPort *rp, UWORD x0, UWORD y0, UWORD x1, UWORD y1, ULONG argb)
{
    CHECK_INT(held, 0);
    CHECK(!rp->BitMap->lost);
    if (x0 == 0 && y0 == 0 && x1 == rp->BitMap->w - 1 && y1 == rp->BitMap->h - 1)
        rp->BitMap->grey = argb;
}
void Card_BoardMem(struct Card *k, ULONG *total, ULONG *freemem, ULONG *largest)
{
    (void) k;
    *total = board_total;
    *freemem = board_total - board_used;
    *largest = (*freemem > frag) ? *freemem - frag : 0;
}
struct Screen *p96OpenScreenTagList(struct TagItem *t)
{
    scr_nomem_tag = FALSE;
    CHECK_HEX(t[0].ti_Tag, 0x80001234UL);       /* the caller's tags first */
    for (; t->ti_Tag != TAG_DONE; t++)
        if (t->ti_Tag == P96SA_NoMemory && t->ti_Data)
            scr_nomem_tag = TRUE;
    if (scr_fails > 0)
    {
        scr_fails--;
        return NULL;
    }
    return &scr;
}

/* A GL screen of 1280 x 720 x 16, three times as tall, in front; the
 * Workbench of 1920 x 1080 x 32 on the board too */
static void Start(ULONG megabytes, const char *nomem)
{
    static struct TagItem tags[] = { { 0x80001234UL, 5 }, { TAG_DONE, 0 } };

    strcpy(env, nomem);
    board_total = megabytes * MB;
    board_used = next_off = frag = 0;
    fast_piece = 200 * MB;
    fast_lies = FALSE;
    clock50 = 0;
    alloc_fails = lines = tex_gone = tex_lost = 0;
    thief = NULL;
    lib.lib_Revision = 10;
    scr_fails = live = held = delays = blits = 0;
    flags_seen = FALSE;
    glerr = 0;
    logtext[0] = 0;
    memset(&card, 0, sizeof(card));
    memset(&scr_bm, 0, sizeof(scr_bm));
    memset(&wb_bm, 0, sizeof(wb_bm));
    wb_bm.w = 1920; wb_bm.h = 1080; wb_bm.bpp = 4; wb_bm.live = 1;
    scr_bm.w = 1280; scr_bm.h = 2160; scr_bm.bpp = 2; scr_bm.live = 1;
    CHECK(ToBoard(&wb_bm) && ToBoard(&scr_bm));
    wb.RastPort.BitMap = &wb_bm;
    scr.RastPort.BitMap = &scr_bm;
    ibase.FirstScreen = &scr;
    card.kind = CARD_KIND_SCREEN;
    card.friend = &scr_bm;
    card.bpp = 2;
    card.core = &core;
    card.heap_top = 30 * MB;
    card.fb_start = 0xc0000000UL;
    card.membase = (APTR) 0x40000000UL;
    card.ap_size = 128 * MB;
    card.scr = Card_OpenScreen(&card, tags);
}

#define TARGET (2 * MB)

static void Finish(void)            /* as Card_Close */
{
    ULONG i;

    for (i = 0; i < CARD_NBM; i++)
        if (card.b[i].bm != NULL)
        {
            p96FreeBitMap(card.b[i].bm);
            card.b[i].bm = NULL;
        }
    CHECK_INT(live, 0);
    CHECK_INT(held, 0);
}

static void TestOpen(void)
{
    static const char *off[] = { "0", "2", "" };
    static const char *def[] = { "", "3", "yes" };
    ULONG i;

    /* not set, or not a number: the screen and the back buffer, the heap
     * keeps its copy (the old way opens it: FALSE) */
    for (i = 0; i < 3; i++)
    {
        Start(128, def[i]);
        CHECK(card.scr == &scr && scr_nomem_tag && card.scr_nomem);
        CHECK(Card_AllocTarget(&card, TARGET) && card.b[CARD_TARGET].bm->nomem && card.tgt_nomem);
        CHECK(!Card_HeapNoMem(&card) && card.b[CARD_HEAP].bm == NULL && card.heap_nomem == CARD_HEAPMEM_COPY);
        Card_MemLog(NULL, &card);
        CHECK(strstr(logtext, "GL screen none, back buffer none, texture heap kept\n") != NULL);
        Finish();
    }

    Start(128, "7");
    CHECK(card.scr == &scr && scr_nomem_tag && card.scr_nomem);
    CHECK(Card_AllocTarget(&card, TARGET) && card.b[CARD_TARGET].bm->nomem && card.tgt_nomem);
    CHECK(Card_HeapNoMem(&card) && card.heap_nomem == CARD_HEAPMEM_NONE);
    CHECK(card.b[CARD_HEAP].bm->nomem && card.b[CARD_HEAP].bm->board);
    CHECK_INT(card.heap_size, 30 * MB);
    CHECK_INT(Bytes(card.b[CARD_HEAP].bm), 30 * MB + 8192);
    CHECK_INT(card.b[CARD_HEAP].bm->w * card.b[CARD_HEAP].bm->bpp, 8192);
    Card_MemLog(NULL, &card);
    CHECK(strstr(logtext, "GL screen none, back buffer none, texture heap none\n") != NULL);
    Finish();

    /* 32 MB asked: P96 takes 30 */
    Start(128, "7");
    card.heap_top = 32 * MB;
    CHECK(Card_HeapNoMem(&card));
    CHECK_INT(card.heap_size, 30 * MB);
    Finish();

    /* each bit alone */
    Start(128, "1");
    CHECK(scr_nomem_tag && Card_AllocTarget(&card, TARGET) && !card.b[CARD_TARGET].bm->nomem);
    CHECK(!Card_HeapNoMem(&card) && card.b[CARD_HEAP].bm == NULL);
    Finish();
    Start(128, "4");
    CHECK(!scr_nomem_tag && Card_AllocTarget(&card, TARGET) && !card.tgt_nomem && Card_HeapNoMem(&card));
    Finish();
    Start(128, off[0]);
    CHECK(!scr_nomem_tag && !card.scr_nomem && Card_AllocTarget(&card, TARGET) && !Card_HeapNoMem(&card));
    CHECK(!flags_seen);
    Finish();

    /* the screen does not open without its copy: with it */
    Start(128, off[1]);
    CHECK(!scr_nomem_tag);
    Start(128, off[2]);
    scr_fails = 1;
    {
        struct TagItem t[2] = { { 0x80001234UL, 5 }, { TAG_DONE, 0 } };

        CHECK(Card_OpenScreen(&card, t) == &scr && !scr_nomem_tag && !card.scr_nomem);
        scr_fails = 2;
        CHECK(Card_OpenScreen(&card, t) == NULL);
    }

    /* a program's own variable wins over ENV:, either way */
    strcpy(local, "7");
    Start(128, "0");
    CHECK(card.scr_nomem && Card_AllocTarget(&card, TARGET) && card.tgt_nomem && Card_HeapNoMem(&card));
    Finish();
    strcpy(local, "0");
    Start(128, "7");
    CHECK(!card.scr_nomem && Card_AllocTarget(&card, TARGET) && !card.tgt_nomem && !Card_HeapNoMem(&card));
    Finish();
    local[0] = 0;

    /* an older Picasso96: never the new flags (the mock checks, too) */
    Start(128, "7");
    lib.lib_Revision = 9;
    CHECK(Card_AllocTarget(&card, TARGET) && !card.tgt_nomem && !Card_HeapNoMem(&card) && !flags_seen);
    Finish();

    /* window and bitmap contexts keep the copy */
    Start(128, "7");
    card.kind = CARD_KIND_WINDOW;
    CHECK(Card_AllocTarget(&card, TARGET) && !card.tgt_nomem && !Card_HeapNoMem(&card) && !flags_seen);
    Finish();
}

static void TestTight(void)
{
    ULONG off;

    /* 64 MB: 64 - 8 - 5 - 2 leaves 48, less 30 is 18, under two Workbenches and 4 MB */
    Start(64, "7");
    CHECK(Card_AllocTarget(&card, TARGET) && card.tgt_nomem);
    off = next_off;
    CHECK(!Card_HeapNoMem(&card) && card.heap_nomem == CARD_HEAPMEM_TIGHT);
    CHECK_INT(next_off, off);                   /* not even tried: it could push others off */
    CHECK(card.b[CARD_HEAP].bm == NULL && !card.b[CARD_TARGET].bm->lost);
    CHECK_INT(live, 1);
    card.heap_top = 16 * MB;                    /* the default heap fits */
    CHECK(Card_HeapNoMem(&card));
    Finish();

    /* room enough, but in pieces: allocated, looked at, freed */
    Start(128, "7");
    frag = 40 * MB;
    CHECK(Card_AllocTarget(&card, TARGET));
    CHECK(Card_HeapNoMem(&card));
    p96FreeBitMap(card.b[CARD_HEAP].bm);
    card.b[CARD_HEAP].bm = NULL;
    frag = 65 * MB;
    CHECK(!Card_HeapNoMem(&card) && card.heap_nomem == CARD_HEAPMEM_TIGHT && card.b[CARD_HEAP].bm == NULL);
    CHECK_INT(live, 1);
    Finish();

    /* the heap's old ways pushed the back buffer off during the open */
    Start(128, "7");
    CHECK(Card_AllocTarget(&card, TARGET));
    Card_TargetAgain(&card);
    CHECK(card.tgt_nomem);                      /* it is there: untouched */
    OffBoard(card.b[CARD_TARGET].bm);
    Card_TargetAgain(&card);
    CHECK(!card.tgt_nomem && card.b[CARD_TARGET].bm->board && !card.b[CARD_TARGET].bm->nomem);
    CHECK_INT(live, 1);
    Finish();
}

static void Open(void)
{
    Start(128, "7");
    CHECK(Card_AllocTarget(&card, TARGET) && Card_HeapNoMem(&card));
    card.b[CARD_RING].bm = p96AllocBitMap(2048, 65, 16, BMF_MINPLANES, &scr_bm, 0);
    card.b[CARD_RING].bytes = 65 * 4096;
}

/* A flush as card.c's CardFlush: TRUE when it was dropped with a bitmap off
 * the board */
static BOOL Flush(void)
{
    ULONG i;

    card.flushes++;
    clock50++;                      /* the frame's own work */
    for (i = 0; i < CARD_NBM; i++)
        if (card.b[i].bm != NULL && !card.b[i].bm->board)
        {
            Card_OffBoard(&card);
            return TRUE;
        }
    return FALSE;
}

/* n flushes, the first not counted when it finds a loss: how many were
 * dropped after it */
static ULONG Flushes(ULONG n)
{
    ULONG d;

    d = 0;
    Flush();
    while (n-- > 0)
        d += Flush();
    return d;
}

static void TestLoss(void)
{
    ULONG gpu;

    /* behind another screen: waits, counts, changes nothing */
    Open();
    ibase.FirstScreen = &wb;
    OffBoard(&scr_bm);
    OffBoard(card.b[CARD_TARGET].bm);
    OffBoard(card.b[CARD_HEAP].bm);
    card.dropped = 5;
    Card_OffBoard(&card);
    CHECK_INT(card.dropped, 4); CHECK_INT(card.hidden, 1); CHECK_INT(card.offboard, 0);
    CHECK_INT(delays, 1); CHECK_INT(card.nomem_lost, 0);

    /* in front again: both anew, with a copy, the heap grey */
    CHECK(ToBoard(&scr_bm));
    scr_bm.lost = 0;
    ibase.FirstScreen = &scr;
    Card_OffBoard(&card);
    CHECK_INT(card.offboard, 1); CHECK_INT(card.nomem_lost, 2); CHECK_INT(live, 3);
    CHECK(card.b[CARD_TARGET].bm->board && !card.b[CARD_TARGET].bm->nomem);
    CHECK(card.b[CARD_HEAP].bm->board && !card.b[CARD_HEAP].bm->nomem);
    CHECK_INT(Bytes(card.b[CARD_HEAP].bm), 30 * MB + 8192);
    CHECK_HEX(card.b[CARD_HEAP].bm->grey, 0xBFBFBFBFUL);
    gpu = 0xc0000000UL + card.b[CARD_HEAP].bm->off;
    CHECK_HEX((gpu + card.heap_delta) & 4095, 0);
    CHECK(card.heap_delta < 4096);
    CHECK_INT(card.drop_next, 1);               /* the stream's bytes were in the lost one */
    CHECK_HEX(glerr, 0x0505);
    Card_MemLog(NULL, &card);
    CHECK(strstr(logtext, "texture heap kept; bitmaps without one that P96 threw away, replaced: 2, texture "
                 "heaps among them: 1 -- THE TEXTURES IN THEM ARE LOST (35, loaded again by the program: 7)\n") != NULL);
    /* everything has a copy from now on */
    glerr = 0;
    p96FreeBitMap(card.b[CARD_TARGET].bm);
    CHECK(Card_AllocTarget(&card, TARGET) && !card.tgt_nomem);
    Flush();
    CHECK_INT(card.nomem_lost, 2);
    CHECK_INT(glerr, 0);
    Finish();

    /* an upload while another screen is in front: a heap in fast RAM; the
     * flush in front asks for it */
    Open();
    ibase.FirstScreen = &wb;
    OffBoard(&scr_bm);
    OffBoard(card.b[CARD_HEAP].bm);
    CHECK(Card_HeapAgain(&card));
    CHECK(!card.b[CARD_HEAP].bm->board && !card.b[CARD_HEAP].bm->lost);
    CHECK_INT(card.heap_delta, 0); CHECK_INT(blits, 0);
    CHECK(ToBoard(&scr_bm));
    scr_bm.lost = 0;
    ibase.FirstScreen = &scr;
    Card_OffBoard(&card);
    CHECK(card.b[CARD_HEAP].bm->board && card.pulled == 1 && blits == 1);
    CHECK_INT(card.nomem_lost, 1);
    Finish();

    /* a context given up (a hung engine): no P96 call at all */
    Open();
    OffBoard(card.b[CARD_HEAP].bm);
    card.lost = CARD_LOST_FENCE;
    Card_OffBoard(&card);
    CHECK(!Card_HeapAgain(&card) && card.nomem_lost == 0);
    CHECK_INT(alloc_fails, 0); CHECK_INT(lines, 0); CHECK_INT(glerr, 0);
    Finish();
}

/* Hamiller, 2026-12-24: fast RAM has no piece of 30 MB */
static void TestPieces(void)
{
    static struct BitMap other;
    ULONG n;

    /* the GL screen in front, the board has the room: another heap without a
     * copy, at the first flush, and no try that takes 0.2 s */
    Open();
    fast_piece = 25 * MB;
    OffBoard(card.b[CARD_TARGET].bm);
    OffBoard(card.b[CARD_HEAP].bm);
    n = Flushes(4);
    CHECK_INT(n, 0);
    CHECK_INT(alloc_fails, 0);
    CHECK(card.b[CARD_HEAP].bm->board && card.b[CARD_HEAP].bm->nomem && card.heap_nomem == CARD_HEAPMEM_NONE);
    CHECK_HEX(card.b[CARD_HEAP].bm->grey, 0xBFBFBFBFUL);
    CHECK_HEX((0xc0000000UL + card.b[CARD_HEAP].bm->off + card.heap_delta) & 4095, 0);
    CHECK(card.b[CARD_TARGET].bm->board && !card.b[CARD_TARGET].bm->nomem);     /* 2 MB: with one */
    CHECK_INT(card.drop_next, 1);
    CHECK_HEX(glerr, 0x0505);
    CHECK_INT(live, 3); CHECK_INT(card.heap_losses, 1); CHECK_INT(lines, 0);
    /* lost a second time, and a third, now with fast RAM */
    glerr = 0;
    OffBoard(card.b[CARD_HEAP].bm);
    CHECK_INT(Flushes(2), 0);
    CHECK(card.b[CARD_HEAP].bm->board && card.b[CARD_HEAP].bm->nomem);
    CHECK_HEX(glerr, 0x0505);
    fast_piece = 60 * MB;
    OffBoard(card.b[CARD_HEAP].bm);
    CHECK_INT(Flushes(2), 0);
    CHECK(card.b[CARD_HEAP].bm->board && !card.b[CARD_HEAP].bm->nomem && card.heap_nomem == CARD_HEAPMEM_LOST);
    CHECK_INT(card.heap_losses, 3); CHECK_INT(live, 3); CHECK_INT(alloc_fails, 0);
    CHECK_INT(tex_lost, 3); CHECK_INT(tex_gone, 0);
    logtext[0] = 0;
    Card_MemLog(NULL, &card);
    CHECK(strstr(logtext, "texture heaps among them: 3 --") != NULL && strstr(logtext, "NO ROOM") == NULL);
    Finish();

    /* no fast RAM at all: the back buffer without a copy again, too */
    Open();
    fast_piece = 1 * MB;
    OffBoard(card.b[CARD_TARGET].bm);
    CHECK_INT(Flushes(2), 0);
    CHECK(card.tgt_nomem && card.b[CARD_TARGET].bm->board && card.b[CARD_TARGET].bm->nomem);
    CHECK_INT(alloc_fails, 0);
    /* ... and at a resize after a loss */
    p96FreeBitMap(card.b[CARD_TARGET].bm);
    card.b[CARD_TARGET].bm = NULL;
    CHECK(Card_AllocTarget(&card, TARGET) && card.tgt_nomem && card.b[CARD_TARGET].bm->board);
    CHECK_INT(live, 3);
    Finish();

    /* another program's screen with a copy fills the board: P96 takes it off */
    Open();
    fast_piece = 25 * MB;
    OffBoard(card.b[CARD_HEAP].bm);
    memset(&other, 0, sizeof(other));
    other.w = 1024; other.bpp = 4; other.live = 1;
    other.h = (board_total - board_used) / 4096;
    CHECK(ToBoard(&other));
    thief = &other;
    CHECK_INT(Flushes(2), 0);
    CHECK(card.b[CARD_HEAP].bm->board && !other.board);
    Finish();

    /* the board full for good: said once in the log, in glGetError at each
     * flush after a second, few tries; back soon after there is room */
    Open();
    fast_piece = 25 * MB;
    OffBoard(card.b[CARD_HEAP].bm);
    memset(&other, 0, sizeof(other));
    other.w = 1024; other.bpp = 4; other.live = 1;
    other.h = (board_total - board_used) / 4096;
    CHECK(ToBoard(&other));
    n = Flushes(5);
    CHECK_INT(n, 5); CHECK_INT(glerr, 0); CHECK_INT(lines, 0); CHECK_INT(alloc_fails, 1);
    while (clock50 < 500)                   /* 10 s */
        Flush();
    CHECK_INT(alloc_fails, 5);              /* at 0, 2, 4, 6 and 8 s */
    CHECK_INT(lines, 1);
    CHECK(strstr(linetext, "30728 KB in one piece wanted, fast RAM has 25600 KB, the board ") != NULL);
    glerr = 0;
    Flush();
    CHECK_HEX(glerr, 0x0505);
    CHECK(card.b[CARD_HEAP].bm->lost && live == 3);
    logtext[0] = 0;
    Card_MemLog(NULL, &card);
    CHECK(strstr(logtext, "WITH NO ROOM FOR IT") != NULL);
    n = clock50;
    OffBoard(&other);
    while (!card.b[CARD_HEAP].bm->board && clock50 < n + 1000)
        Flush();
    CHECK(card.b[CARD_HEAP].bm->board && clock50 - n <= 120);
    CHECK_INT(lines, 1);
    Finish();

    /* AvailMem says yes, P96 no: without a copy at once */
    Open();
    fast_piece = 25 * MB;
    fast_lies = TRUE;
    OffBoard(card.b[CARD_HEAP].bm);
    CHECK_INT(Flushes(2), 0);
    CHECK(card.b[CARD_HEAP].bm->nomem && alloc_fails == 1);
    Finish();
}

/* An upload that finds the heap gone (Card_VramBegin): never silent */
static void TestUpload(void)
{
    ULONG i;

    /* another screen in front, no piece of 30 MB: no try, but the error, at
     * each one; one line */
    Open();
    fast_piece = 25 * MB;
    ibase.FirstScreen = &wb;
    OffBoard(&scr_bm);
    OffBoard(card.b[CARD_HEAP].bm);
    for (i = 0; i < 3; i++)
    {
        glerr = 0;
        CHECK(!Card_HeapAgain(&card));
        CHECK_HEX(glerr, 0x0505);
    }
    CHECK_INT(alloc_fails, 0); CHECK_INT(lines, 1); CHECK_INT(delays, 0);
    CHECK_INT(tex_gone, 3); CHECK_INT(tex_lost, 0);
    CHECK(card.b[CARD_HEAP].bm->lost && live == 3);
    /* the GL screen comes back: the next upload has a heap at once */
    CHECK(ToBoard(&scr_bm));
    scr_bm.lost = 0;
    ibase.FirstScreen = &scr;
    CHECK(Card_HeapAgain(&card) && card.b[CARD_HEAP].bm->board && card.b[CARD_HEAP].bm->nomem);
    CHECK_INT(card.drop_next, 1);
    Finish();
}

static void TestWhy(void)
{
    char why[24];

    Start(128, "7");
    Card_FormatWhy(why, sizeof(why), "the bitmap", &wb_bm);
    CHECK_INT(strlen(why), sizeof(why) - 1);
    CHECK(strncmp(why, "the bitmap is 24 bit (R", 23) == 0);
    Card_FormatWhy(why, 0, "x", &wb_bm);
    Card_FormatWhy(NULL, 9, "x", &wb_bm);
}

int main(void)
{
    TestOpen();
    TestTight();
    TestLoss();
    TestPieces();
    TestUpload();
    TestWhy();
    return tk_done("test_cardmem");
}
