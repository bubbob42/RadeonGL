/*
 * glvpal.c -- GLVPal: ARL on the card (RadeonGL 0.74, 2026-12-23). 28 parts
 * with a matrix each, drawn
 *   ff      by the fixed function, 28 locked draws, glMultMatrixf between
 *   vp      by transform.vp, the same 28 draws
 *   pal     by palette.vp, ONE locked draw, each vertex naming its part
 * The three pictures must agree at every part's centre and be black between
 * the parts; then the time of a frame of each, every matrix new each frame.
 * MOVE: one part's matrix new instead of all. First argument: frames a
 * measurement (default 200). rc 0 PASS, 10 FAIL, 20 no setup.
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/timer.h>
#include <proto/minigl.h>
#include <proto/r200shaders.h>
#include <r200shaders.h>
#include "vp_transform.h"
#include "vp_palette.h"

#ifndef GL_RGL_STATIC_ARRAYS_HINT
#define GL_RGL_STATIC_ARRAYS_HINT 0x52474c01UL
#endif

static const char ver[] = "$VER: GLVPal 0.1 (23.12.2026)";

#define W 640
#define H 480
#define PARTS 28
#define TRIS 24                     /* a part: a fan's worth of small triangles */
#define NV (TRIS * 3)

struct Library *R200ShadersBase;
struct Device *TimerBase;
static struct timerequest treq;

static GLfloat pos[PARTS * NV][3];
static GLubyte col[PARTS * NV][4];
static GLfloat mat[PARTS][16];
static int fails;

static ULONG Micros(void)
{
    struct EClockVal ev;
    ULONG f;

    f = ReadEClock(&ev);
    return (ULONG) (((unsigned long long) ev.ev_hi << 32 | ev.ev_lo) * 1000000ULL / f);
}

/* A part: a square of 40 pixels around (0, 0) in TRIS slices, one colour */
static void Build(void)
{
    int p, t, k;
    GLfloat *v;
    GLfloat a, b;

    for (p = 0; p < PARTS; p++)
        for (t = 0; t < TRIS; t++)
        {
            a = -20.0f + 40.0f * (GLfloat) (t / 2) / (GLfloat) (TRIS / 2);
            b = a + 40.0f / (GLfloat) (TRIS / 2);
            v = pos[(p * TRIS + t) * 3];
            v[0] = a;               v[1] = (t & 1) ? 20.0f : -20.0f; v[2] = 0.0f;
            v[3] = b;               v[4] = -20.0f;                   v[5] = 0.0f;
            v[6] = (t & 1) ? b : a; v[7] = 20.0f;                    v[8] = 0.0f;
            for (k = 0; k < 3; k++)
            {
                col[(p * TRIS + t) * 3 + k][0] = (GLubyte) ((p & 1) ? 255 : 64);
                col[(p * TRIS + t) * 3 + k][1] = (GLubyte) ((p & 2) ? 255 : 64);
                col[(p * TRIS + t) * 3 + k][2] = (GLubyte) (64 + 6 * p);
                col[(p * TRIS + t) * 3 + k][3] = (GLubyte) (3 * p);
            }
        }
}

static int Cx(int p) { return 50 + (p % 7) * 90; }
static int Cy(int p) { return 60 + (p / 7) * 120; }

/* part p in its cell, a little to and fro with the frame */
static void Matrices(int frame, int only)
{
    int p;
    GLfloat *m;

    for (p = 0; p < PARTS; p++)
    {
        if (only >= 0 && p != only)
            continue;
        m = mat[p];
        m[0] = m[5] = m[10] = m[15] = 1.0f;
        m[1] = m[2] = m[3] = m[4] = m[6] = m[7] = m[8] = m[9] = m[11] = m[14] = 0.0f;
        m[12] = (GLfloat) Cx(p) + (GLfloat) ((frame + p) % 9);
        m[13] = (GLfloat) Cy(p) + (GLfloat) ((frame + p) % 7);
    }
}

static void Separate(void)
{
    int p;

    for (p = 0; p < PARTS; p++)
    {
        glPushMatrix();
        glMultMatrixf(mat[p]);
        glDrawArrays(GL_TRIANGLES, p * NV, NV);
        glPopMatrix();
    }
}

static void Palette(void)
{
    int p, r;
    GLfloat v[4];
    const GLfloat *m;

    for (p = 0; p < PARTS; p++)
    {
        m = mat[p];
        for (r = 0; r < 3; r++)
        {
            v[0] = m[r];
            v[1] = m[4 + r];
            v[2] = m[8 + r];
            v[3] = m[12 + r];
            r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 3 * p + r, v);
        }
    }
    glDrawArrays(GL_TRIANGLES, 0, PARTS * NV);
}

static GLuint prog[2];
static const char *const names[3] = { "ff ", "vp ", "pal" };

static void Frame(int how)
{
    glClear(GL_COLOR_BUFFER_BIT);
    if (how == 0)
        Separate();
    else
    {
        r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[how - 1]);
        r2sEnable(GL_VERTEX_PROGRAM_ARB);
        if (how == 1)
            Separate();
        else
            Palette();
        r2sDisable(GL_VERTEX_PROGRAM_ARB);
    }
}

static int Differs(int a, int b)
{
    return a - b > 12 || b - a > 12;
}

static void Check(int how, int frame)
{
    GLubyte c[4], g[4];
    int p, bad, stray;

    Frame(how);
    glFinish();
    bad = stray = 0;
    for (p = 0; p < PARTS; p++)
    {
        c[0] = c[1] = c[2] = g[0] = g[1] = g[2] = 0;
        glReadPixels((GLint) mat[p][12], (GLint) mat[p][13], 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
        glReadPixels(Cx(p) + 40, Cy(p) + 50, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, g);
        if (Differs(c[0], (p & 1) ? 255 : 64) || Differs(c[1], (p & 2) ? 255 : 64) || Differs(c[2], 64 + 6 * p))
        {
            if (bad++ == 0)
                Printf("  %s frame %ld part %ld: %ld %ld %ld\n", (LONG) names[how], (LONG) frame, (LONG) p,
                       (LONG) c[0], (LONG) c[1], (LONG) c[2]);
        }
        if (g[0] | g[1] | g[2])
            stray++;
    }
    Printf("%s frame %ld: %s (%ld of 28 parts wrong, %ld stray)\n", (LONG) names[how], (LONG) frame,
           (LONG) ((bad || stray) ? "FAIL" : "PASS"), (LONG) bad, (LONG) stray);
    if (bad || stray)
        fails++;
    mglSwitchDisplay();
}

int main(int argc, char **argv)
{
    int how, i, n, move;
    ULONG t0, t1;
    LONG arg;
    GLenum e;

    (void) ver;
    n = 200;
    if (argc > 1 && StrToLong((STRPTR) argv[1], &arg) > 0 && arg > 0)
        n = (int) arg;
    if (OpenDevice((STRPTR) TIMERNAME, UNIT_ECLOCK, (struct IORequest *) &treq, 0) != 0)
        return 20;
    TimerBase = treq.tr_node.io_Device;
    if (!MiniGLOpen())
    {
        PutStr("GLVPal: no minigl.library\n");
        CloseDevice((struct IORequest *) &treq);
        return 20;
    }
    if (!mglCreateContext(0, 0, W, H))
    {
        PutStr("GLVPal: no context\n");
        MiniGLClose();
        CloseDevice((struct IORequest *) &treq);
        return 20;
    }
    mglEnableSync(GL_FALSE);
    R200ShadersBase = OpenLibrary((STRPTR) R200SHADERS_NAME, R200SHADERS_VERSION);
    if (R200ShadersBase == NULL)
    {
        PutStr("GLVPal: no r200shaders.library\n");
        fails = 20;
    }
    else
    {
        Build();
        glViewport(0, 0, W, H);
        glMatrixMode(GL_PROJECTION);
        glLoadIdentity();
        glOrtho(0.0, W, 0.0, H, -1.0, 1.0);
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        glDisable(GL_DEPTH_TEST);
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        r2sGenProgramsARB(2, prog);
        r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[0]);
        r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, (LONG) sizeof(vp_transform), vp_transform);
        r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[1]);
        r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, (LONG) sizeof(vp_palette), vp_palette);
        r2sGetProgramivARB(GL_VERTEX_PROGRAM_ARB, GL_MAX_PROGRAM_NATIVE_ADDRESS_REGISTERS_ARB, &arg);
        e = glGetError();
        Printf("address registers: %ld\n", arg);
        n = (e != GL_NO_ERROR) ? 0 : n;
        if (e != GL_NO_ERROR)
        {
            Printf("load: FAIL 0x%04lx: %s\n", (LONG) e, (LONG) r2sGetProgramErrorStringARB());
            fails++;
        }
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        glVertexPointer(3, GL_FLOAT, 0, pos);
        glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
        glHint(GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
        glLockArraysEXT(0, PARTS * NV);
        for (i = 0; n > 0 && i < 4; i++)
        {
            Matrices(i * 5, -1);
            for (how = 0; how < 3; how++)
                Check(how, i);
        }
        for (move = 0; n > 0 && fails == 0 && move < 2; move++)
            for (i = 0; i < 6; i++)
            {
                int f;

                how = (i < 3) ? i : 5 - i;          /* there and back */
                glFinish();
                t0 = Micros();
                for (f = 0; f < n; f++)
                {
                    Matrices(f, move ? 5 : -1);
                    Frame(how);
                    mglSwitchDisplay();
                }
                glFinish();
                t1 = Micros();
                Printf("%s %s: %ld us a frame\n", (LONG) names[how], (LONG) (move ? "one part moves " : "all parts move"),
                       (LONG) ((t1 - t0) / (ULONG) n));
            }
        glUnlockArraysEXT();
        e = glGetError();
        if (e != GL_NO_ERROR)
        {
            Printf("GL error 0x%04lx\n", (LONG) e);
            fails++;
        }
        r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, 0);
        r2sDeleteProgramsARB(2, prog);
        CloseLibrary(R200ShadersBase);
    }
    mglDeleteContext();
    MiniGLClose();
    CloseDevice((struct IORequest *) &treq);
    PutStr(fails ? "GLVPal: FAIL\n" : "GLVPal: PASS\n");
    return fails ? 10 : 0;
}
