/*
 * test_vbo.c -- the draws from vertex buffer objects (lib/rglvbo.c,
 * 2026-12-29), through the library's own code: rgl31.c's calls make and fill
 * the buffers, rgltable.c keeps the task's dispatch table, the core draws.
 * Only the slots rgl.c and rglcompat.c would fill are this file's (one core
 * call each), and exec's few functions (libmock.h).
 *
 * Every picture is drawn twice: by the context under test, and vertex by
 * vertex (glBegin, glArrayElement) by a context of another task that has no
 * buffers and reads a copy of what they should hold. A key that matches when it
 * should not shows as another picture; one that does not match when it should,
 * as bytes in the stream.
 *
 *   layouts   every layout, every call, the program's hints from memory
 *             beside it: the same dwords; the second draw sends nothing
 *   writes    every way to change a buffer, of each of a draw's buffers
 *   pointers  offsets, strides, another buffer for one array
 *   streamed  a second buffer refilled for each draw
 *   memory    pointers and draws from the program's memory once a buffer was
 *             bound: nothing of the buffers' is touched
 *   short     the short way of a pointer call against the long one
 *   hot       a static buffer refilled again and again, and left alone
 *   heir      one that goes while it is hot, and those made after it
 *   hotlist   an element buffer refilled, drawn in many parts
 *   recent    the range of the list drawn last
 *   rows      GLBench's rows one after the other, many draws in a frame
 *   lists     indices in the program's memory or in a buffer that is not
 *             static; ranges
 *   ranges    many draws of one element buffer, its table
 *   hints     the program's own, before, between and behind; its locks
 *   groups    whatever else is in the task's table
 *   big       more than the lock's way holds, more than 65535 vertices, a cache
 *             too small
 *   lost      the heap rebased, its bytes gone
 *   after     what the current colour is behind a draw
 *   address   an address that comes back
 *   contexts  two of a task; the table when they go
 *   refused   errors, no memory
 *   parts     a mesh drawn in parts, the pointers once: every layout and mode,
 *             dword by dword what a lock and the hints come to
 *   ends      whatever ends that state, or must not: between two parts
 *   meshes    which vertices the parts share, what is counted, the tables
 *   between   parts and all that comes between them, in any order
 *   random    all of it, in any order
 *   alone     a list of a mesh that is drawn without the others from now on
 *   current   a mesh on the short way, and another current value in its middle
 *   showroom  parts that are lit, that have a colour each, that have a sphere
 *             map, many small meshes: GLBench's cars
 *   few       a few parts of a mesh in each frame, in a layout without a key
 *   far       parts with vertices from all over a large mesh
 *   same      one place in a list with hundreds of counts and modes
 *
 * The memory AllocVec gives has 32 bit addresses and comes back at once, the
 * last freed first: the same address as often as can be.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include <exec/memory.h>
#include <proto/exec.h>
#include <libraries/minigl_dispatch.h>
#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglint.h"
#include "rgltable.h"
#include "rglvbo.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "sprite.h"
#include "texlost.h"
#include "r200reg.h"
#include "r2pvs.h"
#include "r2check.h"
#include "r200sim.h"
#include "vp_transform.h"
#include "vp_light1.h"

#define W_          64
#define H_          64
#define COLOR_GPU   0x00020000UL
#define DEPTH_GPU   0x00040000UL
#define TEX_GPU     0x00100000UL
#define TEX_SIZE    0x00800000UL
#define VRAM_SIZE   0x00900000UL
#define STREAM_DW   1500000         /* (glDrawArrays with a q: vertex by vertex, 14 dwords each) */
#define FBTEX       40
#define MARKTEX     41
#define NTEX        42

struct World
{
    struct Rgl rgl;             /* a context: its core first */
    struct R2Cs cs;
    struct Sim sim;
    struct R2ChkState chk;
    ULONG *stream, *vram;
    MGLDispatchTable *tab;
    struct Task *task;
    ULONG done;                 /* dwords the card has run */
    ULONG alive;
};

#define TESTED  0
#define RIGHT   1               /* what is right */
#define SECOND  2               /* of the first one's task */
static struct World world[3];
static struct World *cur;
#define X       ((GLcontext) &cur->rgl)
#define T       (cur->tab)
#define CORE(x) ((struct Core *) (void *) (x))      /* (first in it) */
#define core    (cur->rgl.core)

static MGLDispatchTable tab_ours, tab_right;
static char task_ours, task_right;
static struct CoreVProg prog, lit_prog;  /* position and colour; position and normal, a light in two locals */
static int verbose;

/* --- exec, and what the library's other objects have --------------------------------- */

GLcontext Rgl_CurrentContext;
struct Rgl *rgl_list;
const char Back_IdString[] = "";

/* AllocVec: classes of a power of two, the last freed first; a word before
 * and one behind each piece, what is freed overwritten */
#define POOL_SIZE   (64UL << 20)
#define CLASSES     27
static UBYTE pool[POOL_SIZE] __attribute__((aligned(16)));
static ULONG pool_used;
static UBYTE *pool_free[CLASSES];
static LONG allocs, alloc_fail = -1;    /* pieces out; >= 0: so many more, then none */

APTR AllocVec(ULONG size, ULONG flags)
{
    ULONG k;
    UBYTE *p;

    if (alloc_fail == 0)
        return NULL;
    if (alloc_fail > 0)
        alloc_fail--;
    for (k = 6; (1UL << k) < size + 24; k++)
        ;
    if ((p = pool_free[k]) != NULL)
        memcpy(&pool_free[k], p + 16, sizeof(p));
    else
    {
        if (pool_used + (1UL << k) > POOL_SIZE)
        {
            printf("test_vbo: the pool is full\n");
            exit(1);
        }
        p = pool + pool_used;
        pool_used += 1UL << k;
    }
    ((ULONG *) (void *) p)[0] = k;
    ((ULONG *) (void *) p)[1] = size;
    memset(p + 16, (flags & MEMF_CLEAR) ? 0 : 0xaa, size);
    memset(p + 16 + size, 0x5a, 4);
    allocs++;
    return p + 16;
}

void FreeVec(APTR mem)
{
    static const UBYTE end[4] = { 0x5a, 0x5a, 0x5a, 0x5a };
    UBYTE *p;
    ULONG k, size;

    if (mem == NULL)
        return;
    p = (UBYTE *) mem - 16;
    k = ((ULONG *) (void *) p)[0];
    size = ((ULONG *) (void *) p)[1];
    CHECK(k < CLASSES);                         /* (freed twice) */
    CHECK_INT(memcmp((UBYTE *) mem + size, end, 4), 0);
    memset(mem, 0xdd, size);
    ((ULONG *) (void *) p)[0] = 0xdeadUL;
    memcpy(mem, &pool_free[k], sizeof(p));
    pool_free[k] = p;
    allocs--;
}

APTR AllocMem(ULONG size, ULONG flags) { return AllocVec(size, flags); }
void CopyMem(const void *from, void *to, ULONG size) { memcpy(to, from, size); }
void Forbid(void) { }
void Permit(void) { }
struct Task *FindTask(STRPTR name) { (void) name; return cur->task; }
struct MsgPort *FindPort(STRPTR name) { (void) name; return NULL; }
LONG EasyRequest(struct Window *w, struct EasyStruct *es, ULONG *idcmp, ...) { (void) w; (void) es; (void) idcmp; return 0; }
void CurrentTime(ULONG *s, ULONG *us) { *s = 1; *us = 0; }

static const char *blend_probe = NULL;
LONG GetVar(STRPTR name, STRPTR buf, LONG size, LONG flags)
{
    (void) flags;
    if (blend_probe == NULL || strcmp((const char *) name, "RadeonGLBlendProbe") != 0 || size < 2)
        return -1;
    strcpy((char *) buf, blend_probe);
    return (LONG) strlen(blend_probe);
}

MGLDispatchTable *Shell_TaskTable(void) { return T; }
struct Core *Rglc_TaskCore(void) { return &core; }

void RglHook_GLNewList(GLcontext context, GLuint list, GLenum mode);
void Rgldl_FreeBase(struct Rgl *r);
void FixHook_GLNewList(GLcontext context, GLuint list, GLenum mode) { RglHook_GLNewList(context, list, mode); }
void RglHook_MGLDeleteContext(GLcontext context)
{
    struct Rgl **pp;

    for (pp = &rgl_list; *pp != NULL && *pp != (struct Rgl *) context; pp = &(*pp)->next)
        ;
    if (*pp != NULL)
        *pp = (*pp)->next;                  /* rgl.c: off the list, then freed */
    Rgldl_FreeBase((struct Rgl *) context);
}

/* --- the slots rgl.c, rgllight.c and rglcompat.c fill --------------------------------- */

static void T_GLBegin(GLcontext x, GLenum m) { Core_Begin(CORE(x), m); }
static void T_GLEnd(GLcontext x) { Core_End(CORE(x)); }
static void T_GLVertex4f(GLcontext x, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { Core_Vertex4f(CORE(x), a, b, c, d); }
static void T_GLVertex3fv(GLcontext x, GLfloat *v) { Core_Vertex4f(CORE(x), v[0], v[1], v[2], 1.0f); }
static void T_GLNormal3f(GLcontext x, GLfloat a, GLfloat b, GLfloat c) { Core_Normal3f(CORE(x), a, b, c); }
static void T_GLColor4f(GLcontext x, GLfloat r, GLfloat g, GLfloat b, GLfloat a) { Core_Color4f(CORE(x), r, g, b, a); }
/* (and q is 1 again: rglcoord4.c Q_GLTexCoord2f, which the library puts into the slot) */
static void T_GLTexCoord2f(GLcontext x, GLfloat s, GLfloat t) { Core_TexCoord2f(CORE(x), s, t); CORE(x)->cur_qx[0] = 0; }
static void T_GLMultiTexCoord2f(GLcontext x, GLenum u, GLfloat s, GLfloat t)
{
    Core_MultiTexCoord2f(CORE(x), u, s, t);
    CORE(x)->cur_qx[u - GL_TEXTURE0_ARB] = 0;
}
static void T_GLLoadIdentity(GLcontext x) { Core_LoadIdentity(CORE(x)); }
static void T_GLOrtho(GLcontext x, GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) { Core_Ortho(CORE(x), l, r, b, t, n, f); }
static void T_GLTranslatef(GLcontext x, GLfloat a, GLfloat b, GLfloat c) { Core_Translatef(CORE(x), a, b, c); }
static void T_GLViewport(GLcontext x, GLint a, GLint b, GLsizei w, GLsizei h) { Core_Viewport(CORE(x), a, b, (LONG) w, (LONG) h); }
static void T_GLScissor(GLcontext x, GLint a, GLint b, GLsizei w, GLsizei h) { Core_Scissor(CORE(x), a, b, (LONG) w, (LONG) h); }
static void T_GLFrontFace(GLcontext x, GLenum m) { Core_FrontFace(CORE(x), m); }
static void T_GLCullFace(GLcontext x, GLenum m) { Core_CullFace(CORE(x), m); }
static void T_GLBindTexture(GLcontext x, GLenum t, GLuint n) { Core_BindTexture(CORE(x), t, n); }
static void T_GLActiveTextureARB(GLcontext x, GLenum u) { Core_ActiveTexture(CORE(x), u); }
static void T_GLClientActiveTextureARB(GLcontext x, GLenum u) { Core_ClientActiveTexture(CORE(x), u); }
static void T_GLTexEnvi(GLcontext x, GLenum t, GLenum p, GLint v) { Core_TexEnvi(CORE(x), t, p, v); }
static void T_GLTexParameteri(GLcontext x, GLenum t, GLenum p, GLint v) { Core_TexParameteri(CORE(x), t, p, v); }
static GLboolean T_GLIsEnabled(GLcontext x, GLenum c) { return (GLboolean) Core_IsEnabled(CORE(x), c); }
static void T_MGLSetState(GLcontext x, GLenum cap, GLboolean on) { Core_Enable(CORE(x), cap, on); }
static void T_GLPolygonMode(GLcontext x, GLenum f, GLenum m) { Rgltab_PolygonMode(CORE(x), f, m); }
static void T_GLShadeModel(GLcontext x, GLenum m) { Core_ShadeModel(CORE(x), m); }
static void T_GLClear(GLcontext x, GLbitfield m) { Core_Clear(CORE(x), (ULONG) m); }
static void T_GLHint(GLcontext x, GLenum t, GLenum m) { Core_Hint(CORE(x), t, m); }
static void T_GLGetIntegerv(GLcontext x, GLenum p, GLint *v) { Core_GetIntegerv(CORE(x), p, v); }
static void T_GLDrawArrays(GLcontext x, GLenum m, GLint f, GLsizei n) { Core_DrawArraysX(CORE(x), m, f, (LONG) n); }
void RglHook_GLDrawElements(GLcontext x, GLenum m, GLsizei n, GLenum t, const GLvoid *i) { Core_DrawElements(CORE(x), m, (LONG) n, t, i); }
static void T_GLArrayElement(GLcontext x, GLint i) { Core_ArrayElement(CORE(x), i); }
static void T_GLMultiDrawArrays(GLcontext x, GLenum m, const GLint *f, const GLsizei *n, GLsizei k)
{
    GLsizei i;

    for (i = 0; i < k; i++)                     /* (compat.c; GLsizei is not LONG here) */
        Core_DrawArraysX(CORE(x), m, f[i], (LONG) n[i]);
}
static void T_GLEnableClientState(GLcontext x, GLenum c) { Core_EnableClientState(CORE(x), c, 1); }
static void T_GLDisableClientState(GLcontext x, GLenum c) { Core_EnableClientState(CORE(x), c, 0); }
static ULONG pointer_calls;          /* those that go the whole way */
void Hook_GLVertexPointer(GLcontext x, GLint n, GLenum t, GLsizei s, const GLvoid *p) { pointer_calls++; Core_VertexPointer(CORE(x), n, t, (LONG) s, p); }
void Hook_GLColorPointer(GLcontext x, GLint n, GLenum t, GLsizei s, const GLvoid *p) { pointer_calls++; Core_ColorPointer(CORE(x), n, t, (LONG) s, p); }
void Hook_GLTexCoordPointer(GLcontext x, GLint n, GLenum t, GLsizei s, const GLvoid *p) { pointer_calls++; Core_TexCoordPointer(CORE(x), n, t, (LONG) s, p); }
void Hook_GLNormalPointer(GLcontext x, GLenum t, GLsizei s, const GLvoid *p) { pointer_calls++; Core_NormalPointer(CORE(x), t, (LONG) s, p); }
void Hook_GLTexCoord2f(GLcontext x, GLfloat s, GLfloat t) { (void) x; Core_TexCoord2f(&core, s, t); }
void Hook_GLIndexPointer(GLcontext x, GLenum t, GLsizei s, const GLvoid *p) { Core_IndexPointer(CORE(x), t, (LONG) s, p); }
void Hook_GLEdgeFlagPointer(GLcontext x, GLsizei s, const GLvoid *p) { Core_EdgeFlagPointer(CORE(x), (LONG) s, p); }
void Hook_GLInterleavedArrays(GLcontext x, GLenum f, GLsizei s, const GLvoid *p) { Core_InterleavedArrays(CORE(x), f, (LONG) s, p); }
static void T_GLUnlockArrays(GLcontext x) { Core_UnlockArrays(CORE(x)); }
void RglHook_GLGetFloatv(GLcontext x, GLenum p, GLfloat *v) { (void) x; (void) p; (void) v; CHECK(0); }   /* (not one of ours) */
void RglHook_GLMatrixMode(GLcontext x, GLenum m) { Core_MatrixMode(CORE(x), m); }
void Ss_Units(GLcontext x, ULONG *rx, ULONG *ry) { (void) x; *rx = *ry = 1; }
UBYTE *Ss_CopyRect(struct Rgl *r, LONG x, LONG y, LONG w, LONG h) { (void) r; (void) x; (void) y; (void) w; (void) h; return NULL; }
void SsHook_GLReadPixels(GLcontext x, GLint a, GLint b, GLsizei w, GLsizei h, GLenum f, GLenum t, GLvoid *p)
{
    (void) x; (void) a; (void) b; (void) w; (void) h; (void) f; (void) t; (void) p;
}
void RglHook_GLCopyTexSubImage2D(GLcontext x, GLenum t, GLint l, GLint xo, GLint yo, GLint a, GLint b, GLsizei w,
                                 GLsizei h)
{
    (void) x; (void) t; (void) l; (void) xo; (void) yo; (void) a; (void) b; (void) w; (void) h;
}

const MGLDispatchTable MiniGLDispatchTable =
{
    .currentContext = &Rgl_CurrentContext,
    .GLBegin = T_GLBegin, .GLEnd = T_GLEnd, .GLVertex4f = T_GLVertex4f, .GLVertex3fv = T_GLVertex3fv,
    .GLNormal3f = T_GLNormal3f, .GLColor4f = T_GLColor4f, .GLTexCoord2f = T_GLTexCoord2f,
    .GLMultiTexCoord2fARB = T_GLMultiTexCoord2f,
    .GLLoadIdentity = T_GLLoadIdentity, .GLOrtho = T_GLOrtho, .GLTranslatef = T_GLTranslatef,
    .GLViewport = T_GLViewport, .GLScissor = T_GLScissor, .GLFrontFace = T_GLFrontFace, .GLCullFace = T_GLCullFace,
    .GLBindTexture = T_GLBindTexture, .GLActiveTextureARB = T_GLActiveTextureARB,
    .GLClientActiveTextureARB = T_GLClientActiveTextureARB, .GLTexEnvi = T_GLTexEnvi,
    .GLTexParameteri = T_GLTexParameteri, .GLIsEnabled = T_GLIsEnabled, .MGLSetState = T_MGLSetState,
    .GLPolygonMode = T_GLPolygonMode, .GLShadeModel = T_GLShadeModel, .GLClear = T_GLClear, .GLHint = T_GLHint,
    .GLGetIntegerv = T_GLGetIntegerv,
    .GLDrawArrays = T_GLDrawArrays, .GLDrawElements = Hook_GLDrawElements, .GLArrayElement = T_GLArrayElement,
    .GLMultiDrawArrays = T_GLMultiDrawArrays, .GLDrawRangeElements = Hook_GLDrawRangeElements,
    .GLEnableClientState = T_GLEnableClientState, .GLDisableClientState = T_GLDisableClientState,
    .GLVertexPointer = Hook_GLVertexPointer, .GLColorPointer = Hook_GLColorPointer,
    .GLTexCoordPointer = Hook_GLTexCoordPointer, .GLNormalPointer = Hook_GLNormalPointer,
    .GLIndexPointer = Hook_GLIndexPointer, .GLEdgeFlagPointer = Hook_GLEdgeFlagPointer,
    .GLInterleavedArrays = Hook_GLInterleavedArrays,
    .GLLockArrays = Hook_GLLockArrays, .GLUnlockArrays = T_GLUnlockArrays,
    /* the library's own */
    .GLMatrixMode = Hook_GLMatrixMode, .GLNewList = Hook_GLNewList, .GLEndList = Hook_GLEndList,
    .GLCallList = Hook_GLCallList, .GLGenFramebuffers = Hook_GLGenFramebuffers,
    .GLBindFramebuffer = Hook_GLBindFramebuffer, .GLFramebufferTexture2D = Hook_GLFramebufferTexture2D,
    .GLCheckFramebufferStatus = Hook_GLCheckFramebufferStatus, .GLLogicOp = Hook_GLLogicOp,
    .GLPolygonStipple = Hook_GLPolygonStipple, .GLClipPlane = Hook_GLClipPlane,
    .GLVertexBlendARB = Hook_GLVertexBlendARB, .GLWeightfvARB = Hook_GLWeightfvARB,
    .GLGenBuffers = Hook_GLGenBuffers, .GLDeleteBuffers = Hook_GLDeleteBuffers, .GLBindBuffer = Hook_GLBindBuffer,
    .GLBufferData = Hook_GLBufferData, .GLBufferSubData = Hook_GLBufferSubData, .GLMapBuffer = Hook_GLMapBuffer,
    .GLUnmapBuffer = Hook_GLUnmapBuffer
};

/* --- the contexts ---------------------------------------------------------------------- */

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return AllocVec(size, MEMF_CLEAR); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; FreeVec(mem); }
static void Render(void);
static ULONG idles;
static LONG HostIdle(APTR env) { (void) env; idles++; Render(); return 0; }  /* the stream is full: the card reads it */

static void Enter(ULONG w)
{
    cur = &world[w];
    Rgl_CurrentContext = X;
}

/* the checker reads every index from the heap */
static LONG Peek(APTR ctx, ULONG gpu, ULONG *val)
{
    if (gpu < TEX_GPU || gpu + 4 > TEX_GPU + TEX_SIZE)
        return -1;
    *val = ((struct World *) ctx)->vram[gpu / 4];
    return 0;
}

static ULONG unlisted;               /* a register r2check.c does not know (the stipple's) may be in it */
static ULONG unseen;                 /* the TCL's vertex blending, which r200sim.c does not draw */

/* what the context has sent since: run on its card */
static void Render(void)
{
    struct R2ChkCfg cfg;
    struct R2ChkError err;
    ULONG n;
    LONG e;

    CHECK_INT(cur->cs.error, R2_OK);
    n = (ULONG) (cur->cs.ptr - cur->stream);
    CHECK(n < STREAM_DW);
    if (n == cur->done)
        return;
    Sim_Run(&cur->sim, cur->stream + cur->done, n - cur->done);
    if (!unseen)
        CHECK_INT(cur->sim.unsupported, 0);
    CHECK_INT(cur->sim.pvs_errors, 0);
    memset(&cfg, 0, sizeof(cfg));
    cfg.range[0].gpu = COLOR_GPU;  cfg.range[0].size = DEPTH_GPU - COLOR_GPU;
    cfg.range[0].kinds = R2K_COLOR | R2K_TEXTURE;
    cfg.range[1].gpu = DEPTH_GPU;  cfg.range[1].size = TEX_GPU - DEPTH_GPU; cfg.range[1].kinds = R2K_DEPTH;
    cfg.range[2].gpu = TEX_GPU;    cfg.range[2].size = TEX_SIZE;
    cfg.range[2].kinds = R2K_TEXTURE | R2K_COLOR | R2K_VERTEX | R2K_INDEX;
    cfg.nranges = 3;
    cfg.peek = Peek;
    cfg.peek_ctx = cur;
    e = R2Chk_Run(&cfg, &cur->chk, cur->stream + cur->done, n - cur->done, 1, cur->done, &err);
    if (unlisted && e == R2CE_REG)
        e = R2CE_OK;
    if (e != R2CE_OK)
        printf("  checker %s at %lu what 0x%lx value 0x%lx\n", R2Chk_ErrorName(e), (unsigned long) err.at,
               (unsigned long) err.what, (unsigned long) err.value);
    CHECK_INT(e, R2CE_OK);
    cur->done = n;
}

/* the frame's end: the card has read the stream */
static void Frame(void)
{
    Render();
    cur->cs.ptr = cur->stream;
    cur->done = 0;
    Core_GpuIdle(&core);
    cur->rgl.frame++;
    Core_UCacheFrame(&core);
}

static void Delete(ULONG w)
{
    if (!world[w].alive)
        return;
    Enter(w);
    VProg_Free(&core);
    Hook_MGLDeleteContext(X);
    Core_Free(&core);
    cur->alive = 0;
}

static ULONG heap_size;             /* the next context's, 0: TEX_SIZE */

static void Create(ULONG w, MGLDispatchTable *t, struct Task *task)
{
    struct CoreTarget tg;
    struct CoreEnv e;
    static ULONG mark[8 * 8];
    ULONG i, u;

    Delete(w);
    Enter(w);
    memset(&cur->rgl, 0, sizeof(cur->rgl));
    cur->tab = t;
    cur->task = task;
    if (cur->stream == NULL)
    {
        cur->stream = (ULONG *) malloc(STREAM_DW * 4);
        cur->vram = (ULONG *) malloc(VRAM_SIZE);
    }
    if (cur->stream == NULL || cur->vram == NULL)
        exit(1);
    memset(cur->vram, 0, VRAM_SIZE);
    cur->done = 0;
    R2Cs_InitBuffer(&cur->cs, cur->stream, STREAM_DW, 1);
    tg.width = W_;
    tg.height = H_;
    tg.color_gpu = COLOR_GPU;
    tg.color_pitch = W_;
    tg.color_format = R_COLOR_FORMAT_RGB565;
    tg.depth_gpu = DEPTH_GPU;
    tg.depth_pitch = W_;
    e.alloc = HostAlloc;
    e.alloc_raw = NULL;
    e.free = HostFree;
    e.wait_idle = HostIdle;
    e.env = NULL;
    CHECK_INT(Core_Init(&core, &cur->cs, &e, &tg, TEX_GPU, cur->vram + TEX_GPU / 4,
                        heap_size ? heap_size : TEX_SIZE), GL_NO_ERROR);
    cur->rgl.owner = task;
    cur->rgl.next = rgl_list;
    rgl_list = &cur->rgl;
    cur->alive = 1;
    Sim_Init(&cur->sim, cur->vram, 0, VRAM_SIZE, 1, 1);
    R2Chk_Reset(&cur->chk);
    Core_Enable(&core, GL_DITHER, 0);
    for (i = 0; i < 64; i++)
        mark[i] = R2Cs_Swap32(((i * 0x25UL) << 24) | ((i * 0x51UL & 0xff) << 16) | ((255 - i * 3) << 8) | 0xffUL);
    for (i = FBTEX; i < NTEX; i++)
    {
        Core_BindTexture(&core, GL_TEXTURE_2D, i);
        Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        if (i == FBTEX)
            Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, W_, H_, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        else
            Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, mark);
    }
    for (u = 0; u < 2; u++)
    {
        Core_ActiveTexture(&core, GL_TEXTURE0_ARB + u);
        Core_BindTexture(&core, GL_TEXTURE_2D, MARKTEX);
    }
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    T->GLMatrixMode(X, GL_PROJECTION);
    T->GLLoadIdentity(X);
    T->GLOrtho(X, 0.0, (double) W_, 0.0, (double) H_, -300.0, 300.0);
    T->GLMatrixMode(X, GL_MODELVIEW);
    T->GLLoadIdentity(X);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* A new context under test, and the one that shows what is right */
static void Fresh(void)
{
    LONG out;

    Delete(SECOND);
    Delete(TESTED);
    Delete(RIGHT);
    out = allocs;
    CHECK_INT(out, 0);                          /* all given back */
    CHECK(rgl_list == NULL);
    memcpy(&tab_ours, &MiniGLDispatchTable, sizeof(tab_ours));
    memcpy(&tab_right, &MiniGLDispatchTable, sizeof(tab_right));
    core31_tab_used = 0;
    core_autoix_ask = NULL;
    core_autoix_fixed = 121;
    core_autoix_least = 0;
    Create(RIGHT, &tab_right, (struct Task *) (void *) &task_right);
    Create(TESTED, &tab_ours, (struct Task *) (void *) &task_ours);
}

/* --- the meshes ---------------------------------------------------------------------------- */

/* the arrays, as rglvbo.c counts them */
enum { VA_, CA_, NA_, T0_, T1_, NARR };

struct Array
{
    ULONG on;
    LONG size;
    ULONG type;
    LONG stride;
    GLuint buf;                     /* 0: memory */
    ULONG off;
    const UBYTE *copy;              /* what is right: vertex 0 in this file's own memory */
};

#define MAXV    70000
struct Vert                         /* one interleaved vertex */
{
    float p[3];
    GLubyte c[4];
    float n[3];
    float s0[2], s1[2];
    float q0[4], q1[4];             /* the same places with a q of their own (coord4.c) */
};

static struct Vert mesh[MAXV];
static UWORD list[200000];
static ULONG list32[4096];
static struct Array arr[NARR];

/* a grid of w x h vertices over the picture, its triangles */
static ULONG grid_v, grid_i;
static void Grid(ULONG w, ULONG h, ULONG seed)
{
    ULONG x, y, i, r;
    struct Vert *v;

    grid_v = w * h;
    r = seed * 7919 + 17;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
        {
            v = &mesh[y * w + x];
            r = r * 1103515245 + 12345;
            v->p[0] = 2.0f + 60.0f * (float) x / (float) (w - 1) + (float) ((r >> 16) & 3) * 0.3f;
            v->p[1] = 2.0f + 60.0f * (float) y / (float) (h - 1) + (float) ((r >> 19) & 3) * 0.3f;
            v->p[2] = (float) ((r >> 21) & 7);
            v->c[0] = (GLubyte) (r >> 8);
            v->c[1] = (GLubyte) (r >> 13);
            v->c[2] = (GLubyte) (r >> 17);
            v->c[3] = 255;
            v->n[0] = (float) ((r >> 9) & 15) / 20.0f;
            v->n[1] = (float) ((r >> 14) & 15) / 20.0f;
            v->n[2] = 1.0f;
            v->s0[0] = (float) x / 5.0f + (float) (r & 7);
            v->s0[1] = (float) y / 7.0f;
            v->s1[0] = (float) y / 4.0f;
            v->s1[1] = (float) x / 6.0f + (float) ((r >> 4) & 7);
            v->q0[3] = 0.5f + (float) ((r >> 11) & 7) * 0.25f;
            v->q0[0] = v->s0[0] * v->q0[3];
            v->q0[1] = v->s0[1] * v->q0[3];
            v->q0[2] = 0.0f;
            v->q1[3] = 0.5f + (float) ((r >> 15) & 7) * 0.25f;
            v->q1[0] = v->s1[0] * v->q1[3];
            v->q1[1] = v->s1[1] * v->q1[3];
            v->q1[2] = 0.0f;
        }
    for (i = y = 0; y + 1 < h; y++)
        for (x = 0; x + 1 < w; x++)
        {
            r = y * w + x;
            if (i + 6 > sizeof(list) / 2)
                break;
            list[i++] = (UWORD) r;
            list[i++] = (UWORD) (r + 1);
            list[i++] = (UWORD) (r + w);
            list[i++] = (UWORD) (r + 1);
            list[i++] = (UWORD) (r + w + 1);
            list[i++] = (UWORD) (r + w);
        }
    grid_i = i;
}

/* what the arrays are for. The upload cache has an address key for all
 * but the last three (array.c VertexKey): one unlit unit without a colour
 * array in A, R, G, B, or two units with one, go by their bytes, or not at all */
enum { L_COLOUR, L_WORLD, L_MODEL, L_LIT, L_LITTEX, L_BARE, L_LITCOL, L_KEYED, L_TEX1 = L_KEYED, L_TEXCOL, L_TEX2COL,
       L_Q0, L_Q1, NLAY };          /* (four coordinates, 2026-12-29: by their bytes) */
static const char *const lay_name[NLAY] = { "colour", "world", "model", "lit", "littex", "bare", "litcol", "tex1",
                                            "texcol", "tex2col", "q0", "q1" };
static ULONG lay;

static void ArrayOf(ULONG k, LONG size, ULONG type, ULONG at)
{
    arr[k].on = 1;
    arr[k].size = size;
    arr[k].type = type;
    arr[k].stride = sizeof(struct Vert);
    arr[k].buf = 0;
    arr[k].off = at;
    arr[k].copy = (const UBYTE *) mesh + at;
}

#define AT(m) ((ULONG) (size_t) &((struct Vert *) 0)->m)

static void State(ULONG unit, ULONG cap, ULONG on)
{
    T->GLActiveTextureARB(X, GL_TEXTURE0_ARB + unit);
    T->MGLSetState(X, cap, (GLboolean) on);
    T->GLActiveTextureARB(X, GL_TEXTURE0_ARB);
}

/* the state of a layout, in the context entered */
static void LayState(void)
{
    static const GLenum cs[3] = { GL_VERTEX_ARRAY, GL_COLOR_ARRAY, GL_NORMAL_ARRAY };
    ULONG k, u, lit;

    lit = lay == L_LIT || lay == L_LITTEX || lay == L_LITCOL;
    T->MGLSetState(X, GL_LIGHTING, (GLboolean) lit);
    T->MGLSetState(X, GL_LIGHT0, (GLboolean) lit);
    T->MGLSetState(X, GL_COLOR_MATERIAL, (GLboolean) (lay == L_LITCOL));
    for (u = 0; u < 2; u++)
        State(u, GL_TEXTURE_2D, arr[T0_ + u].on);
    for (k = 0; k < 3; k++)
        if (arr[k].on)
            T->GLEnableClientState(X, cs[k]);
        else
            T->GLDisableClientState(X, cs[k]);
    for (u = 0; u < 2; u++)
    {
        T->GLClientActiveTextureARB(X, GL_TEXTURE0_ARB + u);
        if (arr[T0_ + u].on)
            T->GLEnableClientState(X, GL_TEXTURE_COORD_ARRAY);
        else
            T->GLDisableClientState(X, GL_TEXTURE_COORD_ARRAY);
    }
    T->GLClientActiveTextureARB(X, GL_TEXTURE0_ARB);
}

static void Layout(ULONG l)
{
    lay = l;
    memset(arr, 0, sizeof(arr));
    ArrayOf(VA_, 3, GL_FLOAT, AT(p));
    if (l == L_COLOUR || l == L_LITCOL || l == L_TEXCOL || l == L_TEX2COL || l == L_Q1)
        ArrayOf(CA_, 4, GL_UNSIGNED_BYTE, AT(c));
    if (l == L_MODEL)
        ArrayOf(CA_, 4, MGL_UBYTE_ARGB, AT(c));
    if (l == L_LIT || l == L_LITTEX || l == L_LITCOL)
        ArrayOf(NA_, 3, GL_FLOAT, AT(n));
    if (l == L_WORLD || l == L_MODEL || l == L_LITTEX || l == L_TEX1 || l == L_TEXCOL || l == L_TEX2COL)
        ArrayOf(T0_, 2, GL_FLOAT, AT(s0));
    if (l == L_WORLD || l == L_TEX2COL)
        ArrayOf(T1_, 2, GL_FLOAT, AT(s1));
    if (l == L_Q0)
        ArrayOf(T0_, 4, GL_FLOAT, AT(q0));
    if (l == L_Q1)
    {
        ArrayOf(T0_, 2, GL_FLOAT, AT(s0));
        ArrayOf(T1_, 4, GL_FLOAT, AT(q1));
    }
    LayState();
    Enter(RIGHT);
    LayState();
    Enter(TESTED);
}

/* the pointer calls of the context entered: right 1, from the copies */
static void PointAt(ULONG k, ULONG right)
{
    const GLvoid *p;
    struct Array *a;

    a = &arr[k];
    if (!right)
        T->GLBindBuffer(X, GL_ARRAY_BUFFER, a->buf);
    p = (right || a->buf == 0) ? (const GLvoid *) a->copy : (const GLvoid *) (size_t) a->off;
    if (k == VA_)
        T->GLVertexPointer(X, a->size, a->type, a->stride, p);
    else if (k == CA_)
        T->GLColorPointer(X, a->size, a->type, a->stride, p);
    else if (k == NA_)
        T->GLNormalPointer(X, a->type, a->stride, p);
    else
    {
        T->GLClientActiveTextureARB(X, GL_TEXTURE0_ARB + k - T0_);
        T->GLTexCoordPointer(X, a->size, a->type, a->stride, p);
        T->GLClientActiveTextureARB(X, GL_TEXTURE0_ARB);
    }
}

static void Point(ULONG right)
{
    ULONG k;

    for (k = 0; k < NARR; k++)
        if (arr[k].on)
            PointAt(k, right);
}

static GLuint NewBuf(ULONG target, const void *p, ULONG size, ULONG usage)
{
    GLuint b;

    T->GLGenBuffers(X, 1, &b);
    T->GLBindBuffer(X, target, b);
    T->GLBufferData(X, target, (GLsizeiptr) size, p, usage);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    return b;
}

/* --- the pictures ---------------------------------------------------------------------------- */

static ULONG pic[2][W_ * H_];
static ULONG in_fb;                 /* drawn into the framebuffer's texture */

static void Keep(ULONG *p)
{
    ULONG x, y;

    for (y = 0; y < H_; y++)
        for (x = 0; x < W_; x++)
            p[y * W_ + x] = in_fb ? Sim_Pixel(&cur->sim, core.tex[FBTEX]->gpu, W_, R_COLOR_FORMAT_ARGB8888, x, y)
                                  : Sim_Pixel(&cur->sim, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, x, y);
}

/* The draw to come: these pixels are its own */
static void Wipe(void)
{
    T->GLClear(X, GL_COLOR_BUFFER_BIT);
}

struct Draw
{
    ULONG mode, count;
    ULONG type;                     /* 0: glDrawArrays */
    const void *right;              /* the indices as they should be */
    ULONG first;
};

static ULONG Ix(const struct Draw *d, ULONG i)
{
    return d->type == 0 ? d->first + i : d->type == GL_UNSIGNED_SHORT ? ((const UWORD *) d->right)[i]
         : d->type == GL_UNSIGNED_BYTE ? ((const UBYTE *) d->right)[i] : ((const ULONG *) d->right)[i];
}

/* the current values, before a draw: what the arrays do not give */
static float now_green = 0.7f, now_nx = 0.0f;
static float now_st[4] = { 0.3f, 0.4f, 0.6f, 0.2f };     /* unit 0, unit 1 */

static void Current(void)
{
    T->GLColor4f(X, 0.9f, now_green, 0.2f, 1.0f);
    T->GLNormal3f(X, now_nx, 0.0f, 1.0f - now_nx * 0.5f);
    T->GLTexCoord2f(X, now_st[0], now_st[1]);
    T->GLMultiTexCoord2fARB(X, GL_TEXTURE1_ARB, now_st[2], now_st[3]);
}

/* vertex by vertex, in the context that has no buffers */
static void Right(const struct Draw *d)
{
    ULONG i;

    Enter(RIGHT);
    Point(1);
    Current();
    Wipe();
    T->GLBegin(X, d->mode);
    for (i = 0; i < d->count; i++)
        T->GLArrayElement(X, (GLint) Ix(d, i));
    T->GLEnd(X);
    Render();
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Keep(pic[1]);
    Frame();
    Enter(TESTED);
}

static ULONG lit_least = 200;       /* pixels a picture must have at least */
static ULONG quiet_fail;

/* the picture the context under test has, against what is right */
static ULONG Same(const struct Draw *d, const char *name)
{
    ULONG i, bad, on;

    Render();
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Keep(pic[0]);
    Right(d);
    for (i = bad = on = 0; i < W_ * H_; i++)
    {
        bad += pic[0][i] != pic[1][i];
        on += pic[1][i] != 0;
    }
    if (bad != 0 && !quiet_fail && (tk_fail < 40 || verbose))
        printf("  %s (%s): %lu of %lu pixels wrong\n", name, lay_name[lay], (unsigned long) bad, (unsigned long) on);
    if (!quiet_fail && on < lit_least)
        printf("  %s (%s): %lu pixels are not much of a picture\n", name, lay_name[lay], (unsigned long) on);
    if (!quiet_fail)
    {
        CHECK_INT(bad, 0);
        CHECK(on >= lit_least);
    }
    return bad;
}

/* what a draw put on the bus */
static ULONG bytes_was;
static ULONG lock_was;
static void Meter(void)
{
    bytes_was = core.stat_stream_bytes;
    lock_was = core.stat_lock_draws;
}
/* (a draw outside the lock's way has its vertices in the command buffer: one
 * byte more than nothing) */
static ULONG Sent(void) { return core.stat_stream_bytes - bytes_was + (core.stat_lock_draws == lock_was); }

/* one draw of the tested context: wiped, drawn, compared; the bytes it sent.
 * eb: the element buffer (0: from memory), off into it */
enum { HOW_ELEMENTS, HOW_RANGE, HOW_ARRAYS, HOW_MULTI, HOW_ELEMENT, NHOW };
static ULONG range_lo, range_hi;

static void Issue(const struct Draw *d, ULONG how, GLuint eb, ULONG off)
{
    const GLvoid *p;
    GLint f[2];
    GLsizei n[2];
    ULONG i;

    p = eb ? (const GLvoid *) (size_t) off : (const GLvoid *) d->right;
    if (how <= HOW_RANGE)
        T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, eb);
    if (how == HOW_ELEMENTS)
        T->GLDrawElements(X, d->mode, (GLsizei) d->count, d->type, p);
    else if (how == HOW_RANGE)
        T->GLDrawRangeElements(X, d->mode, range_lo, range_hi, (GLsizei) d->count, d->type, p);
    else if (how == HOW_ARRAYS)
        T->GLDrawArrays(X, d->mode, (GLint) d->first, (GLsizei) d->count);
    else if (how == HOW_MULTI)
    {
        f[0] = (GLint) d->first;
        n[0] = (GLsizei) (d->count / 2 / 12 * 12);
        f[1] = (GLint) (d->first + (ULONG) n[0]);
        n[1] = (GLsizei) d->count - n[0];
        T->GLMultiDrawArrays(X, d->mode, f, n, 2);
    }
    else
    {
        T->GLBegin(X, d->mode);
        for (i = 0; i < d->count; i++)
            T->GLArrayElement(X, (GLint) Ix(d, i));
        T->GLEnd(X);
    }
}

/* What rglvbo.c has noted of the meshes in parts, right behind a draw: nothing
 * points into memory that has gone, and the vertices held are all in the buffers */
static void Sound(void)
{
    const struct RglVbo *x;
    const struct V31Buf *b, *o;
    const struct VboRange *e;
    MGLDispatchTable now;
    ULONG h, i, k, found;

    if ((x = cur->rgl.vbo) == NULL)
        return;
    if (cur->rgl.tab_armed && (cur->rgl.tab_hooks & 4) == 0)
    {
        /* (rglvbo.c Vbo_Sync changes four slots: the same table as from the start. With
         * a program it leaves that to rgltable.c, whose LIT may stay a while then:
         * vprog.c has a normal for its own draw. Its slots ask for one themselves) */
        now = *T;
        h = cur->rgl.tab_hooks;
        Rgltab_TableReset(&cur->rgl);
        CHECK_INT(memcmp(&now, T, sizeof(now)), 0);
        CHECK_HEX(cur->rgl.tab_hooks, h);
    }
    for (h = 0; h < VBO_HASH; h++)
        for (b = x->hash[h]; b != NULL; b = b->next)
            if (b->range != NULL)
            {
                for (i = 0; i < b->range_size; i++)
                {
                    e = b->range[i].next;
                    if (e != NULL && (const UBYTE *) e >= pool && (const UBYTE *) e < pool + POOL_SIZE
                        && (e < b->range || e >= b->range + b->range_size))
                        CHECK_INT(i, 0xffffffffUL);     /* (a table that has gone) */
                }
                CHECK(b->link == (struct VboRange **) &b->part
                      || ((const UBYTE *) b->link > (const UBYTE *) b->range
                          && (const UBYTE *) b->link < (const UBYTE *) (b->range + b->range_size)));
            }
    if ((core.lk_valid & VBO_HELD) == 0)
        return;
    CHECK(x->hold_n == x->hold_hi - x->hold_lo + 1 && x->hold_n <= 12288);
    for (k = 0; k < VBO_KINDS; k++)
        if ((x->on >> k) & 1)
            CHECK(x->hold_hi * x->from[k].step < x->from[k].room);
    for (k = 0; k < VBO_ARRAYS && x->hold_buf[k] != NULL; k++)
    {
        for (o = NULL, h = 0; h < VBO_HASH; h++)
            for (b = x->hash[h]; b != NULL; b = b->next)
                if (b == x->hold_buf[k])
                    o = b;
        for (found = i = 0; i < k; i++)
            found |= (x->hold_buf[i] == x->hold_buf[k]);
        CHECK(o != NULL && !found);
    }
}

static ULONG each_pointer;          /* a pointer call before each draw: not a mesh in parts */

static ULONG Shot(const struct Draw *d, ULONG how, GLuint eb, ULONG off, const char *name)
{
    ULONG was[7];
    ULONG sent;

    if (each_pointer)
        PointAt(VA_, 0);
    Current();
    Wipe();
    Meter();
    was[0] = core.static_arrays;
    was[1] = core.static_indices;
    was[2] = core.static_gen;
    was[3] = core.static_tag;
    was[4] = core.dynamic_arrays;
    was[5] = (ULONG) core.lock_first;
    was[6] = (ULONG) core.lock_count;
    Issue(d, how, eb, off);
    /* (the program's own: a hint that is lost shows in no picture) */
    CHECK_INT(core.static_arrays, was[0]);
    CHECK_INT(core.static_indices, was[1]);
    CHECK_INT(core.static_gen, was[2]);
    CHECK_INT(core.static_tag, was[3]);
    CHECK_INT(core.dynamic_arrays, was[4]);
    CHECK_INT(core.lock_count, was[6]);
    if (was[6] != 0)
        CHECK_INT(core.lock_first, was[5]);
    sent = Sent();
    CHECK_INT(core.lock_count, 0);
    Sound();
    (void) Same(d, name);
    return sent;
}

/* the mesh of Grid in one buffer, its list in another */
static GLuint vb, ib;
static struct Draw whole;

static void Load(ULONG usage)
{
    ULONG k;

    vb = NewBuf(GL_ARRAY_BUFFER, mesh, grid_v * sizeof(struct Vert), usage);
    ib = NewBuf(GL_ELEMENT_ARRAY_BUFFER, list, grid_i * 2, usage);
    for (k = 0; k < NARR; k++)
        arr[k].buf = vb;
    whole.mode = GL_TRIANGLES;
    whole.count = grid_i;
    whole.type = GL_UNSIGNED_SHORT;
    whole.right = list;
    whole.first = 0;
}

static void Start(ULONG l, ULONG w, ULONG h, ULONG usage)
{
    Fresh();
    Grid(w, h, 1);
    Layout(l);
    Load(usage);
    Point(0);
}

/* the vertex program of this file reads the position and the colour */
static ULONG HasColour(ULONG l) { return l == L_COLOUR || l == L_LITCOL || l == L_TEXCOL || l == L_TEX2COL; }

static ULONG HasNormal(ULONG l) { return l == L_LIT || l == L_LITTEX || l == L_LITCOL; }
static ULONG HasProgram(ULONG l) { return HasColour(l) || HasNormal(l); }       /* (what it reads, in arrays) */

/* The table of the task as a program without buffers has it */
static ULONG TableIs(const MGLDispatchTable *t)
{
    return t->GLDrawElements == MiniGLDispatchTable.GLDrawElements && t->GLDrawArrays == MiniGLDispatchTable.GLDrawArrays
        && t->GLMultiDrawArrays == MiniGLDispatchTable.GLMultiDrawArrays
        && t->GLDrawRangeElements == MiniGLDispatchTable.GLDrawRangeElements
        && t->GLVertexPointer == MiniGLDispatchTable.GLVertexPointer;
}

/* the program's own hints */
static void Hints(ULONG arrays, ULONG indices)
{
    T->GLHint(X, GL_RGL_STATIC_ARRAYS_HINT, arrays);
    T->GLHint(X, GL_RGL_STATIC_INDICES_HINT, indices);
}

static ULONG rseed;

static ULONG Rnd(ULONG n)
{
    rseed = rseed * 1664525UL + 1013904223UL;
    return ((rseed >> 8) & 0xffffffUL) % n;
}

/* --- layouts ------------------------------------------------------------------------------------ */

static ULONG first_dw[STREAM_DW];

/* Every layout, every call. The same draws from the program's memory, locked
 * and under its hints, are what they should come to, dword by dword */
static void test_layouts(void)
{
    static const char *const how_name[NHOW] = { "elements", "range", "arrays", "multi", "arrayelement" };
    static ULONG strip[4096];
    struct Draw d;
    char name[80];
    ULONG l, how, i, n, n2, sent, big;

    for (big = 0; big < 2; big++)
        for (l = 0; l < NLAY; l++)
            for (how = 0; how < NHOW; how++)
            {
                snprintf(name, sizeof(name), "layouts-%s-%s", lay_name[l], how_name[how]);
                Start(l, big ? 40 : 6, big ? 30 : 5, GL_STATIC_DRAW);
                d = whole;
                range_lo = 0;
                range_hi = grid_v - 1;
                if (how == HOW_ARRAYS || how == HOW_MULTI)
                {
                    d.type = 0;
                    d.first = 1;
                    d.count = (grid_v - 1) / 3 * 3;
                }
                n = (ULONG) (cur->cs.ptr - cur->stream);
                for (i = 0; i < 4; i++)
                {
                    if (i == 2)
                        Frame();
                    sent = Shot(&d, how, ib, 0, name);
                    if (how == HOW_ELEMENT)
                        continue;
                    /* (no key for the last ones' vertices. But the same list again and no
                     * pointer between: as in a lock, from the second one of a frame on) */
                    if ((l < L_KEYED && i > 0) || (how <= HOW_RANGE && i == 3 && l < L_Q0))
                        CHECK_INT(sent, 0);
                    else
                        CHECK(sent != 0);
                }
                CHECK_INT(core.static_arrays, 0);
                CHECK_INT(core.static_indices, 0);
                /* and in a lock of the program's */
                T->GLLockArrays(X, 0, (GLsizei) grid_v);
                for (i = 0; i < 2 && how <= HOW_ARRAYS; i++)
                {
                    Current();
                    Wipe();
                    Meter();
                    Issue(&d, how, ib, 0);
                    CHECK_INT(core.lock_count, grid_v);
                    if (l < L_KEYED && how <= HOW_RANGE)
                        CHECK_INT(Sent(), 0);           /* (the lock is what the draw takes itself) */
                    else if (l < L_KEYED && i == 1)
                        CHECK(Sent() <= d.count * 2 + 4);
                    (void) Same(&d, name);
                }
                T->GLUnlockArrays(X);
                if (how != HOW_ELEMENTS)
                    continue;
                /* the stream: from the buffers ... */
                Start(l, big ? 40 : 6, big ? 30 : 5, GL_STATIC_DRAW);
                n = (ULONG) (cur->cs.ptr - cur->stream);
                Issue(&d, how, ib, 0);
                Issue(&d, how, ib, 0);
                n2 = (ULONG) (cur->cs.ptr - cur->stream) - n;
                memcpy(first_dw, cur->stream + n, n2 * 4);
                /* ... and from memory, under the program's hints */
                Start(l, big ? 40 : 6, big ? 30 : 5, GL_STATIC_DRAW);
                for (i = 0; i < NARR; i++)
                    arr[i].buf = 0;
                Point(0);
                T->GLHint(X, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
                T->GLHint(X, GL_RGL_STATIC_INDICES_HINT, GL_NICEST);
                n = (ULONG) (cur->cs.ptr - cur->stream);
                for (i = 0; i < 2; i++)
                {
                    T->GLLockArrays(X, 0, (GLsizei) grid_v);
                    Issue(&d, how, 0, 0);
                    T->GLUnlockArrays(X);
                }
                CHECK_INT((ULONG) (cur->cs.ptr - cur->stream) - n, n2);
                CHECK_INT(memcmp(first_dw, cur->stream + n, n2 * 4), 0);
            }
    /* every mode, as elements and as arrays; short draws; 8 and 32 bit lists */
    lit_least = 5;
    for (l = 0; l < NLAY; l++)
        for (i = GL_POINTS; i <= GL_POLYGON; i++)
            for (n = 0; n < 2; n++)
            {
                Start(l, 10, 9, GL_STATIC_DRAW);
                snprintf(name, sizeof(name), "layouts-mode%lu-%lu", (unsigned long) i, (unsigned long) n);
                d = whole;
                d.mode = i;
                d.count = (n == 0) ? 60 : 12;
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, name);
                sent = Shot(&d, HOW_ELEMENTS, ib, 0, name);
                if (l < L_KEYED && i != GL_LINE_LOOP)
                    CHECK_INT(sent, 0);
                (void) Shot(&d, HOW_ELEMENTS, 0, 0, name);
                d.type = 0;
                d.first = 3;
                (void) Shot(&d, HOW_ARRAYS, 0, 0, name);
                sent = Shot(&d, HOW_ARRAYS, 0, 0, name);
                if (l < L_KEYED && i != GL_LINE_LOOP)
                    CHECK_INT(sent, 0);
                for (n2 = 0; n2 < 3; n2++)
                {
                    static const ULONG types[3] = { GL_UNSIGNED_BYTE, GL_UNSIGNED_SHORT, GL_UNSIGNED_INT };
                    ULONG k;
                    GLuint b;

                    for (k = 0; k < 64; k++)
                    {
                        if (n2 == 0)
                            ((UBYTE *) strip)[k] = (UBYTE) list[k];
                        else if (n2 == 1)
                            ((UWORD *) (void *) strip)[k] = list[k];
                        else
                            strip[k] = list[k];
                    }
                    d.type = types[n2];
                    d.right = strip;
                    d.count = (n == 0) ? 60 : 12;
                    b = NewBuf(GL_ELEMENT_ARRAY_BUFFER, strip, 256, GL_STATIC_DRAW);
                    (void) Shot(&d, HOW_ELEMENTS, b, 0, name);
                    (void) Shot(&d, HOW_ELEMENTS, b, 0, name);
                    (void) Shot(&d, HOW_ELEMENTS, 0, 0, name);
                }
                Frame();
            }
    lit_least = 200;
}

/* --- writes ---------------------------------------------------------------------------------- */

/* the mesh in buffers of its own for each array */
static GLuint sep[NARR];

static void Separate(ULONG usage)
{
    ULONG k;

    for (k = 0; k < NARR; k++)
    {
        sep[k] = 0;
        if (!arr[k].on)
            continue;
        sep[k] = NewBuf(GL_ARRAY_BUFFER, mesh, grid_v * sizeof(struct Vert), usage);
        arr[k].buf = sep[k];
    }
    ib = NewBuf(GL_ELEMENT_ARRAY_BUFFER, list, grid_i * 2, usage);
    whole.mode = GL_TRIANGLES;
    whole.count = grid_i;
    whole.type = GL_UNSIGNED_SHORT;
    whole.right = list;
    whole.first = 0;
    Point(0);
}

enum { WR_SAME, WR_LARGER, WR_NULLSUB, WR_SUB, WR_MAP, WR_MAPRO, WR_DELETE, WR_DYNAMIC, WR_USAGE, WR_TWICE, NWR };
static const char *const wr_name[NWR] = { "same", "larger", "null-sub", "sub", "map", "map-ro", "delete", "dynamic",
                                          "usage", "twice" };

static ULONG same_place = 1;        /* a buffer made anew gets the address of the one deleted */

/* write p into the buffer *b (bound to target), one way */
static void Write_(ULONG way, ULONG target, GLuint *b, const void *p, ULONG size)
{
    void *m;
    void *was;
    ULONG i;

    T->GLBindBuffer(X, target, *b);
    if (way == WR_SAME)
        T->GLBufferData(X, target, (GLsizeiptr) size, p, GL_STATIC_DRAW);
    else if (way == WR_LARGER)
        T->GLBufferData(X, target, (GLsizeiptr) (size + 100), p, GL_STATIC_DRAW);
    else if (way == WR_NULLSUB)
    {
        T->GLBufferData(X, target, (GLsizeiptr) size, NULL, GL_STATIC_DRAW);
        T->GLBufferSubData(X, target, 0, (GLsizeiptr) size, p);
    }
    else if (way == WR_SUB)
    {
        for (i = 0; i < 4; i++)
            T->GLBufferSubData(X, target, (GLintptr) (i * (size / 4 & ~3UL)),
                               (GLsizeiptr) (i == 3 ? size - 3 * (size / 4 & ~3UL) : size / 4 & ~3UL),
                               (const UBYTE *) p + i * (size / 4 & ~3UL));
    }
    else if (way == WR_MAP)
    {
        m = T->GLMapBuffer(X, target, GL_WRITE_ONLY);
        CHECK(m != NULL);
        if (m != NULL)
            memcpy(m, p, size);
        CHECK_INT(T->GLUnmapBuffer(X, target), GL_TRUE);
    }
    else if (way == WR_MAPRO)
    {
        m = T->GLMapBuffer(X, target, GL_READ_ONLY);
        CHECK(m != NULL);
        CHECK_INT(T->GLUnmapBuffer(X, target), GL_TRUE);
    }
    else if (way == WR_DELETE)
    {
        was = world[TESTED].rgl.vbo->ab != NULL && target == GL_ARRAY_BUFFER ? world[TESTED].rgl.vbo->ab->data
              : world[TESTED].rgl.vbo->eb != NULL ? world[TESTED].rgl.vbo->eb->data : NULL;
        T->GLDeleteBuffers(X, 1, b);
        T->GLGenBuffers(X, 1, b);
        T->GLBindBuffer(X, target, *b);
        T->GLBufferData(X, target, (GLsizeiptr) size, p, GL_STATIC_DRAW);
        CHECK(!same_place
              || was == (target == GL_ARRAY_BUFFER ? world[TESTED].rgl.vbo->ab : world[TESTED].rgl.vbo->eb)->data);
    }
    else if (way == WR_DYNAMIC)
        T->GLBufferData(X, target, (GLsizeiptr) size, p, GL_DYNAMIC_DRAW);
    else if (way == WR_USAGE)
    {
        /* dynamic, drawn by the caller, then static again */
        T->GLBufferData(X, target, (GLsizeiptr) size, p, GL_STATIC_DRAW);
    }
    else
    {
        T->GLBufferData(X, target, (GLsizeiptr) size, NULL, GL_STATIC_DRAW);
        T->GLBufferData(X, target, (GLsizeiptr) size, p, GL_STATIC_DRAW);
    }
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void test_writes(void)
{
    static struct Vert other[1200];
    static struct Vert old[1200];
    static UWORD ix[8000];
    ULONG l, way, k, i, sent, size, only;
    struct Draw d;
    char name[80];

    for (l = 0; l < NLAY; l++)
        for (way = 0; way < NWR; way++)
            for (k = 0; k <= NARR; k++)             /* NARR: the element buffer */
            {
                Fresh();
                Grid(12, 10, 1);
                Layout(l);
                if (k < NARR && !arr[k].on)
                    continue;
                snprintf(name, sizeof(name), "writes-%s-%lu", wr_name[way], (unsigned long) k);
                Separate(GL_STATIC_DRAW);
                size = grid_v * sizeof(struct Vert);
                (void) Shot(&whole, HOW_ELEMENTS, ib, 0, name);
                (void) Shot(&whole, HOW_ELEMENTS, ib, 0, name);
                /* other bytes: a copy of its own for the array that has them */
                memcpy(old, mesh, size);
                Grid(12, 10, 5);
                memcpy(other, mesh, size);
                memcpy(mesh, old, size);
                d = whole;
                if (way != WR_MAPRO)
                {
                    if (k < NARR)
                        arr[k].copy = (const UBYTE *) other + arr[k].off;
                    else
                    {
                        for (i = 0; i < grid_i; i++)
                            ix[i] = list[(i * 7 + 3) % grid_i];
                        d.right = ix;
                    }
                }
                if (way == WR_USAGE)
                {
                    Write_(WR_DYNAMIC, k < NARR ? GL_ARRAY_BUFFER : GL_ELEMENT_ARRAY_BUFFER, k < NARR ? &sep[k] : &ib,
                           k < NARR ? (const void *) mesh : (const void *) list, k < NARR ? size : grid_i * 2);
                    /* (with what it had) */
                    if (k < NARR)
                        arr[k].copy = (const UBYTE *) mesh + arr[k].off;
                    (void) Shot(&whole, HOW_ELEMENTS, ib, 0, name);
                    if (k < NARR)
                        arr[k].copy = (const UBYTE *) other + arr[k].off;
                }
                Write_(way, k < NARR ? GL_ARRAY_BUFFER : GL_ELEMENT_ARRAY_BUFFER, k < NARR ? &sep[k] : &ib,
                       k < NARR ? (const void *) other : (const void *) ix, k < NARR ? size : grid_i * 2);
                if (way == WR_DELETE && k < NARR)
                {
                    arr[k].buf = sep[k];
                    PointAt(k, 0);
                }
                sent = Shot(&d, HOW_ELEMENTS, ib, 0, name);
                /* (the highest generation is in both keys: a new vertex buffer
                 * sends the list, too) */
                only = grid_i * 2;
                if (l < L_KEYED && way == WR_MAPRO)
                    CHECK_INT(sent, 0);
                else if (way != WR_MAPRO)
                    CHECK(sent != 0);
                sent = Shot(&d, HOW_ELEMENTS, ib, 0, name);
                if (l < L_KEYED && way != WR_DYNAMIC)
                    CHECK_INT(sent, 0);
                else if (l < L_KEYED && k == NARR)
                    CHECK(sent <= only + 4);        /* the list alone, or nothing (its bytes known) */
                /* and what the program's memory had is not looked at */
                memset(ix, 0, sizeof(ix));
                Frame();
            }
    /* the calls that do not go the short way: of the arrays' generations it is
     * the highest that keys them, whichever array has it */
    lit_least = 150;
    for (l = 0; l < L_KEYED; l++)
        for (way = 0; way < 3; way++)
            for (k = 0; k < NARR; k++)
            {
                Fresh();
                Grid(30, 24, 1);
                Layout(l);
                if (!arr[k].on)
                    continue;
                snprintf(name, sizeof(name), "writes-oldest-%lu-%lu", (unsigned long) way, (unsigned long) k);
                Separate(GL_STATIC_DRAW);
                size = grid_v * sizeof(struct Vert);
                memcpy(old, mesh, size);
                Grid(30, 24, 5);
                memcpy(other, mesh, size);
                memcpy(mesh, old, size);
                d = whole;
                if (way == 0)
                {
                    d.type = 0;
                    d.count = (grid_v - 1) / 3 * 3;
                }
                for (i = 0; i < 6; i++)
                {
                    if (i == 3)
                    {
                        Write_(WR_SUB, GL_ARRAY_BUFFER, &sep[k], other, size);
                        arr[k].copy = (const UBYTE *) other + arr[k].off;
                    }
                    /* arrays; a list from memory; a list of 32 bits */
                    if (way == 2)
                    {
                        static ULONG wide[8000];

                        for (only = 0; only < grid_i; only++)
                            wide[only] = list[only];
                        d.right = wide;
                        d.type = GL_UNSIGNED_INT;
                        if (i == 0)
                            ib = NewBuf(GL_ELEMENT_ARRAY_BUFFER, wide, grid_i * 4, GL_STATIC_DRAW);
                    }
                    only = core.stat_uc_smiss_v;
                    (void) Shot(&d, way == 0 ? HOW_ARRAYS : HOW_ELEMENTS, way == 2 ? ib : 0, 0, name);
                    /* once each content, not again */
                    if (way != 2)
                        CHECK_INT(core.stat_uc_smiss_v - only, i == 0 || i == 3);
                }
            }
    lit_least = 200;
}

/* --- pointers -------------------------------------------------------------------------------------- */

/* the same buffers, other pointers */
static void test_pointers(void)
{
    static struct Vert tight[4000];
    static GLfloat pos[1200];
    ULONG l, i, k, sent;
    struct Draw d;
    GLuint b2;

    for (l = 0; l < NLAY; l++)
    {
        Start(l, 12, 20, GL_STATIC_DRAW);
        d = whole;
        d.count = 300;                              /* rows 0 .. 5 of 20 */
        for (i = 0; i < 3; i++)
            (void) Shot(&d, HOW_ELEMENTS, ib, 0, "pointers");
        /* other vertices: one array, then all of them, then back */
        for (k = 0; k < NARR; k++)
            if (arr[k].on)
            {
                arr[k].off += 5 * sizeof(struct Vert);
                arr[k].copy += 5 * sizeof(struct Vert);
                PointAt(k, 0);
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-offset");
                if (l < L_KEYED)
                    CHECK_INT(Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-offset"), 0);
            }
        for (k = 0; k < NARR; k++)
            if (arr[k].on)
            {
                arr[k].off -= 5 * sizeof(struct Vert);
                arr[k].copy -= 5 * sizeof(struct Vert);
                PointAt(k, 0);
            }
        sent = Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-back");
        if (l < L_KEYED)
            CHECK_INT(sent, 0);
        /* every second vertex */
        for (k = 0; k < NARR; k++)
            if (arr[k].on)
            {
                arr[k].stride *= 2;
                PointAt(k, 0);
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-stride");
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-stride");
            }
        for (k = 0; k < NARR; k++)
            if (arr[k].on)
            {
                arr[k].stride /= 2;
                PointAt(k, 0);
            }
        /* another buffer for one array, a mesh from the program's memory for one */
        for (i = 0; i < grid_v; i++)
            tight[i] = mesh[grid_v - 1 - i];
        b2 = NewBuf(GL_ARRAY_BUFFER, tight, grid_v * sizeof(struct Vert), GL_STATIC_DRAW);
        for (k = 0; k < NARR; k++)
            if (arr[k].on)
            {
                arr[k].buf = b2;
                arr[k].copy = (const UBYTE *) tight + arr[k].off;
                PointAt(k, 0);
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-buffer");
                sent = Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-buffer");
                if (l < L_KEYED)
                    CHECK_INT(sent, 0);
                arr[k].buf = 0;
                PointAt(k, 0);
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-memory");
                /* its bytes change without a word */
                for (i = 0; i < grid_v; i++)
                    tight[i] = mesh[(i * 11 + 1) % grid_v];
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-memory");
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-memory");
                arr[k].buf = vb;
                arr[k].copy = (const UBYTE *) mesh + arr[k].off;
                PointAt(k, 0);
                for (i = 0; i < grid_v; i++)
                    tight[i] = mesh[grid_v - 1 - i];
            }
        /* an array off, and on again */
        if (l == L_COLOUR)
        {
            arr[CA_].on = 0;
            LayState();
            Enter(RIGHT);
            LayState();
            Enter(TESTED);
            for (i = 0; i < 3; i++)
            {
                /* (the colour is in the key: another one, another picture) */
                T->GLColor4f(X, 0.2f * (float) i, 0.5f, 0.9f, 1.0f);
                sent = Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-off");
            }
            CHECK_INT(sent, 0);
            arr[CA_].on = 1;
            LayState();
            Enter(RIGHT);
            LayState();
            Enter(TESTED);
            CHECK_INT(Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-on"), 0);
            /* the one switched on again is the program's memory, its pointer
             * set while it was off: no other call says so */
            for (i = 0; i < grid_v; i++)
                tight[i] = mesh[i];
            arr[CA_].on = 0;
            LayState();
            arr[CA_].buf = 0;
            arr[CA_].copy = (const UBYTE *) tight + arr[CA_].off;
            T->GLBindBuffer(X, GL_ARRAY_BUFFER, 0);
            T->GLColorPointer(X, (GLint) arr[CA_].size, arr[CA_].type, (GLsizei) arr[CA_].stride, arr[CA_].copy);
            Enter(RIGHT);
            LayState();
            Enter(TESTED);
            (void) Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-off-memory");
            CHECK_INT(Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-off-memory"), 0);
            arr[CA_].on = 1;
            LayState();
            Enter(RIGHT);
            LayState();
            Enter(TESTED);
            for (k = 0; k < 4; k++)
            {
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-on-memory");
                for (i = 0; i < grid_v; i++)
                    tight[i].c[k % 3] ^= 0xff;
            }
            arr[CA_].buf = vb;
            arr[CA_].copy = (const UBYTE *) mesh + arr[CA_].off;
            Point(0);
            CHECK_INT(Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-on"), 0);
        }
        /* a list that goes past the arrays' end: what lies there is not the
         * buffer's, so nothing is keyed by address; one that does not is */
        if (l < L_KEYED)
        {
            Start(l, 20, 20, GL_STATIC_DRAW);
            b2 = NewBuf(GL_ARRAY_BUFFER, mesh, (grid_v - 40) * sizeof(struct Vert), GL_STATIC_DRAW);
            for (k = 0; k < NARR; k++)
                arr[k].buf = b2;
            Point(0);
            for (i = 0; i < 3; i++)
            {
                Current();
                k = core.stat_uc_smiss_v;
                Issue(&whole, i == 1 ? HOW_ARRAYS : HOW_ELEMENTS, i == 2 ? 0 : ib, 0);
                CHECK_INT(core.stat_uc_smiss_v - k, 0);
            }
            d = whole;
            d.count = 12 * 19 * 6;
            for (i = 0; i < 3; i++)
            {
                sent = core.stat_uc_smiss_v;
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-inside");
                CHECK_INT(core.stat_uc_smiss_v - sent, i == 0);
            }
            /* the same with packed positions (stride 0) */
            for (i = 0; i < grid_v; i++)
                memcpy(pos + i * 3, mesh[i].p, 12);
            (void) NewBuf(GL_ARRAY_BUFFER, pos, (grid_v - 40) * 12, GL_STATIC_DRAW);
            T->GLVertexPointer(X, 3, GL_FLOAT, 0, NULL);
            k = core.stat_uc_smiss_v;
            Current();
            Issue(&whole, HOW_ELEMENTS, ib, 0);
            CHECK_INT(core.stat_uc_smiss_v - k, 0);
            (void) Shot(&d, HOW_ELEMENTS, ib, 0, "pointers-packed");
            CHECK_INT(core.stat_uc_smiss_v - k, 1);
        }
        Frame();
    }
    /* normals that are on, not read, and past their buffer: the arrays that are
     * read keep their key */
    Start(L_COLOUR, 12, 10, GL_STATIC_DRAW);
    T->GLEnableClientState(X, GL_NORMAL_ARRAY);
    T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb);
    T->GLNormalPointer(X, GL_FLOAT, sizeof(struct Vert), (const GLvoid *) (size_t) (grid_v * sizeof(struct Vert)));
    for (i = 0; i < 4; i++)
    {
        sent = Shot(&whole, HOW_ELEMENTS, ib, 0, "pointers-unread");
        CHECK_INT(sent == 0, i != 0);
    }
    /* interleaved arrays (GL_C4UB_V3F: the colour in front) */
    {
        static struct { GLubyte c[4]; float p[3]; } il[400];

        Fresh();
        Grid(12, 10, 3);
        Layout(L_COLOUR);
        for (i = 0; i < grid_v; i++)
        {
            memcpy(il[i].c, mesh[i].c, 4);
            memcpy(il[i].p, mesh[i].p, 12);
        }
        Load(GL_STATIC_DRAW);
        b2 = NewBuf(GL_ARRAY_BUFFER, il, sizeof(il), GL_STATIC_DRAW);
        T->GLInterleavedArrays(X, GL_C4UB_V3F, 0, NULL);
        for (i = 0; i < 3; i++)
            sent = Shot(&whole, HOW_ELEMENTS, ib, 0, "pointers-interleaved");
        CHECK_INT(sent, 0);
        for (i = 0; i < grid_v; i++)
            mesh[i].c[0] ^= 0x7f, memcpy(il[i].c, mesh[i].c, 4);
        T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, sizeof(il), il);
        (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "pointers-interleaved");
        CHECK_INT(Shot(&whole, HOW_ELEMENTS, ib, 0, "pointers-interleaved"), 0);
    }
}

/* --- pointers set before every draw ----------------------------------------------------------------- */

/* A context that has bound a buffer, its draws from the program's memory in a
 * lock (GLBench's hint.s and lock.s behind a row with buffers): the pointers go
 * the short way, and nothing of the buffers' is so much as touched */
static void test_memory(void)
{
    static struct RglVbo was;
    ULONG l, i, k, hint, calls, gone;

    for (gone = 0; gone < 3; gone++)
        for (l = 0; l < NLAY; l++)
        {
            Start(l, 20, 20, GL_STATIC_DRAW);
            (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "memory");
            (void) Shot(&whole, HOW_ELEMENTS, 0, 0, "memory");
            if (gone == 1)
            {
                T->GLDeleteBuffers(X, 1, &vb);
                T->GLDeleteBuffers(X, 1, &ib);
            }
            T->GLBindBuffer(X, GL_ARRAY_BUFFER, 0);
            T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, 0);
            for (k = 0; k < NARR; k++)
                arr[k].buf = 0;
            Point(0);                           /* (the first ones from memory: told) */
            /* no lock of the program's yet: autolock.c takes one (none for normals) */
            k = Shot(&whole, HOW_ELEMENTS, 0, 0, "memory-unlocked");
            CHECK((k == 1) == (l == L_LIT || l == L_LITTEX || l == L_LITCOL || l >= L_Q0));  /* (nor for a q) */
            for (hint = 0; hint < 2; hint++)
            {
                Hints(hint ? GL_NICEST : GL_DONT_CARE, hint ? GL_NICEST : GL_DONT_CARE);
                for (i = 0; i < 6; i++)
                {
                    was = *cur->rgl.vbo;
                    calls = pointer_calls;
                    for (k = 0; k < NARR; k++)
                        arr[k].copy += (i & 1) ? -2 * (LONG) sizeof(struct Vert) : 2 * (LONG) sizeof(struct Vert);
                    whole.count = grid_i / 2;   /* (inside) */
                    Point(0);
                    CHECK_INT(pointer_calls, calls);
                    CHECK(memcmp(&was, cur->rgl.vbo, sizeof(was)) == 0);
                    for (k = 0; k < NARR; k++)
                        if (arr[k].on)
                            CHECK((k == VA_ ? &core.va : k == CA_ ? &core.ca : k == NA_ ? &core.na : &core.ta[k - T0_])->ptr
                                  == arr[k].copy);
                    T->GLLockArrays(X, 0, (GLsizei) grid_v - 2);
                    Current();
                    Wipe();
                    T->GLDrawElements(X, whole.mode, (GLsizei) whole.count, whole.type, whole.right);
                    CHECK(memcmp(&was, cur->rgl.vbo, sizeof(was)) == 0);
                    (void) Same(&whole, "memory-locked");
                    /* the pointers move in the lock */
                    for (k = 0; k < NARR; k++)
                        arr[k].copy += sizeof(struct Vert);
                    Point(0);
                    Current();
                    Wipe();
                    T->GLDrawElements(X, whole.mode, (GLsizei) whole.count, whole.type, whole.right);
                    T->GLUnlockArrays(X);
                    (void) Same(&whole, "memory-moved");
                    for (k = 0; k < NARR; k++)
                        arr[k].copy -= sizeof(struct Vert);
                    Point(0);
                    if (i & 1)
                        Frame();
                }
            }
            Hints(GL_FASTEST, GL_FASTEST);
            whole.count = grid_i;
        }
    /* the same into a buffer: nobody is told but the array */
    for (l = 0; l < NLAY; l++)
    {
        Start(l, 20, 20, GL_STATIC_DRAW);
        whole.count = grid_i / 2;
        for (i = 0; i < 6; i++)
        {
            for (k = 0; k < NARR; k++)
            {
                arr[k].off += (i & 1) ? -2 * (LONG) sizeof(struct Vert) : 2 * (LONG) sizeof(struct Vert);
                arr[k].copy = (const UBYTE *) mesh + arr[k].off;
            }
            calls = pointer_calls;
            Point(0);
            CHECK_INT(pointer_calls, calls);
            (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "memory-buffer");
            if (l < L_KEYED && i > 1)
                CHECK_INT(Shot(&whole, HOW_ELEMENTS, ib, 0, "memory-buffer"), 0);
        }
        whole.count = grid_i;
    }
}

/* The short way of a pointer call against the long one: two contexts of a
 * task get the same calls, in any order -- pointers into buffers, past
 * their end, into memory, that fail; glInterleavedArrays; buffers that
 * change their size, go, come --, one of them is made to go the long way each
 * time (VBO_ASK). What the core has and where rglvbo.c thinks it points must
 * be the same, and so must be GL's answers */
#define NPB     4
static GLuint pb[2][NPB];

/* the two arrays' addresses are the same: as they are, or from the same buffer's data */
static ULONG SamePlace(const struct CoreArray *a0, const struct CoreArray *a1)
{
    const struct V31Buf *b[2];
    ULONG n, w;

    if (a0->ptr == a1->ptr)
        return 1;
    for (n = 0; n < NPB; n++)
    {
        for (w = 0; w < 2; w++)
            for (b[w] = world[w ? SECOND : TESTED].rgl.vbo->hash[pb[w][n] & (VBO_HASH - 1)];
                 b[w] != NULL && b[w]->name != pb[w][n]; b[w] = b[w]->next)
                ;
        if (b[0] != NULL && b[1] != NULL && b[0]->data != NULL && b[1]->data != NULL
            && a0->ptr - b[0]->data == a1->ptr - b[1]->data)
            return 1;
    }
    return 0;
}

/* a buffer the context still has, or none */
static ULONG Alive(const struct RglVbo *x, const struct V31Buf *b)
{
    const struct V31Buf *o;
    ULONG i;

    for (i = 0; i < VBO_HASH && b != NULL && b != VBO_ASK; i++)
        for (o = x->hash[i]; o != NULL; o = o->next)
            if (o == b)
                return 1;
    return b == NULL || b == VBO_ASK;
}

static void test_short(void)
{
    static const GLenum q[4] = { GL_VERTEX_ARRAY_BUFFER_BINDING, GL_COLOR_ARRAY_BUFFER_BINDING,
                                 GL_NORMAL_ARRAY_BUFFER_BINDING, GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING };
    static const ULONG types[3] = { GL_FLOAT, GL_SHORT, GL_UNSIGNED_BYTE };
    static UBYTE mem[4096];
    const struct CoreArray *a[2];
    const struct VboFrom *f[2];
    ULONG seed, step, op, w, i, k, n, size, type, stride, off, buf, unit, calls, quick, all, back;
    GLfloat v[2];

    quick = all = 0;
    for (seed = 1; seed < 200; seed++)
    {
        Fresh();
        rseed = seed * 6007UL;
        Create(SECOND, &tab_ours, (struct Task *) (void *) &task_ours);
        for (w = 0; w < 2; w++)
        {
            Enter(w ? SECOND : TESTED);
            for (n = 0; n < NPB; n++)
                pb[w][n] = NewBuf(GL_ARRAY_BUFFER, mem, 1000 + n * 200, GL_STATIC_DRAW);
        }
        type = GL_FLOAT;
        size = 3;
        stride = 24;
        buf = 0;
        for (step = 0; step < 300; step++)
        {
            op = Rnd(100);
            if (Rnd(6) == 0)
                type = types[Rnd(3)];
            if (Rnd(6) == 0)
                stride = Rnd(9) ? Rnd(4) * 12 : 65532 + Rnd(3) * 4;
            if (Rnd(8) == 0)
                size = 2 + Rnd(3);
            if (Rnd(5) == 0)
                buf = Rnd(NPB + 2);             /* two of them: none */
            off = Rnd(8) ? Rnd(200) * 4 : Rnd(500) * 4;
            n = Rnd(NPB);
            unit = Rnd(3) ? 0 : Rnd(4);
            k = Rnd(4);
            back = Rnd(2);
            for (w = 0; w < 2; w++)
            {
                Enter(w ? SECOND : TESTED);
                if (w)
                    for (i = 0; i < VBO_KINDS; i++)
                        cur->rgl.vbo->from[i].same = VBO_ASK;
                if (op >= 80 && op < 95)        /* (glInterleavedArrays is given again to the unit of that */
                    T->GLClientActiveTextureARB(X, GL_TEXTURE0_ARB);    /* moment: rgl31.c's, not ours here) */
                T->GLBindBuffer(X, GL_ARRAY_BUFFER, buf < NPB ? pb[w][buf] : 0);
                calls = pointer_calls;
                if (op < 80)
                {
                    const GLvoid *p = (buf < NPB) ? (const GLvoid *) (size_t) off : (const GLvoid *) (mem + off);
                    ULONG bad = (op < 6 && seed % 3 == 0);

                    if (k == 0)
                        T->GLVertexPointer(X, bad ? 7 : (GLint) size, type, (GLsizei) stride, p);
                    else if (k == 1)
                        T->GLColorPointer(X, (size < 3) ? 3 : (GLint) size, type, bad ? -4 : (GLsizei) stride, p);
                    else if (k == 2)
                        T->GLNormalPointer(X, bad ? GL_UNSIGNED_SHORT : type == GL_UNSIGNED_BYTE ? GL_BYTE : type,
                                           (GLsizei) stride, p);
                    else
                    {
                        T->GLClientActiveTextureARB(X, GL_TEXTURE0_ARB + unit);
                        T->GLTexCoordPointer(X, bad ? 0 : (GLint) size, type, (GLsizei) stride, p);
                        if (back)
                            T->GLClientActiveTextureARB(X, GL_TEXTURE0_ARB);
                    }
                    if (w == 0)
                    {
                        all++;
                        quick += (pointer_calls == calls);
                    }
                }
                else if (op < 83)
                    T->GLInterleavedArrays(X, (seed & 1) ? GL_C4UB_V3F : (seed & 2) ? GL_T2F_V3F : 0x2a25UL /* GL_N3F_V3F */, 0,
                                           (buf < NPB) ? (const GLvoid *) (size_t) off : (const GLvoid *) (mem + off));
                else if (op < 85)
                    T->GLIndexPointer(X, GL_FLOAT, 0, (const GLvoid *) (size_t) off);
                else if (op < 92)
                {
                    T->GLBindBuffer(X, GL_ARRAY_BUFFER, pb[w][n]);
                    T->GLBufferData(X, GL_ARRAY_BUFFER, (GLsizeiptr) ((off & 0x1c) ? off : 0), NULL, GL_STATIC_DRAW);
                }
                else if (op < 95)
                {
                    T->GLDeleteBuffers(X, 1, &pb[w][n]);
                    T->GLGenBuffers(X, 1, &pb[w][n]);
                    T->GLBindBuffer(X, GL_ARRAY_BUFFER, pb[w][n]);
                    if (step & 1)
                        T->GLBufferData(X, GL_ARRAY_BUFFER, 1200, NULL, GL_STATIC_DRAW);
                }
                else
                    T->GLClientActiveTextureARB(X, GL_TEXTURE0_ARB + unit);
            }
            CHECK_INT(Core_GetError(CORE(&world[TESTED].rgl)), Core_GetError(CORE(&world[SECOND].rgl)));
            for (k = 0; k < VBO_KINDS; k++)
            {
                for (w = 0; w < 2; w++)
                {
                    Enter(w ? SECOND : TESTED);
                    a[w] = (k == 0) ? &core.va : (k == 1) ? &core.ca : (k == 2) ? &core.na : &core.ta[k - 3];
                    f[w] = &cur->rgl.vbo->from[k];
                    CHECK(Alive(cur->rgl.vbo, f[w]->b) && Alive(cur->rgl.vbo, f[w]->same));
                    v[w] = 0.0f;
                    if (k >= 3)
                    {
                        unit = core.client_unit;
                        T->GLClientActiveTextureARB(X, GL_TEXTURE0_ARB + k - 3);
                    }
                    Hook_GLGetFloatv(X, q[k < 3 ? k : 3], &v[w]);
                    if (k >= 3)
                        T->GLClientActiveTextureARB(X, GL_TEXTURE0_ARB + unit);
                }
                CHECK(v[0] == v[1]);
                CHECK_INT(a[0]->size, a[1]->size);
                CHECK_INT(a[0]->type, a[1]->type);
                CHECK_INT(a[0]->stride, a[1]->stride);
                CHECK_INT(a[0]->enabled, a[1]->enabled);
                CHECK_INT(f[0]->b != NULL ? f[0]->b->name : 0, f[1]->b != NULL ? f[1]->b->name : 0);
                if (seed % 3 != 0)              /* (a call that failed leaves the old one, wherever it points) */
                    CHECK(SamePlace(a[0], a[1]));
                if (f[0]->same != VBO_ASK && f[1]->b != NULL && f[1]->b->data != NULL)
                {
                    CHECK_INT(f[0]->room, f[1]->room);
                    n = a[0]->size * (a[0]->type == GL_FLOAT ? 4 : a[0]->type == GL_SHORT ? 2 : 1);
                    off = (ULONG) (a[0]->ptr - f[0]->b->data);
                    CHECK_INT(f[0]->room, (a[0]->stride > 0xffff || off + n > f[0]->b->size || off > f[0]->b->size) ? 0
                              : f[0]->b->size - n - off + 1);
                    CHECK(f[0]->room == 0 || f[0]->step == f[1]->step);
                }
            }
        }
    }
    CHECK(quick * 8 > all);                     /* (or this proves nothing) */
    if (verbose)
        printf("  short: %lu of %lu calls\n", (unsigned long) quick, (unsigned long) all);
    Delete(SECOND);
    Enter(TESTED);
}

/* --- streamed, hot --------------------------------------------------------------------------------- */

/* A second buffer refilled for each draw: the static ones stay on the card */
static void test_streamed(void)
{
    static struct Vert moving[600];
    static struct Vert still[600];
    static UWORD ix[4000];
    ULONG l, i, sent, usage, was, n;
    GLuint b2, ib2;
    struct Array keep[NARR];
    ULONG k;

    for (usage = 0; usage < 2; usage++)
        for (l = 0; l < L_KEYED; l++)
        {
            Start(l, 20, 20, GL_STATIC_DRAW);
            memcpy(still, mesh, grid_v * sizeof(struct Vert));
            for (k = 0; k < NARR; k++)
                if (arr[k].on)
                    arr[k].copy = (const UBYTE *) still + arr[k].off;
            memcpy(keep, arr, sizeof(arr));
            b2 = NewBuf(GL_ARRAY_BUFFER, NULL, grid_v * sizeof(struct Vert), usage ? GL_STREAM_DRAW : GL_STATIC_DRAW);
            ib2 = NewBuf(GL_ELEMENT_ARRAY_BUFFER, NULL, sizeof(ix), usage ? GL_STREAM_DRAW : GL_STATIC_DRAW);
            for (i = 0; i < 12; i++)
            {
                /* the static mesh: sent once */
                Point(0);
                sent = Shot(&whole, HOW_ELEMENTS, ib, 0, "streamed-static");
                if (i > 0)
                    CHECK_INT(sent, 0);
                /* the moving one, its list too from the seventh on */
                Grid(20, 20, 100 + i);
                memcpy(moving, mesh, grid_v * sizeof(struct Vert));
                for (k = 0; k < NARR; k++)
                {
                    arr[k].buf = b2;
                    arr[k].copy = (const UBYTE *) moving + arr[k].off;
                }
                T->GLBindBuffer(X, GL_ARRAY_BUFFER, b2);
                T->GLBufferData(X, GL_ARRAY_BUFFER, (GLsizeiptr) (grid_v * sizeof(struct Vert)), moving,
                                usage ? GL_STREAM_DRAW : GL_STATIC_DRAW);
                Point(0);
                if (i >= 6)
                {
                    struct Draw d;

                    for (n = 0; n < grid_i; n++)
                        ix[n] = list[(n + i * 3) % grid_i];
                    T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib2);
                    T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_i * 2), ix);
                    d = whole;
                    d.right = ix;
                    (void) Shot(&d, HOW_ELEMENTS, ib2, 0, "streamed-moving");
                }
                else
                    (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "streamed-moving");
                memcpy(arr, keep, sizeof(arr));
                Frame();
            }
            /* the static arrays with the list that is written each time: the
             * vertices stay */
            Point(0);
            for (i = 0; i < 8; i++)
            {
                struct Draw d;

                for (n = 0; n < grid_i; n++)
                    ix[n] = list[(n + i * 6 + 100) % grid_i];
                T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib2);
                T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_i * 2), ix);
                d = whole;
                d.right = ix;
                was = core.static_gen;
                sent = Shot(&d, HOW_ELEMENTS, ib2, 0, "streamed-list");
                CHECK_INT(core.static_gen, was);
                if (i > 3)
                    CHECK_INT(sent, grid_i * 2);
                /* under the program's lock the same list, never by its address */
                T->GLLockArrays(X, 0, (GLsizei) grid_v);
                Current();
                Wipe();
                Meter();
                Issue(&d, HOW_ELEMENTS, ib2, 0);
                (void) Same(&d, "streamed-list-lock");
                if (i > 3)
                    CHECK(Sent() <= grid_i * 2);
                T->GLUnlockArrays(X);
                if (i & 1)
                    Frame();
            }
        }
    /* only GL_STATIC_DRAW promises something: the other usages (all of them,
     * the reads', too) are never keyed by address */
    for (usage = 0; usage < 9; usage++)
    {
        Start(L_COLOUR, 20, 20, GL_STREAM_DRAW + usage / 3 * 4 + usage % 3);
        (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "streamed-usage");
        CHECK_INT(cur->rgl.vbo->ab->st, usage == 3);
        CHECK_INT(cur->rgl.vbo->ab->seen != 0, usage == 3);
        CHECK_INT(cur->rgl.vbo->eb->first != 0, usage == 3);
    }
}

/* --- written again and again ------------------------------------------------------------------------ */

static ULONG AbSt(void)
{
    T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb);
    return cur->rgl.vbo->ab->st;
}

static ULONG EbSt(void)
{
    T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
    return cur->rgl.vbo->eb->st;
}

/* the mesh's buffer gets the vertices of seed, one way */
static void Refill(ULONG way, ULONG seed)
{
    ULONG k;

    Grid(20, 20, seed);
    T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb);
    if (way == 0)
        T->GLBufferData(X, GL_ARRAY_BUFFER, (GLsizeiptr) (grid_v * sizeof(struct Vert)), mesh, GL_STATIC_DRAW);
    else if (way == 1)
        T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_v * sizeof(struct Vert)), mesh);
    else
    {
        T->GLDeleteBuffers(X, 1, &vb);
        vb = NewBuf(GL_ARRAY_BUFFER, mesh, grid_v * sizeof(struct Vert), GL_STATIC_DRAW);
        for (k = 0; k < NARR; k++)
            arr[k].buf = vb;
        Point(0);
    }
}

/* A static buffer that is written before each draw is treated as a dynamic
 * one from the fourth time on, so that its list stays; how often what it holds
 * is drawn decides when that ends, frames say nothing */
static void test_hot(void)
{
    static const ULONG often[] = { 1, 2, 7, 8, 9, 30 };
    ULONG i, k, n, sent, way, vbytes, frames;

    for (way = 0; way < 3; way++)
        for (frames = 0; frames < 2; frames++)
        {
            Start(L_COLOUR, 20, 20, GL_STATIC_DRAW);
            vbytes = grid_v * 16;
            for (i = 0; i < 12; i++)
            {
                Refill(way, 30 + i);
                sent = Shot(&whole, HOW_ELEMENTS, ib, 0, "hot");
                CHECK_INT(AbSt(), i < 3);
                CHECK_INT(EbSt(), 1);
                if (i > 3)
                    CHECK(sent >= vbytes && sent < vbytes + 64);    /* (without the list) */
                if (frames)
                    Frame();
            }
            /* no more: from its eighth draw on it is kept by its address (the
             * core has no key of the bytes for this layout) */
            for (i = 1; i < 14; i++)
            {
                CHECK_INT(AbSt(), i >= 8);
                sent = Shot(&whole, HOW_ELEMENTS, ib, 0, "hot-quiet");
                CHECK(i < 8 ? sent >= vbytes : sent == 0);
                if (frames)
                    Frame();
            }
            /* so it stays, however often it is written, if each content is drawn
             * so often */
            for (i = 0; i < 6; i++)
            {
                Refill(way, 60 + i);
                for (k = 0; k < 8; k++)
                {
                    sent = Shot(&whole, HOW_ELEMENTS, ib, 0, "hot-worth");
                    CHECK_INT(AbSt(), 1);
                    CHECK(k == 0 || sent == 0);
                }
            }
        }
    /* the draws a content needs to be worth its key, and those that never are */
    for (n = 0; n < sizeof(often) / sizeof(often[0]); n++)
    {
        Start(L_LIT, 20, 20, GL_STATIC_DRAW);
        for (i = 0; i < 10; i++)
        {
            Refill(n & 1, 200 + i);
            CHECK_INT(AbSt(), often[n] >= 8 || i < 3);
            for (k = 0; k < often[n]; k++)
                (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "hot-often");
        }
        /* hot, then a content that is drawn more often: static within it, and
         * the next one is from its start on */
        for (i = 0; i < 3; i++)
            for (k = 0; k < 10; k++)
            {
                if (k == 0)
                    Refill(0, 300 + i);
                (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "hot-often");
                CHECK_INT(AbSt(), i > 0 || k >= 7 || often[n] >= 8);
            }
    }
}

/* ... and what a buffer that goes while it is hot leaves to the next: once,
 * to one, and no longer than eight draws */
static void test_heir(void)
{
    GLuint b[4], b2;
    struct Draw d;
    ULONG i, k, n;

    for (n = 0; n < 3; n++)             /* so many of the next one's draws */
    {
        Start(L_COLOUR, 20, 20, GL_STATIC_DRAW);
        for (i = 0; i < 6; i++)
        {
            Refill(n == 0 ? 2 : 0, 400 + i);
            (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "heir");
        }
        CHECK_INT(AbSt(), 0);
        T->GLDeleteBuffers(X, 1, &vb);
        for (k = 0; k < 4; k++)
        {
            b[k] = NewBuf(GL_ARRAY_BUFFER, mesh, grid_v * sizeof(struct Vert), GL_STATIC_DRAW);
            CHECK_INT(cur->rgl.vbo->ab->st, k > 0);
        }
        vb = b[0];
        for (k = 0; k < NARR; k++)
            arr[k].buf = vb;
        Point(0);
        for (i = 1; i <= 8; i++)
        {
            CHECK_INT(AbSt(), 0);
            (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "heir-draws");
        }
        CHECK_INT(AbSt(), 1);
        /* it has none to leave any more */
        T->GLDeleteBuffers(X, 1, &vb);
        vb = NewBuf(GL_ARRAY_BUFFER, mesh, grid_v * sizeof(struct Vert), GL_STATIC_DRAW);
        CHECK_INT(AbSt(), 1);
    }
    /* glDrawArrays' own list, made then, is not the next one */
    Start(L_COLOUR, 20, 20, GL_STATIC_DRAW);
    d = whole;
    d.type = 0;
    d.count = grid_v / 3 * 3;
    b2 = NewBuf(GL_ARRAY_BUFFER, mesh, grid_v * sizeof(struct Vert), GL_STATIC_DRAW);
    for (i = 0; i < 6; i++)
    {
        Refill(0, 400);
        (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "heir");
    }
    CHECK_INT(AbSt(), 0);
    T->GLDeleteBuffers(X, 1, &vb);
    for (k = 0; k < NARR; k++)
        arr[k].buf = b2;
    Point(0);
    Grid(20, 20, 1);
    (void) Shot(&d, HOW_ARRAYS, 0, 0, "heir-arrays");
    vb = NewBuf(GL_ARRAY_BUFFER, mesh, grid_v * sizeof(struct Vert), GL_STATIC_DRAW);
    CHECK_INT(AbSt(), 0);
    /* glMultiDrawArrays of two counts two */
    for (k = 0; k < NARR; k++)
        arr[k].buf = vb;
    Point(0);
    for (i = 0; i < 4; i++)
    {
        CHECK_INT(AbSt(), 0);
        (void) Shot(&d, HOW_MULTI, 0, 0, "heir-multi");
    }
    CHECK_INT(AbSt(), 1);
    /* ... while it is static, too: six are not enough, eight are */
    for (n = 3; n < 5; n++)
    {
        Start(L_COLOUR, 20, 20, GL_STATIC_DRAW);
        for (i = 0; i < 5; i++)
        {
            Refill(0, 400);
            CHECK_INT(AbSt(), i < 3 || n == 4);
            for (k = 0; k < n; k++)
                (void) Shot(&d, HOW_MULTI, 0, 0, "heir-multi-static");
        }
    }
    /* two buffers, the second one rewritten before each draw: the first one's
     * draws are not counted twice where the short way gives up at the second */
    Start(L_COLOUR, 20, 20, GL_STATIC_DRAW);
    b2 = NewBuf(GL_ARRAY_BUFFER, mesh, grid_v * sizeof(struct Vert), GL_STATIC_DRAW);
    arr[CA_].buf = b2;
    Point(0);
    for (i = 0; i < 5; i++)
    {
        T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb);
        T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_v * sizeof(struct Vert)), mesh);
        CHECK_INT(AbSt(), i < 3);
        for (k = 0; k < 5; k++)
        {
            T->GLBindBuffer(X, GL_ARRAY_BUFFER, b2);
            T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_v * sizeof(struct Vert)), mesh);
            (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "heir-two");
        }
    }
    /* never drawn, or not static: nothing to judge */
    Start(L_COLOUR, 20, 20, GL_STATIC_DRAW);
    for (i = 0; i < 12; i++)
        Refill(i & 1, 500 + i);
    CHECK_INT(AbSt(), 1);
    for (i = 0; i < 12; i++)
    {
        Refill(0, 520 + i);
        T->GLBufferData(X, GL_ARRAY_BUFFER, (GLsizeiptr) (grid_v * sizeof(struct Vert)), mesh, GL_DYNAMIC_DRAW);
        (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "heir-dynamic");
    }
    Refill(0, 530);
    CHECK_INT(AbSt(), 1);
}

/* An element buffer: new bytes in it would send the vertices again. It is not
 * the number of draws that counts but how often the same one comes again */
static void test_hotlist(void)
{
    static const ULONG many[] = { 1, 4, 30, 100, 300 };
    static UWORD ix[400 * 12];
    struct Draw d;
    ULONG n, i, k, round, sent, draws;

    for (n = 0; n < sizeof(many) / sizeof(many[0]); n++)
    {
        Start(L_COLOUR, 30, 30, GL_STATIC_DRAW);
        lit_least = 0;
        d = whole;
        d.count = 12;
        /* rewritten, then drawn in so many parts, each once */
        for (i = 0; i < 8; i++)
        {
            for (k = 0; k < many[n] * 12; k++)
                ix[k] = list[k / 12 * 12 + (k + i * 3) % 12];
            T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
            T->GLBufferData(X, GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr) (many[n] * 24), ix, GL_STATIC_DRAW);
            CHECK_INT(EbSt(), i < 3);
            CHECK_INT(AbSt(), 1);
            for (k = 0; k < many[n]; k++)
            {
                d.right = ix + k * 12;
                sent = Shot(&d, HOW_ELEMENTS, ib, k * 24, "hotlist-parts");
                if (i > 4)
                    CHECK(sent <= 24);          /* the vertices stay */
            }
            CHECK_INT(EbSt(), i < 3);
        }
        /* not rewritten any more: round after round, and static again before
         * long, however many parts there are */
        draws = 1;                              /* (of the first part, above) */
        for (round = 0; round < 40 && !EbSt(); round++)
            for (k = 0; k < many[n]; k++)
            {
                d.right = ix + k * 12;
                (void) Shot(&d, HOW_ELEMENTS, ib, k * 24, "hotlist-rounds");
                draws += (k == 0);
            }
        CHECK_INT(EbSt(), 1);
        CHECK(round <= 17);
        CHECK(draws >= 8);
        for (round = 0; round < 2; round++)
        {
            sent = 0;
            for (k = 0; k < many[n]; k++)
            {
                d.right = ix + k * 12;
                sent += Shot(&d, HOW_ELEMENTS, ib, k * 24, "hotlist-kept");
            }
        }
        CHECK(sent <= (many[n] < 100 ? 0 : 1200));  /* (keys that share a slot of the cache's) */
        /* the whole of it, rewritten once a frame and drawn nine times: worth it */
        for (i = 0; i < 6; i++)
        {
            for (k = 0; k < 12; k++)
                ix[k] = list[(k + i * 6 + 60) % grid_i];
            T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
            T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, 24, ix);
            CHECK_INT(EbSt(), 1);
            d.right = ix;
            for (k = 0; k < 9; k++)
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, "hotlist-worth");
            CHECK_INT(EbSt(), 1);
            Frame();
        }
        lit_least = 200;
    }
    /* one list for the vertices at ten places, and forty parts drawn twice each: a
     * content drawn once, twice */
    for (n = 0; n < 2; n++)
    {
        Start(L_COLOUR, 30, 30, GL_STATIC_DRAW);
        lit_least = 0;
        d = whole;
        d.count = 12;
        for (i = 0; i < 8; i++)
        {
            for (k = 0; k < 40 * 12; k++)
                ix[k] = list[k / 12 * 12 + (k + i * 3) % 12];
            T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
            T->GLBufferData(X, GL_ELEMENT_ARRAY_BUFFER, 40 * 24, ix, GL_STATIC_DRAW);
            CHECK_INT(EbSt(), i < 3);
            T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb);
            for (k = 0; k < (n == 0 ? 10 : 80); k++)
            {
                d.right = ix;
                if (n == 0)
                    for (draws = 0; draws < NARR; draws++)
                    {
                        arr[draws].off += (k == 9 ? -9 : 1) * (LONG) sizeof(struct Vert);
                        arr[draws].copy = (const UBYTE *) mesh + arr[draws].off;
                    }
                else
                    d.right = ix + k % 40 * 12;
                Point(0);
                (void) Shot(&d, HOW_ELEMENTS, ib, n == 0 ? 0 : k % 40 * 24, "hotlist-places");
            }
        }
        CHECK_INT(EbSt(), 0);
        lit_least = 200;
    }
    /* the first part goes out of sight: 64 draws later another one is asked,
     * whatever was drawn before the last write */
    Start(L_COLOUR, 30, 30, GL_STATIC_DRAW);
    lit_least = 0;
    d = whole;
    d.count = 12;
    for (i = 0; i < 8; i++)
    {
        T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
        T->GLBufferData(X, GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr) (100 * 24), list, GL_STATIC_DRAW);
        for (k = 0; k < (i == 7 ? 1 : 100); k++)
        {
            d.right = list + k * 12;
            (void) Shot(&d, HOW_ELEMENTS, ib, k * 24, "hotlist-hidden");
        }
        Frame();
    }
    CHECK_INT(EbSt(), 0);
    d.right = list + 12;
    for (k = 1; k < 200 && !EbSt(); k++)
        (void) Shot(&d, HOW_ELEMENTS, ib, 24, "hotlist-hidden");
    CHECK(k > 64 && k < 80);
    lit_least = 200;
}

/* The list a buffer drew last is remembered with its range (V31Buf.recent): not
 * behind new bytes, not one of bytes or longs for one of words, not once
 * the table it was in has gone. A wrong range is no wrong picture (the core
 * looks at each index), but the vertices go again with each draw */
static void test_recent(void)
{
    static UWORD ix[600];
    static struct VboRange lie[512];
    struct Draw d;
    const void *old;
    ULONG i, k, sent, big, there;

    Start(L_WORLD, 30, 30, GL_STATIC_DRAW);
    lit_least = 0;
    each_pointer = 1;
    d = whole;
    d.count = 12;
    d.right = ix;
    CHECK(grid_v > 800);
    for (i = 0; i < 4; i++)
    {
        for (k = 0; k < 600; k++)
            ix[k] = (UWORD) (list[k] + (i & 1) * 300);
        T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
        T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(ix), ix);
        for (k = 0; k < 9; k++)
        {
            sent = Shot(&d, HOW_ELEMENTS, ib, 0, "recent-written");
            CHECK(k == 0 || sent == 0);
        }
    }
    /* the same place and count, other types */
    for (k = 0; k < 600; k++)
        ix[k] = (UWORD) (300 + k % 250);
    T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(ix), ix);
    for (i = 0; i < 4; i++)
    {
        d.type = GL_UNSIGNED_BYTE;
        (void) Shot(&d, HOW_ELEMENTS, ib, 0, "recent-bytes");
        d.type = GL_UNSIGNED_SHORT;
        for (k = 0; k < 3; k++)
        {
            sent = Shot(&d, HOW_ELEMENTS, ib, 0, "recent-types");
            CHECK((i == 0 && k == 0) || sent == 0);
        }
    }
    /* the table grows for a list of bytes; its old memory is another buffer's */
    T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(ix), ix);
    (void) Shot(&d, HOW_ELEMENTS, ib, 0, "recent-grown");
    big = cur->rgl.vbo->eb->range_size;
    old = cur->rgl.vbo->eb->range;
    CHECK(big <= 512);
    d.type = GL_UNSIGNED_BYTE;
    for (k = 1; k < 1000 && cur->rgl.vbo->eb->range_size == big; k++)
    {
        d.right = (const UBYTE *) ix + k;
        (void) Shot(&d, HOW_ELEMENTS, ib, k, "recent-grown");
    }
    CHECK(cur->rgl.vbo->eb->range_size > big);
    for (i = 0; i < 512; i++)
    {
        lie[i].off = lie[i].lo = lie[i].hi = 0;
        lie[i].count = 12;
        lie[i].type = GL_UNSIGNED_SHORT;
        lie[i].stamp = cur->rgl.vbo->eb->writes;
    }
    for (there = 0, i = 0; i < 6; i++)
    {
        (void) NewBuf(GL_ARRAY_BUFFER, lie, (GLsizeiptr) (big * sizeof(lie[0])), GL_STATIC_DRAW);
        there |= ((const void *) cur->rgl.vbo->ab->data == old);
    }
    CHECK(there);
    d.type = GL_UNSIGNED_SHORT;
    d.right = ix;
    for (k = 0; k < 3; k++)
        CHECK_INT(Shot(&d, HOW_ELEMENTS, ib, 0, "recent-grown"), 0);
    lit_least = 200;
    each_pointer = 0;
}

/* GLBench's geom.lay rows, one after the other in one context (its
 * ft_layout.c, 2026-12-29): each makes its buffers, draws half a second
 * without a switch -- some six frames in all --, binds 0 and deletes them. Those
 * that rewrite their buffer before each pass must not slow down the ones behind
 * them, whose buffers nobody writes. In small draws, too: the mesh as four
 * parts, the pointers set before each */
static struct Vert parts[4 * 1200];

static void RowSetup(void)
{
    ULONG k;

    vb = NewBuf(GL_ARRAY_BUFFER, parts, sizeof(parts), GL_STATIC_DRAW);
    ib = NewBuf(GL_ELEMENT_ARRAY_BUFFER, list, grid_i * 2, GL_STATIC_DRAW);
    for (k = 0; k < NARR; k++)
        arr[k].buf = vb;
    T->GLBindBuffer(X, GL_ARRAY_BUFFER, 0);
    T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, 0);
}

static void RowDone(void)
{
    ULONG k;

    T->GLDeleteBuffers(X, 1, &vb);
    T->GLDeleteBuffers(X, 1, &ib);
    for (k = 0; k < NARR; k++)
        arr[k].buf = 0;
}

enum { ROW_CDATA, ROW_CSUB, ROW_CMAP, ROW_CDEL, ROW_CIDX, NROW, ROW_VBO, ROW_CLIENT };
static const char *const row_name[NROW] = { "cdata", "csub", "cmap", "cdel", "cidx" };

static void RowChange(ULONG way, ULONG turn)
{
    ULONG k, n;

    n = turn % 4 * grid_v;
    if (way == ROW_CIDX)
    {
        T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
        T->GLBufferData(X, GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr) (grid_i * 2), list, GL_STATIC_DRAW);
        T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, 0);
        return;
    }
    Grid(20, 20, 40 + turn);
    memcpy(parts + n, mesh, grid_v * sizeof(struct Vert));
    if (way == ROW_CDEL)
    {
        T->GLDeleteBuffers(X, 1, &vb);
        T->GLGenBuffers(X, 1, &vb);
        for (k = 0; k < NARR; k++)
            arr[k].buf = vb;
    }
    T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb);
    if (way == ROW_CSUB)
        T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, (GLsizeiptr) sizeof(parts), parts);
    else if (way == ROW_CMAP)
    {
        memcpy(T->GLMapBuffer(X, GL_ARRAY_BUFFER, GL_WRITE_ONLY), parts, sizeof(parts));
        CHECK_INT(T->GLUnmapBuffer(X, GL_ARRAY_BUFFER), GL_TRUE);
    }
    else
        T->GLBufferData(X, GL_ARRAY_BUFFER, (GLsizeiptr) sizeof(parts), parts, GL_STATIC_DRAW);
    T->GLBindBuffer(X, GL_ARRAY_BUFFER, 0);
}

/* the bytes it sent */
static ULONG RowPass(ULONG way, ULONG small, const char *name)
{
    struct Array keep[NARR];
    ULONG n, k, sent;

    memcpy(keep, arr, sizeof(arr));
    sent = 0;
    for (n = 0; n < (small ? 4UL : 1UL); n++)
    {
        for (k = 0; k < NARR; k++)
        {
            arr[k].off = keep[k].off + n * grid_v * sizeof(struct Vert);
            arr[k].copy = (const UBYTE *) parts + arr[k].off;
        }
        Point(0);
        sent += Shot(&whole, HOW_ELEMENTS, way == ROW_CLIENT ? 0 : ib, 0, name);
    }
    memcpy(arr, keep, sizeof(arr));
    T->GLBindBuffer(X, GL_ARRAY_BUFFER, 0);
    T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, 0);
    return sent;
}

static void test_rows(void)
{
    ULONG l, small, way, i, sent, vbytes;
    char name[80];

    for (l = 0; l < L_KEYED; l++)
        for (small = 0; small < 2; small++)
        {
            Fresh();
            Grid(20, 20, 1);
            Layout(l);
            whole.mode = GL_TRIANGLES;
            whole.count = grid_i;
            whole.type = GL_UNSIGNED_SHORT;
            whole.right = list;
            whole.first = 0;
            for (i = 0; i < 4; i++)
            {
                Grid(20, 20, 7 + i);
                memcpy(parts + i * grid_v, mesh, grid_v * sizeof(struct Vert));
            }
            for (way = 0; way < NROW; way++)
            {
                snprintf(name, sizeof(name), "rows-%s%s", row_name[way], small ? ".s" : "");
                RowSetup();
                for (i = 0; i < 12; i++)
                {
                    RowChange(way, i);
                    (void) RowPass(way, small, name);
                    if (i == 5)
                        Frame();
                }
                Frame();
                RowDone();
                /* the next one's, never written again: kept after a few draws, in
                 * the same frame */
                RowSetup();
                for (i = 0; i < 12; i++)
                    (void) RowPass(ROW_VBO, small, name);
                CHECK_INT(AbSt(), 1);
                CHECK_INT(EbSt(), 1);
                CHECK_INT(RowPass(ROW_VBO, small, name), 0);
                /* and with the list in memory: read, but the vertices stay */
                vbytes = grid_v * 12;
                sent = RowPass(ROW_CLIENT, small, name);
                CHECK(sent <= (small ? 4 : 1) * (vbytes * 4));
                CHECK_INT(RowPass(ROW_CLIENT, small, name), 0);
                Frame();
                RowDone();
            }
        }
}

/* --- lists that are read, ranges ------------------------------------------------------------------- */

/* static vertices, the indices in the program's memory (or a buffer that is
 * not static): the vertices are sent once, the list by its bytes */
static void test_lists(void)
{
    static UWORD ix[4000];
    struct Draw d;
    ULONG l, i, k, sent, max, from;
    GLuint b;

    for (from = 0; from < 2; from++)
        for (l = 0; l < L_KEYED; l++)
        {
            Start(l, 30, 30, GL_STATIC_DRAW);
            b = from ? NewBuf(GL_ELEMENT_ARRAY_BUFFER, NULL, sizeof(ix), GL_DYNAMIC_DRAW) : 0;
            d = whole;
            d.right = ix;
            /* what is seen of a world: another part in each frame */
            max = 0;
            for (i = 0; i < 40; i++)
            {
                d.count = 600 + (i % 5) * 60;
                for (k = 0; k < d.count; k++)
                    ix[k] = list[((i % 7) * 366 + k) % grid_i];
                if (from)
                    T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr) (d.count * 2), ix);
                sent = Shot(&d, HOW_ELEMENTS, b, 0, "lists");
                if (i >= 20)
                    CHECK(sent <= d.count * 2 + 4);
                if (sent > max)
                    max = sent;
                Frame();
            }
            CHECK(max > 600 * 16);
            /* the same list again: not even that */
            CHECK_INT(Shot(&d, HOW_ELEMENTS, b, 0, "lists-same"), 0);
            /* bytes that change where they are */
            ix[5] = 7;
            if (from)
                T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr) (d.count * 2), ix);
            CHECK(Shot(&d, HOW_ELEMENTS, b, 0, "lists-changed") != 0);
            /* a list that uses little of a wide range */
            for (k = 0; k < 24; k++)
                ix[k] = (UWORD) ((k * 367) % grid_v);
            d.count = 24;
            if (from)
                T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr) (d.count * 2), ix);
            for (i = 0; i < 6; i++)
                (void) Shot(&d, HOW_ELEMENTS, b, 0, "lists-wide");
            /* the vertices written between the lists */
            for (i = 0; i < 6; i++)
            {
                Grid(30, 30, 40 + i);
                T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb);
                T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_v * sizeof(struct Vert)), mesh);
                d.count = 900;
                for (k = 0; k < d.count; k++)
                    ix[k] = list[k + i * 300];
                if (from)
                {
                    T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, b);
                    T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr) (d.count * 2), ix);
                }
                (void) Shot(&d, HOW_ELEMENTS, b, 0, "lists-written");
                Frame();
            }
            /* a range that grows to the last vertex, by a few at a time: each
             * list lies in the lock (else the core draws it the slow way) */
            Start(l, 30, 30, GL_STATIC_DRAW);
            b = from ? NewBuf(GL_ELEMENT_ARRAY_BUFFER, NULL, sizeof(ix), GL_DYNAMIC_DRAW) : 0;
            d.count = 900;
            for (i = 0; i < 12; i++)
            {
                for (k = 0; k < d.count; k++)
                    ix[k] = (UWORD) ((i < 6 ? 100 - i : 0) + (k * 17) % (i < 6 ? 740 + i * 2 : 889 + i));
                if (from)
                    T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr) (d.count * 2), ix);
                k = core.stat_lock_draws;
                (void) Shot(&d, HOW_ELEMENTS, b, 0, "lists-grow");
                (void) Shot(&d, HOW_ELEMENTS, b, 0, "lists-grow");      /* (the debt is paid) */
                CHECK_INT(core.stat_lock_draws - k, 2);
            }
            CHECK_INT(cur->rgl.split_min, 0);           /* no lock of the program's: its other draws keep theirs */
        }
}

/* Many meshes in one element buffer; the table of their ranges; the range
 * a program gives */
static void test_ranges(void)
{
    static UWORD all[60000];
    struct Draw d;
    ULONG i, k, n, round, sent, per;
    GLuint b;
    struct V31Buf *e;

    Start(L_COLOUR, 40, 40, GL_STATIC_DRAW);
    n = 0;
    per = 36;
    lit_least = 0;
    for (i = 0; i < 1500; i++)
        for (k = 0; k < per; k++)
            all[n++] = list[((i * 18) % (grid_i - 72)) + (k * 5) % 72];
    b = NewBuf(GL_ELEMENT_ARRAY_BUFFER, all, n * 2, GL_STATIC_DRAW);
    e = cur->rgl.vbo->eb;
    each_pointer = 1;
    for (round = 0; round < 3; round++)
    {
        for (i = 0; i < 1500; i += (round == 2) ? 1 : 13)
        {
            d = whole;
            d.count = per;
            d.right = all + i * per;
            if (round == 2 && i % 100 != 0)
            {
                /* (all of them, few looked at) */
                T->GLDrawElements(X, d.mode, (GLsizei) d.count, d.type, (const GLvoid *) (size_t) (i * per * 2));
                if (i % 200 == 99)
                    Frame();
                continue;
            }
            sent = Shot(&d, HOW_ELEMENTS, b, i * per * 2, "ranges");
            if (round == 1)
                CHECK_INT(sent, 0);
        }
        CHECK(e->range != NULL);
        CHECK(e->range_n * 2 <= e->range_size);
        for (n = k = 0; k < e->range_size; k++)
            n += e->range[k].stamp == e->writes;
        CHECK_INT(n, e->range_n);           /* (none lost where the table grew) */
        n = 1500 * per;
        Frame();
    }
    each_pointer = 0;
    CHECK(e->range_size <= 2048);
    /* a write: every range is another */
    for (i = 0; i < n; i++)
        all[i] = list[(i * 3 + 600) % grid_i];
    T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, b);
    T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr) (n * 2), all);
    for (i = 0; i < 1500; i += 37)
    {
        d.right = all + i * per;
        (void) Shot(&d, HOW_ELEMENTS, b, i * per * 2, "ranges-written");
    }
    /* the same place, another count, another type */
    d.right = all;
    b = NewBuf(GL_ELEMENT_ARRAY_BUFFER, all, n * 2, GL_STATIC_DRAW);    /* (a small table: they meet in it) */
    for (d.count = 12; d.count < 300; d.count += 24)
    {
        /* (another one's range: the core sees an index outside the lock and
         * draws it the slow way, the picture is right) */
        k = core.stat_lock_draws;
        (void) Shot(&d, HOW_ELEMENTS, b, 0, "ranges-count");
        CHECK_INT(core.stat_lock_draws - k, 1);
    }
    {
        static ULONG wide[64];

        for (i = 0; i < 64; i++)
            wide[i] = (i * 7) % 900;
        b = NewBuf(GL_ELEMENT_ARRAY_BUFFER, wide, sizeof(wide), GL_STATIC_DRAW);
        d.count = 48;
        d.right = wide;
        d.type = GL_UNSIGNED_SHORT;             /* (half of the numbers: a smaller range) */
        (void) Shot(&d, HOW_ELEMENTS, b, 0, "ranges-type");
        d.type = GL_UNSIGNED_INT;
        k = core.stat_lock_draws;
        (void) Shot(&d, HOW_ELEMENTS, b, 0, "ranges-type");
        CHECK_INT(core.stat_lock_draws - k, 1);
        d.type = GL_UNSIGNED_BYTE;
        (void) Shot(&d, HOW_ELEMENTS, b, 0, "ranges-type");
        d.type = GL_UNSIGNED_INT;
        (void) Shot(&d, HOW_ELEMENTS, b, 0, "ranges-type");
    }
    lit_least = 200;
    /* glDrawRangeElements': exact, wide, past the buffer */
    for (i = 0; i < 5; i++)
    {
        static UWORD ix[600];
        ULONG from;

        for (from = 0; from < 3; from++)            /* static, streamed, memory */
        {
            Start(L_LIT, i == 4 ? 26 : 30, i == 4 ? 26 : 30, GL_STATIC_DRAW);
            for (k = 0; k < 600; k++)
                ix[k] = (UWORD) (200 + (k * 7) % 300);
            b = from == 2 ? 0 : NewBuf(GL_ELEMENT_ARRAY_BUFFER, ix, sizeof(ix), from ? GL_STREAM_DRAW : GL_STATIC_DRAW);
            range_lo = (i == 0) ? 200 : (i == 1) ? 190 : (i == 4) ? 150 : 0;
            range_hi = (i == 0) ? 499 : (i == 1) ? 600 : (i == 2) ? 899 : (i == 4) ? 749 : 5000000UL;
            d = whole;
            d.count = 600;
            d.right = ix;
            (void) Shot(&d, HOW_RANGE, b, 0, "ranges-given");
            CHECK_INT(Shot(&d, HOW_RANGE, b, 0, "ranges-given"), 0);
            if (from == 0)
                CHECK_INT(cur->rgl.vbo->eb->range_n, 1);    /* given, but found once all the same */
            (void) Shot(&d, HOW_ELEMENTS, b, 0, "ranges-given");
        }
    }
    CHECK_INT(cur->rgl.vbo->range, 0);
}

/* --- the program's own hints ------------------------------------------------------------------------- */

static void test_hints(void)
{
    static struct Vert mem[600];
    static UWORD ix[4000];
    ULONG l, i, k, on, gen, sent, usage;
    struct Array bufs[NARR];
    struct Draw d;

    for (usage = 0; usage < 2; usage++)
        for (l = 0; l < NLAY; l++)
        {
            Start(l, 20, 20, usage ? GL_DYNAMIC_DRAW : GL_STATIC_DRAW);
            memcpy(bufs, arr, sizeof(arr));
            memcpy(mem, mesh, sizeof(mem));
            memcpy(ix, list, grid_i * 2);
            for (i = 0; i < 6; i++)
            {
                on = i & 1;
                Hints(on ? GL_NICEST : GL_DONT_CARE, on ? GL_NICEST : GL_DONT_CARE);
                T->GLHint(X, GL_RGL_ARRAYS_TAG_HINT, 5 + i);    /* a tag: not for a buffer's draws */
                T->GLHint(X, GL_RGL_DYNAMIC_ARRAYS_HINT, i >= 4 ? GL_NICEST : GL_DONT_CARE);
                gen = core.static_gen;
                /* from the buffers */
                memcpy(arr, bufs, sizeof(arr));
                Point(0);
                (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "hints-buffers");
                sent = Shot(&whole, HOW_ELEMENTS, ib, 0, "hints-buffers");
                if (l < L_KEYED && !usage)
                    CHECK_INT(sent, 0);
                if (l < L_KEYED && !usage && i > 0)
                    CHECK_INT(Shot(&whole, HOW_ELEMENTS, ib, 0, "hints-buffers"), 0);
                T->GLHint(X, GL_RGL_ARRAYS_TAG_HINT, 900 + i);
                sent = Shot(&whole, HOW_ELEMENTS, ib, 0, "hints-tag");
                if (l < L_KEYED && !usage)
                    CHECK_INT(sent, 0);
                /* one of them alone, no tag */
                T->GLHint(X, GL_RGL_ARRAYS_TAG_HINT, 0);
                for (k = 0; k < 3; k++)
                {
                    Hints(k == 0 ? GL_NICEST : GL_DONT_CARE, k == 1 ? GL_NICEST : GL_DONT_CARE);
                    T->GLHint(X, GL_RGL_DYNAMIC_ARRAYS_HINT, k == 2 ? GL_NICEST : GL_DONT_CARE);
                    sent = Shot(&whole, HOW_ELEMENTS, ib, 0, "hints-alone");
                    if (l < L_KEYED && !usage)
                        CHECK_INT(sent, 0);
                }
                Hints(on ? GL_NICEST : GL_DONT_CARE, on ? GL_NICEST : GL_DONT_CARE);
                T->GLHint(X, GL_RGL_DYNAMIC_ARRAYS_HINT, i >= 4 ? GL_NICEST : GL_DONT_CARE);
                T->GLHint(X, GL_RGL_ARRAYS_TAG_HINT, 5 + i);
                /* the program's lock and hints, its list in memory: that is keyed by
                 * its address, unread, as without buffers */
                if (on && !usage && l < L_KEYED)
                {
                    d = whole;
                    d.right = ix;
                    T->GLLockArrays(X, 0, (GLsizei) grid_v);
                    for (k = 0; k < 2; k++)
                    {
                        Current();
                        Wipe();
                        Meter();
                        Issue(&d, HOW_ELEMENTS, 0, 0);
                        CHECK(k == 0 || Sent() == 0);
                        ix[3] ^= 1;                 /* (and it does not say so) */
                    }
                    T->GLUnlockArrays(X);
                    Render();
                }
                d = whole;
                d.type = 0;
                d.count = grid_v / 3 * 3;
                (void) Shot(&d, HOW_ARRAYS, 0, 0, "hints-arrays");
                d = whole;
                d.right = ix;
                (void) Shot(&d, HOW_ELEMENTS, 0, 0, "hints-list");
                CHECK_INT(core.static_arrays, on);
                CHECK_INT(core.static_indices, on);
                CHECK_INT(core.static_gen, gen);
                CHECK_INT(core.static_tag, 5 + i);
                CHECK_INT(core.dynamic_arrays, i >= 4);
                /* from the program's memory */
                for (k = 0; k < NARR; k++)
                {
                    arr[k].buf = 0;
                    arr[k].copy = (const UBYTE *) mem + arr[k].off;
                }
                Point(0);
                T->GLLockArrays(X, 0, (GLsizei) grid_v);
                Current();
                Wipe();
                Issue(&d, HOW_ELEMENTS, 0, 0);
                (void) Same(&d, "hints-memory");
                T->GLUnlockArrays(X);
                (void) Shot(&d, HOW_ELEMENTS, 0, 0, "hints-memory");
                /* the memory changes: the program says so where it has hinted */
                for (k = 0; k < grid_v; k++)
                    mem[k].p[0] = 64.0f - mem[k].p[0];
                for (k = 0; k < grid_i; k++)
                    ix[k] = list[(k * 5 + i) % grid_i];
                Hints(GL_FASTEST, GL_FASTEST);
                (void) Shot(&d, HOW_ELEMENTS, 0, 0, "hints-changed");
                /* hints on a buffer that is written: as up to 0.77 */
                Hints(GL_NICEST, GL_NICEST);
                memcpy(arr, bufs, sizeof(arr));
                Point(0);
                (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "hints-before");
                Grid(20, 20, 200 + i);
                T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb);
                T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_v * sizeof(struct Vert)), mesh);
                T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
                T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_i * 2), ix);
                d = whole;
                d.right = ix;
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, "hints-written");
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, "hints-written");
                T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_i * 2), list);
                Frame();
                Frame();                                /* (written now and then, not "hot") */
                Frame();
            }
        }
    /* the program's lock: a write behind the first draw, the same lock */
    for (usage = 0; usage < 2; usage++)
        for (l = 0; l < NLAY; l++)
        {
            Start(l, 20, 20, usage ? GL_STREAM_DRAW : GL_STATIC_DRAW);
            for (i = 0; i < 4; i++)
            {
                T->GLLockArrays(X, 0, (GLsizei) grid_v);
                Current();
                Wipe();
                Issue(&whole, HOW_ELEMENTS, ib, 0);
                (void) Same(&whole, "hints-lock");
                d = whole;
                d.type = 0;
                d.first = i;
                d.count = 300;
                Wipe();
                Issue(&d, HOW_ARRAYS, 0, 0);
                (void) Same(&d, "hints-lock-arrays");
                d = whole;
                Wipe();
                Issue(&d, HOW_ELEMENTS, 0, 0);          /* the list from memory */
                (void) Same(&d, "hints-lock-list");
                CHECK_INT(core.lock_count, grid_v);
                T->GLUnlockArrays(X);
                Grid(20, 20, 300 + i);
                T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb);
                T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_v * sizeof(struct Vert)), mesh);
            }
            /* a lock over more vertices than the draw uses, one that does not
             * start at 0 */
            T->GLLockArrays(X, 100, 300);
            d = whole;
            d.right = list + 5 * 19 * 6 + 60;
            d.count = 900;
            for (i = 0; i < 2; i++)
            {
                Current();
                Wipe();
                Meter();
                Issue(&d, HOW_ELEMENTS, ib, (5 * 19 * 6 + 60) * 2);
                (void) Same(&d, "hints-lock-part");
            }
            T->GLUnlockArrays(X);
            /* a lock past the buffer's end: what lies there is not the
             * buffer's and may change, so nothing is keyed by address */
            Start(l, 20, 20, usage ? GL_STREAM_DRAW : GL_STATIC_DRAW);
            for (i = 0; i < 2; i++)
            {
                T->GLLockArrays(X, 0, (GLsizei) (grid_v + 1 - i));
                Current();
                Wipe();
                k = core.stat_uc_smiss_v;
                Issue(&whole, HOW_ELEMENTS, ib, 0);
                (void) Same(&whole, "hints-lock-past");
                if (l < L_KEYED)
                    CHECK_INT(core.stat_uc_smiss_v - k, i == 1 && !usage);
                T->GLUnlockArrays(X);
            }
        }
}

/* --- whatever else is in the table --------------------------------------------------------------------- */

enum { G_LOGICOP, G_STIPPLE, G_PLANE, G_SELECTED, G_BLENDED, G_VP, G_LINES, G_POINTS, G_FB, G_FBPLANE, G_FLAT, G_CULL,
       G_CULLED, NGROUP };
static const char *const g_name[NGROUP] = { "logicop", "stipple", "plane", "selected", "blended", "vp", "lines",
                                            "points", "fb", "fbplane", "flat", "cull", "culled-lines" };

static void Group(ULONG g, ULONG on)
{
    static const GLdouble plane[4] = { 0.0, 1.0, 0.0, -20.0 };
    static const GLfloat w[2] = { 0.5f, 0.5f };
    static GLubyte stip[128];
    ULONG k;

    if (g == G_LOGICOP)
    {
        T->GLLogicOp(X, GL_INVERT);
        T->MGLSetState(X, GL_COLOR_LOGIC_OP, (GLboolean) on);
    }
    else if (g == G_STIPPLE)
    {
        for (k = 0; k < 128; k++)
            stip[k] = (GLubyte) (k < 64 ? 0xf0 : 0xaa);
        T->GLPolygonStipple(X, stip);
        T->MGLSetState(X, GL_POLYGON_STIPPLE, (GLboolean) on);
    }
    else if (g == G_PLANE)
    {
        T->GLClipPlane(X, GL_CLIP_PLANE0, plane);
        T->MGLSetState(X, GL_CLIP_PLANE0, (GLboolean) on);
    }
    else if (g == G_SELECTED || g == G_BLENDED)
    {
        T->GLMatrixMode(X, GL_MODELVIEW1_ARB);
        T->GLLoadIdentity(X);
        if (on)
            T->GLTranslatef(X, 9.0f, -4.0f, 0.0f);
        if (g == G_BLENDED)
        {
            T->GLVertexBlendARB(X, 2);
            T->GLWeightfvARB(X, 2, w);
            T->MGLSetState(X, GL_VERTEX_BLEND_ARB, (GLboolean) on);
        }
        if (g == G_BLENDED || !on)
            T->GLMatrixMode(X, GL_MODELVIEW);
    }
    else if (g == G_VP)
    {
        if (on)
            VProg_Bind(&core, (HasNormal(lay) || !HasColour(lay)) ? &lit_prog : &prog);
        VProg_Enable(&core, on);
        Rgltab_Arm(&core);                  /* rglprog.c's */
        Rgltab_TableReset(&cur->rgl);
    }
    else if (g == G_LINES || g == G_POINTS)
        T->GLPolygonMode(X, GL_FRONT_AND_BACK, on ? (g == G_LINES ? GL_LINE : GL_POINT) : GL_FILL);
    else if (g == G_FB || g == G_FBPLANE)
    {
        static GLuint fbo[3];

        if (on)
        {
            T->GLGenFramebuffers(X, 1, &fbo[cur - world]);
            T->GLBindFramebuffer(X, GL_FRAMEBUFFER_EXT, fbo[cur - world]);
            T->GLFramebufferTexture2D(X, GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, FBTEX, 0);
            CHECK_HEX(T->GLCheckFramebufferStatus(X, GL_FRAMEBUFFER_EXT), GL_FRAMEBUFFER_COMPLETE_EXT);
        }
        else
            T->GLBindFramebuffer(X, GL_FRAMEBUFFER_EXT, 0);
        if (g == G_FBPLANE)
            Group(G_PLANE, on);
    }
    else if (g == G_FLAT)
        T->GLShadeModel(X, on ? GL_FLAT : GL_SMOOTH);
    else if (g == G_CULL)
        T->MGLSetState(X, GL_CULL_FACE, (GLboolean) on);
    else if (g == G_CULLED)
    {
        Group(G_CULL, on);
        Group(G_LINES, on);
    }
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void Both(ULONG g, ULONG on)
{
    if (g == G_FB || g == G_FBPLANE)
        in_fb = on;
    Group(g, on);
    Enter(RIGHT);
    Group(g, on);
    Enter(TESTED);
}

static void test_groups(void)
{
    ULONG g, l, how, when, sent, i;
    struct Draw d;
    char name[80];

    lit_least = 60;
    for (g = 0; g < NGROUP; g++)
        for (l = 0; l < NLAY; l++)
        {
            /* (the program reads position and colour; the TCL's own blending is not drawn by the model) */
            if (g == G_VP && l != L_COLOUR)
                continue;
            /* on before the buffers, or behind them */
            for (when = (l == L_COLOUR || l == L_LITTEX) ? 0 : 1; when < 2; when++)
                for (how = 0; how < NHOW; how++)
                {
                    snprintf(name, sizeof(name), "groups-%s-%lu", g_name[g], (unsigned long) how);
                    blend_probe = (g == G_SELECTED || g == G_BLENDED) ? "8" : NULL;
                    unlisted = g == G_STIPPLE;
                    Fresh();
                    Grid(14, 12, 9);
                    Layout(l);
                    if (!when)
                        Both(g, 1);
                    Load(GL_STATIC_DRAW);
                    Point(0);
                    d = whole;
                    range_lo = 0;
                    range_hi = grid_v - 1;
                    if (how >= HOW_ARRAYS && how != HOW_ELEMENT)
                    {
                        d.type = 0;
                        d.count = grid_v / 3 * 3;
                    }
                    if (when)
                    {
                        (void) Shot(&d, how, ib, 0, name);
                        Both(g, 1);
                    }
                    for (i = 0; i < 3; i++)
                        sent = Shot(&d, how, ib, 0, name);
                    if (l < L_KEYED && g != G_BLENDED && g != G_LINES && g != G_POINTS && g != G_CULLED
                        && how != HOW_ELEMENT)
                        CHECK_INT(sent, 0);
                    /* other vertices, some of them turned over (polymode.c keeps
                     * the polygons' areas under the hints), another list */
                    for (i = 0; i < grid_v; i++)
                        mesh[i].p[0] += (float) ((i * 5) % 7) * ((i % 28 < 14) ? 1.0f : -1.5f);
                    T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb);
                    T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_v * sizeof(struct Vert)), mesh);
                    (void) Shot(&d, how, ib, 0, name);
                    for (i = 0; i + 1 < grid_i; i += 3)
                    {
                        UWORD v = list[i];

                        list[i] = list[i + 1];
                        list[i + 1] = v;
                    }
                    T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
                    T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_i * 2), list);
                    (void) Shot(&d, how, ib, 0, name);
                    /* a list from memory, a lock */
                    if (how <= HOW_RANGE)
                        (void) Shot(&d, how, 0, 0, name);
                    T->GLLockArrays(X, 0, (GLsizei) grid_v);
                    Current();
                    Wipe();
                    Issue(&d, how, ib, 0);
                    (void) Same(&d, name);
                    T->GLUnlockArrays(X);
                    /* off again */
                    Both(g, 0);
                    (void) Shot(&d, how, ib, 0, name);
                    sent = Shot(&d, how, ib, 0, name);
                    if (l < L_KEYED && how != HOW_ELEMENT)
                        CHECK_INT(sent, 0);
                    CHECK(T->GLDrawElements == V31_Ebo_GLDrawElements);
                }
        }
    blend_probe = NULL;
    unlisted = 0;
    lit_least = 200;
    /* a display list being made: array draws run at once and are not in it */
    for (l = 0; l < L_KEYED; l++)
    {
        Start(l, 14, 12, GL_STATIC_DRAW);
        (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "groups-list");
        T->GLNewList(X, 3, GL_COMPILE);
        T->GLEndList(X);
        CHECK_INT(Shot(&whole, HOW_ELEMENTS, ib, 0, "groups-list"), 0);
        d = whole;
        d.type = 0;
        d.count = grid_v / 3 * 3;
        (void) Shot(&d, HOW_ARRAYS, 0, 0, "groups-list");
        CHECK_INT(Shot(&d, HOW_ARRAYS, 0, 0, "groups-list"), 0);
    }
}

/* --- big ------------------------------------------------------------------------------------------------- */

static void test_big(void)
{
    struct Draw d;
    ULONG l, i, sent, hint, locked;

    for (l = 0; l < NLAY; l++)
        for (hint = 0; hint < 2; hint++)
        {
            /* more than the stream holds: in pieces */
            Fresh();
            Grid(150, 120, 2);
            Layout(l);
            Load(GL_STATIC_DRAW);
            Point(0);
            if (hint)
                Hints(GL_NICEST, GL_NICEST);
            d = whole;
            d.count = 65532;
            for (i = 0; i < 3; i++)
            {
                locked = core.stat_lock_draws;
                sent = Shot(&d, HOW_ELEMENTS, ib, 0, "big");
                CHECK(core.stat_lock_draws != locked);  /* (never vertex by vertex) */
                Frame();
            }
            if (l < L_KEYED)
                CHECK_INT(sent, 0);
            d.type = 0;
            d.count = grid_v / 3 * 3;
            for (i = 0; i < 3; i++)
            {
                locked = core.stat_lock_draws;
                sent = Shot(&d, HOW_ARRAYS, 0, 0, "big-arrays");
                /* (a q: no lock of autolock.c's, from memory neither) */
                CHECK((core.stat_lock_draws != locked) == (l < L_Q0));
                Frame();
            }
            if (l < L_KEYED)
                CHECK(sent <= d.count * 2 + 64 * 4);    /* (the pieces' lists, by their bytes) */
            d = whole;
            d.count = 65532;
            for (i = 0; i < 2; i++)
            {
                (void) Shot(&d, HOW_ELEMENTS, 0, 0, "big-list");
                Frame();
            }
            if (hint)
                Hints(GL_DONT_CARE, GL_DONT_CARE);
            T->GLLockArrays(X, 0, (GLsizei) grid_v);
            Current();
            Wipe();
            Issue(&d, HOW_ELEMENTS, ib, 0);
            (void) Same(&d, "big-lock");
            T->GLUnlockArrays(X);
            Frame();
        }
    /* more than 65535 vertices: a 32 bit list's vertices, glDrawArrays past them */
    lit_least = 20;
    for (l = 0; l < NLAY; l++)
    {
        Fresh();
        Grid(280, 250, 2);
        Layout(l);
        Load(GL_STATIC_DRAW);
        Point(0);
        for (i = 0; i < 4096; i++)
            list32[i] = 65000 + (i * 7) % 2000;
        d = whole;
        d.type = GL_UNSIGNED_INT;
        d.right = list32;
        d.count = 3000;
        ib = NewBuf(GL_ELEMENT_ARRAY_BUFFER, list32, sizeof(list32), GL_STATIC_DRAW);
        for (i = 0; i < 2; i++)
            (void) Shot(&d, HOW_ELEMENTS, ib, 0, "big-32");
        d.type = 0;
        d.first = 66000;
        d.count = 1500;
        for (i = 0; i < 3; i++)
            sent = Shot(&d, HOW_ARRAYS, 0, 0, "big-far");
        if (l < L_KEYED)
            CHECK_INT(sent, 0);
    }
    /* a cache that does not take the mesh, and one that is full all the time */
    for (l = 0; l < NLAY; l++)
    {
        Fresh();
        Grid(60, 60, 2);
        Layout(l);
        Load(GL_STATIC_DRAW);
        Point(0);
        Core_UCacheFix(&core, 65536);
        CHECK(core.ucache_size <= 65536);
        lit_least = 40;
        for (i = 0; i < 4; i++)
        {
            sent = Shot(&whole, HOW_ELEMENTS, ib, 0, "big-cache");
            CHECK(sent != 0);
            (void) Shot(&whole, HOW_ELEMENTS, 0, 0, "big-cache-list");
            Frame();
        }
        d = whole;
        for (i = 0; i < 60; i++)
        {
            d.count = 600;
            d.right = list + (i * 354) % (grid_i - 600);
            (void) Shot(&d, HOW_ELEMENTS, ib, ((i * 354) % (grid_i - 600)) * 2, "big-cache-parts");
            if (i % 10 == 9)
                Frame();
        }
        /* and none */
        core.no_ucache = 1;
        for (i = 0; i < 2; i++)
        {
            (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "big-none");
            (void) Shot(&whole, HOW_ELEMENTS, 0, 0, "big-none");
        }
        core.no_ucache = 0;
        lit_least = 200;
    }
}

/* --- the heap lost ------------------------------------------------------------------------------------------ */

static void test_lost(void)
{
    ULONG l, i, k, sent;
    struct Draw d;

    for (l = 0; l < NLAY; l++)
    {
        Start(l, 20, 20, GL_STATIC_DRAW);
        d = whole;
        d.type = 0;
        d.count = grid_v / 3 * 3;
        for (i = 0; i < 4; i++)
        {
            (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "lost");
            sent = Shot(&whole, HOW_ELEMENTS, ib, 0, "lost");
            if (l < L_KEYED)
                CHECK_INT(sent, 0);
            (void) Shot(&d, HOW_ARRAYS, 0, 0, "lost-arrays");
            (void) Shot(&whole, HOW_ELEMENTS, 0, 0, "lost-list");
            Frame();
            /* the bytes of the stream and the cache gone */
            for (k = 0; k < core.ucache_region / 4; k++)
                cur->vram[(core.heap.gpu + core.ucache_off) / 4 + k] = 0x7f7f7f7fUL;
            Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
        }
    }
}

/* --- the current values behind a draw ------------------------------------------------------------------------- */

/* what a program that relies on 0.77's (the last vertex's colour) sees */
static void test_after(void)
{
    ULONG l, how, i, buffers, now[2], color[2][NLAY][4];
    float tc[2][NLAY][4][2];
    struct Draw d;

    memset(tc, 0, sizeof(tc));
    for (buffers = 0; buffers < 2; buffers++)
        for (l = 0; l < NLAY; l++)
            for (how = 0; how < 4; how++)
            {
                /* elements from memory, arrays, multi, big arrays */
                Fresh();
                Grid(how == 3 ? 150 : 20, how == 3 ? 120 : 20, 4);
                Layout(l);
                Load(GL_STATIC_DRAW);
                for (i = 0; i < NARR && !buffers; i++)
                    arr[i].buf = 0;
                Point(0);
                d = whole;
                if (how != 0)
                {
                    d.type = 0;
                    d.first = 2;
                    d.count = (grid_v - 2) / 3 * 3;
                }
                Current();
                Issue(&d, how == 0 ? HOW_ELEMENTS : how == 2 ? HOW_MULTI : HOW_ARRAYS, 0, 0);
                now[0] = core.cur_color;
                color[buffers][l][how] = now[0];
                for (i = 0; i < 2; i++)
                    tc[buffers][l][how][i] = core.cur_st[0][i];
                Render();
            }
    for (l = 0; l < NLAY; l++)
        for (how = 0; how < 4; how++)
        {
            CHECK_HEX(color[1][l][how], color[0][l][how]);
            CHECK(tc[1][l][how][0] == tc[0][l][how][0] && tc[1][l][how][1] == tc[0][l][how][1]);
        }
}

/* --- an address that comes back ---------------------------------------------------------------------------------- */

static const void *DataOf(GLuint target)
{
    struct V31Buf *b;

    b = (target == GL_ARRAY_BUFFER) ? cur->rgl.vbo->ab : cur->rgl.vbo->eb;
    return b != NULL ? b->data : NULL;
}

static void test_address(void)
{
    static UWORD ix[4000];
    ULONG i, k, n, drawn;
    const void *was;
    struct Draw d;
    GLuint b;

    /* deleted and made again, the same address, with and without a draw of
     * the one between */
    for (k = 0; k < 2; k++)
    {
        Start(L_COLOUR, 20, 20, GL_STATIC_DRAW);
        (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "address");
        for (i = 0; i < 7; i++)
        {
            for (drawn = 0; drawn < 3; drawn++)
            {
                GLuint *q = k ? &ib : &vb;
                ULONG target = k ? GL_ELEMENT_ARRAY_BUFFER : GL_ARRAY_BUFFER;

                T->GLBindBuffer(X, target, *q);
                was = DataOf(target);
                T->GLDeleteBuffers(X, 1, q);
                for (n = 0; n < VBO_KINDS && !k; n++)
                    CHECK(cur->rgl.vbo->from[n].b == NULL);    /* (its memory is another's now) */
                if (k)
                    for (n = 0; n < grid_i; n++)
                        ix[n] = list[(n * 5 + i * 6 + drawn) % grid_i];
                else
                    Grid(20, 20, 500 + i * 3 + drawn);
                *q = k ? NewBuf(target, ix, grid_i * 2, GL_STATIC_DRAW)
                       : NewBuf(target, mesh, grid_v * sizeof(struct Vert), GL_STATIC_DRAW);
                CHECK(DataOf(target) == was);
                if (!k)
                {
                    for (n = 0; n < NARR; n++)
                        arr[n].buf = vb;
                    Point(0);
                }
                d = whole;
                if (k)
                    d.right = ix;
                if (drawn != 1)             /* the second one goes undrawn */
                    (void) Shot(&d, HOW_ELEMENTS, ib, 0, "address-again");
            }
            for (n = 0; n < i; n++)
                Frame();
        }
    }
    /* a buffer that was drawn, one that never was: the one behind both must
     * not take the first one's keys (its number is the higher of the two) */
    for (k = 0; k < 2; k++)
    {
        GLuint x[3];

        Start(L_COLOUR, 20, 20, GL_STATIC_DRAW);
        (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "address-highest");
        was = DataOf(GL_ARRAY_BUFFER);
        for (i = 0; i < 3; i++)             /* its generation goes up */
        {
            Grid(20, 20, 600 + i);
            T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_v * sizeof(struct Vert)), mesh);
            (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "address-highest");
            Frame();
            Frame();
        }
        x[0] = NewBuf(GL_ARRAY_BUFFER, mesh, 100, GL_STATIC_DRAW);  /* never drawn, generation low */
        T->GLDeleteBuffers(X, 1, &vb);
        T->GLDeleteBuffers(X, 1, &x[0]);
        Grid(20, 20, 610);
        vb = NewBuf(GL_ARRAY_BUFFER, mesh, grid_v * sizeof(struct Vert), GL_STATIC_DRAW);
        CHECK(DataOf(GL_ARRAY_BUFFER) == was);
        for (n = 0; n < NARR; n++)
            arr[n].buf = vb;
        Point(0);
        (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "address-highest");
    }
    /* an element buffer's address as glDrawArrays' own list, and back */
    Start(L_COLOUR, 20, 20, GL_STATIC_DRAW);
    for (i = 0; i < 4; i++)
    {
        d = whole;
        d.type = 0;
        d.count = 300;
        for (n = 0; n < 1024; n++)
            ix[n] = (UWORD) ((n * 7 + i) % 300);    /* the vertices of 0, 1, 2 .., as many of them */
        b = NewBuf(GL_ELEMENT_ARRAY_BUFFER, ix, 2048, GL_STATIC_DRAW);
        was = DataOf(GL_ELEMENT_ARRAY_BUFFER);
        {
            struct Draw e;

            e = whole;
            e.right = ix;
            e.count = 300;
            lit_least = 40;
            (void) Shot(&e, HOW_ELEMENTS, b, 0, "address-list");
        }
        T->GLDeleteBuffers(X, 1, &b);
        lit_least = 40;
        (void) Shot(&d, HOW_ARRAYS, 0, 0, "address-count");
        if (i == 0)
        {
            CHECK(cur->rgl.vbo->up.data == was);
            /* a longer one: its first address is free for an element buffer */
            d.type = 0;
        }
        CHECK_INT(Shot(&d, HOW_ARRAYS, 0, 0, "address-count"), 0);
        lit_least = 200;
    }
    {
        static struct Vert big[2100];

        (void) NewBuf(GL_ARRAY_BUFFER, mesh, 100, GL_STATIC_DRAW);  /* (the heat of those made anew) */
        for (i = 0; i < 2100; i++)
            big[i] = mesh[(i * 13) % 400];
        was = cur->rgl.vbo->up.data;
        b = NewBuf(GL_ARRAY_BUFFER, big, sizeof(big), GL_STATIC_DRAW);
        arr[VA_].buf = arr[CA_].buf = b;
        arr[VA_].copy = (const UBYTE *) big + arr[VA_].off;
        arr[CA_].copy = (const UBYTE *) big + arr[CA_].off;
        Point(0);
        d = whole;
        d.type = 0;
        d.count = 2100;
        (void) Shot(&d, HOW_ARRAYS, 0, 0, "address-longer");
        CHECK(cur->rgl.vbo->up.data != was);
        for (n = 0; n < 1024; n++)
            ix[n] = (UWORD) ((n * 17) % 2000);
        b = NewBuf(GL_ELEMENT_ARRAY_BUFFER, ix, 2048, GL_STATIC_DRAW);
        CHECK(DataOf(GL_ELEMENT_ARRAY_BUFFER) == was);
        for (d.count = 12; d.count <= 300; d.count += 48)
        {
            d.type = GL_UNSIGNED_SHORT;
            d.right = ix;
            lit_least = 1;
            (void) Shot(&d, HOW_ELEMENTS, b, 0, "address-was-count");
            lit_least = 200;
        }
    }
    /* the same with nothing deleted before: the list that has gone is the
     * only one to say so */
    Start(L_COLOUR, 50, 50, GL_STATIC_DRAW);
    lit_least = 1;
    d = whole;
    d.type = 0;
    d.count = 300;
    (void) Shot(&d, HOW_ARRAYS, 0, 0, "address-count");
    was = cur->rgl.vbo->up.data;
    d.count = 2100;
    (void) Shot(&d, HOW_ARRAYS, 0, 0, "address-longer");
    CHECK(cur->rgl.vbo->up.data != was);
    b = NewBuf(GL_ELEMENT_ARRAY_BUFFER, ix, 2048, GL_STATIC_DRAW);
    for (n = 0; n < 300; n++)
        ix[n] = (UWORD) ((n * 7) % 300);
    T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, 2048, ix);
    CHECK(DataOf(GL_ELEMENT_ARRAY_BUFFER) == was);
    d.type = GL_UNSIGNED_SHORT;
    d.right = ix;
    d.count = 300;
    (void) Shot(&d, HOW_ELEMENTS, b, 0, "address-was-count");
    /* the numbers have run out: nothing is static any more, and right */
    Start(L_COLOUR, 20, 20, GL_STATIC_DRAW);
    lit_least = 200;
    cur->rgl.vbo->last = 0x7ffffff0UL - 3;
    for (i = 0; i < 6; i++)
    {
        (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "address-end");
        CHECK_INT(cur->rgl.vbo->ab->st, i < 3);
        Grid(20, 20, 650 + i);
        T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_v * sizeof(struct Vert)), mesh);
        for (n = 0; n < 3; n++)
            Frame();
    }
    CHECK(cur->rgl.vbo->last <= 0x7ffffff0UL);
    lit_least = 1;
    /* the first vertex goes into the list's key beside the generation: two
     * draws of one place whose lists differ, first vertex and generation
     * one apart each */
    lit_least = 1;
    Start(L_COLOUR, 20, 20, GL_STATIC_DRAW);
    b = NewBuf(GL_ELEMENT_ARRAY_BUFFER, NULL, 256, GL_STATIC_DRAW);
    for (i = 0; i < 64; i++)
    {
        for (n = 0; n < 90; n++)
            ix[n] = (UWORD) ((i ^ 21) + (n == 0 ? 0 : n == 1 ? 59 : (n * (2 * i + 7) + n / 3 + (n % 3) * 20) % 60));
        T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, 180, ix);
        d = whole;
        d.count = 90;
        d.right = ix;
        (void) Shot(&d, HOW_ELEMENTS, b, 0, "address-first");
        Frame();
        Frame();
    }
    lit_least = 200;
}

/* --- contexts, the table --------------------------------------------------------------------------------------------- */

static void test_contexts(void)
{
    struct Array a[2][NARR];
    GLuint ibs[2];
    ULONG i, w, k, sent, order, round;
    static struct Vert m[2][400];

    /* a program without buffers has the library's own table */
    Fresh();
    Grid(20, 20, 1);
    Layout(L_COLOUR);
    Point(0);
    whole.mode = GL_TRIANGLES;
    whole.count = grid_i;
    whole.type = GL_UNSIGNED_SHORT;
    whole.right = list;
    (void) Shot(&whole, HOW_ELEMENTS, 0, 0, "contexts-none");
    CHECK(TableIs(&tab_ours));
    CHECK(memcmp(&tab_ours, &MiniGLDispatchTable, sizeof(tab_ours)) == 0);
    CHECK(cur->rgl.vbo == NULL);
    CHECK_INT(cur->rgl.tab_hooks, 0);
    CHECK_INT(core31_tab_used, 0);
    /* a name, a delete, 0 bound: still */
    {
        GLuint b;

        T->GLGenBuffers(X, 1, &b);
        CHECK(!Hook_GLIsBuffer(X, b));
        T->GLBindBuffer(X, GL_ARRAY_BUFFER, 0);
        T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, 0);
        CHECK(TableIs(&tab_ours));
        T->GLBindBuffer(X, GL_ARRAY_BUFFER, b);
        CHECK(!TableIs(&tab_ours));
        CHECK(Hook_GLIsBuffer(X, b));
        CHECK(T->GLDrawElements == V31_Ebo_GLDrawElements);
    }
    /* two contexts of the task, in turns; one goes, then the other */
    for (order = 0; order < 2; order++)
        for (round = 0; round < 2; round++)
        {
            Fresh();
            Create(SECOND, &tab_ours, (struct Task *) (void *) &task_ours);
            for (w = 0; w < 2; w++)
            {
                Enter(TESTED);
                Grid(20, 20, 70 + w);
                Layout(L_COLOUR);
                memcpy(m[w], mesh, sizeof(m[w]));
                Enter(w ? SECOND : TESTED);
                LayState();
                if (w == 1 && round == 1)
                    vb = 0, ib = 0;                 /* this one has no buffers */
                else
                    Load(GL_STATIC_DRAW);
                ibs[w] = ib;
                for (k = 0; k < NARR; k++)
                {
                    arr[k].buf = vb;
                    arr[k].copy = (const UBYTE *) m[w] + arr[k].off;
                }
                memcpy(a[w], arr, sizeof(arr));
                Point(0);
            }
            whole.mode = GL_TRIANGLES;
            whole.count = grid_i;
            whole.type = GL_UNSIGNED_SHORT;
            whole.right = list;
            whole.first = 0;
            for (i = 0; i < 6; i++)
                for (w = 0; w < 2; w++)
                {
                    struct Draw d;

                    memcpy(arr, a[w], sizeof(arr));
                    Enter(w ? SECOND : TESTED);
                    Current();
                    Wipe();
                    Meter();
                    Issue(&whole, HOW_ELEMENTS, ibs[w], 0);
                    sent = Sent();
                    if (i > 0 && !(w && round))
                        CHECK_INT(sent, 0);
                    Render();
                    Keep(pic[0]);
                    Frame();
                    Right(&whole);
                    CHECK_INT(memcmp(pic[0], pic[1], sizeof(pic[0])), 0);
                    d = whole;
                    d.type = 0;
                    d.count = 300;
                    Enter(w ? SECOND : TESTED);
                    Current();
                    Wipe();
                    Issue(&d, (i & 1) ? HOW_ARRAYS : HOW_MULTI, 0, 0);
                    Render();
                    Keep(pic[0]);
                    Frame();
                    Right(&d);
                    CHECK_INT(memcmp(pic[0], pic[1], sizeof(pic[0])), 0);
                    if (i == 2 && w == 0)
                    {
                        /* a group for both of them (it is the table's) */
                        Enter(SECOND);
                        T->GLPolygonMode(X, GL_FRONT_AND_BACK, GL_LINE);
                        T->GLPolygonMode(X, GL_FRONT_AND_BACK, GL_FILL);
                    }
                }
            Delete(order ? SECOND : TESTED);
            w = order ? 0 : 1;
            memcpy(arr, a[w], sizeof(arr));
            Enter(w ? SECOND : TESTED);
            if (w == 0 || round == 0)
            {
                CHECK(T->GLDrawElements == V31_Ebo_GLDrawElements);
                CHECK(T->GLDrawArrays != MiniGLDispatchTable.GLDrawArrays);
                CHECK(T->GLVertexPointer != MiniGLDispatchTable.GLVertexPointer);
            }
            else
                CHECK(TableIs(&tab_ours));
            for (i = 0; i < 2; i++)
            {
                Current();
                Wipe();
                Meter();
                Issue(&whole, HOW_ELEMENTS, ibs[w], 0);
                if (w == 0 || round == 0)
                    CHECK_INT(Sent(), 0);
                Render();
                Keep(pic[0]);
                Right(&whole);
                CHECK_INT(memcmp(pic[0], pic[1], sizeof(pic[0])), 0);
                Enter(w ? SECOND : TESTED);
            }
            Delete(w ? SECOND : TESTED);
            CHECK(TableIs(&tab_ours));
        }
}

/* --- errors, no memory -------------------------------------------------------------------------------------------------- */

static void Refused(ULONG want)
{
    CHECK_HEX(Core_GetError(&core), want);
    CHECK_INT(core.lock_count, 0);
}

static void test_refused(void)
{
    ULONG l, i, at, size, left, e;
    struct Draw d;
    void *m;

    Start(L_COLOUR, 20, 20, GL_STATIC_DRAW);
    (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "refused");
    at = (ULONG) (cur->cs.ptr - cur->stream);
    size = grid_i * 2;
    T->GLDrawElements(X, GL_TRIANGLES, -1, GL_UNSIGNED_SHORT, NULL);
    Refused(GL_INVALID_VALUE);
    T->GLDrawElements(X, GL_TRIANGLES, 3, GL_FLOAT, NULL);
    Refused(GL_INVALID_ENUM);
    T->GLDrawElements(X, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (const GLvoid *) (size_t) (size - 4));
    Refused(GL_INVALID_OPERATION);
    T->GLDrawElements(X, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, (const GLvoid *) (size_t) 0xfffffffeUL);
    Refused(GL_INVALID_OPERATION);
    T->GLDrawElements(X, GL_TRIANGLES, 0x7ffffff0L, GL_UNSIGNED_INT, NULL);
    Refused(GL_INVALID_OPERATION);
    T->GLDrawElements(X, GL_TRIANGLES, (GLsizei) (size / 2 + 1), GL_UNSIGNED_SHORT, NULL);
    Refused(GL_INVALID_OPERATION);
    T->GLDrawElements(X, 77, 30, GL_UNSIGNED_SHORT, NULL);
    Refused(GL_INVALID_ENUM);
    T->GLDrawArrays(X, 77, 0, 30);
    Refused(GL_INVALID_ENUM);
    /* the two short ways say which call it was, as the long one */
    Point(0);
    cur->rgl.err_where = NULL;
    T->GLDrawElements(X, 77, (GLsizei) whole.count, GL_UNSIGNED_SHORT, NULL);
    CHECK(cur->rgl.err_where != NULL && strcmp(cur->rgl.err_where, "glDrawElements") == 0);
    Refused(GL_INVALID_ENUM);
    T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, 0);
    T->GLBindBuffer(X, GL_ARRAY_BUFFER, 0);
    T->GLVertexPointer(X, 3, GL_FLOAT, sizeof(struct Vert), mesh);
    T->GLLockArrays(X, 0, (GLsizei) grid_v);
    cur->rgl.err_where = NULL;
    T->GLDrawElements(X, GL_TRIANGLES, 3, GL_FLOAT, list);
    CHECK(cur->rgl.err_where != NULL && strcmp(cur->rgl.err_where, "glDrawElements") == 0);
    T->GLUnlockArrays(X);
    Refused(GL_INVALID_ENUM);
    cur->rgl.err_where = NULL;
    T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
    Point(0);
    T->GLDrawArrays(X, GL_TRIANGLES, 0, -5);
    Refused(GL_INVALID_VALUE);
    T->GLDrawElements(X, GL_TRIANGLES, 0, GL_UNSIGNED_SHORT, NULL);
    T->GLDrawArrays(X, GL_TRIANGLES, 0, 0);
    Refused(GL_NO_ERROR);
    m = T->GLMapBuffer(X, GL_ELEMENT_ARRAY_BUFFER, GL_READ_WRITE);
    CHECK(m != NULL);
    T->GLDrawElements(X, GL_TRIANGLES, 30, GL_UNSIGNED_SHORT, NULL);
    Refused(GL_INVALID_OPERATION);
    CHECK_INT(cur->cs.ptr - cur->stream, at);           /* nothing of it sent */
    CHECK_INT(T->GLUnmapBuffer(X, GL_ELEMENT_ARRAY_BUFFER), GL_TRUE);
    (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "refused-unmapped");
    /* inside glBegin */
    T->GLBegin(X, GL_TRIANGLES);
    T->GLDrawElements(X, GL_TRIANGLES, 30, GL_UNSIGNED_SHORT, NULL);
    T->GLDrawArrays(X, GL_TRIANGLES, 0, 30);
    T->GLEnd(X);
    e = Core_GetError(&core);
    CHECK_HEX(e, GL_INVALID_OPERATION);
    Render();
    /* an array buffer mapped while it is drawn from: its bytes, as they are */
    for (l = 0; l < NLAY; l++)
    {
        Start(l, 20, 20, GL_STATIC_DRAW);
        (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "refused-map");
        T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb);
        m = T->GLMapBuffer(X, GL_ARRAY_BUFFER, GL_READ_WRITE);
        for (i = 0; i < 4; i++)
        {
            Grid(20, 20, 700 + i);
            memcpy(m, mesh, grid_v * sizeof(struct Vert));
            (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "refused-mapped");
            (void) Shot(&whole, HOW_ELEMENTS, 0, 0, "refused-mapped");
            d = whole;
            d.type = 0;
            d.count = 300;
            (void) Shot(&d, HOW_ARRAYS, 0, 0, "refused-mapped");
        }
        CHECK_INT(T->GLUnmapBuffer(X, GL_ARRAY_BUFFER), GL_TRUE);
        (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "refused-unmap");
        /* glBufferData while it is mapped, what was written through the
         * pointer stays where the new size finds no memory */
        m = T->GLMapBuffer(X, GL_ARRAY_BUFFER, GL_WRITE_ONLY);
        Grid(20, 20, 710);
        memcpy(m, mesh, grid_v * sizeof(struct Vert));
        alloc_fail = 0;
        T->GLBufferData(X, GL_ARRAY_BUFFER, 1000, NULL, GL_STATIC_DRAW);
        alloc_fail = -1;
        CHECK_HEX(Core_GetError(&core), GL_OUT_OF_MEMORY);
        (void) Shot(&whole, HOW_ELEMENTS, ib, 0, "refused-memory");
        CHECK_INT(cur->rgl.vbo->ab->st, 1);     /* (not mapped any more, static as before) */
    }
    /* no memory for each piece in turn: the picture stays right */
    for (left = 0; left < 12; left++)
        for (l = 0; l < L_KEYED; l += 3)
        {
            Start(l, 20, 20, GL_STATIC_DRAW);
            alloc_fail = (LONG) left;
            for (i = 0; i < 3; i++)
            {
                Current();
                Wipe();
                Issue(&whole, HOW_ELEMENTS, ib, 0);
                Render();
                Keep(pic[0]);
                (void) Core_GetError(&core);
                alloc_fail = -1;
                Right(&whole);
                CHECK_INT(memcmp(pic[0], pic[1], sizeof(pic[0])), 0);
                alloc_fail = (LONG) (left / 2);
                Current();
                Wipe();
                Issue(&whole, HOW_ELEMENTS, 0, 0);
                Render();
                Keep(pic[0]);
                (void) Core_GetError(&core);
                alloc_fail = -1;
                CHECK_INT(memcmp(pic[0], pic[1], sizeof(pic[0])), 0);
                alloc_fail = (LONG) (left / 2);
                d = whole;
                d.type = 0;
                d.count = 300;
                Wipe();
                Current();
                Issue(&d, HOW_ARRAYS, 0, 0);
                Render();
                Keep(pic[0]);
                (void) Core_GetError(&core);
                alloc_fail = -1;
                Right(&d);
                CHECK_INT(memcmp(pic[0], pic[1], sizeof(pic[0])), 0);
                alloc_fail = (LONG) left;
            }
            alloc_fail = -1;
        }
    /* ... and for a context's first buffer */
    for (left = 0; left < 4; left++)
    {
        GLuint b;

        Fresh();
        alloc_fail = (LONG) left;
        T->GLGenBuffers(X, 1, &b);
        T->GLBindBuffer(X, GL_ARRAY_BUFFER, b);
        T->GLBufferData(X, GL_ARRAY_BUFFER, 1000, mesh, GL_STATIC_DRAW);
        alloc_fail = -1;
        e = Core_GetError(&core);
        CHECK(e == GL_OUT_OF_MEMORY || e == GL_NO_ERROR || e == GL_INVALID_OPERATION);
        T->GLVertexPointer(X, 3, GL_FLOAT, 0, mesh);
        T->GLBindBuffer(X, GL_ARRAY_BUFFER, b);
        T->GLBufferData(X, GL_ARRAY_BUFFER, 1000, mesh, GL_STATIC_DRAW);
        (void) Core_GetError(&core);
    }
}

/* The brake (V31Buf.hot) changes what a draw costs, never what it shows: let go
 * behind a write, a buffer that is written every few draws is drawn the static
 * way */
static void LetGo(ULONG target)
{
    struct V31Buf *b;

    b = (target == GL_ARRAY_BUFFER) ? cur->rgl.vbo->ab : cur->rgl.vbo->eb;
    if (b != NULL)
    {
        b->hot = 0;
        Vbo_State(cur->rgl.vbo, b);
    }
}

/* --- a mesh in parts --------------------------------------------------------------------------------------- */

static ULONG thorough;              /* "parts 0 0" and the others here: every layout, more seeds */

#define PARTS   12
static struct Draw part[PARTS];
static ULONG part_n;

static ULONG PartOff(ULONG k) { return (ULONG) ((const UBYTE *) part[k].right - (const UBYTE *) list); }

/* whole, cut into n lists behind one another (without the mesh's last vertex:
 * E_OFFSET has the pointer one further on) */
static void Cut(ULONG n, ULONG mode)
{
    ULONG k, per;

    per = (grid_i - 6) / n / 12 * 12;
    CHECK(per != 0 && n <= PARTS);
    part_n = n;
    for (k = 0; k < n; k++)
    {
        part[k] = whole;
        part[k].mode = mode;
        part[k].count = per;
        part[k].right = list + k * per;
    }
}

#define HELD    ((core.lk_valid & VBO_HELD) != 0)

/* one of them. (short_way: rglvbo.c Part has drawn it. The core's way and Hold
 * lock the range for the draw, and what that word had is gone) */
static ULONG short_way;
static ULONG again;                 /* ... with no block held in front of it: a draw it knew (VboDraw) */
static ULONG own_colours;           /* a current colour for each part, and what E_GREEN adds */
static float own_more;

static ULONG PShot(ULONG k, const char *name)
{
    ULONG sent, held;

    if (own_colours)
        now_green = 0.15f * (float) (k % 5 + 1) + own_more;
    held = HELD;
    core.lock_first = 0x123456L;
    sent = Shot(&part[k], HOW_ELEMENTS, ib, PartOff(k), name);
    short_way = core.lock_first == 0x123456L;
    again += short_way && !held;
    return sent;
}

/* Every layout and mode, with a program and without. And the same dwords as the
 * program's own lock under its hints, with the arrays in its memory */
static void test_parts(void)
{
    static ULONG at[2][PARTS + 1];
    struct Array keep[NARR];
    ULONG l, vp, mode, frame, k, i, n, sent, all, other, lo, hi;
    char name[80];

    lit_least = 3;
    for (l = 0; l < NLAY; l++)
        for (vp = 0; vp < 3; vp++)              /* (2: the normal is the program's only, no light) */
            for (mode = GL_POINTS; mode <= GL_POLYGON; mode++)
            {
                if ((vp && !HasProgram(l)) || (vp == 2 && !HasNormal(l)) || (!thorough && vp != (mode + l) % 3))
                    continue;
                snprintf(name, sizeof(name), "parts-mode%lu-vp%lu", (unsigned long) mode, (unsigned long) vp);
                Start(l, 20, 18, GL_STATIC_DRAW);
                Cut(8, mode);
                for (i = 0; i < 2; i++)
                {
                    Enter(i ? TESTED : RIGHT);
                    if (vp == 2)
                        T->MGLSetState(X, GL_LIGHTING, GL_FALSE);
                }
                if (vp)
                    Both(G_VP, 1);
                for (frame = 0; frame < 5; frame++)
                {
                    if (frame != 4)
                        Point(0);                   /* (4: none since the last frame) */
                    for (all = k = 0; k < part_n; k++)
                    {
                        sent = PShot(k, name);
                        all += sent;
                        if (mode == GL_LINE_LOOP || l >= L_KEYED)
                            continue;
                        /* 0: each on its own, the lists are read; 1: one block, and the lists
                         * for it; 2: all is there */
                        CHECK_INT(HELD, frame != 0);
                        if (frame == 1 && k > 0)
                            CHECK_INT(sent, part[k].count * 2);
                        if (frame >= 2)
                            CHECK_INT(sent, 0);
                        /* (the first one, too, as soon as it is known: VboDraw. Not under a program) */
                        CHECK_INT(short_way, frame >= 2 && (k > 0 || (frame == 4 && !vp)));
                    }
                    if (frame == 1 && mode != GL_LINE_LOOP && l < L_KEYED)
                        CHECK(all <= (grid_v * 11 + grid_i / 2) * 4 + part_n * 4);     /* (each vertex once) */
                    Frame();
                    CHECK(!HELD);
                }
                if (vp)
                    Both(G_VP, 0);
            }
    lit_least = 200;
    /* the stream, a matrix between the parts (a q: each part sends its vertices) */
    for (l = 0; l < L_Q0; l++)
        for (vp = 0; vp < 2; vp++)
        {
            if (vp && !HasProgram(l))
                continue;
            Start(l, 20, 18, GL_STATIC_DRAW);
            Cut(8, GL_TRIANGLES);
            for (lo = 0xffff, hi = i = 0; i < part_n * part[0].count; i++)
            {
                lo = (list[i] < lo) ? list[i] : lo;     /* (the lock that rglvbo.c's block is) */
                hi = (list[i] > hi) ? list[i] : hi;
            }
            memcpy(keep, arr, sizeof(arr));
            if (vp)
                Both(G_VP, 1);
            for (other = 0; other < 2; other++)
            {
                /* (warm: everything is on the card, all state is sent) */
                memcpy(arr, keep, sizeof(arr));
                if (other)
                {
                    for (k = 0; k < NARR; k++)
                        arr[k].buf = 0;
                    Hints(GL_NICEST, GL_NICEST);
                    T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, 0);
                }
                for (frame = 0; frame < 4; frame++)
                {
                    T->GLLoadIdentity(X);
                    Point(0);
                    Current();
                    Render();
                    if (other)
                        T->GLLockArrays(X, (GLint) lo, (GLsizei) (hi - lo + 1));
                    n = (ULONG) (cur->cs.ptr - cur->stream);
                    for (k = 0; k < part_n; k++)
                    {
                        at[other][k] = (ULONG) (cur->cs.ptr - cur->stream) - n;
                        T->GLTranslatef(X, 0.5f, 0.25f, 0.0f);
                        T->GLDrawElements(X, part[k].mode, (GLsizei) part[k].count, part[k].type,
                                          other ? part[k].right : (const GLvoid *) (size_t) PartOff(k));
                    }
                    at[other][k] = (ULONG) (cur->cs.ptr - cur->stream) - n;
                    if (other)
                        T->GLUnlockArrays(X);
                    if (frame == 3 && !other)
                        memcpy(first_dw, cur->stream + n, at[0][k] * 4);
                    else if (frame == 3)
                        for (k = 0; k < part_n; k++)
                        {
                            /* two addresses are others, and nothing else */
                            CHECK_INT(at[1][k], at[0][k]);
                            for (sent = 0, i = at[0][k]; i < at[0][k + 1]; i++)
                                if (first_dw[i] != cur->stream[n + i])
                                {
                                    sent++;
                                    CHECK(R2Cs_Swap32(first_dw[i]) >= TEX_GPU && R2Cs_Swap32(cur->stream[n + i]) >= TEX_GPU
                                          && R2Cs_Swap32(first_dw[i]) < TEX_GPU + TEX_SIZE);
                                }
                            CHECK(sent <= 2);
                        }
                    Frame();
                }
            }
            T->GLLoadIdentity(X);
            Hints(GL_DONT_CARE, GL_DONT_CARE);
            if (vp)
                Both(G_VP, 0);
        }
}

/* --- what ends it ---------------------------------------------------------------------------------------------- */

/* Things a program does between two parts, on and off again. (Those that
 * come first can stay on while others come and go) */
enum { E_MATRIX, E_TEXTURE, E_UNIT0, E_UNIT1, E_GREEN, E_COORD, E_NORMAL, E_LIGHT, E_FLAT, E_CULL, E_PLANE, E_LOGICOP,
       E_VP, E_CARRAY, E_NARRAY, E_TARRAY, E_HINTS, E_OFFSET, E_OTHER, E_MEMORY, NSTAY, E_AGAIN = NSTAY,
       E_WRITEV, E_WRITEE = E_WRITEV + NWR, E_LIST = E_WRITEE + NWR, E_LOCK, E_LOCKED, E_BEGIN, E_MEMLIST, E_ARRAYS,
       E_MULTI, E_RANGE, E_BYTES, E_LONGS, E_SHORTS, E_REPLAY, E_CLEAR, E_FRAME, E_WRAP, E_FILL, E_LOST, E_SHRINK, E_FLOOD,
       E_TEXNEW, E_TEXSUB, E_SECOND, E_WIDE, E_STREAM, E_LOCAL, E_LINES, E_STIPPLE, E_SELECTED, E_FB, E_NOTHING, E_LOOP, E_REFUSED, E_BADPROG,
       E_INTER, E_DELETE, E_INBEGIN, E_DYNHINT, NEV };

static struct Vert second[1200];                /* other vertices (E_OTHER, and those a unit has when it comes on) */
static float dyn[1200 * 3];                     /* the arrays E_UNIT1 and E_LIGHT switch on: a buffer that is not static */
static GLuint vb2, dynb, ib2, streamb;
static struct Vert stream_v[1200];
static UWORD list2[8000];
static ULONG ev_on[NEV];
static ULONG ev_seed;

#define OTHERTEX    43

static void TexOf(ULONG name, ULONG seed)
{
    ULONG m[64], i;

    for (i = 0; i < 64; i++)
        m[i] = R2Cs_Swap32((((i + seed) * 0x35UL) << 24) | (((i * seed) * 0x51UL & 0xff) << 16) | ((255 - i * 3) << 8) | 0xffUL);
    T->GLBindTexture(X, GL_TEXTURE_2D, name);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, m);
}

static void Client(ULONG k, ULONG on)
{
    static const GLenum cs[3] = { GL_VERTEX_ARRAY, GL_COLOR_ARRAY, GL_NORMAL_ARRAY };
    ULONG w;

    arr[k].on = on;
    for (w = 0; w < 2; w++)
    {
        Enter(w ? RIGHT : TESTED);
        if (k >= T0_)
            T->GLClientActiveTextureARB(X, GL_TEXTURE0_ARB + k - T0_);
        if (on)
            T->GLEnableClientState(X, k < T0_ ? cs[k] : GL_TEXTURE_COORD_ARRAY);
        else
            T->GLDisableClientState(X, k < T0_ ? cs[k] : GL_TEXTURE_COORD_ARRAY);
        T->GLClientActiveTextureARB(X, GL_TEXTURE0_ARB);
    }
    Enter(TESTED);
}

/* the arrays that are on and not read lie in a buffer of the program's that is
 * written each time before they are */
static void DynFill(void)
{
    ULONG i;

    for (i = 0; i < 1200 * 3; i++)
        dyn[i] = (float) ((i * 7 + ev_seed * 31) % 64) / 16.0f - ((i % 3 == 0) ? 2.0f : 0.0f);
    T->GLBindBuffer(X, GL_ARRAY_BUFFER, dynb);
    T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, sizeof(dyn), dyn);
}

static void DynArray(ULONG k)
{
    arr[k].type = GL_FLOAT;
    arr[k].size = (k == NA_) ? 3 : 2;
    arr[k].stride = 12;
    arr[k].buf = dynb;
    arr[k].off = 0;
    arr[k].copy = (const UBYTE *) dyn;
    PointAt(k, 0);
    Client(k, 1);
}

static ULONG bare_stage;            /* the arrays nobody reads are off, not in a buffer that is written */

/* are all the arrays that are on in static buffers? (rglvbo.c Set asks this of
 * those that are not read, too) */
static ULONG AllStatic(void)
{
    ULONG i;

    for (i = 0; i < NARR; i++)
        if (arr[i].on && (arr[i].buf == 0 || arr[i].buf == dynb || arr[i].buf == streamb))
            return 0;
    return 1;
}

/* the mesh of the parts and all that the events need */
static void Stage(ULONG l, ULONG w, ULONG h, ULONG mode)
{
    ULONG i, r;

    memset(ev_on, 0, sizeof(ev_on));
    now_green = 0.7f;
    own_more = 0.0f;
    now_nx = 0.0f;
    now_st[0] = now_st[1] = 0.3f;
    now_st[2] = now_st[3] = 0.6f;
    in_fb = 0;
    Fresh();
    Grid(w, h, 77 + ev_seed);
    CHECK(grid_v <= 1200 && grid_i <= 8000);
    memcpy(second, mesh, sizeof(second));
    Grid(w, h, 1 + ev_seed);
    Layout(l);
    Load(GL_STATIC_DRAW);
    vb2 = NewBuf(GL_ARRAY_BUFFER, second, sizeof(second), GL_STATIC_DRAW);
    for (i = 0; i < grid_i; i++)
        list2[i] = list[(i + 90) % grid_i];
    ib2 = NewBuf(GL_ELEMENT_ARRAY_BUFFER, list2, grid_i * 2, GL_STATIC_DRAW);
    dynb = NewBuf(GL_ARRAY_BUFFER, dyn, sizeof(dyn), GL_DYNAMIC_DRAW);
    streamb = NewBuf(GL_ARRAY_BUFFER, second, sizeof(second), GL_STREAM_DRAW);
    DynFill();
    if (!arr[NA_].on)
        DynArray(NA_);
    if (!arr[T0_].on)
        DynArray(T0_);
    if (!arr[T1_].on)
        DynArray(T1_);
    for (i = 0; i < NARR && bare_stage; i++)
        if (arr[i].buf == dynb)
            Client(i, 0);           /* (its pointer stays, for the events) */
    for (r = 0; r < 2; r++)
    {
        Enter(r ? RIGHT : TESTED);
        TexOf(OTHERTEX, 5);
        T->GLBindTexture(X, GL_TEXTURE_2D, MARKTEX);
        T->GLNewList(X, 4, GL_COMPILE);
        T->GLBegin(X, GL_TRIANGLES);
        for (i = 0; i < 90; i++)
            T->GLVertex4f(X, (float) ((i * 17) % 60), (float) ((i * 23) % 60), 0.0f, 1.0f);
        T->GLEnd(X);
        T->GLEndList(X);
    }
    Enter(TESTED);
    Point(0);
    Cut(8, mode);
}

static void EvState(ULONG u, ULONG cap)
{
    ULONG on;

    on = !Core_IsEnabled(&core, cap);
    if (cap == GL_TEXTURE_2D)
        on = !core.tex_enabled[u];
    State(u, cap, on);
    Enter(RIGHT);
    State(u, cap, on);
    if (cap == GL_LIGHTING)
        State(0, GL_LIGHT0, 1);
    Enter(TESTED);
    if (cap == GL_LIGHTING)
        State(0, GL_LIGHT0, 1);
}

/* What lies on the ground in GLBench's Valley: n draws from a GL_STREAM_DRAW
 * buffer, all of it new each time, with a list that never changes; then the
 * arrays are where they were. The bytes sent */
static ULONG Streamed(ULONG n, const char *name)
{
    struct Array keep[NARR];
    struct Draw d;
    ULONG i, sent;

    ev_seed++;
    for (i = 0; i < 1200; i++)
    {
        stream_v[i] = second[i];
        stream_v[i].p[0] += (float) ((i * 3 + ev_seed) % 11);
        stream_v[i].c[2] ^= (GLubyte) (ev_seed * 37);
        stream_v[i].n[1] = (float) ((i + ev_seed) % 5) / 5.0f;
        stream_v[i].s0[0] += (float) (ev_seed % 7);
    }
    T->GLBindBuffer(X, GL_ARRAY_BUFFER, streamb);
    T->GLBufferData(X, GL_ARRAY_BUFFER, sizeof(stream_v), stream_v, GL_STREAM_DRAW);
    memcpy(keep, arr, sizeof(arr));
    for (i = 0; i < NARR; i++)
        if (arr[i].on && arr[i].buf != dynb && arr[i].copy != NULL)
        {
            arr[i].buf = streamb;
            arr[i].copy = (const UBYTE *) stream_v + arr[i].off;
            PointAt(i, 0);
        }
    for (i = sent = 0; i < n; i++)
    {
        d = part[(ev_seed + i) % part_n];
        d.right = list2 + PartOff((ev_seed + i) % part_n) / 2;
        sent += Shot(&d, HOW_ELEMENTS, ib2, PartOff((ev_seed + i) % part_n), name);
        CHECK(!HELD);
    }
    memcpy(arr, keep, sizeof(arr));
    for (i = 0; i < NARR; i++)
        if (arr[i].on)
            PointAt(i, 0);
    return sent;
}

/* Event e, the first time; the second time it is taken back. 0: not with this
 * layout */
/* the vertex program's light */
static void Lights(ULONG seed)
{
    float v[4];

    v[0] = (float) (seed % 5) * 0.2f - 0.4f;
    v[1] = 0.4f;
    v[2] = 0.8f;
    v[3] = 0.0f;
    VProg_Local(&lit_prog, 0, v);
    v[0] = 0.9f;
    v[1] = (float) (seed % 7 + 3) * 0.1f;
    v[2] = 0.5f;
    v[3] = 1.0f;
    VProg_Local(&lit_prog, 1, v);
}

static ULONG Event(ULONG e, const char *name)
{
    static ULONG wide[60];
    static UBYTE narrow[60];
    static UWORD few[6];
    static struct Vert mem[1200];
    struct Draw d;
    ULONG on, r, i, n;
    GLuint b;
    const GLvoid *p;

    on = ev_on[e] ^= 1;
    ev_seed++;
    d = part[ev_seed % part_n];
    if (e < E_LINES && e >= NSTAY)
        ev_on[e] = on = 0;                      /* (once each time) */
    if (e == E_MATRIX || e == E_TEXTURE)
    {
        for (r = 0; r < 2; r++)
        {
            Enter(r ? RIGHT : TESTED);
            if (e == E_MATRIX)
                T->GLTranslatef(X, on ? 3.0f : -3.0f, on ? -2.0f : 2.0f, 0.0f);
            else
                T->GLBindTexture(X, GL_TEXTURE_2D, on ? OTHERTEX : MARKTEX);
        }
        Enter(TESTED);
    }
    else if (e == E_UNIT0 || e == E_UNIT1 || e == E_LIGHT)
    {
        /* (an array nobody has read since it was written is read now) */
        DynFill();
        EvState(e == E_UNIT1, e == E_LIGHT ? GL_LIGHTING : GL_TEXTURE_2D);
    }
    else if (e == E_GREEN)
    {
        now_green = on ? 0.2f : 0.7f;
        own_more = on ? 0.07f : 0.0f;
    }
    else if (e == E_COORD)
        now_st[(ev_seed >> 1) & 3] = on ? 0.8f : 0.3f;
    else if (e == E_NORMAL)
        now_nx = on ? 1.5f : 0.0f;
    else if (e == E_FLAT || e == E_CULL || e == E_PLANE || e == E_LOGICOP)
        Both(e == E_FLAT ? G_FLAT : e == E_CULL ? G_CULL : e == E_PLANE ? G_PLANE : G_LOGICOP, on);
    else if (e == E_VP)
    {
        Both(G_VP, on);
    }
    else if (e == E_LOCAL)
        Lights(ev_seed);
    else if (e == E_CARRAY || e == E_NARRAY || e == E_TARRAY)
    {
        i = e == E_CARRAY ? CA_ : e == E_NARRAY ? NA_ : T0_ + (ev_seed >> 2 & 1);
        if (arr[i].copy == NULL)
        {
            ev_on[e] ^= 1;
            return 0;
        }
        Client(i, !arr[i].on);
    }
    else if (e == E_HINTS)
        Hints(on ? GL_NICEST : GL_DONT_CARE, on ? GL_NICEST : GL_DONT_CARE);
    else if (e == E_OFFSET)
    {
        /* (the list's highest vertex is one less then: the last one is read past the mesh) */
        arr[VA_].off += on ? sizeof(struct Vert) : 0 - sizeof(struct Vert);
        arr[VA_].copy += on ? (LONG) sizeof(struct Vert) : -(LONG) sizeof(struct Vert);
        PointAt(VA_, 0);
    }
    else if (e == E_OTHER || e == E_MEMORY)
    {
        /* one array from another buffer, or from memory */
        i = (e == E_MEMORY) ? VA_ : (arr[CA_].copy != NULL) ? CA_ : (arr[NA_].buf == vb || arr[NA_].buf == vb2) ? NA_ : T0_;
        if (e == E_OTHER && arr[i].buf == dynb)
        {
            ev_on[e] ^= 1;
            return 0;
        }
        n = arr[i].off;
        memcpy(mem, mesh, sizeof(mem));
        arr[i].buf = on ? (e == E_OTHER ? vb2 : 0) : vb;
        arr[i].copy = (const UBYTE *) (on ? (e == E_OTHER ? second : mem) : mesh) + n;
        PointAt(i, 0);
    }
    else if (e == E_AGAIN)
        Point(0);
    else if (e >= E_WRITEV && e < E_WRITEV + NWR)
    {
        if (e - E_WRITEV != WR_MAPRO)
            for (i = 0; i < grid_v; i++)
            {
                mesh[i].p[0] += (float) ((i * 5 + ev_seed) % 7) - 3.0f;
                mesh[i].c[1] ^= 0x55;
                mesh[i].n[0] = -mesh[i].n[0];
                mesh[i].s0[0] += 0.7f;
            }
        if (ev_on[E_MEMORY])
        {
            memcpy(mem, mesh, sizeof(mem));     /* the program's own array, too: it says so */
            if (ev_on[E_HINTS])
            {
                Hints(GL_FASTEST, GL_FASTEST);
                Hints(GL_NICEST, GL_NICEST);
            }
        }
        b = vb;
        Write_(e - E_WRITEV, GL_ARRAY_BUFFER, &vb, mesh, grid_v * sizeof(struct Vert));
        LetGo(GL_ARRAY_BUFFER);
        if (e - E_WRITEV == WR_DELETE)
            for (i = 0; i < NARR; i++)
                if (arr[i].buf == b)
                {
                    arr[i].buf = vb;
                    if (arr[i].copy != NULL)
                        PointAt(i, 0);
                }
    }
    else if (e >= E_WRITEE && e < E_WRITEE + NWR)
    {
        if (e - E_WRITEE != WR_MAPRO)
            for (i = 0; i + 1 < grid_i; i++)
                list[i] = (UWORD) ((list[i] + 1 + ev_seed % 3) % (grid_v - 1));
        Write_(e - E_WRITEE, GL_ELEMENT_ARRAY_BUFFER, &ib, list, grid_i * 2);
        LetGo(GL_ELEMENT_ARRAY_BUFFER);
    }
    else if (e == E_LIST)
    {
        /* the same place in another element buffer */
        d.right = list2 + PartOff(1) / 2;
        d.count = part[1].count;
        for (i = 0; i < 2; i++)
            (void) Shot(&d, HOW_ELEMENTS, ib2, PartOff(1), name);
    }
    else if (e == E_LOCK || e == E_LOCKED)
    {
        T->GLLockArrays(X, 0, (GLsizei) grid_v);
        CHECK(!HELD);
        for (i = 0; i < 2 && e == E_LOCKED; i++)
        {
            Current();
            Wipe();
            Issue(&part[i * 2], HOW_ELEMENTS, ib, PartOff(i * 2));
            CHECK(!HELD);
            (void) Same(&part[i * 2], name);
        }
        T->GLUnlockArrays(X);
    }
    else if (e == E_BEGIN)
        (void) Shot(&d, HOW_ELEMENT, 0, 0, name);
    else if (e == E_MEMLIST)
        (void) Shot(&d, HOW_ELEMENTS, 0, 0, name);
    else if (e == E_ARRAYS || e == E_MULTI)
    {
        d.type = 0;
        d.first = 7;
        d.count = (grid_v - 8) / 12 * 12;
        (void) Shot(&d, e == E_ARRAYS ? HOW_ARRAYS : HOW_MULTI, 0, 0, name);
        d.count = 9;                            /* (too few for the lock's way) */
        d.first = 40;
        i = lit_least;
        lit_least = 0;
        (void) Shot(&d, HOW_ARRAYS, 0, 0, name);
        lit_least = i;
    }
    else if (e == E_RANGE)
    {
        range_lo = 0;
        range_hi = grid_v - 1;
        (void) Shot(&d, HOW_RANGE, ib, (ULONG) ((const UBYTE *) d.right - (const UBYTE *) list), name);
    }
    else if (e == E_BYTES || e == E_LONGS || e == E_SHORTS)
    {
        i = lit_least;
        lit_least = 0;
        for (n = 0; n < 60; n++)
        {
            wide[n] = (n * 13 + ev_seed) % (grid_v - 1);
            narrow[n] = (UBYTE) wide[n];
        }
        for (n = 0; n < 6; n++)
            few[n] = (UWORD) ((n * 37 + ev_seed) % (grid_v - 1));
        d.type = e == E_BYTES ? GL_UNSIGNED_BYTE : e == E_LONGS ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
        d.count = e == E_SHORTS ? 6 : 60;
        d.right = p = e == E_BYTES ? (const void *) narrow : e == E_LONGS ? (const void *) wide : (const void *) few;
        b = NewBuf(GL_ELEMENT_ARRAY_BUFFER, p, e == E_BYTES ? 60 : e == E_LONGS ? 240 : 12, GL_STATIC_DRAW);
        for (n = 0; n < 3; n++)
            (void) Shot(&d, HOW_ELEMENTS, b, 0, name);
        T->GLDeleteBuffers(X, 1, &b);
        lit_least = i;
    }
    else if (e == E_REPLAY)
        T->GLCallList(X, 4);
    else if (e == E_CLEAR)
        T->GLClear(X, GL_COLOR_BUFFER_BIT);
    else if (e == E_FRAME)
    {
        Frame();
        CHECK(!HELD);
    }
    else if (e == E_WRAP || e == E_FILL)
    {
        /* the stream from its start: what lay there is written over */
        if (e == E_WRAP)
            core.stream_pos = core.stream_size - 32;
        for (i = 0; i < (e == E_WRAP ? 2UL : 40UL); i++)
            T->GLCallList(X, 4);
        Core_Clear(&core, GL_COLOR_BUFFER_BIT);
    }
    else if (e == E_LOST)
    {
        Render();
        Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
        CHECK(!HELD);
        for (i = 0; i < core.ucache_region / 4; i++)
            cur->vram[(core.heap.gpu + core.ucache_off) / 4 + i] = 0x7f7f7f7fUL;
        /* (the textures: their owner sends them again) */
    }
    else if (e == E_SHRINK)
    {
        Render();
        Core_GpuIdle(&core);
        (void) Core_UCacheShrink(&core);
    }
    else if (e == E_FLOOD)
    {
        /* so many other blocks that this one's lists are gone, a frame on */
        for (i = 0; i < 24; i++)
        {
            d.type = 0;
            d.first = i;
            d.count = (grid_v - 30) / 12 * 12;
            Issue(&d, HOW_ARRAYS, 0, 0);
            if (i == 12)
                Frame();
        }
        Frame();
        Point(0);
    }
    else if (e == E_TEXNEW || e == E_TEXSUB)
    {
        for (r = 0; r < 2; r++)
        {
            Enter(r ? RIGHT : TESTED);
            if (e == E_TEXNEW)
                TexOf(MARKTEX, ev_seed);
            else
            {
                T->GLBindTexture(X, GL_TEXTURE_2D, MARKTEX);
                Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 1, 1, 5, 6, GL_RGBA, GL_UNSIGNED_BYTE, dyn + ev_seed % 7);
            }
            if (ev_on[E_TEXTURE])
                T->GLBindTexture(X, GL_TEXTURE_2D, OTHERTEX);
        }
        Enter(TESTED);
    }
    else if (e == E_SECOND)
    {
        /* another context of the task's, with buffers: its own state */
        if (!world[SECOND].alive)
        {
            Create(SECOND, &tab_ours, (struct Task *) (void *) &task_ours);
            (void) NewBuf(GL_ELEMENT_ARRAY_BUFFER, list2, grid_i * 2, GL_STATIC_DRAW);
            (void) NewBuf(GL_ARRAY_BUFFER, second, sizeof(second), GL_STATIC_DRAW);
            T->GLEnableClientState(X, GL_VERTEX_ARRAY);
        }
        Enter(SECOND);
        for (i = 0; i < 12; i++)
        {
            if ((i & 3) == 0)
                T->GLVertexPointer(X, 3, GL_FLOAT, sizeof(struct Vert), NULL);
            T->GLDrawElements(X, GL_TRIANGLES, (GLsizei) part[i & 3].count, GL_UNSIGNED_SHORT,
                              (const GLvoid *) (size_t) PartOff(i & 3));
        }
        CHECK(HELD || (cur->rgl.tab_hooks & 32) != 0);  /* (one table for both contexts) */
        Render();
        Frame();
        Enter(TESTED);
    }
    else if (e == E_WIDE)
    {
        for (r = 0; r < 2; r++)
        {
            Enter(r ? RIGHT : TESTED);
            T->GLActiveTextureARB(X, GL_TEXTURE0_ARB + 2);
            T->GLBindTexture(X, GL_TEXTURE_2D, OTHERTEX);
            T->MGLSetState(X, GL_TEXTURE_2D, 1);
            T->GLActiveTextureARB(X, GL_TEXTURE0_ARB);
        }
        Enter(TESTED);
        for (i = 0; i < 2; i++)
            (void) Shot(&part[i], HOW_ELEMENTS, ib, PartOff(i), name);
        for (r = 0; r < 2; r++)
        {
            Enter(r ? RIGHT : TESTED);
            T->GLActiveTextureARB(X, GL_TEXTURE0_ARB + 2);
            T->MGLSetState(X, GL_TEXTURE_2D, 0);
            T->GLActiveTextureARB(X, GL_TEXTURE0_ARB);
        }
        Enter(TESTED);
    }
    else if (e == E_STREAM)
        (void) Streamed(1 + ev_seed % 3, name);
    else if (e == E_LINES)
        Both(G_LINES, on);
    else if (e == E_STIPPLE)
    {
        unlisted = 1;
        Both(G_STIPPLE, on);
    }
    else if (e == E_SELECTED)
        Both(G_SELECTED, on);
    else if (e == E_FB)
        Both(G_FB, on);
    else if (e == E_NOTHING)
    {
        /* an empty scissor box (glClear touches nothing, either) */
        for (r = 0; r < 2; r++)
        {
            Enter(r ? RIGHT : TESTED);
            T->GLScissor(X, 5, 5, on ? 0 : 60, on ? 0 : 60);
            T->MGLSetState(X, GL_SCISSOR_TEST, (GLboolean) on);
        }
        Enter(TESTED);
    }
    else if (e == E_LOOP)
    {
        for (i = 0; i < part_n; i++)
            part[i].mode = on ? GL_LINE_LOOP : GL_TRIANGLES;
    }
    else if (e == E_REFUSED)
    {
        /* what GL refuses, and what draws nothing */
        Render();
        n = (ULONG) (cur->cs.ptr - cur->stream);
        T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
        T->GLDrawElements(X, 77, (GLsizei) d.count, GL_UNSIGNED_SHORT, NULL);
        CHECK_HEX(Core_GetError(&core), GL_INVALID_ENUM);
        T->GLDrawElements(X, GL_TRIANGLES, -4, GL_UNSIGNED_SHORT, NULL);
        CHECK_HEX(Core_GetError(&core), GL_INVALID_VALUE);
        T->GLDrawElements(X, GL_TRIANGLES, (GLsizei) d.count, GL_FLOAT, NULL);
        CHECK_HEX(Core_GetError(&core), GL_INVALID_ENUM);
        i = cur->rgl.vbo->eb->size;
        r = cur->rgl.vbo->eb->range_n;
        T->GLDrawElements(X, GL_TRIANGLES, 30, GL_UNSIGNED_SHORT, (const GLvoid *) (size_t) (i - 20));
        CHECK_HEX(Core_GetError(&core), GL_INVALID_OPERATION);
        T->GLDrawElements(X, GL_TRIANGLES, 30, GL_UNSIGNED_SHORT, (const GLvoid *) (size_t) (i + 20));
        CHECK_HEX(Core_GetError(&core), GL_INVALID_OPERATION);
        T->GLDrawElements(X, GL_TRIANGLES, (GLsizei) (i / 12 * 3), GL_UNSIGNED_INT, (const GLvoid *) (size_t) (i / 2));
        CHECK_HEX(Core_GetError(&core), GL_INVALID_OPERATION);
        CHECK_INT(cur->rgl.vbo->eb->range_n, r);                /* (nobody has read them) */
        T->GLDrawElements(X, GL_TRIANGLES, 0, GL_UNSIGNED_SHORT, NULL);
        T->GLDrawElements(X, GL_TRIANGLES, 2, GL_UNSIGNED_SHORT, NULL);
        CHECK_HEX(Core_GetError(&core), GL_NO_ERROR);
        if (!ev_on[E_VP] && (cur->rgl.tab_hooks & 32) == 0)     /* (those send their state first) */
            CHECK_INT(cur->cs.ptr - cur->stream, n);
        cur->rgl.err_where = NULL;
    }
    else if (e == E_BADPROG)
    {
        /* a program that is on and not there */
        if (ev_on[E_VP])
            return 0;
        Render();
        VProg_Bind(&core, NULL);
        VProg_Enable(&core, 1);
        Rgltab_Arm(&core);
        Rgltab_TableReset(&cur->rgl);
        T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
        cur->rgl.err_where = NULL;
        T->GLDrawElements(X, GL_TRIANGLES, (GLsizei) part[1].count, GL_UNSIGNED_SHORT, (const GLvoid *) (size_t) PartOff(1));
        CHECK_HEX(Core_GetError(&core), GL_INVALID_OPERATION);
        CHECK(cur->rgl.err_where != NULL || (cur->rgl.tab_hooks & 32) != 0);     /* (X31 keeps no words) */
        VProg_Enable(&core, 0);
        Rgltab_Arm(&core);
        Rgltab_TableReset(&cur->rgl);
    }
    else if (e == E_INTER)
    {
        struct Array keep[NARR];

        /* (position and colour from the second buffer, the others off) */
        memcpy(keep, arr, sizeof(arr));
        T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb2);
        T->GLInterleavedArrays(X, GL_V3F, sizeof(struct Vert), NULL);
        Enter(RIGHT);
        T->GLInterleavedArrays(X, GL_V3F, sizeof(struct Vert), second);
        Enter(TESTED);
        memset(arr, 0, sizeof(arr));
        for (i = 0; i < 2; i++)
        {
            Current();
            Wipe();
            Issue(&part[i], HOW_ELEMENTS, ib, PartOff(i));
            Render();
            Keep(pic[0]);
            Right(&part[i]);
            CHECK_INT(memcmp(pic[0], pic[1], sizeof(pic[0])), 0);
        }
        memcpy(arr, keep, sizeof(arr));
        for (i = 0; i < NARR; i++)
            if (arr[i].copy != NULL)
            {
                PointAt(i, 0);
                Client(i, arr[i].on);
            }
    }
    else if (e == E_DELETE)
    {
        /* a buffer that no array has any more goes: the counts of the draws
         * before it are not its own any longer */
        b = NewBuf(GL_ARRAY_BUFFER, second, sizeof(second), GL_STATIC_DRAW);
        d.right = list;
        n = arr[VA_].buf;
        p = arr[VA_].copy;
        i = arr[VA_].off;
        arr[VA_].buf = b;
        arr[VA_].off = 0;
        arr[VA_].copy = (const UBYTE *) second;
        PointAt(VA_, 0);
        for (r = 0; r < 3; r++)
            (void) Shot(&part[r], HOW_ELEMENTS, ib, PartOff(r), name);
        arr[VA_].buf = (GLuint) n;
        arr[VA_].copy = (const UBYTE *) p;
        arr[VA_].off = i;
        PointAt(VA_, 0);
        T->GLDeleteBuffers(X, 1, &b);
        b = NewBuf(GL_ELEMENT_ARRAY_BUFFER, list2, grid_i * 2, GL_STATIC_DRAW);
        T->GLDeleteBuffers(X, 1, &b);
    }
    else if (e == E_INBEGIN)
    {
        T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
        T->GLBegin(X, GL_TRIANGLES);
        T->GLDrawElements(X, GL_TRIANGLES, (GLsizei) part[2].count, GL_UNSIGNED_SHORT, (const GLvoid *) (size_t) PartOff(2));
        T->GLEnd(X);
        CHECK_HEX(Core_GetError(&core), GL_INVALID_OPERATION);
    }
    else if (e == E_DYNHINT)
        T->GLHint(X, GL_RGL_DYNAMIC_ARRAYS_HINT, on ? GL_NICEST : GL_DONT_CARE);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    return 1;
}

/* Parts, one of these, parts, the same back, parts: in the first frame, and when
 * all of it lies on the card. (Each with one layout; "ends 0 0": with all) */
static void test_ends(void)
{
    ULONG l, e, turn, i, frame, way;
    char name[80];

    same_place = 0;
    again = 0;
    for (way = 0; way < 3; way++)       /* (1: without the arrays nobody reads; 2: and a colour for each part) */
    for (l = 0; l < NLAY; l++)
        for (e = 0; e < NEV; e++)
        {
            if (!thorough && (e * 3 + l + way) % NLAY != 0)
                continue;
            bare_stage = way != 0;
            own_colours = way == 2;
            snprintf(name, sizeof(name), "ends-%lu", (unsigned long) e);
            if (e == E_LOCAL && HasColour(l) && !HasNormal(l))
                continue;
            blend_probe = (e == E_SELECTED) ? "8" : NULL;
            lit_least = 0;
            Stage(l, 20, 16, GL_TRIANGLES);
            if (e == E_FLOOD || (l & 1) != 0)
                Core_UCacheFix(&core, 262144);
            if (e == E_LOCAL)
                (void) Event(E_VP, name);
            for (frame = 0; frame < 3; frame++)
            {
                Point(0);
                for (i = 0; i < part_n * (frame == 0) * 2; i++)
                    (void) PShot(i % part_n, name);
                for (turn = 0; turn < 4; turn++)
                {
                    for (i = 0; i < 3; i++)
                        (void) PShot((turn * 3 + i) % part_n, name);
                    if (!Event(e, name))
                        break;
                    for (i = 0; i < 2; i++)
                    {
                        (void) PShot((turn * 3 + 2 - i) % part_n, name);
                        /* what the vertices do not have in them does not end it. (Under a
                         * program a mesh is held or nothing: not one with a colour for each
                         * part, and one whose parts were known on their own is so again
                         * from the first of them on. Nor one that is sent each time, for
                         * array.c has no key for it, nor one with a q: never held) */
                        if (frame == 2 && l < L_Q0 && (way != 2 || l < L_KEYED || HasColour(l))
                            && (e == E_MATRIX || e == E_TEXTURE || e == E_FLAT || e == E_CULL
                                           || ((e == E_VP || e == E_LOCAL) && HasProgram(l)
                                               && (way == 0 || (way == 1 && (e == E_LOCAL || turn != 0))))
                                           || e == E_CLEAR || e == E_LIST || e == E_RANGE || e == E_HINTS))
                            CHECK(short_way);
                    }
                }
                if (turn < 4)
                    break;
                Frame();
            }
            unlisted = 0;
        }
    CHECK(again > 20);
    bare_stage = own_colours = 0;
    same_place = 1;
    blend_probe = NULL;
    lit_least = 200;
}

/* --- which meshes, how often ------------------------------------------------------------------------------------- */

static ULONG p_sent, p_held, p_quick;

/* the pointers, n of the parts */
static void Pass(ULONG from, ULONG n, const char *name)
{
    ULONG k;

    p_sent = p_held = p_quick = 0;
    Point(0);
    for (k = from; k < from + n; k++)
    {
        p_sent += PShot(k % part_n, name);
        p_held += HELD;
        p_quick += short_way;
    }
}

/* the arrays from the first mesh or the second one, n vertices on */
static void Whose(ULONG other, ULONG n)
{
    static ULONG base[NARR];
    static ULONG had;
    ULONG i;

    for (i = 0; i < NARR; i++)
        if (arr[i].on)
        {
            arr[i].off -= had * sizeof(struct Vert);
            base[i] = arr[i].off;
            arr[i].buf = other ? vb2 : vb;
            arr[i].off = base[i] + n * sizeof(struct Vert);
            arr[i].copy = (const UBYTE *) (other ? second : mesh) + arr[i].off;
        }
    had = n;
}

/* the vertices that n parts have together */
static ULONG Together(ULONG from, ULONG n)
{
    ULONG k, i, v, lo, hi;

    lo = 0xffffffffUL;
    hi = 0;
    for (k = from; k < from + n; k++)
        for (i = 0; i < part[k].count; i++)
        {
            v = ((const UWORD *) part[k].right)[i];
            lo = (v < lo) ? v : lo;
            hi = (v > hi) ? v : hi;
        }
    return hi - lo + 1;
}

static ULONG VertexBytes(void) { return (4 + core.x_vdw + (core.lk_units & 1) * 2 + (core.lk_units & 2)) * 4; }

/* the card's buffer has no room left: more of it; lost: and what is on the
 * card is not there any more */
static ULONG needs, need_least, need_lost;
static LONG Need(struct R2Cs *cs, ULONG ndw)
{
    needs++;
    if (ndw < need_least)
        need_least = ndw;
    cs->end = cur->stream + STREAM_DW;
    if (need_lost)
        core.lk_valid = 0;              /* (Core_GpuIdle) */
    return R2_OK;
}

static void test_meshes(void)
{
    struct RglVbo *x;
    struct V31Buf *b;
    struct Draw d;
    ULONG l, i, j, k, n, sent, own, grown, quick;
    float green;

    lit_least = 0;
    for (l = 0; l < L_KEYED; l += thorough ? 1 : 2)
    {
        /* two in turn, three parts each, a list drawn under both */
        Stage(l, 16, 12, GL_TRIANGLES);
        for (i = 0; i < 5; i++)
        {
            for (sent = k = 0; k < 6; k++)
            {
                Whose(k & 1, 0);
                Pass(k / 2 * 3, 3, "meshes-two");
                sent += p_sent;
                if (i >= 3)
                    CHECK_INT(p_quick, 3);
            }
            if (i >= 3)
            {
                CHECK_INT(sent, 0);
                for (j = 0; j < VBO_GROUPS; j++)
                    CHECK_INT(cur->rgl.vbo->group[j].learn, 0); /* (its lists are not looked through again) */
            }
            Frame();
        }
        Whose(0, 0);
        /* no room in the stream for the block (it is on the card, but array.c asks):
         * the card is waited for after a while, not each time */
        Stage(l, 16, 12, GL_TRIANGLES);
        for (i = 0; i < 4; i++)
            Pass(0, 8, "meshes-full");
        CHECK_INT(p_quick, 7);
        for (n = i = 0; i < 24; i++)
        {
            Frame();
            core.stream_pos = (core.stream_size - grid_v * VertexBytes() * 2 / 3) & ~31UL;
            idles = 0;
            Pass(0, 2, "meshes-full");
            n += idles;
        }
        CHECK(n >= 1 && n <= 3);
        /* more than the table of groups holds: each one's vertices one further on.
         * Three pairs of lists for them, or four lists: then a mesh may get the
         * range of another one's two */
        for (j = 0; j < 2; j++)
        {
            Whose(0, 0);
            Stage(l, 18, 18, GL_TRIANGLES);
            Cut(12, GL_TRIANGLES);
            for (i = 0; i < 3; i++)
            {
                for (k = 0; k < 90; k++)
                {
                    Whose(k & 1, k);
                    Pass(k % 3 * (j ? 1 : 3), 2, "meshes-many");
                    if (HELD && j == 0)
                        CHECK_INT(cur->rgl.vbo->hold_n, Together(k % 3 * 3, 2));
                    if (i > 0 && j == 0)
                        CHECK_INT(p_quick, 1);
                }
                Frame();
            }
        }
        for (i = 0; i < 4; i++)
        {
            Whose(0, 0);
            Pass(0, 6, "meshes-many");
        }
        CHECK_INT(p_quick, 6);
        /* one part more in each frame: its block grows, and not each time */
        Stage(l, 18, 16, GL_TRIANGLES);
        Cut(12, GL_TRIANGLES);
        for (grown = i = 0; i < 16; i++)
        {
            Pass(0, (i < 12) ? i + 1 : 12, "meshes-grow");
            grown += p_sent > part[0].count * 2 * 12 + 100 * VertexBytes();
            Frame();
        }
        CHECK(grown <= 6);
        CHECK_INT(p_sent, 0);
        CHECK_INT(p_quick, 11);
        /* the part in front of the others is drawn later than they: their block takes it in */
        Stage(l, 18, 16, GL_TRIANGLES);
        for (i = 0; i < 3; i++)
            Pass(1, 7, "meshes-front");
        CHECK_INT(p_quick, 6);
        for (i = 0; i < 4; i++)
            Pass(0, 8, "meshes-front");
        CHECK_INT(p_quick, 7);
        /* a list that is drawn alone from now on: the short way for one draw again */
        Cut(12, GL_TRIANGLES);
        for (i = 0; i < 3; i++)
            Pass(0, 12, "meshes-alone");
        for (i = 0; i < 12; i++)
            Pass(3, 1, "meshes-alone");
        b = cur->rgl.vbo->eb;
        CHECK(b->recent->off == PartOff(3) && b->recent->count == part[3].count);
        Pass(0, 12, "meshes-alone");
        Pass(0, 12, "meshes-alone");
        Pass(0, 12, "meshes-alone");
        CHECK_INT(p_quick, 11);
        /* new lists while the vertices stay: the table of ranges grows, and is full once */
        Pass(0, 4, "meshes-lists");
        d = part[1];
        for (i = 0; i < ((l == 0) ? 1200UL : 60UL); i++)
        {
            d.count = 12 + i % 40 * 3;
            k = i / 40 * 12 + 6;
            d.right = list + k;
            (void) Shot(&d, HOW_ELEMENTS, ib, k * 2, "meshes-lists");
            CHECK(HELD);
        }
        Pass(0, 4, "meshes-lists");
        Pass(0, 4, "meshes-lists");
        Pass(0, 4, "meshes-lists");
        CHECK_INT(p_quick, 3);
        /* a current colour for each: a block for each, as without parts, nothing sent
         * again; the same one for all: one block again */
        Stage(l, 16, 12, GL_TRIANGLES);
        green = now_green;
        for (i = 0; i < 8; i++)
        {
            Point(0);
            for (sent = k = 0; k < 8; k++)
            {
                now_green = (float) (k + 1) * 0.1f;
                sent += PShot(k, "meshes-colours");
            }
            Frame();
            if (i >= 4 && !arr[CA_].on)
                CHECK(cur->rgl.vbo->apart != 0);    /* (it is not tried with each) */
            if (i >= 4 && !HasColour(l) && !core.vnorm)
                CHECK(sent <= 2 * (part[0].count * 2 + 100 * VertexBytes()));
        }
        now_green = green;
        for (i = 0; i < 6; i++)
            Pass(0, 8, "meshes-colours");
        CHECK_INT(p_quick, 7);
        CHECK_INT(cur->rgl.vbo->poor, 0);
        /* no array for a value that the vertices need: another one in the middle of
         * the parts, colour, normal, either unit's two coordinates */
        for (j = 0; j < 6; j++)
        {
            Layout(l);
            if (arr[(j == 0) ? CA_ : (j == 1) ? NA_ : T0_ + (j - 2) / 2].on)
                continue;
            Stage(l, 16, 12, GL_TRIANGLES);
            if (j != 0)
            {
                Client((j == 1) ? NA_ : T0_ + (j - 2) / 2, 0);  /* (Stage's, from a dynamic buffer) */
                if (j == 1)
                    Both(G_VP, 1);      /* (the simulator has no light, it runs light1.vp) */
                else
                    EvState((j >= 4) ? 1 : 0, GL_TEXTURE_2D);
            }
            for (i = 0; i < 6; i++)
            {
                Point(0);
                for (k = 0; k < 8; k++)
                {
                    if (k == 5 && j == 0)
                        now_green = (i & 1) ? 0.7f : 0.2f;
                    else if (k == 5 && j == 1)
                        now_nx = (i & 1) ? 0.0f : 1.5f;
                    else if (k == 5)
                        now_st[j - 2] = (i & 1) ? 0.3f : 0.8f;
                    (void) PShot(k, "meshes-current");
                }
                Frame();
            }
        }
        Stage(l, 16, 12, GL_TRIANGLES);
        if (HasColour(l))
        {
            for (i = 0; i < 3; i++)
                Pass(0, 8, "meshes-short");
            CHECK_INT(p_quick, 7);
            /* the colours from a buffer that has them for the first parts only */
            n = arr[CA_].buf;
            Frame();
            arr[CA_].buf = NewBuf(GL_ARRAY_BUFFER, mesh, Together(0, 4) * sizeof(struct Vert), GL_STATIC_DRAW);
            for (i = 0; i < 5; i++)
                Pass(0, 4, "meshes-short");
            CHECK_INT(p_quick, 3);
            arr[CA_].buf = n;
            for (i = 0; i < 5; i++)
                Pass(0, 8, "meshes-short");
            CHECK_INT(p_quick, 7);
        }
        /* half of it written in the middle: the mesh goes once a frame, not the lists */
        for (i = 0; i < 8; i++)
        {
            Pass(0, 4, "meshes-sub");
            sent = p_sent;
            for (k = 0; k < grid_v / 2; k++)
            {
                mesh[k].c[0] ^= 0x33;
                mesh[k].n[1] = -mesh[k].n[1];
                mesh[k].s0[1] += 0.3f;
                mesh[k].s1[1] += 0.3f;
                mesh[k].p[0] += (i & 1) ? 1.5f : -1.5f;
            }
            T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb);
            T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_v / 2 * sizeof(struct Vert)), mesh);
            CHECK(!HELD);
            for (k = 4; k < 8; k++)
                sent += PShot(k, "meshes-sub");
            CHECK_INT(cur->rgl.vbo->ab->st, 1);
            if (i >= 4)
                CHECK(sent <= grid_v * VertexBytes() + 3 * part[0].count * 2);
            Frame();
        }
        /* the Valley: parts, draws from the buffer that is new in each frame, parts */
        for (i = 0; i < 6; i++)
        {
            Pass(0, 5, "meshes-valley");
            sent = p_sent;
            quick = p_quick;
            for (k = 0; k < i % 4; k++)
            {
                CHECK(Streamed(1, "meshes-valley") != 0);
                Pass(5 + k, 2, "meshes-valley");
                sent += p_sent;
                quick += p_quick;
            }
            if (i >= 4)
            {
                CHECK_INT(sent, 0);
                CHECK_INT(quick, 4 + i % 4);
            }
            Frame();
        }
        /* lists in a dynamic buffer between the parts, others each time */
        for (i = 0; i < 6; i++)
        {
            Pass(0, 3, "meshes-list-dynamic");
            for (j = 0; j < grid_i; j++)
                list2[j] = list[(j + i * 30) % grid_i];
            if (i == 0)
                n = NewBuf(GL_ELEMENT_ARRAY_BUFFER, list2, grid_i * 2, GL_DYNAMIC_DRAW);
            else
            {
                T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, (GLuint) n);
                T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_i * 2), list2);
            }
            (void) PShot(3, "meshes-list-dynamic");
            for (k = 0; k < 2; k++)
            {
                d = part[k * 4];
                d.right = list2 + k * 60;
                (void) Shot(&d, HOW_ELEMENTS, (GLuint) n, k * 120, "meshes-list-dynamic");
                (void) PShot(4 + k, "meshes-list-dynamic");
            }
        }
        /* each part asks for its room, and draws nothing in an empty scissor */
        for (i = 0; i < 4; i++)
        {
            Frame();
            Pass(0, 4, "meshes-room");
        }
        b = cur->rgl.vbo->eb;
        for (n = i = 0; i < b->range_size; i++)
            if (b->range[i].stamp == b->writes && b->range[i].hold != 0 && b->range[i].off < PartOff(4)
                && b->range[i].off != 0)        /* (the first part goes by the core's key) */
            {
                k = core.uslot[b->range[i].slot & core.uslot_mask];
                CHECK(k != 0 && core.uq[k - 1].epoch == core.epoch && core.uq[k - 1].ref);  /* (stays for this frame) */
                n++;
            }
        CHECK_INT(n, 3);
        /* what a part has drawn with is not written over while the card may read it */
        for (k = 0; k < 2; k++)
            if (core.tex_enabled[k])
            {
                Frame();
                Core_GpuIdle(&core);
                Point(0);
                (void) PShot(0, "meshes-room");
                core.tex[core.bound[k]]->use_epoch = core.epoch - 1;
                (void) PShot(1, "meshes-room");
                CHECK(short_way && core.tex[core.bound[k]]->use_epoch == core.epoch);
            }
        /* one's block is another's now, in the same slot */
        for (i = 0; i < b->range_size; i++)
            if (b->range[i].stamp == b->writes && b->range[i].off == PartOff(2))
                core.uq[core.uslot[b->range[i].slot & core.uslot_mask] - 1].h2 ^= 1;
        Pass(0, 2, "meshes-room");
        (void) PShot(2, "meshes-room");
        CHECK(!short_way && HELD);
        (void) PShot(3, "meshes-room");
        CHECK(short_way);
        Point(0);
        cur->cs.need = Need;
        for (need_lost = 0; need_lost < 2; need_lost++)
            for (k = 0; k < 4; k++)
            {
                cur->cs.end = cur->cs.ptr + 8;
                needs = 0;
                need_least = 0xffffffffUL;
                core.lock_first = 0x123456L;
                T->GLDrawElements(X, part[k].mode, (GLsizei) part[k].count, part[k].type, (const GLvoid *) (size_t) PartOff(k));
                CHECK((core.lock_first == 0x123456L) == (k != 0 && !need_lost) || (k == 0 && need_lost));
                CHECK_INT(needs, 1);
                CHECK(need_least >= CORE_STATE_MAX);
            }
        cur->cs.need = NULL;
        CHECK(HELD);
        T->GLScissor(X, 5, 5, 0, 0);
        T->MGLSetState(X, GL_SCISSOR_TEST, GL_TRUE);
        for (n = core.stat_lock_draws, k = 0; k < 4; k++)
            T->GLDrawElements(X, part[k].mode, (GLsizei) part[k].count, part[k].type, (const GLvoid *) (size_t) PartOff(k));
        CHECK_INT(core.stat_lock_draws, n);
        T->MGLSetState(X, GL_SCISSOR_TEST, GL_FALSE);
        T->GLScissor(X, 0, 0, W_, H_);
        Pass(0, 4, "meshes-room");
        /* behind the first part the place and the count of the second, but bytes */
        d = part[1];
        d.type = GL_UNSIGNED_BYTE;
        for (i = 0; i < 4; i++)
        {
            Pass(0, 3, "meshes-list-type");
            Pass(0, 1, "meshes-list-type");
            CHECK(HELD);
            (void) Shot(&d, HOW_ELEMENTS, ib, PartOff(1), "meshes-list-type");
        }
        /* the lists in two buffers; one is mapped: refused, whatever is on the card */
        n = NewBuf(GL_ELEMENT_ARRAY_BUFFER, list, grid_i * 2, GL_STATIC_DRAW);
        for (i = 0; i < 4; i++)
        {
            Pass(0, 3, "meshes-list-mapped");
            for (k = 0; k < 3; k++)
                (void) Shot(&part[k], HOW_ELEMENTS, (GLuint) n, PartOff(k), "meshes-list-mapped");
        }
        T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, (GLuint) n);
        CHECK(T->GLMapBuffer(X, GL_ELEMENT_ARRAY_BUFFER, GL_READ_ONLY) != NULL);
        Pass(0, 3, "meshes-list-mapped");
        CHECK(HELD);
        T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, (GLuint) n);
        T->GLDrawElements(X, part[1].mode, (GLsizei) part[1].count, GL_UNSIGNED_SHORT, (const GLvoid *) (size_t) PartOff(1));
        CHECK_HEX(Core_GetError(&core), GL_INVALID_OPERATION);
        cur->rgl.err_where = NULL;
        CHECK(T->GLUnmapBuffer(X, GL_ELEMENT_ARRAY_BUFFER));
        /* the brake counts the parts, too: eight of each content are enough, two are not */
        Pass(0, 8, "meshes-brake");
        for (i = 0; i < 5; i++)
        {
            mesh[5].p[1] += 1.0f;
            Write_(WR_SAME, GL_ARRAY_BUFFER, &vb, mesh, grid_v * sizeof(struct Vert));
            CHECK_INT(cur->rgl.vbo->ab->hot, 0);
            Pass(0, 8, "meshes-brake");
        }
        CHECK_INT(p_held, 8);
        for (i = 0; i < 5; i++)
        {
            mesh[5].p[1] -= 1.0f;
            Write_(WR_SAME, GL_ARRAY_BUFFER, &vb, mesh, grid_v * sizeof(struct Vert));
            CHECK_INT(cur->rgl.vbo->ab->hot, i);
            Pass(0, 2, "meshes-brake");
        }
        CHECK_INT(p_held, 0);
        for (i = 0; i < 4; i++)
            Pass(0, 8, "meshes-brake");
        CHECK_INT(p_quick, 7);
        CHECK_INT(cur->rgl.vbo->ab->hot, 0);
        /* the same for the lists */
        for (i = 0; i < 6; i++)
        {
            list[7] ^= 1;
            Write_(WR_SAME, GL_ELEMENT_ARRAY_BUFFER, &ib, list, grid_i * 2);
            CHECK_INT(cur->rgl.vbo->eb->hot, 0);
            for (k = 0; k < 9; k++)
                if ((i & 1) == 0 || k == 0)
                    Pass(0, 3, "meshes-brake-lists");
                else
                {
                    /* (the first one drawn is not the first of the mesh) */
                    Point(0);
                    for (p_quick = j = 0; j < 3; j++)
                    {
                        (void) PShot((j + 2) % 3, "meshes-brake-lists");
                        p_quick += short_way;
                    }
                }
            CHECK_INT(p_quick, 2);
        }
        /* each list drawn alone, then new ones over them: the block has nothing of the old */
        Start(l, 16, 12, GL_STATIC_DRAW);
        Cut(8, GL_TRIANGLES);
        for (k = 0; k < 8; k++)
            Pass(k, 1, "meshes-lists-new");
        CHECK(cur->rgl.vbo->group == NULL);
        list[7] ^= 1;
        Write_(WR_SAME, GL_ELEMENT_ARRAY_BUFFER, &ib, list, grid_i * 2);
        for (i = 0; i < 3; i++)
            Pass(0, 3, "meshes-lists-new");
        CHECK_INT(cur->rgl.vbo->hold_n, Together(0, 3));
        CHECK_INT(p_quick, 2);
        /* three that are not at the mesh's start */
        Start(l, 16, 12, GL_STATIC_DRAW);
        Cut(8, GL_TRIANGLES);
        for (i = 0; i < 3; i++)
            Pass(4, 3, "meshes-lists-new");
        CHECK_INT(cur->rgl.vbo->hold_n, Together(4, 3));
        CHECK_INT(p_quick, 2);
        /* nor of a list of bytes with the arrays at the same place */
        Start(l, 16, 12, GL_STATIC_DRAW);
        Cut(8, GL_TRIANGLES);
        d = part[0];
        d.type = GL_UNSIGNED_BYTE;
        d.right = list;
        d.count = grid_i / 3 * 3;
        Point(0);
        (void) Shot(&d, HOW_ELEMENTS, ib, 0, "meshes-list-bytes");
        for (i = 0; i < 3; i++)
            Pass(0, 3, "meshes-list-bytes");
        CHECK_INT(cur->rgl.vbo->hold_n, Together(0, 3));
        CHECK_INT(p_quick, 2);
        /* no memory for the groups, for the ranges */
        for (i = 0; i < 4; i++)
        {
            Start(l, 16, 12, GL_STATIC_DRAW);
            Cut(8, GL_TRIANGLES);
            for (k = 0; k < 8 * (i & 1); k++)
                Pass(k, 1, "meshes-memory");    /* (each alone: the ranges are known) */
            alloc_fail = (LONG) (i / 2);
            Pass(0, 8, "meshes-memory");
            Pass(0, 8, "meshes-memory");
            alloc_fail = -1;
            CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
            x = cur->rgl.vbo;
            if (i == 1)
            {
                CHECK(x->group == NULL);
                CHECK_INT(p_held, 0);
            }
            for (k = 0; k < 4; k++)
                Pass(0, 8, "meshes-memory");
            CHECK_INT(p_quick, 7 + (x->draw != NULL));  /* (VboDraw: the first one) */
        }
        /* a cache that it does not stay in, two of eight parts are drawn: not much more
         * is sent than by each part alone (all of it each time: 2.3 times) */
        for (own = sent = k = 0; k < 2; k++)
        {
            Start(l, 16, 24, GL_STATIC_DRAW);
            Cut(8, GL_TRIANGLES);
            for (i = 0; i < 3; i++)
                Pass(0, 8, "meshes-cache");
            for (i = 0; i < 48; i++)
            {
                Point(0);
                for (j = 0; j < 2; j++)
                {
                    if (k == 0)
                        Point(0);
                    n = PShot(j, "meshes-cache");
                    own += (k == 0) ? n : 0;
                    sent += (k == 0) ? 0 : n;
                }
                Frame();
                Core_GpuIdle(&core);
                Core_UCacheFix(&core, (i & 1) ? 65536 : 131072);
            }
        }
        CHECK(sent <= own * 2);
        CHECK(own != 0);
    }
    /* a list so long that with the whole mesh it is too much for a lock: as the
     * second part (none is held then), as the fifth one */
    for (l = 1; l < 5; l += 3)
    {
        Fresh();
        Grid(120, 120, 2);
        Layout(L_LITTEX);
        Load(GL_STATIC_DRAW);
        Cut(12, GL_TRIANGLES);
        part[l].right = list;
        part[l].count = 60000;          /* 10200 vertices */
        part[6].count = 26000 / 12 * 12; /* ... and 11600 in that window */
        for (i = 0; i < ((l == 1) ? 28UL : 6UL); i++)     /* (VBO_NARROW) */
        {
            n = core.stat_lock_draws;
            Pass(0, 12, "meshes-long");
            CHECK_INT(core.stat_lock_draws - n, 12);
            Frame();
        }
        CHECK_INT(p_sent, 0);
        if (l == 4)
            CHECK(p_quick >= 3);
    }
    /* more than a quarter of the cache is not kept there (array.c UAlloc): the parts are */
    Fresh();
    Grid(55, 45, 2);
    Layout(L_LITTEX);
    Load(GL_STATIC_DRAW);
    Core_UCacheFix(&core, 262144);
    CHECK(grid_v * VertexBytes() > core.ucache_size / 4);
    Cut(8, GL_TRIANGLES);
    for (i = 0; i < 5; i++)
    {
        Pass(0, 8, "meshes-quarter");
        Frame();
    }
    CHECK_INT(p_sent, 0);
    /* one that is too much for a lock by itself: in pieces (arraysplit.c), not vertex by vertex */
    Fresh();
    Grid(120, 120, 2);
    n = grid_i;
    for (i = 0; i < 60000; i += 3)
    {
        k = i / 3 * 14000 / 20000;
        list[90000 + i] = (UWORD) k;
        list[90001 + i] = (UWORD) (k + 1);
        list[90002 + i] = (UWORD) (k + 120);
    }
    CHECK(n <= 90000);
    grid_i = 150000;
    Layout(L_LITTEX);
    Load(GL_STATIC_DRAW);
    grid_i = n;
    Cut(12, GL_TRIANGLES);
    part[3].right = list + 90000;
    part[3].count = 60000;
    for (i = 0; i < 5; i++)
    {
        n = core.stat_lock_draws;
        Pass(0, 12, "meshes-longest");
        CHECK(core.stat_lock_draws - n >= 12);
        Frame();
    }
    /* the program's own lock of as much, from memory: rglsplit.c's, buffers or not */
    T->GLBindBuffer(X, GL_ARRAY_BUFFER, 0);
    T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, 0);
    for (k = 0; k < NARR; k++)
        arr[k].buf = 0;
    Point(0);
    T->GLLockArrays(X, 0, (GLsizei) grid_v);
    n = core.stat_lock_draws;
    for (k = 0; k < 12; k++)
        T->GLDrawElements(X, part[k].mode, (GLsizei) part[k].count, part[k].type, part[k].right);
    CHECK(core.stat_lock_draws - n >= 12);
    T->GLUnlockArrays(X);
    /* a list that starts in the others' window, and with them it is too much for a
     * block (Sound asks), above them and below: on its own, the others not */
    for (l = 0; l < 2; l++)
    {
        Fresh();
        Grid(150, 120, 2);
        Layout(L_COLOUR);
        Load(GL_STATIC_DRAW);
        Cut(12, GL_TRIANGLES);
        if (l == 0)
        {
            part[4].right = list + 48000;       /* vertices 8053 .. 14000 or so */
            part[4].count = 36000;
        }
        else
            for (k = 0; k < 6; k++)
            {
                part[k].right = list + ((k == 4) ? 0 : 9000 + k * 7800);
                part[k].count = (k == 4) ? 600 : (k == 5) ? 28200 : 12000;
            }
        for (i = 0; i < 6; i++)
        {
            n = core.stat_lock_draws;
            Pass(0, 6, "meshes-widest");
            CHECK_INT(core.stat_lock_draws - n, 6);
            CHECK(Together(0, 6) > 12288 && Together(4, 1) < 12288 && Together(5, 1) < 12288
                  && ((const UWORD *) part[4].right)[0] < 8192 && ((const UWORD *) part[5].right)[0] < 8192);
            Frame();
        }
        CHECK_INT(p_sent, 0);
        CHECK(p_quick >= 3);
    }
    /* more vertices than a group's window, than a group may have */
    for (l = 0; l < 4; l += 3)
        for (k = 0; k < 2; k++)
        {
            Fresh();
            Grid(k ? 150 : 100, k ? 120 : 90, 2);
            Layout(l);
            Load(GL_STATIC_DRAW);
            Cut(12, GL_TRIANGLES);
            for (i = 0; i < 5; i++)
            {
                Pass(0, 12, "meshes-wide");
                Frame();
            }
            CHECK_INT(p_sent, 0);
            CHECK(p_quick >= 9 || grid_v * VertexBytes() > core.ucache_size / 4);
        }
    lit_least = 200;
}

static ULONG rand_from = 1, rand_to = 11;       /* seeds; test_vbo random FROM TO: others */

/* The same things as in "ends", in any order */
static void test_between(void)
{
    ULONG seed, step, l, e, i, quick, held, draws;
    char name[80];

    lit_least = 0;
    same_place = 0;
    quick = held = draws = again = 0;
    for (seed = rand_from; seed < (thorough ? rand_to : rand_from + 12); seed++)
    {
        rseed = seed * 2654435761UL + 99;
        ev_seed = seed;
        l = seed % NLAY;
        bare_stage = (seed / 2) % 3 != 0;
        own_colours = (seed / 2) % 3 == 2;
        blend_probe = (seed & 16) ? "8" : NULL;
        snprintf(name, sizeof(name), "between %lu", (unsigned long) seed);
        Stage(l, 14 + Rnd(6), 11 + Rnd(5), GL_TRIANGLES);
        if (Rnd(3) == 0)
            Core_UCacheFix(&core, 262144);
        for (step = 0; step < 90; step++)
        {
            i = Rnd(part_n);
            for (e = 2 + Rnd(6); e != 0; e--)
            {
                (void) PShot(Rnd(4) ? i++ % part_n : Rnd(part_n), name);
                draws++;
                quick += short_way;
                held += HELD;
            }
            e = Rnd(16);
            if (e < 3)
                Point(0);
            else if (e == 3)
                Frame();
            else
            {
                /* (not all of them on all the time) */
                for (e = Rnd(NEV), i = 0; i < 12 && !ev_on[e]; i++)
                    e = Rnd(NEV);
                if (e == E_SELECTED && blend_probe == NULL)
                    continue;
                if (e == E_FLOOD && Rnd(4))
                    continue;
                if (!Event(e, name))
                    continue;
                if (e >= NSTAY && e >= E_LINES)
                {
                    /* back again after a few */
                    for (i = Rnd(3); i != 0; i--)
                        (void) PShot(Rnd(part_n), name);
                    (void) Event(e, name);
                }
            }
        }
        unlisted = 0;
    }
    bare_stage = own_colours = 0;
    printf("  between: %lu parts, %lu the short way (%lu known), %lu held\n", (unsigned long) draws, (unsigned long) quick,
           (unsigned long) again, (unsigned long) held);
    CHECK(again != 0 || draws < 4000);
    CHECK(quick != 0);
    CHECK(quick * 8 > draws || draws < 4000);       /* (a few seeds alone say nothing) */
    same_place = 1;
    blend_probe = NULL;
    lit_least = 200;
}

/* --- all of it, in any order ------------------------------------------------------------------------------------------------ */

#define RV      100                 /* vertices every array has */
#define RA      5                   /* array buffers */
#define RE      3                   /* element buffers */
#define RMAX    8192
struct RBuf
{
    GLuint name;
    ULONG size, usage;
    ULONG type;                     /* an element buffer's */
    ULONG map;
    void *mapped;
    ULONG copy[RMAX / 4];
};
static struct RBuf rb[RA + RE];
static ULONG rmem[2][RMAX / 4];     /* the program's own: arrays, indices (16 bit) */
static ULONG bad[NARR];             /* its buffer has gone */
static void RFill(ULONG *p, ULONG size, ULONG type)
{
    ULONG i;
    float f;

    for (i = 0; i < size / 4; i++)
        if (type == 0)
        {
            f = 1.0f + (float) Rnd(61000) / 1000.0f;
            memcpy(&p[i], &f, 4);
        }
        else if (type == GL_UNSIGNED_INT)
            p[i] = Rnd(RV);
        else if (type == GL_UNSIGNED_SHORT)
        {
            ((UWORD *) (void *) p)[i * 2] = (UWORD) Rnd(RV);
            ((UWORD *) (void *) p)[i * 2 + 1] = (UWORD) Rnd(RV);
        }
        else
            p[i] = Rnd(RV) | (Rnd(RV) << 8) | (Rnd(RV) << 16) | (Rnd(RV) << 24);
}

static ULONG rand_cool;             /* in every other seed (LetGo) */

static void RCool(ULONG target)
{
    if (rand_cool)
        LetGo(target);
}

static ULONG RHinted(void) { return core.static_arrays | core.static_indices; }

/* the program's memory changes: it says so, while its hints are off, too (they
 * have left keys, and may come on again) */
static void RMemory(ULONG which)
{
    ULONG a, i;

    a = core.static_arrays;
    i = core.static_indices;
    RFill(rmem[which], RMAX, which ? GL_UNSIGNED_SHORT : 0);
    Hints(GL_FASTEST, GL_FASTEST);
    Hints(a ? GL_NICEST : GL_DONT_CARE, i ? GL_NICEST : GL_DONT_CARE);
}

static void RWrite(ULONG k)
{
    static const ULONG types[3] = { GL_UNSIGNED_SHORT, GL_UNSIGNED_BYTE, GL_UNSIGNED_INT };
    static const ULONG uses[3] = { GL_STATIC_DRAW, GL_DYNAMIC_DRAW, GL_STREAM_DRAW };
    struct RBuf *b;
    ULONG target, way, i, at, n;

    b = &rb[k];
    target = (k < RA) ? GL_ARRAY_BUFFER : GL_ELEMENT_ARRAY_BUFFER;
    if (b->name == 0)
        T->GLGenBuffers(X, 1, &b->name);
    T->GLBindBuffer(X, target, b->name);
    way = (b->size == 0) ? 0 : Rnd(8);
    if (b->mapped != NULL && way != 0 && way != 7)
        way = 5;
    if (way <= 1)
    {
        /* new contents, a size, a usage */
        if (way == 0)
            b->size = 4096 + Rnd(5) * 1024;
        b->usage = Rnd(rand_cool ? 9 : 3) ? GL_STATIC_DRAW : uses[Rnd(3)];
        b->type = (k < RA) ? 0 : Rnd(2) ? GL_UNSIGNED_SHORT : types[Rnd(3)];
        RFill(b->copy, b->size, b->type);
        b->mapped = NULL;
        if (Rnd(3) == 0)
        {
            T->GLBufferData(X, target, (GLsizeiptr) b->size, NULL, b->usage);
            T->GLBufferSubData(X, target, 0, (GLsizeiptr) b->size, b->copy);
        }
        else
            T->GLBufferData(X, target, (GLsizeiptr) b->size, b->copy, b->usage);
    }
    else if (way <= 4)
    {
        /* a part */
        at = Rnd(b->size / 4 - 16);
        n = 1 + Rnd(b->size / 4 - at);
        RFill(b->copy + at, n * 4, b->type);
        T->GLBufferSubData(X, target, (GLintptr) (at * 4), (GLsizeiptr) (n * 4), b->copy + at);
    }
    else if (way <= 6)
    {
        if (b->mapped == NULL)
        {
            b->map = Rnd(3) ? GL_READ_WRITE : GL_READ_ONLY;
            b->mapped = T->GLMapBuffer(X, target, b->map);
            CHECK(b->mapped != NULL);
        }
        if (b->map != GL_READ_ONLY && b->mapped != NULL && !RHinted())
        {
            at = Rnd(b->size / 4 - 16);
            n = 1 + Rnd(b->size / 4 - at);
            RFill(b->copy + at, n * 4, b->type);
            memcpy((ULONG *) b->mapped + at, b->copy + at, n * 4);
        }
        if (k >= RA || Rnd(3) != 0)
        {
            CHECK_INT(T->GLUnmapBuffer(X, target), GL_TRUE);
            b->mapped = NULL;
        }
    }
    else
    {
        /* gone; another in its place */
        if (Rnd(2))
            T->GLBindBuffer(X, target, 0);
        T->GLDeleteBuffers(X, 1, &b->name);
        b->name = 0;
        b->size = 0;
        b->mapped = NULL;
        for (i = 0; i < NARR; i++)
            if (k < RA && arr[i].buf != 0 && arr[i].copy >= (const UBYTE *) b->copy
                && arr[i].copy < (const UBYTE *) (b->copy + RMAX / 4))
                bad[i] = 1;
        RWrite(k);
    }
    RCool(target);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void RPoint(ULONG k)
{
    ULONG b;

    b = (rand_cool && Rnd(3)) ? 0 : Rnd(RA + 1);
    arr[k].off = Rnd(16) * 4;
    arr[k].stride = Rnd(6) ? (LONG) ((3 + Rnd(8)) * 4) : 0;
    if (k >= T0_ && arr[k].stride == 0)
        arr[k].stride = 8;
    if (b == RA)
    {
        arr[k].buf = 0;
        arr[k].copy = (const UBYTE *) rmem[0] + arr[k].off;
    }
    else
    {
        arr[k].buf = rb[b].name;
        arr[k].copy = (const UBYTE *) rb[b].copy + arr[k].off;
    }
    bad[k] = 0;
    PointAt(k, 0);
}

static ULONG rand_draws, rand_quiet;
static ULONG rand_on;                       /* what is switched on, as bits */
/* the last draws: every second one is one of them again (a key that matches when it
 * should not needs a draw that comes back) */
#define RLASTS  5
static struct RLast { struct Draw d; ULONG how, first, eb; } rlast[RLASTS];   /* eb: rb's number + 1 */
static ULONG rlast_n;

static void RDraw(const char *name)
{
    static const ULONG modes[9] = { GL_TRIANGLES, GL_TRIANGLES, GL_TRIANGLE_STRIP, GL_TRIANGLE_FAN, GL_QUADS,
                                    GL_LINES, GL_LINE_LOOP, GL_POINTS, GL_LINE_STRIP };
    struct Draw d;
    struct RLast *l;
    ULONG k, how, max, first, i, locked, from;
    GLuint eb;

    for (k = 0; k < NARR; k++)
        if (arr[k].on && bad[k])
            RPoint(k);
    from = 0;
    /* (a pointer into a buffer whose name was used again: its copy is the
     * same, the address follows) */
    d.mode = modes[Rnd(9)];
    d.first = 0;
    first = 0;
    k = Rnd(10);
    locked = Rnd(5) == 0;
    l = &rlast[Rnd(RLASTS)];
    if (Rnd(2) && l->d.count != 0
        && (l->eb == 0 || (rb[l->eb - 1].name != 0 && rb[l->eb - 1].type == l->d.type
                           && l->first + l->d.count * (l->d.type == GL_UNSIGNED_SHORT ? 2 : l->d.type == GL_UNSIGNED_INT ? 4 : 1)
                              <= rb[l->eb - 1].size)))
    {
        d = l->d;
        how = l->how;
        first = l->first;
        from = l->eb;
        eb = from ? rb[from - 1].name : 0;
    }
    else if (k < 3)
    {
        d.type = 0;
        d.first = Rnd(RV - 40);
        d.count = 3 + Rnd(RV - d.first - 3);
        how = Rnd(3) ? HOW_ARRAYS : HOW_MULTI;
        if (how == HOW_MULTI && (d.mode != GL_TRIANGLES && d.mode != GL_QUADS && d.mode != GL_POINTS))
            how = HOW_ARRAYS;
        d.right = NULL;
        eb = 0;
    }
    else if (k < 5)
    {
        d.type = GL_UNSIGNED_SHORT;
        d.count = 3 + Rnd(300);
        first = Rnd(100);
        d.right = (UWORD *) (void *) rmem[1] + first;
        how = Rnd(3) ? HOW_ELEMENTS : HOW_RANGE;
        eb = 0;
    }
    else
    {
        struct RBuf *b;

        from = RA + Rnd(RE) + 1;
        b = &rb[from - 1];
        d.type = b->type;
        max = b->size / (d.type == GL_UNSIGNED_SHORT ? 2 : d.type == GL_UNSIGNED_INT ? 4 : 1);
        first = Rnd(4) * 60;
        d.count = Rnd(3) ? 60 + Rnd(4) * 60 : 3 + Rnd(300);
        CHECK(first + d.count <= max);
        first *= d.type == GL_UNSIGNED_SHORT ? 2 : d.type == GL_UNSIGNED_INT ? 4 : 1;
        d.right = (const UBYTE *) b->copy + first;
        how = Rnd(4) ? HOW_ELEMENTS : HOW_RANGE;
        eb = b->name;
    }
    l = &rlast[rlast_n++ % RLASTS];
    l->d = d;
    l->how = how;
    l->first = first;
    l->eb = from;
    range_lo = 0;
    range_hi = RV - 1;
    if (Rnd(2) && d.type != 0)
    {
        range_lo = RV;
        for (range_hi = i = 0; i < d.count; i++)
        {
            range_lo = Ix(&d, i) < range_lo ? Ix(&d, i) : range_lo;
            range_hi = Ix(&d, i) > range_hi ? Ix(&d, i) : range_hi;
        }
    }
    if (locked)
        T->GLLockArrays(X, 0, RV);
    Current();
    Wipe();
    Meter();
    Issue(&d, how, eb, first);
    rand_draws++;
    if (Sent() == 0)
        rand_quiet++;
    k = Same(&d, name);
    if (k != 0)
        printf("    mode %lu, type 0x%lx, %lu from %lu, way %lu, buffer %lu%s; hints %lu %lu, on 0x%lx\n", (unsigned long) d.mode,
               (unsigned long) d.type, (unsigned long) d.count, (unsigned long) (d.type ? first : d.first),
               (unsigned long) how, (unsigned long) eb, locked ? ", locked" : "", (unsigned long) core.static_arrays,
               (unsigned long) core.static_indices, (unsigned long) rand_on);
    if (locked && Rnd(2))
    {
        Wipe();
        Issue(&d, how, eb, first);
        (void) Same(&d, name);
    }
    if (locked)
        T->GLUnlockArrays(X);
}


static void test_random(void)
{
    static const ULONG g[6] = { G_LOGICOP, G_PLANE, G_LINES, G_FLAT, G_CULL, G_FB };
    ULONG seed, step, k, on[6], fails, i;
    char name[80];

    lit_least = 0;
    for (seed = rand_from; seed < rand_to; seed++)
    {
        rseed = seed * 7717UL;
        in_fb = 0;
        heap_size = (seed % 5 == 0) ? 0x00200000UL : 0;
        Fresh();
        memset(rb, 0, sizeof(rb));
        memset(rlast, 0, sizeof(rlast));
        rlast_n = 0;
        rand_cool = seed & 1;
        memset(on, 0, sizeof(on));
        rand_on = 0;
        RFill(rmem[0], RMAX, 0);
        RFill(rmem[1], RMAX, GL_UNSIGNED_SHORT);
        for (k = 0; k < RA + RE; k++)
            RWrite(k);
        if (seed % 7 == 0)
            Core_UCacheFix(&core, 16384);
        Layout(Rnd(NLAY));
        for (k = 0; k < NARR; k++)
            bad[k] = 1;
        fails = (ULONG) tk_fail;
        for (step = 0; step < 220 && (ULONG) tk_fail == fails; step++)
        {
            snprintf(name, sizeof(name), "random-%lu-%lu", (unsigned long) seed, (unsigned long) step);
            k = Rnd(40);
            if (k < 5)
                RWrite(Rnd(RA));
            else if (k < 7)
                RWrite(RA + Rnd(RE));
            else if (k < 11)
            {
                k = Rnd(NARR);
                if (arr[k].on)
                    RPoint(k);
            }
            else if (k < 12)
            {
                struct Array was[NARR];

                memcpy(was, arr, sizeof(arr));
                Layout(Rnd(NLAY));
                for (k = 0; k < NARR; k++)
                {
                    if (was[k].on && arr[k].on && was[k].type == arr[k].type)
                        arr[k] = was[k];            /* the pointer has stayed */
                    else
                        bad[k] = 1;
                }
            }
            else if (k < 13)
                RMemory(Rnd(2));
            else if (k < 15)
                Hints(Rnd(2) ? GL_NICEST : GL_DONT_CARE, Rnd(2) ? GL_NICEST : GL_DONT_CARE);
            else if (k < 16)
                T->GLHint(X, GL_RGL_ARRAYS_TAG_HINT, Rnd(5));
            else if (k < 18)
            {
                /* (not culled lines: random polygons have equal corners, and
                 * under the hints polymode.c's area of nothing has another
                 * sign now and then) */
                i = Rnd(6);
                if ((g[i] == G_LINES && on[4]) || (g[i] == G_CULL && on[2]))
                    continue;
                on[i] ^= 1;
                rand_on ^= 1UL << i;
                if (g[i] == G_FB)
                    in_fb = on[i];
                Group(g[i], on[i]);
                Enter(RIGHT);
                Group(g[i], on[i]);
                Enter(TESTED);
            }
            else if (k < 22)
                Frame();
            else if (k < 23)
            {
                Frame();
                for (i = 0; i < core.ucache_region / 4; i++)
                    cur->vram[(core.heap.gpu + core.ucache_off) / 4 + i] = 0x7f7f7f7fUL;
                Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
            }
            else
                for (i = Rnd(rand_cool ? 8 : 3); i != 0xffffffffUL; i--)
                    RDraw(name);
        }
        for (i = 0; i < 6; i++)
            if (on[i])
            {
                Group(g[i], 0);
                Enter(RIGHT);
                Group(g[i], 0);
                Enter(TESTED);
            }
    }
    in_fb = 0;
    heap_size = 0;
    lit_least = 200;
    printf("  random: %lu draws, %lu of them sent nothing\n", (unsigned long) rand_draws, (unsigned long) rand_quiet);
    CHECK(rand_quiet * 24 > rand_draws || rand_draws < 1000);
}

/* --- a car: parts that are lit, that have a colour, that shine --------------------------------------------------------- */

/* GLBench's Car Showroom (vsobj.c VS_Begin, VS_Draw, VS_DrawEnv; carshow.c): the
 * body, small meshes for what is on it, each in buffers of its own, normals and no
 * colours; a part has a material and the light, or none and glColor, or is lines;
 * a polygon offset for each; the same once more, mirrored; those that shine again
 * with a sphere map. And GLBench's row geom.lay.pcar: one mesh, 12 equal
 * parts, lit and not in turn, five colours, no lines and no offset */
#define SMESH   4
#define SPART   12
struct SMesh
{
    GLuint vb, ib;
    ULONG nv, ni, n;
    ULONG vat, iat;                 /* bytes into the buffers */
    struct Draw d[SPART];
    ULONG kind[SPART];              /* 0 lit, 1 .. 5 a colour of its own */
    struct Vert v[600];
    UWORD l[4000];
};
static struct SMesh smesh[SMESH];
static ULONG show_n;                /* meshes */
static ULONG show_equal;            /* pcar */
static float show_more;             /* the third colour is another one */
static ULONG show_mem;              /* from memory: a lock for each mesh, the program's hints */

static void ShowMesh(ULONG k, ULONG w, ULONG h, ULONG n)
{
    struct SMesh *m;
    ULONG i, per;

    m = &smesh[k];
    Grid(w, h, 40 + k);
    CHECK(grid_v <= 600 && grid_i <= 3600 && n <= SPART);
    memcpy(m->v, mesh, sizeof(m->v));
    memcpy(m->l, list, sizeof(m->l));
    m->nv = grid_v;
    m->ni = grid_i;
    m->n = n;
    per = grid_i / n / 6 * 6;
    for (i = 0; i < n; i++)
    {
        m->d[i].mode = GL_TRIANGLES;
        m->d[i].type = GL_UNSIGNED_SHORT;
        m->d[i].first = 0;
        m->d[i].right = m->l + i * per;
        m->d[i].count = (show_equal || (i & 1)) ? per : per / 12 * 6;
        m->kind[i] = (i & 1) ? 1 + (i / 2 + k) % 5 : 0;
    }
    if (!show_equal)
    {
        m->d[n - 1].mode = GL_LINES;
        m->kind[n - 1] = 3;
    }
}

/* the buffers of mesh k; all: one buffer for all of them */
static void ShowLoad(ULONG k, ULONG all)
{
    struct SMesh *m;
    ULONG i, v, l;

    m = &smesh[k];
    m->vat = m->iat = 0;
    if (!all)
    {
        m->vb = NewBuf(GL_ARRAY_BUFFER, m->v, m->nv * sizeof(struct Vert), GL_STATIC_DRAW);
        m->ib = NewBuf(GL_ELEMENT_ARRAY_BUFFER, m->l, m->ni * 2, GL_STATIC_DRAW);
        return;
    }
    if (k == 0)
    {
        for (i = v = l = 0; i < show_n; i++)
        {
            v += smesh[i].nv * sizeof(struct Vert);
            l += smesh[i].ni * 2;
        }
        m->vb = NewBuf(GL_ARRAY_BUFFER, NULL, v, GL_STATIC_DRAW);
        m->ib = NewBuf(GL_ELEMENT_ARRAY_BUFFER, NULL, l, GL_STATIC_DRAW);
    }
    else
    {
        m->vb = m[-1].vb;
        m->ib = m[-1].ib;
        m->vat = m[-1].vat + m[-1].nv * sizeof(struct Vert);
        m->iat = m[-1].iat + m[-1].ni * 2;
    }
    T->GLBindBuffer(X, GL_ARRAY_BUFFER, m->vb);
    T->GLBufferSubData(X, GL_ARRAY_BUFFER, (GLintptr) m->vat, (GLsizeiptr) (m->nv * sizeof(struct Vert)), m->v);
    T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, m->ib);
    T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, (GLintptr) m->iat, (GLsizeiptr) (m->ni * 2), m->l);
}

/* a part's state, in both contexts */
static void ShowState(ULONG kind, ULONG i, ULONG shine)
{
    static const float paint[4][4] = { { 0.8f, 0.2f, 0.2f, 1.0f }, { 0.2f, 0.7f, 0.3f, 1.0f },
                                       { 0.3f, 0.3f, 0.8f, 1.0f }, { 0.7f, 0.7f, 0.2f, 1.0f } };
    static const float green[6] = { 0.0f, 0.5f, 0.6f, 0.1f, 0.3f, 0.4f };
    ULONG r;

    for (r = 0; r < 2; r++)
    {
        if (r != 0 && show_mem)
            break;
        Enter(r ? RIGHT : TESTED);
        T->MGLSetState(X, GL_LIGHTING, (GLboolean) (kind == 0 && !shine));
        if (kind == 0 && !shine)
        {
            Core_Materialfv(&core, GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, paint[i & 3], 4);
            Core_Materialfv(&core, GL_FRONT_AND_BACK, GL_SPECULAR, paint[(i >> 1) & 3], 4);
        }
        if (!show_equal)
            Core_PolygonOffset(&core, (i & 1) ? 1.0f : 2.0f, (i & 1) ? 2.0f : 4.0f);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    }
    Enter(TESTED);
    /* (a lit part has the last one's colour still) */
    if (shine)
        now_green = 0.35f;
    else if (kind != 0)
        now_green = green[kind] + ((kind == 3) ? show_more : 0.0f);
}

static void ShowShine(ULONG on)
{
    ULONG r;

    for (r = 0; r < 2; r++)
    {
        if (r != 0 && show_mem)
            break;
        Enter(r ? RIGHT : TESTED);
        /* (r200sim.c has no sphere map: ShowPacked looks at the vertices) */
        unseen = 1;
        Render();
        unseen = on;
        cur->sim.unsupported = 0;
        T->MGLSetState(X, GL_TEXTURE_2D, (GLboolean) on);
        Core_TexGeni(&core, GL_S, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP);
        Core_TexGeni(&core, GL_T, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP);
        Core_TexGenEnable(&core, GL_TEXTURE_GEN_S, on);
        Core_TexGenEnable(&core, GL_TEXTURE_GEN_T, on);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    }
    Enter(TESTED);
}

static void ShowMove(float x, float y)
{
    Enter(RIGHT);
    T->GLTranslatef(X, x, y, 0.0f);
    Enter(TESTED);
    T->GLTranslatef(X, x, y, 0.0f);
}

static ULONG show_draws, show_quick, show_sent, show_packed;

/* The simulator has no light and no sphere map, a wrong normal shows in no
 * picture: the vertices the draw before had on the card, against what is right */
static void ShowPacked(const struct Draw *d)
{
    static ULONG right[600 * 11];
    const struct RglVbo *x;
    ULONG i, lo, hi, vd, units, gpu;

    if (core.lk_valid == 0 || !core.vnorm)
        return;
    x = cur->rgl.vbo;
    units = core.lk_units & 3;
    vd = VertexBytes() / 4;
    gpu = core.lk_gpu;
    lo = 0xffffffffUL;
    for (hi = i = 0; i < d->count; i++)
    {
        lo = (Ix(d, i) < lo) ? Ix(d, i) : lo;
        hi = (Ix(d, i) > hi) ? Ix(d, i) : hi;
    }
    if (HELD)
    {
        CHECK(x->hold_lo <= lo && x->hold_hi >= hi);
        lo = x->hold_lo;
        hi = x->hold_hi;
    }
    CHECK(hi < 600);
    Enter(RIGHT);
    CHECK_INT(core.vnorm, CORE(&world[TESTED].rgl)->vnorm);
    Core_PackLit(&core, right, lo, hi - lo + 1, vd, units);
    Enter(TESTED);
    CHECK_INT(memcmp(right, cur->vram + gpu / 4, (hi - lo + 1) * vd * 4), 0);
    show_packed++;
}

static void ShowDraw(struct SMesh *m, ULONG i, const char *name)
{
    ULONG off;

    off = m->iat + (ULONG) ((const UBYTE *) m->d[i].right - (const UBYTE *) m->l);
    if (name != NULL)
    {
        core.lock_first = 0x123456L;
        show_sent += Shot(&m->d[i], HOW_ELEMENTS, m->ib, off, name);
        show_quick += core.lock_first == 0x123456L;
        ShowPacked(&m->d[i]);
    }
    else
    {
        /* (without a picture: the stream is looked at) */
        T->GLColor4f(X, 0.9f, now_green, 0.2f, 1.0f);
        T->GLDrawElements(X, m->d[i].mode, (GLsizei) m->d[i].count, GL_UNSIGNED_SHORT,
                          show_mem ? m->d[i].right : (const GLvoid *) (size_t) off);
    }
    show_draws++;
}

/* all of it, as the Showroom draws a frame */
static void ShowFrame(const char *name)
{
    static const GLenum cs[3] = { GL_VERTEX_ARRAY, GL_COLOR_ARRAY, GL_NORMAL_ARRAY };
    struct SMesh *m;
    ULONG pass, k, i, a;

    show_draws = show_quick = show_sent = 0;
    for (pass = 0; pass < (show_equal ? 1UL : 2UL); pass++)
    {
        for (k = 0; k < show_n; k++)
        {
            m = &smesh[k];
            for (a = 0; a < NARR; a++)
                if (arr[a].on)
                {
                    arr[a].buf = show_mem ? 0 : m->vb;
                    arr[a].off = (a == VA_ ? AT(p) : a == NA_ ? AT(n) : AT(s0)) + m->vat;
                    arr[a].copy = (const UBYTE *) m->v + arr[a].off - m->vat;
                    PointAt(a, 0);
                    if (a < T0_)
                        T->GLEnableClientState(X, cs[a]);
                }
            if (!show_mem)
                T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, m->ib);
            else
                T->GLLockArrays(X, 0, (GLsizei) m->nv);
            for (i = 0; i < m->n; i++)
            {
                ShowState(m->kind[i], i, 0);
                ShowDraw(m, i, name);
            }
            ShowShine(1);
            for (i = 0; i < m->n; i += show_equal ? 3 : 4)
            {
                ShowState(m->kind[i], i, 1);
                ShowDraw(m, i, name);
            }
            ShowShine(0);
            if (show_mem)
                T->GLUnlockArrays(X);
            /* (VS_End) */
            T->GLDisableClientState(X, GL_NORMAL_ARRAY);
            T->GLDisableClientState(X, GL_VERTEX_ARRAY);
            if (!show_mem)
            {
                T->GLBindBuffer(X, GL_ARRAY_BUFFER, 0);
                T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, 0);
            }
        }
        if (show_equal)
            ;                       /* (one pass) */
        else if (show_mem)
            T->GLTranslatef(X, pass ? -3.0f : 3.0f, 0.0f, 0.0f);
        else
            ShowMove(pass ? -3.0f : 3.0f, 0.0f);
    }
}

static void test_showroom(void)
{
    static ULONG was_dw[STREAM_DW / 4];
    struct SMesh *m;
    ULONG way, lay_, i, k, frame, n, sent, all, was_n, from, at, other;
    char name[80];

    lit_least = 0;
    for (way = 0; way < 6; way++)
    {
        /* the car, its meshes in buffers of their own or in one; pcar; each with
         * coordinates of a texture, too (the sphere map does not read them) */
        lay_ = (way & 1) ? L_LITTEX : L_LIT;
        was_n = 0;
        show_equal = way >= 4;
        all = way == 2 || way == 3;
        show_n = show_equal ? 1 : SMESH;
        show_more = 0.0f;
        show_mem = 0;
        now_green = 0.7f;
        now_nx = 0.0f;
        now_st[0] = now_st[1] = 0.3f;
        Fresh();
        for (k = 0; k < show_n; k++)
            ShowMesh(k, k ? 6 + k : 20, k ? 7 : 18, k ? 3 : show_equal ? 12 : 11);
        Layout(lay_);
        for (i = 0; i < 2; i++)
        {
            Enter(i ? RIGHT : TESTED);
            State(0, GL_TEXTURE_2D, 0);
            T->GLDisableClientState(X, GL_COLOR_ARRAY);
            if (!show_equal)
                T->MGLSetState(X, GL_POLYGON_OFFSET_FILL, 1);
        }
        Enter(TESTED);
        for (k = 0; k < show_n; k++)
            ShowLoad(k, all);
        for (frame = 0; frame < 22; frame++)
        {
            snprintf(name, sizeof(name), "showroom-%lu-%lu", (unsigned long) way, (unsigned long) frame);
            m = &smesh[(way + frame) % show_n];
            if (frame == 6 || frame == 8 || frame == 9)
                show_more += 0.1f;              /* a colour nobody has had */
            else if (frame == 10)
                show_more = 0.0f;               /* ... and the first one again */
            else if (frame == 12 || frame == 14)
            {
                /* the vertices, the list: others at the same place */
                for (i = 0; i < m->nv; i++)
                {
                    m->v[i].p[0] = 64.0f - m->v[i].p[0];
                    m->v[i].n[0] = -m->v[i].n[0];
                }
                if (frame == 14)
                    for (i = 0; i < m->ni; i++)
                        m->l[i] = (UWORD) ((m->l[i] + 1) % m->nv);
                T->GLBindBuffer(X, GL_ARRAY_BUFFER, m->vb);
                T->GLBufferSubData(X, GL_ARRAY_BUFFER, (GLintptr) m->vat, (GLsizeiptr) (m->nv * sizeof(struct Vert)), m->v);
                T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, m->ib);
                if (frame == 14)
                    T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, (GLintptr) m->iat, (GLsizeiptr) (m->ni * 2), m->l);
            }
            else if (frame == 16 && !all)
            {
                /* gone, and others made: at the same addresses */
                T->GLDeleteBuffers(X, 1, &m->vb);
                T->GLDeleteBuffers(X, 1, &m->ib);
                for (i = 0; i < m->nv; i++)
                    m->v[i].p[1] = 64.0f - m->v[i].p[1];
                ShowLoad((ULONG) (m - smesh), 0);
            }
            else if (frame == 18)
                Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);      /* the cache is empty */
            ShowFrame(name);
            if (frame == 0)
                CHECK(show_sent != 0);
            else if (frame == 1)
                /* (a part that began with the last one's colour, no mesh as a whole) */
                CHECK(show_sent * 4 < smesh[0].nv * VertexBytes());
            else if ((frame >= 2 && frame <= 4) || frame == 10 || frame >= 19)
                CHECK_INT(show_sent, 0);
            if (frame == 5 || frame == 11 || frame == 21)
            {
                /* nothing is sent, and each draw is one that was known */
                CHECK_INT(show_sent, 0);
                CHECK_INT(show_quick, show_draws);
            }
            else if (frame == 8 || frame == 9)
            {
                /* (the parts of this colour, and those lit behind them, no others) */
                CHECK(show_sent != 0);
                CHECK(show_sent * 2 < smesh[0].nv * VertexBytes());
                CHECK(show_quick * 3 > show_draws);
            }
            Frame();
        }
        /* the same dwords as under the program's own lock and hints, but for the
         * addresses, and the vertices of the block (a part's or the mesh's) */
        for (other = 0; other < 2; other++)
        {
            show_mem = other;
            T->GLBindBuffer(X, GL_ARRAY_BUFFER, 0);
            T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, 0);
            if (other)
                Hints(GL_NICEST, GL_NICEST);
            for (i = 0; i < 6; i++)
            {
                Render();
                from = (ULONG) (cur->cs.ptr - cur->stream);
                n = core.stat_stream_bytes;
                ShowFrame(NULL);
                sent = core.stat_stream_bytes - n;
                n = (ULONG) (cur->cs.ptr - cur->stream) - from;
                if (i == 5 && !other)
                {
                    CHECK_INT(sent, 0);
                    CHECK(n <= STREAM_DW / 4);
                    memcpy(was_dw, cur->stream + from, n * 4);
                    was_n = n;
                }
                else if (i == 5)
                {
                    CHECK_INT(sent, 0);
                    CHECK_INT(n, was_n);
                    for (k = at = 0; at < n && n == was_n; at++)
                        if (was_dw[at] != cur->stream[from + at])
                        {
                            ULONG a, b;

                            k++;
                            a = R2Cs_Swap32(was_dw[at]);
                            b = R2Cs_Swap32(cur->stream[from + at]);
                            CHECK((a >= TEX_GPU && b >= TEX_GPU && a < TEX_GPU + TEX_SIZE && b < TEX_GPU + TEX_SIZE)
                                  || (a < 600 && b < 600));
                        }
                    CHECK(k <= show_draws * 3);
                }
                Frame();
            }
        }
        Hints(GL_DONT_CARE, GL_DONT_CARE);
        show_mem = 0;
    }
    CHECK(show_packed > 1000);
    now_green = 0.7f;
    lit_least = 200;
}

/* --- ------------------------------------------------------------------------------------------------------------------------- */

static const char *only;
/* A list of a mesh that is drawn alone from now on, any or the first one: from the
 * mesh's block a few times (VBO_ALONE), then the short way for one draw. One
 * that was read while the block was there already: that way at once. All of them
 * are a mesh again when they come again */
static void test_alone(void)
{
    const struct VboRange *e;
    ULONG l, i, k, n, q;

    lit_least = 0;
    for (l = 0; l < L_KEYED; l++)
    {
        Stage(l, 16, 12, GL_TRIANGLES);
        for (k = 0; k < 3; k++)
        {
            if (k == 2)
                Cut(12, GL_TRIANGLES);  /* (new lists) */
            for (i = 0; i < 4; i++)
                Pass(0, 12, "alone-mesh");
            CHECK_INT(p_quick, 11);
            q = (k == 1) ? 0 : 3;
            for (n = i = 0; i < 16; i++)
            {
                Pass(q, 1, "alone");
                if (k == 2 && i == 0)
                    CHECK(p_sent != 0);         /* (its own vertices, once) */
                else
                    CHECK_INT(p_sent, 0);
                e = cur->rgl.vbo->eb->recent;
                if (e->off == PartOff(q) && e->count == part[q].count)
                    n++;
                else
                    CHECK_INT(n, 0);
            }
            CHECK_INT(n, (k == 2) ? 16 : 7);
        }
        for (i = 0; i < 3; i++)
            Pass(0, 12, "alone-mesh");
        CHECK_INT(p_quick, 11);
        Frame();
    }
    lit_least = 200;
}

/* A mesh whose parts all go the short way, and then another current value in the
 * middle that no array gives: colour, normal, either unit's two coordinates;
 * back again, and with nothing changed */
static void test_current(void)
{
    ULONG l, i, j, k, n;

    lit_least = 0;
    for (n = l = 0; l < L_KEYED; l++)
        for (j = 0; j < 6; j++)
        {
            Stage(l, 16, 12, GL_TRIANGLES);
            Layout(l);
            if (arr[(j == 0) ? CA_ : (j == 1) ? NA_ : T0_ + (j - 2) / 2].on)
                continue;
            Stage(l, 16, 12, GL_TRIANGLES);
            if (j != 0)
            {
                Client((j == 1) ? NA_ : T0_ + (j - 2) / 2, 0);
                if (j == 1)
                    Both(G_VP, 1);
                else
                    EvState((j >= 4) ? 1 : 0, GL_TEXTURE_2D);
            }
            for (i = 0; i < 4; i++)
            {
                /* parts that differed: each on its own for four frames, not one block
                 * for each value (but under a program: there Part knows no other way).
                 * Then the block again; and a pause of twice as long only if it was
                 * torn again soon */
                for (k = 0; k < 24; k++)
                {
                    Pass(0, 8, "current-same");
                    if (i > 0 && k < 4 && j != 1 && !AllStatic())
                        CHECK_INT(p_held, 0);
                    if (k >= 11 && j != 1)  /* (a normal of no array: each part on its own) */
                        CHECK_INT(p_quick, 7 + AllStatic());
                    Frame();
                }
                Point(0);
                for (k = 0; k < 8; k++)
                {
                    if (k == 5 && j == 0)
                        now_green = (i & 1) ? 0.7f : 0.2f;
                    else if (k == 5 && j == 1)
                        now_nx = (i & 1) ? 0.0f : 1.5f;
                    else if (k == 5)
                        now_st[j - 2] = (i & 1) ? 0.3f : 0.8f;
                    (void) PShot(k, "current");
                    if ((k == 4 || k == 5) && j != 1)
                        CHECK_INT(short_way, (k == 4) ? 1 : 0);
                }
                n++;
                Frame();
            }
        }
    CHECK(n > 40);
    lit_least = 200;
}

/* Parts that take their vertices from all over a large mesh, more of them than a draw
 * on its own may have (RglVbo.split_min), with a colour each: known, too, and right
 * after the vertices, the list, the buffer have changed */
static void test_far(void)
{
    static UWORD far_[6 * 600];
    struct Draw d;
    ULONG l, frame, k, i, t, tris, quick, sent;

    lit_least = 20;
    for (l = 0; l < NLAY; l++)
    {
        Fresh();
        Grid(150, 64, l + 2);
        Layout(l);
        Load(GL_STATIC_DRAW);
        tris = grid_i / 3;
        for (k = 0; k < 6; k++)
            for (i = 0; i < 200; i++)
            {
                t = (k * 7 + i * (tris / 200)) % tris;
                if (i == 199)
                    t = tris - 1 - k;
                memcpy(&far_[k * 600 + i * 3], &list[t * 3], 3 * sizeof(UWORD));
            }
        ib = NewBuf(GL_ELEMENT_ARRAY_BUFFER, far_, sizeof(far_), GL_STATIC_DRAW);
        d = whole;
        d.count = 600;
        for (frame = 0; frame < 16; frame++)
        {
            if (frame == 6)
            {
                for (i = 0; i < grid_v; i++)
                    mesh[i].p[0] = 64.0f - mesh[i].p[0];
                T->GLBindBuffer(X, GL_ARRAY_BUFFER, vb);
                T->GLBufferSubData(X, GL_ARRAY_BUFFER, 0, (GLsizeiptr) (grid_v * sizeof(struct Vert)), mesh);
            }
            else if (frame == 9)
            {
                for (i = 0; i < 600; i++)
                    far_[1200 + i] = far_[1800 + i];
                T->GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, ib);
                T->GLBufferSubData(X, GL_ELEMENT_ARRAY_BUFFER, 2400, 1200, &far_[1200]);
            }
            Point(0);
            for (quick = sent = k = 0; k < 6; k++)
            {
                now_green = (frame == 12 && k == 4) ? 0.95f : 0.15f * (float) (k + 1);
                d.right = &far_[k * 600];
                core.lock_first = 0x123456L;
                sent += Shot(&d, HOW_ELEMENTS, ib, k * 1200, "far");
                quick += core.lock_first == 0x123456L;
            }
            Frame();
            if (l < L_KEYED && (frame == 5 || frame == 8 || frame == 11 || frame == 15))
            {
                CHECK_INT(sent, 0);
                CHECK(quick >= ((frame == 5 || frame == 15) ? 6UL : 5UL));
            }
        }
    }
    CHECK(cur->rgl.vbo->split_min < grid_v);
    lit_least = 200;
}

/* One place in a list, drawn with several hundred counts and modes: more than there are
 * places for in the table of what is known (VBO_DRAWS), so that each of them finds
 * the others at its own. (With two colours in turn: no block for all) */
static void test_same(void)
{
    static const ULONG modes[5] = { GL_TRIANGLES, GL_LINES, GL_POINTS, GL_TRIANGLE_STRIP, GL_LINE_STRIP };
    struct Draw d;
    ULONG l, frame, k, quick;

    lit_least = 0;
    for (l = 0; l < L_KEYED; l++)
    {
        if (HasColour(l) || l == L_MODEL)
            continue;
        Fresh();
        Grid(16, 12, l + 5);
        Layout(l);
        Load(GL_STATIC_DRAW);
        d = whole;
        for (quick = frame = 0; frame < 4; frame++)
        {
            Point(0);
            for (k = 0; k < 600; k++)
            {
                now_green = (k & 1) ? 0.7f : 0.3f;
                d.mode = modes[k % 5];
                d.count = 12 + k / 5 * 6;
                core.lock_first = 0x123456L;
                (void) Shot(&d, HOW_ELEMENTS, ib, 0, "same");
                quick += core.lock_first == 0x123456L;
            }
            Frame();
        }
        CHECK(quick > 900);             /* (of 1800; a place for each: 1200) */
    }
    lit_least = 200;
}

/* A mesh in layouts that array.c has no key for: its block goes to the card in each
 * frame. If that is less than its parts on their own, it may; with a few parts
 * in a frame, as a landscape's in GLBench's Valley, it must not go on */
static void test_few(void)
{
    ULONG l, k, i, own, lo, hi, sent, first, last;

    lit_least = 0;
    for (l = 0; l < NLAY; l++)
    {
        Stage(l, 20, 16, GL_TRIANGLES);
        for (i = 0; i < 4; i++)
        {
            Pass(0, part_n, "few-all");
            Frame();
        }
        for (own = k = 0; k < 2; k++)
        {
            lo = 0xffffffffUL;
            for (hi = i = 0; i < part[k].count; i++)
            {
                lo = (Ix(&part[k], i) < lo) ? Ix(&part[k], i) : lo;
                hi = (Ix(&part[k], i) > hi) ? Ix(&part[k], i) : hi;
            }
            own += (hi - lo + 1) * VertexBytes() + part[k].count * 2 + 64;
        }
        for (first = last = i = 0; i < 160; i++)
        {
            Pass(0, 2, "few");
            sent = p_sent;
            if (i < 80)
                first += sent;
            else
                last += sent;
            Frame();
        }
        /* (at first it is tried a few times) */
        if (l >= L_Q0)
        {
            CHECK_INT(first, last);     /* (a q: larger vertices, no block, sent each time) */
            continue;
        }
        CHECK(first <= own * 80 + grid_v * VertexBytes() * 10);
        CHECK(last <= own * 80 + grid_v * VertexBytes() * 3);
    }
    lit_least = 200;
}

static void Run(const char *name, void (*test)(void))
{
    int was;

    if (only != NULL && strcmp(only, name) != 0)
        return;
    was = tk_fail;
    test();
    if (tk_fail != was || verbose)
        printf("%s: %d failed\n", name, tk_fail - was);
}

int main(int argc, char **argv)
{
    const char *why;

    if (argc > 1 && strcmp(argv[1], "all") != 0)
        only = argv[1];
    verbose = argc > 1;
    if (argc > 3)
    {
        rand_from = (ULONG) atol(argv[2]);
        rand_to = (ULONG) atol(argv[3]);
        thorough = 1;
    }
    if ((size_t) (void *) pool >> 32 != 0)
    {
        printf("test_vbo: this program's memory lies above 4 GB, a key cannot hold it: not run\n");
        return 0;
    }
    CHECK_INT(VProg_Load(&prog, vp_transform, sizeof(vp_transform), &why), 0);
    CHECK_INT(VProg_Load(&lit_prog, vp_light1, sizeof(vp_light1), &why), 0);
    Lights(0);
    Run("layouts", test_layouts);
    Run("writes", test_writes);
    Run("pointers", test_pointers);
    Run("memory", test_memory);
    Run("short", test_short);
    Run("streamed", test_streamed);
    Run("hot", test_hot);
    Run("heir", test_heir);
    Run("hotlist", test_hotlist);
    Run("recent", test_recent);
    Run("rows", test_rows);
    Run("lists", test_lists);
    Run("ranges", test_ranges);
    Run("hints", test_hints);
    Run("groups", test_groups);
    Run("big", test_big);
    Run("lost", test_lost);
    Run("after", test_after);
    Run("address", test_address);
    Run("contexts", test_contexts);
    Run("refused", test_refused);
    Run("parts", test_parts);
    Run("ends", test_ends);
    Run("meshes", test_meshes);
    Run("between", test_between);
    Run("random", test_random);
    Run("alone", test_alone);
    Run("current", test_current);
    Run("showroom", test_showroom);
    Run("few", test_few);
    Run("far", test_far);
    Run("same", test_same);
    Fresh();
    return tk_done("test_vbo");
}
