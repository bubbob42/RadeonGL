/*
 * libmock.h -- as much of the Amiga's headers as lib/rgldlist.c, rgltable.c,
 * rgl31.c, rglglut.c, rglread.c and rglss.c need to compile on the host
 * (test_fbolist.c, test_ss.c). The Makefile
 * makes the header names in build/host/libshim, each one a line that includes
 * this file. The functions the test really runs are in test_fbolist.c, the
 * rest is only declared or does nothing there.
 */

#ifndef LIBMOCK_H
#define LIBMOCK_H

#include "p96mock.h"

#define VOID void                   /* (the SDK's v3d_types.h) */

typedef LONG BPTR;
#define BADDR(b)        ((APTR) (size_t) (b))
#define MEMF_ANY        0UL
#define MEMF_PUBLIC     1UL
#define MEMF_CHIP       2UL
#define MEMF_CLEAR      0x10000UL
#define MODE_READWRITE  1004L
#define MODE_NEWFILE    1006L
#define OFFSET_END      1L

struct MsgPort { APTR mp_SigTask; UBYTE mp_SigBit; };
struct EClockVal { ULONG ev_hi, ev_lo; };
struct FileHandle { APTR fh_Type; };
#define NT_PROCESS      13
struct Node { char *ln_Name; UBYTE ln_Type; BYTE ln_Pri; };
struct Task { struct Node tc_Node; APTR tc_UserData; };
struct Process { struct Task pr_Task; BPTR pr_CLI; };
struct CommandLineInterface { LONG cli_CommandName; };
struct SignalSemaphore { struct Node ss_Link; };
struct EasyStruct { ULONG es_StructSize, es_Flags; UBYTE *es_Title, *es_TextFormat, *es_GadgetFormat; };

APTR AllocVec(ULONG size, ULONG flags);
void FreeVec(APTR mem);
APTR AllocMem(ULONG size, ULONG flags);
void CopyMem(const void *from, void *to, ULONG size);
void Forbid(void);
void Permit(void);
struct Task *FindTask(STRPTR name);
struct MsgPort *FindPort(STRPTR name);
struct SignalSemaphore *FindSemaphore(STRPTR name);
void AddSemaphore(struct SignalSemaphore *s);
LONG EasyRequest(struct Window *w, struct EasyStruct *es, ULONG *idcmp, ...);
#ifndef LIBMOCK_NO_DOS             /* rglglut.c has an Open of its own */
BPTR Open(STRPTR name, LONG mode);
LONG Seek(BPTR fh, LONG at, LONG mode);
LONG VFPrintf(BPTR fh, STRPTR format, const void *args);
LONG Close(BPTR fh);
LONG Write(BPTR fh, const void *buf, LONG n);
#endif
struct Message *WaitPort(struct MsgPort *port);
void CurrentTime(ULONG *s, ULONG *us);
void SetWindowTitles(struct Window *w, UBYTE *title, UBYTE *screen);
ULONG GetVPModeID(struct ViewPort *vp);
#define P96BD_LargestFreeMemory 0x80020065UL
void p96GetBoardDataTagList(ULONG board, struct TagItem *t);

#include "cardmock.h"

#endif
