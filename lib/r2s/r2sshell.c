/*
 * r2sshell.c -- r200shaders.library: the front for vertex programs and
 * fragment shaders on the R200 (2026-12-03, branch r200shaders; docs/concept-shaders-2026-11.md,
 * option A2).
 *
 * A thin front: its own vectors (r200shaders_lib.sfd), so no MiniGL
 * dispatch table grows or clashes, and OpenLibrary fails cleanly on every
 * system that is not RadeonGL -- the program then draws without. The
 * program state lives in RadeonGL (src/core/vprog.c, lib/rglprog.c): every
 * open of this library opens minigl.library once more in the opener's own
 * task, and every close closes it there again (minigl counts opens per
 * task and frees a task's contexts at that task's last close). The first
 * open finds RadeonGL's public port under Forbid and takes its private
 * interface (lib/rglprog.h) only when port version, magic, interface
 * version and size all match. Any other pairing: LibOpen fails.
 *
 * Built with GCC like minigl.library (-nostdlib, no startup code); no
 * floating point here (the 68020 build serves every CPU).
 */

#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/resident.h>
#include <exec/libraries.h>
#include <exec/ports.h>
#include <exec/memory.h>
#include <proto/exec.h>

#include "rglport.h"
#include "rglprog.h"

#define LIBNAME  "r200shaders.library"
#define VERSION  1
#define REVISION 0

struct R2sBase
{
    struct Library lib;
    BPTR segList;
    struct Library *minigl;         /* open while this is open: the interface's home */
    const struct RglProgIface *ip;
};

/* Running the library file as a command lands here. */
LONG LibNoExec(void)
{
    return -1;
}

static const char LibName[] = LIBNAME;
static const char LibId[] = "r200shaders.library 1.0 (3.12.2026) shaders for RadeonGL";
/* the $VER of the file itself (global: the linker keeps it) */
const char R2sVersion[] = "$VER: r200shaders.library 1.0 (3.12.2026)";

struct ExecBase *SysBase = NULL;
static const struct RglProgIface *ip;      /* while open: never NULL in a vector */

static void FreeBase(struct R2sBase *base)
{
    FreeMem((UBYTE *) base - base->lib.lib_NegSize,
            (ULONG) (base->lib.lib_NegSize + base->lib.lib_PosSize));
}

static struct R2sBase *LibInit(
    register struct R2sBase *base __asm("d0"),
    register BPTR seglist __asm("a0"),
    register struct ExecBase *sysbase __asm("a6"))
{
    SysBase = sysbase;
    base->lib.lib_Node.ln_Type = NT_LIBRARY;
    base->lib.lib_Node.ln_Name = (char *) LibName;
    base->lib.lib_Flags = LIBF_SUMUSED | LIBF_CHANGED;
    base->lib.lib_Version = VERSION;
    base->lib.lib_Revision = REVISION;
    base->lib.lib_IdString = (char *) LibId;
    base->segList = seglist;
    base->minigl = NULL;
    base->ip = NULL;
    return base;
}

/* The handshake: RadeonGL's port, version 3 or later, its interface exactly
 * the one this library was built against */
static const struct RglProgIface *Handshake(void)
{
    struct RglPort *p;
    const struct RglProgIface *i;

    i = NULL;
    Forbid();
    p = (struct RglPort *) FindPort((STRPTR) RGLPORT_NAME);
    if (p != NULL && p->rp_Version >= 3 && p->rp_Size >= sizeof(struct RglPort)
        && p->rp_Programs != NULL)
    {
        i = (const struct RglProgIface *) p->rp_Programs;
        if (i->magic != RGLPROG_MAGIC || i->version != RGLPROG_VERSION
            || i->size != sizeof(struct RglProgIface))
            i = NULL;
    }
    Permit();
    return i;
}

static BPTR LibExpunge(register struct R2sBase *base __asm("a6"));

static struct R2sBase *LibOpen(register struct R2sBase *base __asm("a6"))
{
    struct Library *mgl;

    base->lib.lib_OpenCnt++;        /* held while minigl.library opens (it may Wait) */
    base->lib.lib_Flags &= (UBYTE) ~LIBF_DELEXP;
    /* Each opener opens minigl.library itself, here in its own task, and its
     * LibClose closes it in the same task. A single open shared by all
     * openers was counted against the first opener's task and closed in the
     * last closer's, so minigl freed a running program's contexts and
     * dispatch table (audit lib-1, lib-12). */
    mgl = OpenLibrary((STRPTR) "minigl.library", 29);
    if (mgl != NULL && base->ip == NULL)
    {
        base->ip = Handshake();
        ip = base->ip;
    }
    if (mgl == NULL || base->ip == NULL)
    {
        if (mgl != NULL)
            CloseLibrary(mgl);
        base->lib.lib_OpenCnt--;
        return NULL;                /* not RadeonGL, or another release of it */
    }
    base->minigl = mgl;             /* the same base for every opener */
    return base;
}

static BPTR LibClose(register struct R2sBase *base __asm("a6"))
{
    struct Library *mgl;

    if (base->lib.lib_OpenCnt)
        base->lib.lib_OpenCnt--;
    mgl = base->minigl;
    if (base->lib.lib_OpenCnt == 0)
    {
        /* the last one: RadeonGL may go now (its contexts were the
         * programs' owners and went with them) */
        base->ip = NULL;
        ip = NULL;
        base->minigl = NULL;
    }
    if (mgl != NULL)
        CloseLibrary(mgl);          /* this closer's own open, in its own task */
    if (base->lib.lib_OpenCnt == 0 && (base->lib.lib_Flags & LIBF_DELEXP))
        return LibExpunge(base);
    return 0;
}

static BPTR LibExpunge(register struct R2sBase *base __asm("a6"))
{
    BPTR seg;

    if (base->lib.lib_OpenCnt)
    {
        base->lib.lib_Flags |= LIBF_DELEXP;
        return 0;
    }
    seg = base->segList;
    Remove((struct Node *) base);
    FreeBase(base);
    return seg;
}

static ULONG LibReserved(void)
{
    return 0;
}

/* --- the vectors (r200shaders_lib.sfd) -------------------------------------- */

static void L_GenPrograms(register LONG n __asm("d0"), register ULONG *ids __asm("a0"))
{
    ip->GenPrograms(n, ids);
}

static void L_DeletePrograms(register LONG n __asm("d0"), register const ULONG *ids __asm("a0"))
{
    ip->DeletePrograms(n, ids);
}

static void L_BindProgram(register ULONG target __asm("d0"), register ULONG id __asm("d1"))
{
    ip->BindProgram(target, id);
}

static void L_ProgramString(register ULONG target __asm("d0"), register ULONG format __asm("d1"),
                            register LONG len __asm("d2"), register const void *string __asm("a0"))
{
    ip->ProgramString(target, format, len, string);
}

static void L_ProgramEnvParameter4fv(register ULONG target __asm("d0"), register ULONG index __asm("d1"),
                                     register const float *v __asm("a0"))
{
    ip->ProgramEnvParameter(target, index, v);
}

static void L_ProgramLocalParameter4fv(register ULONG target __asm("d0"), register ULONG index __asm("d1"),
                                       register const float *v __asm("a0"))
{
    ip->ProgramLocalParameter(target, index, v);
}

static void L_Enable(register ULONG cap __asm("d0"))
{
    ip->EnableCap(cap, 1);
}

static void L_Disable(register ULONG cap __asm("d0"))
{
    ip->EnableCap(cap, 0);
}

static ULONG L_IsProgram(register ULONG id __asm("d0"))
{
    return ip->IsProgram(id);
}

static void L_GetProgramiv(register ULONG target __asm("d0"), register ULONG pname __asm("d1"),
                           register LONG *params __asm("a0"))
{
    ip->GetProgramiv(target, pname, params);
}

static const char *L_GetProgramErrorString(void)
{
    return ip->ErrorString();
}

/* ATI_fragment_shader (2026-12-03, interface version 2) */
static ULONG L_GenFragmentShaders(register ULONG range __asm("d0"))
{
    return ip->GenFragmentShaders(range);
}

static void L_BindFragmentShader(register ULONG id __asm("d0"))
{
    ip->BindFragmentShader(id);
}

static void L_DeleteFragmentShader(register ULONG id __asm("d0"))
{
    ip->DeleteFragmentShader(id);
}

static void L_BeginFragmentShader(void)
{
    ip->BeginFragmentShader();
}

static void L_EndFragmentShader(void)
{
    ip->EndFragmentShader();
}

static void L_PassTexCoord(register ULONG dst __asm("d0"), register ULONG coord __asm("d1"),
                           register ULONG swizzle __asm("d2"))
{
    ip->PassTexCoord(dst, coord, swizzle);
}

static void L_SampleMap(register ULONG dst __asm("d0"), register ULONG interp __asm("d1"),
                        register ULONG swizzle __asm("d2"))
{
    ip->SampleMap(dst, interp, swizzle);
}

static void L_ColorFragmentOp(register ULONG op __asm("d0"), register ULONG dst __asm("d1"),
                              register ULONG mask __asm("d2"), register ULONG mod __asm("d3"),
                              register ULONG argc __asm("d4"), register const ULONG *args __asm("a0"))
{
    ip->ColorFragmentOp(op, dst, mask, mod, argc, args);
}

static void L_AlphaFragmentOp(register ULONG op __asm("d0"), register ULONG dst __asm("d1"),
                              register ULONG mod __asm("d2"), register ULONG argc __asm("d3"),
                              register const ULONG *args __asm("a0"))
{
    ip->AlphaFragmentOp(op, dst, mod, argc, args);
}

static void L_SetFragmentShaderConstant(register ULONG dst __asm("d0"), register const float *v __asm("a0"))
{
    ip->SetFragmentShaderConstant(dst, v);
}

static const APTR LibVectors[] =
{
    (APTR) LibOpen,
    (APTR) LibClose,
    (APTR) LibExpunge,
    (APTR) LibReserved,
    (APTR) L_GenPrograms,               /* -30 */
    (APTR) L_DeletePrograms,            /* -36 */
    (APTR) L_BindProgram,               /* -42 */
    (APTR) L_ProgramString,             /* -48 */
    (APTR) L_ProgramEnvParameter4fv,    /* -54 */
    (APTR) L_ProgramLocalParameter4fv,  /* -60 */
    (APTR) L_Enable,                    /* -66 */
    (APTR) L_Disable,                   /* -72 */
    (APTR) L_IsProgram,                 /* -78 */
    (APTR) L_GetProgramiv,              /* -84 */
    (APTR) L_GetProgramErrorString,     /* -90 */
    (APTR) L_GenFragmentShaders,        /* -96 */
    (APTR) L_BindFragmentShader,        /* -102 */
    (APTR) L_DeleteFragmentShader,      /* -108 */
    (APTR) L_BeginFragmentShader,       /* -114 */
    (APTR) L_EndFragmentShader,         /* -120 */
    (APTR) L_PassTexCoord,              /* -126 */
    (APTR) L_SampleMap,                 /* -132 */
    (APTR) L_ColorFragmentOp,           /* -138 */
    (APTR) L_AlphaFragmentOp,           /* -144 */
    (APTR) L_SetFragmentShaderConstant, /* -150 */
    (APTR) -1
};

static const struct
{
    ULONG size;
    const APTR *vectors;
    const ULONG *data;
    APTR init;
} InitTable =
{
    sizeof(struct R2sBase),
    LibVectors,
    NULL,
    (APTR) LibInit
};

const struct Resident ROMTag =
{
    RTC_MATCHWORD,
    (struct Resident *) &ROMTag,
    (APTR) (&ROMTag + 1),
    RTF_AUTOINIT,
    VERSION,
    NT_LIBRARY,
    0,
    (char *) LibName,
    (char *) LibId,
    (APTR) &InitTable
};
