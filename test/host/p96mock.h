/*
 * p96mock.h -- as much of Picasso96, Intuition and graphics.library as
 * lib/cardmem.c uses, for test_cardmem.c on the host. The Makefile makes the
 * Amiga's header names in build/host/p96shim, each one a line that includes
 * this file. The tags' and attributes' values are the mock's own.
 */

#ifndef P96MOCK_H
#define P96MOCK_H

#include <exec/types.h>

struct IntNode { char *ln_Name; UBYTE ln_Type; BYTE ln_Pri; };
struct Interrupt { struct IntNode is_Node; APTR is_Data; void (*is_Code)(); };
struct Library { UWORD lib_Version, lib_Revision; };
struct Task;
struct MsgPort;
struct TagItem { ULONG ti_Tag; ULONG ti_Data; };
struct DateStamp { LONG ds_Days, ds_Minute, ds_Tick; };
#define MEMF_FAST       4UL
#define MEMF_LARGEST    0x20000UL
#define TAG_DONE    0UL
#define TAG_IGNORE  1UL

struct BitMap                       /* the mock's own insides */
{
    ULONG w, h, bpp;
    ULONG board;                    /* on the board */
    ULONG nomem;                    /* no copy */
    ULONG lost;
    ULONG off;                      /* its place on the board */
    int locks;                      /* locks not matched yet, those of 0 too */
    ULONG grey;                     /* filled whole */
    int live;
};
struct RastPort { struct BitMap *BitMap; };
struct RasInfo { WORD RxOffset, RyOffset; };
struct ViewPort { ULONG mode; struct RasInfo *RasInfo; };
struct Screen
{
    struct RastPort RastPort;
    struct ViewPort ViewPort;
    WORD Width, Height;
    ULONG Flags;
    struct Screen *NextScreen;
};
struct Window
{
    WORD LeftEdge, TopEdge, Width, Height;
    BYTE BorderLeft, BorderTop, BorderRight, BorderBottom;
    struct Screen *WScreen;
    struct MsgPort *UserPort;
    struct RastPort *RPort;
    ULONG Flags;
    WORD GZZWidth, GZZHeight;
};
struct IntuitionBase { struct Screen *FirstScreen; };
struct RenderInfo { APTR Memory; WORD BytesPerRow; WORD pad; ULONG RGBFormat; };

extern struct IntuitionBase *IntuitionBase;
extern struct Library *P96Base;

#define BMF_MINPLANES   0x10UL
#define BMA_DEPTH       8UL
#define RGBFB_NONE      0UL
#define RGBFB_CLUT      1UL
#define RGBFB_R8G8B8    2UL
#define RGBFB_B8G8R8    3UL
enum { P96BMA_WIDTH = 1, P96BMA_HEIGHT, P96BMA_BYTESPERPIXEL, P96BMA_BYTESPERROW, P96BMA_ISP96,
       P96BMA_ISONBOARD, P96BMA_RGBFORMAT };
#define P96SA_NoMemory  0x8002001fUL

LONG GetVar(STRPTR name, STRPTR buf, LONG size, LONG flags);
void Delay(LONG ticks);
struct DateStamp *DateStamp(struct DateStamp *d);
ULONG AvailMem(ULONG flags);
struct Screen *LockPubScreen(STRPTR name);
void UnlockPubScreen(STRPTR name, struct Screen *s);
struct BitMap *AllocBitMap(ULONG w, ULONG h, ULONG depth, ULONG flags, struct BitMap *friend);
void FreeBitMap(struct BitMap *bm);
ULONG GetBitMapAttr(struct BitMap *bm, ULONG attr);
void InitRastPort(struct RastPort *rp);
void WaitBlit(void);
LONG BltBitMap(struct BitMap *s, WORD sx, WORD sy, struct BitMap *d, WORD dx, WORD dy, WORD w, WORD h,
               UBYTE minterm, UBYTE mask, UWORD *temp);
struct BitMap *p96AllocBitMap(ULONG w, ULONG h, ULONG depth, ULONG flags, struct BitMap *friend, ULONG fmt);
void p96FreeBitMap(struct BitMap *bm);
ULONG p96GetBitMapAttr(struct BitMap *bm, ULONG attr);
LONG p96LockBitMap(struct BitMap *bm, UBYTE *ri, ULONG size);
void p96UnlockBitMap(struct BitMap *bm, LONG lock);
struct Screen *p96OpenScreenTagList(struct TagItem *t);
void p96RectFill(struct RastPort *rp, UWORD x0, UWORD y0, UWORD x1, UWORD y1, ULONG argb);

#endif
