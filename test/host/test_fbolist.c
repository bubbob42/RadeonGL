/*
 * test_fbolist.c -- display lists and GLU's quadrics drawing into a
 * framebuffer object (2026-12-27), through the library's own code: the real
 * lib/rgldlist.c records and replays, the real lib/rgltable.c and rgl31.c
 * keep the task's dispatch table, the real slots make and bind the
 * framebuffer. Only the slots rgl.c would fill are this file's (one core
 * call each), and exec's few functions (libmock.h).
 *
 * The bug it was written for: X31's hooks prepare every direct draw
 * (V31_Prep), but a list's own glBegin, its runs of arrays (DrawRun) and the
 * quadrics did not come through them. They went out the window's way: upside
 * down in the texture, with the window's scissor box and front face, and with
 * a depth test where no depth is attached.
 *
 * Every body below is drawn directly first (a quadric as the vertices it is
 * made of, through glBegin), and that picture is what the other ways of
 * issuing it must give, with the same registers at the end:
 *
 *   lists    a list, first after everything that asks for the whole state;
 *            compiled and run at once; inside a second list; vertex by vertex
 *            (the program's own lock held); the quadrics called directly
 *   window   the window again after a list drew into the framebuffer
 *   quiet    no framebuffer: minigl 31 state that is off changes no dword
 *   others   logic op, stipple, clip plane, a selected blend matrix, blending
 *   sprites  point sprites, a program's point size
 *   culling  both front faces and every glCullFace, by GL's rule
 *   refused  a program that is not valid: one error a draw, nothing sent
 *   inbegin  lists and quadrics inside glBegin / glEnd
 *   room     the command buffer ending at every place in the replay
 *   pixels   glDrawPixels, glBitmap, glGenerateMipmapEXT into a framebuffer
 *   pxprog   glDrawPixels and glBitmap between a program's and a shader's
 *            draws (2026-12-27)
 *   swap     glutSwapBuffers (rglglut.c, 2026-12-27) against the table's
 *            mglSwitchDisplay: the same dwords, whatever is on
 *   texr     glTexCoord2f's slot: a cube map's glDisable alone, its glEnable
 *   elements glDrawElements without a lock (rgl31.c Hook_GLDrawElements): the
 *            same picture with and without its own lock in every state of the
 *            table, and the table without the hook from the first glLockArrays
 *            to the context's end
 *
 * A list keeps its functions in longwords, as the Amiga does: this program is
 * linked to run below 4 GB (Makefile, -no-pie), and says so where it is not.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include <exec/memory.h>
#include <proto/exec.h>
#include <libraries/minigl_dispatch.h>
#include <mgl/glut.h>
#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglint.h"
#include "rgltable.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "sprite.h"
#include "texlost.h"
#include "r200reg.h"
#include "r2pvs.h"
#include "r2check.h"
#include "fshader.h"
#include "r200sim.h"
#include "vaprule.h"
#include "fogrule.h"
#include "vp_sprite.h"
#include "vp_transform.h"
#include "vp_long.h"

#define W_          160
#define H_          120
#define F_          64              /* the framebuffer's texture: 64 x 64 */
#define FBTEX       40
#define MARKTEX     41              /* red low, blue high */
#define SPRTEX      42              /* four colours */
#define COLOR_GPU   0x00020000UL
#define DEPTH_GPU   0x00040000UL
#define SCREEN_GPU  0x00060000UL
#define TEX_GPU     0x00100000UL
#define TEX_SIZE    0x00300000UL
#define VRAM_SIZE   0x00400000UL

#define FF          0
#define FS          1               /* a fragment shader */
#define VP          2               /* a vertex program */
#define BOTH        3
static const char *const kind_name[4] = { "fixed", "shader", "program", "both" };

static ULONG stream[400000];
static ULONG *vram;
static struct Rgl rgl;              /* the context: its core first */
#define core (rgl.core)
#define X ((GLcontext) &rgl)
static struct R2Cs cs;
static struct Sim sim;
static struct CoreVProg prog, prog_size, prog_long;
static struct CoreFShader fs;
static ULONG fbtex_gpu;
static MGLDispatchTable tab;        /* the task's table: every call of a body */
static GLUquadricObj quad;
static int verbose;

/* --- exec, and what the library's other objects have ------------------------------- */

GLcontext Rgl_CurrentContext;
struct Rgl *rgl_list;
const char Back_IdString[] = "";

APTR AllocVec(ULONG size, ULONG flags) { return (flags & MEMF_CLEAR) ? calloc(1, size) : malloc(size); }
void FreeVec(APTR mem) { free(mem); }
APTR AllocMem(ULONG size, ULONG flags) { return AllocVec(size, flags); }
void CopyMem(const void *from, void *to, ULONG size) { memcpy(to, from, size); }
static ULONG forbids;
void Forbid(void) { forbids++; }
void Permit(void) { }
static char task_me, task_other;
struct Task *FindTask(STRPTR name) { (void) name; return (struct Task *) (void *) &task_me; }
struct MsgPort *FindPort(STRPTR name) { (void) name; return NULL; }
LONG EasyRequest(struct Window *w, struct EasyStruct *es, ULONG *idcmp, ...) { (void) w; (void) es; (void) idcmp; return 0; }
void CurrentTime(ULONG *s, ULONG *us) { *s = 1; *us = 0; }
void SetWindowTitles(struct Window *w, UBYTE *title, UBYTE *screen) { (void) w; (void) title; (void) screen; }

static const char *blend_probe = NULL;
LONG GetVar(STRPTR name, STRPTR buf, LONG size, LONG flags)
{
    (void) flags;
    if (blend_probe == NULL || strcmp((const char *) name, "RadeonGLBlendProbe") != 0 || size < 2)
        return -1;
    strcpy((char *) buf, blend_probe);
    return (LONG) strlen(blend_probe);
}

MGLDispatchTable *Shell_TaskTable(void) { return &tab; }
struct Core *Rglc_TaskCore(void) { return &core; }

void RglHook_GLNewList(GLcontext context, GLuint list, GLenum mode);
GLuint RglHook_GLGenLists(GLcontext context, GLsizei range);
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

/* --- the slots rgl.c, rglread.c, rglsmooth.c and rglcompat.c fill ------------------- */

static void T_GLBegin(GLcontext x, GLenum m) { (void) x; Core_Begin(&core, m); }
static void T_GLEnd(GLcontext x) { (void) x; Core_End(&core); }
static void T_GLVertex4f(GLcontext x, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { (void) x; Core_Vertex4f(&core, a, b, c, d); }
static void T_GLVertex3fv(GLcontext x, GLfloat *v) { (void) x; Core_Vertex4f(&core, v[0], v[1], v[2], 1.0f); }
static void T_GLNormal3f(GLcontext x, GLfloat a, GLfloat b, GLfloat c) { (void) x; Core_Normal3f(&core, a, b, c); }
static void T_GLNormal3fv(GLcontext x, GLfloat *n) { (void) x; Core_Normal3f(&core, n[0], n[1], n[2]); }
static void T_GLColor4f(GLcontext x, GLfloat r, GLfloat g, GLfloat b, GLfloat a) { (void) x; Core_Color4f(&core, r, g, b, a); }
void Hook_GLTexCoord2f(GLcontext x, GLfloat s, GLfloat t) { (void) x; Core_TexCoord2f(&core, s, t); }
static void T_GLLoadIdentity(GLcontext x) { (void) x; Core_LoadIdentity(&core); }
static void T_GLPushMatrix(GLcontext x) { (void) x; Core_PushMatrix(&core); }
static void T_GLPopMatrix(GLcontext x) { (void) x; Core_PopMatrix(&core); }
static void T_GLOrtho(GLcontext x, GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) { (void) x; Core_Ortho(&core, l, r, b, t, n, f); }
static void T_GLTranslatef(GLcontext x, GLfloat a, GLfloat b, GLfloat c) { (void) x; Core_Translatef(&core, a, b, c); }
static void T_GLRotatef(GLcontext x, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { (void) x; Core_Rotatef(&core, a, b, c, d); }
static void T_GLViewport(GLcontext x, GLint a, GLint b, GLsizei w, GLsizei h) { (void) x; Core_Viewport(&core, a, b, (LONG) w, (LONG) h); }
static void T_GLGetIntegerv(GLcontext x, GLenum p, GLint *v) { (void) x; Core_GetIntegerv(&core, p, v); }
static void T_GLScissor(GLcontext x, GLint a, GLint b, GLsizei w, GLsizei h) { (void) x; Core_Scissor(&core, a, b, (LONG) w, (LONG) h); }
static void T_GLCullFace(GLcontext x, GLenum m) { (void) x; Core_CullFace(&core, m); }
static void T_GLFrontFace(GLcontext x, GLenum m) { (void) x; Core_FrontFace(&core, m); }
static void T_GLBindTexture(GLcontext x, GLenum t, GLuint n) { (void) x; Core_BindTexture(&core, t, n); }
static void T_GLTexEnvi(GLcontext x, GLenum t, GLenum p, GLint v) { (void) x; Core_TexEnvi(&core, t, p, v); }
static void T_GLTexParameteri(GLcontext x, GLenum t, GLenum p, GLint v) { (void) x; Core_TexParameteri(&core, t, p, v); }
static void T_GLActiveTextureARB(GLcontext x, GLenum u) { (void) x; Core_ActiveTexture(&core, u); }
static void T_GLAlphaFunc(GLcontext x, GLenum f, GLclampf r) { (void) x; Core_AlphaFunc(&core, f, r); }
static void T_GLColorMask(GLcontext x, GLboolean r, GLboolean g, GLboolean b, GLboolean a) { (void) x; Core_ColorMask(&core, r, g, b, a); }
static void T_GLFogfv(GLcontext x, GLenum p, GLfloat *v) { (void) x; Core_Fogfv(&core, p, v, 4); }
static void T_GLPixelStorei(GLcontext x, GLenum p, GLint v) { (void) x; Core_PixelStore(&core, p, v); }
static GLboolean T_GLIsEnabled(GLcontext x, GLenum c) { (void) x; return (GLboolean) Core_IsEnabled(&core, c); }
static void T_MGLSetState(GLcontext x, GLenum cap, GLboolean on) { (void) x; Core_Enable(&core, cap, on); }
static void T_GLPolygonMode(GLcontext x, GLenum f, GLenum m) { (void) x; Rgltab_PolygonMode(&core, f, m); }
static void T_GLClear(GLcontext x, GLbitfield m) { (void) x; Core_Clear(&core, (ULONG) m); }
static void T_GLClearColor(GLcontext x, GLclampf r, GLclampf g, GLclampf b, GLclampf a) { (void) x; Core_ClearColor(&core, r, g, b, a); }
static void T_GLDrawArrays(GLcontext x, GLenum m, GLint f, GLsizei n) { (void) x; Core_DrawArrays(&core, m, f, (LONG) n); }
void RglHook_GLDrawElements(GLcontext x, GLenum m, GLsizei n, GLenum t, const GLvoid *i) { (void) x; Core_DrawElements(&core, m, (LONG) n, t, i); }
static void T_GLEnableClientState(GLcontext x, GLenum c) { (void) x; Core_EnableClientState(&core, c, 1); }
static void T_GLDisableClientState(GLcontext x, GLenum c) { (void) x; Core_EnableClientState(&core, c, 0); }
void Hook_GLVertexPointer(GLcontext x, GLint n, GLenum t, GLsizei s, const GLvoid *p) { (void) x; Core_VertexPointer(&core, n, t, (LONG) s, p); }
void Hook_GLColorPointer(GLcontext x, GLint n, GLenum t, GLsizei s, const GLvoid *p) { (void) x; Core_ColorPointer(&core, n, t, (LONG) s, p); }
/* (the buffer objects' other pointers: nothing here sets them) */
void Hook_GLTexCoordPointer(GLcontext x, GLint n, GLenum t, GLsizei s, const GLvoid *p) { (void) x; (void) n; (void) t; (void) s; (void) p; }
void Hook_GLNormalPointer(GLcontext x, GLenum t, GLsizei s, const GLvoid *p) { (void) x; (void) t; (void) s; (void) p; }
void Hook_GLIndexPointer(GLcontext x, GLenum t, GLsizei s, const GLvoid *p) { (void) x; (void) t; (void) s; (void) p; }
void Hook_GLEdgeFlagPointer(GLcontext x, GLsizei s, const GLvoid *p) { (void) x; (void) s; (void) p; }
void Hook_GLInterleavedArrays(GLcontext x, GLenum f, GLsizei s, const GLvoid *p) { (void) x; (void) f; (void) s; (void) p; }
static void T_GLUnlockArrays(GLcontext x) { (void) x; Core_UnlockArrays(&core); }
static void T_GLPointSize(GLcontext x, GLfloat s) { (void) x; Core_PointSize(&core, s); }
static void T_GLDeleteTextures(GLcontext x, GLsizei n, const GLuint *t) { (void) x; Core_DeleteTextures(&core, (LONG) n, (const ULONG *) t); }
void RglHook_GLMatrixMode(GLcontext x, GLenum m) { (void) x; Core_MatrixMode(&core, m); }
/* no supersampling here (test_ss.c) */
void Ss_Units(GLcontext x, ULONG *rx, ULONG *ry) { (void) x; *rx = *ry = 1; }
UBYTE *Ss_CopyRect(struct Rgl *r, LONG x, LONG y, LONG w, LONG h) { (void) r; (void) x; (void) y; (void) w; (void) h; return NULL; }
/* the window's reads: these tests read a framebuffer object only */
static ULONG window_reads;
void SsHook_GLReadPixels(GLcontext x, GLint a, GLint b, GLsizei w, GLsizei h, GLenum f, GLenum t, GLvoid *p)
{
    (void) x; (void) a; (void) b; (void) w; (void) h; (void) f; (void) t; (void) p;
    window_reads++;
}
void RglHook_GLCopyTexSubImage2D(GLcontext x, GLenum t, GLint l, GLint xo, GLint yo, GLint a, GLint b, GLsizei w,
                                 GLsizei h)
{
    (void) x; (void) t; (void) l; (void) xo; (void) yo; (void) a; (void) b; (void) w; (void) h;
    window_reads++;
}
static void T_GLTexImage2D(GLcontext x, GLenum t, GLint l, GLint i, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum ty, const GLvoid *p)
{
    (void) x;
    Core_TexImage2D(&core, t, l, (ULONG) i, (LONG) w, (LONG) h, b, f, ty, p);
}
static void T_GLTexSubImage2D(GLcontext x, GLenum t, GLint l, GLint a, GLint b, GLsizei w, GLsizei h, GLenum f, GLenum ty, const GLvoid *p)
{
    (void) x;
    Core_TexSubImage2D(&core, t, l, a, b, (LONG) w, (LONG) h, f, ty, p);
}
/* rglcompat.c's three, as they stand there */
static void T_GLUSphere(GLUquadricObj *q, GLdouble r, GLint sl, GLint st)
{
    if (core.vp != NULL && VProg_Prepare(&core))
        return;
    Core_Sphere(&core, &q->q, (float) r, sl, st);
}
static void T_GLUCylinder(GLUquadricObj *q, GLdouble b, GLdouble t, GLdouble h, GLint sl, GLint st)
{
    if (core.vp != NULL && VProg_Prepare(&core))
        return;
    Core_Cylinder(&core, &q->q, (float) b, (float) t, (float) h, sl, st);
}
static void T_GLUDisk(GLUquadricObj *q, GLdouble in, GLdouble out, GLint sl, GLint lo)
{
    if (core.vp != NULL && VProg_Prepare(&core))
        return;
    Core_Disk(&core, &q->q, (float) in, (float) out, sl, lo);
}

/* what rglglut.c asks of rgl.c: this file's one context is GLUT's window */
static ULONG windowed;
void Hook_mglChooseWindowMode(GLboolean flag) { windowed = flag; }
void Hook_mglChoosePixelDepth(int depth) { (void) depth; }
void *Hook_MGLCreateContext(int x, int y, int w, int h)
{
    (void) x; (void) y; (void) w; (void) h;
    CHECK_INT(windowed, 1);
    return X;
}
void *Hook_MGLGetWindowHandle(GLcontext x) { (void) x; return NULL; }
/* rgl.c's as far as the core goes (lib/card.c Card_Flush): no more than the
 * present, the quiet around it is the caller's */
static ULONG presents;
void Hook_MGLSwitchDisplay(GLcontext x)
{
    struct CoreScreen scr;

    (void) x;
    scr.gpu = SCREEN_GPU;
    scr.pitch = 256;
    scr.format = R_COLOR_FORMAT_RGB565;
    scr.width = 256;
    scr.height = 160;
    Core_Present(&core, &scr, 0, 0);
    presents++;
}

const MGLDispatchTable MiniGLDispatchTable =
{
    .currentContext = &Rgl_CurrentContext,
    .MGLSwitchDisplay = Hook_MGLSwitchDisplay,
    .GLBegin = T_GLBegin, .GLEnd = T_GLEnd, .GLVertex4f = T_GLVertex4f, .GLVertex3fv = T_GLVertex3fv,
    .GLNormal3f = T_GLNormal3f, .GLNormal3fv = T_GLNormal3fv, .GLColor4f = T_GLColor4f,
    .GLTexCoord2f = Hook_GLTexCoord2f, .GLLoadIdentity = T_GLLoadIdentity, .GLPushMatrix = T_GLPushMatrix,
    .GLPopMatrix = T_GLPopMatrix, .GLOrtho = T_GLOrtho, .GLTranslatef = T_GLTranslatef, .GLRotatef = T_GLRotatef,
    .GLGetIntegerv = T_GLGetIntegerv, .GLViewport = T_GLViewport, .GLScissor = T_GLScissor, .GLCullFace = T_GLCullFace, .GLFrontFace = T_GLFrontFace,
    .GLBindTexture = T_GLBindTexture, .GLTexEnvi = T_GLTexEnvi, .GLTexParameteri = T_GLTexParameteri,
    .GLActiveTextureARB = T_GLActiveTextureARB, .GLAlphaFunc = T_GLAlphaFunc, .GLColorMask = T_GLColorMask,
    .GLFogfv = T_GLFogfv, .GLPixelStorei = T_GLPixelStorei, .GLIsEnabled = T_GLIsEnabled, .MGLSetState = T_MGLSetState,
    .GLPolygonMode = T_GLPolygonMode, .GLClear = T_GLClear, .GLClearColor = T_GLClearColor,
    .GLDrawArrays = T_GLDrawArrays, .GLDrawElements = Hook_GLDrawElements,
    .GLEnableClientState = T_GLEnableClientState, .GLDisableClientState = T_GLDisableClientState,
    .GLVertexPointer = Hook_GLVertexPointer, .GLColorPointer = Hook_GLColorPointer,
    .GLLockArrays = Hook_GLLockArrays, .GLUnlockArrays = T_GLUnlockArrays,
    .GLPointSize = T_GLPointSize, .GLDeleteTextures = T_GLDeleteTextures, .GLTexImage2D = T_GLTexImage2D,
    .GLTexSubImage2D = T_GLTexSubImage2D, .GLUSphere = T_GLUSphere, .GLUCylinder = T_GLUCylinder,
    .GLUDisk = T_GLUDisk,
    /* the library's own */
    .GLMatrixMode = Hook_GLMatrixMode, .GLNewList = Hook_GLNewList, .GLEndList = Hook_GLEndList,
    .GLCallList = Hook_GLCallList, .GLGenFramebuffers = Hook_GLGenFramebuffers,
    .GLBindFramebuffer = Hook_GLBindFramebuffer, .GLFramebufferTexture2D = Hook_GLFramebufferTexture2D,
    .GLGenRenderbuffers = Hook_GLGenRenderbuffers, .GLBindRenderbuffer = Hook_GLBindRenderbuffer,
    .GLRenderbufferStorage = Hook_GLRenderbufferStorage, .GLFramebufferRenderbuffer = Hook_GLFramebufferRenderbuffer,
    .GLCheckFramebufferStatus = Hook_GLCheckFramebufferStatus, .GLLogicOp = Hook_GLLogicOp,
    .GLPolygonStipple = Hook_GLPolygonStipple, .GLClipPlane = Hook_GLClipPlane,
    .GLVertexBlendARB = Hook_GLVertexBlendARB, .GLWeightfvARB = Hook_GLWeightfvARB,
    .GLRasterPos4f = Hook_GLRasterPos4f, .GLDrawPixels = Hook_GLDrawPixels, .GLBitmap = Hook_GLBitmap,
    .GLGenerateMipmap = Hook_GLGenerateMipmap, .GLGenBuffers = Hook_GLGenBuffers,
    .GLBindBuffer = Hook_GLBindBuffer, .GLBufferData = Hook_GLBufferData
};

/* --- the context ---------------------------------------------------------------------- */

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; return 0; }

static GLuint fbo;
static ULONG with_depth;

static void Ortho(double w, double h)
{
    tab.GLMatrixMode(X, GL_PROJECTION);
    tab.GLLoadIdentity(X);
    tab.GLOrtho(X, 0.0, w, 0.0, h, -30.0, 30.0);
    tab.GLMatrixMode(X, GL_MODELVIEW);
    tab.GLLoadIdentity(X);
}

/* A context, its textures and lists' names; no minigl 31 state used yet */
static void Fresh(void)
{
    struct CoreTarget t;
    struct CoreEnv e;
    static ULONG mark[8 * 8], spr[2 * 2];
    LONG i;

    if (rgl_list != NULL)
    {
        VProg_Free(&core);
        Hook_MGLDeleteContext(X);
        Core_Free(&core);
    }
    memset(&rgl, 0, sizeof(rgl));
    memset(vram, 0, VRAM_SIZE);
    memcpy(&tab, &MiniGLDispatchTable, sizeof(tab));
    core31_tab_used = 0;
    fbo = 0;
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, 1);
    t.width = W_;
    t.height = H_;
    t.color_gpu = COLOR_GPU;
    t.color_pitch = W_ + 32;
    t.color_format = R_COLOR_FORMAT_RGB565;
    t.depth_gpu = DEPTH_GPU;
    t.depth_pitch = W_ + 32;
    e.alloc = HostAlloc;
    e.alloc_raw = NULL;
    e.free = HostFree;
    e.wait_idle = HostIdle;
    e.env = NULL;
    CHECK_INT(Core_Init(&core, &cs, &e, &t, TEX_GPU, vram + TEX_GPU / 4, TEX_SIZE), GL_NO_ERROR);
    rgl_list = &rgl;
    rgl.owner = FindTask(NULL);
    Rgl_CurrentContext = X;
    Core_Enable(&core, GL_DITHER, 0);
    for (i = 0; i < 64; i++)
        mark[i] = R2Cs_Swap32(i < 32 ? 0xff0000ffUL : 0x0000ffffUL);        /* R, G, B, A in memory */
    spr[0] = R2Cs_Swap32(0xff0000ffUL);
    spr[1] = R2Cs_Swap32(0x00ff00ffUL);
    spr[2] = R2Cs_Swap32(0x0000ffffUL);
    spr[3] = R2Cs_Swap32(0xffffffffUL);
    for (i = FBTEX; i <= SPRTEX; i++)
    {
        Core_BindTexture(&core, GL_TEXTURE_2D, (ULONG) i);
        Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        if (i == FBTEX)
            Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, F_, F_, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        else if (i == MARKTEX)
            Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, mark);
        else
            Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, spr);
    }
    Core_BindTexture(&core, GL_TEXTURE_2D, 0);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    fbtex_gpu = core.tex[FBTEX]->gpu;
    memset(&quad, 0, sizeof(quad));
    quad.q.style = GLU_FILL_Q;
    quad.q.orientation = GLU_OUTSIDE_Q;
    quad.q.normals = GLU_NONE_Q;
    tab.GLViewport(X, 0, 0, F_, F_);
    Ortho((double) F_, (double) F_);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* the framebuffer made, not bound */
static GLuint fb_depth;             /* its renderbuffer, with_depth */

static void MakeFb(void)
{
    GLuint rb;

    fb_depth = 0;
    tab.GLGenFramebuffers(X, 1, &fbo);
    tab.GLBindFramebuffer(X, GL_FRAMEBUFFER_EXT, fbo);
    tab.GLFramebufferTexture2D(X, GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, FBTEX, 0);
    if (with_depth)
    {
        tab.GLGenRenderbuffers(X, 1, &rb);
        fb_depth = rb;
        tab.GLBindRenderbuffer(X, GL_RENDERBUFFER_EXT, rb);
        tab.GLRenderbufferStorage(X, GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT16, F_, F_);
        tab.GLFramebufferRenderbuffer(X, GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, rb);
    }
    else
        tab.MGLSetState(X, GL_DEPTH_TEST, 1);   /* nothing to test against: every pixel passes */
    CHECK_HEX(tab.GLCheckFramebufferStatus(X, GL_FRAMEBUFFER_EXT), GL_FRAMEBUFFER_COMPLETE_EXT);
    CHECK_INT(Core31_FboBound(&core), FBTEX);
    tab.GLBindFramebuffer(X, GL_FRAMEBUFFER_EXT, 0);
    CHECK_INT(Core31_FboBound(&core), 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void Bind(ULONG on)
{
    tab.GLBindFramebuffer(X, GL_FRAMEBUFFER_EXT, on ? fbo : 0);
}

static void UseProg(ULONG kind, struct CoreVProg *p)
{
    if (kind & VP)
    {
        VProg_Bind(&core, p);
        VProg_Enable(&core, 1);
    }
    if (kind & FS)
    {
        VProg_FsBind(&core, &fs);
        VProg_FsEnable(&core, 1);
    }
    if (kind != FF)
        Rgltab_Arm(&core);                      /* rglprog.c's */
    CHECK_INT(VProg_Active(&core), kind != FF);
}

static void Use(ULONG kind)
{
    UseProg(kind, &prog);
}

static void LoadPrograms(void)
{
    struct CoreFSArg a;
    const char *why;

    CHECK_INT(VProg_Load(&prog, vp_transform, sizeof(vp_transform), &why), 0);
    CHECK_INT(VProg_Load(&prog_size, vp_sprite, sizeof(vp_sprite), &why), 0);
    CHECK_INT(VProg_Load(&prog_long, vp_long, sizeof(vp_long), &why), 0);
    a.index = GL_PRIMARY_COLOR;
    a.rep = GL_NONE;
    a.mod = 0;
    FShader_Init(&fs);
    CHECK_INT(FShader_Begin(&fs), 0);
    CHECK_INT(FShader_ColorOp(&fs, R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, GL_NONE, 0, 1, &a), 0);
    CHECK_INT(FShader_AlphaOp(&fs, R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, 0, 1, &a), 0);
    CHECK_INT(FShader_End(&fs), 0);
}

/* --- the bodies: calls through the task's table --------------------------------------- */

static void Quad4(float x0, float y0, float x1, float y1, ULONG ccw)
{
    tab.GLVertex4f(X, x0, y0, 0.0f, 1.0f);
    if (ccw)
        tab.GLVertex4f(X, x1, y0, 0.0f, 1.0f);
    else
        tab.GLVertex4f(X, x0, y1, 0.0f, 1.0f);
    tab.GLVertex4f(X, x1, y1, 0.0f, 1.0f);
    if (ccw)
        tab.GLVertex4f(X, x0, y1, 0.0f, 1.0f);
    else
        tab.GLVertex4f(X, x1, y0, 0.0f, 1.0f);
}

static void Color(ULONG rgb)
{
    tab.GLColor4f(X, (float) (rgb >> 16) / 255.0f, (float) ((rgb >> 8) & 255) / 255.0f,
                  (float) (rgb & 255) / 255.0f, 1.0f);
}

/* red low on the left (counterclockwise), green higher on the right
 * (clockwise), a blue strip near the top */
static void B_Marks(void)
{
    tab.GLBegin(X, GL_QUADS);
    Color(0xff0000UL);
    Quad4(4.0f, 6.0f, 28.0f, 22.0f, 1);
    Color(0x00ff00UL);
    Quad4(34.0f, 28.0f, 58.0f, 50.0f, 0);
    Color(0x0000ffUL);
    Quad4(10.0f, 54.0f, 50.0f, 60.0f, 1);
    tab.GLEnd(X);
}

static void B_Viewport(void)
{
    B_Marks();
    tab.GLViewport(X, 8, 2, 30, 20);
    B_Marks();
    tab.GLViewport(X, 0, 0, F_, F_);
    Color(0xffffffUL);
    tab.GLBegin(X, GL_TRIANGLES);
    tab.GLVertex4f(X, 40.0f, 4.0f, 0.0f, 1.0f);
    tab.GLVertex4f(X, 60.0f, 4.0f, 0.0f, 1.0f);
    tab.GLVertex4f(X, 60.0f, 20.0f, 0.0f, 1.0f);
    tab.GLEnd(X);
}

static void B_Scissor(void)
{
    tab.MGLSetState(X, GL_SCISSOR_TEST, 1);
    tab.GLScissor(X, 0, 0, 40, 12);
    B_Marks();
    tab.GLScissor(X, 30, 40, 34, 17);
    B_Marks();
    tab.MGLSetState(X, GL_SCISSOR_TEST, 0);
    Color(0xffff00UL);
    tab.GLBegin(X, GL_QUADS);
    Quad4(0.0f, 24.0f, 6.0f, 30.0f, 1);
    tab.GLEnd(X);
}

static void B_Cull(void)
{
    tab.MGLSetState(X, GL_CULL_FACE, 1);
    tab.GLCullFace(X, GL_BACK);
    B_Marks();
    tab.GLFrontFace(X, GL_CW);
    tab.GLTranslatef(X, 2.0f, -3.0f, 0.0f);
    B_Marks();
    tab.GLCullFace(X, GL_FRONT);
    tab.GLTranslatef(X, 2.0f, -3.0f, 0.0f);
    B_Marks();
}

static void B_Texture(void)
{
    ULONG i;

    tab.MGLSetState(X, GL_TEXTURE_2D, 1);
    for (i = 0; i < 2; i++)
    {
        tab.GLBindTexture(X, GL_TEXTURE_2D, i ? SPRTEX : MARKTEX);
        tab.GLBegin(X, GL_QUADS);
        tab.GLTexCoord2f(X, 0.0f, 0.0f);
        tab.GLVertex4f(X, 4.0f + 30.0f * (float) i, 4.0f, 0.0f, 1.0f);
        tab.GLTexCoord2f(X, 1.0f, 0.0f);
        tab.GLVertex4f(X, 28.0f + 30.0f * (float) i, 4.0f, 0.0f, 1.0f);
        tab.GLTexCoord2f(X, 1.0f, 1.0f);
        tab.GLVertex4f(X, 28.0f + 30.0f * (float) i, 36.0f, 0.0f, 1.0f);
        tab.GLTexCoord2f(X, 0.0f, 1.0f);
        tab.GLVertex4f(X, 4.0f + 30.0f * (float) i, 36.0f, 0.0f, 1.0f);
        tab.GLEnd(X);
    }
    tab.MGLSetState(X, GL_TEXTURE_2D, 0);
}

/* lines and points between polygons: glBegin in the replay, not a run */
static void B_Lines(void)
{
    tab.GLBegin(X, GL_LINES);
    Color(0xff0000UL);
    tab.GLVertex4f(X, 2.5f, 3.5f, 0.0f, 1.0f);
    tab.GLVertex4f(X, 60.5f, 3.5f, 0.0f, 1.0f);
    tab.GLVertex4f(X, 5.5f, 9.5f, 0.0f, 1.0f);
    tab.GLVertex4f(X, 5.5f, 40.5f, 0.0f, 1.0f);
    tab.GLEnd(X);
    B_Marks();
    tab.GLPointSize(X, 5.0f);
    tab.GLBegin(X, GL_POINTS);
    Color(0xffffffUL);
    tab.GLVertex4f(X, 40.5f, 10.5f, 0.0f, 1.0f);
    tab.GLVertex4f(X, 20.5f, 30.5f, 0.0f, 1.0f);
    tab.GLEnd(X);
    tab.GLBegin(X, GL_LINE_STRIP);
    Color(0x00ffffUL);
    tab.GLVertex4f(X, 30.5f, 25.5f, 0.0f, 1.0f);
    tab.GLVertex4f(X, 60.5f, 25.5f, 0.0f, 1.0f);
    tab.GLVertex4f(X, 60.5f, 52.5f, 0.0f, 1.0f);
    tab.GLEnd(X);
}

static void B_PolyMode(void)
{
    tab.GLPolygonMode(X, GL_FRONT_AND_BACK, GL_LINE);
    B_Marks();
    tab.GLPolygonMode(X, GL_FRONT_AND_BACK, GL_POINT);
    tab.GLPointSize(X, 3.0f);
    tab.GLTranslatef(X, 3.0f, 2.0f, 0.0f);
    B_Marks();
    tab.GLPolygonMode(X, GL_FRONT_AND_BACK, GL_FILL);
    Color(0xffffffUL);
    tab.GLBegin(X, GL_QUADS);
    Quad4(40.0f, 4.0f, 50.0f, 12.0f, 1);
    tab.GLEnd(X);
}

static void B_Clear(void)
{
    tab.GLClearColor(X, 0.0f, 0.5f, 0.0f, 1.0f);
    tab.GLClear(X, GL_COLOR_BUFFER_BIT);
    B_Marks();
}

/* the fog on, its colour changed, a clear in it, off again: the group of three
 * registers at each (fogrule.h, in Render). r200sim.c draws no fog */
static void B_Fog(void)
{
    static GLfloat col[2][4] = { { 0.0f, 0.0f, 1.0f, 1.0f }, { 0.0f, 1.0f, 0.0f, 1.0f } };

    B_Marks();
    tab.GLFogfv(X, GL_FOG_COLOR, col[0]);
    tab.MGLSetState(X, GL_FOG, 1);
    B_Marks();
    tab.GLFogfv(X, GL_FOG_COLOR, col[1]);
    B_Marks();
    tab.GLClear(X, GL_COLOR_BUFFER_BIT);
    B_Marks();
    tab.MGLSetState(X, GL_FOG, 0);
    B_Marks();
}

/* a second list called from this one, the viewport changed around it */
static void B_Nested(void)
{
    tab.GLCallList(X, 7);
    tab.GLViewport(X, 30, 0, 34, 20);
    tab.GLCallList(X, 7);
    tab.GLViewport(X, 0, 0, F_, F_);
}

/* GLU's: around (32, 24), a second one small and high as the mark */
static void Quadric(ULONG style)
{
    quad.q.style = style;
    tab.GLPointSize(X, 3.0f);
    tab.GLPushMatrix(X);
    tab.GLTranslatef(X, 32.0f, 24.0f, 0.0f);
    Color(0xff0000UL);
    tab.GLUDisk(&quad, 0.0, 18.0, 5, 1);
    tab.GLPopMatrix(X);
    tab.GLPushMatrix(X);
    tab.GLTranslatef(X, 12.0f, 50.0f, 0.0f);
    Color(0x00ff00UL);
    tab.GLUSphere(&quad, 9.0, 6, 4);
    tab.GLPopMatrix(X);
    tab.GLViewport(X, 0, 0, F_, 32);
    tab.GLPushMatrix(X);
    tab.GLTranslatef(X, 48.0f, 40.0f, 0.0f);
    tab.GLRotatef(X, 70.0f, 1.0f, 0.0f, 0.0f);
    Color(0x0000ffUL);
    tab.GLUCylinder(&quad, 10.0, 4.0, 20.0, 5, 2);
    tab.GLPopMatrix(X);
    tab.GLViewport(X, 0, 0, F_, F_);
}
static void B_Fill(void) { Quadric(GLU_FILL_Q); }
static void B_Line(void) { Quadric(GLU_LINE_Q); }
static void B_Point(void) { Quadric(GLU_POINT_Q); }

struct Body
{
    const char *name;
    void (*draw)(void);
    ULONG glu;                      /* 1: made of GLU's quadrics */
};
static const struct Body bodies[] = {
    { "marks", B_Marks, 0 }, { "viewport", B_Viewport, 0 }, { "scissor", B_Scissor, 0 }, { "cull", B_Cull, 0 },
    { "texture", B_Texture, 0 }, { "lines", B_Lines, 0 }, { "polymode", B_PolyMode, 0 }, { "clear", B_Clear, 0 },
    { "nested", B_Nested, 0 }, { "fog", B_Fog, 0 }, { "fill", B_Fill, 1 }, { "line", B_Line, 1 }, { "point", B_Point, 1 }
};
#define NBODIES (sizeof(bodies) / sizeof(bodies[0]))

/* --- the ways to issue a body --------------------------------------------------------- */

#define H_DIRECT    0               /* glBegin, a quadric as its vertices */
#define H_PLAIN     1               /* as it stands: the quadrics by GLU */
#define H_LIST      2               /* glCallList */
#define H_AT_ONCE   3               /* GL_COMPILE_AND_EXECUTE */
#define H_WITHIN    4               /* a list calling the list */
#define H_LOCKED    5               /* glCallList under the program's own lock: no runs */
#define NHOW        6
static const char *const how_name[NHOW] = { "direct", "plain", "list", "at-once", "within", "locked" };

/* a quadric's vertices through the table, as a program's own */
static void SinkBegin(struct CoreQSink *k, ULONG mode)
{
    (void) k;
    core.qsink = NULL;
    tab.GLBegin(X, mode);
}
static struct CoreQSink sink;
static void SinkVertex(struct CoreQSink *k, const float *n, const float *st, const float *v)
{
    (void) k; (void) n; (void) st;
    tab.GLVertex4f(X, v[0], v[1], v[2], 1.0f);
}
static void SinkEnd(struct CoreQSink *k)
{
    tab.GLEnd(X);
    core.qsink = k;
}

/* the lists: 7 the nested one, 1 the body, 2 one that calls it */
static void Lists(void (*draw)(void))
{
    tab.GLNewList(X, 7, GL_COMPILE);
    B_Marks();
    tab.GLEndList(X);
    tab.GLNewList(X, 1, GL_COMPILE);
    draw();
    tab.GLEndList(X);
    tab.GLNewList(X, 2, GL_COMPILE);
    tab.GLCallList(X, 1);
    tab.GLEndList(X);
}

static void Issue(void (*draw)(void), ULONG how)
{
    static float locked[9];

    sink.begin = SinkBegin;
    sink.vertex = SinkVertex;
    sink.end = SinkEnd;
    switch (how)
    {
        case H_DIRECT:
            core.qsink = &sink;
            draw();
            core.qsink = NULL;
            break;
        case H_PLAIN:
            draw();
            break;
        case H_LIST:
            tab.GLCallList(X, 1);
            break;
        case H_AT_ONCE:
            tab.GLNewList(X, 3, GL_COMPILE_AND_EXECUTE);
            draw();
            tab.GLEndList(X);
            break;
        case H_WITHIN:
            tab.GLCallList(X, 2);
            break;
        default:
            tab.GLVertexPointer(X, 3, GL_FLOAT, 0, locked);
            tab.GLEnableClientState(X, GL_VERTEX_ARRAY);
            tab.GLLockArrays(X, 0, 3);
            tab.GLCallList(X, 1);
            tab.GLUnlockArrays(X);
            tab.GLDisableClientState(X, GL_VERTEX_ARRAY);
            break;
    }
}

/* --- the picture ------------------------------------------------------------------------ */

static ULONG all_prog;               /* a program from the first draw to the last (vaprule.h) */
static ULONG fog_changes;            /* draws with another fog than the one before (fogrule.h) */
static ULONG by_hand;                /* the test set D_INIT behind a draw, as the library never does */

static ULONG unseen;                 /* the TCL's vertex blending, which r200sim.c does not draw */
static ULONG unlisted;               /* a register r2check.c does not know (the stipple's) may be in it */

/* The card's third rule beside vaprule.h's two: the fixed function's matrices,
 * materials and lights are not written while a program's bit is in
 * SE_VAP_CNTL. MEASURED 2026-12-03 (GLBench's Aquarium, Hamiller; vprog.c
 * HoldFixed): a matrix between two draws of a program with temporaries
 * stopped the CP. The fog's vector 0x05d and the clip planes may go out. (A
 * large program's own code and parameters lie there, too: none is in this
 * test.) The answer is how often it is broken. */
static ULONG HeldRule(const ULONG *stream, ULONG n, ULONG swap)
{
    ULONG at, h, reg, cnt, v, prog, vec, bad;

    prog = vec = bad = 0;
    for (at = 0; at < n; )
    {
        h = swap ? R2Cs_Swap32(stream[at]) : stream[at];
        if ((h >> 30) == 0)
        {
            reg = (h & 0x7fffUL) << 2;
            cnt = ((h >> 16) & 0x3fffUL) + 1;
            v = swap ? R2Cs_Swap32(stream[at + 1]) : stream[at + 1];
            if (reg <= R_SE_VAP_CNTL && reg + 4 * cnt > R_SE_VAP_CNTL && (h & 0x8000UL) == 0)
            {
                v = stream[at + 1 + (R_SE_VAP_CNTL - reg) / 4];
                prog = ((swap ? R2Cs_Swap32(v) : v) & R2PVS_VAP_PROG_VTX_SHADER_ENABLE) != 0;
            }
            else if (reg == R_SE_TCL_VECTOR_INDX_REG)
                vec = v & 0xffffUL;
            else if (reg == R_SE_TCL_VECTOR_DATA_REG)
                bad += prog && ((vec < 0x60 && vec != 0x5d) || (vec >= 0x80 && vec < 0x100));
            at += 1 + cnt;
        }
        else if ((h >> 30) == 3)
            at += 2 + ((h >> 16) & 0x3fffUL);
        else
            at++;
    }
    return bad;
}

/* the stream run on a card that has drawn nothing yet (the textures and the
 * runs' vertices stay: the CPU wrote them) */
static void Render(const char *name)
{
    struct R2ChkCfg cfg;
    struct R2ChkState st;
    struct R2ChkError err;
    struct FogRuleState fog;
    char path[160];
    ULONG n;
    LONG e;

    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(cs.error, R2_OK);
    n = (ULONG) (cs.ptr - stream);
    CHECK(n < sizeof(stream) / 4);
    memset(vram, 0, TEX_GPU);
    memset(vram + fbtex_gpu / 4, 0, F_ * F_ * 4);
    Sim_Init(&sim, vram, 0, VRAM_SIZE, 1, 1);
    Sim_Run(&sim, stream, n);
    if (!unseen)
        CHECK_INT(sim.unsupported, 0);
    CHECK_INT(sim.pvs_errors, 0);
    memset(&cfg, 0, sizeof(cfg));
    cfg.range[0].gpu = COLOR_GPU;  cfg.range[0].size = DEPTH_GPU - COLOR_GPU;
    cfg.range[0].kinds = R2K_COLOR | R2K_TEXTURE;
    cfg.range[1].gpu = DEPTH_GPU;  cfg.range[1].size = SCREEN_GPU - DEPTH_GPU; cfg.range[1].kinds = R2K_DEPTH;
    cfg.range[2].gpu = TEX_GPU;    cfg.range[2].size = TEX_SIZE;
    cfg.range[2].kinds = R2K_TEXTURE | R2K_COLOR | R2K_DEPTH | R2K_VERTEX | R2K_INDEX;
    cfg.range[3].gpu = SCREEN_GPU; cfg.range[3].size = TEX_GPU - SCREEN_GPU; cfg.range[3].kinds = R2K_COLOR;
    cfg.nranges = 4;
    R2Chk_Reset(&st);
    e = R2Chk_Run(&cfg, &st, stream, n, 1, 0, &err);
    if (unlisted && e == R2CE_REG)
        e = R2CE_OK;
    if (e != R2CE_OK)
        printf("  %s: checker %s at %lu what 0x%lx value 0x%lx\n", name, R2Chk_ErrorName(e),
               (unsigned long) err.at, (unsigned long) err.what, (unsigned long) err.value);
    CHECK_INT(e, R2CE_OK);
    memset(&fog, 0, sizeof(fog));
    CHECK_INT(FogRule(&fog, stream, n, cs.swap), 0);
    fog_changes += fog.changes;
    if (!by_hand)
    {
        if (VapRule(stream, n, cs.swap, all_prog) != 0)
            printf("  %s: a rule for a program's draws broken\n", name);
        CHECK_INT(VapRule(stream, n, cs.swap, all_prog), 0);
        if (HeldRule(stream, n, cs.swap) != 0)
            printf("  %s: a fixed function's vector while a program is on\n", name);
        CHECK_INT(HeldRule(stream, n, cs.swap), 0);
    }
    if (verbose)
    {
        snprintf(path, sizeof(path), "build/host/fbolist-%s.ppm", name);
        Sim_WritePPM(&sim, path, fbtex_gpu, F_, R_COLOR_FORMAT_ARGB8888, F_, F_);
    }
}

#define NREGS 18
static const ULONG upright[NREGS] = {
    R_SE_VPORT_XSCALE, R_SE_VPORT_XSCALE + 4, R_SE_VPORT_XSCALE + 8, R_SE_VPORT_XSCALE + 12,
    R_SE_VPORT_XSCALE + 16, R_SE_VPORT_XSCALE + 20, R_RE_TOP_LEFT, R_RE_WIDTH_HEIGHT, R_SE_CNTL,
    R_SE_TCL_UCP_VERT_BLEND_CTL, R_RB3D_CNTL, R_RB3D_COLOROFFSET, R_RB3D_COLORPITCH, R_RB3D_DEPTHOFFSET,
    R_RE_CNTL, R_RB3D_ROPCNTL, R_SE_TCL_OUTPUT_VTX_FMT_0, R_SE_TCL_POINT_SPRITE_CNTL
};

struct Shot
{
    ULONG pic[F_ * F_];             /* the framebuffer, row 0 GL's y 0 */
    ULONG win[W_ * H_];
    ULONG reg[NREGS];
};

static void Keep(struct Shot *s)
{
    LONG x, y;

    for (y = 0; y < F_; y++)
        for (x = 0; x < F_; x++)
            s->pic[y * F_ + x] = Sim_Pixel(&sim, fbtex_gpu, F_, R_COLOR_FORMAT_ARGB8888, (ULONG) x, (ULONG) y);
    for (y = 0; y < H_; y++)
        for (x = 0; x < W_; x++)
            s->win[y * W_ + x] = Sim_Pixel(&sim, COLOR_GPU, W_ + 32, R_COLOR_FORMAT_RGB565, (ULONG) x, (ULONG) y);
    for (x = 0; x < NREGS; x++)
        s->reg[x] = sim.reg[upright[x] / 4];
}

static ULONG Differ(const ULONG *a, const ULONG *b, ULONG n)
{
    ULONG i, d;

    for (i = d = 0; i < n; i++)
        d += a[i] != b[i];
    return d;
}

static ULONG Lit(const ULONG *a, ULONG n)
{
    ULONG i, d;

    for (i = d = 0; i < n; i++)
        d += a[i] != 0;
    return d;
}

/* pixels that differ from the picture upside down: 0, its mirror image */
static ULONG FromMirror(const ULONG *a, const ULONG *b)
{
    ULONG y, d;

    for (y = d = 0; y < F_; y++)
        d += Differ(a + y * F_, b + (F_ - 1 - y) * F_, F_);
    return d;
}

/* what way it was drawn against how it should be */
static void Same(const struct Shot *got, const struct Shot *want, const char *name)
{
    ULONG d, w, i, r;

    d = Differ(got->pic, want->pic, F_ * F_);
    w = Differ(got->win, want->win, W_ * H_);
    for (i = r = 0; i < NREGS; i++)
        r += got->reg[i] != want->reg[i];
    CHECK_INT(d, 0);
    CHECK_INT(w, 0);
    CHECK_INT(r, 0);
    if ((d != 0 || w != 0 || r != 0) && (tk_fail < 40 || verbose))
    {
        printf("  %s: %lu pixels wrong in the texture%s, %lu in the window\n", name, (unsigned long) d,
               (d != 0 && FromMirror(got->pic, want->pic) == 0) ? ", the picture upside down" : "",
               (unsigned long) w);
        for (i = 0; i < NREGS; i++)
            if (got->reg[i] != want->reg[i])
                printf("    register 0x%04lx is 0x%08lx, the direct draw's 0x%08lx\n", (unsigned long) upright[i],
                       (unsigned long) got->reg[i], (unsigned long) want->reg[i]);
    }
}

/* --- the tests ------------------------------------------------------------------------------ */

static struct Shot ref, got;

/* what was done before the body is drawn; the framebuffer bound at the end */
#define NCAUSE 6
static const char *const cause_name[NCAUSE] = { "bind", "present", "clear", "rebase", "forget", "drawn" };

static void Present(void)
{
    VProg_Quiet(&core, 1);
    Hook_MGLSwitchDisplay(X);
    VProg_Quiet(&core, 0);
}

static void Cause(ULONG i)
{
    switch (i)
    {
        case 0:                             /* the context's first draw */
            Bind(1);
            break;
        case 1:                             /* a frame, its present, then the bind */
            B_Marks();
            Present();
            Bind(1);
            break;
        case 2:                             /* behind a glClear, which sends the state */
            Bind(1);
            tab.GLClear(X, GL_COLOR_BUFFER_BIT);
            break;
        case 3:                             /* bound, the frame dropped */
            Bind(1);
            B_Marks();
            cs.ptr = stream;
            Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
            break;
        case 4:                             /* bound, another context's turn */
            Bind(1);
            Core_Forget(&core);
            break;
        default:                            /* a direct draw, then a change */
            Bind(1);
            B_Marks();
            tab.GLViewport(X, 4, 4, 20, 20);
            B_Marks();
            tab.GLViewport(X, 0, 0, F_, F_);
            break;
    }
}

static void Shoot(struct Shot *s, const struct Body *b, ULONG how, ULONG cause, ULONG kind, const char *name)
{
    Fresh();
    Lists(b->draw);
    MakeFb();
    Use(kind);
    Cause(cause);
    Issue(b->draw, how);
    Render(name);
    Keep(s);
}

static void test_lists(void)
{
    ULONG i, how, cause, kind;
    char name[96];

    for (i = 0; i < NBODIES; i++)
        for (cause = 0; cause < NCAUSE; cause++)
            for (kind = 0; kind < 4; kind++)
            {
                with_depth = (cause + kind) & 1;
                snprintf(name, sizeof(name), "%s-%s-%s-direct", bodies[i].name, cause_name[cause], kind_name[kind]);
                Shoot(&ref, &bodies[i], H_DIRECT, cause, kind, name);
                CHECK(Lit(ref.pic, F_ * F_) > 100);             /* a picture, and not its own mirror image */
                CHECK(FromMirror(ref.pic, ref.pic) > 40);
                for (how = bodies[i].glu ? H_PLAIN : H_LIST; how < NHOW; how++)
                {
                    snprintf(name, sizeof(name), "%s-%s-%s-%s", bodies[i].name, cause_name[cause],
                             kind_name[kind], how_name[how]);
                    Shoot(&got, &bodies[i], how, cause, kind, name);
                    Same(&got, &ref, name);
                }
            }
    CHECK(fog_changes >= 5 * NCAUSE * 4 * (NHOW - 1));  /* B_Fog's five, each way */
}

/* The marks by hand: the direct picture itself */
static void test_marks(void)
{
    LONG x, y;
    ULONG want, wrong, how;

    for (how = 0; how < NHOW; how++)
    {
        with_depth = 0;
        Shoot(&got, &bodies[0], how, 0, FF, "marks");
        wrong = 0;
        for (y = 0; y < F_; y++)
            for (x = 0; x < F_; x++)
            {
                want = 0;
                if (x >= 4 && x < 28 && y >= 6 && y < 22)
                    want = 0xff0000UL;
                if (x >= 34 && x < 58 && y >= 28 && y < 50)
                    want = 0x00ff00UL;
                if (x >= 10 && x < 50 && y >= 54 && y < 60)
                    want = 0x0000ffUL;
                wrong += got.pic[y * F_ + x] != want;
            }
        CHECK_INT(wrong, 0);
    }
}

/* The window after a list drew into the framebuffer: as if it had not */
static void test_window(void)
{
    ULONG i, kind, with, how;

    with_depth = 1;
    for (i = 0; i < NBODIES; i++)
        for (kind = 0; kind < 4; kind++)
            for (how = H_PLAIN; how <= H_LIST; how++)
            {
                for (with = 0; with < 2; with++)
                {
                    Fresh();
                    Lists(bodies[i].draw);
                    MakeFb();
                    Use(kind);
                    if (with)
                    {
                        Bind(1);
                        Issue(B_Marks, H_PLAIN);
                        Issue(bodies[i].draw, how);
                        Core_Error(&core, GL_NO_ERROR);
                        Bind(0);
                    }
                    /* the client's state, the same both times */
                    tab.MGLSetState(X, GL_CULL_FACE, 0);
                    tab.GLFrontFace(X, GL_CCW);
                    tab.GLCullFace(X, GL_BACK);
                    tab.GLPointSize(X, 1.0f);
                    tab.GLClearColor(X, 0.0f, 0.0f, 0.0f, 0.0f);
                    Color(0xffffffUL);
                    Ortho((double) F_, (double) F_);
                    tab.GLViewport(X, 20, 30, F_, F_);
                    Issue(bodies[i].draw, how);
                    Render("window");
                    Keep(with ? &got : &ref);
                }
                CHECK(Lit(ref.win, W_ * H_) > 100);
                CHECK_INT(Differ(got.win, ref.win, W_ * H_), 0);
                CHECK_INT(memcmp(got.reg, ref.reg, sizeof(got.reg)), 0);
                if (Differ(got.win, ref.win, W_ * H_) != 0)
                    printf("  window: %s %s %s\n", bodies[i].name, kind_name[kind], how_name[how]);
            }
}

/* No framebuffer: a context whose minigl 31 state is off sends what one that
 * never used any sends, dword for dword (an argument: the streams' sums, to
 * compare two builds) */
static ULONG was[40000];

static void test_quiet(void)
{
    static const GLdouble plane[4] = { 1.0, 0.0, 0.0, 0.0 };
    ULONG i, kind, how, used, n, n_was, k, sum;

    n_was = 0;
    for (i = 0; i < NBODIES; i++)
        for (kind = 0; kind < 4; kind++)
            for (how = H_PLAIN; how < NHOW; how++)
                for (used = 0; used < 2; used++)
                {
                    Fresh();
                    Lists(bodies[i].draw);
                    if (used)
                        tab.GLClipPlane(X, GL_CLIP_PLANE0, plane);      /* a record, nothing on */
                    CHECK_INT(core31_tab_used, used);
                    Use(kind);
                    Issue(bodies[i].draw, how);
                    Issue(bodies[i].draw, how);
                    Render("quiet");
                    n = (ULONG) (cs.ptr - stream);
                    CHECK(n > 100 && n < sizeof(was) / 4);
                    if (!used)
                    {
                        memcpy(was, stream, n * 4);
                        n_was = n;
                        for (k = sum = 0; k < n; k++)
                            sum = sum * 31 + stream[k];
                        if (verbose)
                            printf("quiet %s %s %s: %lu dwords, 0x%08lx\n", bodies[i].name, kind_name[kind],
                                   how_name[how], (unsigned long) n, (unsigned long) sum);
                    }
                    else
                    {
                        CHECK_INT(n, n_was);
                        CHECK_INT(Differ(stream, was, n < n_was ? n : n_was), 0);
                    }
                }
}

/* What else the X31 group is for: it missed the lists and the quadrics too */
static void Other(ULONG i)
{
    static const GLdouble plane[4] = { 0.0, 1.0, 0.0, -20.0 };
    static const GLfloat w[2] = { 0.5f, 0.5f };
    static GLubyte stip[128];
    ULONG k;

    switch (i)
    {
        case 0:
            tab.GLLogicOp(X, GL_INVERT);
            tab.MGLSetState(X, GL_COLOR_LOGIC_OP, 1);
            break;
        case 1:
            for (k = 0; k < 128; k++)
                stip[k] = (GLubyte) (k < 64 ? 0xf0 : 0xaa);
            tab.GLPolygonStipple(X, stip);
            tab.MGLSetState(X, GL_POLYGON_STIPPLE, 1);
            break;
        case 2:
            tab.GLClipPlane(X, GL_CLIP_PLANE0, plane);
            tab.MGLSetState(X, GL_CLIP_PLANE0, 1);
            break;
        default:                            /* 3 selected, 4 blending with it, on the CPU, none selected */
            blend_probe = "8";
            tab.GLMatrixMode(X, GL_MODELVIEW1_ARB);
            tab.GLLoadIdentity(X);
            tab.GLTranslatef(X, 9.0f, -4.0f, 0.0f);
            if (i == 4)
            {
                tab.GLVertexBlendARB(X, 2);
                tab.GLWeightfvARB(X, 2, w);
                tab.MGLSetState(X, GL_VERTEX_BLEND_ARB, 1);
                tab.GLMatrixMode(X, GL_MODELVIEW);
            }
            break;
    }
}

static void test_others(void)
{
    static struct Shot plain;
    static const char *const other_name[5] = { "logicop", "stipple", "clipplane", "selected", "blended" };
    ULONG i, b, in_fb, how;
    char name[96];

    for (i = 0; i < 5; i++)
        for (b = 0; b < NBODIES; b++)
        {
            if (b != 0 && b != 1 && b != 9 && b != 10)
                continue;
            if (i == 4 && b >= 9)
                continue;                   /* (GLU's vertices do not reach the blend's collector) */
            for (in_fb = 0; in_fb < 2; in_fb++)
            {
                if (i == 3 && b == 0)       /* no matrix call in it: one selected moves nothing */
                {
                    with_depth = 1;
                    Fresh();
                    MakeFb();
                    if (in_fb)
                        Bind(1);
                    Issue(bodies[b].draw, 0);
                    Render("selected-none");
                    Keep(&plain);
                }
                for (how = 0; how < NHOW; how++)
                {
                    with_depth = 1;
                    Fresh();
                    Lists(bodies[b].draw);
                    MakeFb();
                    Other(i);
                    if (in_fb)
                        Bind(1);
                    Issue(bodies[b].draw, how);
                    snprintf(name, sizeof(name), "%s-%s-%s", other_name[i], bodies[b].name, how_name[how]);
                    unlisted = i == 1;
                    Render(name);           /* (the first three show in the registers alone) */
                    unlisted = 0;
                    Keep(how ? &got : &ref);
                    if (how)
                        Same(&got, &ref, name);
                    if (i == 3 && b == 0)
                    {
                        CHECK_INT(Differ((how ? &got : &ref)->pic, plain.pic, F_ * F_), 0);
                        CHECK_INT(Differ((how ? &got : &ref)->win, plain.win, W_ * H_), 0);
                    }
                    blend_probe = NULL;
                }
            }
        }
}

/* Point sprites, and points of a program's own size: a list's glBegin, a
 * quadric of points, and a run between them, which must get the output
 * format of its own draw. Every w is 2: the generated coordinates are right
 * only while RE_CNTL's perspective is off for the points, and on again for
 * what follows. */
static void B_Sprites(void)
{
    tab.GLBegin(X, GL_POINTS);
    tab.GLColor4f(X, 1.0f, 1.0f, 1.0f, 1.0f);
    tab.GLTexCoord2f(X, 0.0f, 0.0f);
    tab.GLVertex4f(X, 16.0f, 14.0f, 0.0f, 1.0f);
    tab.GLColor4f(X, 1.0f, 1.0f, 1.0f, 0.5f);
    tab.GLVertex4f(X, 44.0f, 20.0f, 0.0f, 1.0f);
    tab.GLEnd(X);
}

static void B_SpriteDisk(void)
{
    quad.q.style = GLU_POINT_Q;
    tab.GLPushMatrix(X);
    tab.GLTranslatef(X, 30.0f, 22.0f, 0.0f);
    tab.GLColor4f(X, 1.0f, 1.0f, 1.0f, 0.5f);
    tab.GLUDisk(&quad, 0.0, 17.0, 3, 1);
    tab.GLPopMatrix(X);
}

/* filled, no sprite: under a program with sizes the output format has one */
static void B_SpriteFill(void)
{
    quad.q.style = GLU_FILL_Q;
    tab.GLPushMatrix(X);
    tab.GLTranslatef(X, 30.0f, 22.0f, 0.0f);
    tab.GLColor4f(X, 1.0f, 1.0f, 1.0f, 1.0f);
    tab.GLUDisk(&quad, 0.0, 17.0, 6, 1);
    tab.GLPopMatrix(X);
}

static void B_SpriteRun(void)
{
    tab.GLColor4f(X, 1.0f, 1.0f, 1.0f, 1.0f);
    tab.GLBegin(X, GL_QUADS);
    tab.GLTexCoord2f(X, 0.0f, 0.0f);
    Quad4(6.0f, 4.0f, 50.0f, 24.0f, 1);
    tab.GLEnd(X);
}

static void B_SpriteMix(void)
{
    B_SpriteRun();
    B_Sprites();
    B_SpriteRun();
    B_SpriteDisk();
}

/* the first of B_Sprites' two: each quarter of the texture in its own corner,
 * whichever way t runs */
static ULONG Quarters(const ULONG *p, LONG w, LONG cx, LONG cy)
{
    ULONG q[4], i, j;

    q[0] = p[(cy - 3) * w + cx - 3];
    q[1] = p[(cy - 3) * w + cx + 3];
    q[2] = p[(cy + 3) * w + cx - 3];
    q[3] = p[(cy + 3) * w + cx + 3];
    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++)
            if (q[i] == 0 || (i != j && q[i] == q[j]))
                return 0;
    return 1;
}

static void test_sprites(void)
{
    static void (*const draw[5])(void) = { B_Sprites, B_SpriteDisk, B_SpriteFill, B_SpriteRun, B_SpriteMix };
    static const float size[4] = { 14.0f, 0.0f, 0.0f, 0.0f };
    ULONG i, prog_on, in_fb, how, k;
    float w2[16];
    char name[96];

    for (i = 0; i < 5; i++)
        for (prog_on = 0; prog_on < 3; prog_on++)       /* 2: the program's sizes, no sprites */
            for (in_fb = 0; in_fb < 2; in_fb++)
                for (how = 0; how < NHOW; how++)
                {
                    with_depth = 1;
                    Fresh();
                    Lists(draw[i]);
                    MakeFb();
                    tab.MGLSetState(X, GL_TEXTURE_2D, 1);
                    tab.GLBindTexture(X, GL_TEXTURE_2D, SPRTEX);
                    if (prog_on < 2)
                    {
                        tab.MGLSetState(X, GL_POINT_SPRITE_ARB, 1);
                        tab.GLTexEnvi(X, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, GL_TRUE);
                    }
                    tab.GLPointSize(X, 10.0f);
                    tab.GLMatrixMode(X, GL_PROJECTION);
                    for (k = 0; k < 16; k++)
                        w2[k] = 2.0f * core.proj[core.proj_top].m[k];
                    Core_LoadMatrixf(&core, w2);
                    tab.GLMatrixMode(X, GL_MODELVIEW);
                    if (prog_on)
                    {
                        VProg_Local(&prog_size, 0, size);
                        tab.MGLSetState(X, GL_VERTEX_PROGRAM_POINT_SIZE_ARB, 1);
                        UseProg(VP, &prog_size);
                    }
                    Rgltab_Arm(&core);              /* rgl31.c SpriteTell's */
                    Rgltab_TableReset(&rgl);
                    if (in_fb)
                        Bind(1);
                    Issue(draw[i], how);
                    snprintf(name, sizeof(name), "sprite-%lu-%s-%s-%s", (unsigned long) i, prog_on ? "program" : "fixed",
                             in_fb ? "texture" : "window", how_name[how]);
                    if (prog_on == 2)
                        name[6] = '+';
                    all_prog = prog_on != 0;
                    Render(name);
                    all_prog = 0;
                    Keep(how ? &got : &ref);
                    if (how == 0)
                    {
                        CHECK(Lit(in_fb ? ref.pic : ref.win, in_fb ? F_ * F_ : W_ * H_) > 80);
                        CHECK(((ref.reg[NREGS - 1] & R_PS_GEN_TEX_MASK) != 0) == (prog_on < 2));
                        CHECK(((ref.reg[NREGS - 2] & R_VTX_POINT_SIZE) != 0) == (prog_on != 0));
                        CHECK((ref.reg[NREGS - 4] & R_PERSPECTIVE_ENABLE) != 0);    /* RE_CNTL, back on */
                        if (i == 0 && prog_on < 2)
                            CHECK(in_fb ? Quarters(ref.pic, F_, 16, 14) : Quarters(ref.win, W_, 16, H_ - 14));
                    }
                    else
                        Same(&got, &ref, name);
                }
}

/* gluDisk's front red low on the left, its back green high on the right */
static void B_Faces(void)
{
    quad.q.style = GLU_FILL_Q;
    tab.GLPushMatrix(X);
    tab.GLTranslatef(X, 16.0f, 14.0f, 0.0f);
    Color(0xff0000UL);
    tab.GLUDisk(&quad, 0.0, 10.0, 6, 1);
    tab.GLPopMatrix(X);
    tab.GLPushMatrix(X);
    tab.GLTranslatef(X, 46.0f, 39.0f, 0.0f);
    tab.GLRotatef(X, 180.0f, 1.0f, 0.0f, 0.0f);
    Color(0x00ff00UL);
    tab.GLUDisk(&quad, 0.0, 10.0, 6, 1);
    tab.GLPopMatrix(X);
}

/* Culling (GL 1.1 2.13.1, 3.5.1): what is counterclockwise in the window's
 * coordinates, y up, is a front face with GL_CCW, whatever it is drawn into.
 * The expectation is that rule, not another picture of ours: up to 0.76 a
 * framebuffer object had the TCL's front face turned over with the setup
 * engine's, and each culled what the other had left (GLV31 on the card).
 * Every place that sends the bit: a draw with the state due, one with the
 * culling alone changed, one with nothing changed; clip planes; blending on
 * the card (the registers alone: the simulator does not draw it) and on the
 * CPU. Two-sided lighting asks the TCL's bit too (its colours are not the
 * simulator's: the registers) */
static void test_culling(void)
{
    static const ULONG cull[4] = { 0, GL_BACK, GL_FRONT, GL_FRONT_AND_BACK };
    static const char *const with_name[5] = { "alone", "clipplane", "blended", "blended-cpu", "lit" };
    static const GLdouble plane[4] = { 0.0, 1.0, 0.0, 1000.0 };
    static const GLfloat half[2] = { 0.5f, 0.5f };
    static const float one = 1.0f;
    void (*draw)(void);
    const ULONG *p;
    ULONG glu, with, kind, in_fb, cw, i, how, late, f, hide, seen, want;
    LONG w, y0;
    char name[128];

    for (glu = 0; glu < 2; glu++)
    for (with = 0; with < 5; with++)
    for (kind = 0; kind < 4; kind++)
    for (in_fb = 0; in_fb < 2; in_fb++)
    for (cw = 0; cw < 2; cw++)
    for (i = 0; i < 4; i++)
    for (how = 0; how < NHOW; how++)
    for (late = 0; late < 3; late++)
    {
        if (with >= 2 && (kind != 0 || (glu && with < 4)))
            continue;                       /* (a program replaces them; GLU is not blended) */
        if (late == 2 && how > H_LIST)
            continue;
        draw = glu ? B_Faces : B_Marks;
        with_depth = 1;
        Fresh();
        Lists(draw);
        MakeFb();
        Use(kind);
        if (with == 1)
        {
            tab.GLClipPlane(X, GL_CLIP_PLANE0, plane);      /* on, cutting nothing */
            tab.MGLSetState(X, GL_CLIP_PLANE0, 1);
        }
        if (with == 2 || with == 3)
        {
            blend_probe = (with == 3) ? "8" : NULL;
            tab.GLMatrixMode(X, GL_MODELVIEW1_ARB);
            tab.GLLoadIdentity(X);
            tab.GLMatrixMode(X, GL_MODELVIEW);
            tab.GLVertexBlendARB(X, 2);
            tab.GLWeightfvARB(X, 2, half);
            tab.MGLSetState(X, GL_VERTEX_BLEND_ARB, 1);
        }
        if (with == 4)
        {
            Core_LightModelfv(&core, GL_LIGHT_MODEL_TWO_SIDE, &one, 1);
            tab.MGLSetState(X, GL_LIGHTING, 1);
        }
        if (in_fb)
            Bind(1);
        if (late)                           /* the whole state out, nothing drawn */
        {
            tab.GLBegin(X, GL_TRIANGLES);
            for (f = 0; f < 3; f++)
                tab.GLVertex4f(X, 1.0f, 1.0f, 0.0f, 1.0f);
            tab.GLEnd(X);
        }
        tab.GLFrontFace(X, cw ? GL_CW : GL_CCW);
        if (cull[i] != 0)
        {
            tab.GLCullFace(X, cull[i]);
            tab.MGLSetState(X, GL_CULL_FACE, 1);
        }
        Issue(draw, how);
        if (late == 2)
            Issue(draw, how);
        snprintf(name, sizeof(name), "culling-%s-%s-%s-%s-%s-%lu-%s-%lu", glu ? "disks" : "marks", with_name[with],
                 kind_name[kind], in_fb ? "texture" : "window", cw ? "cw" : "ccw", (unsigned long) i, how_name[how],
                 (unsigned long) late);
        unseen = with == 2;
        Render(name);
        unseen = 0;
        Keep(&got);
        blend_probe = NULL;
        /* bit 0 the counterclockwise one, bit 1 the clockwise one */
        f = cw ? 2UL : 1UL;
        hide = ((cull[i] == GL_FRONT || cull[i] == GL_FRONT_AND_BACK) ? f : 0UL)
             | ((cull[i] == GL_BACK || cull[i] == GL_FRONT_AND_BACK) ? 3UL - f : 0UL);
        p = in_fb ? got.pic : got.win;
        w = in_fb ? F_ : W_;
        y0 = in_fb ? 14 : H_ - 1 - 14;
        seen = (p[y0 * w + 16] == 0xff0000UL) ? 1UL : 0UL;
        y0 = in_fb ? 39 : H_ - 1 - 39;
        seen |= (p[y0 * w + 46] == 0x00ff00UL) ? 2UL : 0UL;
        want = (with == 2) ? seen : 3UL & ~hide;
        CHECK_INT(seen, want);
        if (seen != want && (tk_fail < 40 || verbose))
            printf("  %s: %s%s%s\n", name, (seen & 1) ? "red " : "", (seen & 2) ? "green " : "",
                   seen ? "drawn" : "nothing drawn");
        CHECK(((got.reg[9] & R_CULL_FRONT_IS_CCW) != 0) == (cw == 0));      /* the TCL's: GL's own */
        CHECK(((got.reg[8] & R_FFACE_CULL_CCW) != 0) == (cw == in_fb));     /* the setup engine's */
    }
}

/* A program enabled that is not valid: each draw refused with one error,
 * nothing sent, and the client's state as it was; with it bound again the
 * list is upright */
static void test_refused(void)
{
    ULONG kind, how, b;
    ULONG *at;

    for (b = 0; b < NBODIES; b += 9)
        for (kind = 1; kind < 3; kind++)
            for (how = H_PLAIN; how <= H_LIST; how++)
            {
                with_depth = 0;
                Fresh();
                Lists(b ? B_Fill : B_Marks);
                MakeFb();
                Use(kind);
                if (kind == FS)
                    VProg_FsBind(&core, NULL);
                else
                    VProg_Bind(&core, NULL);
                Bind(1);
                CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
                at = cs.ptr;
                tab.GLUDisk(&quad, 0.0, 18.0, 5, 1);
                CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
                Issue(b ? B_Fill : B_Marks, how);
                CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
                CHECK(cs.ptr == at);
                CHECK(core.vp_x == 0 && core.vp_y == 0 && core.vp_w == F_ && core.vp_h == F_);
                CHECK_INT(core.front_face, GL_CCW);
                CHECK(core.enables & EN_DEPTH_TEST);
                Use(kind);
                Issue(B_Marks, H_AT_ONCE);
                Render("refused");
                Keep(&got);
                Shoot(&ref, &bodies[0], H_DIRECT, 0, kind, "refused-direct");
                CHECK_INT(Differ(got.pic, ref.pic, F_ * F_), 0);
            }
}

/* Lists and quadrics called inside glBegin / glEnd: GL_INVALID_OPERATION from
 * their own glBegin, and nothing between the open packet and its vertices */
static void test_inbegin(void)
{
    ULONG kind, how, i, due;

    for (i = 0; i < 2; i++)
        for (kind = 0; kind < 4; kind++)
            for (due = 0; due < 2; due++)
                for (how = H_PLAIN; how <= H_WITHIN; how += 1 + (how == H_LIST))
                {
                    with_depth = 1;
                    Fresh();
                    Lists(i ? B_Fill : B_Marks);
                    MakeFb();
                    Use(kind);
                    Bind(1);
                    tab.GLBegin(X, GL_TRIANGLES);
                    Color(0xffffffUL);
                    tab.GLVertex4f(X, 50.0f, 2.0f, 0.0f, 1.0f);
                    tab.GLVertex4f(X, 60.0f, 2.0f, 0.0f, 1.0f);
                    tab.GLVertex4f(X, 60.0f, 12.0f, 0.0f, 1.0f);
                    if (due)
                        core.dirty |= D_INIT;
                    Issue(i ? B_Fill : B_Marks, how);
                    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
                    if (IN_BEGIN(&core))
                        tab.GLEnd(X);
                    (void) Core_GetError(&core);
                    by_hand = due;
                    Render("inbegin");
                    by_hand = 0;
                    Keep(&got);
                    CHECK_HEX(got.pic[3 * F_ + 58], 0xffffffUL);        /* the triangle, low on the right */
                }
}

/* The command buffer at its end somewhere in the replay, emptied as lib/card.c
 * does: the frame dropped (a rebase), or run and, with a second GL context,
 * its state forgotten. What is in the buffer afterwards is upright: the
 * picture is what the drawing behind the last flush makes of it. */
static ULONG need_how, needs, need_draws;

static LONG Need(struct R2Cs *s, ULONG ndw)
{
    if (ndw > (65536UL - 2048) / 2)
        return R2_ETOOBIG;
    needs++;
    s->ptr = stream;
    s->end = stream + sizeof(stream) / 4;
    s->immd = NULL;
    if (need_how == 0)
        Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
    else
        Core_Forget(&core);
    return R2_OK;
}

/* one draw, so that all of it lies behind the flush that comes with it */
static void B_One(void)
{
    if (need_draws == 0)
        B_Marks();
    else
    {
        Color(0xff0000UL);
        tab.GLUDisk(&quad, 0.0, 30.0, 4, 1);
    }
}

static void test_room(void)
{
    ULONG kind, how, left, hit, pass;

    with_depth = 0;
    for (need_draws = 0; need_draws < 2; need_draws++)
        for (kind = 0; kind < 4; kind++)
            for (how = H_PLAIN; how < NHOW; how += (how == H_LIST) ? 3 : 1)
            {
                Fresh();
                Lists(B_One);
                MakeFb();
                Use(kind);
                Bind(1);
                Issue(B_One, H_DIRECT);
                Render("room-direct");
                Keep(&ref);
                for (need_how = 0; need_how < 2; need_how++)
                {
                    hit = 0;
                    for (left = 0; left < 14000; left += (left < 3000) ? 61 : 307)
                    {
                        Fresh();
                        Lists(B_One);
                        MakeFb();
                        Use(kind);
                        Bind(1);
                        for (pass = 0; pass < 2; pass++)    /* the state due; then nothing */
                        {
                            cs.need = Need;
                            cs.owner = NULL;
                            needs = 0;
                            cs.end = cs.ptr + left;
                            Issue(B_One, how);
                            cs.need = NULL;
                            hit += needs;
                        }
                        all_prog = kind >= 2;
                        Render("room");
                        all_prog = 0;
                        Keep(&got);
                        CHECK_INT(Differ(got.pic, ref.pic, F_ * F_), 0);
                        if (Differ(got.pic, ref.pic, F_ * F_) != 0)
                        {
                            printf("  room: %s %s %s, %s, %lu dwords left: %lu pixels wrong\n",
                                   need_draws ? "disk" : "marks", kind_name[kind], how_name[how],
                                   need_how ? "forgotten" : "dropped", (unsigned long) left,
                                   (unsigned long) Differ(got.pic, ref.pic, F_ * F_));
                            break;
                        }
                    }
                    CHECK(hit > 50);
                }
            }
}

/* What rgl31.c draws itself (PxQuad): glDrawPixels, glBitmap and
 * glGenerateMipmapEXT as the first call after the bind. GL's rows go up. */
static void test_pixels(void)
{
    static GLubyte px[4 * 4 * 4];
    static const GLubyte bits[4] = { 0xf0, 0xf0, 0x80, 0x80 };
    ULONG kind, i, bad, lvl;
    LONG x, y;

    for (i = 0; i < 16; i++)
    {
        px[4 * i] = (GLubyte) (i < 8 ? 255 : 0);            /* the two low rows red, the high ones blue */
        px[4 * i + 2] = (GLubyte) (i < 8 ? 0 : 255);
        px[4 * i + 3] = 255;
    }
    for (kind = 0; kind < 4; kind++)
    {
        with_depth = kind & 1;
        Fresh();
        MakeFb();
        Use(kind);
        Bind(1);
        tab.GLRasterPos4f(X, 5.0f, 7.0f, 0.0f, 1.0f);
        tab.GLDrawPixels(X, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, px);
        Render("drawpixels");
        Keep(&got);
        bad = 0;
        for (y = 0; y < F_; y++)
            for (x = 0; x < F_; x++)
                bad += got.pic[y * F_ + x] != ((x >= 5 && x < 9 && y >= 7 && y < 11)
                                               ? ((y < 9) ? 0xff0000UL : 0x0000ffUL) : 0UL);
        CHECK_INT(bad, 0);              /* (whatever is on: the pixels are the program's picture) */

        Fresh();
        MakeFb();
        Use(kind);
        Bind(1);
        tab.GLPixelStorei(X, GL_UNPACK_ALIGNMENT, 1);
        tab.GLColor4f(X, 1.0f, 1.0f, 1.0f, 1.0f);
        tab.GLRasterPos4f(X, 5.0f, 7.0f, 0.0f, 1.0f);
        tab.GLBitmap(X, 4, 4, 0.0f, 0.0f, 0.0f, 0.0f, bits);
        Render("bitmap");
        Keep(&got);
        CHECK_INT(Lit(got.pic + 7 * F_, 2 * F_), 8);        /* the low rows whole, the high ones a pixel */
        CHECK_INT(Lit(got.pic + 9 * F_, 2 * F_), 2);
        CHECK_INT(Lit(got.pic + 7 * F_, 4 * F_), Lit(got.pic, F_ * F_));
    }
    /* level 1 of red low, blue high, with a framebuffer bound and none */
    for (i = 0; i < 2; i++)
    {
        with_depth = 0;
        Fresh();
        MakeFb();
        Bind(i);
        tab.GLBindTexture(X, GL_TEXTURE_2D, MARKTEX);
        tab.GLGenerateMipmap(X, GL_TEXTURE_2D);
        Render("mipmap");
        lvl = core.tex[MARKTEX]->gpu + core.tex[MARKTEX]->lofs[1];
        bad = 0;
        for (y = 0; y < 4; y++)
            for (x = 0; x < 4; x++)
                bad += Sim_Pixel(&sim, lvl, core.tex[MARKTEX]->pitch[1] / 4, R_COLOR_FORMAT_ARGB8888, (ULONG) x,
                                 (ULONG) y) != ((y < 2) ? 0xff0000UL : 0x0000ffUL);
        CHECK_INT(bad, 0);
        CHECK_INT(Core31_FboBound(&core), i ? FBTEX : 0);
    }
}

/* glDrawPixels and glBitmap between the draws of a vertex program and a
 * fragment shader, a matrix changed in between. Up to 0.76 their quad went
 * through both: the program's transformation of window coordinates, the
 * shader's colour, and PxBegin's own matrices written while the program's bit
 * was on (HeldRule) and over the program's code: its next draw was wrong as
 * well when it had more than 8 instructions, or with fog or lighting. Now the fixed function draws it as with neither on, the
 * draws around it are what they are without it, and program, shader, table,
 * lock and matrix mode come back as they were. r200sim.c draws no fog: there
 * the registers behind a quad that comes last are the fixed function's */
#define NPX 12
#define PX_PLAIN    0
#define PX_FOG      1
#define PX_SPRITES  2
#define PX_BLEND    3               /* the TCL's vertex blending */
#define PX_BLENDCPU 4
#define PX_SELECTED 5               /* GL_MODELVIEW1_ARB the matrix mode */
#define PX_LOCKED   6
#define PX_COMPILE  7               /* a list being made: neither call goes into one, both draw at once */
#define PX_AT_ONCE  8
#define PX_LIT      9
#define PX_LONG     10              /* a program of 64 instructions */
#define PX_INVALID  11              /* enabled, nothing bound */
static const char *const px_name[NPX] = {
    "plain", "fog", "sprites", "blended", "blended-cpu", "selected", "locked", "compile", "at-once", "lit", "long",
    "invalid"
};

static void PxState(ULONG with, ULONG kind)
{
    static const GLfloat half[2] = { 0.5f, 0.5f };
    static GLfloat col[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
    static GLfloat v[12][3];
    ULONG i;

    switch (with)
    {
        case PX_FOG:
            tab.GLFogfv(X, GL_FOG_COLOR, col);
            tab.MGLSetState(X, GL_FOG, 1);
            break;
        case PX_SPRITES:
            tab.MGLSetState(X, GL_TEXTURE_2D, 1);
            tab.GLBindTexture(X, GL_TEXTURE_2D, SPRTEX);
            tab.MGLSetState(X, GL_POINT_SPRITE_ARB, 1);
            tab.GLTexEnvi(X, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, GL_TRUE);
            tab.GLPointSize(X, 10.0f);
            Rgltab_Arm(&core);                  /* rgl31.c SpriteTell's */
            Rgltab_TableReset(&rgl);
            break;
        case PX_BLEND:
        case PX_BLENDCPU:
        case PX_SELECTED:
            blend_probe = (with == PX_BLENDCPU) ? "8" : NULL;
            tab.GLMatrixMode(X, GL_MODELVIEW1_ARB);
            tab.GLLoadIdentity(X);
            tab.GLTranslatef(X, 9.0f, -4.0f, 0.0f);
            if (with == PX_SELECTED)
                break;
            tab.GLMatrixMode(X, GL_MODELVIEW);
            tab.GLVertexBlendARB(X, 2);
            tab.GLWeightfvARB(X, 2, half);
            tab.MGLSetState(X, GL_VERTEX_BLEND_ARB, 1);
            break;
        case PX_LOCKED:
            for (i = 0; i < 12; i++)
            {
                v[i][0] = 4.0f + 18.0f * (float) (i / 4) + (((i + 1) & 2) ? 12.0f : 0.0f);
                v[i][1] = 20.0f + ((i & 2) ? 12.0f : 0.0f);
                v[i][2] = 0.0f;
            }
            tab.GLVertexPointer(X, 3, GL_FLOAT, 0, v);
            tab.GLEnableClientState(X, GL_VERTEX_ARRAY);
            break;
        case PX_LIT:
            Rgltab_Arm(&core);
            tab.MGLSetState(X, GL_LIGHTING, 1);
            tab.MGLSetState(X, GL_LIGHT0, 1);
            break;
        case PX_LONG:
            if (kind & VP)
                VProg_Bind(&core, &prog_long);
            break;
        case PX_INVALID:
            if (kind & VP)
                VProg_Bind(&core, NULL);
            if (kind & FS)
                VProg_FsBind(&core, NULL);
            break;
        default:
            break;
    }
}

/* the i-th of the draws around the two: at (4 + 18 i, 20), 12 x 12 */
static void PxDraw(ULONG with, ULONG i)
{
    static const GLushort ix[12] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
    static const ULONG rgb[3] = { 0xff0000UL, 0x00ff00UL, 0x00ffffUL };
    float x;

    if (with == PX_INVALID)
        return;                                 /* (refused: test_refused) */
    Color(rgb[i]);
    x = 4.0f + 18.0f * (float) i;
    if (with == PX_LOCKED)
    {
        tab.GLDrawElements(X, GL_QUADS, 4, GL_UNSIGNED_SHORT, ix + 4 * i);
        return;
    }
    tab.GLBegin(X, (with == PX_SPRITES && i != 1) ? GL_POINTS : GL_QUADS);
    if (with == PX_SPRITES && i != 1)
        tab.GLVertex4f(X, x + 6.0f, 26.0f, 0.0f, 1.0f);
    else
        Quad4(x, 20.0f, x + 12.0f, 32.0f, 1);
    tab.GLEnd(X);
}

/* the whole of it; calls 0: without the two, 2: they come last */
static void PxShoot(struct Shot *s, ULONG with, ULONG kind, ULONG in_fb, ULONG calls, const char *name)
{
    static GLubyte px[4 * 4 * 4];
    static const GLubyte bits[4] = { 0xf0, 0xf0, 0x80, 0x80 };
    static MGLDispatchTable before;
    struct CoreVPState was;
    ULONG i, mode, color, hooks;

    for (i = 0; i < 16; i++)
    {
        px[4 * i] = (GLubyte) (i < 8 ? 255 : 0);
        px[4 * i + 2] = (GLubyte) (i < 8 ? 0 : 255);
        px[4 * i + 3] = 255;
    }
    with_depth = 1;
    Fresh();
    MakeFb();
    tab.GLPixelStorei(X, GL_UNPACK_ALIGNMENT, 1);
    Color(0xffff00UL);
    tab.GLRasterPos4f(X, 30.0f, 7.0f, 0.0f, 1.0f);
    Use(kind);
    PxState(with, kind);
    if (in_fb)
        Bind(1);
    if (with == PX_LOCKED)
        tab.GLLockArrays(X, 0, 12);
    PxDraw(with, 0);
    tab.GLTranslatef(X, 1.0f, 2.0f, 0.0f);
    if (calls)
    {
        Color(0xffffffUL);                      /* (not the raster position's) */
        color = core.cur_color;
        if (with == PX_COMPILE || with == PX_AT_ONCE)
            tab.GLNewList(X, 4, with == PX_COMPILE ? GL_COMPILE : GL_COMPILE_AND_EXECUTE);
        memset(&was, 0, sizeof(was));
        if (core.vp != NULL)
            was = *core.vp;
        memcpy(&before, &tab, sizeof(tab));
        hooks = rgl.tab_hooks;
        mode = Core31_VbMatrixModeOf(&core);
        tab.GLDrawPixels(X, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, px);
        CHECK_INT(memcmp(&before, &tab, sizeof(tab)), 0);
        tab.GLBitmap(X, 4, 4, -10.0f, 0.0f, 0.0f, 0.0f, bits);
        CHECK_INT(memcmp(&before, &tab, sizeof(tab)), 0);
        if (with != PX_COMPILE && with != PX_AT_ONCE)
            CHECK_INT(rgl.tab_hooks, hooks);
        CHECK_HEX(Core31_VbMatrixModeOf(&core), mode);
        CHECK_HEX(core.cur_color, color);
        CHECK_INT(core.lock_count, with == PX_LOCKED ? 12 : 0);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        if (core.vp != NULL)
        {
            CHECK_INT(core.vp->enabled, was.enabled);
            CHECK_INT(core.vp->active, was.active);
            CHECK(core.vp->prog == was.prog);
            CHECK_INT(core.vp->fs_enabled, was.fs_enabled);
            CHECK_INT(core.vp->fs_active, was.fs_active);
            CHECK(core.vp->fs_src == was.fs_src);
        }
        if (with == PX_COMPILE || with == PX_AT_ONCE)
            tab.GLEndList(X);
    }
    if (calls != 2)
    {
        PxDraw(with, 1);
        tab.GLTranslatef(X, -2.0f, 1.0f, 0.0f);
        PxDraw(with, 2);
    }
    if (with == PX_LOCKED)
        tab.GLUnlockArrays(X);
    unseen = with == PX_BLEND;
    Render(name);
    unseen = 0;
    blend_probe = NULL;
    Keep(s);
}

static void test_pxprog(void)
{
    static ULONG lit[4 * F_];
    static float fogvec[4];
    static ULONG ffreg[NREGS];
    static GLubyte px[4 * 4 * 4];
    ULONG with, kind, in_fb, i, bad, want, have, r, left;
    ULONG *p;
    LONG x, y, w;
    char name[96];

    for (i = 0; i < 16; i++)
        px[4 * i + 1] = px[4 * i + 3] = 255;
    for (with = 0; with < NPX; with++)
        for (in_fb = 0; in_fb < 2; in_fb++)
            for (kind = 0; kind < 4; kind++)
            {
                snprintf(name, sizeof(name), "pxprog-%s-%s-%s", px_name[with], in_fb ? "texture" : "window",
                         kind_name[kind]);
                PxShoot(&ref, with, kind, in_fb, 0, name);
                CHECK(with == PX_INVALID || with == PX_BLEND || Lit(in_fb ? ref.pic : ref.win, in_fb ? F_ * F_ : W_ * H_) > 150);
                PxShoot(&got, with, kind, in_fb, 1, name);
                /* the two over the picture without them, by GL's rule: rows
                 * going up, red low and blue high; the bits yellow */
                p = in_fb ? ref.pic : ref.win;
                w = in_fb ? F_ : W_;
                bad = 0;
                for (y = 0; y < 4; y++)
                    for (x = 0; x < 14; x++)
                    {
                        i = (ULONG) ((in_fb ? 7 + y : H_ - 1 - 7 - y) * w + 30 + x);
                        have = (in_fb ? got.pic : got.win)[i];
                        want = (x < 4) ? ((y < 2) ? 0xff0000UL : 0x0000ffUL)
                             : (x >= 10 && (y < 2 || x == 10)) ? 0xffff00UL : p[i];
                        if (with == PX_LIT && x >= 10 && want != p[i])
                        {
                            /* (the raster colour is lit like any vertex's) */
                            if (kind == FF)
                                lit[y * 14 + x] = have;
                            want = lit[y * 14 + x];
                        }
                        bad += have != want;
                        p[i] = have;
                    }
                CHECK_INT(bad, 0);
                if (bad != 0 && (tk_fail < 40 || verbose))
                    printf("  %s: %lu of the pixels wrong\n", name, (unsigned long) bad);
                memcpy(ref.reg, got.reg, sizeof(ref.reg));      /* (each picture's last draw is the same) */
                Same(&got, &ref, name);
                /* what the quad was drawn with */
                PxShoot(&got, with, kind, in_fb, 2, name);
                CHECK_HEX(sim.reg[R_SE_VAP_CNTL / 4] & R2PVS_VAP_PROG_VTX_SHADER_ENABLE, 0);
                CHECK_HEX(sim.reg[R200_PP_CNTL_X / 4], 0);
                if (kind == FF)
                {
                    memcpy(ffreg, got.reg, sizeof(ffreg));
                    memcpy(fogvec, sim.vec + 4 * 0x5d, sizeof(fogvec));
                }
                for (i = r = 0; i < NREGS; i++)
                    r += got.reg[i] != ffreg[i];
                CHECK_INT(r, 0);
                CHECK_INT(memcmp(fogvec, sim.vec + 4 * 0x5d, sizeof(fogvec)), 0);
            }
    /* the command buffer ending at every place in the call (test_room) */
    for (kind = 0; kind < 4; kind++)
        for (need_how = 0; need_how < 2; need_how++)
        {
            needs = 0;
            for (left = 0; left < 1500; left += 7)
            {
                with_depth = 1;
                Fresh();
                MakeFb();
                tab.GLRasterPos4f(X, 30.0f, 7.0f, 0.0f, 1.0f);
                Use(kind);
                Bind(1);
                PxDraw(PX_PLAIN, 0);
                tab.GLTranslatef(X, 1.0f, 2.0f, 0.0f);
                cs.need = Need;
                cs.owner = NULL;
                cs.end = cs.ptr + left;
                tab.GLDrawPixels(X, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, px);
                PxDraw(PX_PLAIN, 1);
                cs.need = NULL;
                Render("pxprog-room");
                Keep(&got);
                bad = 0;
                for (y = 0; y < 4; y++)
                    for (x = 0; x < 4; x++)
                        bad += got.pic[(7 + y) * F_ + 30 + x] != 0x00ff00UL;
                CHECK(bad == 0 || Lit(got.pic + 7 * F_, 4 * F_) == 0);  /* (all of it, or gone with the frame) */
                CHECK_INT(Lit(got.pic + 22 * F_, 12 * F_), 12 * 12
                          + ((got.pic[22 * F_ + 4] != 0) ? 10 * 12 : 0));
            }
            CHECK(needs > 50);
        }
}

/* A program's draw, then the target changed, then a draw again, all in one
 * stream: the validate behind the change sends the whole state, and with it
 * SE_VAP_CNTL without the program's bit while the last draw may still run
 * (vaprule.h; Render holds every stream to it). Every way the library has
 * to change the target, and what reads or clears it. */
#define NORDER 11
static const char *const order_name[NORDER] = {
    "window-object-window", "object-object", "three-rounds", "mipmap", "mipmap-bound", "readpixels",
    "copytexsub", "respecified", "deleted", "object-deleted", "clear"
};

static void Bar(ULONG i)
{
    static const ULONG rgb[4] = { 0xff0000UL, 0x00ff00UL, 0x0000ffUL, 0xffff00UL };
    float x;

    x = (float) (4 * (i & 7));
    tab.GLBegin(X, GL_QUADS);
    Color(rgb[i & 3]);
    Quad4(x, (float) (i & 7), x + 4.0f, 8.0f + (float) i, 1);
    tab.GLEnd(X);
}

static void Order(ULONG o)
{
    static const GLuint fbt = FBTEX;
    static GLubyte px[4 * 4 * 4];
    GLuint fb2;
    ULONG i;

    fb2 = 0;
    if (o == 1)
    {
        tab.GLGenFramebuffers(X, 1, &fb2);
        tab.GLBindFramebuffer(X, GL_FRAMEBUFFER_EXT, fb2);
        tab.GLFramebufferTexture2D(X, GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, MARKTEX, 0);
        CHECK_HEX(tab.GLCheckFramebufferStatus(X, GL_FRAMEBUFFER_EXT), GL_FRAMEBUFFER_COMPLETE_EXT);
        Bind(0);
    }
    Bar(0);
    if (o == 3)
    {
        tab.GLBindTexture(X, GL_TEXTURE_2D, MARKTEX);
        tab.GLGenerateMipmap(X, GL_TEXTURE_2D);
        tab.GLBindTexture(X, GL_TEXTURE_2D, 0);
        Bar(1);
        return;
    }
    Bind(1);
    Bar(1);
    switch (o)
    {
        case 0:
            break;
        case 1:
            tab.GLBindFramebuffer(X, GL_FRAMEBUFFER_EXT, fb2);
            Bar(2);
            Bind(1);
            Bar(3);
            break;
        case 2:
            for (i = 0; i < 3; i++)
            {
                Bind(0);
                Bar(2 * i + 2);
                Bind(1);
                Bar(2 * i + 3);
            }
            break;
        case 4:
            tab.GLBindTexture(X, GL_TEXTURE_2D, MARKTEX);
            tab.GLGenerateMipmap(X, GL_TEXTURE_2D);
            tab.GLBindTexture(X, GL_TEXTURE_2D, 0);
            Bar(2);
            break;
        case 5:
            Hook_GLReadPixels(X, 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, px);
            Bar(2);
            break;
        case 6:
            tab.GLBindTexture(X, GL_TEXTURE_2D, SPRTEX);
            Hook_GLCopyTexSubImage2D(X, GL_TEXTURE_2D, 0, 0, 0, 0, 0, 2, 2);
            tab.GLBindTexture(X, GL_TEXTURE_2D, 0);
            Bar(2);
            break;
        case 7:                             /* the bound level another size: Core31_Prep finds out */
            tab.GLBindTexture(X, GL_TEXTURE_2D, FBTEX);
            tab.GLTexImage2D(X, GL_TEXTURE_2D, 0, GL_RGBA8, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            tab.GLBindTexture(X, GL_TEXTURE_2D, 0);
            Bar(2);
            CHECK_INT(core.target.width, 32);
            break;
        case 8:                             /* the bound texture gone: the window's */
            tab.GLDeleteTextures(X, 1, &fbt);
            Bar(2);
            CHECK_INT(core.target.width, W_);
            break;
        case 9:
            Hook_GLDeleteFramebuffers(X, 1, &fbo);
            Bar(2);
            CHECK_INT(core.target.width, W_);
            break;
        default:
            tab.GLClearColor(X, 0.0f, 0.0f, 0.0f, 0.0f);
            Rgltab_GLClear(X, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            Bar(2);
            break;
    }
    Bind(0);
    Bar(4);
}

static void test_binds(void)
{
    ULONG o, kind, depth;
    char name[64];

    for (depth = 0; depth < 2; depth++)
        for (o = 0; o < NORDER; o++)
            for (kind = 0; kind < 4; kind++)
            {
                with_depth = depth;
                Fresh();
                MakeFb();
                tab.MGLSetState(X, GL_DEPTH_TEST, 0);   /* (the window's Z buffer holds zeros) */
                Use(kind);
                Order(o);
                snprintf(name, sizeof(name), "binds-%s-%s", order_name[o], kind_name[kind]);
                /* (the library's own quad and its clear are the fixed function's) */
                all_prog = (kind & VP) && o != 3 && o != 4 && o != 10;
                Render(name);
                all_prog = 0;
                Keep(kind ? &got : &ref);
                CHECK(Lit(kind ? got.win : ref.win, W_ * H_) != 0);
                CHECK_INT(window_reads, 0);
                CHECK_INT(Differ(got.win, ref.win, W_ * H_) != 0 && kind, 0);
                CHECK_INT(Differ(got.pic, ref.pic, F_ * F_) != 0 && kind, 0);
            }
}

/* The framebuffer calls inside glBegin: GL_INVALID_OPERATION and nothing done
 * -- nothing in the open packet, the object bound and whole, the triangle
 * around the call drawn as without it */
#define NINSIDE 8
static const char *const inside_name[NINSIDE] = {
    "none", "delete-framebuffer", "delete-renderbuffer", "bind-framebuffer", "bind-renderbuffer", "storage",
    "texture", "renderbuffer"
};

static void Inside(ULONG i)
{
    switch (i)
    {
        case 1: Hook_GLDeleteFramebuffers(X, 1, &fbo); break;
        case 2: Hook_GLDeleteRenderbuffers(X, 1, &fb_depth); break;
        case 3: tab.GLBindFramebuffer(X, GL_FRAMEBUFFER_EXT, 0); break;
        case 4: tab.GLBindRenderbuffer(X, GL_RENDERBUFFER_EXT, 0); break;
        case 5: tab.GLRenderbufferStorage(X, GL_RENDERBUFFER_EXT, GL_DEPTH_COMPONENT16, 32, 32); break;
        case 6:
            tab.GLFramebufferTexture2D(X, GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, MARKTEX, 0);
            break;
        case 7:
            tab.GLFramebufferRenderbuffer(X, GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, 0);
            break;
        default: break;
    }
}

static void test_inside(void)
{
    ULONG kind, i, used, failed;
    ULONG *at;
    GLint n;

    for (kind = 0; kind < 4; kind++)
        for (i = 0; i < NINSIDE; i++)
        {
            failed = (ULONG) tk_fail;
            with_depth = 1;
            Fresh();
            MakeFb();
            tab.MGLSetState(X, GL_DEPTH_TEST, 0);
            Use(kind);
            Bind(1);
            tab.GLBegin(X, GL_TRIANGLES);
            Color(0xff0000UL);
            tab.GLVertex4f(X, 4.0f, 4.0f, 0.0f, 1.0f);
            tab.GLVertex4f(X, 60.0f, 4.0f, 0.0f, 1.0f);
            at = cs.ptr;
            used = core.heap.used;
            Inside(i);
            CHECK_INT(Core_GetError(&core), i ? GL_INVALID_OPERATION : GL_NO_ERROR);
            CHECK(cs.ptr == at);
            CHECK_INT(core.heap.used, used);
            CHECK(IN_BEGIN(&core));
            tab.GLVertex4f(X, 60.0f, 60.0f, 0.0f, 1.0f);
            tab.GLEnd(X);
            CHECK_INT(Core31_FboBound(&core), FBTEX);
            CHECK(Hook_GLIsFramebuffer(X, fbo));
            CHECK(Hook_GLIsRenderbuffer(X, fb_depth));
            n = 0;
            Hook_GLGetFramebufferAttachmentParameteriv(X, GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT,
                                                       GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME_EXT, &n);
            CHECK_INT(n, fb_depth);
            Hook_GLGetRenderbufferParameteriv(X, GL_RENDERBUFFER_EXT, GL_RENDERBUFFER_WIDTH_EXT, &n);
            CHECK_INT(n, F_);
            CHECK_HEX(tab.GLCheckFramebufferStatus(X, GL_FRAMEBUFFER_EXT), GL_FRAMEBUFFER_COMPLETE_EXT);
            (void) Core_GetError(&core);
            Render("inside");
            Keep(i ? &got : &ref);
            CHECK_HEX((i ? &got : &ref)->pic[10 * F_ + 50], 0xff0000UL);
            CHECK_INT(Differ((i ? &got : &ref)->pic, ref.pic, F_ * F_), 0);
            if ((ULONG) tk_fail != failed)
                printf("  inside: %s, %s: %lu checks failed\n", inside_name[i], kind_name[kind],
                       (unsigned long) tk_fail - failed);
            /* outside of it the two deletes work */
            if (i == 1 || i == 2)
            {
                Inside(i);
                CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
                CHECK_INT(i == 1 ? Hook_GLIsFramebuffer(X, fbo) : Hook_GLIsRenderbuffer(X, fb_depth), 0);
                CHECK_INT(Core31_FboBound(&core), i == 1 ? 0 : FBTEX);
            }
        }
}

static void Run(const char *name, void (*test)(void))
{
    int failed;

    failed = tk_fail;
    test();
    if (tk_fail != failed)
        printf("  %s: %d checks failed\n", name, tk_fail - failed);
}

/* --- the frame's end ------------------------------------------------------------------ */

#define NBETWEEN 5
static const char *const between_name[NBETWEEN] = { "at-once", "matrix", "lights", "off", "twice" };

/* what a program does between its last draw and the swap */
static void Between(ULONG i)
{
    switch (i)
    {
        case 1:                             /* the next frame's matrices, early */
            tab.GLLoadIdentity(X);
            tab.GLTranslatef(X, 4.0f, 2.0f, 0.0f);
            break;
        case 2:
            tab.MGLSetState(X, GL_LIGHTING, 1);
            tab.MGLSetState(X, GL_LIGHT0, 1);
            tab.GLTranslatef(X, 4.0f, 2.0f, 0.0f);
            tab.MGLSetState(X, GL_LIGHTING, 0);
            break;
        case 3:                             /* the program off: the table is the library's again */
            VProg_Enable(&core, 0);
            VProg_FsEnable(&core, 0);
            tab.GLTranslatef(X, 4.0f, 2.0f, 0.0f);
            break;
        default:
            break;
    }
}

/* Three frames, swapped by mglSwitchDisplay as the task's table has it and by
 * glutSwapBuffers: the same dwords. Until 2026-12-27 glutSwapBuffers went to
 * the library's own function: SE_VAP_CNTL behind a program's draw without the
 * flush, and the matrices of "matrix" while the program was on (HeldRule) */
static void test_swap(void)
{
    static ULONG first[20000];
    ULONG kind, i, glut, frame, n, was;
    char name[64];

    n = 0;
    for (kind = 0; kind < 4; kind++)
        for (i = 0; i < NBETWEEN; i++)
            for (glut = 0; glut < 2; glut++)
            {
                snprintf(name, sizeof(name), "swap-%s-%s-%s", glut ? "glut" : "table", kind_name[kind],
                         between_name[i]);
                Fresh();
                Hook_GLUTInitDisplayMode(GLUT_DOUBLE | GLUT_DEPTH);
                Hook_GLUTInitWindowSize(W_, H_);
                (void) Hook_GLUTCreateWindow("swap");       /* (the first time: one window a program) */
                Use(kind);
                was = presents;
                for (frame = 0; frame < 3; frame++)
                {
                    tab.GLClear(X, GL_COLOR_BUFFER_BIT);
                    B_Marks();
                    Between(i);
                    if (glut)
                        Hook_GLUTSwapBuffers();
                    else
                        tab.MGLSwitchDisplay(X);
                    if (i == 4 && glut)
                        Hook_GLUTSwapBuffers();
                    else if (i == 4)
                        tab.MGLSwitchDisplay(X);
                    if (i == 3)
                        Use(kind);
                }
                B_Marks();
                CHECK_INT(presents - was, i == 4 ? 6 : 3);
                Render(name);
                Keep(glut ? &got : &ref);
                CHECK(Lit((glut ? &got : &ref)->win, W_ * H_) > 100);
                if (!glut)
                {
                    n = (ULONG) (cs.ptr - stream);
                    CHECK(n <= sizeof(first) / 4);
                    memcpy(first, stream, n * 4);
                    continue;
                }
                Same(&got, &ref, name);
                CHECK_INT(cs.ptr - stream, n);
                CHECK_INT(memcmp(first, stream, n * 4), 0);
            }
}

/* --- glDrawElements without a lock ------------------------------------------------- */

#define EN 90
static GLfloat ev[40][3];
static GLubyte ec[40][4];
static GLushort ei[EN];

typedef void (*SlotFn)(GLcontext, GLenum, GLsizei, GLenum, const GLvoid *);

enum { E_NONE, E_LOGICOP, E_STIPPLE, E_PLANE, E_SELECTED, E_BLENDED, E_VP, E_FS, E_BOTH, E_REFUSED, E_LINES,
       E_BUFFER, E_LIGHT, E_TEXR, E_LIT, E_FOG, NESTATE };
#define EFOG_DRAWS   5                  /* EDraw's under a lock of their own */
#define EFOG_CHANGES 6                  /* ... and what had another fog than the draw before (fogrule.h) */

static void EState(ULONG i)
{
    GLuint b;

    if (i >= E_LOGICOP && i <= E_BLENDED)
        Other(i - E_LOGICOP);
    else if (i >= E_VP && i <= E_BOTH)
        Use(i == E_VP ? VP : i == E_FS ? FS : BOTH);
    else if (i == E_REFUSED)
    {
        Use(VP);
        VProg_Bind(&core, NULL);
    }
    else if (i == E_LINES)
        tab.GLPolygonMode(X, GL_FRONT_AND_BACK, GL_LINE);
    else if (i == E_BUFFER)
    {
        tab.GLGenBuffers(X, 1, &b);
        tab.GLBindBuffer(X, GL_ELEMENT_ARRAY_BUFFER, b);
        tab.GLBufferData(X, GL_ELEMENT_ARRAY_BUFFER, sizeof(ei), ei, GL_STATIC_DRAW);
    }
    else if (i == E_LIGHT)
        Rgltab_Arm(&core);                  /* armed, nothing on */
    else if (i == E_TEXR)
    {
        core31_tex_r = V31_TexR;            /* a cube map was on */
        tab.MGLSetState(X, GL_TEXTURE_CUBE_MAP, 1);
        tab.MGLSetState(X, GL_TEXTURE_CUBE_MAP, 0);
        core31_tex_r = NULL;
        CHECK_INT(rgl.tab_hooks & ~0x20UL, 128);        /* (32: the framebuffer object) */
    }
    else if (i == E_LIT)
    {
        Rgltab_Arm(&core);
        tab.MGLSetState(X, GL_LIGHTING, 1);
        tab.MGLSetState(X, GL_LIGHT0, 1);
        CHECK_INT(rgl.tab_hooks & ~0x20UL, 1);
    }
    else if (i == E_FOG)
        tab.MGLSetState(X, GL_FOG, 1);
}

/* single vertices' groups, or none: an array draw goes as with none of them */
static ULONG EPlain(ULONG state)
{
    return state == E_NONE || state == E_LIGHT || state == E_TEXR || state == E_LIT || state == E_FOG;
}

/* glTexCoord2f's slot (rgl31.c V31_TexR): a glDisable of a cube map or a 3D
 * texture with none ever on leaves the table alone (until 2026-12-27 it took
 * the wrapper for good: GLBench's reset, 0.6 us a call); from the first
 * glEnable on, r is set to 0, and it stays so when the target goes off */
static void test_texr(void)
{
    static const GLenum target[2] = { GL_TEXTURE_CUBE_MAP, GL_TEXTURE_3D };
    ULONG i, k, armed;

    for (i = 0; i < 2; i++)
        for (armed = 0; armed < 2; armed++)
        {
            with_depth = 0;
            Fresh();
            core31_tex_r = V31_TexR;                    /* (rgl.c) */
            if (armed)
                Rgltab_Arm(&core);
            for (k = 0; k < 2; k++)
            {
                tab.MGLSetState(X, target[k], 0);
                CHECK_INT(rgl.tab_hooks, 0);
                CHECK_INT(rgl.tab_armed, armed);
                CHECK_INT(core31_tab_used, 0);
                CHECK(tab.GLTexCoord2f == Hook_GLTexCoord2f);
            }
            core.cur_r[0] = 0.5f;                       /* glTexCoord3f's */
            tab.GLTexCoord2f(X, 0.0f, 0.0f);
            CHECK(core.cur_r[0] == 0.5f);               /* (nothing reads it) */
            tab.MGLSetState(X, target[i], 1);
            for (k = 0; k < 3; k++)
            {
                CHECK_INT(rgl.tab_hooks, 128);
                CHECK(tab.GLTexCoord2f != Hook_GLTexCoord2f);
                core.cur_r[0] = 0.5f;
                tab.GLTexCoord2f(X, 0.0f, 0.0f);
                CHECK(core.cur_r[0] == 0.0f);
                if (k < 2)
                    tab.MGLSetState(X, target[k ? !i : i], 0);      /* off, and the other one off */
            }
            /* a glTexCoord3f and a glTexCoord2f while it is off: 0 at the next cube map */
            tab.MGLSetState(X, target[i], 1);
            CHECK(core.cur_r[0] == 0.0f);
            tab.MGLSetState(X, target[i], 0);
            core31_tex_r = NULL;
            CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        }
}

static void EArrays(void)
{
    ULONG i;

    for (i = 0; i < 40; i++)
    {
        ev[i][0] = (float) ((i * 23) % 60) + 1.0f;
        ev[i][1] = (float) ((i * 37) % 57) + 2.0f;
        ev[i][2] = (float) (i % 5) * 2.0f;
        ec[i][0] = (GLubyte) (i * 40);
        ec[i][1] = (GLubyte) (255 - i * 6);
        ec[i][2] = (GLubyte) (i * 91);
        ec[i][3] = 255;
    }
    for (i = 0; i < EN; i++)
        ei[i] = (GLushort) ((i * 17 + i / 7) % 40);
    tab.GLVertexPointer(X, 3, GL_FLOAT, 0, ev);
    tab.GLEnableClientState(X, GL_VERTEX_ARRAY);
    tab.GLColorPointer(X, 4, GL_UNSIGNED_BYTE, 0, ec);
    tab.GLEnableClientState(X, GL_COLOR_ARRAY);
}

/* the context, a state, the framebuffer or the window. on 1: locks of its
 * own; 2: a list too short for one, which the hook sends straight on */
static void EStart(ULONG state, ULONG in_fb, ULONG on)
{
    with_depth = 1;
    Fresh();
    core_autoix_ask = NULL;
    core_autoix_fixed = (on == 1) ? 121 : 0xffffffffUL;
    CHECK_INT(core_autoix_least, 0);                    /* the context before ended */
    core_autoix_least = (on == 2) ? EN + 1 : 0;
    EArrays();
    MakeFb();
    if (in_fb)
        Bind(1);
    EState(state);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void EDraw(ULONG state)
{
    static GLfloat col[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
    ULONG i;

    tab.GLDrawElements(X, GL_TRIANGLES, EN, GL_UNSIGNED_SHORT, state == E_BUFFER ? NULL : (const GLvoid *) ei);
    for (i = 0; state == E_FOG && i < EFOG_DRAWS - 1; i++)
    {
        if (i == 0)
            tab.GLFogfv(X, GL_FOG_COLOR, col);
        else if (i == 1)
            tab.GLClear(X, GL_COLOR_BUFFER_BIT);
        else
            tab.MGLSetState(X, GL_FOG, (GLboolean) (i == 3));
        tab.GLDrawElements(X, GL_TRIANGLES, EN, GL_UNSIGNED_SHORT, ei);
    }
    CHECK_INT(Core_GetError(&core), state == E_REFUSED ? GL_INVALID_OPERATION : GL_NO_ERROR);
    CHECK_INT(core.lock_count, 0);
    /* on from the last index's colour */
    tab.GLDisableClientState(X, GL_COLOR_ARRAY);
    if (state != E_REFUSED && state != E_BLENDED)
    {
        tab.GLBegin(X, GL_TRIANGLES);
        tab.GLVertex4f(X, 30.0f, 30.0f, 9.0f, 1.0f);
        tab.GLVertex4f(X, 60.0f, 30.0f, 9.0f, 1.0f);
        tab.GLVertex4f(X, 30.0f, 60.0f, 9.0f, 1.0f);
        tab.GLEnd(X);
    }
    tab.GLEnableClientState(X, GL_COLOR_ARRAY);
}

static void EShoot(struct Shot *s, ULONG state, const char *name)
{
    ULONG n;

    unlisted = state == E_STIPPLE;
    n = fog_changes;
    Render(name);
    CHECK_INT(fog_changes - n, state == E_FOG ? EFOG_CHANGES : 0);
    unlisted = 0;
    Keep(s);
}

/* the slot up to 0.76: what the table holds while the program has its locks */
static void EOld(ULONG state, ULONG in_fb, const char *name)
{
    SlotFn f;

    f = tab.GLDrawElements;
    if (f == Hook_GLDrawElements || verbose)
        printf("  %s: the table has %s\n", name, f == Hook_GLDrawElements ? "still the hook"
               : f == RglHook_GLDrawElements ? "the library's" : f == Rgltab_DrawElementsNoEbo ? "X31's" : "another");
    CHECK(f != Hook_GLDrawElements);
    if (state == E_BUFFER)
        CHECK(f == V31_Ebo_GLDrawElements);
    else if (state == E_BLENDED)
        CHECK(f != RglHook_GLDrawElements && f != Rgltab_DrawElementsNoEbo);
    else if (in_fb || (state >= E_LOGICOP && state <= E_SELECTED))   /* (core31.c ActiveOf) */
        CHECK(f == Rgltab_DrawElementsNoEbo);
    else if (EPlain(state))
        CHECK(f == RglHook_GLDrawElements);
    else
        CHECK(f != RglHook_GLDrawElements && f != Rgltab_DrawElementsNoEbo);    /* the VP or the PM group's */
}

static void test_elements(void)
{
    static struct Rgl two;
    static const char *const ename[NESTATE] = { "none", "logicop", "stipple", "plane", "selected", "blended", "vp",
                                                "fs", "both", "refused", "lines", "buffer", "armed", "texr", "lit",
                                                "fog" };
    ULONG state, in_fb, n, own, when;
    char name[96];

    for (state = 0; state < NESTATE; state++)
        for (in_fb = 0; in_fb < 2; in_fb++)
        {
            snprintf(name, sizeof(name), "elements-%s%s", ename[state], in_fb ? "-fb" : "");
            EStart(state, in_fb, 0);
            EDraw(state);
            CHECK_INT(core.stat_lock_draws, state == E_BUFFER);
            EShoot(&ref, state, name);
            if (state != E_REFUSED)
                CHECK(Lit(in_fb ? ref.pic : ref.win, in_fb ? F_ * F_ : W_ * H_) > 100);
            /* its own lock, wherever a lock is worth one */
            EStart(state, in_fb, 1);
            own = state != E_BLENDED && state != E_BUFFER;
            CHECK((tab.GLDrawElements == Hook_GLDrawElements) == own);
            n = forbids;
            EDraw(state);
            CHECK_INT(core.stat_lock_draws, state == E_FOG ? EFOG_DRAWS : state != E_BLENDED && state != E_REFUSED
                                            && state != E_LINES && state != E_LIT);
            if (EPlain(state) && !in_fb)
                CHECK_INT(forbids, n);                  /* no group of rgltable.c's asked for */
            EShoot(&got, state, name);
            Same(&got, &ref, name);
            /* too short to ask: the same draw, whatever is on */
            EStart(state, in_fb, 2);
            CHECK((tab.GLDrawElements == Hook_GLDrawElements) == own);
            n = forbids;
            EDraw(state);
            CHECK_INT(core.stat_lock_draws, state == E_BUFFER);
            if (own)
                CHECK((forbids == n) == (EPlain(state) && !in_fb));
            EShoot(&got, state, name);
            Same(&got, &ref, name);
            Hook_GLDrawElements(NULL, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, ei);  /* no context: nothing */
            Hook_GLDrawElements(NULL, GL_TRIANGLES, EN + 1, GL_UNSIGNED_SHORT, ei);
            /* the first glLockArrays, before the state or in it: the hook is
             * gone and stays away, the locked draw is what it was */
            for (when = 0; when < 2; when++)
            {
                EStart(when ? state : E_NONE, when ? in_fb : 0, 1);
                tab.GLLockArrays(X, 0, 40);
                if (when)
                    EOld(state, in_fb, name);
                tab.GLUnlockArrays(X);
                if (!when)
                {
                    if (in_fb)
                        Bind(1);
                    EState(state);
                }
                EOld(state, in_fb, name);
                n = core.stat_lock_draws;
                EDraw(state);
                CHECK_INT(core.stat_lock_draws, n + (state == E_BUFFER));   /* unlocked: the old way */
                EShoot(&got, state, name);
                Same(&got, &ref, name);
                /* the states away again */
                VProg_Enable(&core, 0);
                VProg_FsEnable(&core, 0);
                tab.GLPolygonMode(X, GL_FRONT_AND_BACK, GL_FILL);
                Bind(0);
                CHECK(tab.GLDrawElements != Hook_GLDrawElements);
                /* the context's end */
                VProg_Free(&core);
                Hook_MGLDeleteContext(X);
                CHECK(rgl_list == NULL);
                CHECK(tab.GLDrawElements == Hook_GLDrawElements);
                Core_Free(&core);
            }
            /* a list being made: array draws run at once, as ever */
            EStart(state, in_fb, 1);
            tab.GLNewList(X, 7, GL_COMPILE);
            tab.GLLockArrays(X, 0, 40);
            CHECK(tab.GLDrawElements != Hook_GLDrawElements);
            tab.GLUnlockArrays(X);
            tab.GLEndList(X);
            EOld(state, in_fb, name);
        }
    /* two contexts of the task: the other one's locks keep the hook out, its
     * groups stay in; another task's do neither */
    for (when = 0; when < 4; when++)
    {
        EStart(E_NONE, 0, 1);
        memset(&two, 0, sizeof(two));
        two.owner = (when == 1) ? (struct Task *) (void *) &task_other : FindTask(NULL);
        two.split_min = (when < 2) ? 5 : 0;
        ((struct Core *) (void *) &two)->pm_mask = (when == 2);
        two.tab_armed = (when >= 2);
        two.tab_table = (when >= 2) ? &tab : NULL;
        two.tab_hooks = (when == 2) ? 2 : (when == 3) ? 129 : 0;     /* 3: lit, single vertices' groups */
        rgl.next = &two;
        if (when < 2)
        {
            Use(VP);                                    /* arms, asks */
            VProg_Enable(&core, 0);
            CHECK(tab.GLDrawElements == (when ? Hook_GLDrawElements : RglHook_GLDrawElements));
            VProg_Free(&core);
            Hook_MGLDeleteContext(X);
            CHECK(tab.GLDrawElements == (when ? Hook_GLDrawElements : RglHook_GLDrawElements));
            Core_Free(&core);
        }
        else
        {
            CHECK(tab.GLDrawElements == Hook_GLDrawElements);
            tab.GLLockArrays(X, 0, 40);                 /* not armed itself */
            CHECK(tab.GLDrawElements == (when == 2 ? Rgltab_DrawElementsNoEbo : RglHook_GLDrawElements));
            tab.GLUnlockArrays(X);
            VProg_Free(&core);
            Hook_MGLDeleteContext(X);
            Core_Free(&core);
        }
        rgl_list = NULL;
    }
    core_autoix_fixed = 0;
    core_autoix_least = 0;
}

int main(int argc, char **argv)
{
    (void) argv;
    verbose = argc > 1;
    if ((size_t) &T_GLBegin >> 32 != 0)
    {
        printf("test_fbolist: this program's code lies above 4 GB, a list cannot keep it: not run\n");
        return 0;
    }
    vram = (ULONG *) malloc(VRAM_SIZE);
    if (vram == NULL)
        return 1;
    LoadPrograms();
    Run("marks", test_marks);
    Run("lists", test_lists);
    Run("window", test_window);
    Run("quiet", test_quiet);
    Run("others", test_others);
    Run("sprites", test_sprites);
    Run("culling", test_culling);
    Run("refused", test_refused);
    Run("inbegin", test_inbegin);
    Run("room", test_room);
    Run("pixels", test_pixels);
    Run("pxprog", test_pxprog);
    Run("binds", test_binds);
    Run("inside", test_inside);
    Run("swap", test_swap);
    Run("texr", test_texr);
    Run("elements", test_elements);
    free(vram);
    return tk_done("test_fbolist");
}
