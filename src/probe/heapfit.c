/*
 * HeapFit -- how tall a texture heap Picasso96 keeps on the board, and what
 * it moves to fast RAM under pressure (2026-12-04, branch vram-experimental;
 * docs/concept-texture-memory-2026-12.md, the user's question 6: measure
 * first, then decide one bigger heap bitmap or several).
 *
 * RadeonGL's heap is one bitmap of 8,192-byte rows (lib/card.c HeapTry); 32
 * MB is 4,096 rows, the ceiling so far. With a 640 x 480 x 16 screen open on
 * the Radeon behind the Workbench (as a game's GL screen would be), each size
 * from 16 to 64 MB is tried the library's ways:
 *   W  wide: a 16-bit bitmap 4,096 pixels wide, a friend of that screen
 *   B  blit: the same without a friend, moved on by a 1 x 1 blit
 *   3  a 32-bit friend of a 32-bit Workbench on the same board, 2,048 wide
 * and each line says where it went (ON / off), the board's free memory and
 * largest block after, and where the Workbench's and the screen's bitmaps are
 * then (does Picasso96 move the Workbench off the board for it?). Then the
 * pressure test: the biggest heap that went on the board is kept, and 8 MB
 * friends are added until one stays off -- after each, where the Workbench
 * and the screen are. Everything is freed; nothing is drawn.
 *
 * 0.2 (after the first card run, 17:46): a screen opened BEHIND the
 * Workbench stayed off the board, and its friends with it, so the screen
 * now opens in front (black for a few seconds), as a game's GL screen does.
 * And every bitmap from 32 MB up failed with 113 MB of the board free: the
 * heights around it are probed (4,095 rows against 4,096; 32 MB as 2,048
 * rows of 16,384 bytes) to tell a row limit from a size limit.
 *
 *   HeapFit
 */

#include <exec/types.h>
#include <utility/tagitem.h>
#include <graphics/gfx.h>
#include <graphics/displayinfo.h>
#include <libraries/Picasso96.h>
#include <intuition/screens.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/Picasso96.h>

static const char ver[] = "$VER: HeapFit 0.2 (04.12.2026)";

struct Library *P96Base = NULL;

#define MB (1024UL * 1024UL)
#define PILE 12

static ULONG board;

static void Board(ULONG *total_kb, ULONG *free_kb, ULONG *largest_kb)
{
    struct TagItem t[4];
    ULONG to;
    ULONG fr;
    ULONG lg;

    to = fr = lg = 0;
    t[0].ti_Tag = P96BD_TotalMemory;        t[0].ti_Data = (ULONG) &to;
    t[1].ti_Tag = P96BD_FreeMemory;         t[1].ti_Data = (ULONG) &fr;
    t[2].ti_Tag = P96BD_LargestFreeMemory;  t[2].ti_Data = (ULONG) &lg;
    t[3].ti_Tag = TAG_DONE;                 t[3].ti_Data = 0;
    p96GetBoardDataTagList(board, t);
    *total_kb = to >> 10;
    *free_kb = fr >> 10;
    *largest_kb = lg >> 10;
}

/* where bm is: ON or off (-- without a bitmap) */
static const char *Where(struct BitMap *bm)
{
    struct RenderInfo ri;
    LONG lock;
    ULONG on;

    if (bm == NULL)
        return "-- ";
    ri.Memory = NULL;
    lock = p96LockBitMap(bm, (UBYTE *) &ri, sizeof(ri));
    on = (lock != 0) ? p96GetBitMapAttr(bm, P96BMA_ISONBOARD) : 0;
    if (lock != 0)
        p96UnlockBitMap(bm, lock);
    return on ? "ON " : "off";
}

static struct BitMap *Alloc(char way, ULONG bytes, struct BitMap *sbm, struct BitMap *wbbm, ULONG wb32)
{
    struct BitMap *bm;
    ULONG rows;

    rows = bytes / 8192;
    bm = NULL;
    if (way == 'W')
        bm = AllocBitMap(4096, rows, 16, BMF_MINPLANES, sbm);
    else if (way == 'B')
    {
        bm = p96AllocBitMap(4096, rows, 16, BMF_MINPLANES, NULL, p96GetBitMapAttr(sbm, P96BMA_RGBFORMAT));
        if (bm != NULL)
        {
            BltBitMap(sbm, 0, 0, bm, 0, 0, 1, 1, 0xc0, 0xff, NULL);
            WaitBlit();
        }
    }
    else if (way == '3' && wb32)
        bm = p96AllocBitMap(2048, rows, 32, BMF_MINPLANES, wbbm, RGBFB_NONE);
    else if (way == 'D')                /* double-wide rows: 8192 x 16-bit, half the rows */
        bm = AllocBitMap(8192, bytes / 16384, 16, BMF_MINPLANES, sbm);
    return bm;
}

int main(void)
{
    static const ULONG sizes[] = { 16, 24, 28, 32 };
    static const char ways[] = { 'W', 'B', '3' };
    struct Screen *scr;
    struct Screen *wb;
    struct BitMap *sbm;
    struct BitMap *wbbm;
    struct BitMap *bm;
    struct BitMap *keep;
    struct BitMap *pile[PILE];
    ULONG id, wb32, i, j, n, to, fr, lg, best, best_bytes;
    LONG wbid;
    char best_way;

    P96Base = OpenLibrary((STRPTR) "Picasso96API.library", 2);
    if (P96Base == NULL)
    {
        PutStr("HeapFit: no Picasso96API.library\n");
        return 20;
    }
    id = p96BestModeIDTags(P96BIDTAG_NominalWidth, 640, P96BIDTAG_NominalHeight, 480,
                           P96BIDTAG_Depth, 16, TAG_DONE);
    if (id == (ULONG) INVALID_ID)
    {
        PutStr("HeapFit: no 640 x 480 x 16 mode\n");
        CloseLibrary(P96Base);
        return 20;
    }
    board = p96GetModeIDAttr(id, P96IDA_BOARDNUMBER);
    scr = OpenScreenTags(NULL, SA_DisplayID, id, SA_Depth, 16, SA_Width, 640, SA_Height, 480,
                         SA_Quiet, TRUE, SA_ShowTitle, FALSE, SA_Type, CUSTOMSCREEN,
                         TAG_DONE);
    if (scr == NULL)
    {
        PutStr("HeapFit: the 640 x 480 x 16 screen did not open\n");
        CloseLibrary(P96Base);
        return 20;
    }
    sbm = scr->RastPort.BitMap;
    wb = LockPubScreen(NULL);
    wbbm = (wb != NULL) ? wb->RastPort.BitMap : NULL;
    wbid = (wb != NULL) ? GetVPModeID(&wb->ViewPort) : (LONG) INVALID_ID;
    wb32 = (wbbm != NULL && wbid != (LONG) INVALID_ID && p96GetModeIDAttr((ULONG) wbid, P96IDA_ISP96)
            && p96GetModeIDAttr((ULONG) wbid, P96IDA_BOARDNUMBER) == board
            && p96GetBitMapAttr(wbbm, P96BMA_RGBFORMAT) == RGBFB_B8G8R8A8) ? 1UL : 0UL;
    Board(&to, &fr, &lg);
    Printf("%s\n", (LONG) (ver + 6));
    Printf("HeapFit: board %ld, %ld MB; free %ld KB, largest %ld KB; the Workbench %s%s, the screen %s\n",
           (LONG) board, (LONG) (to >> 10), (LONG) fr, (LONG) lg, (LONG) Where(wbbm),
           (LONG) (wb32 ? " (32-bit, this board)" : ""), (LONG) Where(sbm));
    {
        static const ULONG rows[] = { 3072, 3584, 3840, 4064, 4095, 4096 };
        ULONG r;

        PutStr("  rows of 8192 bytes, way W (a friend of the screen) and 3 (of the Workbench):\n");
        for (r = 0; r < sizeof(rows) / sizeof(rows[0]); r++)
        {
            for (j = 0; j < sizeof(ways); j++)
            {
                if (ways[j] == 'B' || (ways[j] == '3' && !wb32))
                    continue;
                bm = Alloc(ways[j], rows[r] * 8192, sbm, wbbm, wb32);
                Printf("  %4ld rows (%5ld KB) %lc: %s\n", (LONG) rows[r], (LONG) (rows[r] * 8), (LONG) ways[j],
                       (LONG) (bm != NULL ? Where(bm) : "no "));
                if (bm != NULL)
                    FreeBitMap(bm);
            }
        }
        bm = Alloc('D', 32 * MB, sbm, wbbm, wb32);
        Printf("  32 MB as 2048 rows of 16384 bytes (8192 x 16-bit) D: %s\n", (LONG) (bm != NULL ? Where(bm) : "no "));
        if (bm != NULL)
            FreeBitMap(bm);
        bm = Alloc('D', 16 * MB, sbm, wbbm, wb32);
        Printf("  16 MB as 1024 rows of 16384 bytes D: %s\n", (LONG) (bm != NULL ? Where(bm) : "no "));
        if (bm != NULL)
            FreeBitMap(bm);
    }
    PutStr("  MB way  bitmap  free KB  largest KB  Workbench  screen\n");
    best = 0;
    best_bytes = 0;
    best_way = 0;
    for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
        for (j = 0; j < sizeof(ways); j++)
        {
            if (ways[j] == '3' && !wb32)
                continue;
            bm = Alloc(ways[j], sizes[i] * MB, sbm, wbbm, wb32);
            Board(&to, &fr, &lg);
            Printf("  %2ld  %lc    %s     %7ld  %10ld  %s        %s\n", (LONG) sizes[i], (LONG) ways[j],
                   (LONG) (bm != NULL ? Where(bm) : "no "), (LONG) fr, (LONG) lg, (LONG) Where(wbbm),
                   (LONG) Where(sbm));
            if (bm != NULL && Where(bm)[0] == 'O' && sizes[i] > best)
            {
                best = sizes[i];
                best_bytes = sizes[i] * MB;
                best_way = ways[j];
            }
            if (bm != NULL)
                FreeBitMap(bm);
        }
    Printf("HeapFit: the biggest heap on the board: %ld MB (%lc)\n", (LONG) best, (LONG) (best ? best_way : '-'));
    if (best != 0)
    {
        keep = Alloc(best_way, best_bytes, sbm, wbbm, wb32);
        Printf("  pressure: %ld MB kept %s; 8 MB friends of the screen added:\n", (LONG) best,
               (LONG) Where(keep));
        n = 0;
        for (i = 0; i < PILE; i++)
        {
            pile[i] = AllocBitMap(4096, (8 * MB) / 8192, 16, BMF_MINPLANES, sbm);
            Board(&to, &fr, &lg);
            Printf("  +%2ld x 8 MB: %s  free %7ld KB, largest %7ld KB; the Workbench %s, the screen %s, the heap %s\n",
                   (LONG) (i + 1), (LONG) (pile[i] != NULL ? Where(pile[i]) : "no "), (LONG) fr, (LONG) lg,
                   (LONG) Where(wbbm), (LONG) Where(sbm), (LONG) Where(keep));
            n = i + 1;
            if (pile[i] == NULL || Where(pile[i])[0] != 'O')
                break;
        }
        for (i = 0; i < n; i++)
            if (pile[i] != NULL)
                FreeBitMap(pile[i]);
        if (keep != NULL)
            FreeBitMap(keep);
        Board(&to, &fr, &lg);
        Printf("  all freed: free %ld KB, largest %ld KB; the Workbench %s\n", (LONG) fr, (LONG) lg,
               (LONG) Where(wbbm));
    }
    if (wb != NULL)
        UnlockPubScreen(NULL, wb);
    CloseScreen(scr);
    CloseLibrary(P96Base);
    return 0;
}
