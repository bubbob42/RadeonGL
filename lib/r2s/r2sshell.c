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

/****** r200shaders.library/--background-- *******************************
*
*   NAME
*       r200shaders.library -- vertex programs and fragment shaders for
*       MiniGL programs on the ATI R200, through RadeonGL (V1)
*
*   FUNCTION
*       r200shaders.library gives MiniGL programs the two OpenGL
*       extensions the ATI R200 (Radeon 8500, 9000, 9100, 9200) was made
*       for, as library calls:
*
*       - ARB_vertex_program: a vertex program replaces the fixed-function
*         transform and lighting. r2sGenProgramsARB() to
*         r2sGetProgramErrorStringARB().
*       - ATI_fragment_shader: a fragment shader of up to two passes, each
*         of up to 8 instructions and 6 texture reads, with dependent
*         reads in the second pass, replaces the texture environments.
*         r2sGenFragmentShadersATI() to r2sSetFragmentShaderConstantATI().
*
*       The library is a thin front with vectors of its own, so MiniGL's
*       dispatch table stays as it is. The program objects, the checks and
*       the work live in RadeonGL's minigl.library, which the library
*       reaches through RadeonGL's public port "RadeonGL" (a private
*       interface). It therefore works only beside the minigl.library of
*       its own RadeonGL release: with any other minigl.library
*       (PiStorm3D's, Warp3D's MiniGL), with the minigl.library of another
*       RadeonGL release, or with none, OpenLibrary() returns NULL. A
*       program should then draw without shaders, with the fixed function.
*
*       OPENING THE LIBRARY
*
*       Create the MiniGL context first, then open the library from the
*       task that draws:
*
*       #include <proto/r200shaders.h>
*       #include <r200shaders.h>
*
*       struct Library *R200ShadersBase;
*
*       R200ShadersBase = OpenLibrary(R200SHADERS_NAME,
*                                     R200SHADERS_VERSION);
*       if (R200ShadersBase == NULL)
*       {
*           ... not RadeonGL, or another RadeonGL release:
*           ... draw without shaders
*       }
*
*       Each open opens minigl.library (version 29 or later) once more in
*       the opener's task, and each CloseLibrary() closes it there again,
*       so close the library from the task that opened it. minigl.library
*       counts its opens per task and frees a task's contexts at that
*       task's last close.
*
*       Close the library on every way out of the program, after an error
*       as well: AmigaOS closes no library for a program that ends. An
*       open left over keeps r200shaders.library and minigl.library in
*       memory until the next reboot. Avail FLUSH does not remove them,
*       and a newer minigl.library installed meanwhile is not used by any
*       program until then.
*
*       THE CALLS
*
*       The calls act on the calling task's current MiniGL context, as GL
*       calls do. Without a current context a call does nothing and raises
*       no error (a result is 0, the error string empty). Errors go where
*       GL keeps them: read them with glGetError(). As in GL, the first
*       error stays until glGetError() reads it. Program objects and
*       fragment shaders belong to the context they were made in (MiniGL
*       has no shared lists) and go with it when it is deleted.
*
*       Every call except r2sGetProgramErrorStringARB() raises
*       GL_INVALID_OPERATION between glBegin() and glEnd() and does
*       nothing.
*
*       MiniGL's own glEnable(), glDisable() and glIsEnabled() do not know
*       GL_VERTEX_PROGRAM_ARB and GL_FRAGMENT_SHADER_ATI: use r2sEnable()
*       and r2sDisable(). Display lists do not record the library's calls;
*       a list replayed while a program or a shader is enabled draws with
*       it.
*
*       While GL_VERTEX_PROGRAM_ARB is enabled without a successfully
*       loaded program bound, or GL_FRAGMENT_SHADER_ATI without a defined
*       shader bound, every draw (glBegin(), glDrawArrays(),
*       glDrawElements(), the draws of glCallList(), the GLU quadrics)
*       raises GL_INVALID_OPERATION and draws nothing. Disable it to draw
*       with the fixed function.
*
*       VERTEX PROGRAMS
*
*       There is no parser for program text on the Amiga. A vertex program
*       is written as ARB_vertex_program 1.0 text and compiled on the host
*       with tools/vpcompile.py (Python 3, in the package's Source drawer)
*       into an RVP blob (src/r200/r2pvs.h): the R200 instructions, the
*       parameter bindings, the literal constants and the source text,
*       big-endian.
*
*       python3 tools/vpcompile.py prog.vp -o prog.rvp
*       python3 tools/vpcompile.py prog.vp -o prog.h --c-array PROG
*       python3 tools/vpcompile.py prog.vp -o prog.rvp --disasm
*
*       The first writes the blob as a file, the second as a C header with
*       static const unsigned char PROG[], the third prints a listing as
*       well. r2sProgramStringARB() takes the blob with the format
*       GL_PROGRAM_FORMAT_RVP_RGL (r200shaders.h) and its length in bytes.
*       It does not take program text: GL_PROGRAM_FORMAT_ASCII_ARB is
*       refused. The text in the blob is there for other implementations;
*       this library does not read it. The library checks every blob again
*       before it takes it, the header and each instruction, so a damaged
*       or foreign blob is refused and never reaches the card.
*
*       v1 limits (vpcompile.py refuses anything else and names the line):
*
*       - 64 R200 instructions (one ARB instruction can become several),
*         96 parameter vectors and 12 temporaries. Each parameter source
*         after the first in one instruction costs a copy, so the
*         instructions run out first. More instructions or parameters: a
*         large program, see below.
*       - One ADDRESS register; ARL and relative addressing of PARAM
*         arrays, array[a.x + n], since RadeonGL 0.74 (minigl.library
*         before that refuses the program).
*       - Inputs: vertex.position (it must be read), vertex.normal,
*         vertex.color (primary) and vertex.texcoord[0..5] (x and y only)
*         -- what MiniGL's vertices carry. The vertices carry a unit's
*         texture coordinates only while the unit has a texture enabled.
*       - Parameters: literals, program.local[0..95], program.env[0..95]
*         and state.matrix.modelview, .projection, .mvp and
*         .texture[0..5], with .inverse, .transpose, .invtrans and
*         .row[n]. No other GL state.
*       - Outputs: result.position (it must be written), result.color
*         (front, primary and secondary), result.fogcoord,
*         result.pointsize and result.texcoord[0..5]. In v1
*         result.fogcoord reaches no pixel: nothing passes it on to the
*         fog stage. For fog, see below. result.pointsize counts only
*         while GL_VERTEX_PROGRAM_POINT_SIZE_ARB is enabled, see below.
*
*       LARGE PROGRAMS
*
*       With --large, vpcompile.py takes up to 128 instructions, up to 192
*       parameter vectors, program.local[0..191] and program.env[0..191].
*       A program over 64 instructions or over 96 parameters is a large
*       one; one that fits the smaller limits comes out the same with and
*       without --large and runs as it always did.
*
*       An older minigl.library refuses a large program
*       (GL_INVALID_OPERATION from r2sProgramStringARB()). Ask first, with
*       r2sGetProgramivARB():
*
*       GL_MAX_PROGRAM_NATIVE_INSTRUCTIONS_ARB - 128, or 64
*       GL_MAX_PROGRAM_NATIVE_PARAMETERS_ARB   - 192, or 96
*
*       What it costs: a large program uses the memory the fixed function
*       keeps its own values in, so all of it, code and parameters, goes to
*       the card once in every frame, after a glClear() and after every
*       draw of the fixed function or of another program. That is some
*       1300 longwords for 128 instructions and 192 parameters, where a
*       small program takes 800 at most. Draws in a row with the same
*       program send only the parameters that changed. So draw everything
*       a large program draws in one go.
*
*       POINT SIZES AND POINT SPRITES
*
*       Since RadeonGL 0.77. With GL_VERTEX_PROGRAM_POINT_SIZE_ARB
*       enabled (r2sEnable() or glEnable()) a program that writes
*       result.pointsize gives each point its own size, in window pixels,
*       so particles of all sizes go out in one draw, one vertex each.
*       Disabled, the default, or with a program that does not write it,
*       glPointSize() counts. Keep the sizes between 1 and the second
*       value of GL_ALIASED_POINT_SIZE_RANGE (glGetFloatv()); a size of 0
*       or below was not tested on the card.
*
*       The sprites themselves are plain MiniGL, with or without a
*       program: glEnable(GL_POINT_SPRITE_ARB), and for each texture unit
*       glTexEnvi(GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, GL_TRUE)
*       stretches the unit's texture over the point, s from left to right
*       and t from top to bottom. The replaced coordinates override what
*       the program writes to result.texcoord[n]. glGetString(
*       GL_EXTENSIONS) lists GL_ARB_point_sprite where both work.
*
*       With 2 x 2 supersampling the driver appends one instruction to
*       such a program, which doubles its sizes, when it has an
*       instruction and a temporary to spare (GL_PROGRAM_INSTRUCTIONS_ARB
*       then counts it). A program without room for it draws its points
*       at half their size there.
*
*       FOG UNDER A PROGRAM
*
*       The fog factor comes from the TCL, and a program replaces the
*       TCL. With GL_FOG on, the R200 still mixes each pixel as
*       f x colour + (1 - f) x fog colour, and takes f from the
*       secondary colour's alpha. So a program that should be fogged
*       works the factor out itself and writes it to
*       result.color.secondary.w: 1 is no fog, 0 the fog colour. For
*       linear fog f = (end - d) / (end - start), d the eye distance.
*       Clamp f to 0..1 in the program: a value above 1 was measured to
*       act as 1, one below 0 was not tested. A program that writes no
*       secondary colour leaves f at 0 while fog is on, so everything it
*       draws comes out in the plain fog colour. Measured on the card
*       with RadeonGL 0.61 (GLBench's shader.vp.fog). A worked example
*       is GLQuake for R200 68k 1.10's shaders/alerpf.vp.
*
*       Example programs are in the Source drawer's shaders/vp:
*       transform.vp, light1.vp (one directional light) and keyblend.vp
*       (GLQuake's keyframe blend done on the card).
*
*       FRAGMENT SHADERS
*
*       Fragment shaders take the extension's calls directly; there is
*       nothing to compile on the host. A shader is defined between
*       r2sBeginFragmentShaderATI() and r2sEndFragmentShaderATI(), and
*       compiled into R200 registers at the next draw.
*
*       r2sColorFragmentOpATI() and r2sAlphaFragmentOpATI() take their
*       source arguments as one array of argc x 3 ULONGs: (arg, rep, mod)
*       of the first argument, then of the second and of the third.
*       r200shaders.h has macros shaped as ATI_fragment_shader's own calls
*       on top of them:
*
*       r2sColorFragmentOp1ATI(op, dst, mask, mod, a1, r1, m1)
*       r2sColorFragmentOp2ATI(op, dst, mask, mod, a1, r1, m1,
*                              a2, r2, m2)
*       r2sColorFragmentOp3ATI(op, dst, mask, mod, a1, r1, m1,
*                              a2, r2, m2, a3, r3, m3)
*       r2sAlphaFragmentOp1ATI(op, dst, mod, a1, r1, m1)
*       r2sAlphaFragmentOp2ATI(op, dst, mod, a1, r1, m1, a2, r2, m2)
*       r2sAlphaFragmentOp3ATI(op, dst, mod, a1, r1, m1, a2, r2, m2,
*                              a3, r3, m3)
*
*       Each macro is a statement (do ... while (0)) with an array of its
*       own: it cannot stand where an expression is expected.
*
*       v1 limits: two passes of up to 8 instruction slots each (a colour
*       op and an alpha op side by side in a slot); registers GL_REG_0_ATI
*       to GL_REG_5_ATI, register n belonging to texture unit n, with one
*       texture read or coordinate pass a register and pass; texture
*       coordinates GL_TEXTURE0_ARB to GL_TEXTURE5_ARB; constants
*       GL_CON_0_ATI to GL_CON_7_ATI, 8 bits a component; 2D textures and
*       cube maps. A unit the shader samples needs its texture bound and
*       enabled (glEnable(GL_TEXTURE_2D) on that unit), and texture
*       coordinates reach the shader only for units with a texture
*       enabled.
*
*       SPEED
*
*       A vertex program reads the vertices that RadeonGL's draw paths
*       send, so the fixed function's rules for speed apply unchanged:
*
*       - An unlocked glDrawArrays() goes vertex by vertex (about 100,000
*         vertices a second). Draw each model inside glLockArraysEXT(0, n)
*         ... glUnlockArraysEXT().
*       - A program that reads vertex.normal makes the vertex layout a lit
*         one, and a lit layout gets a place in the upload cache only by
*         its arrays' addresses, under glHint(GL_RGL_STATIC_ARRAYS_HINT,
*         GL_NICEST). Without the hint, locked or not, every vertex
*         crosses the bus again every frame. With it, the promise is that
*         those arrays' bytes do not change while their addresses stay;
*         GL_FASTEST forgets them all before a program refills one. Keep
*         static models in arrays of their own, and animated ones out of
*         the hint (or under GL_RGL_DYNAMIC_ARRAYS_HINT).
*
*       The hints are RadeonGL's own, GL_RGL_STATIC_ARRAYS_HINT 0x52474C01
*       and GL_RGL_DYNAMIC_ARRAYS_HINT 0x52474C03; r200shaders.h does not
*       define them (glsmoke/glcel.c does). GLCel (banded light, ink
*       outlines, fog; 2528 triangles a frame at 640 x 480 on a Radeon
*       9200 behind a Mediator) ran at 8.1 fps unlocked, or locked without
*       the hint, and at 55.8 fps locked with it.
*
*       THE FIXED FUNCTION AFTER A PROGRAM (RADEONGL 0.61)
*
*       A bound vertex program runs from the second banks of the R200's
*       vector memory: its instructions from 0x180, its parameters from
*       0x100. The instruction store is one, though: instruction i at
*       0x180 + i is the fixed function's vector 0x080 + i, where the
*       fixed function keeps its matrices (0x080 to 0x0A3) and materials
*       (0x0B0 to 0x0B7). A program of more than 8 instructions overwrites
*       the fixed function's modelview-projection matrix (measured with
*       GLBench's shader toggle on the card).
*
*       So every activation of a program sends its code again, and when a
*       program goes off, or a bind or a load leaves no program running,
*       the library forgets what the fixed function keeps in that memory
*       (its matrices, lights, materials, texture matrices and fog
*       parameters): the next fixed-function draw sends all of it again.
*       Programs need do nothing about it; switching between a program and
*       the fixed function costs those uploads. The parameter bank shares
*       its memory with the fixed function's lights and fog in the same way
*       (measured).
*
*   NOTES
*       - At most 16 contexts at a time can hold program objects or
*         fragment shaders. In a 17th, the calls that make names or
*         objects raise GL_OUT_OF_MEMORY.
*       - A task that draws through MiniGL's shared dispatch table
*         (minigl.library has tables of their own for 32 tasks) cannot
*         enable a program or a shader: r2sEnable() raises
*         GL_INVALID_OPERATION, and r2sGetProgramErrorStringARB() says
*         why.
*       - The environment variable RadeonGLVProgBank0=1, read once when
*         the first context makes a program object, puts programs in the
*         first banks, where Mesa puts them, and sends them before every
*         draw: a test switch for the card, not for programs.
*
*   SEE ALSO
*       r200shaders.h, lib/r2s/README.md, tools/vpcompile.py,
*       src/r200/r2pvs.h, src/r200/r2afs.h, glsmoke/glvprog.c,
*       glsmoke/glfprog.c, glsmoke/glcel.c, the ARB_vertex_program and
*       ATI_fragment_shader specifications (registry.khronos.org)
*
*************************************************************************/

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

/****** r200shaders.library/r2sGenProgramsARB ****************************
*
*   NAME
*       r2sGenProgramsARB -- reserve names for vertex programs (V1)
*
*   SYNOPSIS
*       r2sGenProgramsARB(n, programs)
*                         D0 A0
*
*       VOID r2sGenProgramsARB(LONG n, ULONG *programs);
*
*   FUNCTION
*       Writes n program names that are not in use in the current context
*       to programs[0] .. programs[n - 1]: numbers from 1 up, each higher
*       than every name generated or bound in the context so far. A name
*       becomes a program object when it is first bound with
*       r2sBindProgramARB(); until then it is only reserved, and
*       r2sIsProgramARB() returns FALSE for it.
*
*   INPUTS
*       n - how many names, 0 or more.
*
*       programs - an array of n ULONGs for the names.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_VALUE
*           n is negative.
*       GL_OUT_OF_MEMORY
*           No memory, or 16 contexts hold programs already. The names
*           written before the failure stay reserved.
*       GL_INVALID_OPERATION
*           Called between glBegin() and glEnd(): nothing happens.
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       programs is not checked: NULL with n greater than 0 crashes.
*
*   SEE ALSO
*       r2sBindProgramARB(), r2sDeleteProgramsARB(), r2sIsProgramARB()
*
*************************************************************************/
static void L_GenPrograms(register LONG n __asm("d0"), register ULONG *ids __asm("a0"))
{
    ip->GenPrograms(n, ids);
}

/****** r200shaders.library/r2sDeleteProgramsARB *************************
*
*   NAME
*       r2sDeleteProgramsARB -- delete vertex program objects (V1)
*
*   SYNOPSIS
*       r2sDeleteProgramsARB(n, programs)
*                            D0 A0
*
*       VOID r2sDeleteProgramsARB(LONG n, CONST ULONG *programs);
*
*   FUNCTION
*       Deletes the program objects and reserved names programs[0] ..
*       programs[n - 1] of the current context and frees their memory; the
*       names can be used again. Name 0 and names not in use are ignored.
*
*       Deleting the bound program binds 0, no program. While
*       GL_VERTEX_PROGRAM_ARB is enabled, draws then raise
*       GL_INVALID_OPERATION until a loaded program is bound or the enable
*       is cleared; the fixed function's vector memory is sent again at
*       its next draw (see --background--).
*
*   INPUTS
*       n - how many names, 0 or more.
*
*       programs - an array of n names.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_VALUE
*           n is negative.
*       GL_INVALID_OPERATION
*           Called between glBegin() and glEnd(): nothing happens.
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       programs is not checked: NULL with n greater than 0 crashes.
*
*   SEE ALSO
*       r2sGenProgramsARB(), r2sBindProgramARB()
*
*************************************************************************/
static void L_DeletePrograms(register LONG n __asm("d0"), register const ULONG *ids __asm("a0"))
{
    ip->DeletePrograms(n, ids);
}

/****** r200shaders.library/r2sBindProgramARB ****************************
*
*   NAME
*       r2sBindProgramARB -- make a vertex program the current one (V1)
*
*   SYNOPSIS
*       r2sBindProgramARB(target, program)
*                         D0      D1
*
*       VOID r2sBindProgramARB(ULONG target, ULONG program);
*
*   FUNCTION
*       Binds program to GL_VERTEX_PROGRAM_ARB in the current context. An
*       unused name, generated or not, becomes a new program object with
*       no program loaded and its local parameters at (0, 0, 0, 0).
*       Binding 0 means no program.
*
*       The bound program is the one r2sProgramStringARB(),
*       r2sProgramLocalParameter4fvARB() and r2sGetProgramivARB() act on,
*       and the one drawn while GL_VERTEX_PROGRAM_ARB is enabled. Programs
*       can be bound between draws as often as needed: the next draw sends
*       the bound program's code and parameters.
*
*   INPUTS
*       target - GL_VERTEX_PROGRAM_ARB, the only target.
*
*       program - a program name, or 0.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_ENUM
*           target is not GL_VERTEX_PROGRAM_ARB.
*       GL_OUT_OF_MEMORY
*           No memory for the object or the context's program state, or 16
*           contexts hold programs already. The binding stays as it was.
*       GL_INVALID_OPERATION
*           Called between glBegin() and glEnd(): nothing happens.
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       Name 0 is no program object here. ARB_vertex_program has a default
*       program object 0 that programs can be loaded into; with 0 bound,
*       r2sProgramStringARB() and r2sProgramLocalParameter4fvARB() raise
*       GL_INVALID_OPERATION instead. With one target, the extension's
*       GL_INVALID_OPERATION for a name of another target cannot happen.
*
*       Every bind, also while GL_VERTEX_PROGRAM_ARB is disabled, makes
*       the next fixed-function draw send the fixed function's matrices,
*       lights and materials again (see --background--).
*
*   SEE ALSO
*       r2sGenProgramsARB(), r2sProgramStringARB(), r2sEnable(),
*       r2sDeleteProgramsARB()
*
*************************************************************************/
static void L_BindProgram(register ULONG target __asm("d0"), register ULONG id __asm("d1"))
{
    ip->BindProgram(target, id);
}

/****** r200shaders.library/r2sProgramStringARB **************************
*
*   NAME
*       r2sProgramStringARB -- load a compiled vertex program into the
*       bound object (V1)
*
*   SYNOPSIS
*       r2sProgramStringARB(target, format, len, string)
*                           D0      D1      D2   A0
*
*       VOID r2sProgramStringARB(ULONG target, ULONG format, LONG len,
*           CONST_APTR string);
*
*   FUNCTION
*       Loads a vertex program compiled by tools/vpcompile.py, an RVP
*       blob, into the bound program object. The library checks all of the
*       blob before it takes any of it: the magic and version, the counts
*       against the limits, that the blob is as long as its header
*       says, every instruction's opcode, destination and sources, and
*       every parameter binding. Only a blob that passes replaces the
*       object's program; a refused one leaves the object as it was, with
*       its old program, if any, still loaded. The object's local
*       parameters keep their values. The new program takes effect at the
*       next draw.
*
*       What a blob may hold (v1):
*
*       - 1 to 128 instructions, with opcodes vpcompile.py emits; ARL and
*         relative addressing since RadeonGL 0.74.
*       - Up to 192 parameter vectors, bindings and literal constants;
*         temporaries 0 to 11.
*       - Over 64 instructions or 96 parameters: only where
*         r2sGetProgramivARB() names the larger limits (LARGE PROGRAMS in
*         --background--).
*       - Inputs: position (required), normal, primary colour, texture
*         coordinates 0 to 5.
*       - Outputs: position (required, and not written after the
*         instruction the header names as its end), primary and secondary
*         colour, fog, point size, texture coordinates 0 to 5.
*
*   INPUTS
*       target - GL_VERTEX_PROGRAM_ARB.
*
*       format - GL_PROGRAM_FORMAT_RVP_RGL (0x52474C20, r200shaders.h),
*       the blob of tools/vpcompile.py.
*
*       len - the blob's length in bytes: the size of the .rvp file, or
*       sizeof the array of --c-array. Bytes after the blob are ignored;
*       fewer than the blob needs are refused.
*
*       string - the blob. It is read byte by byte, so it may sit at any
*       address.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_ENUM
*           target is not GL_VERTEX_PROGRAM_ARB, or format is neither
*           GL_PROGRAM_FORMAT_RVP_RGL nor GL_PROGRAM_FORMAT_ASCII_ARB.
*       GL_INVALID_OPERATION
*           No program object is bound (0 is bound); format is
*           GL_PROGRAM_FORMAT_ASCII_ARB (no parser on the Amiga); the blob
*           is refused (string NULL, not an RVP blob, another RVP version,
*           over a limit, damaged). Also between glBegin() and glEnd():
*           nothing happens.
*       GL_OUT_OF_MEMORY
*           No memory for a large program; the object is as it was.
*       GL_INVALID_VALUE
*           len is negative.
*
*       After the ASCII format or a refused blob,
*       r2sGetProgramErrorStringARB() says why and
*       GL_PROGRAM_ERROR_POSITION_ARB is 0. A successful load empties the
*       error string and sets the position to -1.
*
*   EXAMPLE
*       PROG made with tools/vpcompile.py prog.vp -o prog.h --c-array PROG
*       (glsmoke/glvprog.c, lib/r2s/README.md):
*
*       #include "prog.h"
*
*       ULONG prog;
*
*       r2sGenProgramsARB(1, &prog);
*       r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog);
*       r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB,
*                           GL_PROGRAM_FORMAT_RVP_RGL, sizeof(PROG), PROG);
*       if (glGetError() != GL_NO_ERROR)
*           Printf("refused: %s\n",
*                  (LONG) r2sGetProgramErrorStringARB());
*       r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 0, values);
*       r2sEnable(GL_VERTEX_PROGRAM_ARB);
*       ... draw as usual: glBegin/glEnd, glDrawArrays,
*       ... glDrawElements, display lists, gluSphere and friends;
*       ... bind another program between draws
*       r2sDisable(GL_VERTEX_PROGRAM_ARB);
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       Differences from ARB_vertex_program: its one format,
*       GL_PROGRAM_FORMAT_ASCII_ARB, is refused, and
*       GL_PROGRAM_FORMAT_RVP_RGL is RadeonGL's own. The error position of
*       a refused program is always 0, not the offset of the offending
*       instruction (vpcompile.py names the line). A program that does not
*       read vertex.position or does not write result.position is refused,
*       as Mesa's R200 driver refuses it; the extension would load it. The
*       extension's minimum of 128 instructions needs --large.
*
*       Every load, like every bind, makes the next fixed-function draw
*       send the fixed function's matrices, lights and materials again
*       (see --background--).
*
*   SEE ALSO
*       r2sBindProgramARB(), r2sGetProgramErrorStringARB(),
*       r2sGetProgramivARB(), r2sEnable(), tools/vpcompile.py,
*       src/r200/r2pvs.h
*
*************************************************************************/
static void L_ProgramString(register ULONG target __asm("d0"), register ULONG format __asm("d1"),
                            register LONG len __asm("d2"), register const void *string __asm("a0"))
{
    ip->ProgramString(target, format, len, string);
}

/****** r200shaders.library/r2sProgramEnvParameter4fvARB *****************
*
*   NAME
*       r2sProgramEnvParameter4fvARB -- set a parameter shared by all
*       vertex programs (V1)
*
*   SYNOPSIS
*       r2sProgramEnvParameter4fvARB(target, index, params)
*                                    D0      D1     A0
*
*       VOID r2sProgramEnvParameter4fvARB(ULONG target, ULONG index,
*           CONST FLOAT *params);
*
*   FUNCTION
*       Sets program.env[index] of the current context to the four floats
*       at params. The environment parameters are the context's, shared by
*       all its vertex programs; they keep their values across binds and
*       loads, and start at (0, 0, 0, 0). No program needs to be bound. A
*       running program gets the new value at the next draw.
*
*   INPUTS
*       target - GL_VERTEX_PROGRAM_ARB.
*
*       index - 0 to 191; to 95 where GL_MAX_PROGRAM_NATIVE_PARAMETERS_ARB
*       is 96.
*
*       params - four FLOATs: x, y, z, w.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_ENUM
*           target is not GL_VERTEX_PROGRAM_ARB.
*       GL_INVALID_VALUE
*           index is past the last one, or params is NULL.
*       GL_OUT_OF_MEMORY
*           No memory for the context's program state, or for the
*           parameters from 96 on (their first use takes 1.5 KB).
*       GL_INVALID_OPERATION
*           Called between glBegin() and glEnd(): nothing happens.
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       Only this vector form exists: no 4f, 4d or 4dv calls, and no call
*       that reads a parameter back. The GL_INVALID_VALUE for params NULL
*       is the library's own.
*
*   SEE ALSO
*       r2sProgramLocalParameter4fvARB(), r2sProgramStringARB()
*
*************************************************************************/
static void L_ProgramEnvParameter4fv(register ULONG target __asm("d0"), register ULONG index __asm("d1"),
                                     register const float *v __asm("a0"))
{
    ip->ProgramEnvParameter(target, index, v);
}

/****** r200shaders.library/r2sProgramLocalParameter4fvARB ***************
*
*   NAME
*       r2sProgramLocalParameter4fvARB -- set a parameter of the bound
*       vertex program (V1)
*
*   SYNOPSIS
*       r2sProgramLocalParameter4fvARB(target, index, params)
*                                      D0      D1     A0
*
*       VOID r2sProgramLocalParameter4fvARB(ULONG target, ULONG index,
*           CONST FLOAT *params);
*
*   FUNCTION
*       Sets program.local[index] of the bound program object to the four
*       floats at params. Every program object has 192 of its own, starting
*       at (0, 0, 0, 0). They can be set as soon as the object is bound,
*       before its first load, and keep their values when another program
*       is loaded into the object. A running program gets the new value at
*       the next draw.
*
*   INPUTS
*       target - GL_VERTEX_PROGRAM_ARB.
*
*       index - 0 to 191; to 95 where GL_MAX_PROGRAM_NATIVE_PARAMETERS_ARB
*       is 96.
*
*       params - four FLOATs: x, y, z, w.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_ENUM
*           target is not GL_VERTEX_PROGRAM_ARB.
*       GL_INVALID_VALUE
*           index is past the last one, or params is NULL.
*       GL_OUT_OF_MEMORY
*           No memory for the object's parameters from 96 on (their first
*           use takes 1.5 KB).
*       GL_INVALID_OPERATION
*           No program object is bound (0 is bound). Also between
*           glBegin() and glEnd(): nothing happens.
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       ARB_vertex_program's default program object 0 does not exist here
*       (see r2sBindProgramARB()). Only this vector form exists, and no
*       call reads a parameter back.
*
*   SEE ALSO
*       r2sProgramEnvParameter4fvARB(), r2sBindProgramARB(),
*       r2sProgramStringARB()
*
*************************************************************************/
static void L_ProgramLocalParameter4fv(register ULONG target __asm("d0"), register ULONG index __asm("d1"),
                                       register const float *v __asm("a0"))
{
    ip->ProgramLocalParameter(target, index, v);
}

/****** r200shaders.library/r2sEnable ************************************
*
*   NAME
*       r2sEnable -- switch vertex programs or fragment shaders on (V1)
*
*   SYNOPSIS
*       r2sEnable(cap)
*                 D0
*
*       VOID r2sEnable(ULONG cap);
*
*   FUNCTION
*       Enables cap in the current context:
*
*       GL_VERTEX_PROGRAM_ARB
*           The bound vertex program replaces the fixed-function transform
*           and lighting.
*       GL_FRAGMENT_SHADER_ATI
*           The bound fragment shader replaces the texture environments.
*       GL_VERTEX_PROGRAM_POINT_SIZE_ARB (since RadeonGL 0.77)
*           While a vertex program runs that writes result.pointsize, each
*           point takes that size instead of glPointSize()'s (see
*           --background--). On its own it changes nothing.
*
*       Either of the first two can run alone, with the fixed function
*       doing the other half, or both together. From then on the calling task's draws send
*       the program's or shader's state before they draw. Enabling what is
*       enabled already changes nothing.
*
*       While enabled, a draw raises GL_INVALID_OPERATION and draws
*       nothing when GL_VERTEX_PROGRAM_ARB has no successfully loaded
*       program bound or GL_FRAGMENT_SHADER_ATI no defined shader, and
*       when the vertex program carries vertex.texcoord[n] of a unit
*       without an enabled texture into the position, a colour, the fog
*       coordinate, the point size or an enabled unit's coordinates (the
*       vertices do not carry that unit's coordinates; passing them on to
*       the unit's own result.texcoord[n] is harmless).
*
*   INPUTS
*       cap - GL_VERTEX_PROGRAM_ARB, GL_FRAGMENT_SHADER_ATI or
*           GL_VERTEX_PROGRAM_POINT_SIZE_ARB.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_ENUM
*           cap is none of the three; minigl.library before RadeonGL 0.77
*           does not know the third.
*       GL_INVALID_OPERATION
*           The task draws through MiniGL's shared dispatch table
*           (minigl.library has tables of their own for 32 tasks): the
*           draw hooks need a table of the task's own.
*           r2sGetProgramErrorStringARB() says so. Also between glBegin()
*           and glEnd(): nothing happens.
*       GL_OUT_OF_MEMORY
*           No memory for the context's program state.
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       MiniGL's glEnable() and glIsEnabled() do not know the first two
*       caps, and there is no call here that reads them back.
*       GL_VERTEX_PROGRAM_POINT_SIZE_ARB is one state behind r2sEnable(),
*       r2sDisable(), glEnable() and glDisable(): glIsEnabled() and
*       glGetIntegerv() read it, whichever call set it. It needs no
*       dispatch table of the task's own, and it stays as it is when
*       programs go on and off.
*
*   SEE ALSO
*       r2sDisable(), r2sBindProgramARB(), r2sBindFragmentShaderATI()
*
*************************************************************************/
static void L_Enable(register ULONG cap __asm("d0"))
{
    ip->EnableCap(cap, 1);
}

/****** r200shaders.library/r2sDisable ***********************************
*
*   NAME
*       r2sDisable -- switch vertex programs or fragment shaders off (V1)
*
*   SYNOPSIS
*       r2sDisable(cap)
*                  D0
*
*       VOID r2sDisable(ULONG cap);
*
*   FUNCTION
*       Disables cap in the current context: the fixed function draws that
*       half again. The bound program or shader stays bound.
*
*       When a vertex program goes off, the next draw sends the fixed
*       function's matrices, lights, materials, texture matrices and fog
*       parameters again, because a program's code overwrites them in the
*       R200's vector memory (RadeonGL 0.61, see --background--). When the
*       fragment shader goes off, the next draw sends the texture
*       environments' registers again. When
*       GL_VERTEX_PROGRAM_POINT_SIZE_ARB goes off (since RadeonGL 0.77;
*       glDisable() does the same), glPointSize() counts again.
*
*   INPUTS
*       cap - GL_VERTEX_PROGRAM_ARB, GL_FRAGMENT_SHADER_ATI or
*           GL_VERTEX_PROGRAM_POINT_SIZE_ARB.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_ENUM
*           cap is none of the three.
*       GL_OUT_OF_MEMORY
*           No memory for the context's program state.
*       GL_INVALID_OPERATION
*           Called between glBegin() and glEnd(): nothing happens.
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       Unlike r2sEnable(), this works in a task on MiniGL's shared
*       dispatch table too. Disabling what is disabled already changes
*       nothing.
*
*   SEE ALSO
*       r2sEnable()
*
*************************************************************************/
static void L_Disable(register ULONG cap __asm("d0"))
{
    ip->EnableCap(cap, 0);
}

/****** r200shaders.library/r2sIsProgramARB ******************************
*
*   NAME
*       r2sIsProgramARB -- does a name hold a vertex program object? (V1)
*
*   SYNOPSIS
*       result = r2sIsProgramARB(program)
*       D0                       D0
*
*       ULONG r2sIsProgramARB(ULONG program);
*
*   FUNCTION
*       Tells whether program names a program object of the current
*       context: a name that was bound at least once and not deleted
*       since, with a program loaded or not.
*
*   INPUTS
*       program - a name.
*
*   RESULT
*       result - 1 for a program object; 0 for 0, for a name only reserved
*       by r2sGenProgramsARB(), for a deleted name, for a fragment shader
*       name, and without a current context.
*
*       Between glBegin() and glEnd(): 0, and GL_INVALID_OPERATION.
*
*   NOTES
*       The result is a ULONG, not a GLboolean.
*
*   SEE ALSO
*       r2sGenProgramsARB(), r2sBindProgramARB()
*
*************************************************************************/
static ULONG L_IsProgram(register ULONG id __asm("d0"))
{
    return ip->IsProgram(id);
}

/****** r200shaders.library/r2sGetProgramivARB ***************************
*
*   NAME
*       r2sGetProgramivARB -- read a vertex program limit or property (V1)
*
*   SYNOPSIS
*       r2sGetProgramivARB(target, pname, params)
*                          D0      D1     A0
*
*       VOID r2sGetProgramivARB(ULONG target, ULONG pname, LONG *params);
*
*   FUNCTION
*       Writes one value to *params. The limits are the same for every
*       program; the NATIVE names give the same values as the others:
*
*       GL_MAX_PROGRAM_INSTRUCTIONS_ARB
*           128 (64 in a RadeonGL without large programs)
*       GL_MAX_PROGRAM_PARAMETERS_ARB
*           192 (96)
*       GL_MAX_PROGRAM_LOCAL_PARAMETERS_ARB
*           192 (96)
*       GL_MAX_PROGRAM_ENV_PARAMETERS_ARB
*           192 (96)
*       GL_MAX_PROGRAM_TEMPORARIES_ARB
*           12
*       GL_MAX_PROGRAM_ATTRIBS_ARB
*           12
*       GL_MAX_PROGRAM_ADDRESS_REGISTERS_ARB
*           0
*
*       The bound program; all 0 while no program is bound or none was
*       loaded into it:
*
*       GL_PROGRAM_INSTRUCTIONS_ARB
*           R200 instructions (the NATIVE name the same).
*       GL_PROGRAM_TEMPORARIES_ARB
*           The highest temporary used, plus 1.
*       GL_PROGRAM_PARAMETERS_ARB
*           Parameter vectors.
*       GL_PROGRAM_ATTRIBS_ARB
*           Inputs read.
*       GL_PROGRAM_ADDRESS_REGISTERS_ARB
*           Always 0.
*       GL_PROGRAM_LENGTH_ARB
*           len of the r2sProgramStringARB() that loaded it.
*       GL_PROGRAM_UNDER_NATIVE_LIMITS_ARB
*           1 for a loaded program (a load refuses any other).
*       GL_PROGRAM_FORMAT_ARB
*           GL_PROGRAM_FORMAT_RVP_RGL for a loaded program, else
*           GL_PROGRAM_FORMAT_ASCII_ARB.
*
*       And the context's:
*
*       GL_PROGRAM_BINDING_ARB
*           The bound name, 0 for none.
*       GL_PROGRAM_ERROR_POSITION_ARB
*           0 after a refused r2sProgramStringARB(), -1 after a successful
*           one and before the first.
*
*   INPUTS
*       target - GL_VERTEX_PROGRAM_ARB.
*
*       pname - one of the names above.
*
*       params - a LONG for the value.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_ENUM
*           target is not GL_VERTEX_PROGRAM_ARB, or pname is none of the
*           above (*params is left alone).
*       GL_INVALID_OPERATION
*           Called between glBegin() and glEnd(): nothing happens.
*
*       params NULL: nothing happens, and no error is raised, not even
*       between glBegin() and glEnd().
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       Differences from ARB_vertex_program: GL_PROGRAM_ERROR_POSITION_ARB
*       is read here, not with glGetIntegerv(), which in MiniGL does not
*       know it. GL_PROGRAM_INSTRUCTIONS_ARB and the other counts are the
*       R200's after translation, not the counts of the ARB text. The
*       attributes are below the extension's minimum: 12 (16), and so are
*       the instructions in a RadeonGL without large programs: 64 (128).
*       One address register since RadeonGL 0.74, 0 before.
*       GL_MAX_PROGRAM_ATTRIBS_ARB says 12, although a v1 program can read
*       9 inputs (position, normal, colour, texture coordinates 0 to 5).
*
*   SEE ALSO
*       r2sProgramStringARB(), r2sGetProgramErrorStringARB()
*
*************************************************************************/
static void L_GetProgramiv(register ULONG target __asm("d0"), register ULONG pname __asm("d1"),
                           register LONG *params __asm("a0"))
{
    ip->GetProgramiv(target, pname, params);
}

/****** r200shaders.library/r2sGetProgramErrorStringARB ******************
*
*   NAME
*       r2sGetProgramErrorStringARB -- why a vertex program was refused
*       (V1)
*
*   SYNOPSIS
*       string = r2sGetProgramErrorStringARB()
*       D0
*
*       CONST_STRPTR r2sGetProgramErrorStringARB(void);
*
*   FUNCTION
*       Returns why the last r2sProgramStringARB() of the current context
*       was refused, as a short English text, or an empty string when the
*       last load succeeded or nothing was refused yet. A refused
*       r2sEnable() (a task on MiniGL's shared dispatch table) writes it
*       too. The fragment shader calls do not.
*
*       The texts of a refused blob:
*
*       not an RVP blob (tools/vpcompile.py)
*       RVP version not supported
*       more instructions than the R200 has (128)
*       more parameters than the R200 has (192)
*       no memory for a large program
*       position end past the program
*       the program must read and write the position
*       the program reads an input v1 does not fetch
*       the program writes an output v1 does not take
*       the blob is shorter than its header says
*       an instruction v1 does not take
*       a temporary past the twelve
*       the position written after its end
*       an output v1 does not write
*       an output the header does not name
*       a source register out of range
*       a parameter binding out of range
*
*       and "no program" for string NULL, "v1 takes programs compiled with
*       tools/vpcompile.py (GL_PROGRAM_FORMAT_RVP_RGL)" for the ASCII
*       format, and "this task has the shared dispatch table (more than 32
*       tasks)" from r2sEnable().
*
*   RESULT
*       string - a NUL-terminated text of at most 99 characters, owned by
*       the library: read it, copy it if it must last, and never change
*       it. The next refused load or enable of the context overwrites it,
*       a successful load empties it. Without a current context, or while
*       nothing was refused, it is an empty string.
*
*   NOTES
*       The one call allowed between glBegin() and glEnd(); it raises no
*       error.
*
*       ARB_vertex_program reads this text with
*       glGetString(GL_PROGRAM_ERROR_STRING_ARB), which MiniGL does not
*       know.
*
*   SEE ALSO
*       r2sProgramStringARB(), r2sGetProgramivARB()
*
*************************************************************************/
static const char *L_GetProgramErrorString(void)
{
    return ip->ErrorString();
}

/* ATI_fragment_shader (2026-12-03, interface version 2) */
/****** r200shaders.library/r2sGenFragmentShadersATI *********************
*
*   NAME
*       r2sGenFragmentShadersATI -- reserve names for fragment shaders
*       (V1)
*
*   SYNOPSIS
*       first = r2sGenFragmentShadersATI(range)
*       D0                               D0
*
*       ULONG r2sGenFragmentShadersATI(ULONG range);
*
*   FUNCTION
*       Reserves range consecutive fragment shader names, none of them in
*       use in the current context, and returns the first. A name becomes
*       a shader object when it is first bound with
*       r2sBindFragmentShaderATI(). Fragment shader names are separate
*       from vertex program names: the same number can be both.
*
*   INPUTS
*       range - how many names, 1 or more.
*
*   RESULT
*       first - the first of the names, or 0 after an error and without a
*       current context. Errors go to glGetError():
*
*       GL_INVALID_VALUE
*           range is 0.
*       GL_INVALID_OPERATION
*           Called between r2sBeginFragmentShaderATI() and
*           r2sEndFragmentShaderATI(), or between glBegin() and glEnd().
*       GL_OUT_OF_MEMORY
*           No memory, or 16 contexts hold programs already.
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*   SEE ALSO
*       r2sBindFragmentShaderATI(), r2sDeleteFragmentShaderATI()
*
*************************************************************************/
static ULONG L_GenFragmentShaders(register ULONG range __asm("d0"))
{
    return ip->GenFragmentShaders(range);
}

/****** r200shaders.library/r2sBindFragmentShaderATI *********************
*
*   NAME
*       r2sBindFragmentShaderATI -- make a fragment shader the current one
*       (V1)
*
*   SYNOPSIS
*       r2sBindFragmentShaderATI(id)
*                                D0
*
*       VOID r2sBindFragmentShaderATI(ULONG id);
*
*   FUNCTION
*       Makes id the current fragment shader of the context: the one a
*       definition (r2sBeginFragmentShaderATI()) records into, and the one
*       drawn while GL_FRAGMENT_SHADER_ATI is enabled. An unused name,
*       generated or not, becomes a new shader object, not defined yet. 0
*       binds the default shader, name 0, which can be defined and drawn
*       like any other, as in Mesa. A shader's own constants come with it.
*
*       While GL_FRAGMENT_SHADER_ATI is enabled, a shader that is not
*       defined makes every draw raise GL_INVALID_OPERATION until it is.
*
*   INPUTS
*       id - a fragment shader name, or 0.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_OPERATION
*           Called between r2sBeginFragmentShaderATI() and
*           r2sEndFragmentShaderATI(): the binding stays. Also between
*           glBegin() and glEnd(): nothing happens.
*       GL_OUT_OF_MEMORY
*           No memory for the object or the context's program state, or 16
*           contexts hold programs already.
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*   SEE ALSO
*       r2sGenFragmentShadersATI(), r2sBeginFragmentShaderATI(),
*       r2sEnable()
*
*************************************************************************/
static void L_BindFragmentShader(register ULONG id __asm("d0"))
{
    ip->BindFragmentShader(id);
}

/****** r200shaders.library/r2sDeleteFragmentShaderATI *******************
*
*   NAME
*       r2sDeleteFragmentShaderATI -- delete a fragment shader (V1)
*
*   SYNOPSIS
*       r2sDeleteFragmentShaderATI(id)
*                                  D0
*
*       VOID r2sDeleteFragmentShaderATI(ULONG id);
*
*   FUNCTION
*       Deletes fragment shader id of the current context, or its reserved
*       name, and frees it; the name can be used again. 0 and names not in
*       use are ignored: the default shader cannot be deleted, it goes
*       with the context.
*
*       Deleting the bound shader binds 0, the default shader. If that was
*       never defined and GL_FRAGMENT_SHADER_ATI is enabled, draws then
*       raise GL_INVALID_OPERATION.
*
*   INPUTS
*       id - a fragment shader name.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_OPERATION
*           Called between r2sBeginFragmentShaderATI() and
*           r2sEndFragmentShaderATI(): nothing is deleted. Also between
*           glBegin() and glEnd(): nothing happens.
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*   SEE ALSO
*       r2sGenFragmentShadersATI(), r2sBindFragmentShaderATI()
*
*************************************************************************/
static void L_DeleteFragmentShader(register ULONG id __asm("d0"))
{
    ip->DeleteFragmentShader(id);
}

/****** r200shaders.library/r2sBeginFragmentShaderATI ********************
*
*   NAME
*       r2sBeginFragmentShaderATI -- start defining the bound fragment
*       shader (V1)
*
*   SYNOPSIS
*       r2sBeginFragmentShaderATI()
*
*       VOID r2sBeginFragmentShaderATI(void);
*
*   FUNCTION
*       Starts the definition of the bound fragment shader; with no shader
*       bound, of the default shader, name 0, whose object is made now.
*       The shader's old definition goes: its setup and arithmetic
*       instructions, and the constants it set (it reads the global
*       constants again unless the new definition sets them).
*
*       Until r2sEndFragmentShaderATI(), r2sPassTexCoordATI() and
*       r2sSampleMapATI() record setup instructions,
*       r2sColorFragmentOpATI() and r2sAlphaFragmentOpATI() arithmetic
*       instructions, and r2sSetFragmentShaderConstantATI() sets the
*       shader's own constants. Other GL calls work as usual in between.
*       r2sGenFragmentShadersATI(), r2sBindFragmentShaderATI(),
*       r2sDeleteFragmentShaderATI() and another
*       r2sBeginFragmentShaderATI() raise GL_INVALID_OPERATION.
*
*       A definition starts in the first pass's setup. The first setup
*       instruction after the first pass's arithmetic starts the second
*       pass, which may read the first pass's registers as coordinates
*       (dependent reads). Limits: two passes; 8 instruction slots a pass;
*       one setup instruction a register and pass, so up to 6 texture
*       reads a pass.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_OPERATION
*           A definition is open already (it stays open); no shader object
*           (16 contexts hold programs already). Also between glBegin()
*           and glEnd(): nothing happens.
*       GL_OUT_OF_MEMORY
*           No memory for the default shader's object or the context's
*           program state.
*
*   EXAMPLE
*       See r2sEndFragmentShaderATI().
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*   BUGS
*       A shader defined for the first time cannot be drawn while
*       GL_FRAGMENT_SHADER_ATI is enabled: draws raise
*       GL_INVALID_OPERATION until r2sEndFragmentShaderATI(). A shader
*       that was defined, bound and enabled before this call is not
*       refused that way: draws before the End use its old definition, or,
*       once the set of units with a texture changes, registers of zeroes.
*       Do not draw with GL_FRAGMENT_SHADER_ATI enabled while the bound
*       shader is being redefined.
*
*   SEE ALSO
*       r2sEndFragmentShaderATI(), r2sPassTexCoordATI(),
*       r2sSampleMapATI(), r2sColorFragmentOpATI(),
*       r2sAlphaFragmentOpATI(), r2sSetFragmentShaderConstantATI()
*
*************************************************************************/
static void L_BeginFragmentShader(void)
{
    ip->BeginFragmentShader();
}

/****** r200shaders.library/r2sEndFragmentShaderATI **********************
*
*   NAME
*       r2sEndFragmentShaderATI -- end the definition of the bound
*       fragment shader (V1)
*
*   SYNOPSIS
*       r2sEndFragmentShaderATI()
*
*       VOID r2sEndFragmentShaderATI(void);
*
*   FUNCTION
*       Ends the definition r2sBeginFragmentShaderATI() started. From now
*       on the shader is defined, even when this call reports an error
*       (the extension's rule, as in Mesa): it then draws the way Mesa
*       would draw it. One pass or two, as the definition went. The next
*       draw with GL_FRAGMENT_SHADER_ATI enabled compiles it into R200
*       registers, for the units that have a texture then, and compiles it
*       again whenever those change.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_OPERATION
*           No definition was open (nothing changes); the first pass of a
*           two-pass shader reads GL_PRIMARY_COLOR_ARB or
*           GL_SECONDARY_INTERPOLATOR_ATI; a pass has no arithmetic
*           instruction (none at all, or a second pass of setup only); no
*           shader object (16 contexts hold programs already). Also
*           between glBegin() and glEnd(): nothing happens.
*
*   EXAMPLE
*       Texture x primary colour, as GL_MODULATE (glsmoke/glfprog.c):
*
*       ULONG s;
*
*       s = r2sGenFragmentShadersATI(1);
*       r2sBindFragmentShaderATI(s);
*       r2sBeginFragmentShaderATI();
*       r2sSampleMapATI(GL_REG_0_ATI, GL_TEXTURE0_ARB, GL_SWIZZLE_STR_ATI);
*       r2sColorFragmentOp2ATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
*                              GL_REG_0_ATI, GL_NONE, GL_NONE,
*                              GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
*       r2sAlphaFragmentOp2ATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE,
*                              GL_REG_0_ATI, GL_NONE, GL_NONE,
*                              GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
*       r2sEndFragmentShaderATI();
*       if (glGetError() != GL_NO_ERROR)
*           ... refused
*       r2sEnable(GL_FRAGMENT_SHADER_ATI);
*       ... draw with texture unit 0's texture bound and enabled
*       r2sDisable(GL_FRAGMENT_SHADER_ATI);
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*   SEE ALSO
*       r2sBeginFragmentShaderATI(), r2sEnable()
*
*************************************************************************/
static void L_EndFragmentShader(void)
{
    ip->EndFragmentShader();
}

/****** r200shaders.library/r2sPassTexCoordATI ***************************
*
*   NAME
*       r2sPassTexCoordATI -- texture coordinates into a register (V1)
*
*   SYNOPSIS
*       r2sPassTexCoordATI(dst, coord, swizzle)
*                          D0   D1     D2
*
*       VOID r2sPassTexCoordATI(ULONG dst, ULONG coord, ULONG swizzle);
*
*   FUNCTION
*       Inside a definition: puts coordinates into register dst, without a
*       texture read. coord GL_TEXTUREn_ARB gives texture unit n's
*       interpolated coordinates; in the second pass, coord GL_REG_n_ATI
*       gives register n as the first pass left it. A setup instruction
*       after the first pass's arithmetic starts the second pass.
*
*   INPUTS
*       dst - GL_REG_0_ATI to GL_REG_5_ATI, not set up yet in this pass.
*
*       coord - GL_TEXTURE0_ARB to GL_TEXTURE5_ARB, or in the second pass
*       GL_REG_0_ATI to GL_REG_5_ATI.
*
*       swizzle - GL_SWIZZLE_STR_ATI (s, t, r), GL_SWIZZLE_STQ_ATI (s, t,
*       q), GL_SWIZZLE_STR_DR_ATI or GL_SWIZZLE_STQ_DQ_ATI (divided by r
*       or by q). A register takes the STR swizzles only.
*
*   RESULT
*       None. Errors go to glGetError(); a refused call records nothing:
*
*       GL_INVALID_OPERATION
*           Not inside a definition; a third pass (a setup instruction
*           after the second pass's arithmetic); dst set up already in
*           this pass; a register as coordinates in the first pass; a
*           register with GL_SWIZZLE_STQ_ATI or GL_SWIZZLE_STQ_DQ_ATI; a
*           texture coordinate set read with an STR swizzle (STR, STR_DR)
*           and with an STQ swizzle (STQ, STQ_DQ) in the same shader. Also
*           between glBegin() and glEnd(): nothing happens.
*       GL_INVALID_ENUM
*           dst is not GL_REG_0_ATI to GL_REG_5_ATI; the coordinates are
*           not GL_REG_0_ATI to GL_REG_5_ATI or GL_TEXTURE0_ARB to
*           GL_TEXTURE5_ARB; swizzle is none of the four.
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       Coordinates reach the shader only for units with a texture
*       enabled. The STR swizzles get r: 0 from glTexCoord2f(), or what a
*       vertex program writes to result.texcoord[n].z.
*
*       Differences from ATI_fragment_shader: the STR/STQ conflict is
*       checked over the whole shader, not per pass, because the R200
*       keeps one choice per coordinate set (as Mesa does).
*       GL_TEXTURE6_ARB and GL_TEXTURE7_ARB are GL_INVALID_ENUM: the R200
*       has 6 texture units.
*
*   SEE ALSO
*       r2sSampleMapATI(), r2sBeginFragmentShaderATI()
*
*************************************************************************/
static void L_PassTexCoord(register ULONG dst __asm("d0"), register ULONG coord __asm("d1"),
                           register ULONG swizzle __asm("d2"))
{
    ip->PassTexCoord(dst, coord, swizzle);
}

/****** r200shaders.library/r2sSampleMapATI ******************************
*
*   NAME
*       r2sSampleMapATI -- a texture read into a register (V1)
*
*   SYNOPSIS
*       r2sSampleMapATI(dst, interp, swizzle)
*                       D0   D1      D2
*
*       VOID r2sSampleMapATI(ULONG dst, ULONG interp, ULONG swizzle);
*
*   FUNCTION
*       Inside a definition: reads the texture bound to unit n, for dst
*       GL_REG_n_ATI, into register dst. interp GL_TEXTUREm_ARB reads at
*       unit m's interpolated coordinates (m need not be n); in the second
*       pass, interp GL_REG_m_ATI reads at the coordinates register m
*       holds after the first pass: a dependent read. A setup instruction
*       after the first pass's arithmetic starts the second pass. Up to 6
*       reads a pass, one a register.
*
*   INPUTS
*       dst - GL_REG_0_ATI to GL_REG_5_ATI, not set up yet in this pass;
*       register n reads unit n's texture.
*
*       interp - GL_TEXTURE0_ARB to GL_TEXTURE5_ARB, or in the second pass
*       GL_REG_0_ATI to GL_REG_5_ATI.
*
*       swizzle - GL_SWIZZLE_STR_ATI, GL_SWIZZLE_STQ_ATI,
*       GL_SWIZZLE_STR_DR_ATI or GL_SWIZZLE_STQ_DQ_ATI (the last two
*       projective). A register takes the STR swizzles only.
*
*   RESULT
*       None. Errors go to glGetError(); a refused call records nothing:
*
*       GL_INVALID_OPERATION
*           Not inside a definition; a third pass (a setup instruction
*           after the second pass's arithmetic); dst set up already in
*           this pass; a register as coordinates in the first pass; a
*           register with GL_SWIZZLE_STQ_ATI or GL_SWIZZLE_STQ_DQ_ATI; a
*           texture coordinate set read with an STR swizzle (STR, STR_DR)
*           and with an STQ swizzle (STQ, STQ_DQ) in the same shader. Also
*           between glBegin() and glEnd(): nothing happens.
*       GL_INVALID_ENUM
*           dst is not GL_REG_0_ATI to GL_REG_5_ATI; the coordinates are
*           not GL_REG_0_ATI to GL_REG_5_ATI or GL_TEXTURE0_ARB to
*           GL_TEXTURE5_ARB; swizzle is none of the four.
*
*   EXAMPLE
*       Two passes, a dependent read at the coordinates the first pass
*       passes on (glsmoke/glfprog.c):
*
*       r2sBeginFragmentShaderATI();
*       r2sPassTexCoordATI(GL_REG_1_ATI, GL_TEXTURE0_ARB,
*                          GL_SWIZZLE_STR_ATI);
*       r2sColorFragmentOp1ATI(GL_MOV_ATI, GL_REG_1_ATI, GL_NONE, GL_NONE,
*                              GL_REG_1_ATI, GL_NONE, GL_NONE);
*       r2sSampleMapATI(GL_REG_0_ATI, GL_REG_1_ATI, GL_SWIZZLE_STR_ATI);
*       r2sColorFragmentOp2ATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
*                              GL_REG_0_ATI, GL_NONE, GL_NONE,
*                              GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
*       r2sEndFragmentShaderATI();
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       Coordinates reach the shader only for units with a texture
*       enabled. The STR swizzles get r: 0 from glTexCoord2f(), or what a
*       vertex program writes to result.texcoord[n].z.
*
*       The unit read needs its texture bound and enabled on it
*       (glEnable(GL_TEXTURE_2D) on that unit). Without one the read is
*       switched off and the register's value is undefined; no error is
*       raised. 2D textures and cube maps: a cube map reads s, t and r as
*       cube coordinates, and only from its own unit's coordinates,
*       r2sSampleMapATI(GL_REG_n_ATI, GL_TEXTUREn_ARB, ...).
*
*       Differences from ATI_fragment_shader: the STR/STQ conflict is
*       checked over the whole shader, not per pass, because the R200
*       keeps one choice per coordinate set (as Mesa does).
*       GL_TEXTURE6_ARB and GL_TEXTURE7_ARB are GL_INVALID_ENUM: the R200
*       has 6 texture units.
*
*   SEE ALSO
*       r2sPassTexCoordATI(), r2sBeginFragmentShaderATI()
*
*************************************************************************/
static void L_SampleMap(register ULONG dst __asm("d0"), register ULONG interp __asm("d1"),
                        register ULONG swizzle __asm("d2"))
{
    ip->SampleMap(dst, interp, swizzle);
}

/****** r200shaders.library/r2sColorFragmentOpATI ************************
*
*   NAME
*       r2sColorFragmentOpATI -- an arithmetic instruction on red, green
*       and blue (V1)
*
*   SYNOPSIS
*       r2sColorFragmentOpATI(op, dst, dstMask, dstMod, argc, args)
*                             D0  D1   D2       D3      D4    A0
*
*       VOID r2sColorFragmentOpATI(ULONG op, ULONG dst, ULONG dstMask,
*           ULONG dstMod, ULONG argc, CONST ULONG *args);
*
*   FUNCTION
*       Inside a definition: one arithmetic instruction on the colour
*       channels, written to register dst. Every colour op opens a new
*       instruction slot of the current pass (8 a pass); an alpha op right
*       after it shares the slot. The first arithmetic instruction ends
*       the pass's setup.
*
*       This is ATI_fragment_shader's ColorFragmentOp1ATI(),
*       ColorFragmentOp2ATI() and ColorFragmentOp3ATI() in one call, the
*       source arguments in an array.
*
*   INPUTS
*       op - GL_MOV_ATI (one argument); GL_ADD_ATI, GL_MUL_ATI,
*       GL_SUB_ATI, GL_DOT3_ATI, GL_DOT4_ATI (two); GL_MAD_ATI,
*       GL_LERP_ATI, GL_CND_ATI, GL_CND0_ATI, GL_DOT2_ADD_ATI (three).
*
*       dst - GL_REG_0_ATI to GL_REG_5_ATI.
*
*       dstMask - GL_NONE (red, green and blue), or an OR of
*       GL_RED_BIT_ATI, GL_GREEN_BIT_ATI and GL_BLUE_BIT_ATI.
*
*       dstMod - GL_NONE or one scale, GL_2X_BIT_ATI, GL_4X_BIT_ATI,
*       GL_8X_BIT_ATI, GL_HALF_BIT_ATI, GL_QUARTER_BIT_ATI or
*       GL_EIGHTH_BIT_ATI; either may have GL_SATURATE_BIT_ATI ORed in.
*
*       argc - 1, 2 or 3: the number of source arguments in args.
*
*       args - argc x 3 ULONGs, for argument k (0, 1, 2):
*
*       args[3 * k]
*           the source: GL_REG_0_ATI to GL_REG_5_ATI, GL_CON_0_ATI to
*           GL_CON_7_ATI, GL_ZERO, GL_ONE, GL_PRIMARY_COLOR_ARB or
*           GL_SECONDARY_INTERPOLATOR_ATI;
*       args[3 * k + 1]
*           the replicate: GL_NONE, GL_RED, GL_GREEN, GL_BLUE or GL_ALPHA;
*       args[3 * k + 2]
*           the modifiers: GL_NONE, or an OR of GL_2X_BIT_ATI,
*           GL_COMP_BIT_ATI, GL_NEGATE_BIT_ATI and GL_BIAS_BIT_ATI.
*
*       The macros r2sColorFragmentOp1ATI() to r2sAlphaFragmentOp3ATI() in
*       r200shaders.h fill the array from ATI_fragment_shader's own
*       argument lists.
*
*   RESULT
*       None. Errors go to glGetError(); a refused call records nothing:
*
*       GL_INVALID_VALUE
*           argc is not 1 to 3, or args is NULL (the library's own check:
*           ATI_fragment_shader's Op1, Op2 and Op3 calls cannot get this
*           wrong).
*       GL_INVALID_OPERATION
*           Not inside a definition; a ninth slot in the pass; GL_DOT4_ATI
*           with a first or second argument GL_SECONDARY_INTERPOLATOR_ATI
*           replicated GL_ALPHA or GL_NONE; a source
*           GL_SECONDARY_INTERPOLATOR_ATI replicated GL_ALPHA; three
*           different constants as the three arguments. Also between
*           glBegin() and glEnd(): nothing happens.
*       GL_INVALID_ENUM
*           dst is not GL_REG_0_ATI to GL_REG_5_ATI; dstMod is neither
*           GL_NONE nor one scale (two scales, or an unknown bit); op is
*           none of the eleven; a source is none of those listed.
*
*   EXAMPLE
*       The macro of glsmoke/glfprog.c,
*
*       r2sColorFragmentOp2ATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
*                              GL_REG_0_ATI, GL_NONE, GL_NONE,
*                              GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
*
*       is this call:
*
*       ULONG args[6];
*
*       args[0] = GL_REG_0_ATI;
*       args[1] = GL_NONE;
*       args[2] = GL_NONE;
*       args[3] = GL_PRIMARY_COLOR_ARB;
*       args[4] = GL_NONE;
*       args[5] = GL_NONE;
*       r2sColorFragmentOpATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
*                             2, args);
*
*       Towards the fog colour in constant 0 by the primary colour's alpha
*       (glsmoke/glcel.c):
*
*       r2sColorFragmentOp3ATI(GL_LERP_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
*                              GL_PRIMARY_COLOR_ARB, GL_ALPHA, GL_NONE,
*                              GL_REG_0_ATI, GL_NONE, GL_NONE,
*                              GL_CON_0_ATI, GL_NONE, GL_NONE);
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       Not checked, as in Mesa: the replicate values (an unknown one acts
*       as GL_NONE), the modifier bits, and argc against op: a missing
*       argument reads as GL_ZERO, so GL_MUL_ATI with argc 1 gives 0.
*
*       dstMask bits above GL_BLUE_BIT_ATI are not checked either; they
*       are ignored.
*
*   BUGS
*       As in Mesa, a second or third argument GL_ZERO is not recorded, so
*       its replicate and modifiers are lost: GL_ZERO with GL_COMP_BIT_ATI
*       reads 0 there, not 1. Use GL_ONE for a one.
*
*   SEE ALSO
*       r2sAlphaFragmentOpATI(), r2sBeginFragmentShaderATI(),
*       r200shaders.h
*
*************************************************************************/
static void L_ColorFragmentOp(register ULONG op __asm("d0"), register ULONG dst __asm("d1"),
                              register ULONG mask __asm("d2"), register ULONG mod __asm("d3"),
                              register ULONG argc __asm("d4"), register const ULONG *args __asm("a0"))
{
    ip->ColorFragmentOp(op, dst, mask, mod, argc, args);
}

/****** r200shaders.library/r2sAlphaFragmentOpATI ************************
*
*   NAME
*       r2sAlphaFragmentOpATI -- an arithmetic instruction on alpha (V1)
*
*   SYNOPSIS
*       r2sAlphaFragmentOpATI(op, dst, dstMod, argc, args)
*                             D0  D1   D2      D3    A0
*
*       VOID r2sAlphaFragmentOpATI(ULONG op, ULONG dst, ULONG dstMod,
*           ULONG argc, CONST ULONG *args);
*
*   FUNCTION
*       Inside a definition: one arithmetic instruction on the alpha
*       channel, written to the alpha of register dst. It shares the slot
*       of the colour op right before it in the same pass, and the two run
*       side by side; after an alpha op, or as the first op of a pass, it
*       opens a slot of its own (8 a pass).
*
*       This is ATI_fragment_shader's AlphaFragmentOp1ATI(),
*       AlphaFragmentOp2ATI() and AlphaFragmentOp3ATI() in one call, the
*       source arguments in an array.
*
*   INPUTS
*       op - GL_MOV_ATI (one argument); GL_ADD_ATI, GL_MUL_ATI,
*       GL_SUB_ATI, GL_DOT3_ATI, GL_DOT4_ATI (two); GL_MAD_ATI,
*       GL_LERP_ATI, GL_CND_ATI, GL_CND0_ATI, GL_DOT2_ADD_ATI (three).
*
*       dst - GL_REG_0_ATI to GL_REG_5_ATI.
*
*       dstMod - GL_NONE or one scale, GL_2X_BIT_ATI, GL_4X_BIT_ATI,
*       GL_8X_BIT_ATI, GL_HALF_BIT_ATI, GL_QUARTER_BIT_ATI or
*       GL_EIGHTH_BIT_ATI; either may have GL_SATURATE_BIT_ATI ORed in.
*
*       argc - 1, 2 or 3: the number of source arguments in args.
*
*       args - argc x 3 ULONGs, for argument k (0, 1, 2):
*
*       args[3 * k]
*           the source: GL_REG_0_ATI to GL_REG_5_ATI, GL_CON_0_ATI to
*           GL_CON_7_ATI, GL_ZERO, GL_ONE, GL_PRIMARY_COLOR_ARB or
*           GL_SECONDARY_INTERPOLATOR_ATI;
*       args[3 * k + 1]
*           the replicate: GL_NONE, GL_RED, GL_GREEN, GL_BLUE or GL_ALPHA;
*       args[3 * k + 2]
*           the modifiers: GL_NONE, or an OR of GL_2X_BIT_ATI,
*           GL_COMP_BIT_ATI, GL_NEGATE_BIT_ATI and GL_BIAS_BIT_ATI.
*
*       The macros r2sColorFragmentOp1ATI() to r2sAlphaFragmentOp3ATI() in
*       r200shaders.h fill the array from ATI_fragment_shader's own
*       argument lists.
*
*   RESULT
*       None. Errors go to glGetError(); a refused call records nothing:
*
*       GL_INVALID_VALUE
*           argc is not 1 to 3, or args is NULL (the library's own check:
*           ATI_fragment_shader's Op1, Op2 and Op3 calls cannot get this
*           wrong).
*       GL_INVALID_OPERATION
*           Not inside a definition; a ninth slot in the pass;
*           GL_DOT3_ATI, GL_DOT4_ATI or GL_DOT2_ADD_ATI without the same
*           op as the colour half of its slot; any op but GL_DOT4_ATI
*           after a colour GL_DOT4_ATI; a source
*           GL_SECONDARY_INTERPOLATOR_ATI replicated GL_ALPHA or GL_NONE;
*           three different constants as the three arguments. Also between
*           glBegin() and glEnd(): nothing happens.
*       GL_INVALID_ENUM
*           dst is not GL_REG_0_ATI to GL_REG_5_ATI; dstMod is neither
*           GL_NONE nor one scale (two scales, or an unknown bit); op is
*           none of the eleven; a source is none of those listed.
*
*   EXAMPLE
*       A colour op and an alpha op in one slot (glsmoke/glfprog.c):
*
*       r2sColorFragmentOp2ATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
*                              GL_REG_0_ATI, GL_NONE, GL_NONE,
*                              GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
*       r2sAlphaFragmentOp2ATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE,
*                              GL_REG_0_ATI, GL_NONE, GL_NONE,
*                              GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       Not checked, as in Mesa: the replicate values (an unknown one acts
*       as GL_NONE), the modifier bits, and argc against op: a missing
*       argument reads as GL_ZERO, so GL_MUL_ATI with argc 1 gives 0.
*
*   BUGS
*       As in Mesa, a second or third argument GL_ZERO is not recorded, so
*       its replicate and modifiers are lost: GL_ZERO with GL_COMP_BIT_ATI
*       reads 0 there, not 1. Use GL_ONE for a one.
*
*   SEE ALSO
*       r2sColorFragmentOpATI(), r2sBeginFragmentShaderATI(),
*       r200shaders.h
*
*************************************************************************/
static void L_AlphaFragmentOp(register ULONG op __asm("d0"), register ULONG dst __asm("d1"),
                              register ULONG mod __asm("d2"), register ULONG argc __asm("d3"),
                              register const ULONG *args __asm("a0"))
{
    ip->AlphaFragmentOp(op, dst, mod, argc, args);
}

/****** r200shaders.library/r2sSetFragmentShaderConstantATI **************
*
*   NAME
*       r2sSetFragmentShaderConstantATI -- set a fragment shader constant
*       (V1)
*
*   SYNOPSIS
*       r2sSetFragmentShaderConstantATI(dst, value)
*                                       D0   A0
*
*       VOID r2sSetFragmentShaderConstantATI(ULONG dst,
*           CONST FLOAT *value);
*
*   FUNCTION
*       Sets constant dst to the four floats at value.
*
*       - Inside a definition: the shader's own constant. It overrides the
*         global one whenever the shader draws, until the shader is
*         defined again.
*       - Outside a definition: the context's global constant, which every
*         shader that does not set that constant itself reads. The bound
*         shader is compiled again at the next draw.
*
*       Each component is clamped to 0 to 1 and kept in 8 bits (rounded to
*       the nearest of 256 steps).
*
*   INPUTS
*       dst - GL_CON_0_ATI to GL_CON_7_ATI.
*
*       value - four FLOATs: red, green, blue, alpha, each 0.0 to 1.0.
*
*   RESULT
*       None. Errors go to glGetError():
*
*       GL_INVALID_ENUM
*           dst is not GL_CON_0_ATI to GL_CON_7_ATI.
*       GL_OUT_OF_MEMORY
*           Outside a definition: no memory for the context's program
*           state.
*       GL_INVALID_OPERATION
*           Called between glBegin() and glEnd(): nothing happens.
*
*       value NULL: nothing happens, and no error is raised, not even
*       between glBegin() and glEnd().
*
*   EXAMPLE
*       A shader of one colour (glsmoke/glfprog.c):
*
*       static const GLfloat magenta[4] = { 1.0f, 0.0f, 1.0f, 1.0f };
*
*       r2sBindFragmentShaderATI(s);
*       r2sBeginFragmentShaderATI();
*       r2sSetFragmentShaderConstantATI(GL_CON_0_ATI, magenta);
*       r2sColorFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
*                              GL_CON_0_ATI, GL_NONE, GL_NONE);
*       r2sEndFragmentShaderATI();
*
*   NOTES
*       Needs the calling task's current MiniGL context; without one the
*       call does nothing and raises no error.
*
*       ATI_fragment_shader leaves values outside 0 to 1 undefined; here
*       they are clamped.
*
*   SEE ALSO
*       r2sBeginFragmentShaderATI(), r2sColorFragmentOpATI()
*
*************************************************************************/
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
