/*
 * rglport.h -- RadeonGL's public port: is anyone drawing on the Radeon?
 *
 * For programs that share the card with games and want to stay off it
 * while one runs (Herald's request R3, 2026-11-12). While minigl.library
 * (RadeonGL) is loaded, a public message port named "RadeonGL" carries
 * the numbers below. It takes no messages: it only exists to be found.
 *
 * Read it under Forbid(), and copy what you need before Permit():
 *
 *     struct RglPort *p;
 *     ULONG games = 0;
 *
 *     Forbid();
 *     p = (struct RglPort *) FindPort(RGLPORT_NAME);
 *     if (p != NULL && p->rp_Version >= 1)
 *         games = p->rp_ScreenContexts;
 *     Permit();
 *
 * No port: RadeonGL is not loaded (or an older release without it), so
 * nobody draws with it. The port goes away when the library is expunged,
 * which is why nothing may be read from it after Permit().
 *
 * Newer versions only add fields at the end, and raise rp_Version.
 */

#ifndef RADEONGL_RGLPORT_H
#define RADEONGL_RGLPORT_H

#include <exec/types.h>
#include <exec/ports.h>
#include <devices/timer.h>

#define RGLPORT_NAME    "RadeonGL"
#define RGLPORT_VERSION 3
#define RGLPORT_MAXCTX  8       /* version 2: contexts in rp_Ctx at most */

/* Version 2 (2026-12-02, docs/concept-vram-2026-12.md): one context's video
 * memory, a snapshot (RadeonStat's Card memory box) */
struct RglPortCtx
{
    char rc_Name[24];               /* the program (its command name, or its task's) */
    UWORD rc_Kind;                  /* 0 a screen of its own (a game), 1 a window, 2 a bitmap */
    UWORD rc_Radeon;                /* 1 on the Radeon, 0 the null card (nothing on the board) */
    ULONG rc_Bytes;                 /* on the board: frame, depth, ring and texture heap */
    ULONG rc_Heap;                  /* of them, the texture heap */
    ULONG rc_HeapUsed;              /* ... used (now, give or take 50 frames) */
    ULONG rc_Refused;               /* texture allocations it refused (the heap was full) */
};

struct RglPort
{
    struct MsgPort rp_Port;         /* ln_Name RGLPORT_NAME, PA_IGNORE */
    UWORD rp_Version;               /* RGLPORT_VERSION of the library */
    UWORD rp_Lost;                  /* 2026-12-24: bit i: rp_Ctx[i] lost textures with its texture heap
                                     * (RadeonGLNoMemory) and has not loaded all of them again; 0 in
                                     * an older library (rp_Reserved) */
    ULONG rp_Size;                  /* sizeof (struct RglPort) of the library */
    const char *rp_IdString;        /* the library's $VER line */
    ULONG rp_Contexts;              /* contexts on the Radeon now (every kind) */
    ULONG rp_ScreenContexts;        /* of them, on a GL screen of their own: games */
    ULONG rp_Flushes;               /* flushes to the Radeon since the library loaded */
    struct EClockVal rp_LastFlush;  /* ReadEClock() at the last one; zero: none yet */
    /* version 2: video memory */
    ULONG rp_Refused;               /* texture allocations refused since the library loaded */
    char rp_RefusedBy[24];          /* the program of the last one, "" for none */
    ULONG rp_NCtx;                  /* entries in rp_Ctx (RGLPORT_MAXCTX at most) */
    struct RglPortCtx rp_Ctx[RGLPORT_MAXCTX];
    /* version 3 (2026-12-03, branch r200shaders): r200shaders.library's
     * PRIVATE interface (lib/rglprog.h) -- not for programs */
    const void *rp_Programs;
};

#endif /* RADEONGL_RGLPORT_H */
