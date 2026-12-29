/*
 * test_coord4.c -- texture coordinates of four, a q of its own at each vertex
 * (src/core/coord4.c, lib/rglcoord4.c, 2026-12-29): what a draw shows against
 * GL's definition, worked out here in double: s t r q through glTexGen and the
 * texture matrix, carried over the primitive with perspective, divided by q at
 * each pixel. Nothing of that comes from the library.
 *
 * The program keeps GL's state itself (struct Unit: the current coordinates,
 * matrix and planes of each unit) and a picture of what every pixel must show
 * (pix): two units' texels, whose colours say where they are, unit A's in red
 * and green, unit B's in blue and alpha. Draws lie over each other and reach
 * past the window. A pixel too near an edge or a texel's border to be told
 * counts as not known until something covers it.
 *
 * The draws go through the task's table and the library's own rgltable.c,
 * rgl31.c, rglcoord4.c and rgldlist.c, the frame of test_fbolist.c:
 *   ways     glBegin with glTexCoord2f, 2fv, 4f, 4fv and glMultiTexCoord mixed or
 *            left out, glDrawArrays, glDrawElements, glDrawRangeElements,
 *            glMultiDrawArrays, glArrayElement mixed with the others,
 *            glInterleavedArrays; each in a display list as well; locked, several
 *            draws a lock, other numbers in the same arrays
 *   q        1; above 0; below 0; both signs in a primitive; 0; a first one
 *            behind any number of vertices, up to 340
 *   modes    all ten, the vertices of quads and polygons on one plane, so that
 *            it does not matter how the card cuts them
 *   units    any two of the six, a third beside them, one a cube map
 *   beside   texture matrices with and without a q row, glTexGen, lighting, fog, a clip
 *            plane, vertex blending, polygon modes, point sprites, a GLU disk, a
 *            shader that divides and one that does not, a program that hands
 *            on two coordinates and one that hands on four
 *   lost     the state forgotten between draws and in the middle of one, at
 *            any place of the command buffer
 *   shared   a task on the shared table (glTexCoord4f divides at the call)
 *
 * The rest is not random: glGet, the way back to two coordinates, errors, a 3D
 * texture's vertices, the stream of a program that never had a q.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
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
#include "r200reg.h"
#include "r2pm4.h"
#include "r2pvs.h"
#include "fshader.h"
#include "r2afs.h"
#include "r200sim.h"
#include "vaprule.h"
#include "vp_transform.h"
#include "vpt_coord4.h"

/* (libmock.h's headers have none of them; compat.c, too) */
#ifndef GL_T4F_V4F
#define GL_T4F_V4F          0x2a28UL
#endif
#ifndef GL_T2F_C4F_N3F_V3F
#define GL_T2F_C4F_N3F_V3F  0x2a2cUL
#endif
#ifndef GL_T4F_C4F_N3F_V4F
#define GL_T4F_C4F_N3F_V4F  0x2a2dUL
#endif

#define W_          320
#define H_          200
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00180000UL
#define SCREEN_GPU  0x00200000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00200000UL
#define VRAM_SIZE   0x00800000UL
#define STREAM_DW   1500000UL
#define MAXV        340
#define NONE        CORE_UNITS          /* no second unit */

static ULONG *stream;
static ULONG *vram;
static struct Rgl rgl;                  /* the context: its core first */
#define core (rgl.core)
#define X ((GLcontext) &rgl)
static struct R2Cs cs;
static struct Sim sim;
static ULONG ran;                       /* dwords of the stream the card has had */
static MGLDispatchTable tab;            /* the task's table: every call */
static ULONG shared;                    /* the task has none of its own: no polygon modes, sprites, programs, blending */
static GLUquadricObj quad;
static int verbose;

static ULONG rnd;
static ULONG Rand(ULONG n) { rnd = (rnd * 1103515245UL + 12345UL) & 0xffffffffUL; return (rnd >> 16) % n; }

/* --- exec, and the slots of rgl.c and rglcompat.c (test_fbolist.c) --------------------------- */

GLcontext Rgl_CurrentContext;
struct Rgl *rgl_list;
const char Back_IdString[] = "";

APTR AllocVec(ULONG size, ULONG flags) { return (flags & MEMF_CLEAR) ? calloc(1, size) : malloc(size); }
void FreeVec(APTR mem) { free(mem); }
APTR AllocMem(ULONG size, ULONG flags) { return AllocVec(size, flags); }
void CopyMem(const void *from, void *to, ULONG size) { memcpy(to, from, size); }
void Forbid(void) { }
void Permit(void) { }
static char task_me;
struct Task *FindTask(STRPTR name) { (void) name; return (struct Task *) (void *) &task_me; }
struct MsgPort *FindPort(STRPTR name) { (void) name; return NULL; }
LONG EasyRequest(struct Window *w, struct EasyStruct *es, ULONG *idcmp, ...) { (void) w; (void) es; (void) idcmp; return 0; }
void CurrentTime(ULONG *s, ULONG *us) { *s = 1; *us = 0; }
void SetWindowTitles(struct Window *w, UBYTE *title, UBYTE *screen) { (void) w; (void) title; (void) screen; }
/* the vertex blending on the CPU: r200sim.c does not draw the TCL's */
LONG GetVar(STRPTR name, STRPTR buf, LONG size, LONG flags)
{
    (void) flags;
    if (strcmp((const char *) name, "RadeonGLBlendProbe") != 0 || size < 2)
        return -1;
    strcpy((char *) buf, "8");
    return 1;
}

const struct RglProgIface *RglProg_IfaceBase(void) { return NULL; }
void Ss_Window(struct Core *c, ULONG *rx, ULONG *ry) { (void) c; *rx = *ry = 1; }
const struct RglProgIface *RglProg_Iface(void);
MGLDispatchTable *Shell_TaskTable(void) { return shared ? NULL : &tab; }
struct Core *Rglc_TaskCore(void) { return &core; }
void RglHook_GLNewList(GLcontext context, GLuint list, GLenum mode);
void Rgldl_FreeBase(struct Rgl *r);
void FixHook_GLNewList(GLcontext context, GLuint list, GLenum mode) { RglHook_GLNewList(context, list, mode); }
void RglHook_MGLDeleteContext(GLcontext context)
{
    rgl_list = NULL;
    Rgldl_FreeBase((struct Rgl *) context);
}

#define T0(n, call)             static void T_##n(GLcontext x) { (void) x; call; }
#define T1(n, a, call)          static void T_##n(GLcontext x, a p) { (void) x; call; }
#define T2(n, a, b, call)       static void T_##n(GLcontext x, a p, b q) { (void) x; call; }
#define T3(n, a, b, c, call)    static void T_##n(GLcontext x, a p, b q, c r) { (void) x; call; }
#define T4(n, a, b, c, d, call) static void T_##n(GLcontext x, a p, b q, c r, d s) { (void) x; call; }
T1(GLBegin, GLenum, Core_Begin(&core, p))
T0(GLEnd, Core_End(&core))
T4(GLVertex4f, GLfloat, GLfloat, GLfloat, GLfloat, Core_Vertex4f(&core, p, q, r, s))
T1(GLVertex3fv, GLfloat *, Core_Vertex4f(&core, p[0], p[1], p[2], 1.0f))
T3(GLNormal3f, GLfloat, GLfloat, GLfloat, Core_Normal3f(&core, p, q, r))
T1(GLNormal3fv, GLfloat *, Core_Normal3f(&core, p[0], p[1], p[2]))
T4(GLColor4f, GLfloat, GLfloat, GLfloat, GLfloat, Core_Color4f(&core, p, q, r, s))
void Hook_GLTexCoord2f(GLcontext x, GLfloat s, GLfloat t) { (void) x; Core_TexCoord2f(&core, s, t); }
T1(GLTexCoord2fv, GLfloat *, Core_TexCoord2f(&core, p[0], p[1]))
T4(GLTexCoord4f, GLfloat, GLfloat, GLfloat, GLfloat, Core_TexCoord4f(&core, p, q, r, s))
T1(GLTexCoord4fv, GLfloat *, Core_TexCoord4f(&core, p[0], p[1], p[2], p[3]))
T3(GLMultiTexCoord2fARB, GLenum, GLfloat, GLfloat, Core_MultiTexCoord2f(&core, p, q, r))
T2(GLMultiTexCoord2fvARB, GLenum, GLfloat *, Core_MultiTexCoord2f(&core, p, q[0], q[1]))
T0(GLLoadIdentity, Core_LoadIdentity(&core))
T0(GLPushMatrix, Core_PushMatrix(&core))
T0(GLPopMatrix, Core_PopMatrix(&core))
T3(GLTranslatef, GLfloat, GLfloat, GLfloat, Core_Translatef(&core, p, q, r))
T4(GLRotatef, GLfloat, GLfloat, GLfloat, GLfloat, Core_Rotatef(&core, p, q, r, s))
T4(GLViewport, GLint, GLint, GLsizei, GLsizei, Core_Viewport(&core, p, q, (LONG) r, (LONG) s))
T2(GLGetIntegerv, GLenum, GLint *, Core_GetIntegerv(&core, p, q))
T4(GLScissor, GLint, GLint, GLsizei, GLsizei, Core_Scissor(&core, p, q, (LONG) r, (LONG) s))
T2(GLBindTexture, GLenum, GLuint, Core_BindTexture(&core, p, q))
T3(GLTexEnvi, GLenum, GLenum, GLint, Core_TexEnvi(&core, p, q, r))
T3(GLTexParameteri, GLenum, GLenum, GLint, Core_TexParameteri(&core, p, q, r))
T1(GLActiveTextureARB, GLenum, Core_ActiveTexture(&core, p))
T1(GLClientActiveTextureARB, GLenum, Core_ClientActiveTexture(&core, p))
T2(MGLSetState, GLenum, GLboolean, Core_Enable(&core, p, q))
static GLboolean T_GLIsEnabled(GLcontext x, GLenum c) { (void) x; return (GLboolean) Core_IsEnabled(&core, c); }
T2(GLPolygonMode, GLenum, GLenum, Rgltab_PolygonMode(&core, p, q))
T1(GLClear, GLbitfield, Core_Clear(&core, (ULONG) p))
T3(GLDrawArrays, GLenum, GLint, GLsizei, Core_DrawArrays(&core, p, q, (LONG) r))
void RglHook_GLDrawElements(GLcontext x, GLenum m, GLsizei n, GLenum t, const GLvoid *i) { (void) x; Core_DrawElements(&core, m, (LONG) n, t, i); }
static void T_GLMultiDrawArrays(GLcontext x, GLenum m, const GLint *f, const GLsizei *n, GLsizei k)
{
    LONG count[8];                      /* (GLsizei is a long: 64 bits here) */
    ULONG i;

    (void) x;
    for (i = 0; i < (ULONG) k; i++)
        count[i] = (LONG) n[i];
    Core_MultiDrawArrays(&core, m, (const LONG *) f, count, (LONG) k);
}
T1(GLArrayElement, GLint, Core_ArrayElement(&core, p))
T1(GLEnableClientState, GLenum, Core_EnableClientState(&core, p, 1))
T1(GLDisableClientState, GLenum, Core_EnableClientState(&core, p, 0))
void Hook_GLVertexPointer(GLcontext x, GLint n, GLenum t, GLsizei s, const GLvoid *p) { (void) x; Core_VertexPointer(&core, n, t, (LONG) s, p); }
void Hook_GLColorPointer(GLcontext x, GLint n, GLenum t, GLsizei s, const GLvoid *p) { (void) x; Core_ColorPointer(&core, n, t, (LONG) s, p); }
void Hook_GLTexCoordPointer(GLcontext x, GLint n, GLenum t, GLsizei s, const GLvoid *p) { (void) x; Core_TexCoordPointer(&core, n, t, (LONG) s, p); }
void Hook_GLNormalPointer(GLcontext x, GLenum t, GLsizei s, const GLvoid *p) { (void) x; Core_NormalPointer(&core, t, (LONG) s, p); }
void Hook_GLIndexPointer(GLcontext x, GLenum t, GLsizei s, const GLvoid *p) { (void) x; (void) t; (void) s; (void) p; }
void Hook_GLEdgeFlagPointer(GLcontext x, GLsizei s, const GLvoid *p) { (void) x; (void) s; (void) p; }
void Hook_GLInterleavedArrays(GLcontext x, GLenum f, GLsizei s, const GLvoid *p) { (void) x; Core_InterleavedArrays(&core, f, (LONG) s, p); }
T0(GLUnlockArrays, Core_UnlockArrays(&core))
T1(GLPointSize, GLfloat, Core_PointSize(&core, p))
void RglHook_GLMatrixMode(GLcontext x, GLenum m) { (void) x; Core_MatrixMode(&core, m); }
void Ss_Units(GLcontext x, ULONG *rx, ULONG *ry) { (void) x; *rx = *ry = 1; }
UBYTE *Ss_CopyRect(struct Rgl *r, LONG x, LONG y, LONG w, LONG h) { (void) r; (void) x; (void) y; (void) w; (void) h; return NULL; }
void SsHook_GLReadPixels(GLcontext x, GLint a, GLint b, GLsizei w, GLsizei h, GLenum f, GLenum t, GLvoid *p)
{ (void) x; (void) a; (void) b; (void) w; (void) h; (void) f; (void) t; (void) p; }
void RglHook_GLCopyTexSubImage2D(GLcontext x, GLenum t, GLint l, GLint xo, GLint yo, GLint a, GLint b, GLsizei w, GLsizei h)
{ (void) x; (void) t; (void) l; (void) xo; (void) yo; (void) a; (void) b; (void) w; (void) h; }
static void T_GLUDisk(GLUquadricObj *q, GLdouble in, GLdouble out, GLint sl, GLint lo)
{
    if (core.vp != NULL && VProg_Prepare(&core))
        return;
    Core_Disk(&core, &q->q, (float) in, (float) out, sl, lo);
}

const MGLDispatchTable MiniGLDispatchTable =
{
    .currentContext = &Rgl_CurrentContext,
    .GLBegin = T_GLBegin, .GLEnd = T_GLEnd, .GLVertex4f = T_GLVertex4f, .GLVertex3fv = T_GLVertex3fv,
    .GLNormal3f = T_GLNormal3f, .GLNormal3fv = T_GLNormal3fv, .GLColor4f = T_GLColor4f,
    .GLTexCoord2f = Hook_GLTexCoord2f, .GLTexCoord2fv = T_GLTexCoord2fv, .GLTexCoord4f = T_GLTexCoord4f,
    .GLTexCoord4fv = T_GLTexCoord4fv, .GLMultiTexCoord2fARB = T_GLMultiTexCoord2fARB,
    .GLMultiTexCoord2fvARB = T_GLMultiTexCoord2fvARB, .GLLoadIdentity = T_GLLoadIdentity,
    .GLPushMatrix = T_GLPushMatrix, .GLPopMatrix = T_GLPopMatrix, .GLTranslatef = T_GLTranslatef,
    .GLRotatef = T_GLRotatef, .GLViewport = T_GLViewport, .GLGetIntegerv = T_GLGetIntegerv,
    .GLScissor = T_GLScissor, .GLBindTexture = T_GLBindTexture, .GLTexEnvi = T_GLTexEnvi,
    .GLTexParameteri = T_GLTexParameteri, .GLActiveTextureARB = T_GLActiveTextureARB,
    .GLClientActiveTextureARB = T_GLClientActiveTextureARB, .MGLSetState = T_MGLSetState,
    .GLIsEnabled = T_GLIsEnabled, .GLPolygonMode = T_GLPolygonMode, .GLClear = T_GLClear,
    .GLDrawArrays = T_GLDrawArrays, .GLDrawElements = Hook_GLDrawElements,
    .GLDrawRangeElements = Hook_GLDrawRangeElements, .GLMultiDrawArrays = T_GLMultiDrawArrays,
    .GLArrayElement = T_GLArrayElement, .GLEnableClientState = T_GLEnableClientState,
    .GLDisableClientState = T_GLDisableClientState, .GLVertexPointer = Hook_GLVertexPointer,
    .GLColorPointer = Hook_GLColorPointer, .GLTexCoordPointer = Hook_GLTexCoordPointer,
    .GLNormalPointer = Hook_GLNormalPointer, .GLInterleavedArrays = Hook_GLInterleavedArrays,
    .GLLockArrays = Hook_GLLockArrays, .GLUnlockArrays = T_GLUnlockArrays, .GLPointSize = T_GLPointSize,
    .GLUDisk = T_GLUDisk,
    /* the library's own */
    .GLMatrixMode = Hook_GLMatrixMode, .GLNewList = Hook_GLNewList, .GLEndList = Hook_GLEndList,
    .GLCallList = Hook_GLCallList, .GLClipPlane = Hook_GLClipPlane, .GLVertexBlendARB = Hook_GLVertexBlendARB,
    .GLWeightfvARB = Hook_GLWeightfvARB
};

/* --- GL's state, kept here -------------------------------------------------------------------- */

struct Unit
{
    ULONG on;
    ULONG size[2];                      /* its texture's; 0: a cube map */
    double m[16];                       /* the texture matrix, column-major as GL has it */
    ULONG r_col, q_row;                 /* ... reads r, makes a q */
    ULONG gen, gmode[4];                /* glTexGen: S 1 .. Q 8 */
    double plane[4][4];                 /* in eye coordinates for GL_EYE_LINEAR */
    double cur[4];                      /* the current coordinates; */
    ULONG undef;                        /* ... GL does not say what they are (an array's draw) */
};
static struct Unit gl[CORE_UNITS];
static ULONG ua, ub, uc;                /* the two judged units, one beside them; NONE */
static double mv_x, mv_y, mv_s;         /* the modelview: scaled, then moved */
static ULONG persp;                     /* the projection: w = 1 + z / 8 */

#define K_FF    0
#define K_STR   1                       /* a shader that takes s, t, r as they are */
#define K_DQ    2                       /* ... divided by q */
#define K_VP    3                       /* a program that writes s, t, 0, 1 */
#define K_VP4   4                       /* ... unit 0's four, unit 1's two */
static ULONG kind;

/* A vertex: its place in object coordinates, the coordinates GL has for it */
struct Vtx { double pos[3]; double tc[CORE_UNITS][4]; };
struct Prim { ULONG mode, n; struct Vtx v[MAXV]; };

/* What a pixel shows: each unit's two bytes, known or not, and who drew it */
struct Pix { UBYTE known[2]; UBYTE c[4]; UWORD id; };
static struct Pix pix[H_][W_];

/* the draws of a frame, for the counts and for what a FAIL says */
enum { WAY_BEGIN, WAY_ARRAYS, WAY_ELEMENTS, WAY_RANGE, WAY_MULTI, WAY_ELT, WAY_ILV, WAY_DISK, WAY_SPRITE, WAYS };
static const char *const way_name[WAYS] = { "glBegin", "DrawArrays", "DrawElements", "DrawRangeElements",
    "MultiDrawArrays", "ArrayElement", "InterleavedArrays", "disk", "sprite" };
enum { Q_ONE, Q_ABOVE, Q_BELOW, Q_BOTH, Q_ZERO, Q_LATE, Q_CLASSES };
static const char *const class_name[Q_CLASSES] = { "1", "above 0", "below 0", "both signs", "with 0", "late" };
struct Draw { ULONG way, mode, n, cls[2], array[2], gen[2], q_row[2], cube[2], kind, list, lock, lost, light, blend, pm, again; };
#define MAXD 400
static struct Draw draws[MAXD];
static ULONG ndraws;
static struct Draw now;

static ULONG seen_way[WAYS], seen_class[Q_CLASSES], seen_mode[10], seen_kind[5];
static ULONG seen_gen, seen_row, seen_cube, seen_high, seen_list, seen_lock, seen_lost, seen_light, seen_blend, seen_pm,
             seen_long, seen_again, seen_shared, seen_array[5], not_known, untouched, losses;

/* --- the picture as GL says --------------------------------------------------------------------- */

struct Pt { double x, y, iw; double o[2][4]; };

static void Coords_Out(ULONG u, const struct Vtx *v, double *o)
{
    const struct Unit *g;
    double in[4], obj[4], eye[4];
    const double *p, *at;
    ULONG k, r;

    g = &gl[u];
    if (kind >= K_VP)                   /* no glTexGen, no matrix */
    {
        o[0] = v->tc[u][0];
        o[1] = v->tc[u][1];
        o[2] = (kind == K_VP4 && u == 0) ? v->tc[u][2] : 0.0;
        o[3] = (kind == K_VP4 && u == 0) ? v->tc[u][3] : 1.0;
        return;
    }
    for (k = 0; k < 3; k++)
        obj[k] = v->pos[k];
    eye[0] = obj[0] * mv_s + mv_x;
    eye[1] = obj[1] * mv_s + mv_y;
    eye[2] = obj[2];
    obj[3] = eye[3] = 1.0;
    for (k = 0; k < 4; k++)
    {
        in[k] = v->tc[u][k];
        if (!((g->gen >> k) & 1))
            continue;
        p = g->plane[k];
        at = (g->gmode[k] == GL_OBJECT_LINEAR) ? obj : eye;
        in[k] = p[0] * at[0] + p[1] * at[1] + p[2] * at[2] + p[3] * at[3];
    }
    for (r = 0; r < 4; r++)
        o[r] = g->m[r] * in[0] + g->m[4 + r] * in[1] + g->m[8 + r] * in[2] + g->m[12 + r] * in[3];
}

static void Place(const struct Vtx *v, struct Pt *p)
{
    double w;

    w = persp ? 1.0 + v->pos[2] / 8.0 : 1.0;
    p->x = (v->pos[0] * mv_s + mv_x) / w;
    p->y = (v->pos[1] * mv_s + mv_y) / w;
    p->iw = 1.0 / w;
    if (ua != NONE)
        Coords_Out(ua, v, p->o[0]);
    if (ub != NONE)
        Coords_Out(ub, v, p->o[1]);
}

/* a texel's number along one side of n of them; 0: too near a border */
static int Texel(double v, ULONG n, ULONG repeat, ULONG *at)
{
    double m;

    if (!(fabs(v) < 200.0))
        return 0;
    if (repeat)
        v -= floor(v);
    else if (v < 0.0 || v > 1.0)
        v = (v < 0.0) ? 0.5 / (double) n : 1.0 - 0.5 / (double) n;
    v *= (double) n;
    m = 0.03 + (double) n * 0.0004;
    if (v - floor(v) < m || v - floor(v) > 1.0 - m || v >= (double) n)
        return 0;
    *at = (ULONG) v;
    return 1;
}

/* GL 1.3's table 3.19: the face of a direction and the place on it */
static int Face(const double *d, ULONG *face, double *s, double *t)
{
    static const int cs_[6][2] = { { 2, -1 }, { 2, 1 }, { 0, 1 }, { 0, 1 }, { 0, 1 }, { 0, -1 } };
    static const int ct_[6][2] = { { 1, -1 }, { 1, -1 }, { 2, 1 }, { 2, -1 }, { 1, -1 }, { 1, -1 } };
    double a[3], big;
    int k, m, f;

    for (k = 0; k < 3; k++)
        a[k] = fabs(d[k]);
    m = (a[0] >= a[1] && a[0] >= a[2]) ? 0 : (a[1] >= a[2]) ? 1 : 2;
    big = a[m];
    for (k = 0; k < 3; k++)
        if (k != m && a[k] > big * 0.98)
            return 0;
    if (big < 1e-6)
        return 0;
    f = 2 * m + (d[m] < 0.0);
    *face = (ULONG) f;
    *s = (d[cs_[f][0]] * cs_[f][1] / big + 1.0) / 2.0;
    *t = (d[ct_[f][0]] * ct_[f][1] / big + 1.0) / 2.0;
    return 1;
}

/* the two bytes unit u shows for coordinates o behind its matrix */
static int Bytes(ULONG u, const double *o, UBYTE *c)
{
    const struct Unit *g;
    double q, d[3], s, t;
    ULONG face, col, row, k;

    g = &gl[u];
    q = (kind == K_STR) ? 1.0 : o[3];
    if (fabs(q) < 0.05)
        return 0;
    if (g->size[0] == 0)
    {
        for (k = 0; k < 3; k++)
            d[k] = o[k] / q;
        if (!Face(d, &face, &s, &t) || !Texel(s, 8, 0, &col) || !Texel(t, 8, 0, &row))
            return 0;
        c[0] = (UBYTE) (face * 32 + 16);
        c[1] = (UBYTE) (col * 32 + row * 4 + 2);
        return 1;
    }
    if (!Texel(o[0] / q, g->size[0], g->size[0] == 64, &col) || !Texel(o[1] / q, g->size[1], g->size[0] == 64, &row))
        return 0;
    c[0] = (UBYTE) (col * 4 + 2);
    c[1] = (UBYTE) (row * 4 + 2);
    return 1;
}

static void Dot(LONG x, LONG y, const double o[2][4], ULONG sprite)
{
    struct Pix *p;

    if (x < 0 || y < 0 || x >= W_ || y >= H_)
        return;
    p = &pix[y][x];
    p->id = (UWORD) ndraws;
    p->known[0] = (UBYTE) (ua != NONE && !sprite && Bytes(ua, o[0], p->c));
    p->known[1] = (UBYTE) (ub != NONE && Bytes(ub, o[1], p->c + 2));
}

static void Hide(LONG x, LONG y)
{
    if (x < 0 || y < 0 || x >= W_ || y >= H_)
        return;
    pix[y][x].known[0] = pix[y][x].known[1] = 0;
    pix[y][x].id = (UWORD) ndraws;
}

/* not judged unless coordinates o give the same texels, too */
static void Same(LONG x, LONG y, const double o[2][4])
{
    struct Pix *p;
    UBYTE c[2];

    p = &pix[y][x];
    if (p->known[0] && (!Bytes(ua, o[0], c) || c[0] != p->c[0] || c[1] != p->c[1]))
        p->known[0] = 0;
    if (p->known[1] && (!Bytes(ub, o[1], c) || c[0] != p->c[2] || c[1] != p->c[3]))
        p->known[1] = 0;
}

/* the coordinates at the weights w of a triangle, in perspective */
static void Within(const struct Pt *const *p, const double *w, double o[2][4])
{
    double q;
    int i, j, k;

    for (q = 0.0, i = 0; i < 3; i++)
        q += w[i] * p[i]->iw;
    for (k = 0; k < 2; k++)
        for (j = 0; j < 4; j++)
            for (o[k][j] = 0.0, i = 0; i < 3; i++)
                o[k][j] += w[i] * p[i]->iw * p[i]->o[k][j] / q;
}

/* a filled triangle: hidden along its edges */
static void Tri_(const struct Pt *a, const struct Pt *b, const struct Pt *c)
{
    const struct Pt *p[3];
    double ar, thin, d[3], len[3], w[3], w2[3], o[2][4], px, py;
    LONG x, y, x0, x1, y0, y1;
    int i, n, out, edge;

    p[0] = a; p[1] = b; p[2] = c;
    ar = (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
    if (fabs(ar) < 1e-9)
        return;
    for (thin = 0.0, i = 0; i < 3; i++)
        thin = fmax(thin, hypot(p[(i + 1) % 3]->x - p[i]->x, p[(i + 1) % 3]->y - p[i]->y));
    thin = fabs(ar) / thin;             /* its height: under a pixel the places' rounding shows, not judged */
    x0 = (LONG) floor(fmin(a->x, fmin(b->x, c->x))) - 1;
    x1 = (LONG) floor(fmax(a->x, fmax(b->x, c->x))) + 1;
    y0 = (LONG) floor(fmin(a->y, fmin(b->y, c->y))) - 1;
    y1 = (LONG) floor(fmax(a->y, fmax(b->y, c->y))) + 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W_ - 1) x1 = W_ - 1;
    if (y1 > H_ - 1) y1 = H_ - 1;
    for (i = 0; i < 3; i++)
        len[i] = hypot(p[(i + 2) % 3]->x - p[(i + 1) % 3]->x, p[(i + 2) % 3]->y - p[(i + 1) % 3]->y);
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++)
        {
            px = x + 0.5;
            py = y + 0.5;
            out = edge = 0;
            for (i = 0; i < 3; i++)
            {
                const struct Pt *e = p[(i + 1) % 3], *f = p[(i + 2) % 3];

                w[i] = ((f->x - e->x) * (py - e->y) - (f->y - e->y) * (px - e->x)) / ar;
                d[i] = w[i] * fabs(ar) / len[i];    /* pixels from the edge */
                out |= d[i] < -0.02;
                edge |= d[i] < 0.02;
            }
            if (out)
                continue;
            if (edge || thin < 1.0)
            {
                Hide(x, y);
                continue;
            }
            Within(p, w, o);
            Dot(x, y, (const double (*)[4]) o, 0);
            /* the same a hundredth of a pixel on, or it is not judged: q
             * goes through 0 somewhere, and what is near is steep */
            for (n = 0; n < 2; n++)
            {
                for (i = 0; i < 3; i++)
                {
                    const struct Pt *e = p[(i + 1) % 3], *f = p[(i + 2) % 3];

                    w2[i] = w[i] + 0.01 * (n ? f->x - e->x : e->y - f->y) / ar;
                }
                Within(p, w2, o);
                Same(x, y, (const double (*)[4]) o);
            }
        }
}

/* a line along a row or a column of pixels, from a quarter of one to a quarter
 * of another (what is drawn half a pixel on from there is in no doubt); its
 * ends hidden, and what differs a quarter of a pixel on not judged */
static void Line_(const struct Pt *a, const struct Pt *b)
{
    double f, g, o[2][4], iw;
    LONG n, i, x, y;
    int j, k, side;

    n = (LONG) (fmax(fabs(b->x - a->x), fabs(b->y - a->y)) + 0.5);
    for (i = 0; i < n; i++)
    {
        f = (i + 0.5) / n;
        x = (LONG) floor(a->x + (b->x - a->x) * f);
        y = (LONG) floor(a->y + (b->y - a->y) * f);
        if (i == 0 || i == n - 1)
        {
            Hide(x, y);
            continue;
        }
        for (side = 0; side < 3; side++)
        {
            g = f + (side == 0 ? 0.0 : side == 1 ? 0.25 : -0.25) / n;
            iw = a->iw * (1.0 - g) + b->iw * g;
            for (k = 0; k < 2; k++)
                for (j = 0; j < 4; j++)
                    o[k][j] = (a->iw * a->o[k][j] * (1.0 - g) + b->iw * b->o[k][j] * g) / iw;
            if (side == 0)
                Dot(x, y, (const double (*)[4]) o, 0);
            else if (x >= 0 && y >= 0 && x < W_ && y < H_)
                Same(x, y, (const double (*)[4]) o);
        }
    }
}

static void Point_(const struct Pt *a) { Dot((LONG) floor(a->x), (LONG) floor(a->y), a->o, 0); }

static void Note(void)
{
    if (ndraws >= MAXD)
    {
        printf("too many draws\n");
        exit(1);
    }
    now.kind = kind;
    draws[ndraws] = now;
    ndraws++;
}

/* A primitive goes into the picture */
static void Model(const struct Prim *p)
{
    static struct Pt t[MAXV];
    ULONG i, n;

    n = p->n;
    for (i = 0; i < n; i++)
        Place(&p->v[i], &t[i]);
    now.mode = p->mode;
    now.n = n;
    switch (p->mode)
    {
        case GL_POINTS: for (i = 0; i < n; i++) Point_(&t[i]); break;
        case GL_LINES: for (i = 0; i + 1 < n; i += 2) Line_(&t[i], &t[i + 1]); break;
        case GL_LINE_STRIP: for (i = 0; i + 1 < n; i++) Line_(&t[i], &t[i + 1]); break;
        case GL_LINE_LOOP: for (i = 0; i < n; i++) Line_(&t[i], &t[(i + 1) % n]); break;
        case GL_TRIANGLES: for (i = 0; i + 2 < n; i += 3) Tri_(&t[i], &t[i + 1], &t[i + 2]); break;
        case GL_TRIANGLE_STRIP: for (i = 0; i + 2 < n; i++) Tri_(&t[i], &t[i + 1], &t[i + 2]); break;
        case GL_QUADS:
            for (i = 0; i + 3 < n; i += 4)
            {
                ULONG k;

                if (now.pm == 0)
                {
                    Tri_(&t[i], &t[i + 1], &t[i + 2]);
                    Tri_(&t[i], &t[i + 2], &t[i + 3]);
                }
                for (k = 0; now.pm != 0 && k < 4; k++)
                    if (now.pm == 1)
                        Line_(&t[i + k], &t[i + (k + 1) % 4]);
                    else
                        Point_(&t[i + k]);
            }
            break;
        case GL_QUAD_STRIP:
            for (i = 0; i + 3 < n; i += 2)
            {
                Tri_(&t[i], &t[i + 1], &t[i + 3]);
                Tri_(&t[i], &t[i + 3], &t[i + 2]);
            }
            break;
        default: for (i = 1; i + 1 < n; i++) Tri_(&t[0], &t[i], &t[i + 1]); break;
    }
    Note();
}

/* --- the card ------------------------------------------------------------------------------------ */

static ULONG frame_no;
static ULONG fmt0, fmt1, vec_at;        /* the vertex format and the vector address as they go by, */
static ULONG out1, kinds[CORE_UNITS];   /* ... the TCL's output format, the units' coordinate kinds */

static ULONG Bits(ULONG v, ULONG shift, ULONG mask) { return (v >> shift) & mask; }
static int Finite(ULONG v) { return (v & 0x7f800000UL) != 0x7f800000UL; }

/* dwords of a vertex by the registers; 0 for one of ours that cannot be */
static ULONG FmtDw(ULONG *color)
{
    static const UBYTE col[4] = { 0, 1, 3, 4 };
    ULONG n, u;

    n = 2 + ((fmt0 & R_VTX_Z0) ? 1 : 0) + ((fmt0 & R_VTX_W0) ? 1 : 0) + ((fmt0 & R_VTX_N0) ? 3 : 0);
    *color = n;
    n += col[Bits(fmt0, R_VTX_COLOR_0_SHIFT, 3)];
    for (u = 0; u < 6; u++)
        n += Bits(fmt1, 3 * u, 7);
    return n;
}

/* the vertices are as long as SE_VTX_FMT says, nothing on its way to the
 * card is infinite or no number, and no unit divides by a q that does not
 * leave the TCL (a shader's own kinds apart: one that divides, beside vertices
 * that never had a q, gets two coordinates, as ever) */
static void Rules(const ULONG *s, ULONG n)
{
    ULONG at, h, k, cnt, reg, v, vd, num, color, bad, len, none, u;

    bad = len = none = 0;
    for (at = 0; at < n; at += 1 + cnt)
    {
        h = R2Cs_Swap32(s[at]);
        cnt = 0;
        if (R2_PKT_TYPE(h) == 0)
        {
            cnt = R2_PKT_COUNT(h) + 1;
            for (k = 0; k < cnt; k++)
            {
                v = R2Cs_Swap32(s[at + 1 + k]);
                reg = R2_PKT0_REG(h) + (R2_PKT0_ONE_REG_WR(h) ? 0 : 4 * k);
                if (reg == R_SE_VTX_FMT_0)
                    fmt0 = v;
                else if (reg == R_SE_VTX_FMT_1)
                    fmt1 = v;
                else if (reg == R_SE_TCL_OUTPUT_VTX_FMT_1)
                    out1 = v;
                else if (reg >= R_PP_TXFORMAT_X_0 && (reg - R_PP_TXFORMAT_X_0) % R_PP_TXUNIT_STRIDE == 0
                         && (reg - R_PP_TXFORMAT_X_0) / R_PP_TXUNIT_STRIDE < CORE_UNITS)
                    kinds[(reg - R_PP_TXFORMAT_X_0) / R_PP_TXUNIT_STRIDE] = v & R_TEXCOORD_MASK;
                else if (reg == R_SE_TCL_VECTOR_INDX_REG)
                    vec_at = v & 0xffff;
                else if (reg == R_SE_TCL_VECTOR_DATA_REG)
                    bad += vec_at < R2PVS_PROG0 && !Finite(v);
            }
        }
        else if (R2_PKT_TYPE(h) == 3)
        {
            cnt = R2_PKT_COUNT(h) + 1;
            v = R2Cs_Swap32(s[at + 1]);
            vd = FmtDw(&color);
            if (kind != K_DQ && kind != K_STR
                && (R2_PKT3_OPCODE(h) == R2_OP_3D_DRAW_IMMD_2 || R2_PKT3_OPCODE(h) == R2_OP_3D_LOAD_VBPNTR))
                for (u = 0; u < CORE_UNITS; u++)
                    none += kinds[u] == R200_TEXCOORD_PROJ && Bits(out1, 3 * u, 7) != 0 && Bits(out1, 3 * u, 7) != 4;
            if (R2_PKT3_OPCODE(h) == R2_OP_3D_DRAW_IMMD_2)
            {
                num = v >> 16;
                len += cnt - 1 != num * vd;
                for (k = 0; k + 1 < cnt; k++)
                    if (k % vd != color)
                        bad += !Finite(R2Cs_Swap32(s[at + 2 + k]));
            }
            else if (R2_PKT3_OPCODE(h) == R2_OP_3D_LOAD_VBPNTR && v == 1)
                len += (R2Cs_Swap32(s[at + 2]) & 0xff) != vd;
        }
    }
    CHECK_INT(len, 0);
    CHECK_INT(bad, 0);
    CHECK_INT(none, 0);
    if (len != 0 || bad != 0 || none != 0)
        printf("  frame %lu, draw %lu, %s: a wrong packet or number, or no q\n", (unsigned long) frame_no,
               (unsigned long) ndraws, way_name[now.way]);
}

/* the card draws what is in the stream */
static void Run(void)
{
    ULONG n;

    n = (ULONG) (cs.ptr - stream);
    if (n <= ran)
        return;
    Rules(stream + ran, n - ran);
    CHECK_INT(VapRule(stream + ran, n - ran, cs.swap, 0), 0);
    Sim_Run(&sim, stream + ran, n - ran);
    ran = n;
    CHECK_INT(cs.error, R2_OK);
    if (sim.unsupported != 0)
        printf("  frame %lu, draw %lu, %s: not to be drawn\n", (unsigned long) frame_no, (unsigned long) ndraws, way_name[now.way]);
    CHECK_INT(sim.unsupported, 0);
    CHECK_INT(sim.pvs_errors, 0);
    sim.unsupported = sim.pvs_errors = 0;
}

/* another context had the card: what a vertex and its coordinates go by is
 * anything */
static void Junk(void)
{
    ULONG u, k;

    sim.reg[R_SE_VTX_FMT_0 / 4] = 0x3fUL;
    sim.reg[R_SE_VTX_FMT_1 / 4] = 0x1234567UL & 0x3ffffUL;
    sim.reg[R_SE_TCL_OUTPUT_VTX_FMT_1 / 4] = 0x9249UL;
    sim.reg[R_RE_CNTL / 4] = 0;
    for (u = 0; u < CORE_UNITS; u++)
        sim.reg[(R_PP_TXFORMAT_X_0 + u * R_PP_TXUNIT_STRIDE) / 4] = 0x70000UL;
    for (k = 0; k < 5; k++)
        sim.reg[R_SE_TCL_TEX_PROC_CTL_2 / 4 + k] = 0xffffffffUL;
    for (k = 0; k < sizeof(sim.vec) / sizeof(sim.vec[0]); k++)
        sim.vec[k] = 1.0e3f;
    fmt0 = fmt1 = out1 = 0;
    memset(kinds, 0, sizeof(kinds));
}

static LONG Need(struct R2Cs *s, ULONG ndw)
{
    if (ndw > (65536UL - 2048) / 2)
        return R2_ETOOBIG;
    losses++;
    Run();
    s->ptr = stream;
    s->end = stream + STREAM_DW;
    s->immd = NULL;
    ran = 0;
    Junk();
    if (losses & 1)
        Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
    else
        Core_Forget(&core);
    return R2_OK;
}

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; Run(); return 0; }

/* --- calls that change the state, here and there ---------------------------------------------- */

static void Mode(ULONG m) { tab.GLMatrixMode(X, m); }
static void Active(ULONG u) { tab.GLActiveTextureARB(X, GL_TEXTURE0_ARB + u); }
static void State(ULONG cap, ULONG on) { tab.MGLSetState(X, cap, (GLboolean) on); }

static void Ident(double *m)
{
    ULONG i;

    for (i = 0; i < 16; i++)
        m[i] = (i % 5 == 0) ? 1.0 : 0.0;
}

/* some multiple of 1/16 in -n/16 .. n/16 */
static double Six(ULONG n) { return ((double) Rand(2 * n + 1) - (double) n) / 16.0; }

static void TexMatrix(ULONG u)
{
    struct Unit *g;
    float f[16];
    ULONG k, i;

    g = &gl[u];
    Ident(g->m);
    k = Rand(5);
    if (k >= 1)
    {
        g->m[0] = (double) (8 + Rand(24)) / 16.0;
        g->m[5] = (double) (8 + Rand(24)) / 16.0;
        g->m[12] = Six(8);
        g->m[13] = Six(8);
    }
    if (k >= 2)
    {
        g->m[1] = Six(8);
        g->m[4] = Six(8);
    }
    if (k >= 3 && !shared && Rand(2))
    {
        g->m[8] = Six(16);
        g->m[9] = Six(16);
    }
    if (k == 4 && g->size[0] != 0)
    {
        g->m[3] = Six(6);
        g->m[7] = Six(6);
        if (g->m[8] != 0.0)
            g->m[11] = Six(6);
        g->m[15] = 1.0 + Six(8);
    }
    g->r_col = g->m[8] != 0.0 || g->m[9] != 0.0 || g->m[11] != 0.0;
    g->q_row = g->m[3] != 0.0 || g->m[7] != 0.0 || g->m[11] != 0.0 || g->m[15] != 1.0;
    for (i = 0; i < 16; i++)
        f[i] = (float) g->m[i];
    Active(u);
    Mode(GL_TEXTURE);
    if (k == 0)
        tab.GLLoadIdentity(X);
    else
        Core_LoadMatrixf(&core, f);
    Mode(GL_MODELVIEW);
}

/* on: the coordinates to make, keep: others that are on already and stay,
 * free_: each vertex has a q */
static void Planes(ULONG u, ULONG on, ULONG keep, ULONG free_)
{
    static const ULONG coord[4] = { GL_S, GL_T, GL_R, GL_Q };
    static const ULONG cap[4] = { GL_TEXTURE_GEN_S, GL_TEXTURE_GEN_T, GL_TEXTURE_GEN_R, GL_TEXTURE_GEN_Q };
    struct Unit *g;
    float f[4];
    ULONG k, i, mode, plain;

    g = &gl[u];
    Active(u);
    mode = Rand(2) ? GL_OBJECT_LINEAR : GL_EYE_LINEAR;
    plain = g->size[0] == 0 && !free_;
    if (plain)
    {
        /* a cube map's r is the vertex's: with a z or a constant in the planes
         * the TCL has no place for it, unless the vertex has a q (texproj.c) */
        mode = GL_OBJECT_LINEAR;
        on &= 7;
    }
    for (k = 0; k < 4; k++)
    {
        if ((keep >> k) & 1)
            continue;
        if ((g->gen ^ on) & (1UL << k))
            State(cap[k], (on >> k) & 1);
        if (!((on >> k) & 1))
            continue;
        g->gmode[k] = mode;
        g->plane[k][0] = (double) ((LONG) Rand(41) - 20) / 1024.0;
        g->plane[k][1] = (double) ((LONG) Rand(41) - 20) / 1024.0;
        g->plane[k][2] = (Rand(2) && !plain) ? Six(3) : 0.0;
        g->plane[k][3] = (Rand(3) && !plain) ? Six(16) : 0.0;
        if (k == 3)
        {
            g->plane[3][0] /= 8.0;
            g->plane[3][1] /= 8.0;
            g->plane[3][3] = 1.5;
        }
        for (i = 0; i < 4; i++)
            f[i] = (float) g->plane[k][i];
        Core_TexGeni(&core, coord[k], GL_TEXTURE_GEN_MODE, mode);
        if (mode == GL_EYE_LINEAR)
        {
            tab.GLPushMatrix(X);
            tab.GLLoadIdentity(X);
        }
        Core_TexGenfv(&core, coord[k], mode == GL_EYE_LINEAR ? GL_EYE_PLANE : GL_OBJECT_PLANE, f, 4);
        if (mode == GL_EYE_LINEAR)
            tab.GLPopMatrix(X);
    }
    g->gen = on | keep;
}

/* Planes the TCL cannot have beside each other: S, T or R alone, each in a
 * mode of its own. Right only where every vertex has a q (coord4.c works them
 * out itself then) */
static void Mixed(ULONG u)
{
    static const ULONG on[6] = { 1, 2, 3, 7, 4, 5 };
    ULONG k, a;

    a = on[Rand(6)];
    for (k = 0; k < 4; k++)
        if ((a >> k) & 1)
            Planes(u, 1UL << k, a & ((1UL << k) - 1), 1);
}

static void View(void)
{
    static const float scale[3] = { 1.0f, 2.0f, 0.5f };
    float m[16];

    mv_s = scale[Rand(3)];
    mv_x = (double) Rand(80) - 40.0;
    mv_y = (double) Rand(80) - 40.0;
    persp = Rand(2);
    memset(m, 0, sizeof(m));
    m[0] = 2.0f / W_;                   /* window x = x / w */
    m[5] = 2.0f / H_;
    m[8] = m[9] = persp ? -0.125f : 0.0f;
    m[10] = 0.01f;
    m[11] = persp ? 0.125f : 0.0f;
    m[12] = m[13] = -1.0f;
    m[15] = 1.0f;
    Mode(GL_PROJECTION);
    Core_LoadMatrixf(&core, m);
    Mode(GL_MODELVIEW);
    memset(m, 0, sizeof(m));
    m[0] = m[5] = (float) mv_s;
    m[10] = m[15] = 1.0f;
    m[12] = (float) mv_x;
    m[13] = (float) mv_y;
    Core_LoadMatrixf(&core, m);
    if (now.blend)
    {
        Mode(GL_MODELVIEW1_ARB);
        Core_LoadMatrixf(&core, m);
        Mode(GL_MODELVIEW);
    }
}

static struct CoreVProg prog, prog4;
static struct CoreFShader fs[2];

static void Use(ULONG k)
{
    if (kind >= K_VP)
        VProg_Enable(&core, 0);
    if (kind == K_STR || kind == K_DQ)
        VProg_FsEnable(&core, 0);
    if (k >= K_VP)
    {
        VProg_Bind(&core, k == K_VP ? &prog : &prog4);
        VProg_Enable(&core, 1);
    }
    if (k == K_STR || k == K_DQ)
    {
        VProg_FsBind(&core, &fs[k - K_STR]);
        VProg_FsEnable(&core, 1);
    }
    kind = k;
    Rgltab_Arm(&core);
}

/* the current coordinates of a unit: tc as GL has them, raw as the program
 * says them (they differ where glTexCoord4f divides, on the shared table).
 * list: in a list being made, where only the table's calls count */
static void Say(ULONG u, const double *tc, const double *raw, ULONG list)
{
    struct Unit *g;
    GLfloat f[4];
    ULONG k, two;

    g = &gl[u];
    if (!g->undef && Rand(3) && memcmp(g->cur, tc, sizeof(g->cur)) == 0)
        return;                         /* nothing said: the one before */
    for (k = 0; k < 4; k++)
        f[k] = (GLfloat) raw[k];
    two = raw[2] == 0.0 && raw[3] == 1.0 && Rand(5) && !(shared && g->size[0] == 0);
    if (two && u == 0 && Rand(4))
    {
        if (Rand(3))
            tab.GLTexCoord2f(X, f[0], f[1]);
        else
            tab.GLTexCoord2fv(X, f);
    }
    else if (two)
    {
        if (Rand(3))
            tab.GLMultiTexCoord2fARB(X, GL_TEXTURE0_ARB + u, f[0], f[1]);
        else
            tab.GLMultiTexCoord2fvARB(X, GL_TEXTURE0_ARB + u, f);
    }
    else if (u == 0)
    {
        if (Rand(3))
            tab.GLTexCoord4f(X, f[0], f[1], f[2], f[3]);
        else
            tab.GLTexCoord4fv(X, f);
    }
    else if (raw[2] == 0.0 && raw[3] == 1.0 && list)
        tab.GLMultiTexCoord2fARB(X, GL_TEXTURE0_ARB + u, f[0], f[1]);
    else
    {
        CHECK(!list);
        Core_MultiTexCoord4f(&core, GL_TEXTURE0_ARB + u, f[0], f[1], f[2], f[3]);
    }
    memcpy(g->cur, tc, sizeof(g->cur));
    g->undef = 0;
}

/* the arrays: a unit's, the vertices' */
struct Array { ULONG on, size, type, stride; UBYTE *mem; };
static struct Array ta[CORE_UNITS], va;

/* glGet has every unit's */
static void Current(void)
{
    float v[4];
    ULONG u, i;

    for (u = 0; u < CORE_UNITS; u++)
    {
        if (gl[u].undef)
            continue;
        Active(u);
        Core_GetFloatvX(&core, GL_CURRENT_TEXTURE_COORDS, v);
        /* (on the shared table an array's r stays behind glTexCoord2f) */
        i = v[0] == gl[u].cur[0] && v[1] == gl[u].cur[1] && (v[2] == gl[u].cur[2] || shared) && v[3] == gl[u].cur[3];
        CHECK_INT(i, 1);
        if (!i)
            printf("  unit %lu behind draw %lu, %s, array of %lu, list %lu, shared %lu: %g %g %g %g, want %g %g %g %g\n",
                   (unsigned long) u, (unsigned long) ndraws, way_name[now.way], (unsigned long) (ta[u].on ? ta[u].size : 0),
                   (unsigned long) now.list, (unsigned long) shared, v[0], v[1], v[2], v[3],
                   gl[u].cur[0], gl[u].cur[1], gl[u].cur[2], gl[u].cur[3]);
    }
}

static double vw;                       /* w of all a primitive's vertices (one each is a known limit, vertex.c) */

/* --- primitives -------------------------------------------------------------------------------- */

/* What a unit's coordinates may be in a primitive */
struct Con
{
    ULONG cls;
    ULONG most;                         /* the components there is room for */
    ULONG whole;                        /* integers */
    ULONG same_q;                       /* one q for all of it */
    ULONG each;                         /* 0: one coordinate for all of it */
    ULONG divided;                      /* glTexCoord4f divides (shared) */
    double q;                           /* same_q's */
};
static struct Con con[CORE_UNITS];
static double raw[MAXV][CORE_UNITS][4]; /* as the program says them */
static ULONG late;                      /* Q_LATE: the first vertex that may have a q */

static double SomeQ(const struct Con *c)
{
    double q;

    q = c->whole ? (double) (2 + Rand(5)) : (double) (128 + Rand(640)) / 256.0;
    if (q == 1.0)
        q = 1.5;
    if (c->cls == Q_BELOW || (c->cls == Q_BOTH && Rand(2)))
        q = -q;
    if (c->cls == Q_ZERO && Rand(3) == 0)
        q = 0.0;
    return q;
}

/* a coordinate for one vertex; one: with q 1 */
static void Some(ULONG u, const struct Con *c, ULONG one, double *t)
{
    const struct Unit *g;
    double q, m;
    ULONG k;

    g = &gl[u];
    q = 1.0;
    if (!one && c->cls != Q_ONE && c->most == 4)
        q = c->same_q ? c->q : SomeQ(c);
    m = c->whole ? 1.0 : 256.0;
    for (k = 0; k < 2; k++)
    {
        t[k] = (g->size[0] == 0 || c->cls == Q_BOTH || c->cls == Q_ZERO) ? (double) Rand(1024) / 256.0 - 2.0
             : ((double) Rand(1024) / 256.0 - 1.0) * q;
        if (c->whole)
            t[k] *= 4.0;
        t[k] = floor(t[k] * m) / m;
    }
    t[2] = 0.0;
    if (g->size[0] == 0 || (q != 1.0 && g->r_col && !(g->gen & 8)))
        t[2] = floor(((double) Rand(1024) / 256.0 - 2.0) * (c->whole ? 4.0 : 1.0) * m) / m;
    if (shared && g->size[0] != 0)
        t[2] = 0.0;
    t[3] = q;
    if (c->most < 3)
        t[2] = 0.0;
    if (c->most < 2)
        t[1] = 0.0;
}

/* window place (x, y) at w into object coordinates, floats as the library gets them */
static void Object(double x, double y, double w, double *pos)
{
    if (!persp)
        w = 1.0;
    pos[0] = (double) (float) ((x * w - mv_x) / mv_s);
    pos[1] = (double) (float) ((y * w - mv_y) / mv_s);
    pos[2] = (w - 1.0) * 8.0;
}

static double SomeW(void) { return 1.0 + (double) Rand(103) / 256.0; }

static double box_x, box_y, box_n;      /* where a primitive's vertices are; 0: anywhere */

static void Somewhere(double *pos)
{
    double x, y;

    x = (double) Rand(16 * (W_ + 120)) / 16.0 - 60.0;
    y = (double) Rand(16 * (H_ + 100)) / 16.0 - 50.0;
    if (box_n != 0.0)
    {
        x = box_x + (double) Rand((ULONG) (16.0 * box_n)) / 16.0;
        y = box_y + (double) Rand((ULONG) (16.0 * box_n)) / 16.0;
    }
    Object(x, y, SomeW(), pos);
}

/* c = a + b - o, everything a vertex has */
static void Fourth(ULONG v, ULONG a, ULONG b, ULONG o, struct Prim *p)
{
    ULONG u, k;

    for (k = 0; k < 3; k++)
        p->v[v].pos[k] = (double) (float) (p->v[a].pos[k] + p->v[b].pos[k] - p->v[o].pos[k]);
    for (u = 0; u < CORE_UNITS; u++)
        for (k = 0; k < 4; k++)
            raw[v][u][k] = raw[a][u][k] + raw[b][u][k] - raw[o][u][k];
}

static void Free(struct Prim *p, ULONG i)
{
    ULONG u;

    Somewhere(p->v[i].pos);
    for (u = 0; u < CORE_UNITS; u++)
        Some(u, &con[u], i < late, raw[i][u]);
}

/* n vertices of mode; polygons lie on a plane, and their coordinates with them */
static void Make(struct Prim *p, ULONG mode, ULONG n)
{
    double x0, y0, w, a, b, m1, m2;
    ULONG i, j, k, u, long_;

    p->mode = mode;
    p->n = n;
    vw = (Rand(6) == 0) ? 2.0 : 1.0;
    long_ = n > 60;
    box_x = Rand(W_ - 60);
    box_y = Rand(H_ - 60);
    for (u = 0; u < CORE_UNITS; u++)
        con[u].q = SomeQ(&con[u]);
    switch (mode)
    {
        case GL_POINTS: case GL_LINES: case GL_LINE_STRIP: case GL_LINE_LOOP:
            w = SomeW();
            k = n / 4;                      /* along a rectangle, k to a side */
            m1 = 6.0 + Rand(80 / (k + 1));
            m2 = 6.0 + Rand(60 / (k + 1));
            x0 = (double) Rand(W_ - 100) + 0.25;
            y0 = (double) Rand(H_ - 80) + 0.25;
            for (i = 0; i < n; i++)
            {
                box_n = 0.0;
                Free(p, i);
                if (mode == GL_POINTS)
                    Object((double) Rand(W_) + 0.5, (double) Rand(H_) + 0.5, SomeW(), p->v[i].pos);
                else
                {
                    j = i % k;
                    a = (i / k == 0) ? j : (i / k == 1) ? k : (i / k == 2) ? k - j : 0;
                    b = (i / k == 0) ? 0 : (i / k == 1) ? j : (i / k == 2) ? k : k - j;
                    Object(x0 + a * m1, y0 + b * m2, w, p->v[i].pos);
                }
            }
            break;
        case GL_QUADS:
            for (i = 0; i + 3 < n; i += 4)
            {
                box_n = (long_ && i + 16 < n) ? 40.0 : 0.0;
                Free(p, i);
                Free(p, i + 1);
                Free(p, i + 3);
                if (now.pm != 0)
                {
                    x0 = (double) Rand(W_ - 90) + 0.25;
                    y0 = (double) Rand(H_ - 70) + 0.25;
                    m1 = 8.0 + Rand(80);
                    m2 = 8.0 + Rand(60);
                    w = SomeW();
                    Object(x0, y0, w, p->v[i].pos);
                    Object(x0 + m1, y0, w, p->v[i + 1].pos);
                    Object(x0, y0 + m2, w, p->v[i + 3].pos);
                }
                Fourth(i + 2, i + 1, i + 3, i, p);
            }
            break;
        case GL_QUAD_STRIP:
            for (i = 0; i + 1 < n; i += 2)
            {
                box_n = (long_ && i + 12 < n) ? 40.0 : 0.0;
                Free(p, i);
                Free(p, i + 1);
                if (i != 0)                 /* one step between the two of a column */
                    Fourth(i + 1, i, 1, 0, p);
                else
                    for (p->v[1].pos[2] = p->v[0].pos[2], u = 0; u < CORE_UNITS; u++)
                    {
                        raw[1][u][2] = raw[0][u][2];
                        raw[1][u][3] = raw[0][u][3];
                    }
            }
            break;
        case GL_POLYGON:
            box_n = 0.0;
            Free(p, 0);
            Free(p, 1);
            Free(p, n - 1);
            for (i = 2; i + 1 < n; i++)
            {
                /* (1, 0) up to (1, 1), back to (0, 1) */
                b = (n <= 6 && con[0].whole + con[1].whole + con[2].whole + con[3].whole + con[4].whole
                     + con[5].whole != 0) ? 1.0 : (double) (i - 1) * 2.0 / 256.0 * (n > 60 ? 1.0 : 128.0 / (n - 1));
                b = floor(b * 256.0) / 256.0;
                a = (b > 1.0) ? 2.0 - b : 1.0;
                b = (b > 1.0) ? 1.0 : b;
                for (k = 0; k < 3; k++)
                    p->v[i].pos[k] = (double) (float) (p->v[0].pos[k] + a * (p->v[1].pos[k] - p->v[0].pos[k])
                                                       + b * (p->v[n - 1].pos[k] - p->v[0].pos[k]));
                for (u = 0; u < CORE_UNITS; u++)
                    for (k = 0; k < 4; k++)
                        raw[i][u][k] = (double) (float) (raw[0][u][k] + a * (raw[1][u][k] - raw[0][u][k])
                                                         + b * (raw[n - 1][u][k] - raw[0][u][k]));
            }
            break;
        default:
            for (i = 0; i < n; i++)
            {
                box_n = (long_ && i + 9 < n) ? 40.0 : 0.0;
                Free(p, i);
            }
            break;
    }
    for (i = 0; i < n; i++)
        for (u = 0; u < CORE_UNITS; u++)
        {
            if (!con[u].each && i != 0)
                memcpy(raw[i][u], raw[0][u], sizeof(raw[i][u]));
            memcpy(p->v[i].tc[u], raw[i][u], sizeof(raw[i][u]));
            if (con[u].divided && raw[i][u][3] != 1.0)
            {
                for (k = 0; k < 3 && raw[i][u][3] != 0.0; k++)
                    p->v[i].tc[u][k] = (double) ((float) raw[i][u][k] / (float) raw[i][u][3]);
                p->v[i].tc[u][3] = 1.0;
            }
        }
}

/* --- draws --------------------------------------------------------------------------------------- */

static void Normal(void)
{
    if (now.light && Rand(3) == 0)
        tab.GLNormal3f(X, 0.0f, 0.6f, 0.8f);
    if (Rand(8) == 0)
        tab.GLColor4f(X, 1.0f, 0.5f, 0.25f, 1.0f);
}

static void Vertex(const double *pos)
{
    GLfloat f[3];
    ULONG k;

    for (k = 0; k < 3; k++)
        f[k] = (GLfloat) pos[k];
    if (vw != 1.0)
        tab.GLVertex4f(X, 2.0f * f[0], 2.0f * f[1], 2.0f * f[2], 2.0f);
    else if (Rand(3) == 0)
        tab.GLVertex3fv(X, f);
    else
        tab.GLVertex4f(X, f[0], f[1], f[2], 1.0f);
}

/* the arrays: each unit's own memory, elements anywhere in it */
#define SLOTS   (2 * MAXV + 40)
static double tmem[CORE_UNITS][SLOTS * 6], vmem[SLOTS * 8], imem[SLOTS];
static UBYTE cmem[SLOTS * 4];
static float nmem[SLOTS * 3];
static ULONG slot[MAXV], slots;

static ULONG Size(ULONG type) { return type == GL_DOUBLE ? 8 : type == GL_SHORT ? 2 : 4; }

static void Put(UBYTE *p, ULONG type, ULONG k, double v)
{
    if (type == GL_DOUBLE) ((double *) (void *) p)[k] = v;
    else if (type == GL_FLOAT) ((float *) (void *) p)[k] = (float) v;
    else if (type == GL_INT) ((int *) (void *) p)[k] = (int) v;
    else ((short *) (void *) p)[k] = (short) v;
}

static void Fill(const struct Prim *p)
{
    ULONG i, k, u;
    UBYTE *b;
    double w;

    for (u = 0; u < CORE_UNITS; u++)            /* what is not drawn says nothing true */
        if (ta[u].on && ta[u].mem == (UBYTE *) tmem[u])
            for (i = 0; i < sizeof(tmem[u]) / 4; i++)
                ((float *) (void *) tmem[u])[i] = (float) (LONG) Rand(100) + 0.5f;
    for (i = 0; i < p->n; i++)
    {
        b = va.mem + slot[i] * va.stride;
        w = (va.size == 4) ? vw : 1.0;
        for (k = 0; k < 3; k++)
            Put(b, va.type, k, p->v[i].pos[k] * w);
        if (va.size == 4)
            Put(b, va.type, 3, w);
        for (u = 0; u < CORE_UNITS; u++)
            for (k = 0; ta[u].on && k < ta[u].size; k++)
                Put(ta[u].mem + slot[i] * ta[u].stride, ta[u].type, k, raw[i][u][k]);
        for (k = 0; k < 4; k++)
            cmem[4 * slot[i] + k] = (UBYTE) Rand(256);
        nmem[3 * slot[i] + 2] = 1.0f;
    }
}

static ULONG itype;

static void PutIndex(ULONG i, ULONG v)
{
    if (itype == GL_UNSIGNED_BYTE) ((UBYTE *) imem)[i] = (UBYTE) v;
    else if (itype == GL_UNSIGNED_SHORT) ((UWORD *) (void *) imem)[i] = (UWORD) v;
    else ((ULONG *) (void *) imem)[i] = v;
}

/* glBegin .. glEnd with the coordinates said, or glArrayElement, or both */
static void Said(const struct Prim *p, ULONG elements, ULONG list)
{
    ULONG i, u;

    tab.GLBegin(X, p->mode);
    for (i = 0; i < p->n; i++)
    {
        Normal();
        if (elements && Rand(4))
        {
            for (u = 0; u < CORE_UNITS; u++)
                if (gl[u].on && !ta[u].on)
                    Say(u, p->v[i].tc[u], raw[i][u], list);
            tab.GLArrayElement(X, (GLint) slot[i]);
            for (u = 0; u < CORE_UNITS; u++)
                if (ta[u].on)
                {
                    memcpy(gl[u].cur, p->v[i].tc[u], sizeof(gl[u].cur));
                    gl[u].undef = 0;
                }
            continue;
        }
        for (u = 0; u < CORE_UNITS; u++)
            if (gl[u].on)
                Say(u, p->v[i].tc[u], raw[i][u], list);
        Vertex(p->v[i].pos);
    }
    tab.GLEnd(X);
}

static void Call(const struct Prim *p, ULONG way, ULONG list)
{
    GLint first[3];
    GLsizei count[3];
    ULONG i, unit, lo, hi;

    switch (way)
    {
        case WAY_BEGIN: Said(p, 0, list); break;
        case WAY_ELT: Said(p, 1, list); break;
        case WAY_ARRAYS: case WAY_ILV:
            tab.GLDrawArrays(X, p->mode, (GLint) slot[0], (GLsizei) p->n);
            break;
        case WAY_MULTI:
            unit = (p->mode == GL_QUADS) ? 4 : (p->mode == GL_TRIANGLES) ? 3 : (p->mode == GL_POINTS) ? 1 : p->n;
            for (i = 0; i < 3; i++)
            {
                lo = p->n / unit * i / 3 * unit;
                hi = p->n / unit * (i + 1) / 3 * unit;
                first[i] = (GLint) (slot[0] + lo);
                count[i] = (GLsizei) (hi - lo);
            }
            tab.GLMultiDrawArrays(X, p->mode, first, count, 3);
            break;
        default:
            lo = hi = slot[0];
            for (i = 0; i < p->n; i++)
            {
                PutIndex(i, slot[i]);
                lo = (slot[i] < lo) ? slot[i] : lo;
                hi = (slot[i] > hi) ? slot[i] : hi;
            }
            if (way == WAY_RANGE)
                tab.GLDrawRangeElements(X, p->mode, lo, hi, (GLsizei) p->n, itype, imem);
            else
                tab.GLDrawElements(X, p->mode, (GLsizei) p->n, itype, imem);
            break;
    }
}

/* what GL leaves of the current coordinates */
static void Behind(ULONG way)
{
    ULONG u;

    for (u = 0; u < CORE_UNITS; u++)
        if (ta[u].on && way != WAY_ELT)
            gl[u].undef = 1;
}

static ULONG lost_at;

/* the command buffer ends somewhere in the draw that follows, or not */
static void Lose(ULONG on)
{
    lost_at = losses;
    if (!on)
        return;
    cs.need = Need;
    cs.end = cs.ptr + Rand(Rand(2) ? 300 : 3000);
}

static void Lost(void)
{
    cs.need = NULL;
    cs.end = stream + STREAM_DW;
    now.lost = losses != lost_at;
}

static void Pointers(ULONG way)
{
    static const ULONG form[4] = { GL_T2F_V3F, GL_T4F_V4F, GL_T4F_C4F_N3F_V4F, GL_T2F_C4F_N3F_V3F };
    static const UBYTE len[4] = { 20, 32, 60, 48 }, at[4] = { 8, 16, 44, 36 };
    ULONG u, k;

    if (way == WAY_ILV)
    {
        for (u = 0; !ta[u].on; u++)
            ;
        tab.GLClientActiveTextureARB(X, GL_TEXTURE0_ARB + u);
        k = (ta[u].size == 4) ? 1 + Rand(2) : 3 * Rand(2);
        ta[u].type = va.type = GL_FLOAT;
        va.size = (k == 1 || k == 2) ? 4 : 3;
        ta[u].stride = va.stride = len[k] + 4 * (Rand(3) == 0);
        ta[u].mem = (UBYTE *) vmem;
        va.mem = ta[u].mem + at[k];
        memset(vmem, 0, sizeof(vmem));
        tab.GLInterleavedArrays(X, form[k], (GLsizei) ((ta[u].stride == len[k] && Rand(2)) ? 0 : ta[u].stride), vmem);
        return;
    }
    va.mem = (UBYTE *) vmem;
    tab.GLVertexPointer(X, (GLint) va.size, va.type,
                        (GLsizei) ((va.stride == va.size * Size(va.type) && Rand(2)) ? 0 : va.stride), va.mem);
    tab.GLEnableClientState(X, GL_VERTEX_ARRAY);
    for (u = 0; u < CORE_UNITS; u++)
    {
        if (!ta[u].on)
            continue;
        ta[u].mem = (UBYTE *) tmem[u];
        tab.GLClientActiveTextureARB(X, GL_TEXTURE0_ARB + u);
        tab.GLTexCoordPointer(X, (GLint) ta[u].size, ta[u].type,
                              (GLsizei) ((ta[u].stride == ta[u].size * Size(ta[u].type) && Rand(2)) ? 0 : ta[u].stride),
                              ta[u].mem);
        tab.GLEnableClientState(X, GL_TEXTURE_COORD_ARRAY);
    }
    if (Rand(3) == 0)
    {
        tab.GLColorPointer(X, 4, GL_UNSIGNED_BYTE, 0, cmem);
        tab.GLEnableClientState(X, GL_COLOR_ARRAY);
    }
    if (now.light && Rand(2))
    {
        tab.GLNormalPointer(X, GL_FLOAT, 0, nmem);
        tab.GLEnableClientState(X, GL_NORMAL_ARRAY);
    }
}

static void ArraysOff(void)
{
    ULONG u;

    tab.GLDisableClientState(X, GL_VERTEX_ARRAY);
    tab.GLDisableClientState(X, GL_COLOR_ARRAY);
    tab.GLDisableClientState(X, GL_NORMAL_ARRAY);
    for (u = 0; u < CORE_UNITS; u++)
        if (ta[u].on)
        {
            tab.GLClientActiveTextureARB(X, GL_TEXTURE0_ARB + u);
            tab.GLDisableClientState(X, GL_TEXTURE_COORD_ARRAY);
            ta[u].on = 0;
        }
}

/* which draw: each judged unit's class and way in, for the counts */
static void Told(void)
{
    ULONG k, u;

    for (k = 0; k < 2; k++)
    {
        u = k ? ub : ua;
        if (u == NONE)
            continue;
        now.cls[k] = con[u].cls;
        now.array[k] = ta[u].on ? ta[u].size : 0;
        now.gen[k] = (kind < K_VP) ? gl[u].gen : 0;
        now.q_row[k] = kind < K_VP && gl[u].q_row;
        now.cube[k] = gl[u].size[0] == 0;
    }
}

static ULONG Vertices(ULONG mode)
{
    ULONG big;

    big = Rand(9) == 0;
    switch (mode)
    {
        case GL_POINTS: return 1 + Rand(20);
        case GL_LINES: case GL_LINE_STRIP: case GL_LINE_LOOP: return 4 * (1 + Rand(3));
        case GL_TRIANGLES: return 3 * (big ? 88 + Rand(24) : 1 + Rand(5));
        case GL_QUADS: return 4 * (big ? 64 + Rand(20) : 1 + Rand(4));
        case GL_QUAD_STRIP: return 2 * (big ? 129 + Rand(30) : 2 + Rand(5));
        case GL_POLYGON: return big ? 100 + Rand(150) : 4 + Rand(5);
        default: return big ? 256 + Rand(80) : 3 + Rand(12);
    }
}

/* One draw, or some with the same arrays */
static void Draw(ULONG tiny)
{
    static struct Prim p;
    static const ULONG types[4] = { GL_FLOAT, GL_DOUBLE, GL_SHORT, GL_INT };
    ULONG way, mode, n, u, i, k, list, lock, rep, reps, times, t, tmp, flat, calls, mixed;

    memset(ta, 0, sizeof(ta));
    now.pm = now.list = now.lock = now.lost = now.again = 0;
    way = tiny ? (ULONG) WAY_BEGIN : Rand(3) ? Rand(WAY_ILV + 1) : (ULONG) WAY_BEGIN;
    mode = tiny ? GL_TRIANGLES : Rand(3) ? GL_TRIANGLES + Rand(6) : Rand(10);
    n = tiny ? 3 : Vertices(mode);
    if (!tiny && kind == K_FF && !now.blend && !shared && Rand(14) == 0)
    {
        mode = GL_QUADS;
        n = 4 * (1 + Rand(4));
        now.pm = 1 + Rand(2);
        tab.GLPolygonMode(X, GL_FRONT_AND_BACK, now.pm == 1 ? GL_LINE : GL_POINT);
    }
    now.way = way;
    /* (a list needs a table of the task's own, and glArrayElement is none of
     * the calls it takes: rgldlist.c) */
    list = !tiny && !shared && way != WAY_ELT && Rand(4) == 0;
    calls = way == WAY_BEGIN || way == WAY_ELT;
    flat = mode == GL_QUADS || mode == GL_QUAD_STRIP || mode == GL_POLYGON;

    /* what each unit's coordinates are, and where from */
    late = 0;
    k = Rand(CORE_UNITS);
    for (u = 0; u < CORE_UNITS; u++)
    {
        struct Con *c = &con[u];

        memset(c, 0, sizeof(*c));
        c->most = 4;
        c->each = 1;
        c->cls = (tiny || Rand(5) == 0) ? Q_ONE : (Rand(2) && !tiny) ? 1 + Rand(Q_CLASSES - 1) : (ULONG) Q_ABOVE;
        if (!gl[u].on)
        {
            c->cls = Q_ONE;
            c->each = 0;
            continue;
        }
        if (way != WAY_BEGIN && (Rand(4) || u == k))
        {
            ta[u].on = 1;
            if (way == WAY_ILV)
                for (i = 0; i < u; i++)
                    ta[i].on = 0;
        }
    }
    if (way == WAY_ILV)
    {
        for (u = i = 0; u < CORE_UNITS; u++)
            i += ta[u].on;
        if (i == 0)
            way = now.way = WAY_ARRAYS;
    }
    for (u = 0; u < CORE_UNITS; u++)
    {
        struct Con *c = &con[u];

        if (!gl[u].on)
            continue;
        if (ta[u].on)
        {
            ta[u].type = (way == WAY_ILV || Rand(2)) ? GL_FLOAT : types[Rand(4)];
            ta[u].size = (way == WAY_ILV) ? 2 + 2 * Rand(2) : Rand(3) ? 4 : 1 + Rand(4);
            c->whole = ta[u].type == GL_SHORT || ta[u].type == GL_INT;
            c->most = ta[u].size;
        }
        else if (!calls)
            c->each = 0;
        if (list && u != 0 && !ta[u].on && c->each)
            c->most = 2;                /* (the table has no glMultiTexCoord4f to record) */
        c->divided = shared && (!ta[u].on || way == WAY_ELT);
        if (c->most < 4)
            c->cls = Q_ONE;
        if (gl[u].size[0] == 0 && (c->cls == Q_BOTH || c->cls == Q_ZERO))
            c->cls = Q_BELOW;           /* a direction for either sign, none for 0 */
        if (c->cls == Q_LATE && (!c->each || !calls || now.blend))
            c->cls = Q_ABOVE;
        c->same_q = (gl[u].size[0] == 0 && flat) || (c->divided && flat);
        if (c->same_q && c->cls == Q_LATE)
            c->cls = Q_ABOVE;
        if (c->cls == Q_LATE)
            late = 1 + Rand(n - 1);
    }
    /* (one place for all of them: the others have a q of their own as late) */
    for (u = 0; late != 0 && u < CORE_UNITS; u++)
        if (con[u].cls != Q_ONE && con[u].each)
            con[u].cls = Q_LATE;
    for (u = 0; late != 0 && u < CORE_UNITS; u++)
        if (con[u].same_q && con[u].cls == Q_LATE)
            late = 0;
    for (u = 0; late == 0 && u < CORE_UNITS; u++)
        if (con[u].cls == Q_LATE)
            con[u].cls = Q_ABOVE;

    for (u = i = 0; u < CORE_UNITS; u++)
        i += con[u].whole;
    if (i != 0 && mode == GL_POLYGON && n > 6)
        n = 4 + Rand(3);                /* (corners alone: integers) */
    mixed = NONE;
    if (!shared && kind < K_VP && !now.blend && Rand(12) == 0)
        mixed = (ub != NONE && Rand(2)) ? ub : ua;
    if (mixed != NONE && gl[mixed].on && gl[mixed].gen == 0
        && (con[mixed].cls == Q_ABOVE || con[mixed].cls == Q_BELOW || con[mixed].cls == Q_BOTH))
        Mixed(mixed);
    else
        mixed = NONE;

    /* where each vertex is in the arrays */
    itype = Rand(3) ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
    k = Rand(30);
    if (n + k + 10 < 256 && Rand(3) == 0)
        itype = GL_UNSIGNED_BYTE;
    for (i = 0; i < n; i++)
        slot[i] = k + i;
    slots = k + n + 5;
    if (way == WAY_ELEMENTS || way == WAY_RANGE || way == WAY_ELT)
        for (i = n - 1; i > 0; i--)
        {
            t = Rand(i + 1);
            tmp = slot[i]; slot[i] = slot[t]; slot[t] = tmp;
        }
    va.type = Rand(6) ? GL_FLOAT : GL_DOUBLE;
    va.size = Rand(6) ? 3 : 4;
    va.stride = va.size * Size(va.type) + 8 * (Rand(3) == 0);
    for (u = 0; u < CORE_UNITS; u++)
        ta[u].stride = ta[u].size * Size(ta[u].type) + 8 * (Rand(3) == 0);

    if (way == WAY_BEGIN)
    {
        box_n = 0.0;
        Make(&p, mode, n);
        if (tiny)
            for (i = 0; i < n; i++)
                Object(3.0 * (i == 1), 3.0 * (i == 2), 1.0, p.v[i].pos);
        now.list = list;
        Lose(kind == K_FF && Rand(8) == 0);
        if (list)
        {
            k = Rand(2);
            tab.GLNewList(X, 5, k ? GL_COMPILE_AND_EXECUTE : GL_COMPILE);
            Said(&p, 0, 1);
            tab.GLEndList(X);
            if (!k)
                tab.GLCallList(X, 5);
        }
        else
            Said(&p, 0, 0);
        Lost();
        Told();
        Model(&p);
        Run();
        Current();
        if (now.pm != 0)
            tab.GLPolygonMode(X, GL_FRONT_AND_BACK, GL_FILL);
        if (mixed != NONE)
            Planes(mixed, 0, 0, 0);
        return;
    }

    lock = !list && way != WAY_ELT && Rand(2);
    Pointers(way);
    reps = list ? 1 : 1 + Rand(3);
    for (rep = 0; rep < reps; rep++)
    {
        now.again = rep != 0;           /* other numbers in the same arrays */
        Make(&p, mode, n);
        Fill(&p);
        for (u = 0; u < CORE_UNITS; u++)
            if (gl[u].on && !ta[u].on && !con[u].each)
                Say(u, p.v[0].tc[u], raw[0][u], 0);
        if (lock)
            tab.GLLockArrays(X, (GLuint) (Rand(8) ? 0 : slots / 2), (GLsizei) slots);
        now.lock = lock;
        now.list = list;
        times = lock ? 1 + Rand(3) : 1;
        for (t = 0; t < times; t++)
        {
            Lose(kind == K_FF && Rand(8) == 0);
            if (list)
            {
                k = Rand(2);
                tab.GLNewList(X, 6, k ? GL_COMPILE_AND_EXECUTE : GL_COMPILE);
                Call(&p, way, 1);
                tab.GLEndList(X);
                if (!k)
                {
                    memset(imem, 0, sizeof(imem));  /* the list has its own copy */
                    memset(vmem, 0, sizeof(vmem));
                    for (u = 0; u < CORE_UNITS; u++)
                        memset(tmem[u], 0x40, sizeof(tmem[u]));
                    tab.GLCallList(X, 6);
                }
            }
            else
                Call(&p, way, 0);
            Lost();
            Told();
            Model(&p);
            Run();
            Behind(way);
            Current();
            if (t + 1 >= times)
                break;
            /* between two draws of a lock */
            for (u = 0; u < CORE_UNITS; u++)
            {
                if (!gl[u].on || ta[u].on || con[u].each || Rand(2))
                    continue;
                if (Rand(2) && raw[0][u][3] != 1.0 && !shared)
                {
                    raw[0][u][3] *= 0.5;        /* the same s and t with another q */
                    memcpy(p.v[0].tc[u], raw[0][u], sizeof(raw[0][u]));
                }
                else
                {
                    Some(u, &con[u], 0, raw[0][u]);
                    memcpy(p.v[0].tc[u], raw[0][u], sizeof(raw[0][u]));
                    if (shared && raw[0][u][3] != 1.0)
                    {
                        for (k = 0; k < 3; k++)
                            p.v[0].tc[u][k] = raw[0][u][3] == 0.0 ? raw[0][u][k]
                                            : (double) ((float) raw[0][u][k] / (float) raw[0][u][3]);
                        p.v[0].tc[u][3] = 1.0;
                    }
                }
                Say(u, p.v[0].tc[u], raw[0][u], 0);
                for (i = 1; i < p.n; i++)
                    memcpy(p.v[i].tc[u], p.v[0].tc[u], sizeof(p.v[0].tc[u]));
            }
            if (Rand(3) == 0)
                TexMatrix((ub != NONE && Rand(2)) ? ub : ua);
            if (Rand(4) == 0 && now.pm == 0 && mode >= GL_TRIANGLES)
                View();                     /* (an eye plane's places are others then) */
        }
        if (lock)
            tab.GLUnlockArrays(X);
    }
    ArraysOff();
    if (now.pm != 0)
        tab.GLPolygonMode(X, GL_FRONT_AND_BACK, GL_FILL);
    if (mixed != NONE)
        Planes(mixed, 0, 0, 0);
    now.pm = 0;
}

/* --- what is no primitive of the program's ------------------------------------------------------ */

/* Point sprites: unit A's coordinates run over each point from its upper left
 * corner, whatever q the vertex has; unit B's are the vertex's */
static void Sprites(void)
{
    static struct Prim p;
    double o[2][4], x, y;
    struct Pt t;
    ULONG i, u;
    LONG a, b;

    if (kind != K_FF || now.blend || shared || gl[ua].size[0] == 0)
        return;
    memset(ta, 0, sizeof(ta));
    for (u = 0; u < CORE_UNITS; u++)
    {
        memset(&con[u], 0, sizeof(con[u]));
        con[u].most = 4;
        con[u].each = gl[u].on;
        con[u].cls = Rand(3) ? Q_ABOVE : Q_ONE;
        if (gl[u].size[0] == 0 && con[u].cls != Q_ONE)
            con[u].cls = Q_BELOW;
    }
    late = 0;
    now.way = WAY_SPRITE;
    now.pm = now.list = now.lock = now.lost = now.again = 0;
    Make(&p, GL_POINTS, 1 + Rand(5));
    Active(ua);
    State(GL_POINT_SPRITE_ARB, 1);
    tab.GLTexEnvi(X, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, GL_TRUE);
    tab.GLPointSize(X, 15.0f);
    Said(&p, 0, 0);
    Active(ua);
    tab.GLTexEnvi(X, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, GL_FALSE);
    State(GL_POINT_SPRITE_ARB, 0);
    tab.GLPointSize(X, 1.0f);
    Told();
    now.array[0] = now.gen[0] = now.q_row[0] = 0;
    now.cls[0] = Q_ONE;
    for (i = 0; i < p.n; i++)
    {
        Place(&p.v[i], &t);
        for (b = 0; b < 15; b++)
            for (a = 0; a < 15; a++)
            {
                x = floor(t.x) - 7 + a;
                y = floor(t.y) - 7 + b;
                memcpy(o[1], t.o[1], sizeof(o[1]));
                o[0][0] = (a + 0.5) / 15.0;
                o[0][1] = (14 - b + 0.5) / 15.0;
                o[0][2] = 0.0;
                o[0][3] = 1.0;
                Dot((LONG) x, (LONG) y, (const double (*)[4]) o, 0);
            }
    }
    Note();
    Run();
    Current();
}

/* GLU's disk: glTexCoord2f at its vertices, a q of before does not stay */
static void Disk(void)
{
    double r, x, y, d, o[2][4];
    struct Vtx v;
    ULONG u, k;
    LONG a, b;

    if (ua != 0 || persp || kind >= K_VP || now.blend || gl[0].size[0] == 0 || gl[0].gen != 0 || !gl[0].on
        || (ub != NONE && gl[ub].gen != 0))
    {
        Draw(0);
        return;
    }
    memset(ta, 0, sizeof(ta));
    for (u = 0; u < CORE_UNITS; u++)
    {
        memset(&con[u], 0, sizeof(con[u]));
        con[u].most = 4;
        con[u].cls = Q_ABOVE;
        con[u].divided = shared;
        if (!gl[u].on)
            continue;
        Some(u, &con[u], 0, raw[0][u]);
        memcpy(v.tc[u], raw[0][u], sizeof(v.tc[u]));
        for (a = 0; shared && a < 4; a++)
            v.tc[u][a] = (double) ((float) raw[0][u][a] / (float) raw[0][u][3]);
        Say(u, v.tc[u], raw[0][u], 0);
    }
    now.way = WAY_DISK;
    now.pm = now.list = now.lock = now.lost = now.again = 0;
    now.mode = GL_QUAD_STRIP;
    now.n = 34;
    x = Rand(W_);
    y = Rand(H_);
    r = 20.0 + Rand(30);
    tab.GLPushMatrix(X);
    tab.GLTranslatef(X, (GLfloat) ((x - mv_x) / mv_s), (GLfloat) ((y - mv_y) / mv_s), 0.0f);
    quad.q.texture = 1;
    tab.GLUDisk(&quad, 0.0, r / mv_s, 16, 1);
    tab.GLPopMatrix(X);
    Told();
    now.cls[0] = Q_ONE;
    v.pos[0] = v.pos[1] = v.pos[2] = 0.0;
    if (ub != NONE)
        Coords_Out(ub, &v, o[1]);
    for (b = (LONG) (y - r) - 2; b <= (LONG) (y + r) + 2; b++)
        for (a = (LONG) (x - r) - 2; a <= (LONG) (x + r) + 2; a++)
        {
            d = hypot(a + 0.5 - x, b + 0.5 - y);
            if (d > r + 0.05)
                continue;
            /* the edges between its slices, 22.5 degrees each: a pixel's
             * middle may lie on one */
            for (k = 0; k < 8; k++)
                if (fabs((a + 0.5 - x) * sin(k * M_PI / 8.0) - (b + 0.5 - y) * cos(k * M_PI / 8.0)) < 0.03)
                    break;
            if (d > r * 0.98 || k < 8)
            {
                Hide(a, b);
                continue;
            }
            v.tc[0][0] = 0.5 + (a + 0.5 - x) / r / 2.0;
            v.tc[0][1] = 0.5 + (b + 0.5 - y) / r / 2.0;
            v.tc[0][2] = 0.0;
            v.tc[0][3] = 1.0;
            Coords_Out(0, &v, o[0]);
            Dot(a, b, (const double (*)[4]) o, 0);
        }
    Note();
    gl[0].undef = 1;
    Run();
    Current();
}

/* Draws without a q for a while: two coordinates again, and the narrow way */
static ULONG idles;

static void Quiet(void)
{
    static const double one[4] = { 0.25, 0.5, 0.0, 1.0 };
    ULONG u, i;

    if (now.blend || core.q_in == 0 || kind != K_FF)
        return;
    for (u = 0; u < CORE_UNITS; u++)
    {
        gl[u].undef = 1;
        Say(u, one, one, 0);
        tab.GLClientActiveTextureARB(X, GL_TEXTURE0_ARB + u);
        tab.GLTexCoordPointer(X, 2, GL_FLOAT, 0, tmem[u]);
        if (gl[u].size[0] == 0)
            return;                     /* (its r is no 0) */
    }
    for (i = 0; i < 66 + Rand(8); i++)
        Draw(1);
    CHECK_INT(core.q_in, 0);
    CHECK_INT(core.q_ptr, 0);
    if (uc == NONE && ua < 2 && (ub == NONE || ub < 2) && gl[ua].size[0] != 0 && (ub == NONE || gl[ub].size[0] != 0))
        CHECK_INT(core.wide_on, 0);
    idles++;
}

/* --- a frame --------------------------------------------------------------------------------------- */

#define NAME(u, k)  (1 + (u) * 3 + (k))     /* 0: 64 x 64, 1: 48 x 40, 2: a cube map */

static void Context(void)
{
    static APTR list_tc2f, list_mtc2f;
    struct CoreTarget t;
    struct CoreEnv e;

    if (rgl_list != NULL)
    {
        VProg_Free(&core);
        Hook_MGLDeleteContext(X);
        Core_Free(&core);
    }
    memset(&rgl, 0, sizeof(rgl));
    memset(&now, 0, sizeof(now));
    memset(gl, 0, sizeof(gl));
    memset(vram, 0, TEX_GPU);
    memcpy(&tab, &MiniGLDispatchTable, sizeof(tab));
    core31_tab_used = 0;
    (void) RglProg_Iface();                 /* the core's questions to the library, as rgl.c has them asked: */
    core31_tex_r = V31_TexR;                /* the automatic lock, the sprites, a q */
    if (list_tc2f == NULL)
    {
        list_tc2f = rgl_list_tc2f;          /* (as the library starts: no context had a q) */
        list_mtc2f = rgl_list_mtc2f;
    }
    rgl_list_tc2f = list_tc2f;
    rgl_list_mtc2f = list_mtc2f;
    kind = K_FF;
    ndraws = 0;
    ran = 0;
    fmt0 = fmt1 = out1 = vec_at = 0;
    memset(kinds, 0, sizeof(kinds));
    R2Cs_InitBuffer(&cs, stream, STREAM_DW, 1);
    memset(&t, 0, sizeof(t));
    t.width = W_;
    t.height = H_;
    t.color_gpu = COLOR_GPU;
    t.color_pitch = W_;
    t.color_format = R_COLOR_FORMAT_ARGB8888;
    t.depth_gpu = DEPTH_GPU;
    t.depth_pitch = W_;
    memset(&e, 0, sizeof(e));
    e.alloc = HostAlloc;
    e.free = HostFree;
    e.wait_idle = HostIdle;
    CHECK_INT(Core_Init(&core, &cs, &e, &t, TEX_GPU, vram + TEX_GPU / 4, TEX_SIZE), GL_NO_ERROR);
    rgl_list = &rgl;
    rgl.owner = FindTask(NULL);
    Rgl_CurrentContext = X;
    Sim_Init(&sim, vram, 0, VRAM_SIZE, cs.swap, 1);
    memset(&quad, 0, sizeof(quad));
    quad.q.style = GLU_FILL_Q;
    quad.q.orientation = GLU_OUTSIDE_Q;
    quad.q.normals = GLU_NONE_Q;
    tab.GLViewport(X, 0, 0, W_, H_);
}

/* unit u's texture: which 0 .. 2; what: 0 in red and green, 1 in blue and
 * alpha, 2 black */
static void Texture(ULONG u, ULONG which, ULONG what)
{
    static const ULONG size[3][2] = { { 64, 64 }, { 48, 40 }, { 0, 0 } };
    static UBYTE px[64 * 64 * 4];
    ULONG target, f, w, h, x, y, a, b;
    UBYTE *p;

    target = (which == 2) ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;
    w = (which == 2) ? 8 : size[which][0];
    h = (which == 2) ? 8 : size[which][1];
    Active(u);
    tab.GLBindTexture(X, target, NAME(u, which));
    for (f = 0; f < ((which == 2) ? 6UL : 1UL); f++)
    {
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++)
            {
                p = &px[(y * w + x) * 4];
                a = (which == 2) ? f * 32 + 16 : x * 4 + 2;
                b = (which == 2) ? x * 32 + y * 4 + 2 : y * 4 + 2;
                p[0] = (UBYTE) (what == 0 ? a : 0);
                p[1] = (UBYTE) (what == 0 ? b : 0);
                p[2] = (UBYTE) (what == 1 ? a : 0);
                p[3] = (UBYTE) (what == 1 ? b : 255);
            }
        Core_TexImage2D(&core, (which == 2) ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + f : GL_TEXTURE_2D, 0, GL_RGBA8,
                        (LONG) w, (LONG) h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    }
    tab.GLTexParameteri(X, target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    tab.GLTexParameteri(X, target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    State(target, 1);
    gl[u].on = 1;
    gl[u].size[0] = size[which][0];
    gl[u].size[1] = size[which][1];
}

static void Shader(struct CoreFShader *s, ULONG swizzle)
{
    struct CoreFSArg a[2];

    memset(a, 0, sizeof(a));
    FShader_Init(s);
    CHECK_INT(FShader_Begin(s), 0);
    CHECK_INT(FShader_SampleMap(s, R2AFS_GL_REG_0_ATI + ua, GL_TEXTURE0_ARB + ua, swizzle), 0);
    if (ub != NONE)
        CHECK_INT(FShader_SampleMap(s, R2AFS_GL_REG_0_ATI + ub, GL_TEXTURE0_ARB + ub, swizzle), 0);
    a[0].index = R2AFS_GL_REG_0_ATI + ua;
    a[1].index = R2AFS_GL_REG_0_ATI + (ub != NONE ? ub : ua);
    CHECK_INT(FShader_ColorOp(s, ub != NONE ? R2AFS_GL_ADD_ATI : R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, GL_NONE, 0,
                              ub != NONE ? 2 : 1, a), 0);
    CHECK_INT(FShader_AlphaOp(s, R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, 0, 1, a + 1), 0);
    CHECK_INT(FShader_End(s), 0);
}

static void Fresh(void)
{
    static const UBYTE two[8][2] = { { 0, 2 }, { 2, 3 }, { 1, 4 }, { 0, 5 }, { 3, 5 }, { 1, 2 }, { 4, 5 }, { 0, 4 } };
    ULONG u, k, first, four;

    Context();
    four = !shared && frame_no % 10 == 0;   /* a frame for the program of four (Kinds) */
    k = Rand(4);
    ub = NONE;
    if (k < 2)
    {
        ua = Rand(2);
        ub = 1 - ua;
    }
    else if (k == 2)
    {
        ua = two[Rand(8)][0];
        do
            ub = two[Rand(8)][1];
        while (ub == ua);
    }
    else
        ua = Rand(2) ? 0 : Rand(CORE_UNITS);
    if (four)
    {
        ua = 0;
        ub = 1;
    }
    uc = NONE;
    if (Rand(4) == 0)
        do
            uc = Rand(CORE_UNITS);
        while (uc == ua || uc == ub);
    for (u = 0; u < CORE_UNITS; u++)
    {
        Ident(gl[u].m);
        gl[u].size[0] = gl[u].size[1] = 64;
        gl[u].cur[3] = 1.0;
        gl[u].gmode[0] = gl[u].gmode[1] = gl[u].gmode[2] = gl[u].gmode[3] = GL_EYE_LINEAR;
    }
    Texture(ua, (Rand(6) == 0 && !shared && !four) ? 2 : Rand(4) == 0, 0);
    if (ub != NONE)
        Texture(ub, (Rand(6) == 0 && !shared && !four) ? 2 : Rand(4) == 0, 1);
    if (uc != NONE)
        Texture(uc, 0, 2);
    first = 1;
    for (u = 0; u < CORE_UNITS; u++)
        if (gl[u].on)
        {
            Active(u);
            tab.GLTexEnvi(X, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, first ? GL_REPLACE : GL_ADD);
            first = 0;
        }
    Shader(&fs[0], R2AFS_GL_SWIZZLE_STR_ATI);
    Shader(&fs[1], R2AFS_GL_SWIZZLE_STQ_DQ_ATI);
    View();
    if (four)
        Use(K_VP4);
}

/* a kind that the units allow */
static void Kinds(void)
{
    ULONG k, cube;

    cube = gl[ua].size[0] == 0 || (ub != NONE && gl[ub].size[0] == 0);
    k = Rand(2) ? (ULONG) K_FF : Rand(5);
    if (k == K_VP && ua == 0 && ub == 1 && Rand(2))
        k = K_VP4;
    if ((k == K_STR || k == K_DQ) && cube)
        k = K_FF;
    if (k == K_VP && ua != 0)
        k = K_FF;
    if (k == K_VP4 && (ua != 0 || ub != 1 || cube))
        k = K_FF;
    if (now.blend || shared)
        k = K_FF;
    if (k != kind)
        Use(k);
}

static void Change(void)
{
    static const GLdouble far_[4] = { 0.0, 0.0, 0.0, 1.0 };
    static GLfloat half[2] = { 0.5f, 0.5f };
    static GLdouble plane[4];
    ULONG u, k;

    u = (ub != NONE && Rand(2)) ? ub : ua;
    switch (Rand(12))
    {
        case 0: case 1: case 2: TexMatrix(u); break;
        case 3: case 4:
            if (now.blend || kind >= K_VP)
                break;
            k = Rand(8);
            Planes(u, (k < 4) ? 0 : (k < 6) ? 3 : (k == 6) ? 11 : 7, 0, 0);
            break;
        case 5: View(); break;
        case 6:
            now.light = !now.light;
            State(GL_LIGHTING, now.light);
            break;
        case 7: State(GL_FOG, Rand(2)); break;
        case 8:
            memcpy(plane, far_, sizeof(plane));     /* cuts nothing */
            tab.GLClipPlane(X, GL_CLIP_PLANE0, plane);
            State(GL_CLIP_PLANE0, Rand(2));
            break;
        case 9:
            if (kind != K_FF || shared || Rand(2) || gl[ua].gen != 0 || (ub != NONE && gl[ub].gen != 0))
                break;
            now.blend = !now.blend;             /* two matrices that are one */
            if (now.blend)
            {
                tab.GLVertexBlendARB(X, 2);
                tab.GLWeightfvARB(X, 2, half);
            }
            State(GL_VERTEX_BLEND_ARB, now.blend);
            View();
            break;
        case 10: Kinds(); break;
        default:
            Run();
            Junk();
            Core_Forget(&core);
            break;
    }
}

static ULONG checked, wrong;

static void Judge(ULONG seed)
{
    const struct Draw *d;
    const struct Pix *p;
    ULONG v, k, bad, got[4], hit;
    LONG x, y;

    Run();
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    bad = 0;
    for (y = 0; y < H_; y++)
        for (x = 0; x < W_; x++)
        {
            p = &pix[y][x];
            v = R2Cs_Swap32(vram[COLOR_GPU / 4 + W_ * (H_ - 1 - y) + x]);
            got[0] = (v >> 16) & 255;
            got[1] = (v >> 8) & 255;
            got[2] = v & 255;
            got[3] = v >> 24;
            if (p->id == 0xffff)
            {
                untouched++;
                tk_run++;
                if (v != 0)
                {
                    tk_fail++;
                    if (bad++ < 3)
                        printf("FAIL frame %lu at %ld %ld: nothing was drawn here\n", (unsigned long) seed, (long) x, (long) y);
                }
                continue;
            }
            d = &draws[p->id];
            for (k = 0; k < 2; k++)
            {
                if ((k ? ub : ua) == NONE || (k == 1 && d->kind == K_VP))
                    continue;
                if (!p->known[k])
                {
                    not_known++;
                    continue;
                }
                checked++;
                tk_run++;
                hit = got[2 * k] == p->c[2 * k] && got[2 * k + 1] == p->c[2 * k + 1];
                if (hit)
                {
                    seen_way[d->way]++;
                    seen_class[d->cls[k]]++;
                    seen_mode[d->mode]++;
                    seen_kind[d->kind]++;
                    seen_array[d->array[k]]++;
                    if (d->cls[k] != Q_ONE)
                    {
                        seen_gen += d->gen[k] != 0;
                        seen_row += d->q_row[k];
                        seen_cube += d->cube[k];
                        seen_high += (k ? ub : ua) > 1;
                        seen_list += d->list;
                        seen_lock += d->lock;
                        seen_lost += d->lost;
                        seen_light += d->light;
                        seen_blend += d->blend;
                        seen_pm += d->pm != 0;
                        seen_long += d->n > 255;
                        seen_again += d->again;
                        seen_shared += shared;
                    }
                    continue;
                }
                tk_fail++;
                wrong++;
                if (bad++ < 3 || verbose)
                    printf("FAIL frame %lu at %ld %ld, draw %lu of %lu, unit %lu: %lu %lu, want %u %u\n"
                           "     %s mode %lu n %lu, q %s, array %lu, planes %lu, q row %lu, cube %lu, kind %lu, list %lu,"
                           " lock %lu, lost %lu, light %lu, blend %lu, polygon mode %lu, again %lu, shared %lu\n",
                           (unsigned long) seed, (long) x, (long) y, (unsigned long) p->id, (unsigned long) ndraws,
                           (unsigned long) (k ? ub : ua), (unsigned long) got[2 * k], (unsigned long) got[2 * k + 1],
                           p->c[2 * k], p->c[2 * k + 1], way_name[d->way], (unsigned long) d->mode, (unsigned long) d->n,
                           class_name[d->cls[k]], (unsigned long) d->array[k], (unsigned long) d->gen[k],
                           (unsigned long) d->q_row[k], (unsigned long) d->cube[k], (unsigned long) d->kind,
                           (unsigned long) d->list, (unsigned long) d->lock, (unsigned long) d->lost,
                           (unsigned long) d->light, (unsigned long) d->blend, (unsigned long) d->pm,
                           (unsigned long) d->again, (unsigned long) shared);
            }
        }
}

/* nothing is known of the picture */
static void Clean(void)
{
    LONG x, y;

    for (y = 0; y < H_; y++)
        for (x = 0; x < W_; x++)
        {
            pix[y][x].known[0] = pix[y][x].known[1] = 0;
            pix[y][x].id = 0xffff;
        }
}

static void Frame(ULONG seed)
{
    ULONG n, i, k;

    frame_no = seed;
    rnd = seed * 7919 + 13;
    (void) Rand(2);
    shared = Rand(8) == 0;
    Fresh();
    Clean();
    n = 4 + Rand(14);
    for (i = 0; i < n; i++)
    {
        for (k = Rand(4); k > 0; k--)
            Change();
        k = Rand(16);
        if (k == 0)
            Sprites();
        else if (k == 1 || k == 3)
            Disk();
        else if (k == 2 && Rand(3) == 0)
            Quiet();
        else
            Draw(0);
    }
    Judge(seed);
    if (verbose)
    {
        char path[80];

        snprintf(path, sizeof(path), "build/host/coord4-%lu.ppm", (unsigned long) seed);
        (void) Sim_WritePPM(&sim, path, COLOR_GPU, W_, R_COLOR_FORMAT_ARGB8888, W_, H_);
    }
}

/* --- what is not random ------------------------------------------------------------------------- */

/* The first q of a context at every place of a primitive: the vertices before
 * it are drawn or carried over with a q of 1 (coord4.c Restart). In the frames
 * a unit has its first q once, and others draw over it: here nothing does */
static void test_late(void)
{
    static const UBYTE most[10] = { 5, 8, 8, 8, 9, 8, 7, 12, 10, 7 };
    static struct Prim p;
    ULONG mode, at, how, u;

    shared = 0;
    frame_no = 1000000UL;
    for (mode = 0; mode < 10; mode++)
        for (at = 1; at < most[mode]; at++)
            for (how = 0; how < 4; how++)
            {
                frame_no++;
                rnd = frame_no * 7919 + 13;
                Fresh();
                Clean();
                memset(ta, 0, sizeof(ta));
                now.way = WAY_BEGIN;
                if (how == 1 && gl[ua].size[0] != 0)
                    Planes(ua, 3, 0, 0);
                if (how == 2)
                    TexMatrix(ua);
                now.light = how == 3;
                State(GL_LIGHTING, now.light);
                for (u = 0; u < CORE_UNITS; u++)
                {
                    memset(&con[u], 0, sizeof(con[u]));
                    con[u].most = 4;
                    con[u].each = gl[u].on;
                    con[u].cls = (gl[u].on && gl[u].size[0] != 0) ? (ULONG) Q_LATE : (ULONG) Q_ONE;
                }
                late = at;
                Make(&p, mode, most[mode]);
                Said(&p, 0, 0);
                Told();
                Model(&p);
                Run();
                Current();
                Judge(frame_no);
            }
    late = 0;
}

/* The outlines of three quads, the first q at any of their vertices, and the
 * state lost anywhere in it: what the polygon mode has collected goes out in
 * the layout it was collected in (coord4.c Restart) */
static void test_late_outlines(void)
{
    static struct Prim p;
    ULONG at, how, u, gone;

    gone = losses;
    shared = 0;
    frame_no = 3000000UL;
    memset(ta, 0, sizeof(ta));
    for (at = 1; at < 12; at++)
        for (how = 0; how < 24; how++)
        {
            do
            {
                frame_no++;
                rnd = frame_no * 7919 + 13;
                Fresh();
            }
            while (kind != K_FF);
            Clean();
            now.way = WAY_BEGIN;
            now.pm = 1 + how % 2;
            tab.GLPolygonMode(X, GL_FRONT_AND_BACK, now.pm == 1 ? GL_LINE : GL_POINT);
            for (u = 0; u < CORE_UNITS; u++)
            {
                memset(&con[u], 0, sizeof(con[u]));
                con[u].most = 4;
                con[u].each = gl[u].on;
                con[u].cls = (gl[u].on && gl[u].size[0] != 0) ? (ULONG) Q_LATE : (ULONG) Q_ONE;
            }
            late = at;
            Make(&p, GL_QUADS, 12);
            cs.need = Need;
            cs.end = cs.ptr + Rand(300);
            Said(&p, 0, 0);
            Lost();
            Told();
            Model(&p);
            Run();
            Current();
            Judge(frame_no);
        }
    late = 0;
    CHECK(losses > gone + 100);
}

/* A GLU disk has coordinates of its own: neither the r nor the q the program
 * said last, behind a texture matrix that would show an r */
static void test_disk(void)
{
    ULONG i;

    shared = 0;
    frame_no = 4000000UL;
    for (i = 0; i < 20; i++)
    {
        do
        {
            frame_no++;
            rnd = frame_no * 7919 + 13;
            Fresh();
        }
        while (ua != 0 || persp || kind != K_FF || gl[0].size[0] == 0);
        Clean();
        do
            TexMatrix(0);
        while (!gl[0].r_col);
        now.way = WAYS;
        Disk();
        CHECK_INT(now.way, WAY_DISK);
        Judge(frame_no);
    }
}

static void Plain(ULONG units);

/* The same with vertices that lie anywhere, the first q also between the two of
 * a quad strip's column, and half of the triangles from behind and culled: no
 * model says how the card cuts such a quad, but what it shows must be what it
 * shows where the unit had a q before the glBegin */
static void test_late_same(void)
{
    static const UBYTE most[10] = { 5, 8, 8, 8, 9, 10, 9, 12, 12, 9 };
    static float pos[12][3], st[12][4];
    static ULONG was[W_ * H_];
    ULONG mode, at, seed, i, k, turn, off, lit;

    lit = 0;
    for (mode = 0; mode < 10; mode++)
        for (at = 1; at < most[mode]; at++)
            for (seed = 0; seed < 4; seed++)
            {
                rnd = 7919 * (1000 * mode + 10 * at + seed) + 13;
                for (i = 0; i < most[mode]; i++)
                {
                    pos[i][0] = (float) Rand(W_ * 16) / 16.0f;
                    pos[i][1] = (float) Rand(H_ * 16) / 16.0f;
                    pos[i][2] = 0.0f;
                    for (k = 0; k < 3; k++)
                        st[i][k] = (float) Rand(1024) / 256.0f;
                    st[i][3] = (i < at) ? 1.0f : 1.25f + (float) Rand(512) / 256.0f;
                }
                for (turn = 0; turn < 2; turn++)
                {
                    Plain(1);
                    State(GL_CULL_FACE, seed & 1);
                    if (turn != 0)
                    {
                        tab.GLTexCoord4f(X, 0.0f, 0.0f, 0.0f, 2.0f);
                        CHECK_INT(core.q_in, 1);
                    }
                    tab.GLBegin(X, mode);
                    for (i = 0; i < most[mode]; i++)
                    {
                        if (i < at)
                            tab.GLTexCoord2f(X, st[i][0], st[i][1]);
                        else
                            tab.GLTexCoord4f(X, st[i][0], st[i][1], 0.0f, st[i][3]);
                        tab.GLVertex3fv(X, pos[i]);
                    }
                    tab.GLEnd(X);
                    Run();
                    CHECK_INT(core.q_in, 1);
                    if (turn == 0)
                        memcpy(was, vram + COLOR_GPU / 4, sizeof(was));
                }
                for (off = 0, i = 0; i < W_ * H_; i++)
                {
                    off += was[i] != vram[COLOR_GPU / 4 + i];
                    lit += was[i] != 0;
                }
                CHECK_INT(off, 0);
                if (off != 0)
                    printf("  mode %lu, the first q at vertex %lu, culled %lu: %lu pixels differ\n", (unsigned long) mode,
                           (unsigned long) at, (unsigned long) (seed & 1), (unsigned long) off);
            }
    CHECK(lit > 1000000);
}

/* a context with 64 x 64 textures on the units of the mask, x and y of the window */
static void Plain(ULONG units)
{
    ULONG u;

    shared = 0;
    persp = 0;
    ua = 0;
    ub = uc = NONE;
    Context();
    mv_s = 1.0;
    mv_x = mv_y = 0.0;
    for (u = 0; u < CORE_UNITS; u++)
        if ((units >> u) & 1)
            Texture(u, 0, u != 0);
    Mode(GL_PROJECTION);
    tab.GLLoadIdentity(X);
    Core_Ortho(&core, 0, W_, 0, H_, -10, 10);
    Mode(GL_MODELVIEW);
}

static void Got(const char *what, double s, double t, double r, double q)
{
    float v[4];

    Core_GetFloatvX(&core, GL_CURRENT_TEXTURE_COORDS, v);
    CHECK(v[0] == (float) s && v[1] == (float) t && v[2] == (float) r && v[3] == (float) q);
    if (v[0] != (float) s || v[1] != (float) t || v[2] != (float) r || v[3] != (float) q)
        printf("  %s: %g %g %g %g, want %g %g %g %g\n", what, v[0], v[1], v[2], v[3], s, t, r, q);
}

static void test_get(void)
{
    static const float pos[9] = { 0, 0, 0, 40, 0, 0, 40, 40, 0 };
    static const float st[12] = { 0, 0, 1, 2, 1, 0, 1, 3, 1, 1, 1, 4 };
    static const UWORD idx[3] = { 0, 1, 2 };
    GLfloat v[4] = { 1.0f, 2.0f, 3.0f, -0.5f };

    Plain(3);
    Active(0);
    Got("at first", 0, 0, 0, 1);
    tab.GLTexCoord4f(X, 2.0f, 4.0f, 6.0f, 2.0f);
    Got("4f", 2, 4, 6, 2);
    tab.GLTexCoord2f(X, 5.0f, 7.0f);
    Got("2f behind it", 5, 7, 0, 1);
    tab.GLTexCoord4fv(X, v);
    Got("4fv", 1, 2, 3, -0.5);
    tab.GLTexCoord2fv(X, v);
    Got("2fv behind it", 1, 2, 0, 1);
    tab.GLTexCoord4f(X, 1.0f, 1.0f, 1.0f, 0.0f);
    Got("a q of 0", 1, 1, 1, 0);
    Active(1);
    Got("unit 1", 0, 0, 0, 1);
    Core_MultiTexCoord4f(&core, GL_TEXTURE0_ARB + 1, 9.0f, 8.0f, 7.0f, 6.0f);
    Got("unit 1's", 9, 8, 7, 6);
    Active(0);
    Got("unit 0 as it was", 1, 1, 1, 0);
    tab.GLMultiTexCoord2fARB(X, GL_TEXTURE0_ARB + 1, 3.0f, 2.0f);
    tab.GLMultiTexCoord2fvARB(X, GL_TEXTURE0_ARB, v);
    Got("MultiTexCoord2fv", 1, 2, 0, 1);
    Active(1);
    Got("MultiTexCoord2f", 3, 2, 0, 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* a polygon mode's array draws put the current values back */
    Active(0);
    tab.GLPolygonMode(X, GL_FRONT_AND_BACK, GL_LINE);
    tab.GLVertexPointer(X, 3, GL_FLOAT, 0, pos);
    tab.GLTexCoordPointer(X, 4, GL_FLOAT, 0, st);
    tab.GLEnableClientState(X, GL_VERTEX_ARRAY);
    tab.GLEnableClientState(X, GL_TEXTURE_COORD_ARRAY);
    tab.GLTexCoord2f(X, 5.0f, 7.0f);
    tab.GLDrawElements(X, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    Got("behind DrawElements", 5, 7, 0, 1);
    tab.GLDrawArrays(X, GL_TRIANGLES, 0, 3);
    Got("behind DrawArrays", 5, 7, 0, 1);
    tab.GLTexCoord4f(X, 5.0f, 7.0f, 3.0f, -2.0f);
    tab.GLDrawElements(X, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    Got("behind DrawElements, with a q", 5, 7, 3, -2);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* on the shared table: divided at the call, as up to 0.77 */
    Plain(1);
    shared = 1;
    tab.GLTexCoord4f(X, 2.0f, 4.0f, 6.0f, 2.0f);
    Got("shared, 4f", 1, 2, 3, 1);
    tab.GLTexCoord4f(X, 3.0f, 5.0f, 0.0f, 0.0f);
    Got("shared, a q of 0", 3, 5, 0, 1);
    CHECK_INT(core.q_in, 0);
    CHECK(tab.GLTexCoord2f == MiniGLDispatchTable.GLTexCoord2f);
    shared = 0;
}

static void test_errors(void)
{
    static const float st[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };

    Plain(1);
    tab.GLTexCoordPointer(X, 2, GL_FLOAT, 8, st);
    tab.GLTexCoordPointer(X, 5, GL_FLOAT, 0, st + 1);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_VALUE);
    tab.GLTexCoordPointer(X, 0, GL_FLOAT, 0, st + 1);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_VALUE);
    tab.GLTexCoordPointer(X, 4, GL_FLOAT, -4, st + 1);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_VALUE);
    tab.GLTexCoordPointer(X, 3, GL_FLOAT, -4, st + 1);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_VALUE);
    tab.GLTexCoordPointer(X, 4, GL_RGBA, 0, st + 1);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_ENUM);
    tab.GLTexCoordPointer(X, 4, MGL_UBYTE_ARGB, 0, st + 1);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_ENUM);
    CHECK(core.ta[0].size == 2 && core.ta[0].type == GL_FLOAT && core.ta[0].stride == 8
          && core.ta[0].ptr == (const UBYTE *) st);     /* a refused call changes nothing */
    CHECK_INT(core.q_in, 0);
    Core_MultiTexCoord4f(&core, GL_TEXTURE0_ARB + CORE_UNITS, 1.0f, 1.0f, 1.0f, 2.0f);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_ENUM);
    Core_MultiTexCoord4f(&core, GL_TEXTURE0_ARB - 1, 1.0f, 1.0f, 1.0f, 2.0f);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_ENUM);
    CHECK_INT(core.q_in, 0);
}

static void Square(ULONG how, float q)
{
    static float pos[12] = { 0, 0, 0, 40, 0, 0, 40, 40, 0, 0, 40, 0 };
    static float st[2][8] = { { 0, 0, 1, 0, 1, 1, 0, 1 }, { 0, 1, 1, 1, 1, 0, 0, 0 } };
    ULONG i;

    if (how == 0)
    {
        tab.GLBegin(X, GL_QUADS);
        for (i = 0; i < 4; i++)
        {
            if (q != 1.0f)
                tab.GLTexCoord4f(X, st[0][2 * i], st[0][2 * i + 1], 0.0f, q);
            else
                tab.GLTexCoord2f(X, st[0][2 * i], st[0][2 * i + 1]);
            tab.GLMultiTexCoord2fARB(X, GL_TEXTURE0_ARB + 1, st[1][2 * i], st[1][2 * i + 1]);
            tab.GLVertex4f(X, pos[3 * i], pos[3 * i + 1], 0.0f, 1.0f);
        }
        tab.GLEnd(X);
        return;
    }
    tab.GLVertexPointer(X, 3, GL_FLOAT, 0, pos);
    tab.GLEnableClientState(X, GL_VERTEX_ARRAY);
    for (i = 0; i < 2; i++)
    {
        tab.GLClientActiveTextureARB(X, GL_TEXTURE0_ARB + i);
        tab.GLTexCoordPointer(X, 2, GL_FLOAT, 0, st[i]);
        tab.GLEnableClientState(X, GL_TEXTURE_COORD_ARRAY);
    }
    if (how == 2)
        tab.GLLockArrays(X, 0, 4);
    tab.GLDrawArrays(X, GL_QUADS, 0, 4);
    if (how == 2)
        tab.GLUnlockArrays(X);
    tab.GLDisableClientState(X, GL_VERTEX_ARRAY);
    for (i = 0; i < 2; i++)
    {
        tab.GLClientActiveTextureARB(X, GL_TEXTURE0_ARB + i);
        tab.GLDisableClientState(X, GL_TEXTURE_COORD_ARRAY);
    }
}

/* Behind a q and Q_IDLE draws without: what an ordinary draw sends is dword
 * for dword what it sent before (the arrays' addresses in the stream apart) */
static void test_narrow(void)
{
    static ULONG was[3][400];
    ULONG n[3], how, i, round, off;
    ULONG *at;

    Plain(3);
    for (round = 0; round < 2; round++)
    {
        for (how = 0; how < 3; how++)
        {
            Square(how, 1.0f);
            Square(how, 1.0f);
            at = cs.ptr;
            Square(how, 1.0f);
            if (round == 0)
            {
                n[how] = (ULONG) (cs.ptr - at);
                CHECK(n[how] > 5 && n[how] < 400);
                memcpy(was[how], at, n[how] * 4);
                continue;
            }
            CHECK_INT((ULONG) (cs.ptr - at), n[how]);
            for (off = 0, i = 0; i < n[how]; i++)
                off += was[how][i] != at[i];
            CHECK(off <= (how == 0 ? 0UL : 1UL));
        }
        if (round != 0)
            break;
        Square(0, 2.0f);
        CHECK_INT(core.q_in, 1);
        CHECK(core.wide_on != 0);
        Square(0, 3.0f);
        for (i = 0; i < 80; i++)
            Square(0, 1.0f);
        CHECK_INT(core.q_in, 0);
        CHECK_INT(core.wide_on, 0);
    }
    Run();
}

/* More draws than Q_IDLE that go on with a q nobody says again: the array's,
 * from one glTexCoordPointer; the current one; the current one of a unit
 * beside an array of two */
static void test_stay(void)
{
    static const float pos[9] = { 10, 10, 0, 170, 20, 0, 30, 150, 0 };
    static const float st[12] = { 0.25f, 0.5f, 0, 0.5f, 6.0f, 1.0f, 0, 2.0f, 0.5f, 4.5f, 0, 1.5f };
    static const float two[6] = { 0, 0, 1, 0, 0, 1 };
    static struct Prim p;
    ULONG how, i, k;

    for (how = 0; how < 3; how++)
    {
        Plain(how == 2 ? 3 : 1);
        Clean();
        ub = (how == 2) ? 1 : NONE;
        frame_no = 2000000UL + how;
        for (i = 0; i < CORE_UNITS; i++)
        {
            Ident(gl[i].m);
            con[i].cls = Q_ONE;
        }
        memset(ta, 0, sizeof(ta));
        now.way = (how == 1) ? WAY_BEGIN : WAY_ARRAYS;
        if (how == 2)
        {
            Active(1);
            tab.GLTexEnvi(X, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_ADD);
        }
        Active(0);
        tab.GLTexEnvi(X, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        p.mode = GL_TRIANGLES;
        p.n = 3;
        for (i = 0; i < 3; i++)
            for (k = 0; k < 4; k++)
            {
                if (k < 3)
                    p.v[i].pos[k] = pos[3 * i + k];
                p.v[i].tc[0][k] = (how == 0) ? st[4 * i + k] : (how == 2) ? (k < 2 ? two[2 * i + k] : k == 3) : st[4 + k];
                p.v[i].tc[1][k] = st[4 + k];
            }
        con[how == 2].cls = Q_ABOVE;
        if (how == 1)
            tab.GLTexCoord4f(X, st[4], st[5], st[6], st[7]);
        if (how == 2)
            Core_MultiTexCoord4f(&core, GL_TEXTURE0_ARB + 1, st[4], st[5], st[6], st[7]);
        if (how != 1)
        {
            tab.GLVertexPointer(X, 3, GL_FLOAT, 0, pos);
            tab.GLEnableClientState(X, GL_VERTEX_ARRAY);
            tab.GLClientActiveTextureARB(X, GL_TEXTURE0_ARB);
            tab.GLTexCoordPointer(X, how == 0 ? 4 : 2, GL_FLOAT, 0, how == 0 ? st : two);
            tab.GLEnableClientState(X, GL_TEXTURE_COORD_ARRAY);
        }
        for (i = 0; i < 80; i++)
        {
            if (how != 1)
            {
                tab.GLDrawArrays(X, GL_TRIANGLES, 0, 3);
                continue;
            }
            tab.GLBegin(X, GL_TRIANGLES);
            for (k = 0; k < 3; k++)
                tab.GLVertex4f(X, pos[3 * k], pos[3 * k + 1], 0.0f, 1.0f);
            tab.GLEnd(X);
        }
        Told();
        Model(&p);
        Judge(frame_no);
        CHECK_INT(core.q_in, how == 2 ? 2 : 1);
    }
}

/* A 3D texture's vertices: three, divided by q at the vertex */
static void test_volume(void)
{
    static UBYTE px[4 * 4 * 4 * 4];
    ULONG i, h, off, w;
    ULONG *at;
    float f[3];

    Plain(1);
    Active(0);
    Core_BindTexture(&core, GL_TEXTURE_3D, 30);
    Core31_TexImage3D(&core, GL_TEXTURE_3D, 0, GL_RGBA8, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    Core_TexParameteri(&core, GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    State(GL_TEXTURE_3D, 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    at = cs.ptr;
    tab.GLBegin(X, GL_TRIANGLES);
    for (i = 0; i < 3; i++)
    {
        tab.GLTexCoord4f(X, 1.0f + (float) i, 2.0f, 3.0f, 0.5f * (float) (LONG) (i + 1) * (i == 2 ? -1.0f : 1.0f));
        tab.GLVertex4f(X, (float) (i & 1) * 30.0f, (float) (i >> 1) * 30.0f, 0.0f, 1.0f);
    }
    tab.GLEnd(X);
    for (off = 0; at < cs.ptr; at += 2 + R2_PKT_COUNT(h))
    {
        h = R2Cs_Swap32(*at);
        if (R2_PKT_TYPE(h) != 3 || R2_PKT3_OPCODE(h) != R2_OP_3D_DRAW_IMMD_2)
            continue;
        off++;
        CHECK_INT(R2_PKT_COUNT(h), 3 * 7);
        for (i = 0; i < 9; i++)
        {
            w = R2Cs_Swap32(at[2 + (i / 3) * 7 + 4 + i % 3]);
            memcpy(&f[i % 3], &w, 4);
            if (i % 3 == 2)
            {
                float q = 0.5f * (float) (LONG) (i / 3 + 1) * (i == 8 ? -1.0f : 1.0f);

                CHECK(f[0] == (1.0f + (float) (LONG) (i / 3)) / q && f[1] == 2.0f / q && f[2] == 3.0f / q);
            }
        }
    }
    CHECK_INT(off, 1);
    CHECK_INT(cs.error, R2_OK);
}

/* coord4.vp as it is meant: unit 0's z and w handed on as well */
static void Four(struct CoreVProg *p)
{
    ULONG *w;
    ULONG i, k, n;

    w = (p->lg != NULL) ? p->lg->instr : p->instr;
    for (i = n = 0; i < p->ninstr; i++, w += 4)
        for (k = 1; k < 4; k++)
            if ((w[0] & R2PVS_OUT_CLASS_MASK) == R2PVS_OUT_CLASS_TEXC
                && ((w[k] >> R2PVS_IN_INDEX_SHIFT) & 0xff) == R2PVS_IN_TEX0
                && ((w[k] >> R2PVS_IN_Z_SHIFT) & R2PVS_SEL_MASK) == R2PVS_SEL_ZERO
                && ((w[k] >> R2PVS_IN_W_SHIFT) & R2PVS_SEL_MASK) == R2PVS_SEL_ONE)
            {
                w[k] = (w[k] & ~((R2PVS_SEL_MASK << R2PVS_IN_Z_SHIFT) | (R2PVS_SEL_MASK << R2PVS_IN_W_SHIFT)))
                     | ((ULONG) R2PVS_SEL_Z << R2PVS_IN_Z_SHIFT) | ((ULONG) R2PVS_SEL_W << R2PVS_IN_W_SHIFT);
                n++;
            }
    CHECK_INT(n, 1);
}

int main(int argc, char **argv)
{
    const char *why = NULL;
    ULONG n, first, i;

    n = argc > 1 ? (ULONG) atol(argv[1]) : 80;
    first = argc > 2 ? (ULONG) atol(argv[2]) : 1;
    verbose = argc > 3;
    if ((size_t) &T_GLBegin >> 32 != 0)
    {
        printf("test_coord4: this program's code lies above 4 GB, a list cannot keep it: not run\n");
        return 0;
    }
    vram = (ULONG *) malloc(VRAM_SIZE);
    stream = (ULONG *) malloc(STREAM_DW * 4);
    if (vram == NULL || stream == NULL)
        return 1;
    CHECK_INT(VProg_Load(&prog, vp_transform, sizeof(vp_transform), &why), 0);
    CHECK_INT(VProg_Load(&prog4, vpt_coord4, sizeof(vpt_coord4), &why), 0);
    Four(&prog4);
    if (argc <= 2)
    {
        test_get();
        test_late();
        test_late_outlines();
        test_disk();
        test_late_same();
        test_errors();
        test_narrow();
        test_stay();
        test_volume();
    }
    for (i = 0; i < n; i++)
        Frame(first + i);
    printf("  %lu pixels as GL says, %lu wrong, %lu not told, %lu untouched\n", (unsigned long) checked,
           (unsigned long) wrong, (unsigned long) not_known, (unsigned long) untouched);
    printf("  ways:");
    for (i = 0; i < WAYS; i++)
        printf(" %s %lu", way_name[i], (unsigned long) seen_way[i]);
    printf("\n  q:");
    for (i = 0; i < Q_CLASSES; i++)
        printf(" %s %lu", class_name[i], (unsigned long) seen_class[i]);
    printf("\n  modes:");
    for (i = 0; i < 10; i++)
        printf(" %lu", (unsigned long) seen_mode[i]);
    printf("; fixed %lu, shader raw %lu, dividing %lu, program of two %lu, of four %lu\n", (unsigned long) seen_kind[0],
           (unsigned long) seen_kind[1], (unsigned long) seen_kind[2], (unsigned long) seen_kind[3],
           (unsigned long) seen_kind[4]);
    printf("  with a q: planes %lu, q row %lu, cube %lu, above unit 1 %lu, list %lu, lock %lu, lost %lu, light %lu,"
           " blend %lu, polygon mode %lu, long %lu, again %lu, shared %lu\n",
           (unsigned long) seen_gen, (unsigned long) seen_row, (unsigned long) seen_cube, (unsigned long) seen_high,
           (unsigned long) seen_list, (unsigned long) seen_lock, (unsigned long) seen_lost, (unsigned long) seen_light,
           (unsigned long) seen_blend, (unsigned long) seen_pm, (unsigned long) seen_long, (unsigned long) seen_again,
           (unsigned long) seen_shared);
    printf("  arrays of 1 %lu, 2 %lu, 3 %lu, 4 %lu; the state lost %lu times; two coordinates again %lu times\n",
           (unsigned long) seen_array[1], (unsigned long) seen_array[2], (unsigned long) seen_array[3],
           (unsigned long) seen_array[4], (unsigned long) losses, (unsigned long) idles);
    if (n >= 80)
    {
        for (i = 0; i < WAYS; i++)
            CHECK(seen_way[i] > (i >= WAY_DISK ? n : 100 * n));
        for (i = 0; i < Q_CLASSES; i++)
            CHECK(seen_class[i] > 100 * n);
        for (i = 4; i < 10; i++)
            CHECK(seen_mode[i] > 100 * n);
        CHECK(seen_mode[0] > n / 4 && seen_mode[1] > n && seen_mode[2] > n && seen_mode[3] > n);
        for (i = 0; i < 5; i++)
            CHECK(seen_kind[i] > 50 * n);
        CHECK(seen_gen > 50 * n && seen_row > 50 * n && seen_cube > 50 * n && seen_high > 100 * n);
        CHECK(seen_list > 100 * n && seen_lock > 100 * n && seen_lost > 20 * n && seen_light > 100 * n);
        CHECK(seen_blend > 20 * n && seen_pm > n && seen_long > 100 * n && seen_again > 100 * n && seen_shared > 50 * n);
        CHECK(losses > n / 4 && idles > n / 50);
    }
    return tk_done("test_coord4");
}
