/*
 * glvprog.c -- GLVProg: R200 vertex programs through r200shaders.library
 * (2026-12-03, branch r200shaders; docs/concept-shaders-2026-11.md,
 * phase 1: the probe).
 *
 * Programs hand-assembled here with src/r200/r2pvs.h's macros, the way
 * Mesa's r200 driver encodes them (so the first card run does not depend
 * on tools/vpcompile.py):
 *   A  position = MVP x vertex.position (four DOTs with the MVP's rows as
 *      parameters 0..3), colour = vertex.color      -- must draw what the
 *      fixed function draws, pixel for pixel
 *   B  as A, colour = a constant (parameter 4, magenta) -- shows the
 *      program runs
 *   C  as A, colour = vertex.normal (x, y, z, 1)    -- the normal reaches
 *      the program (vnorm forced on without lighting)
 * And two compiled by tools/vpcompile.py from shaders/vp/ (build/glsmoke/
 * vp_*.h, made by the Makefile):
 *   D  transform.vp -- must equal the fixed function too (its position's w
 *      is a constant 1; A takes w from the fetch: if A fails and D passes,
 *      the fetch's w is the difference)
 *   E  keyblend.vp, GLQuake's keyframe blend: keyframe B (in the normal) =
 *      keyframe A, shades 0.25 / 0.75 in colour x / y, t 0.5, scale 1,
 *      ambient 0.25 -- grey 0.75 (191) everywhere
 * Checks, each PASS/FAIL: A = fixed function at five points; B magenta;
 * B again after a clear and a frame change (SE_VAP_CNTL's program bit
 * after D_VAP); B over 3000 quads in one frame (rebases inside); B through
 * glCallList; C the normal's colour; disabled = fixed function again; a
 * broken blob and ASCII refused with GL_INVALID_OPERATION and a reason.
 *
 * On the card 2026-12-03 (Hamiller, A4000D, Radeon 9200, 16-bit Workbench):
 * every case right in both placements (bank 1 and RadeonGLVProgBank0=1), no
 * hang, no engine or CP reset, checker on and silent.
 *
 * On the null card glReadPixels sees no pixels (nothing is drawn): then
 * only the error checks count, and the log (radeongl.log: the checker's
 * verdict on every packet) is what to read. RadeonGLVProgBank0=1 runs the
 * same with Mesa's placement. rc 0 PASS, 10 FAIL, 20 no setup.
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>
#include <proto/r200shaders.h>
#include <r200shaders.h>
#include "r2pvs.h"
#include "rglport.h"              /* lib/: the public port (OnRadeon) */
#include "vp_transform.h"           /* build/glsmoke: tools/vpcompile.py --c-array */
#include "vp_keyblend.h"

static const char ver[] = "$VER: GLVProg 0.1 (03.12.2026)";

#define W 320
#define H 240

struct Library *R200ShadersBase;

static int fails;
static int pixels_seen;

/* --- building an RVP blob (big-endian: the 68k's own order) --------------- */

static ULONG blob[3][200];
static ULONG blob_len[3];

static ULONG FB(float f)
{
    union { float f; ULONG u; } x;

    x.f = f;
    return x.u;
}

static ULONG Src(ULONG idx, ULONG cls)
{
    return R2PVS_MAKE_SRC(idx, R2PVS_SEL_X, R2PVS_SEL_Y, R2PVS_SEL_Z, R2PVS_SEL_W, cls, 0);
}

/* which: 0 A (colour pass), 1 B (constant), 2 C (normal) */
static void Build(int which)
{
    ULONG *b;
    ULONG n, i, s0, s1;
    static const char text[] = "!!ARBvp1.0 # hand-assembled by GLVProg";
    ULONG tl;

    b = blob[which];
    n = 10;                         /* after the header */
    /* four DOTs: result.position.{x,y,z,w} = mvp.row[i] . vertex.position */
    for (i = 0; i < 4; i++)
    {
        s0 = Src(i, R2PVS_IN_CLASS_PARAM);
        s1 = Src(R2PVS_IN_POS, R2PVS_IN_CLASS_ATTR);
        b[n++] = R2PVS_MAKE_OP(R2PVS_OP_DOT, R2PVS_OUT_CLASS_POS, 0, R2PVS_OUT_WRITE_X << i);
        b[n++] = s0;
        b[n++] = s1;
        b[n++] = R2PVS_UNUSED(s1);
    }
    /* the colour: MOV = ADD src0 + ZERO(src0) */
    if (which == 0)
        s0 = Src(R2PVS_IN_COLOR0, R2PVS_IN_CLASS_ATTR);
    else if (which == 1)
        s0 = Src(4, R2PVS_IN_CLASS_PARAM);
    else
        s0 = R2PVS_MAKE_SRC(R2PVS_IN_NORMAL, R2PVS_SEL_X, R2PVS_SEL_Y, R2PVS_SEL_Z, R2PVS_SEL_ONE,
                            R2PVS_IN_CLASS_ATTR, 0);
    s1 = R2PVS_ZERO(s0);
    b[n++] = R2PVS_MAKE_OP(R2PVS_OP_ADD, R2PVS_OUT_CLASS_COLOR, 0, R2PVS_OUT_WRITE_ALL);
    b[n++] = s0;
    b[n++] = s1;
    b[n++] = R2PVS_UNUSED(s1);
    /* bindings: parameters 0..3 the MVP's rows, (B) 4 the constant */
    for (i = 0; i < 4; i++)
    {
        b[n++] = (i << 16) | RVP_BIND_MATRIX;
        b[n++] = ((ULONG) RVP_MTX_MVP << 16) | i;
    }
    if (which == 1)
    {
        b[n++] = (4UL << 16) | RVP_BIND_CONST;
        b[n++] = 0;                 /* constant 0 */
        b[n++] = FB(1.0f);
        b[n++] = FB(0.0f);
        b[n++] = FB(1.0f);
        b[n++] = FB(1.0f);
    }
    tl = sizeof(text) - 1;
    for (i = 0; i < (tl + 3) / 4; i++)
        b[n + i] = 0;
    CopyMem((APTR) text, (APTR) &b[n], tl);
    n += (tl + 3) / 4;
    b[0] = RVP_MAGIC;
    b[1] = ((ULONG) RVP_VERSION << 16) | RVP_HDR_SIZE;
    b[2] = (5UL << 16) | (which == 1 ? 5UL : 4UL);         /* ninstr, nparams */
    b[3] = (3UL << 16) | (which == 1 ? 5UL : 4UL);         /* pos_end, nbind */
    b[4] = (which == 1 ? 1UL : 0UL) << 16;                 /* nconst */
    b[5] = RVP_IN_POS | (which == 0 ? RVP_IN_COLOR0 : which == 2 ? RVP_IN_NORMAL : 0);
    b[6] = RVP_OUT_POS | RVP_OUT_COLOR0;
    b[7] = tl;
    b[8] = 0;
    b[9] = 0;
    blob_len[which] = n * 4;
}

/* --- the scene ---------------------------------------------------------- */

static void Setup(void)
{
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-1.0, 1.0, -0.75, 0.75, 1.5, 10.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -3.0f);
    glRotatef(20.0f, 0.0f, 0.0f, 1.0f);
    glRotatef(25.0f, 1.0f, 0.0f, 0.0f);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING);
    glShadeModel(GL_SMOOTH);
}

static void Quad(GLfloat s)
{
    glBegin(GL_QUADS);
    glNormal3f(0.25f, 0.5f, 1.0f);
    glColor4f(1.0f, 0.0f, 0.0f, 1.0f); glVertex3f(-s, -s, 0.0f);
    glColor4f(0.0f, 1.0f, 0.0f, 1.0f); glVertex3f(s, -s, 0.0f);
    glColor4f(0.0f, 0.0f, 1.0f, 1.0f); glVertex3f(s, s, 0.0f);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f); glVertex3f(-s, s, 0.0f);
    glEnd();
}

/* keyframe B in the normal = keyframe A; shades 0.25 (A) and 0.75 (B) */
static void QuadKB(GLfloat s)
{
    glBegin(GL_QUADS);
    glColor4f(0.25f, 0.75f, 0.0f, 1.0f);
    glNormal3f(-s, -s, 0.0f); glVertex3f(-s, -s, 0.0f);
    glNormal3f(s, -s, 0.0f); glVertex3f(s, -s, 0.0f);
    glNormal3f(s, s, 0.0f); glVertex3f(s, s, 0.0f);
    glNormal3f(-s, s, 0.0f); glVertex3f(-s, s, 0.0f);
    glEnd();
}

static void Clear(void)
{
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
}

#define NPT 5
static const int pts[NPT][2] = { { W / 2, H / 2 }, { W / 2 - 40, H / 2 - 30 }, { W / 2 + 40, H / 2 - 30 },
                                 { W / 2 + 40, H / 2 + 30 }, { W / 2 - 40, H / 2 + 30 } };

static GLubyte last[NPT][4];        /* the last Sample(), printed with a verdict */

/* 1: this program's context is on the Radeon, 0: on the null card, -1: not
 * known (no RadeonGL port, or not listed). From RadeonGL's public port, whose
 * list names every context with its program (rglport.h): on the Radeon no
 * pixels read back is a failure, not "the null card" (audit test-6). */
static LONG card = -1;

static LONG OnRadeon(const char *me)
{
    struct RglPort *p;
    const char *n;
    const char *s;
    ULONG i, k;
    LONG on;
    char a, b;

    on = -1;
    Forbid();
    p = (struct RglPort *) FindPort((STRPTR) RGLPORT_NAME);
    if (p != NULL && p->rp_Version >= 2)
        for (i = 0; i < p->rp_NCtx && i < RGLPORT_MAXCTX; i++)
        {
            n = p->rp_Ctx[i].rc_Name;
            for (s = n; *s != 0; s++)
                if (*s == ':' || *s == '/')
                    n = s + 1;              /* the name without its path */
            for (k = 0; ; k++)
            {
                a = n[k];
                b = me[k];
                if (a >= 'a' && a <= 'z')
                    a = (char) (a - 'a' + 'A');
                if (b >= 'a' && b <= 'z')
                    b = (char) (b - 'a' + 'A');
                if (a != b || a == 0)
                    break;
            }
            if (a == b)
                on = p->rp_Ctx[i].rc_Radeon ? 1 : 0;
        }
    Permit();
    return on;
}

static void Sample(GLubyte out[NPT][4])
{
    int i;

    glFinish();
    for (i = 0; i < NPT; i++)
    {
        out[i][0] = out[i][1] = out[i][2] = out[i][3] = 0;
        glReadPixels(pts[i][0], pts[i][1], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out[i]);
        if (out[i][0] | out[i][1] | out[i][2])
            pixels_seen = 1;
        last[i][0] = out[i][0];
        last[i][1] = out[i][1];
        last[i][2] = out[i][2];
    }
}

/* A 16-bit screen (RGB565, ordered dither) reads back in steps of 8 (red,
 * blue) and 4 (green), and the fixed function's own picture moved by up to 9
 * between two runs on Hamiller (2026-12-03): 12 is one step and the dither */
static int Near(int a, int b)
{
    return a - b <= 12 && b - a <= 12;
}

static void Verdict(const char *name, int ok, const char *detail)
{
    int i;

    if (!pixels_seen)
    {
        if (card == 1)
        {
            Printf("%-46s FAIL (no pixels read back on the Radeon) %s\n", (LONG) name, (LONG) detail);
            fails++;
        }
        else
            Printf("%-46s (no pixels: null card) %s\n", (LONG) name, (LONG) detail);
        return;
    }
    Printf("%-46s %s %s\n", (LONG) name, (LONG) (ok ? "PASS" : "FAIL"), (LONG) detail);
    for (i = 0; i < NPT; i++)
        Printf("%s%3ld %3ld %3ld", (LONG) (i == 0 ? "      " : " | "), (LONG) last[i][0], (LONG) last[i][1],
               (LONG) last[i][2]);
    PutStr("\n");
    if (!ok)
        fails++;
}

static void ErrCheck(const char *where)
{
    GLenum e;

    e = glGetError();
    if (e != GL_NO_ERROR)
    {
        Printf("%-46s FAIL GL error 0x%04lx\n", (LONG) where, (LONG) e);
        fails++;
    }
}

static int SameAs(GLubyte a[NPT][4], GLubyte b[NPT][4])
{
    int i, k;

    for (i = 0; i < NPT; i++)
        for (k = 0; k < 3; k++)
            if (!Near(a[i][k], b[i][k]))
                return 0;
    return 1;
}

static int AllIs(GLubyte a[NPT][4], int r, int g, int b, int n)
{
    int i;

    for (i = 0; i < n; i++)
        if (!Near(a[i][0], r) || !Near(a[i][1], g) || !Near(a[i][2], b))
            return 0;
    return 1;
}

int main(void)
{
    GLubyte ff[NPT][4], px[NPT][4];
    ULONG prog[5];
    static const GLfloat kb_t[4] = { 0.5f, 0.0f, 0.0f, 0.0f };
    static const GLfloat kb_light[4] = { 1.0f, 0.25f, 0.0f, 0.0f };
    LONG maxi;
    GLuint list;
    GLenum e;

    int i;

    (void) ver;
    if (!MiniGLOpen())
    {
        PutStr("GLVProg: no minigl.library\n");
        return 20;
    }
    if (!mglCreateContext(0, 0, W, H))
    {
        PutStr("GLVProg: no context\n");
        MiniGLClose();
        return 20;
    }
    card = OnRadeon("GLVProg");
    R200ShadersBase = OpenLibrary((STRPTR) R200SHADERS_NAME, R200SHADERS_VERSION);
    if (R200ShadersBase == NULL)
    {
        PutStr("GLVProg: no r200shaders.library (or not this RadeonGL's)\n");
        mglDeleteContext();
        MiniGLClose();
        return 20;
    }
    Printf("GLVProg: %s\n", (LONG) R200ShadersBase->lib_IdString);
    for (i = 0; i < 3; i++)
        Build(i);
    Setup();

    /* the fixed function's picture */
    Clear();
    Quad(1.0f);
    Sample(ff);
    Printf("fixed function: %ld %ld %ld | %ld %ld %ld | %ld %ld %ld | %ld %ld %ld | %ld %ld %ld\n",
           (LONG) ff[0][0], (LONG) ff[0][1], (LONG) ff[0][2], (LONG) ff[1][0], (LONG) ff[1][1], (LONG) ff[1][2],
           (LONG) ff[2][0], (LONG) ff[2][1], (LONG) ff[2][2], (LONG) ff[3][0], (LONG) ff[3][1], (LONG) ff[3][2],
           (LONG) ff[4][0], (LONG) ff[4][1], (LONG) ff[4][2]);
    mglSwitchDisplay();
    ErrCheck("fixed function");

    r2sGetProgramivARB(GL_VERTEX_PROGRAM_ARB, GL_MAX_PROGRAM_NATIVE_INSTRUCTIONS_ARB, &maxi);
    Printf("max native instructions: %ld\n", maxi);
    r2sGenProgramsARB(5, prog);
    for (i = 0; i < 3; i++)
    {
        r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[i]);
        r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, (LONG) blob_len[i], blob[i]);
        e = glGetError();
        if (e != GL_NO_ERROR)
        {
            Printf("load %ld: FAIL 0x%04lx: %s\n", (LONG) i, (LONG) e, (LONG) r2sGetProgramErrorStringARB());
            fails++;
        }
    }
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[3]);
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, (LONG) sizeof(vp_transform), vp_transform);
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[4]);
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, (LONG) sizeof(vp_keyblend), vp_keyblend);
    r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 0, kb_t);
    r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 1, kb_light);
    e = glGetError();
    if (e != GL_NO_ERROR)
    {
        Printf("load compiled: FAIL 0x%04lx: %s\n", (LONG) e, (LONG) r2sGetProgramErrorStringARB());
        fails++;
    }

    /* A: what the fixed function draws */
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[0]);
    r2sEnable(GL_VERTEX_PROGRAM_ARB);
    Clear();
    Quad(1.0f);
    Sample(px);
    Verdict("A transform + colour = fixed function", SameAs(px, ff), "");
    mglSwitchDisplay();
    ErrCheck("A");

    /* B: magenta */
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[1]);
    Clear();
    Quad(1.0f);
    Sample(px);
    Verdict("B constant colour (magenta)", AllIs(px, 255, 0, 255, NPT), "");
    mglSwitchDisplay();
    /* B after a clear and a frame change (the program bit again) */
    Clear();
    Quad(1.0f);
    Sample(px);
    Verdict("B after a clear and a frame change", AllIs(px, 255, 0, 255, NPT), "");
    mglSwitchDisplay();
    ErrCheck("B");

    /* B over 3000 quads in one frame: rebases on the way */
    Clear();
    for (i = 0; i < 3000; i++)
        Quad(1.0f - (GLfloat) (i % 50) * 0.002f);
    Sample(px);
    Verdict("B over 3000 quads (flushes inside)", AllIs(px, 255, 0, 255, NPT), "");
    mglSwitchDisplay();
    ErrCheck("B 3000");

    /* B through a display list (made without a program, replayed with it) */
    r2sDisable(GL_VERTEX_PROGRAM_ARB);
    list = glGenLists(1);
    glNewList(list, GL_COMPILE);
    Quad(1.0f);
    glEndList();
    r2sEnable(GL_VERTEX_PROGRAM_ARB);
    Clear();
    glCallList(list);
    Sample(px);
    Verdict("B through glCallList", AllIs(px, 255, 0, 255, NPT), "");
    mglSwitchDisplay();
    glDeleteLists(list, 1);
    ErrCheck("B list");

    /* C: the normal (0.25, 0.5, 1) as the colour */
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[2]);
    Clear();
    Quad(1.0f);
    Sample(px);
    Verdict("C normal as colour (64 128 255)", AllIs(px, 64, 128, 255, NPT), "");
    mglSwitchDisplay();
    ErrCheck("C");

    /* D: compiled transform.vp */
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[3]);
    Clear();
    Quad(1.0f);
    Sample(px);
    Verdict("D compiled transform.vp = fixed function", SameAs(px, ff), "");
    mglSwitchDisplay();
    ErrCheck("D");

    /* E: compiled keyblend.vp */
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[4]);
    Clear();
    QuadKB(1.0f);
    Sample(px);
    Verdict("E compiled keyblend.vp (191 191 191)", AllIs(px, 191, 191, 191, NPT), "");
    mglSwitchDisplay();
    ErrCheck("E");

    /* off: the fixed function again */
    r2sDisable(GL_VERTEX_PROGRAM_ARB);
    Clear();
    Quad(1.0f);
    Sample(px);
    Verdict("disabled = fixed function again", SameAs(px, ff), "");
    mglSwitchDisplay();
    ErrCheck("disabled");

    /* refusals */
    blob[0][0] = 0x12345678UL;
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[0]);
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, (LONG) blob_len[0], blob[0]);
    e = glGetError();
    Printf("%-46s %s (%s)\n", (LONG) "a broken blob refused", (LONG) (e == GL_INVALID_OPERATION ? "PASS" : "FAIL"),
           (LONG) r2sGetProgramErrorStringARB());
    if (e != GL_INVALID_OPERATION)
        fails++;
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, 10, (APTR) "!!ARBvp1.0");
    e = glGetError();
    Printf("%-46s %s (%s)\n", (LONG) "ASCII refused (v1)", (LONG) (e == GL_INVALID_OPERATION ? "PASS" : "FAIL"),
           (LONG) r2sGetProgramErrorStringARB());
    if (e != GL_INVALID_OPERATION)
        fails++;

    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, 0);
    r2sDeleteProgramsARB(5, prog);
    CloseLibrary(R200ShadersBase);
    mglDeleteContext();
    MiniGLClose();

    PutStr(fails ? "GLVProg: FAIL\n" : (pixels_seen ? "GLVProg: PASS\n" : "GLVProg: PASS (errors only: no pixels)\n"));
    return fails ? 10 : 0;
}
