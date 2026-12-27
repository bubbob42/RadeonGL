/*
 * test_ss.c -- supersampling as the program sees it (2026-12-27): the same
 * calls without it, with 1x2 and with 2x2, through the library's own
 * lib/rglss.c, rglread.c, rgl31.c and rglglut.c. What a program sets and asks
 * for in window pixels is in ITS pixels in all three, and the picture, the
 * back buffer averaged as the present does it, is the one drawn without
 * supersampling (every edge below lies on a pixel's edge).
 *
 *   state    glViewport, glScissor, glLineWidth, glPointSize and what glGet says
 *   sizes    glutGet's and glutGameModeGet's window
 *   object   a framebuffer object, whose pixels are never doubled: the state
 *            set before the bind, in it, and after it
 *   mipmaps  glGenerateMipmapEXT leaves the viewport as it was
 *   pixels   the raster position, glDrawPixels, glPixelZoom, glBitmap
 *   read     glReadPixels, partly outside the window too
 *   copy     glCopyTexImage2D, glCopyTexSubImage2D
 *   shot     mglWriteShotPPM's file
 *   stipple  glPolygonStipple's pattern on the card
 *   resize   mglResizeContext to twice the size, to another supersampling
 *   sprites  a vertex program's point sizes: window, object, resize
 *   accum    glAccum, the accumulation buffer's clear, both in a scissor box
 *
 * And in the same three set-ups the pixel store (glPixelStorei), which
 * describes the program's images: applied to those once, to the library's
 * own never, and afterwards what the program set (Hostile, Kept).
 *
 *   accstore glAccum
 *   cpystore glCopyTexImage2D, glCopyTexSubImage2D into every way a texture is stored
 *   imgstore every format and type glTexImage2D takes, glTexSubImage2D, glTexImage3D and
 *            glTexSubImage3D, glDrawPixels: the program's image once
 *   mipstore gluBuild2DMipmaps: the program's image once, its own levels not; an image
 *            larger than any texture too
 *   bitstore glBitmap; glPolygonStipple and glGetPolygonStipple
 *   palstore an index image, and again when its palette changes
 *   rdstore  glReadPixels: the program's memory once, nothing beside it;
 *            mglWriteShotPPM, glCompressedTexImage2D and glCompressedTexSubImage2D,
 *            glGenerateMipmapEXT: not at all
 *
 * The card is r200sim.c: the back buffer sits at the start of the pretended
 * video RAM, and p96LockBitMap gives a copy of it in the chip's byte order.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/Picasso96.h>
#include <libraries/minigl_dispatch.h>
#include <mgl/glut.h>
#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglint.h"
#include "rgltable.h"
#include "rglglut.h"
#include "rglprog.h"
#include "cardflip.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "sprite.h"
#include "texlost.h"
#include "r200reg.h"
#include "r200sim.h"
#include "vp_sprite.h"

#define W_          64              /* the screen, and what the program knows */
#define H_          48
#define F_          32              /* a framebuffer object's texture: 32 x 32 */
#define FBTEX       40
#define MIPTEX      41              /* 8 x 8, one colour */
#define COPYTEX     42
#define TEXELS      16384           /* a texture's bytes at most (Texels) */
#define COLOR_GPU   0x00000000UL    /* (FrameBase: the bitmap's first 4 KB boundary) */
#define DEPTH_GPU   0x00040000UL
#define TEX_GPU     0x00100000UL
#define TEX_SIZE    0x00300000UL
#define VRAM_SIZE   0x00400000UL

static ULONG stream[200000];
static ULONG *vram;
static struct Rgl rgl;              /* the context: its core first */
#define core (rgl.core)
#define X ((GLcontext) &rgl)
static struct R2Cs cs;
static struct Sim sim;
static ULONG *ran;                  /* the stream the card has run so far */
static MGLDispatchTable tab;
static ULONG rx, ry;                /* the back buffer's factors now */
static ULONG shots;                 /* pictures compared since this set-up began */
static int verbose;

/* the three set-ups: off is what the other two must look like */
#define NMODE 3
static const ULONG mode_rx[NMODE] = { 1, 1, 2 };
static const ULONG mode_ry[NMODE] = { 1, 2, 2 };
static const char *const mode_name[NMODE] = { "off", "1x2", "2x2" };

static ULONG setup = NMODE;

/* --- the card ------------------------------------------------------------------------- */

struct Library *P96Base = (struct Library *) &sim;
struct IntuitionBase *IntuitionBase;
static struct BitMap target_bm;
static UBYTE shown[2 * W_ * 2 * H_ * 4];    /* the locked bitmap */

static void Draw(void)
{
    CHECK_INT(cs.error, R2_OK);
    Sim_Run(&sim, ran, (ULONG) (cs.ptr - ran));
    ran = cs.ptr;
    CHECK_INT(sim.unsupported, 0);
}

static ULONG Pixel(ULONG x, ULONG y)        /* the back buffer's, y from the bottom */
{
    return Sim_Pixel(&sim, COLOR_GPU, rgl.rad.pitch, R_COLOR_FORMAT_ARGB8888, x, rgl.rad.height - 1 - y);
}

void Card_Obtain(void) { }
void Card_Release(void) { }
LONG Card_WaitIdle(struct Card *k) { (void) k; Draw(); return 0; }

LONG p96LockBitMap(struct BitMap *bm, UBYTE *ri, ULONG size)
{
    struct RenderInfo *i;
    ULONG x, y, v;
    UBYTE *p;

    (void) size;
    CHECK(bm == &target_bm);
    CHECK_INT(bm->locks, 0);
    bm->locks++;
    for (y = 0; y < rgl.rad.height; y++)
        for (x = 0; x < rgl.rad.pitch; x++)
        {
            v = Sim_Pixel(&sim, COLOR_GPU, rgl.rad.pitch, R_COLOR_FORMAT_ARGB8888, x, y);
            p = shown + (y * rgl.rad.pitch + x) * 4;
            p[0] = (UBYTE) v; p[1] = (UBYTE) (v >> 8); p[2] = (UBYTE) (v >> 16); p[3] = 255;
        }
    i = (struct RenderInfo *) (void *) ri;
    i->Memory = shown;
    i->BytesPerRow = (WORD) (rgl.rad.pitch * 4);
    i->RGBFormat = 0;
    return 1;
}

void p96UnlockBitMap(struct BitMap *bm, LONG lock) { if (lock != 0) bm->locks--; }
ULONG p96GetBitMapAttr(struct BitMap *bm, ULONG attr) { (void) bm; return attr == P96BMA_ISONBOARD; }
void p96GetBoardDataTagList(ULONG board, struct TagItem *t) { (void) board; (void) t; }

/* --- exec, dos, and what the library's other objects have --------------------------------- */

GLcontext Rgl_CurrentContext;
struct Rgl *rgl_list;
const char Back_IdString[] = "";

static ULONG no_mem;                        /* n: the n-th AllocVec from now has none */

APTR AllocVec(ULONG size, ULONG flags)
{
    APTR p;

    if (no_mem != 0 && --no_mem == 0)
        return NULL;
    p = malloc(size);
    if (p != NULL)
        memset(p, (flags & MEMF_CLEAR) ? 0 : 0xa5, size);   /* what it held before is seen */
    return p;
}
void FreeVec(APTR mem) { free(mem); }
APTR AllocMem(ULONG size, ULONG flags) { return AllocVec(size, flags); }
void CopyMem(const void *from, void *to, ULONG size) { memcpy(to, from, size); }
void Forbid(void) { }
void Permit(void) { }
static struct Task task_me;
struct Task *FindTask(STRPTR name) { (void) name; return &task_me; }
struct MsgPort *FindPort(STRPTR name) { (void) name; return NULL; }
LONG EasyRequest(struct Window *w, struct EasyStruct *es, ULONG *idcmp, ...) { (void) w; (void) es; (void) idcmp; return 0; }
void CurrentTime(ULONG *s, ULONG *us) { *s = 1; *us = 0; }
void SetWindowTitles(struct Window *w, UBYTE *title, UBYTE *screen) { (void) w; (void) title; (void) screen; }
LONG GetVar(STRPTR name, STRPTR buf, LONG size, LONG flags) { (void) name; (void) buf; (void) size; (void) flags; return -1; }

static UBYTE file[W_ * H_ * 4 * 3 + 64];    /* the one a shot goes into */
static ULONG file_len;
BPTR Open(STRPTR name, LONG mode) { (void) name; CHECK_INT(mode, MODE_NEWFILE); file_len = 0; return 1; }
LONG Close(BPTR fh) { (void) fh; return 1; }
LONG Write(BPTR fh, const void *buf, LONG n)
{
    (void) fh;
    CHECK(file_len + (ULONG) n <= sizeof(file));
    memcpy(file + file_len, buf, (size_t) n);
    file_len += (ULONG) n;
    return n;
}

MGLDispatchTable *Shell_TaskTable(void) { return &tab; }
struct Core *Rglc_TaskCore(void) { return &core; }
void Rgl_ViewsAttachBase(struct Rgl *r) { (void) r; }
ULONG GetVPModeID(struct ViewPort *vp) { (void) vp; return 0; }
void CardFlip_LogBase(struct LogOut *f, struct Card *k) { (void) f; (void) k; }
void CardFlip_OpenBase(struct Card *k) { (void) k; }
BOOL CardFlip_ChangedBase(struct Card *k) { (void) k; return FALSE; }     /* the buffering wish: the same */
void Port_Refused(struct Rgl *r, ULONG n) { (void) r; (void) n; }
ULONG Port_List(char *out, ULONG len, ULONG *other) { (void) out; (void) len; *other = 0; return 0; }
void Rgl_VramLine(struct Rgl *r) { (void) r; }
void Card_BoardMem(struct Card *k, ULONG *total, ULONG *left, ULONG *largest) { (void) k; *total = *left = *largest = 0; }
void Rgldl_FreeBase(struct Rgl *r);
void Rgl_DeleteContext(GLcontext context)
{
    rgl_list = NULL;                        /* rgl.c: off the list, then freed */
    Rgldl_FreeBase((struct Rgl *) context);
}
static const struct RglProgIface no_programs;
const struct RglProgIface *RglProg_IfaceBase(void) { return &no_programs; }

/* --- the slots, and what they stand in front of (rgl.c, rgllight.c, rglcompat.c) ----------- */

void RglHook_GLViewport(GLcontext x, GLint a, GLint b, GLsizei w, GLsizei h) { (void) x; Core_Viewport(&core, a, b, (LONG) w, (LONG) h); }
void RglHook_GLScissor(GLcontext x, GLint a, GLint b, GLsizei w, GLsizei h) { (void) x; Core_Scissor(&core, a, b, (LONG) w, (LONG) h); }
void RglHook_GLLineWidth(GLcontext x, GLfloat w) { (void) x; Core_LineWidth(&core, w); }
void RglHook_GLPointSize(GLcontext x, GLfloat s) { (void) x; Core_PointSize(&core, s); }
void Rglc_GetFloatvBase(struct Core *c, ULONG pname, float *out) { Core_GetFloatvX(c, pname, out); }
void Rglc_GetIntegervBase(struct Core *c, ULONG pname, LONG *out) { Core_GetIntegervX(c, pname, out); }
void RglHook_GLGetFloatv(GLcontext x, GLenum pname, GLfloat *v) { (void) x; Rglc_GetFloatv(&core, pname, v); }
void RglHook_GLGetIntegerv(GLcontext x, GLenum pname, GLint *v) { (void) x; Rglc_GetIntegerv(&core, pname, v); }

static void T_GLBegin(GLcontext x, GLenum m) { (void) x; Core_Begin(&core, m); }
static void T_GLEnd(GLcontext x) { (void) x; Core_End(&core); }
static void T_GLVertex4f(GLcontext x, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { (void) x; Core_Vertex4f(&core, a, b, c, d); }
static void T_GLColor4f(GLcontext x, GLfloat r, GLfloat g, GLfloat b, GLfloat a) { (void) x; Core_Color4f(&core, r, g, b, a); }
static void T_GLTexCoord2f(GLcontext x, GLfloat s, GLfloat t) { (void) x; Core_TexCoord2f(&core, s, t); }
static void T_GLMatrixMode(GLcontext x, GLenum m) { (void) x; Core_MatrixMode(&core, m); }
static void T_GLLoadIdentity(GLcontext x) { (void) x; Core_LoadIdentity(&core); }
static void T_GLPushMatrix(GLcontext x) { (void) x; Core_PushMatrix(&core); }
static void T_GLPopMatrix(GLcontext x) { (void) x; Core_PopMatrix(&core); }
static void T_GLOrtho(GLcontext x, GLdouble l, GLdouble r, GLdouble b, GLdouble t, GLdouble n, GLdouble f) { (void) x; Core_Ortho(&core, l, r, b, t, n, f); }
static void T_GLBindTexture(GLcontext x, GLenum t, GLuint n) { (void) x; Core_BindTexture(&core, t, n); }
static void T_GLTexEnvi(GLcontext x, GLenum t, GLenum p, GLint v) { (void) x; Core_TexEnvi(&core, t, p, v); }
static void T_GLTexParameteri(GLcontext x, GLenum t, GLenum p, GLint v) { (void) x; Core_TexParameteri(&core, t, p, v); }
static void T_GLActiveTextureARB(GLcontext x, GLenum u) { (void) x; Core_ActiveTexture(&core, u); }
static void T_GLAlphaFunc(GLcontext x, GLenum f, GLclampf r) { (void) x; Core_AlphaFunc(&core, f, r); }
static void T_GLPixelStorei(GLcontext x, GLenum p, GLint v) { (void) x; Core_PixelStore(&core, p, v); }
static void T_MGLSetState(GLcontext x, GLenum cap, GLboolean on) { (void) x; Core_Enable(&core, cap, on); }
static GLboolean T_GLIsEnabled(GLcontext x, GLenum c) { (void) x; return (GLboolean) Core_IsEnabled(&core, c); }
static void T_GLClear(GLcontext x, GLbitfield m) { (void) x; Core_Clear(&core, (ULONG) m); }
void RglHook_GLDrawElements(GLcontext x, GLenum m, GLsizei n, GLenum t, const GLvoid *i) { (void) x; Core_DrawElements(&core, m, (LONG) n, t, i); }
static void T_GLClearColor(GLcontext x, GLclampf r, GLclampf g, GLclampf b, GLclampf a) { (void) x; Core_ClearColor(&core, r, g, b, a); }
void RglHook_GLTexImage2D(GLcontext x, GLenum t, GLint l, GLint i, GLsizei w, GLsizei h, GLint b, GLenum f, GLenum ty, const GLvoid *p)
{
    (void) x;
    Core_TexImage2DX(&core, t, l, i, (LONG) w, (LONG) h, b, f, ty, p);
}
void RglHook_GLColorTable(GLcontext x, GLenum t, GLenum i, GLint w, GLenum f, GLenum ty, GLvoid *p)
{
    (void) x;
    Core_ColorTable(&core, t, i, (LONG) w, f, ty, p);
}
void RglHook_GLTexSubImage2D(GLcontext x, GLenum t, GLint l, GLint a, GLint b, GLsizei w, GLsizei h, GLenum f, GLenum ty, const GLvoid *p)
{
    (void) x;
    Core_TexSubImage2DX(&core, t, l, a, b, (LONG) w, (LONG) h, f, ty, p);
}
GLint RglHook_GLUBuild2DMipmaps(GLcontext x, GLenum t, GLint i, GLsizei w, GLsizei h, GLenum f, GLenum ty, const GLvoid *p)
{
    (void) x;
    return (GLint) Core_Build2DMipmaps(&core, t, i, (LONG) w, (LONG) h, f, ty, p);
}

/* what rglglut.c asks of rgl.c: this file's one context is GLUT's */
static ULONG windowed;
void RglMake_ChooseWindowMode(GLboolean flag) { windowed = flag; }
void Hook_mglChoosePixelDepth(int depth) { (void) depth; }
void *Hook_MGLGetWindowHandle(GLcontext x) { (void) x; return NULL; }
void *RglMake_Context(int x, int y, int w, int h) { (void) x; (void) y; (void) w; (void) h; return X; }

const MGLDispatchTable MiniGLDispatchTable =
{
    .currentContext = &Rgl_CurrentContext,
    .GLBegin = T_GLBegin, .GLEnd = T_GLEnd, .GLVertex4f = T_GLVertex4f, .GLColor4f = T_GLColor4f,
    .GLTexCoord2f = T_GLTexCoord2f, .GLMatrixMode = T_GLMatrixMode, .GLLoadIdentity = T_GLLoadIdentity,
    .GLPushMatrix = T_GLPushMatrix, .GLPopMatrix = T_GLPopMatrix, .GLOrtho = T_GLOrtho,
    .GLBindTexture = T_GLBindTexture, .GLTexEnvi = T_GLTexEnvi, .GLTexParameteri = T_GLTexParameteri,
    .GLActiveTextureARB = T_GLActiveTextureARB, .GLAlphaFunc = T_GLAlphaFunc, .GLPixelStorei = T_GLPixelStorei,
    .MGLSetState = T_MGLSetState, .GLIsEnabled = T_GLIsEnabled, .GLClear = T_GLClear, .GLClearColor = T_GLClearColor,
    /* the library's own */
    .GLTexImage2D = Hook_GLTexImage2D, .GLTexSubImage2D = Hook_GLTexSubImage2D,
    .GLColorTable = Hook_GLColorTable, .GLUBuild2DMipmaps = Hook_GLUBuild2DMipmaps, .GLTexImage3D = Hook_GLTexImage3D, .GLTexSubImage3D = Hook_GLTexSubImage3D,
    .GLViewport = Hook_GLViewport, .GLScissor = Hook_GLScissor, .GLLineWidth = Hook_GLLineWidth,
    .GLPointSize = Hook_GLPointSize, .GLGetFloatv = Hook_GLGetFloatv, .GLGetIntegerv = Hook_GLGetIntegerv,
    .GLGenFramebuffers = Hook_GLGenFramebuffers, .GLBindFramebuffer = Hook_GLBindFramebuffer,
    .GLFramebufferTexture2D = Hook_GLFramebufferTexture2D,
    .GLCheckFramebufferStatus = Hook_GLCheckFramebufferStatus, .GLGenerateMipmap = Hook_GLGenerateMipmap,
    .GLRasterPos4f = Hook_GLRasterPos4f, .GLPixelZoom = Hook_GLPixelZoom, .GLDrawPixels = Hook_GLDrawPixels,
    .GLBitmap = Hook_GLBitmap, .GLReadPixels = Hook_GLReadPixels,
    .GLPolygonStipple = Hook_GLPolygonStipple, .GLGetPolygonStipple = Hook_GLGetPolygonStipple,
    .GLAccum = Hook_GLAccum, .GLClearAccum = Hook_GLClearAccum,
    .MGLWriteShotPPM = Hook_MGLWriteShotPPM,
    .GLCopyTexImage2D = Hook_GLCopyTexImage2D, .GLCopyTexSubImage2D = Hook_GLCopyTexSubImage2D
};

/* --- the resize: rgl.c Rgl_ResizeContext and card.c CardResize, as far as sizes go --------- */

static ULONG next_rx, next_ry;              /* RadeonGLSupersample at the next open */
static ULONG reopened;

static void Open_(struct Card *k, ULONG w, ULONG h)     /* OpenGLScreen, CardFlip_Open, AllocTarget */
{
    k->show_w = w;
    k->show_h = h;
    k->width = w * next_rx;
    k->height = h * next_ry;
    k->pitch = (k->width + 15) & ~15UL;
    k->depth_pitch = (k->width + 63) & ~63UL;
    reopened++;
}

GLboolean Rgl_ResizeContextBase(GLcontext context, GLsizei width, GLsizei height)
{
    struct CoreTarget t;
    struct Card *k;

    (void) context;
    k = &rgl.rad;
    if ((ULONG) width == k->width && (ULONG) height == k->height && !CardFlip_Changed(k))
        return GL_TRUE;
    Draw();
    Open_(k, (ULONG) width, (ULONG) height);
    t = core.target;
    t.width = k->width;
    t.height = k->height;
    t.color_pitch = k->pitch;
    t.depth_pitch = k->depth_pitch;
    Core_Retarget(&core, &t);
    return GL_TRUE;
}

/* --- the context ---------------------------------------------------------------------- */

static ULONG no_alloc;                      /* 1: the core's next allocation has no memory */
static APTR HostAlloc(APTR env, ULONG size)
{
    (void) env;
    if (no_alloc)
    {
        no_alloc = 0;
        return NULL;
    }
    return calloc(1, size);
}
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; Draw(); return 0; }

static GLuint fbo;
static struct CoreVProg prog;               /* vp_sprite.h's */

/* the back buffer of a W_ x H_ screen at rx x ry, as card.c makes it */
static void Buffer(struct CoreTarget *t)
{
    struct Card *k;

    k = &rgl.rad;
    rgl.real = 1;
    k->kind = CARD_KIND_SCREEN;
    k->show_w = W_;
    k->show_h = H_;
    k->width = W_ * rx;
    k->height = H_ * ry;
    k->bpp = 4;
    k->color_format = R_COLOR_FORMAT_ARGB8888;
    k->pitch = (k->width + 15) & ~15UL;
    k->depth_pitch = (k->width + 63) & ~63UL;
    k->ap_size = 0x08000000UL;
    k->membase = shown;
    k->b[CARD_TARGET].bm = &target_bm;
    t->width = k->width;
    t->height = k->height;
    t->color_gpu = COLOR_GPU;
    t->color_pitch = k->pitch;
    t->color_format = k->color_format;
    t->depth_gpu = DEPTH_GPU;
    t->depth_pitch = k->depth_pitch;
}

static void Fresh(ULONG mode)
{
    struct CoreTarget t;
    struct CoreEnv e;
    static ULONG one[64];
    ULONG i;

    if (rgl_list != NULL)
    {
        VProg_Free(&core);
        Hook_MGLDeleteContext(X);
        Core_Free(&core);
    }
    rx = mode_rx[mode];
    ry = mode_ry[mode];
    next_rx = rx;
    next_ry = ry;
    if (mode != setup)
        shots = 0;
    setup = mode;
    memset(&rgl, 0, sizeof(rgl));
    memset(vram, 0, VRAM_SIZE);
    memset(&target_bm, 0, sizeof(target_bm));
    memcpy(&tab, &MiniGLDispatchTable, sizeof(tab));
    core31_tab_used = 0;
    RglProg_Iface();
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, 1);
    ran = stream;
    Sim_Init(&sim, vram, 0, VRAM_SIZE, 1, 1);
    Buffer(&t);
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
    Rgl_ViewsAttach(&rgl);                  /* GL's widths, 1, doubled */
    tab.GLViewport(X, 0, 0, W_, H_);
    tab.GLScissor(X, 0, 0, W_, H_);         /* (rgl.c's create) */
    for (i = 0; i < 64; i++)
        one[i] = R2Cs_Swap32(0x336699ffUL);
    Core_BindTexture(&core, GL_TEXTURE_2D, MIPTEX);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, one);
    Core_BindTexture(&core, GL_TEXTURE_2D, FBTEX);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, F_, F_, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    Core_BindTexture(&core, GL_TEXTURE_2D, 0);
    tab.GLGenFramebuffers(X, 1, &fbo);
    tab.GLBindFramebuffer(X, GL_FRAMEBUFFER_EXT, fbo);
    tab.GLFramebufferTexture2D(X, GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, FBTEX, 0);
    CHECK_HEX(tab.GLCheckFramebufferStatus(X, GL_FRAMEBUFFER_EXT), GL_FRAMEBUFFER_COMPLETE_EXT);
    tab.GLBindFramebuffer(X, GL_FRAMEBUFFER_EXT, 0);
    tab.GLClear(X, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void Bind(ULONG on)
{
    tab.GLBindFramebuffer(X, GL_FRAMEBUFFER_EXT, on ? fbo : 0);
    CHECK_INT(Core31_FboBound(&core), on ? FBTEX : 0);
}

/* --- the picture ------------------------------------------------------------------------ */

/* A test's n-th picture in a set-up is compared with its n-th without
 * supersampling: 0xRRGGBB, row 0 GL's y 0 */
#define NSHOT 24
static ULONG want[NSHOT][W_ * H_], got[W_ * H_];

static ULONG Lit(const ULONG *p, ULONG n)
{
    ULONG i, lit;

    for (i = lit = 0; i < n; i++)
        lit += p[i] != 0;
    return lit;
}

static void Compare(ULONG mode, const char *what, ULONG w, ULONG h)
{
    ULONG i, bad;

    CHECK(shots < NSHOT);
    if (mode == 0)
        memcpy(want[shots], got, sizeof(got));
    for (i = bad = 0; i < w * h; i++)
        bad += got[i] != want[shots][i];
    CHECK_INT(bad, 0);
    if (bad != 0)
        printf("  %s, %s: %lu pixels differ, %lu lit, without supersampling %lu\n", what, mode_name[mode],
               (unsigned long) bad, (unsigned long) Lit(got, w * h), (unsigned long) Lit(want[shots], w * h));
    if (verbose && bad != 0)
        for (i = 0; i < w * h; i++)
            if (got[i] != want[shots][i])
                printf("    %lu,%lu 0x%06lx want 0x%06lx\n", (unsigned long) (i % w), (unsigned long) (i / w),
                       (unsigned long) got[i], (unsigned long) want[shots][i]);
    shots++;
}

/* the screen after the present */
static void Same(ULONG mode, const char *what)
{
    ULONG x, y, a, b, v, s[3];

    Draw();
    for (y = 0; y < H_; y++)
        for (x = 0; x < W_; x++)
        {
            s[0] = s[1] = s[2] = 0;
            for (b = 0; b < ry; b++)
                for (a = 0; a < rx; a++)
                {
                    v = Pixel(x * rx + a, y * ry + b);
                    s[0] += v >> 16; s[1] += (v >> 8) & 255; s[2] += v & 255;
                }
            a = rx * ry;
            got[y * W_ + x] = (((s[0] + a / 2) / a) << 16) | (((s[1] + a / 2) / a) << 8) | ((s[2] + a / 2) / a);
        }
    Compare(mode, what, W_, H_);
}

/* the framebuffer object's texture */
static void SameObject(ULONG mode, const char *what)
{
    ULONG i;

    Draw();
    for (i = 0; i < F_ * F_; i++)
        got[i] = Sim_Pixel(&sim, core.tex[FBTEX]->gpu, core.tex[FBTEX]->pitch[0] / 4, R_COLOR_FORMAT_ARGB8888,
                           i % F_, i / F_);
    CHECK(Lit(got, F_ * F_) != 0);
    Compare(mode, what, F_, F_);
}

/* --- the tests --------------------------------------------------------------------------- */

static void Ortho(double w, double h)
{
    tab.GLMatrixMode(X, GL_PROJECTION);
    tab.GLLoadIdentity(X);
    tab.GLOrtho(X, 0.0, w, 0.0, h, -1.0, 1.0);
    tab.GLMatrixMode(X, GL_MODELVIEW);
    tab.GLLoadIdentity(X);
}

static void Rect(ULONG rgb, float x0, float y0, float x1, float y1)
{
    tab.GLColor4f(X, (float) (rgb >> 16) / 255.0f, (float) ((rgb >> 8) & 255) / 255.0f,
                  (float) (rgb & 255) / 255.0f, 1.0f);
    tab.GLBegin(X, GL_QUADS);
    tab.GLVertex4f(X, x0, y0, 0.0f, 1.0f);
    tab.GLVertex4f(X, x1, y0, 0.0f, 1.0f);
    tab.GLVertex4f(X, x1, y1, 0.0f, 1.0f);
    tab.GLVertex4f(X, x0, y1, 0.0f, 1.0f);
    tab.GLEnd(X);
}

/* glGetIntegerv's four and glGetFloatv's four */
static void Box(ULONG pname, LONG x, LONG y, LONG w, LONG h)
{
    GLint i[4];
    GLfloat f[4];

    tab.GLGetIntegerv(X, pname, i);
    tab.GLGetFloatv(X, pname, f);
    CHECK_INT(i[0], x); CHECK_INT(i[1], y); CHECK_INT(i[2], w); CHECK_INT(i[3], h);
    CHECK(f[0] == (float) x && f[1] == (float) y && f[2] == (float) w && f[3] == (float) h);
}

static float Get1(ULONG pname)
{
    GLfloat f[16];

    f[0] = -1.0f;
    tab.GLGetFloatv(X, pname, f);
    return f[0];
}

static void test_state(void)
{
    ULONG m;

    for (m = 0; m < NMODE; m++)
    {
        Fresh(m);
        Box(GL_VIEWPORT, 0, 0, W_, H_);
        Box(GL_SCISSOR_BOX, 0, 0, W_, H_);
        CHECK(Get1(GL_LINE_WIDTH) == 1.0f);
        CHECK(Get1(GL_POINT_SIZE) == 1.0f);
        tab.GLViewport(X, 5, 7, 40, 30);
        tab.GLScissor(X, 9, 11, 33, 21);
        tab.GLLineWidth(X, 3.0f);
        tab.GLPointSize(X, 4.0f);
        Box(GL_VIEWPORT, 5, 7, 40, 30);
        Box(GL_SCISSOR_BOX, 9, 11, 33, 21);
        CHECK(Get1(GL_LINE_WIDTH) == 3.0f);
        CHECK(Get1(GL_POINT_SIZE) == 4.0f);
        Ortho(40.0, 30.0);
        Rect(0xff0000UL, 1.0f, 1.0f, 20.0f, 28.0f);
        tab.MGLSetState(X, GL_SCISSOR_TEST, GL_TRUE);
        Rect(0x00ff00UL, 0.0f, 0.0f, 40.0f, 12.0f);
        tab.GLScissor(X, 50, 40, 10, 5);
        tab.GLClearColor(X, 0.0f, 0.0f, 1.0f, 1.0f);
        tab.GLClear(X, GL_COLOR_BUFFER_BIT);
        Same(m, "viewport, scissor, clear");
        CHECK_INT(Lit(got, W_ * H_), 19 * 27 + (33 * 8 - 16 * 8) + 50);
    }
}

static void test_sizes(void)
{
    struct Glut *g;
    ULONG m, i;

    g = Rglg_Me();
    CHECK(g != NULL);
    g->ctx = NULL;
    CHECK_INT(Hook_GLUTGet(GLUT_WINDOW_WIDTH), 0);
    for (m = 0; m < NMODE; m++)
        for (i = 0; i < 2; i++)                     /* and with a framebuffer object bound */
        {
            Fresh(m);
            Bind(i);
            g->ctx = X;
            g->game = 1;
            g->gm_w = 640;                          /* asked for; the mode opened is another */
            g->gm_h = 480;
            CHECK_INT(Hook_GLUTGet(GLUT_WINDOW_WIDTH), W_);
            CHECK_INT(Hook_GLUTGet(GLUT_WINDOW_HEIGHT), H_);
            CHECK_INT(Hook_GLUTGameModeGet(GLUT_GAME_MODE_WIDTH), W_);
            CHECK_INT(Hook_GLUTGameModeGet(GLUT_GAME_MODE_HEIGHT), H_);
            g->game = 0;
            CHECK_INT(Hook_GLUTGameModeGet(GLUT_GAME_MODE_WIDTH), 640);
            CHECK_INT(Hook_GLUTGameModeGet(GLUT_GAME_MODE_HEIGHT), 480);
        }
    rgl.real = 0;                                   /* the null card */
    CHECK_INT(Hook_GLUTGet(GLUT_WINDOW_WIDTH), (LONG) core.target.width);
    g->ctx = NULL;
}

/* a rectangle, a wide line, a point, of the 32 x 32 set up. The rasteriser
 * draws every line one pixel wide: the width is the register's */
static void Marks(ULONG w16, ULONG p16)
{
    Rect(0xff0000UL, 2.0f, 2.0f, 12.0f, 9.0f);
    tab.GLColor4f(X, 0.0f, 1.0f, 0.0f, 1.0f);
    tab.GLBegin(X, GL_LINES);
    tab.GLVertex4f(X, 40.0f, 20.5f, 0.0f, 1.0f);        /* (outside: only its registers) */
    tab.GLVertex4f(X, 45.0f, 20.5f, 0.0f, 1.0f);
    tab.GLEnd(X);
    tab.GLColor4f(X, 0.0f, 0.0f, 1.0f, 1.0f);
    tab.GLBegin(X, GL_POINTS);
    tab.GLVertex4f(X, 24.0f, 8.0f, 0.0f, 1.0f);
    tab.GLEnd(X);
    Draw();
    CHECK_INT(sim.reg[R_SE_LINE_WIDTH / 4] & 0xffff, w16);
    CHECK_INT((sim.reg[R_SE_CNTL / 4] >> 20) & 1, 1);           /* WIDELINE_ENABLE */
    CHECK_INT(sim.reg[R_RE_POINTSIZE / 4] & 0xffff, p16);
}

static void test_object(void)
{
    ULONG m, i;

    for (m = 0; m < NMODE; m++)
    {
        Fresh(m);
        /* set for the window, then the object bound with it */
        tab.GLViewport(X, 0, 0, F_, F_);
        tab.GLScissor(X, 1, 3, 30, 27);
        tab.MGLSetState(X, GL_SCISSOR_TEST, GL_TRUE);
        tab.GLLineWidth(X, 3.0f);
        tab.GLPointSize(X, 6.0f);
        Ortho((double) F_, (double) F_);
        Bind(1);
        for (i = 0; i < 2; i++)
        {
            Box(GL_VIEWPORT, 0, 0, F_, F_);
            Box(GL_SCISSOR_BOX, 1, 3, 30, 27);
            CHECK(Get1(GL_LINE_WIDTH) == 3.0f);
            CHECK(Get1(GL_POINT_SIZE) == 6.0f);
            if (i == 0)
            {
                Marks(3 * 16, 6 * 16);
                SameObject(m, "set before the bind");
                /* the same again, set in it */
                tab.GLViewport(X, 0, 0, F_, F_);
                tab.GLScissor(X, 1, 3, 30, 27);
                tab.GLLineWidth(X, 3.0f);
                tab.GLPointSize(X, 6.0f);
            }
        }
        tab.GLClearColor(X, 1.0f, 1.0f, 1.0f, 1.0f);
        tab.GLClear(X, GL_COLOR_BUFFER_BIT);
        Marks(3 * 16, 6 * 16);
        SameObject(m, "set in it");
        /* others for the window, set while the object is bound */
        tab.GLViewport(X, 10, 6, 32, 32);
        tab.GLScissor(X, 11, 7, 30, 29);
        tab.GLLineWidth(X, 5.0f);
        tab.GLPointSize(X, 4.0f);
        Bind(0);
        Box(GL_VIEWPORT, 10, 6, 32, 32);
        Box(GL_SCISSOR_BOX, 11, 7, 30, 29);
        CHECK(Get1(GL_LINE_WIDTH) == 5.0f);
        CHECK(Get1(GL_POINT_SIZE) == 4.0f);
        tab.GLClear(X, GL_COLOR_BUFFER_BIT);
        Rect(0xff0000UL, 2.0f, 2.0f, 12.0f, 9.0f);
        Same(m, "the window after the object");
        /* (1 x 2: widths and sizes are the back buffer's) */
        Marks(5 * 16 * (rx == ry ? rx : 1), 4 * 16 * (rx == ry ? rx : 1));
        if (rx == ry)
            Same(m, "a point after the object");
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    }
}

static void test_mipmaps(void)
{
    ULONG m, i;

    for (m = 0; m < NMODE; m++)
        for (i = 0; i < 2; i++)
        {
            Fresh(m);
            Bind(i);                                /* the texture it is made for stays another's target */
            tab.GLViewport(X, 3, 5, 21, 17);
            tab.GLScissor(X, 2, 4, 20, 16);
            tab.GLBindTexture(X, GL_TEXTURE_2D, MIPTEX);
            tab.GLGenerateMipmap(X, GL_TEXTURE_2D);
            Box(GL_VIEWPORT, 3, 5, 21, 17);
            Box(GL_SCISSOR_BOX, 2, 4, 20, 16);
            Bind(0);
            Box(GL_VIEWPORT, 3, 5, 21, 17);
            Draw();
            CHECK_HEX(Sim_Pixel(&sim, core.tex[MIPTEX]->gpu + core.tex[MIPTEX]->lofs[2],
                                core.tex[MIPTEX]->pitch[2] / 4, R_COLOR_FORMAT_ARGB8888, 1, 1), 0x336699UL);
            CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        }
}

static void Raster(float x, float y)
{
    GLfloat f[4];

    tab.GLGetFloatv(X, GL_CURRENT_RASTER_POSITION, f);
    CHECK(f[0] > x - 0.01f && f[0] < x + 0.01f && f[1] > y - 0.01f && f[1] < y + 0.01f);
    if (f[0] <= x - 0.01f || f[0] >= x + 0.01f || f[1] <= y - 0.01f || f[1] >= y + 0.01f)
        printf("  the raster position is %g, %g, want %g, %g\n", f[0], f[1], x, y);
}

static void test_pixels(void)
{
    static GLubyte px[5 * 3 * 4];
    static const GLubyte bits[5] = { 0xf1, 0x81, 0xe7, 0x11, 0xff };
    ULONG m, i;

    for (i = 0; i < 15; i++)                        /* every pixel its own colour */
    {
        px[4 * i] = (GLubyte) (17 * i);
        px[4 * i + 1] = (GLubyte) (255 - 13 * i);
        px[4 * i + 2] = (GLubyte) (i & 1 ? 200 : 20);
        px[4 * i + 3] = 255;
    }
    for (m = 0; m < NMODE; m++)
        for (i = 0; i < 2; i++)                     /* the window, and a framebuffer object */
        {
            Fresh(m);
            Bind(i);
            tab.GLViewport(X, 2, 3, 28, 26);
            Ortho(28.0, 26.0);
            tab.GLRasterPos4f(X, 4.0f, 5.0f, 0.0f, 1.0f);
            Raster(6.0f, 8.0f);
            tab.GLDrawPixels(X, 5, 3, GL_RGBA, GL_UNSIGNED_BYTE, px);
            tab.GLRasterPos4f(X, 12.3f, 5.7f, 0.0f, 1.0f);      /* between the pixels */
            Raster(14.3f, 8.7f);
            tab.GLDrawPixels(X, 5, 3, GL_RGBA, GL_UNSIGNED_BYTE, px);
            tab.GLRasterPos4f(X, 27.0f, 10.0f, 0.0f, 1.0f);
            tab.GLPixelZoom(X, -2.0f, 1.0f);
            tab.GLDrawPixels(X, 5, 3, GL_RGBA, GL_UNSIGNED_BYTE, px);
            tab.GLPixelZoom(X, 1.0f, 1.0f);
            tab.GLPixelStorei(X, GL_UNPACK_ALIGNMENT, 1);
            tab.GLColor4f(X, 1.0f, 1.0f, 0.0f, 1.0f);
            tab.GLRasterPos4f(X, 3.2f, 15.0f, 0.0f, 1.0f);
            tab.GLBitmap(X, 8, 5, 1.0f, 0.0f, 9.5f, 1.0f, bits);
            Raster(14.7f, 19.0f);
            tab.GLBitmap(X, 8, 5, 1.0f, 2.0f, 9.0f, 0.0f, bits);
            tab.GLBitmap(X, 0, 0, 0.0f, 0.0f, -20.0f, 3.0f, NULL);
            Raster(3.7f, 22.0f);
            tab.GLBitmap(X, 8, 5, 0.0f, 0.0f, 0.0f, 0.0f, bits);
            if (i)
                SameObject(m, "pixels and bitmaps in an object");
            else
            {
                Same(m, "pixels and bitmaps");
                CHECK_INT(Lit(got, W_ * H_), 2 * 15 + 30 + 3 * 23 - 5);
            }
            CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        }
}

/* something to read: every pixel a picture's own (4 x 4 colours a column) */
static void Paint(void)
{
    ULONG x, y;

    Ortho((double) W_, (double) H_);
    for (y = 0; y < H_; y += 4)
        for (x = 0; x < W_; x += 4)
            Rect(((x * 4) << 16) | ((y * 5) << 8) | ((x ^ y) & 4 ? 255 : 60), (float) x, (float) y, (float) (x + 4),
                 (float) (y + 4));
}

/* a float of memory, its bytes in this machine's order or turned over */
static float Float(const UBYTE *p, ULONG swapped)
{
    union { float f; UBYTE b[4]; } u;
    ULONG i;

    for (i = 0; i < 4; i++)
        u.b[i] = p[swapped ? 3 - i : i];
    return u.f;
}

static void test_read(void)
{
    static const LONG at[5][4] = { { 0, 0, W_, H_ }, { 5, 7, 21, 13 }, { -3, -2, 20, 9 }, { 50, 40, 20, 12 },
                                   { 70, 3, 5, 5 } };
    static UBYTE buf[80 * 60 * 3], ref[5][sizeof(buf)];
    ULONG m, i, k, bad;

    for (m = 0; m < NMODE; m++)
    {
        Fresh(m);
        Paint();
        for (i = 0; i < 5; i++)
        {
            memset(buf, 0x77, sizeof(buf));
            tab.GLReadPixels(X, at[i][0], at[i][1], at[i][2], at[i][3], GL_RGB, GL_UNSIGNED_BYTE, buf);
            CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
            if (m == 0)
                memcpy(ref[i], buf, sizeof(buf));
            for (k = bad = 0; k < sizeof(buf); k++)
                bad += buf[k] != ref[i][k];
            CHECK_INT(bad, 0);
            if (bad != 0)
                printf("  glReadPixels %ld, %ld, %ld, %ld, %s: %lu bytes differ\n", (long) at[i][0], (long) at[i][1],
                       (long) at[i][2], (long) at[i][3], mode_name[m], (unsigned long) bad);
        }
    }
    /* outside the window the program's memory stays as it was */
    CHECK_INT(ref[2][0], 0x77);
    CHECK_INT(ref[3][0], 192);
    CHECK_INT(ref[4][0], 0x77);
    /* floats, their bytes turned over: the same numbers, where the samples of
     * a pixel differ as well (an edge through its middle) */
    for (m = 0; m < NMODE; m++)
    {
        Fresh(m);
        Paint();
        Rect(0xffffffUL, 7.5f, 11.5f, 14.0f, 14.0f);
        for (i = 0; i < 2; i++)
        {
            tab.GLPixelStorei(X, GL_PACK_SWAP_BYTES, (GLint) i);
            memset(ref[i], 0, sizeof(buf));
            tab.GLReadPixels(X, 5, 9, 12, 7, GL_RGB, GL_FLOAT, ref[i]);
            CHECK_INT(core.pack_swap, i);
        }
        for (k = bad = 0; k < 12 * 7 * 3 * 4; k += 4)
            bad += Float(ref[0] + k, 0) != Float(ref[1] + k, 1);
        CHECK_INT(bad, 0);
        CHECK(Float(ref[0], 0) > 0.06f && Float(ref[0], 0) < 0.07f);        /* red 4 * 4 */
    }
}

static void SameTexture(ULONG mode, ULONG name, ULONG w, ULONG h, const char *what)
{
    const struct CoreTex *t;
    ULONG i;

    Draw();
    t = core.tex[name];
    for (i = 0; i < w * h; i++)
        got[i] = Sim_Pixel(&sim, t->gpu, t->pitch[0] / 4, R_COLOR_FORMAT_ARGB8888, i % w, i / w);
    CHECK(Lit(got, w * h) != 0);
    Compare(mode, what, w, h);
}

static void test_copy(void)
{
    ULONG m;

    for (m = 0; m < NMODE; m++)
    {
        Fresh(m);
        Paint();
        tab.GLBindTexture(X, GL_TEXTURE_2D, COPYTEX);
        tab.GLPixelStorei(X, GL_PACK_ROW_LENGTH, 50);       /* (glReadPixels' alone) */
        tab.GLPixelStorei(X, GL_PACK_SKIP_PIXELS, 3);
        tab.GLCopyTexImage2D(X, GL_TEXTURE_2D, 0, GL_RGBA8, 9, 6, 32, 32, 0);
        SameTexture(m, COPYTEX, 32, 32, "glCopyTexImage2D");
        tab.GLCopyTexSubImage2D(X, GL_TEXTURE_2D, 0, 5, 7, 30, 21, 16, 9);
        SameTexture(m, COPYTEX, 32, 32, "glCopyTexSubImage2D");
        tab.GLCopyTexImage2D(X, GL_TEXTURE_2D, 0, GL_RGBA8, -4, 30, 32, 32, 0);     /* over two edges */
        SameTexture(m, COPYTEX, 32, 32, "glCopyTexImage2D over the edge");
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        CHECK_INT(core.pack_row, 50);
        CHECK_INT(core.pack_skip_px, 3);
        tab.GLCopyTexImage2D(X, GL_TEXTURE_2D, 0, GL_RGBA8, 0, 0, 0, 32, 0);
        CHECK_HEX(Core_GetError(&core), GL_INVALID_VALUE);
        tab.GLCopyTexSubImage2D(X, GL_TEXTURE_3D, 0, 0, 0, 0, 0, 8, 8);
        CHECK_HEX(Core_GetError(&core), GL_INVALID_ENUM);
    }
}

static void test_shot(void)
{
    static UBYTE first[sizeof(file)];
    ULONG m, n;

    n = 0;
    for (m = 0; m < NMODE; m++)
    {
        Fresh(m);
        Paint();
        tab.MGLWriteShotPPM(X, "RAM:shot.ppm");
        if (m == 0)
        {
            n = file_len;
            memcpy(first, file, n);
            CHECK(memcmp(file, "P6\n64 48\n255\n", 13) == 0);
        }
        CHECK_INT(file_len, 13 + W_ * H_ * 3);
        CHECK_INT(file_len, n);
        CHECK(memcmp(file, first, n) == 0);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    }
}

static void test_accum(void)
{
    ULONG m;

    for (m = 0; m < NMODE; m++)
    {
        Fresh(m);
        Paint();
        tab.GLClearAccum(X, 0.0f, 0.25f, 0.0f, 0.0f);
        tab.GLClear(X, GL_ACCUM_BUFFER_BIT);
        tab.GLAccum(X, GL_ACCUM, 0.5f);
        tab.GLClear(X, GL_COLOR_BUFFER_BIT);
        tab.GLAccum(X, GL_RETURN, 1.0f);
        Same(m, "glAccum, the whole window");
        /* a part: the load, the sum and the return in the scissor box */
        tab.GLScissor(X, 6, 9, 40, 25);
        tab.MGLSetState(X, GL_SCISSOR_TEST, GL_TRUE);
        tab.GLAccum(X, GL_LOAD, 1.0f);
        tab.GLAccum(X, GL_MULT, 0.5f);
        tab.GLScissor(X, 10, 9, 20, 50);
        tab.GLClear(X, GL_ACCUM_BUFFER_BIT);
        tab.GLScissor(X, 0, 0, 40, 20);
        tab.GLAccum(X, GL_RETURN, 2.0f);
        Same(m, "glAccum in a scissor box");
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    }
}

/* the rows the card's stipple memory has (the rasteriser knows none of it):
 * 32 writes of RE_STIPPLE_DATA behind one of RE_STIPPLE_ADDR */
static ULONG StippleSent(const ULONG *from, ULONG *rows)
{
    ULONG h, v, reg, sent, at;

    for (sent = at = 0; from < cs.ptr; )
    {
        h = R2Cs_Swap32(from[0]);
        if ((h >> 30) != 0)
        {
            from += ((h >> 30) == 3) ? 2 + ((h >> 16) & 0x3fffUL) : 1;
            continue;
        }
        reg = (h & 0x7fffUL) << 2;
        v = R2Cs_Swap32(from[1]);
        if (reg == 0x1cc8UL)
            at = v;
        if (reg == 0x1cccUL)
        {
            CHECK(at < 32);
            rows[at++ & 31UL] = v;
            sent++;
        }
        from += 2 + ((h >> 16) & 0x3fffUL);
    }
    return sent;
}

/* the picture's pixels a pattern lets through: how many samples of each.
 * The card's row is the line from the top, bit 31 its column 0 */
static void Through(const ULONG *rows, ULONG *out)
{
    ULONG x, y, line;

    memset(out, 0, W_ * H_ * sizeof(ULONG));
    for (line = 0; line < H_ * ry; line++)
        for (x = 0; x < W_ * rx; x++)
        {
            y = H_ * ry - 1 - line;
            out[(y / ry) * W_ + x / rx] += (rows[line & 31UL] >> (31 - (x & 31UL))) & 1UL;
        }
}

static void Pattern(ULONG which, GLubyte *p)
{
    ULONG x, y, on;

    memset(p, 0, 128);
    for (y = 0; y < 32; y++)
        for (x = 0; x < 32; x++)
        {
            switch (which)
            {
                case 0:  on = ((x + y) % 2) == 0; break;            /* the checkerboard */
                case 1:  on = (y % 4) == 1 || (x % 8) == 3; break;  /* lines, not the same both ways */
                case 2:  on = ((x * 3 + y * 5) % 16) < 6; break;    /* one of 16 x 16 */
                default: on = x >= 20 && (y % 16) < 3; break;       /* 32 across: only the rows can be doubled */
            }
            if (on)
                p[4 * y + x / 8] |= (GLubyte) (0x80 >> (x % 8));
        }
}

/* --- the pixel store ---------------------------------------------------------------------- */

static const GLenum store_name[12] = {
    GL_PACK_ALIGNMENT, GL_PACK_ROW_LENGTH, GL_PACK_SKIP_PIXELS, GL_PACK_SKIP_ROWS, GL_PACK_SWAP_BYTES,
    GL_PACK_LSB_FIRST, GL_UNPACK_ALIGNMENT, GL_UNPACK_ROW_LENGTH, GL_UNPACK_SKIP_PIXELS, GL_UNPACK_SKIP_ROWS,
    GL_UNPACK_SWAP_BYTES, GL_UNPACK_LSB_FIRST
};
static const GLint store_odd[12] = { 8, 77, 3, 2, 1, 1, 8, 79, 5, 4, 1, 1 };
static const GLint store_def[12] = { 4, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0 };

/* everything other than GL's default, or the default again */
static void Hostile(ULONG on)
{
    ULONG i;

    for (i = 0; i < 12; i++)
        tab.GLPixelStorei(X, store_name[i], on ? store_odd[i] : store_def[i]);
}

/* the program's values still there, and the core's note about them */
static void Kept(ULONG on)
{
    GLint v;
    ULONG i;

    for (i = 0; i < 12; i++)
    {
        tab.GLGetIntegerv(X, store_name[i], &v);
        CHECK_INT(v, on ? store_odd[i] : store_def[i]);
    }
    CHECK_INT(core.unpack_plain, !on);
    CHECK_INT(core.unpack_done, 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void test_accstore(void)
{
    ULONG m, i;

    for (m = 0; m < NMODE; m++)
        for (i = 0; i < 2; i++)
        {
            Fresh(m);
            Paint();
            Hostile(i);
            tab.GLAccum(X, GL_LOAD, 0.5f);
            Kept(i);
            tab.GLAccum(X, GL_ACCUM, 0.25f);
            Kept(i);
            tab.GLScissor(X, 6, 9, 41, 25);             /* odd: alignment 8 pads it */
            tab.MGLSetState(X, GL_SCISSOR_TEST, GL_TRUE);
            tab.GLAccum(X, GL_ACCUM, 0.25f);
            tab.GLAccum(X, GL_RETURN, 1.0f);
            Kept(i);
            tab.MGLSetState(X, GL_SCISSOR_TEST, GL_FALSE);
            Same(m, "glAccum under the program's pixel store");
            if (i)                                      /* and as with GL's default */
                CHECK(memcmp(got, want[shots - 2], sizeof(got)) == 0);
        }
    /* no memory, at each allocation in turn: the values stay */
    for (m = 0; m < NMODE; m++)
        for (i = 1; i < 4; i++)
        {
            Fresh(m);
            tab.GLAccum(X, GL_LOAD, 1.0f);
            Hostile(1);
            no_mem = i;
            tab.GLAccum(X, GL_LOAD, 1.0f);
            tab.GLAccum(X, GL_RETURN, 1.0f);
            no_mem = 0;
            (void) Core_GetError(&core);
            Kept(1);
        }
}

/* a texture's texels as they lie, whatever its format */
static ULONG Texels(ULONG name, UBYTE *out)
{
    const struct CoreTex *t;

    Draw();
    t = core.tex[name];
    CHECK(t != NULL && t->gpu != 0 && t->bytes <= TEXELS);
    if (t == NULL || t->gpu == 0 || t->bytes > TEXELS)
        return 0;
    memcpy(out, (const UBYTE *) vram + t->gpu, t->bytes);
    return t->bytes;
}

/* texture.c stores the first, tex13.c the second; the third is texture.c's by
 * way of tex13.c (a unit above 1) */
static const struct { GLint internal; ULONG unit; const char *name; } way[] = {
    { GL_RGBA8, 0, "RGBA8" }, { GL_RGB5_A1, 0, "RGB5_A1" }, { GL_RGBA8, 2, "RGBA8 on unit 2" }
};
#define NWAY 3

static void test_cpystore(void)
{
    static UBYTE ref[TEXELS], out[TEXELS];
    ULONG m, k, i, part, n;

    for (m = 0; m < NMODE; m++)
        for (k = 0; k < NWAY; k++)
            for (part = 0; part < 2; part++)
                for (i = 0; i < 2; i++)
                {
                    Fresh(m);
                    Paint();
                    tab.GLActiveTextureARB(X, GL_TEXTURE0_ARB + way[k].unit);
                    tab.GLBindTexture(X, GL_TEXTURE_2D, COPYTEX);
                    if (part)
                        tab.GLCopyTexImage2D(X, GL_TEXTURE_2D, 0, way[k].internal, 0, 0, 32, 32, 0);
                    Hostile(i);
                    if (part)
                        tab.GLCopyTexSubImage2D(X, GL_TEXTURE_2D, 0, 3, 5, 21, 11, 17, 9);
                    else
                        tab.GLCopyTexImage2D(X, GL_TEXTURE_2D, 0, way[k].internal, 9, 6, 32, 32, 0);
                    Kept(i);
                    n = Texels(COPYTEX, i ? out : ref);
                    CHECK(n != 0);
                    if (i && memcmp(ref, out, n) != 0)
                    {
                        CHECK(0);
                        printf("  a copy into %s%s, %s: not as with GL's default pixel store\n",
                               way[k].name, part ? ", a part" : "", mode_name[m]);
                    }
                }
}

/* An image as the unpack state on says (GL 1.1 3.6.3): w x h groups of n
 * elements of s bytes from in, whose rows have no padding */
#define IMAGE 400000
static UBYTE image[2][IMAGE];

static const GLvoid *Lay(ULONG on, const UBYTE *in, ULONG w, ULONG h, ULONG n, ULONG s)
{
    const GLint *st;
    UBYTE *out, *p;
    ULONG l, a, stride, i, j;

    st = on ? store_odd : store_def;
    out = image[on ? 1 : 0];
    memset(out, 0xee, IMAGE);
    l = st[7] ? (ULONG) st[7] : w;
    a = (ULONG) st[6];
    stride = n * s * l;
    if (s < a)
        stride = (stride + a - 1) / a * a;
    CHECK((h + (ULONG) st[9]) * stride <= IMAGE);
    for (j = 0; j < h; j++)
    {
        p = out + (j + (ULONG) st[9]) * stride + (ULONG) st[8] * n * s;
        for (i = 0; i < w * n * s; i++)
            p[st[10] ? i - i % s + s - 1 - i % s : i] = in[j * w * n * s + i];
    }
    return out;
}

static UBYTE noise[IMAGE];

/* the same for an image larger than any texture, bytes alone */
#define BIG 200000
static UBYTE big[BIG], ref2[BIG], out2[BIG];

static void Big(const UBYTE *in, ULONG w, ULONG h, ULONG n, ULONG a, ULONG row, ULONG px, ULONG rows)
{
    ULONG stride, j;

    stride = ((row ? row : w) * n + a - 1) / a * a;
    CHECK((h + rows) * stride <= BIG);
    memset(big, 0xee, BIG);
    for (j = 0; j < h; j++)
        memcpy(big + (j + rows) * stride + px * n, in + j * w * n, w * n);
}

static ULONG BigTexels(ULONG name, UBYTE *out)
{
    const struct CoreTex *t;

    Draw();
    t = core.tex[name];
    CHECK(t->gpu != 0 && t->bytes <= BIG);
    memcpy(out, (const UBYTE *) vram + t->gpu, t->bytes);
    return t->bytes;
}

static void Noise(void)
{
    ULONG i, v;

    for (i = 0, v = 12345; i < IMAGE; i++)
    {
        v = (v * 1103515245UL + 12345) & 0x7fffffffUL;
        noise[i] = (UBYTE) (v >> 16);
    }
}

static const struct { GLenum format, type; ULONG n, s; ULONG vol; const char *name; } img[] = {
    { GL_RGBA, GL_UNSIGNED_BYTE, 4, 1, 1, "RGBA" },
    { GL_RGB, GL_UNSIGNED_BYTE, 3, 1, 1, "RGB" },
    { GL_LUMINANCE, GL_UNSIGNED_BYTE, 1, 1, 1, "LUMINANCE" },
    { GL_ALPHA, GL_UNSIGNED_BYTE, 1, 1, 1, "ALPHA" },
    { GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, 2, 1, 1, "LUMINANCE_ALPHA" },
    { GL_GREEN, GL_UNSIGNED_BYTE, 1, 1, 0, "GREEN" },
    { GL_RGBA, GL_BYTE, 4, 1, 0, "RGBA, BYTE" },
    { GL_RGB, GL_UNSIGNED_SHORT, 3, 2, 0, "RGB, UNSIGNED_SHORT" },
    { GL_LUMINANCE, GL_SHORT, 1, 2, 0, "LUMINANCE, SHORT" },
    { GL_RGBA, GL_UNSIGNED_INT, 4, 4, 0, "RGBA, UNSIGNED_INT" },
    { GL_RGB, GL_FLOAT, 3, 4, 0, "RGB, FLOAT" },
    { GL_BGRA, GL_UNSIGNED_BYTE, 4, 1, 1, "BGRA" },
    { GL_BGR, GL_UNSIGNED_BYTE, 3, 1, 1, "BGR" },
    { GL_RGB, MGL_UNSIGNED_SHORT_5_6_5, 1, 2, 1, "MiniGL's 5_6_5" },
    { GL_RGBA, MGL_UNSIGNED_SHORT_4_4_4_4, 1, 2, 1, "MiniGL's 4_4_4_4" },
    { GL_RGB, GL_UNSIGNED_BYTE_3_3_2, 1, 1, 1, "3_3_2" },
    { GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 1, 2, 1, "5_6_5" },
    { GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, 1, 2, 1, "BGRA, 1_5_5_5_REV" },
    { GL_BGR, GL_UNSIGNED_SHORT_5_6_5_REV, 1, 2, 1, "BGR, 5_6_5_REV" },
    { GL_RGBA, GL_UNSIGNED_INT_8_8_8_8, 1, 4, 1, "8_8_8_8" },
    { GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, 1, 4, 1, "2_10_10_10_REV" },
    { GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, 1, 4, 1, "BGRA, 8_8_8_8_REV" }
};
#define NIMG (sizeof(img) / sizeof(img[0]))

static void Two(const UBYTE *a, const UBYTE *b, ULONG n, const char *call, ULONG f, const char *into)
{
    if (n != 0 && memcmp(a, b, n) == 0)
        return;
    CHECK(0);
    printf("  %s, %s into %s: not as with GL's default pixel store\n", call, img[f].name, into);
}

static void test_imgstore(void)
{
    static UBYTE ref[TEXELS], out[TEXELS], empty[TEXELS];
    ULONG k, f, i, n, s, part;

    for (f = 0; f < NIMG; f++)
    {
        s = img[f].s;
        for (k = 0; k < NWAY; k++)
            for (part = 0; part < 2; part++)
                for (i = 0; i < 2; i++)
                {
                    Fresh(0);
                    tab.GLActiveTextureARB(X, GL_TEXTURE0_ARB + way[k].unit);
                    tab.GLBindTexture(X, GL_TEXTURE_2D, COPYTEX);
                    tab.GLTexImage2D(X, GL_TEXTURE_2D, 0, way[k].internal, 32, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, noise + 999);
                    (void) Texels(COPYTEX, empty);
                    Hostile(i);
                    if (part)
                        tab.GLTexSubImage2D(X, GL_TEXTURE_2D, 0, 3, 2, 21, 13, img[f].format, img[f].type,
                                            Lay(i, noise, 21, 13, img[f].n, s));
                    else
                        tab.GLTexImage2D(X, GL_TEXTURE_2D, 0, way[k].internal, 32, 16, 0, img[f].format, img[f].type,
                                         Lay(i, noise, 32, 16, img[f].n, s));
                    Kept(i);
                    n = Texels(COPYTEX, i ? out : ref);
                    CHECK(memcmp(i ? out : ref, empty, n) != 0);
                    if (i)
                        Two(ref, out, n, part ? "glTexSubImage2D" : "glTexImage2D", f, way[k].name);
                }
        /* alignments alone, odd and even widths */
        for (k = 0; k < 8; k++)
        {
            static const GLint align[4] = { 1, 2, 4, 8 };
            ULONG w, stride;

            w = 20 + (k >> 2);
            for (i = 0; i < 2; i++)
            {
                Fresh(0);
                tab.GLBindTexture(X, GL_TEXTURE_2D, COPYTEX);
                tab.GLPixelStorei(X, GL_UNPACK_ALIGNMENT, i ? align[k % 4] : 4);
                stride = w * img[f].n * s;
                if (s < (ULONG) (i ? align[k % 4] : 4))
                    stride = (stride + (ULONG) (i ? align[k % 4] : 4) - 1) & ~((ULONG) (i ? align[k % 4] : 4) - 1);
                for (part = 0; part < 9; part++)
                    memcpy(image[0] + part * stride, noise + part * w * img[f].n * s, w * img[f].n * s);
                tab.GLTexImage2D(X, GL_TEXTURE_2D, 0, GL_RGBA8, (GLsizei) w, 9, 0, img[f].format, img[f].type, image[0]);
                CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
                n = Texels(COPYTEX, i ? out : ref);
                if (i)
                    Two(ref, out, n, "glTexImage2D, an alignment", f, "RGBA8");
            }
        }
        /* 8 x 8 x 4: whole, then a part of two slices */
        for (part = 0; img[f].vol && part < 2; part++)
            for (i = 0; i < 2; i++)
            {
                Fresh(0);
                tab.GLBindTexture(X, GL_TEXTURE_3D, COPYTEX);
                tab.GLTexImage3D(X, GL_TEXTURE_3D, 0, GL_RGBA8, 8, 8, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, noise + 999);
                Hostile(i);
                if (part)
                    tab.GLTexSubImage3D(X, GL_TEXTURE_3D, 0, 1, 2, 1, 5, 3, 2, img[f].format, img[f].type,
                                        Lay(i, noise, 5, 6, img[f].n, s));
                else
                    tab.GLTexImage3D(X, GL_TEXTURE_3D, 0, GL_RGBA8, 8, 8, 4, 0, img[f].format, img[f].type,
                                     Lay(i, noise, 8, 32, img[f].n, s));
                Kept(i);
                n = Texels(COPYTEX, i ? out : ref);
                if (i)
                    Two(ref, out, n, part ? "glTexSubImage3D" : "glTexImage3D", f, "RGBA8");
            }
        for (i = 0; i < 2; i++)
        {
            Fresh(0);
            Ortho((double) W_, (double) H_);
            tab.GLRasterPos4f(X, 7.0f, 5.0f, 0.0f, 1.0f);
            Hostile(i);
            tab.GLDrawPixels(X, 21, 13, img[f].format, img[f].type, Lay(i, noise, 21, 13, img[f].n, s));
            Kept(i);
            Draw();
            for (k = 0; k < W_ * H_; k++)
                ((ULONG *) (void *) (i ? out : ref))[k] = Pixel(k % W_, k / W_);
            CHECK(Lit((ULONG *) (void *) (i ? out : ref), W_ * H_) > 20);
            if (i)
                Two(ref, out, W_ * H_ * 4, "glDrawPixels", f, "the window");
        }
    }
}

static void test_mipstore(void)
{
    static const ULONG large[2][2] = { { 3001, 5 }, { 6, 3001 } };
    static const GLenum format[] = { GL_RGBA, GL_RGB, GL_LUMINANCE, GL_LUMINANCE_ALPHA };
    static const ULONG comps[] = { 4, 3, 1, 2 };
    static UBYTE ref[TEXELS], out[TEXELS];
    ULONG k, f, i, n;

    for (k = 0; k < NWAY; k++)
        for (f = 0; f < 4; f++)
            for (i = 0; i < 2; i++)
            {
                Fresh(0);
                tab.GLActiveTextureARB(X, GL_TEXTURE0_ARB + way[k].unit);
                tab.GLBindTexture(X, GL_TEXTURE_2D, COPYTEX);
                Hostile(i);
                CHECK_INT(tab.GLUBuild2DMipmaps(X, GL_TEXTURE_2D, way[k].internal, 21, 13, format[f], GL_UNSIGNED_BYTE,
                                                Lay(i, noise, 21, 13, comps[f], 1)), 0);
                Kept(i);
                CHECK_INT(core.tex[COPYTEX]->w, 16);
                CHECK_INT(core.tex[COPYTEX]->levels, 31);
                n = Texels(COPYTEX, i ? out : ref);
                if (i && memcmp(ref, out, n) != 0)
                {
                    CHECK(0);
                    printf("  gluBuild2DMipmaps, %lu components into %s: not as with GL's default pixel store\n",
                           (unsigned long) comps[f], way[k].name);
                }
            }
    for (k = 0; k < 2; k++)
        for (f = 0; f < 4; f++)
            for (i = 0; i < 4; i++)
            {
                /* default, hostile, hostile without memory, a skip alone */
                Fresh(0);
                tab.GLBindTexture(X, GL_TEXTURE_2D, COPYTEX);
                if (i == 3)
                    tab.GLPixelStorei(X, GL_UNPACK_SKIP_PIXELS, 2);
                else
                {
                    Hostile(i != 0);
                    if (i != 0)
                        tab.GLPixelStorei(X, GL_UNPACK_ROW_LENGTH, (GLint) large[k][0] + 9);
                }
                Big(noise, large[k][0], large[k][1], comps[f], i == 3 ? 4 : i ? 8 : 4, i == 3 || i == 0 ? 0 : large[k][0] + 9,
                    i == 3 ? 2 : i ? 5 : 0, i == 3 || i == 0 ? 0 : 4);
                no_alloc = (i == 2);
                CHECK_INT(tab.GLUBuild2DMipmaps(X, GL_TEXTURE_2D, GL_RGBA8, (GLsizei) large[k][0], (GLsizei) large[k][1],
                                                format[f], GL_UNSIGNED_BYTE, big), i == 2 ? GLU_OUT_OF_MEMORY : 0);
                CHECK_INT(no_alloc, 0);
                CHECK_INT(core.unpack_done, 0);
                CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
                if (i == 2)
                    continue;
                CHECK_INT(core.tex[COPYTEX]->w, k ? 8 : 2048);
                CHECK_INT(core.tex[COPYTEX]->h, k ? 2048 : 4);
                n = BigTexels(COPYTEX, i ? out2 : ref2);
                if (i && (n == 0 || memcmp(ref2, out2, n) != 0))
                {
                    CHECK(0);
                    printf("  gluBuild2DMipmaps, %lu x %lu, %lu components, %s: not as with GL's default pixel store\n",
                           (unsigned long) large[k][0], (unsigned long) large[k][1], (unsigned long) comps[f],
                           i == 3 ? "GL_UNPACK_SKIP_PIXELS" : "all set");
                }
            }
}

/* w x h bits, rows of whole bytes and the first pixel the highest bit, laid
 * out in mem as st says; no other bit of mem is touched */
static void Bits(const GLint *st, UBYTE *mem, const UBYTE *tight, ULONG w, ULONG h)
{
    ULONG stride, a, x, y, b;
    UBYTE *p;

    a = (ULONG) st[0];
    stride = (((st[1] ? (ULONG) st[1] : w) + 7) / 8 + a - 1) / a * a;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
        {
            b = x + (ULONG) st[2];
            p = mem + (y + (ULONG) st[3]) * stride + b / 8;
            b = st[5] ? 1u << (b % 8) : 128u >> (b % 8);
            *p = (UBYTE) ((*p & ~b) | ((tight[y * ((w + 7) / 8) + x / 8] & (128u >> (x % 8))) ? b : 0));
        }
}

/* pack or unpack values: alignment, row length, skips, (swap), lsb */
static const GLint bit_store[7][6] = {
    { 4, 0, 0, 0, 0, 0 }, { 8, 0, 0, 0, 1, 0 }, { 1, 50, 0, 2, 0, 0 }, { 4, 0, 0, 0, 0, 1 }, { 2, 61, 8, 3, 0, 0 },
    { 1, 45, 3, 1, 0, 0 }, { 8, 77, 13, 2, 1, 1 }
};

static void SetBits(ULONG first, const GLint *st)
{
    ULONG i;

    for (i = 0; i < 6; i++)
        tab.GLPixelStorei(X, store_name[first + i], st[i]);
}

static void test_bitstore(void)
{
    static UBYTE mem[2000], was[2000], back[128];
    ULONG m, i, k, bad;

    for (m = 0; m < NMODE; m++)
        for (i = 0; i < 7; i++)
        {
            Fresh(m);
            Ortho((double) W_, (double) H_);
            memset(mem, 0x5a, sizeof(mem));
            Bits(bit_store[i], mem, noise, 21, 13);
            SetBits(6, bit_store[i]);
            tab.GLColor4f(X, 1.0f, 0.5f, 0.0f, 1.0f);
            tab.GLRasterPos4f(X, 5.0f, 7.0f, 0.0f, 1.0f);
            tab.GLBitmap(X, 21, 13, 0.0f, 0.0f, 25.0f, 0.0f, mem);
            tab.GLBitmap(X, 21, 13, 0.0f, 0.0f, 0.0f, 0.0f, mem);
            Same(m, "glBitmap under an unpack state");
            for (k = bad = 0; k < 21 * 13; k++)
                bad += (got[(7 + k / 21) * W_ + 5 + k % 21] != 0) != ((noise[k / 21 * 3 + k % 21 / 8] >> (7 - k % 21 % 8)) & 1);
            CHECK_INT(bad, 0);
            if (bad)
                printf("  glBitmap, unpack state %lu: %lu bits differ\n", (unsigned long) i, (unsigned long) bad);
            CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        }
    for (i = 0; i < 7; i++)
    {
        Fresh(0);
        memset(mem, 0x5a, sizeof(mem));
        Bits(bit_store[i], mem, noise + 500, 32, 32);
        SetBits(6, bit_store[i]);
        tab.GLPolygonStipple(X, mem);
        tab.GLGetPolygonStipple(X, back);               /* the pack state is GL's default */
        bad = memcmp(back, noise + 500, 128) != 0;
        CHECK_INT(bad, 0);
        if (bad)
            printf("  glPolygonStipple, unpack state %lu\n", (unsigned long) i);
        /* and out again, the rest of the program's memory as it was */
        memset(mem, 0x5a, sizeof(mem));
        memcpy(was, mem, sizeof(mem));
        Bits(bit_store[i], was, back, 32, 32);
        SetBits(0, bit_store[i]);
        tab.GLGetPolygonStipple(X, mem);
        bad = memcmp(mem, was, sizeof(mem)) != 0;
        CHECK_INT(bad, 0);
        if (bad)
            printf("  glGetPolygonStipple, pack state %lu\n", (unsigned long) i);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    }
}

static void test_palstore(void)
{
    static UBYTE ref[3][TEXELS], out[TEXELS];
    ULONG i, k, n;

    for (i = 0; i < 2; i++)
    {
        Fresh(0);
        tab.GLBindTexture(X, GL_TEXTURE_2D, COPYTEX);
        tab.GLColorTable(X, GL_TEXTURE_2D, GL_RGB, 256, GL_RGB, GL_UNSIGNED_BYTE, noise + 3000);
        Hostile(i);
        for (k = 0; k < 3; k++)
        {
            if (k == 0)
                tab.GLTexImage2D(X, GL_TEXTURE_2D, 0, GL_RGBA8, 32, 16, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE,
                                 Lay(i, noise, 32, 16, 1, 1));
            else if (k == 1)
                tab.GLTexSubImage2D(X, GL_TEXTURE_2D, 0, 3, 2, 21, 13, GL_COLOR_INDEX, GL_UNSIGNED_BYTE,
                                    Lay(i, noise + 700, 21, 13, 1, 1));
            else
            {
                memset(image, 0xee, sizeof(image));         /* the program's image is gone */
                tab.GLColorTable(X, GL_TEXTURE_2D, GL_RGB, 256, GL_RGB, GL_UNSIGNED_BYTE, noise + 5000);
            }
            Kept(i);
            n = Texels(COPYTEX, i ? out : ref[k]);
            CHECK(k == 0 || memcmp(i ? out : ref[k], ref[k - 1], n) != 0);
            if (i && memcmp(ref[k], out, n) != 0)
            {
                CHECK(0);
                printf("  an index image, step %lu: not as with GL's default pixel store\n", (unsigned long) k);
            }
        }
    }
}

/* the program's memory, as the pack state says, against tight rows */
static void test_rdstore(void)
{
    static const struct { GLenum format, type; ULONG n, s; } as[] = {
        { GL_RGBA, GL_UNSIGNED_BYTE, 4, 1 }, { GL_RGB, GL_UNSIGNED_BYTE, 3, 1 }, { GL_LUMINANCE, GL_UNSIGNED_BYTE, 1, 1 },
        { GL_RGB, GL_UNSIGNED_SHORT, 3, 2 }, { GL_RGBA, GL_FLOAT, 4, 4 }
    };
    static UBYTE mem[40000], was[40000], tight[TEXELS];
    ULONG m, i, f, j, k, stride, bad;
    UBYTE *p;

    for (m = 0; m < NMODE; m++)
        for (f = 0; f < 5; f++)
            for (i = 0; i < 2; i++)                 /* the window, an object */
            {
                Fresh(m);
                Paint();
                Bind(i);
                tab.GLPixelStorei(X, GL_PACK_ALIGNMENT, 1);
                tab.GLReadPixels(X, 3, 4, 21, 13, as[f].format, as[f].type, tight);
                Hostile(1);
                memset(mem, 0x5a, sizeof(mem));
                memcpy(was, mem, sizeof(mem));
                stride = 77 * as[f].n * as[f].s;
                if (as[f].s < 8)
                    stride = (stride + 7) & ~7UL;
                for (j = 0; j < 13; j++)
                {
                    p = was + (j + 2) * stride + 3 * as[f].n * as[f].s;
                    for (k = 0; k < 21 * as[f].n * as[f].s; k++)
                        p[k - k % as[f].s + as[f].s - 1 - k % as[f].s] = tight[j * 21 * as[f].n * as[f].s + k];
                }
                tab.GLReadPixels(X, 3, 4, 21, 13, as[f].format, as[f].type, mem);
                Kept(1);
                for (k = bad = 0; k < sizeof(mem); k++)
                    bad += mem[k] != was[k];
                CHECK_INT(bad, 0);
            }
    for (m = 0; m < NMODE; m++)
        for (i = 0; i < 2; i++)
        {
            Fresh(m);
            Paint();
            Hostile(i);
            tab.MGLWriteShotPPM(X, "RAM:shot.ppm");
            CHECK(file_len > W_ * H_ * 3);
            if (i == 0)
                memcpy(was, file, file_len);
            CHECK(memcmp(was, file, file_len) == 0);
            tab.GLBindTexture(X, GL_TEXTURE_2D, COPYTEX);
            Hook_GLCompressedTexImage2D(X, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 16, 16, 0, 128, noise);
            Hook_GLCompressedTexSubImage2D(X, GL_TEXTURE_2D, 0, 4, 8, 8, 4, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 16, noise + 300);
            k = Texels(COPYTEX, i ? mem : tight);
            CHECK(k != 0 && memcmp(tight, i ? mem : tight, k) == 0);
            tab.GLBindTexture(X, GL_TEXTURE_2D, MIPTEX);
            tab.GLGenerateMipmap(X, GL_TEXTURE_2D);
            Kept(i);
            k = Texels(MIPTEX, i ? mem : ref2);
            CHECK(k != 0 && memcmp(ref2, i ? mem : ref2, k) == 0);
        }
}

static void test_stipple(void)
{
    static ULONG out[W_ * H_];
    GLubyte p[128], back[128];
    ULONG m, k, i, bad, rows[32];
    ULONG *from;

    for (m = 0; m < NMODE; m++)
        for (k = 0; k < 4; k++)
        {
            Fresh(m);
            Pattern(k, p);
            tab.GLPolygonStipple(X, p);
            tab.MGLSetState(X, GL_POLYGON_STIPPLE, GL_TRUE);
            from = cs.ptr;
            Rect(0xffffffUL, -1.0f, -1.0f, 1.0f, 1.0f);
            CHECK_INT(StippleSent(from, rows), 32);
            Through(rows, out);
            for (i = bad = 0; i < W_ * H_; i++)
                bad += out[i] != (((p[4 * ((i / W_) % 32) + (i % 32) / 8] >> (7 - i % 8)) & 1) ? rx * ry : 0);
            if (k == 3 && rx == 2)
                CHECK(bad != 0);                    /* the limit: half as wide, as up to 0.76 */
            else
                CHECK_INT(bad, 0);
            tab.GLGetPolygonStipple(X, back);       /* the program's own */
            CHECK(memcmp(back, p, 128) == 0);
            from = cs.ptr;                          /* sent once */
            Rect(0xffffffUL, -1.0f, -1.0f, 1.0f, 1.0f);
            CHECK_INT(StippleSent(from, rows), 0);
            /* an object's pixels are the program's: rows from the bottom up */
            Bind(1);
            from = cs.ptr;
            Rect(0xffffffUL, -1.0f, -1.0f, 1.0f, 1.0f);
            CHECK_INT(StippleSent(from, rows), 32);
            for (i = bad = 0; i < 32; i++)
                bad += rows[i] != (((ULONG) p[4 * i] << 24) | ((ULONG) p[4 * i + 1] << 16)
                                   | ((ULONG) p[4 * i + 2] << 8) | p[4 * i + 3]);
            CHECK_INT(bad, 0);
            CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        }
}

static void test_resize(void)
{
    ULONG m, to, i;

    for (m = 0; m < NMODE; m++)
    {
        /* to what the back buffer has already */
        Fresh(m);
        reopened = 0;
        CHECK_INT(Hook_MGLResizeContext(X, W_ * rx, H_ * ry), GL_TRUE);
        CHECK_INT(rgl.rad.show_w, W_ * rx);
        CHECK_INT(rgl.rad.show_h, H_ * ry);
        CHECK_INT(core.target.width, W_ * rx * rx);
        CHECK_INT(core.target.height, H_ * ry * ry);
        CHECK_INT(reopened, m != 0);
        /* the supersampling another at the new size: the program's state stays,
         * in the window and in an object bound meanwhile */
        for (to = 0; to < NMODE; to++)
            for (i = 0; i < 2; i++)
            {
                Fresh(m);
                tab.GLViewport(X, 5, 7, 40, 30);
                tab.GLScissor(X, 9, 11, 33, 21);
                tab.GLLineWidth(X, 3.0f);
                Bind(i);
                next_rx = mode_rx[to];
                next_ry = mode_ry[to];
                CHECK_INT(Hook_MGLResizeContext(X, W_ - 4, H_ - 4), GL_TRUE);
                Box(GL_VIEWPORT, 5, 7, 40, 30);
                Box(GL_SCISSOR_BOX, 9, 11, 33, 21);
                CHECK(Get1(GL_LINE_WIDTH) == 3.0f);
                CHECK(Get1(GL_POINT_SIZE) == 1.0f);
                Bind(0);
                Box(GL_VIEWPORT, 5, 7, 40, 30);
                Box(GL_SCISSOR_BOX, 9, 11, 33, 21);
                CHECK(Get1(GL_LINE_WIDTH) == 3.0f);
                CHECK(Get1(GL_POINT_SIZE) == 1.0f);
                CHECK_INT(core.vp_w, 40 * mode_rx[to]);
                CHECK_INT(core.sc_h, 21 * mode_ry[to]);
            }
    }
}

/* one point, its size its alpha times 255 of the program's pixels */
static void Dot(float x, float y, ULONG size)
{
    tab.GLColor4f(X, 1.0f, 0.5f, 0.0f, (float) size / 255.0f);
    tab.GLBegin(X, GL_POINTS);
    tab.GLVertex4f(X, x, y, 0.0f, 1.0f);
    tab.GLEnd(X);
}

static void test_sprites(void)
{
    static const float scale[4] = { 255.0f, 0.0f, 0.0f, 0.0f };
    const char *why;
    ULONG m, from, i;

    for (m = 0; m < NMODE; m++)
    {
        if (m == 1)
            continue;                       /* (1 x 2: the back buffer's sizes) */
        Fresh(m);
        CHECK_INT(VProg_Load(&prog, vp_sprite, sizeof(vp_sprite), &why), 0);
        VProg_Local(&prog, 0, scale);
        tab.MGLSetState(X, GL_VERTEX_PROGRAM_POINT_SIZE_ARB, GL_TRUE);
        VProg_Bind(&core, &prog);
        VProg_Enable(&core, 1);
        Rgltab_Arm(&core);                  /* (rglprog.c's) */
        Ortho((double) W_, (double) H_);
        Dot(12.0f, 14.0f, 8);
        Same(m, "a program's point in the window");
        Bind(1);
        tab.GLViewport(X, 0, 0, F_, F_);
        Ortho((double) F_, (double) F_);
        Dot(10.0f, 9.0f, 6);
        SameObject(m, "a program's point in an object");
        Bind(0);
        tab.GLViewport(X, 0, 0, W_, H_);
        Ortho((double) W_, (double) H_);
        Dot(40.0f, 30.0f, 10);
        Same(m, "a program's point in the window again");
        VProg_Enable(&core, 0);
    }
    /* supersampling off, on and off again by a resize: the size on the card */
    Fresh(0);
    CHECK_INT(VProg_Load(&prog, vp_sprite, sizeof(vp_sprite), &why), 0);
    VProg_Local(&prog, 0, scale);
    tab.MGLSetState(X, GL_VERTEX_PROGRAM_POINT_SIZE_ARB, GL_TRUE);
    VProg_Bind(&core, &prog);
    VProg_Enable(&core, 1);
    Rgltab_Arm(&core);
    Ortho((double) W_, (double) H_);
    for (i = 0; i < 3; i++)
    {
        next_rx = next_ry = (i == 1) ? 2 : 1;
        CHECK_INT(Hook_MGLResizeContext(X, W_ - 16 * i, H_), GL_TRUE);
        rx = next_rx;
        ry = next_ry;
        tab.GLClear(X, GL_COLOR_BUFFER_BIT);
        Draw();
        from = sim.pixels;
        Dot(12.0f, 14.0f, 8);
        Draw();
        CHECK_INT(sim.pixels - from, 64 * rx * ry);
    }
    VProg_Enable(&core, 0);
}

int main(int argc, char **argv)
{
    (void) argv;
    verbose = argc > 1;
    vram = (ULONG *) malloc(VRAM_SIZE);
    if (vram == NULL)
        return 1;
    Noise();
    test_state();
    test_sizes();
    test_object();
    test_mipmaps();
    test_pixels();
    test_read();
    test_copy();
    test_shot();
    test_accum();
    test_accstore();
    test_cpystore();
    test_imgstore();
    test_mipstore();
    test_bitstore();
    test_palstore();
    test_rdstore();
    test_stipple();
    test_resize();
    test_sprites();
    return tk_done("test_ss");
}
