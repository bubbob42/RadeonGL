/*
 * cardmock.h -- what lib/card.c, cardflip.c and cardwait.c need of the
 * Amiga's headers beyond p96mock.h and libmock.h (which includes this file),
 * for test_ssflip.c on the host. The tags' values are the mock's own; the
 * functions are in test_ssflip.c, a model of the board and its display.
 */

#ifndef CARDMOCK_H
#define CARDMOCK_H

/* exec */
#define NT_INTERRUPT    2
#define INTB_VERTB      5
#define SIGBREAKF_CTRL_C 0x1000UL
#define SIGBREAKF_CTRL_F 0x8000UL
struct Message { struct Node mn_Node; struct MsgPort *mn_ReplyPort; };
struct Device { int dd; };
struct IORequest { struct Message io_Message; struct Device *io_Device; UWORD io_Command; };
struct timeval_ { ULONG tv_secs, tv_micro; };
struct timerequest { struct IORequest tr_node; struct timeval_ tr_time; };
#define UNIT_MICROHZ    0UL
#define UNIT_VBLANK     1UL
#define TR_ADDREQUEST   9
#define TIMERNAME       "timer.device"
struct ExecBase { UWORD AttnFlags; struct Task *ThisTask; };
extern struct ExecBase *SysBase;
#define AFF_68060       0x80
void InitSemaphore(struct SignalSemaphore *s);
void ObtainSemaphore(struct SignalSemaphore *s);
void ReleaseSemaphore(struct SignalSemaphore *s);
void AddIntServer(ULONG num, struct Interrupt *i);
void RemIntServer(ULONG num, struct Interrupt *i);
struct Library *OpenLibrary(const char *name, ULONG version);
void CloseLibrary(struct Library *l);
struct MsgPort *CreateMsgPort(void);
void DeleteMsgPort(struct MsgPort *p);
struct Message *GetMsg(struct MsgPort *p);
struct IORequest *CreateIORequest(struct MsgPort *p, ULONG size);
void DeleteIORequest(struct IORequest *r);
LONG OpenDevice(STRPTR name, ULONG unit, struct IORequest *r, ULONG flags);
void CloseDevice(struct IORequest *r);
LONG DoIO(struct IORequest *r);
void SendIO(struct IORequest *r);
struct IORequest *CheckIO(struct IORequest *r);
void AbortIO(struct IORequest *r);
LONG WaitIO(struct IORequest *r);
BYTE AllocSignal(LONG n);
void FreeSignal(LONG n);
ULONG Wait(ULONG mask);
void Signal(struct Task *t, ULONG mask);
void Disable(void);
void Enable(void);
ULONG ReadEClock(struct EClockVal *ev);

/* dos */
enum { NP_Entry = 0x100, NP_Name, NP_Priority, NP_StackSize, NP_Output };
struct Process *CreateNewProc(struct TagItem *t);

/* graphics */
#define INVALID_ID      (-1L)
#define BMA_HEIGHT      0UL
#define BMA_WIDTH       4UL
#define DTAG_NAME       0x80003000UL
#define DTAG_DIMS       0x80001000UL
struct Rectangle { WORD MinX, MinY, MaxX, MaxY; };
struct NameInfo { UBYTE Name[32]; };
struct DimensionInfo { ULONG Header[4]; UWORD MaxDepth, MinRasterWidth; ULONG rest[16]; };
struct DBufInfo { struct Message dbi_SafeMessage, dbi_DispMessage; };
ULONG NextDisplayInfo(ULONG id);
ULONG ModeNotAvailable(ULONG id);
ULONG GetDisplayInfoData(APTR handle, UBYTE *buf, ULONG size, ULONG tag, ULONG id);
void ScrollVPort(struct ViewPort *vp);
void WaitTOF(void);
void BltBitMapRastPort(struct BitMap *s, WORD sx, WORD sy, struct RastPort *rp, WORD dx, WORD dy, WORD w, WORD h,
                       UBYTE minterm);

/* intuition */
#define CUSTOMSCREEN    0x000fUL
#define CUSTOMBITMAP    0x0040UL
#define SB_SCREEN_BITMAP 1UL
enum { OSERR_NOMEM = 1, OSERR_UNKNOWNMODE, OSERR_TOODEEP, OSERR_NORTGBITMAP };
enum { SA_DisplayID = 0x200, SA_Width, SA_Height, SA_Depth, SA_Type, SA_Title, SA_ShowTitle, SA_Quiet, SA_AutoScroll,
       SA_Draggable, SA_Exclusive, SA_ErrorCode };
enum { WA_CustomScreen = 0x300, WA_Left, WA_Top, WA_Width, WA_Height, WA_Backdrop, WA_Borderless, WA_Activate,
       WA_RMBTrap, WA_SimpleRefresh, WA_NoCareRefresh, WA_AutoAdjust, WA_DepthGadget, WA_DragBar, WA_InnerHeight,
       WA_InnerWidth, WA_PubScreen, WA_SmartRefresh, WA_Title };
struct ScreenBuffer { struct BitMap *sb_BitMap; struct DBufInfo *sb_DBufInfo; };
struct Screen *OpenScreenTagList(APTR ns, struct TagItem *t);
BOOL CloseScreen(struct Screen *s);
struct Window *OpenWindowTagList(APTR nw, struct TagItem *t);
void CloseWindow(struct Window *w);
void ModifyIDCMP(struct Window *w, ULONG flags);
struct Window *OpenWindowTags(APTR nw, ...);
void SetPointer(struct Window *w, UWORD *p, WORD h, WORD wd, WORD x, WORD y);
void ClearPointer(struct Window *w);
ULONG LockIBase(ULONG which);
void UnlockIBase(ULONG lock);
#define WFLG_GIMMEZEROZERO 0x400UL
struct ScreenBuffer *AllocScreenBuffer(struct Screen *s, struct BitMap *bm, ULONG flags);
void FreeScreenBuffer(struct Screen *s, struct ScreenBuffer *sb);
ULONG ChangeScreenBuffer(struct Screen *s, struct ScreenBuffer *sb);

/* Picasso96 */
#define RGBFB_R5G6B5PC  10UL
#define RGBFB_R5G5B5PC  11UL
#define RGBFB_B8G8R8A8  12UL
#define RGBFF_R5G6B5PC  (1UL << RGBFB_R5G6B5PC)
#define RGBFF_B8G8R8A8  (1UL << RGBFB_B8G8R8A8)
enum { P96BMA_BOARDMEMBASE = 0x400, P96BMA_BOARDMEMIOBASE };
enum { P96IDA_WIDTH = 0x500, P96IDA_HEIGHT, P96IDA_DEPTH, P96IDA_ISP96, P96IDA_BOARDNUMBER, P96IDA_RGBFORMAT,
       P96IDA_COMPATIBLEFORMATS, P96IDA_BITSPERPIXEL };
enum { P96SA_DisplayID = 0x600, P96SA_Width, P96SA_Height, P96SA_RGBFormat, P96SA_Depth, P96SA_Title,
       P96SA_ShowTitle, P96SA_Quiet, P96SA_AutoScroll, P96SA_DClip };
enum { P96BIDTAG_NominalWidth = 0x700, P96BIDTAG_NominalHeight, P96BIDTAG_Depth, P96BIDTAG_FormatsAllowed };
enum { P96BD_BoardName = 0x800, P96BD_ChipName, P96BD_FreeMemory, P96BD_TotalMemory };
ULONG p96GetModeIDAttr(ULONG id, ULONG attr);
ULONG p96BestModeIDTagList(struct TagItem *t);
BOOL p96CloseScreen(struct Screen *s);

#endif
