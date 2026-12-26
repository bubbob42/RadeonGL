/*
 * glsprite.c -- GLSprite: textured point sprites (GL_ARB_point_sprite) and
 * a vertex program's point size (GL_VERTEX_PROGRAM_POINT_SIZE_ARB) on the
 * card (2026-12-26; src/core/sprite.c, the host's twin test/host/test_sprite.c)
 *
 *   GLSprite [-SHOT] [-BENCH] [SECONDS=n] [SCENE=letters] [DEPTH=16|32]
 *            [ID=mode] [LOOPS=n]
 *
 * Every scene asks one question and judges it by the pixels read back, each
 * check a line with PASS or FAIL. A scene's name is printed before it draws:
 * if the card stops, the last line names what stopped it.
 *
 *   q  the names: extension, enables, size ranges (two values), errors
 *   a  a 32-pixel point with an image of four quarters: which corner lands
 *      where (GL: s to the right, t down), GL_COORD_REPLACE_ARB on and off
 *   b  sizes 1 to 256: exactly the pixels a square around the vertex covers
 *      (even sizes at whole coordinates, odd ones at halves; the ties are
 *      printed, not judged)
 *   c  two units, one of them replaced, both ways, then both
 *   d  sprites off: plain points as in RadeonGL 0.76, also with
 *      GL_COORD_REPLACE_ARB still on, switched between two draws of a frame
 *   e  sizes from a vertex program (shaders/vp/sprite.vp): 4, 8, 16 and 32
 *      pixels in one draw; the enable off, or the program off: glPointSize
 *   f  a soft round texture, blended
 *   g  sprites, plain points and perspective triangles in turn in one frame,
 *      opaque and blended
 *   n  no glTexCoord at all; coordinate arrays overridden: glDrawArrays,
 *      glDrawElements, buffer objects; a display list
 *   w  a perspective projection: the texture must not grow with w
 *
 * -SHOT: afterwards one picture of all of it for SECONDS (10).
 * -BENCH: afterwards 500 sprites of 8 pixels in one vertex buffer against
 * the same squares as GL_QUADS, LOOPS draws of each (200): milliseconds a
 * draw, and what 300 redundant resets cost.
 *
 * A library that draws sprites as 0.76 did (plain points, the new enums
 * GL_INVALID_ENUM) fails every scene: this source run on the simulator with
 * 0.76's core, 71 of 102 checks.
 *
 * rc 0 PASS, 5 stopped by Ctrl-C, 10 FAIL, 20 no setup.
 * GCC only: it links the MiniGL SDK's import library, as GLSmoke does.
 * Built twice: against minigl 31's SDK (GLSprite) and 29.1's (GLSprite29:
 * the old, shorter dispatch table; no buffer objects).
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <devices/timer.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/timer.h>
#include <proto/minigl.h>
#include <proto/r200shaders.h>
#include <r200shaders.h>
#include "vp_sprite.h"              /* build/glsmoke: tools/vpcompile.py --c-array */

static const char ver[] = "$VER: GLSprite 0.1 (26.12.2026)";

#ifndef GL_POINT_SPRITE_ARB
#define GL_POINT_SPRITE_ARB             0x8861
#define GL_COORD_REPLACE_ARB            0x8862
#endif
#ifndef GL_VERTEX_PROGRAM_POINT_SIZE_ARB
#define GL_VERTEX_PROGRAM_POINT_SIZE_ARB 0x8642
#endif
#ifndef GL_POINT_SIZE_RANGE
#define GL_POINT_SIZE_RANGE             0x0B12
#endif
#ifndef GL_ALIASED_POINT_SIZE_RANGE
#define GL_ALIASED_POINT_SIZE_RANGE     0x846D
#endif

#define W 640
#define H 480
#define GRAB 300                    /* the largest square read back */

#define TEMPLATE "-SHOT=SHOT/S,-BENCH=BENCH/S,SECONDS/K/N,SCENE/K,DEPTH/K/N,ID/K,LOOPS/K/N"
enum { A_SHOT, A_BENCH, A_SECONDS, A_SCENE, A_DEPTH, A_ID, A_LOOPS, A_COUNT };

struct Library *R200ShadersBase = NULL;
struct Device *TimerBase = NULL;
static ULONG clk_Freq = 709379;

static int fails, passes;
static int pixels_seen;
static GLubyte *grab;               /* GRAB x GRAB x RGBA */
static GLuint tex_q1, tex_q2, tex_soft;
static GLuint prog;

/* --- the verdicts ----------------------------------------------------------- */

static void Check(const char *what, int ok)
{
    Printf("  %-58s %s\n", (LONG) what, (LONG) (ok ? "PASS" : "FAIL"));
    if (ok)
        passes++;
    else
        fails++;
    Flush(Output());
}

static void ErrCheck(const char *what, GLenum want)
{
    GLenum e;

    e = glGetError();
    if (e != want)
    {
        Printf("  %-58s FAIL (GL error 0x%04lx, want 0x%04lx)\n", (LONG) what, (LONG) e, (LONG) want);
        fails++;
        while (glGetError() != GL_NO_ERROR)
            ;
    }
}

static void Scene(const char *what)
{
    Printf("%s\n", (LONG) what);
    Flush(Output());                /* on paper before the card gets it */
}

/* --- the picture ------------------------------------------------------------ */

static int gx, gy, gw, gh;          /* what grab holds */

static void Grab(int x, int y, int w, int h)
{
    int i;

    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (w > GRAB) w = GRAB;
    if (h > GRAB) h = GRAB;
    gx = x; gy = y; gw = w; gh = h;
    for (i = 0; i < w * h * 4; i++)
        grab[i] = 0x55;
    glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, grab);
    for (i = 0; i < w * h; i++)
        if (grab[i * 4] > 0x60 || grab[i * 4 + 1] > 0x60 || grab[i * 4 + 2] > 0x60)
            pixels_seen = 1;
}

static const GLubyte *At(int x, int y)
{
    static const GLubyte none[4] = { 0x55, 0x55, 0x55, 0x55 };

    if (x < gx || y < gy || x >= gx + gw || y >= gy + gh)
        return none;
    return grab + ((y - gy) * gw + (x - gx)) * 4;
}

/* a pixel as a letter: '.' black, r g b y c m w, '?' none of them */
static char Letter(int x, int y)
{
    static const char name[8] = { '.', 'r', 'g', 'y', 'b', 'm', 'c', 'w' };
    const GLubyte *p;
    int i, k;

    p = At(x, y);
    k = 0;
    for (i = 0; i < 3; i++)
        if (p[i] > 200)
            k |= 1 << i;
        else if (p[i] > 55)
            return '?';
    return name[k];
}

/* The square [x0, x0 + n) x [y0, y0 + n) and nothing in the two pixels
 * around it. q: its quarters, upper left, upper right, lower left, lower
 * right (an odd size's middle row and column may be either side's), or NULL:
 * lit at all. Says what it saw when it is wrong. */
static int Square(const char *what, int x0, int y0, int n, const char *q)
{
    int x, y, bad, x1, y1, xm, ym, k;
    char c;
    char seen[6];

    Grab(x0 - 8, y0 - 8, n + 16, n + 16);
    bad = 0;
    x1 = y1 = -1;
    xm = ym = 9999;
    for (y = y0 - 8; y < y0 + n + 8; y++)
        for (x = x0 - 8; x < x0 + n + 8; x++)
        {
            if (x < 0 || y < 0 || x >= W || y >= H)
                continue;
            c = Letter(x, y);
            if (c != '.')
            {
                if (x < xm) xm = x;
                if (x > x1) x1 = x;
                if (y < ym) ym = y;
                if (y > y1) y1 = y;
            }
            if (x < x0 || y < y0 || x >= x0 + n || y >= y0 + n)
                bad += c != '.';
            else if (q == NULL)
                bad += c == '.';
            else if ((n & 1) && (x - x0 == n / 2 || y - y0 == n / 2))
                bad += c == '.';
            else
            {
                k = (y - y0 >= (n + 1) / 2 ? 0 : 2) + (x - x0 >= (n + 1) / 2 ? 1 : 0);
                bad += c != q[k];
            }
        }
    Check(what, bad == 0);
    if (bad != 0)
    {
        seen[0] = Letter(x0 + n / 4, y0 + n - 1 - n / 4);
        seen[1] = Letter(x0 + n - 1 - n / 4, y0 + n - 1 - n / 4);
        seen[2] = '/';
        seen[3] = Letter(x0 + n / 4, y0 + n / 4);
        seen[4] = Letter(x0 + n - 1 - n / 4, y0 + n / 4);
        seen[5] = 0;
        Printf("      %ld pixels wrong; quarters (upper/lower) %s, want %s; ", (LONG) bad, (LONG) seen,
               (LONG) (q != NULL ? q : "any"));
        if (x1 < 0)
            PutStr("nothing lit\n");
        else
            Printf("lit x %ld..%ld y %ld..%ld, want x %ld..%ld y %ld..%ld\n", (LONG) xm, (LONG) x1, (LONG) ym,
                   (LONG) y1, (LONG) x0, (LONG) (x0 + n - 1), (LONG) y0, (LONG) (y0 + n - 1));
    }
    return bad == 0;
}

/* --- state ------------------------------------------------------------------ */

static void Pixels(void)            /* a unit a pixel, y up */
{
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (GLdouble) W, 0.0, (GLdouble) H, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

/* Every scene starts from here */
static void Home(void)
{
    int u;

    if (R200ShadersBase != NULL)
        r2sDisable(GL_VERTEX_PROGRAM_ARB);
    glDisable(GL_VERTEX_PROGRAM_POINT_SIZE_ARB);
    for (u = 1; u >= 0; u--)
    {
        glActiveTextureARB(GL_TEXTURE0_ARB + u);
        glDisable(GL_TEXTURE_2D);
        glTexEnvi(GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, GL_FALSE);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    }
    glDisable(GL_POINT_SPRITE_ARB);
    while (glGetError() != GL_NO_ERROR)     /* a library without them: the scenes say so */
        ;
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DITHER);
    glPointSize(1.0f);
    glColor4ub(255, 255, 255, 255);
    glViewport(0, 0, W, H);
    Pixels();
    glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glBindTexture(GL_TEXTURE_2D, tex_q1);
    glEnable(GL_TEXTURE_2D);
}

static void Sprites(int on)
{
    if (on)
        glEnable(GL_POINT_SPRITE_ARB);
    else
        glDisable(GL_POINT_SPRITE_ARB);
}

static void Replace(int on)
{
    glTexEnvi(GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, on ? GL_TRUE : GL_FALSE);
}

/* a point whose own coordinates lie in the image's last quarter (white) */
static void Dot(GLfloat x, GLfloat y, GLfloat size)
{
    glPointSize(size);
    glBegin(GL_POINTS);
    glTexCoord2f(0.75f, 0.75f);
    glVertex3f(x, y, 0.0f);
    glEnd();
}

/* An image of quarters: its first row first (t = 0): r g / b w, or y c / m g */
static void Quarters(GLuint name, int second)
{
    static const GLubyte a[2][4][3] = {
        { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 255 } },
        { { 255, 255, 0 }, { 0, 255, 255 }, { 255, 0, 255 }, { 0, 255, 0 } }
    };
    static GLubyte t[16 * 16 * 4];
    int i, k;

    for (i = 0; i < 256; i++)
    {
        k = ((i >> 4) >= 8 ? 2 : 0) + ((i & 15) >= 8 ? 1 : 0);
        t[i * 4 + 0] = a[second][k][0];
        t[i * 4 + 1] = a[second][k][1];
        t[i * 4 + 2] = a[second][k][2];
        t[i * 4 + 3] = 255;
    }
    glBindTexture(GL_TEXTURE_2D, name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
}

/* white, its alpha falling to 0 at the image's edge */
static void Soft(GLuint name)
{
    static GLubyte t[32 * 32 * 4];
    int x, y, d;

    for (y = 0; y < 32; y++)
        for (x = 0; x < 32; x++)
        {
            d = (2 * x - 31) * (2 * x - 31) + (2 * y - 31) * (2 * y - 31);
            d = 255 - d * 255 / (30 * 30);
            t[(y * 32 + x) * 4 + 0] = t[(y * 32 + x) * 4 + 1] = t[(y * 32 + x) * 4 + 2] = 255;
            t[(y * 32 + x) * 4 + 3] = (GLubyte) (d < 0 ? 0 : d);
        }
    glBindTexture(GL_TEXTURE_2D, name);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
}

/* --- the scenes --------------------------------------------------------------- */

static int HasExt(const char *name)
{
    const char *e;
    const char *p;
    int n, i;

    e = (const char *) glGetString(GL_EXTENSIONS);
    if (e == NULL)
        return 0;
    for (n = 0; name[n] != 0; n++)
        ;
    for (p = e; *p != 0; p++)
    {
        for (i = 0; i < n && p[i] == name[i]; i++)
            ;
        if (i == n && (p[n] == ' ' || p[n] == 0) && (p == e || p[-1] == ' '))
            return 1;
    }
    return 0;
}

static void CaseQ(void)
{
    GLfloat f[4];
    GLint i[4];

    Scene("q  names, enables, ranges, errors");
    Home();
    Check("GL_EXTENSIONS has GL_ARB_point_sprite", HasExt("GL_ARB_point_sprite"));
    Check("both enables are off at first", !glIsEnabled(GL_POINT_SPRITE_ARB)
          && !glIsEnabled(GL_VERTEX_PROGRAM_POINT_SIZE_ARB));
    ErrCheck("glIsEnabled", GL_NO_ERROR);
    glEnable(GL_POINT_SPRITE_ARB);
    ErrCheck("glEnable(GL_POINT_SPRITE_ARB)", GL_NO_ERROR);
    i[0] = -1;
    glGetIntegerv(GL_POINT_SPRITE_ARB, i);
    Check("glIsEnabled and glGetIntegerv say on", glIsEnabled(GL_POINT_SPRITE_ARB) && i[0] == 1);
    glDisable(GL_POINT_SPRITE_ARB);
    if (R200ShadersBase != NULL)
    {
        r2sEnable(GL_VERTEX_PROGRAM_POINT_SIZE_ARB);
        ErrCheck("r2sEnable(GL_VERTEX_PROGRAM_POINT_SIZE_ARB)", GL_NO_ERROR);
        Check("r2sEnable's state is glIsEnabled's", glIsEnabled(GL_VERTEX_PROGRAM_POINT_SIZE_ARB) != 0);
        glDisable(GL_VERTEX_PROGRAM_POINT_SIZE_ARB);
        glEnable(GL_VERTEX_PROGRAM_POINT_SIZE_ARB);
        r2sDisable(GL_VERTEX_PROGRAM_POINT_SIZE_ARB);
        Check("r2sDisable switches off what glEnable switched on",
              !glIsEnabled(GL_VERTEX_PROGRAM_POINT_SIZE_ARB));
    }
    ErrCheck("the point size enable", GL_NO_ERROR);
    f[0] = f[1] = f[2] = -7.0f;
    glGetFloatv(GL_POINT_SIZE_RANGE, f);
    i[0] = i[1] = i[2] = -7;
    glGetIntegerv(GL_ALIASED_POINT_SIZE_RANGE, i);
    Printf("  point sizes %ld .. %ld, aliased %ld .. %ld\n", (LONG) f[0], (LONG) f[1], (LONG) i[0], (LONG) i[1]);
    Check("both ranges: two values, 1 to 256 at least",
          f[0] == 1.0f && f[1] >= 256.0f && f[2] == -7.0f && i[0] == 1 && i[1] >= 256 && i[2] == -7);
    ErrCheck("the ranges", GL_NO_ERROR);
    glTexEnvi(GL_POINT_SPRITE_ARB, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    ErrCheck("another name of the target: GL_INVALID_ENUM", GL_INVALID_ENUM);
    glTexEnvi(GL_TEXTURE_ENV, GL_COORD_REPLACE_ARB, GL_TRUE);
    ErrCheck("another target for the name: GL_INVALID_ENUM", GL_INVALID_ENUM);
    glEnable(GL_COORD_REPLACE_ARB);
    ErrCheck("glEnable(GL_COORD_REPLACE_ARB): GL_INVALID_ENUM", GL_INVALID_ENUM);
    glBegin(GL_POINTS);
    glEnable(GL_POINT_SPRITE_ARB);
    glEnd();
    ErrCheck("glEnable between glBegin and glEnd", GL_INVALID_OPERATION);
}

static void CaseA(void)
{
    Scene("a  the corners: s to the right, t down");
    Home();
    Sprites(1);
    Dot(100.0f, 100.0f, 32.0f);
    Replace(1);
    Dot(200.0f, 100.0f, 32.0f);
    ErrCheck("the draws", GL_NO_ERROR);
    glFinish();
    (void) Square("sprites on, not replaced: the vertex's texel", 84, 84, 32, "wwww");
    (void) Square("replaced: the image's first row on top", 184, 84, 32, "rgbw");
    mglSwitchDisplay();
}

static void CaseB(void)
{
    static const int size[] = { 1, 2, 5, 9, 32, 64, 65, 100, 128, 256 };
    static char line[64];
    GLfloat c;
    int i, k, n, x, y, lo, hi, lo2, hi2;

    Scene("b  sizes: exactly the pixels of the square");
    for (i = 0; i < (int) (sizeof(size) / sizeof(size[0])); i++)
    {
        n = size[i];
        c = (n & 1) ? 0.5f : 0.0f;
        Home();
        Sprites(1);
        Replace(1);
        Dot(200.0f + c, 180.0f + c, (GLfloat) n);
        glFinish();
        /* "size nnn at 200.0, 180.0" */
        for (k = 0; k < 9; k++)
            line[k] = "size     "[k];
        line[5] = n >= 100 ? (char) ('0' + n / 100) : ' ';
        line[6] = n >= 10 ? (char) ('0' + n / 10 % 10) : ' ';
        line[7] = (char) ('0' + n % 10);
        for (k = 0; (line[9 + k] = ((n & 1) ? "around (200.5, 180.5)" : "around (200, 180)")[k]) != 0; k++)
            ;
        /* the quarters of a point this small are not all there */
        (void) Square(line, 200 - n / 2, 180 - n / 2, n, n >= 5 ? "rgbw" : NULL);
        mglSwitchDisplay();
    }
    /* the ties: the centre of an odd square on a pixel's corner, of an even
     * one in a pixel's middle -- which side gets the edge is the card's own */
    for (n = 4; n <= 5; n++)
    {
        c = (n & 1) ? 0.0f : 0.5f;
        Home();
        Sprites(1);
        Dot(200.0f + c, 180.0f + c, (GLfloat) n);
        glFinish();
        Grab(190, 170, 24, 24);
        lo = lo2 = 9999;
        hi = hi2 = -1;
        for (y = 170; y < 194; y++)
            for (x = 190; x < 214; x++)
                if (Letter(x, y) != '.')
                {
                    if (x < lo) lo = x;
                    if (x > hi) hi = x;
                    if (y < lo2) lo2 = y;
                    if (y > hi2) hi2 = y;
                }
        Printf("  a tie, size %ld around (200%s, 180%s): x %ld..%ld y %ld..%ld (not judged)\n", (LONG) n,
               (LONG) ((n & 1) ? "" : ".5"), (LONG) ((n & 1) ? "" : ".5"), (LONG) lo, (LONG) hi, (LONG) lo2,
               (LONG) hi2);
        mglSwitchDisplay();
    }
    ErrCheck("sizes", GL_NO_ERROR);
}

/* unit 0 the first image, unit 1 the second one times it */
static void TwoUnits(int r0, int r1)
{
    glActiveTextureARB(GL_TEXTURE1_ARB);
    glBindTexture(GL_TEXTURE_2D, tex_q2);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Replace(r1);
    glActiveTextureARB(GL_TEXTURE0_ARB);
    Replace(r0);
}

static void TwoPoint(GLfloat x, GLfloat y)
{
    glPointSize(32.0f);
    glBegin(GL_POINTS);
    glMultiTexCoord2fARB(GL_TEXTURE0_ARB, 0.75f, 0.75f);    /* white */
    glMultiTexCoord2fARB(GL_TEXTURE1_ARB, 0.25f, 0.25f);    /* yellow */
    glVertex3f(x, y, 0.0f);
    glEnd();
}

static void CaseC(void)
{
    Scene("c  two units: r g / b w times y c / m g, one replaced");
    Home();
    Sprites(1);
    TwoUnits(1, 0);
    TwoPoint(100.0f, 100.0f);
    TwoUnits(0, 1);
    TwoPoint(200.0f, 100.0f);
    TwoUnits(1, 1);
    TwoPoint(300.0f, 100.0f);
    TwoUnits(0, 0);
    TwoPoint(400.0f, 100.0f);
    ErrCheck("the draws", GL_NO_ERROR);
    glFinish();
    (void) Square("unit 0 replaced, unit 1 yellow all over", 84, 84, 32, "rg.y");
    (void) Square("unit 1 replaced, unit 0 white all over", 184, 84, 32, "ycmg");
    (void) Square("both replaced", 284, 84, 32, "rgbg");
    (void) Square("none replaced", 384, 84, 32, "yyyy");
    mglSwitchDisplay();
}

static void CaseD(void)
{
    int i;

    Scene("d  sprites off: plain points, switched inside a frame");
    Home();
    Dot(100.0f, 100.0f, 2.0f);
    Dot(200.5f, 100.5f, 9.0f);
    Dot(300.0f, 100.0f, 32.0f);
    Replace(1);                             /* and stays on */
    for (i = 0; i < 4; i++)
    {
        Sprites(!(i & 1));
        Dot(100.0f + 100.0f * (GLfloat) i, 200.0f, 32.0f);
    }
    Sprites(0);
    ErrCheck("the draws", GL_NO_ERROR);
    glFinish();
    (void) Square("size 2, untouched state", 99, 99, 2, "wwww");
    (void) Square("size 9", 196, 96, 9, "wwww");
    (void) Square("size 32", 284, 84, 32, "wwww");
    (void) Square("on: a sprite", 84, 184, 32, "rgbw");
    (void) Square("off, still replaced: a plain point", 184, 184, 32, "wwww");
    (void) Square("on again", 284, 184, 32, "rgbw");
    (void) Square("off again", 384, 184, 32, "wwww");
    mglSwitchDisplay();
}

/* 4, 8, 16 and 32 pixels in alpha; local[0].x = 255 */
static void Four(GLfloat y)
{
    int i;

    glPointSize(10.0f);
    glBegin(GL_POINTS);
    glTexCoord2f(0.75f, 0.75f);
    for (i = 0; i < 4; i++)
    {
        glColor4ub(255, 255, 255, (GLubyte) (4 << i));
        glVertex3f(100.0f + 60.0f * (GLfloat) i, y, 0.0f);
    }
    glEnd();
}

static void FourIs(const char *what, int y, int fixed, const char *q)
{
    static char line[72];
    int i, k, n;

    for (i = 0; i < 4; i++)
    {
        n = fixed ? fixed : 4 << i;
        for (k = 0; what[k] != 0 && k < 48; k++)
            line[k] = what[k];
        line[k++] = ',';
        line[k++] = ' ';
        line[k++] = (char) (n >= 10 ? '0' + n / 10 : ' ');
        line[k++] = (char) ('0' + n % 10);
        line[k] = 0;
        (void) Square(line, 100 + 60 * i - n / 2, y - n / 2, n, q);
    }
}

static void CaseE(void)
{
    static const GLfloat k[4] = { 255.0f, 0.0f, 0.0f, 0.0f };

    Scene("e  sizes from the vertex program");
    if (R200ShadersBase == NULL)
    {
        Check("r200shaders.library", 0);
        return;
    }
    Home();
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog);
    r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 0, k);
    r2sEnable(GL_VERTEX_PROGRAM_ARB);
    Four(40.0f);                            /* the program, without the enable */
    glEnable(GL_VERTEX_PROGRAM_POINT_SIZE_ARB);
    Four(100.0f);
    Sprites(1);
    Replace(1);
    Four(160.0f);
    r2sDisable(GL_VERTEX_PROGRAM_ARB);
    Four(220.0f);                           /* the enable, without the program */
    r2sEnable(GL_VERTEX_PROGRAM_ARB);
    Four(280.0f);
    glDisable(GL_VERTEX_PROGRAM_POINT_SIZE_ARB);
    Four(340.0f);
    r2sDisable(GL_VERTEX_PROGRAM_ARB);
    Sprites(0);
    Four(400.0f);
    ErrCheck("the draws", GL_NO_ERROR);
    glFinish();
    FourIs("enable off: glPointSize", 40, 10, "wwww");
    FourIs("the program's sizes", 100, 0, "wwww");
    FourIs("the program's sizes, textured", 160, 0, "rgbw");
    FourIs("no program: glPointSize", 220, 10, "rgbw");
    FourIs("the program again", 280, 0, "rgbw");
    FourIs("the enable off again", 340, 10, "rgbw");
    FourIs("all off", 400, 10, "wwww");
    mglSwitchDisplay();
}

static void CaseF(void)
{
    GLubyte c[4], e[4];
    const GLubyte *p;
    int i, k, lo, hi, d, worst;

    Scene("f  a soft round texture, blended");
    Home();
    glClearColor(0.0f, 0.0f, 0.5f, 0.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindTexture(GL_TEXTURE_2D, tex_soft);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    Sprites(1);
    Replace(1);
    Dot(200.0f, 200.0f, 64.0f);
    ErrCheck("the draw", GL_NO_ERROR);
    glFinish();
    Grab(160, 160, 80, 80);
    for (i = 0; i < 4; i++)
    {
        c[i] = At(200, 200)[i];
        e[i] = At(169, 169)[i];
    }
    Printf("  centre %ld %ld %ld, corner %ld %ld %ld\n", (LONG) c[0], (LONG) c[1], (LONG) c[2], (LONG) e[0],
           (LONG) e[1], (LONG) e[2]);
    Check("the centre is white", c[0] > 235 && c[1] > 235 && c[2] > 235);
    Check("the corner is the background", e[0] < 12 && e[1] < 12 && e[2] > 115 && e[2] < 140);
    /* the same on all four sides */
    worst = 0;
    for (k = 0; k < 32; k++)
    {
        lo = 255;
        hi = 0;
        for (i = 0; i < 4; i++)
        {
            p = At(i == 0 ? 168 + k : i == 1 ? 231 - k : 200, i == 2 ? 168 + k : i == 3 ? 231 - k : 200);
            if (p[0] < lo) lo = p[0];
            if (p[0] > hi) hi = p[0];
        }
        d = hi - lo;
        if (d > worst)
            worst = d;
    }
    Printf("  left, right, bottom, top differ by %ld at most\n", (LONG) worst);
    Check("round: the same from all four sides", worst <= 24);
    mglSwitchDisplay();
    /* many of them over each other: the blender busy, RE_CNTL switched */
    Home();
    glBindTexture(GL_TEXTURE_2D, tex_soft);
    glEnable(GL_BLEND);
    Sprites(1);
    Replace(1);
    for (i = 0; i < 400; i++)
    {
        glColor4ub((GLubyte) (i * 7), (GLubyte) (i * 3), 255, 255);
        Dot((GLfloat) (40 + (i * 37) % 560), (GLfloat) (80 + (i * 61) % 360), (GLfloat) (8 + i % 57));
    }
    glDisable(GL_BLEND);
    glColor4ub(255, 255, 255, 255);
    glBindTexture(GL_TEXTURE_2D, tex_q1);
    Dot(300.0f, 20.0f, 16.0f);
    glFinish();
    ErrCheck("400 blended draws", GL_NO_ERROR);
    (void) Square("400 blended draws of one sprite each, then an opaque one", 292, 12, 16, "rgbw");
    mglSwitchDisplay();
}

/* a slanted triangle: its texture right only with the perspective on */
static void Slant(int n)
{
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustum(-1.0, 1.0, -0.75, 0.75, 1.0, 20.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(0.02f * (GLfloat) n, 0.0f, 0.0f);
    glBegin(GL_TRIANGLES);
    glTexCoord2f(0.0f, 0.0f); glVertex3f(-2.0f, -1.8f, -3.0f);
    glTexCoord2f(1.0f, 0.0f); glVertex3f(6.0f, -5.4f, -8.0f);
    glTexCoord2f(0.0f, 1.0f); glVertex3f(0.0f, -1.0f, -5.0f);
    glEnd();
    Pixels();
}

static void CaseG(void)
{
    static GLubyte ref[GRAB * 60 * 4];
    int blend, i, bad, k;

    Scene("g  sprites, plain points and triangles in one frame");
    /* the triangle by itself, judged on its own (the picture to compare with
     * could be wrong the same way): at (378, 48) s is 0.36 with perspective,
     * 0.6 without: the red quarter, not the green one */
    Home();
    Sprites(1);
    Replace(1);
    Dot(60.0f, 460.0f, 16.0f);
    Slant(0);
    glFinish();
    Grab(370, 40, 16, 16);
    Check("a triangle behind a sprite keeps its perspective", Letter(378, 48) == 'r');
    if (Letter(378, 48) != 'r')
        Printf("      '%lc' at (378, 48), want 'r'\n", (LONG) Letter(378, 48));
    mglSwitchDisplay();
    Home();
    for (i = 0; i < 50; i++)
        Slant(i % 5);
    glFinish();
    Grab(150, 60, GRAB, 60);
    for (i = 0; i < GRAB * 60 * 4; i++)
        ref[i] = grab[i];
    mglSwitchDisplay();
    for (blend = 0; blend < 2; blend++)
    {
        Home();
        Replace(1);
        if (blend)
        {
            glEnable(GL_BLEND);             /* opaque texels: the same picture */
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }
        for (i = 0; i < 50; i++)
        {
            Sprites(1);
            Dot(60.0f + 50.0f * (GLfloat) (i % 10), 460.0f - 40.0f * (GLfloat) (i / 10), 16.0f);
            Slant(i % 5);
            Sprites(0);
            Dot(85.0f + 50.0f * (GLfloat) (i % 10), 460.0f - 40.0f * (GLfloat) (i / 10), 16.0f);
        }
        ErrCheck("the draws", GL_NO_ERROR);
        glFinish();
        Grab(150, 60, GRAB, 60);
        for (i = bad = 0; i < GRAB * 60; i++)
            for (k = 0; k < 3; k++)
                if (ref[i * 4 + k] > grab[i * 4 + k] + 12 || grab[i * 4 + k] > ref[i * 4 + k] + 12)
                {
                    bad++;
                    break;
                }
        Check(blend ? "blended: the triangles as without sprites" : "the triangles as without sprites", bad == 0);
        if (bad)
            Printf("      %ld pixels differ\n", (LONG) bad);
        (void) Square("the first sprite", 52, 452, 16, "rgbw");
        (void) Square("the last sprite", 502, 292, 16, "rgbw");
        (void) Square("the last plain point", 527, 292, 16, "wwww");
        mglSwitchDisplay();
    }
}

static const GLfloat arr_pos[4][2] = { { 100, 60 }, { 200, 60 }, { 300, 60 }, { 400, 60 } };
static const GLfloat arr_st[4][2] = { { 0.75f, 0.75f }, { 0.25f, 0.25f }, { 0.75f, 0.25f }, { 0.25f, 0.75f } };

static void CaseN(void)
{
    static const GLushort idx[2] = { 3, 0 };
    GLuint list;
    int i;

    Scene("n  no coordinates, arrays, buffer objects, a display list");
    Home();
    Sprites(1);
    Replace(1);
    glPointSize(32.0f);
    glBegin(GL_POINTS);
    glVertex3f(100.0f, 440.0f, 0.0f);
    glEnd();
    glEnableClientState(GL_VERTEX_ARRAY);
    glVertexPointer(2, GL_FLOAT, 0, arr_pos);
    glDrawArrays(GL_POINTS, 1, 2);          /* no coordinate array */
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glTexCoordPointer(2, GL_FLOAT, 0, arr_st);
    glDrawElements(GL_POINTS, 2, GL_UNSIGNED_SHORT, idx);
    Sprites(0);
    glTranslatef(0.0f, 60.0f, 0.0f);
    glDrawArrays(GL_POINTS, 0, 4);          /* the array's again */
    glLoadIdentity();
    ErrCheck("arrays", GL_NO_ERROR);
#ifdef GL_ARRAY_BUFFER
    if (MiniGLBase->lib_Version >= 31)
    {
        GLuint b[3];

        glGenBuffers(3, b);
        glBindBuffer(GL_ARRAY_BUFFER, b[0]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(arr_pos), arr_pos, GL_STATIC_DRAW);
        glVertexPointer(2, GL_FLOAT, 0, NULL);
        glBindBuffer(GL_ARRAY_BUFFER, b[1]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(arr_st), arr_st, GL_STATIC_DRAW);
        glTexCoordPointer(2, GL_FLOAT, 0, NULL);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[2]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx), idx, GL_STATIC_DRAW);
        Sprites(1);
        glTranslatef(0.0f, 120.0f, 0.0f);
        glDrawArrays(GL_POINTS, 1, 2);
        glDrawElements(GL_POINTS, 2, GL_UNSIGNED_SHORT, NULL);
        glLoadIdentity();
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
        glDeleteBuffers(3, b);
        ErrCheck("buffer objects", GL_NO_ERROR);
    }
#endif
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    /* a list that switches sprites itself, called with them off */
    Sprites(0);
    Replace(0);
    list = glGenLists(1);
    glNewList(list, GL_COMPILE);
    glEnable(GL_POINT_SPRITE_ARB);
    glTexEnvi(GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, GL_TRUE);
    Dot(100.0f, 260.0f, 32.0f);
    glDisable(GL_POINT_SPRITE_ARB);
    Dot(200.0f, 260.0f, 32.0f);
    glEndList();
    Check("a list being made changes nothing", !glIsEnabled(GL_POINT_SPRITE_ARB));
    glCallList(list);
    glDeleteLists(list, 1);
    /* and one made of the point alone, called with them on */
    list = glGenLists(1);
    glNewList(list, GL_COMPILE);
    Dot(300.0f, 260.0f, 32.0f);
    glEndList();
    Sprites(1);
    glCallList(list);
    glDeleteLists(list, 1);
    ErrCheck("lists", GL_NO_ERROR);
    glFinish();
    (void) Square("no glTexCoord at all", 84, 424, 32, "rgbw");
    for (i = 0; i < 4; i++)
        (void) Square((i == 1 || i == 2) ? "glDrawArrays, no coordinate array" : "glDrawElements, the array overridden",
                      84 + 100 * i, 44, 32, "rgbw");
    (void) Square("off: the array's coordinates (white)", 84, 104, 32, "wwww");
    (void) Square("off: the array's coordinates (red)", 184, 104, 32, "rrrr");
    (void) Square("off: the array's coordinates (green)", 284, 104, 32, "gggg");
    (void) Square("off: the array's coordinates (blue)", 384, 104, 32, "bbbb");
#ifdef GL_ARRAY_BUFFER
    if (MiniGLBase->lib_Version >= 31)
        for (i = 0; i < 4; i++)
            (void) Square((i == 1 || i == 2) ? "glDrawArrays from a buffer object" : "glDrawElements from buffer objects",
                          84 + 100 * i, 164, 32, "rgbw");
#endif
    (void) Square("a list that switches sprites on", 84, 244, 32, "rgbw");
    (void) Square("... and off again", 184, 244, 32, "wwww");
    (void) Square("a list called with sprites on", 284, 244, 32, "rgbw");
    mglSwitchDisplay();
}

static void CaseW(void)
{
    GLfloat m[16];
    int i;

    Scene("w  a projection with w 0.25 and 5");
    Home();
    Sprites(1);
    Replace(1);
    for (i = 0; i < 16; i++)
        m[i] = 0.0f;
    glMatrixMode(GL_PROJECTION);
    m[0] = 2.0f / (GLfloat) W * 5.0f;
    m[5] = 2.0f / (GLfloat) H * 5.0f;
    m[10] = -5.0f;
    m[12] = m[13] = -5.0f;
    m[15] = 5.0f;
    glLoadMatrixf(m);
    Dot(100.0f, 100.0f, 32.0f);
    for (i = 0; i < 16; i++)
        m[i] *= 0.05f;
    glLoadMatrixf(m);
    Dot(200.0f, 100.0f, 32.0f);
    glMatrixMode(GL_MODELVIEW);
    ErrCheck("the draws", GL_NO_ERROR);
    glFinish();
    (void) Square("w = 5: the image once", 84, 84, 32, "rgbw");
    (void) Square("w = 0.25", 184, 84, 32, "rgbw");
    mglSwitchDisplay();
}

/* --- the picture to look at ----------------------------------------------------- */

static void Picture(LONG seconds)
{
    static const GLfloat k[4] = { 255.0f, 0.0f, 0.0f, 0.0f };
    int f, i;

    Scene("the picture: above r g / b w sprites of 8 to 64 pixels and plain points beside them;");
    PutStr("  middle: 4 8 16 32 pixels from the vertex program, then two units; below: soft blended ones\n");
    Flush(Output());
    for (f = 0; f < 3; f++)                 /* every buffer of the screen */
    {
        Home();
        Replace(1);
        for (i = 0; i < 4; i++)
        {
            Sprites(1);
            Dot(60.0f + 150.0f * (GLfloat) i, 420.0f, (GLfloat) (8 << i));
            Sprites(0);
            Dot(130.0f + 150.0f * (GLfloat) i, 420.0f, (GLfloat) (8 << i));
        }
        Sprites(1);
        if (R200ShadersBase != NULL)
        {
            r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog);
            r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 0, k);
            r2sEnable(GL_VERTEX_PROGRAM_ARB);
            glEnable(GL_VERTEX_PROGRAM_POINT_SIZE_ARB);
            Four(300.0f);
            glDisable(GL_VERTEX_PROGRAM_POINT_SIZE_ARB);
            r2sDisable(GL_VERTEX_PROGRAM_ARB);
        }
        glColor4ub(255, 255, 255, 255);
        TwoUnits(1, 0);
        TwoPoint(400.0f, 300.0f);
        TwoUnits(0, 1);
        TwoPoint(460.0f, 300.0f);
        TwoUnits(1, 1);
        TwoPoint(520.0f, 300.0f);
        glActiveTextureARB(GL_TEXTURE1_ARB);
        glDisable(GL_TEXTURE_2D);
        glActiveTextureARB(GL_TEXTURE0_ARB);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        glBindTexture(GL_TEXTURE_2D, tex_soft);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE);
        for (i = 0; i < 60; i++)
        {
            glColor4ub((GLubyte) (100 + (i * 53) % 156), (GLubyte) (60 + (i * 31) % 120), (GLubyte) (i * 4), 255);
            Dot((GLfloat) (50 + (i * 97) % 540), (GLfloat) (60 + (i * 41) % 130), (GLfloat) (16 + (i * 7) % 64));
        }
        glFinish();
        mglSwitchDisplay();
    }
    Printf("  %ld seconds\n", seconds);
    Flush(Output());
    Delay(seconds * 50);
}

/* --- the clock ------------------------------------------------------------------- */

static ULONG Now(void)
{
    struct EClockVal ev;

    ReadEClock(&ev);
    return ev.ev_lo;
}

#define N_SPR 500
struct BV { GLfloat x, y, s, t; };

/* draws: loops of the arrays as they are set; microseconds a draw */
static ULONG Loop(GLenum mode, GLsizei n, LONG loops)
{
    ULONG t0, t1;
    LONG i;

    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(mode, 0, n);               /* the upload is not the draw */
    glFinish();
    t0 = Now();
    for (i = 0; i < loops; i++)
        glDrawArrays(mode, 0, n);
    glFinish();
    t1 = Now();
    mglSwitchDisplay();
    return (ULONG) ((double) (t1 - t0) * 1000000.0 / (double) clk_Freq / (double) loops + 0.5);
}

static void Ms(const char *what, ULONG us)
{
    Printf("  %-50s %3ld.%03ld ms a draw\n", (LONG) what, (LONG) (us / 1000), (LONG) (us % 1000));
    Flush(Output());
}

/* the same inside glLockArraysEXT: around every draw (vertices that change
 * each time), or once around them all (vertices that stay) */
static ULONG LoopLocked(GLenum mode, LONG n, LONG loops, int each)
{
    ULONG t0, t1;
    LONG i;

    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();
    t0 = Now();
    if (!each)
        glLockArraysEXT(0, n);
    for (i = 0; i < loops; i++)
    {
        if (each)
            glLockArraysEXT(0, n);
        glDrawArrays(mode, 0, n);
        if (each)
            glUnlockArraysEXT();
    }
    if (!each)
        glUnlockArraysEXT();
    glFinish();
    t1 = Now();
    mglSwitchDisplay();
    return (ULONG) ((double) (t1 - t0) * 1000000.0 / (double) clk_Freq / (double) loops + 0.5);
}

static void Bench(LONG loops)
{
    static struct BV pt[N_SPR];
    static struct BV qd[N_SPR * 4];
    static const GLfloat cx[4] = { -4.0f, 4.0f, 4.0f, -4.0f };
    static const GLfloat cy[4] = { -4.0f, -4.0f, 4.0f, 4.0f };
    GLuint b[2];
    int i, k, blend, vbo;
    ULONG t0, t1;

    Printf("bench: %ld squares of 8 pixels, %ld draws each\n", (LONG) N_SPR, loops);
    Flush(Output());
    for (i = 0; i < N_SPR; i++)
    {
        pt[i].x = (GLfloat) (20 + (i % 40) * 15);
        pt[i].y = (GLfloat) (20 + (i / 40) * 15);
        pt[i].s = pt[i].t = 0.75f;
        for (k = 0; k < 4; k++)
        {
            qd[i * 4 + k].x = pt[i].x + cx[k];
            qd[i * 4 + k].y = pt[i].y + cy[k];
            qd[i * 4 + k].s = cx[k] > 0.0f ? 1.0f : 0.0f;
            qd[i * 4 + k].t = cy[k] > 0.0f ? 0.0f : 1.0f;
        }
    }
    b[0] = b[1] = 0;
    vbo = 0;
#ifdef GL_ARRAY_BUFFER
    if (MiniGLBase->lib_Version >= 31)
    {
        glGenBuffers(2, b);
        glBindBuffer(GL_ARRAY_BUFFER, b[0]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(pt), pt, GL_STATIC_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, b[1]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(qd), qd, GL_STATIC_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        vbo = 1;
    }
#endif
    Printf("  the vertices in %s\n", (LONG) (vbo ? "a buffer object each" : "the program's memory"));
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    for (blend = 0; blend < 2; blend++)
    {
        Home();
        glPointSize(8.0f);
        if (blend)
        {
            glBindTexture(GL_TEXTURE_2D, tex_soft);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        }
#ifdef GL_ARRAY_BUFFER
        if (vbo)
            glBindBuffer(GL_ARRAY_BUFFER, b[0]);
#endif
        glVertexPointer(2, GL_FLOAT, sizeof(struct BV), vbo ? NULL : (const GLvoid *) &pt[0].x);
        glTexCoordPointer(2, GL_FLOAT, sizeof(struct BV), vbo ? (const GLvoid *) 8 : (const GLvoid *) &pt[0].s);
        Ms(blend ? "plain points, blended" : "plain points", Loop(GL_POINTS, N_SPR, loops));
        Replace(1);
        Sprites(1);
        Ms(blend ? "sprites, blended" : "sprites", Loop(GL_POINTS, N_SPR, loops));
        if (!blend)
        {
            Ms("sprites, arrays locked for each draw", LoopLocked(GL_POINTS, N_SPR, loops, 1));
            Ms("sprites, arrays locked once", LoopLocked(GL_POINTS, N_SPR, loops, 0));
        }
        Sprites(0);
#ifdef GL_ARRAY_BUFFER
        if (vbo)
            glBindBuffer(GL_ARRAY_BUFFER, b[1]);
#endif
        glVertexPointer(2, GL_FLOAT, sizeof(struct BV), vbo ? NULL : (const GLvoid *) &qd[0].x);
        glTexCoordPointer(2, GL_FLOAT, sizeof(struct BV), vbo ? (const GLvoid *) 8 : (const GLvoid *) &qd[0].s);
        Ms(blend ? "quads, blended" : "quads", Loop(GL_QUADS, N_SPR * 4, loops));
        if (!blend)
        {
            Ms("quads, arrays locked for each draw", LoopLocked(GL_QUADS, N_SPR * 4, loops, 1));
            Ms("quads, arrays locked once", LoopLocked(GL_QUADS, N_SPR * 4, loops, 0));
        }
        ErrCheck("bench", GL_NO_ERROR);
    }
#ifdef GL_ARRAY_BUFFER
    if (vbo)
    {
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glDeleteBuffers(2, b);
    }
#endif
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    /* what a program that resets everything pays, 300 times */
    Home();
    t0 = Now();
    for (i = 0; i < 300; i++)
    {
        for (k = 5; k >= 0; k--)
        {
            glActiveTextureARB(GL_TEXTURE0_ARB + k);
            glTexEnvi(GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, GL_FALSE);
        }
        glDisable(GL_POINT_SPRITE_ARB);
    }
    t1 = Now();
    Printf("  300 redundant resets (6 units and the enable): %ld us\n",
           (LONG) ((double) (t1 - t0) * 1000000.0 / (double) clk_Freq + 0.5));
    ErrCheck("resets", GL_NO_ERROR);
}

/* --- main ------------------------------------------------------------------------- */

static void Var(const char *name)
{
    static char v[40];

    if (GetVar((STRPTR) name, (STRPTR) v, sizeof(v), 0) > 0)
        Printf(" %s=%s", (LONG) name, (LONG) v);
}

static int Wanted(const char *which, char c)
{
    if (which == NULL)
        return 1;
    for (; *which != 0; which++)
        if (*which == c || *which == c - 'a' + 'A')
            return 1;
    return 0;
}

static LONG Hex(const char *s)
{
    LONG v;

    v = 0;
    if (*s == '$')
        s++;
    else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    for (; *s != 0; s++)
        if (*s >= '0' && *s <= '9')
            v = v * 16 + (*s - '0');
        else if (*s >= 'a' && *s <= 'f')
            v = v * 16 + (*s - 'a' + 10);
        else if (*s >= 'A' && *s <= 'F')
            v = v * 16 + (*s - 'A' + 10);
        else
            break;
    return v;
}

int main(void)
{
    static const struct { char c; void (*fn)(void); } scene[] = {
        { 'q', CaseQ }, { 'a', CaseA }, { 'b', CaseB }, { 'c', CaseC }, { 'd', CaseD }, { 'e', CaseE },
        { 'f', CaseF }, { 'g', CaseG }, { 'n', CaseN }, { 'w', CaseW }
    };
    LONG args[A_COUNT];
    struct RDArgs *rda;
    struct MsgPort *port;
    struct timerequest *req;
    struct EClockVal ev;
    GLint w, h;
    LONG depth, loops, seconds;
    int i, rc, lib, ctx, dev, stopped;

    rc = 20;
    lib = ctx = dev = stopped = 0;
    port = NULL;
    req = NULL;
    for (i = 0; i < A_COUNT; i++)
        args[i] = 0;
    rda = ReadArgs((STRPTR) TEMPLATE, args, NULL);
    if (rda == NULL)
    {
        PrintFault(IoErr(), (STRPTR) "GLSprite");
        return 20;
    }
    depth = args[A_DEPTH] ? *(LONG *) args[A_DEPTH] : 32;
    loops = (args[A_LOOPS] && *(LONG *) args[A_LOOPS] > 0) ? *(LONG *) args[A_LOOPS] : 200;
    seconds = (args[A_SECONDS] && *(LONG *) args[A_SECONDS] > 0) ? *(LONG *) args[A_SECONDS] : 10;
    grab = (GLubyte *) AllocVec(GRAB * GRAB * 4, MEMF_ANY);
    port = CreateMsgPort();
    if (port != NULL)
        req = (struct timerequest *) CreateIORequest(port, sizeof(*req));
    if (grab == NULL || req == NULL
        || OpenDevice((STRPTR) TIMERNAME, UNIT_MICROHZ, (struct IORequest *) req, 0) != 0)
    {
        PutStr("GLSprite: no memory or no timer.device\n");
        goto out;
    }
    dev = 1;
    TimerBase = req->tr_node.io_Device;
    clk_Freq = ReadEClock(&ev);
    Printf("%s\n", (LONG) (ver + 6));
    if (!MiniGLOpen())
    {
        PutStr("GLSprite: no minigl.library\n");
        goto out;
    }
    lib = 1;
    mglChoosePixelDepth(depth);
    w = W;
    h = H;
    if (args[A_ID] != 0)
        ctx = mglCreateContextFromID(Hex((const char *) args[A_ID]), &w, &h) != NULL;
    else
        ctx = mglCreateContext(0, 0, W, H) != NULL;
    if (!ctx)
    {
        PutStr("GLSprite: no context\n");
        goto out;
    }
    mglEnableSync(GL_FALSE);
    /* the mode line: what this run is a run of */
    Printf("%s%s\n%ld bit asked,", (LONG) MiniGLBase->lib_IdString, (LONG) glGetString(GL_RENDERER), depth);
    Var("RadeonGLSupersample");
    Var("RadeonGLCheck");
    Var("RadeonGLNoMemory");
    Var("RadeonGLSpriteMult");
    Var("RadeonGLSpritePersp");
    Var("RadeonGLSpriteNoWait");
    PutStr("\n");
    R200ShadersBase = OpenLibrary((STRPTR) R200SHADERS_NAME, R200SHADERS_VERSION);
    if (R200ShadersBase == NULL)
        PutStr("GLSprite: no r200shaders.library (or not this RadeonGL's): no sizes from a program\n");
    else
    {
        Printf("%s", (LONG) R200ShadersBase->lib_IdString);
        r2sGenProgramsARB(1, &prog);
        r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog);
        r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, (LONG) sizeof(vp_sprite), vp_sprite);
        ErrCheck("sprite.vp loads", GL_NO_ERROR);
    }
    Flush(Output());
    glGenTextures(1, &tex_q1);
    glGenTextures(1, &tex_q2);
    glGenTextures(1, &tex_soft);
    Quarters(tex_q1, 0);
    Quarters(tex_q2, 1);
    Soft(tex_soft);
    ErrCheck("setup", GL_NO_ERROR);

    for (i = 0; i < (int) (sizeof(scene) / sizeof(scene[0])) && !stopped; i++)
        if (Wanted((const char *) args[A_SCENE], scene[i].c))
        {
            scene[i].fn();
            stopped = (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C) != 0;
        }
    if (!stopped && args[A_BENCH])
        Bench(loops);
    if (!stopped && args[A_SHOT])
        Picture(seconds);
    Home();
    rc = stopped ? 5 : fails ? 10 : 0;
    if (!pixels_seen)
        PutStr("GLSprite: no pixels read back at all (the null card?)\n");
    Printf("GLSprite: %ld checks passed, %ld failed: %s\n", (LONG) passes, (LONG) fails,
           (LONG) (stopped ? "STOPPED" : fails ? "FAIL" : "PASS"));

out:
    if (R200ShadersBase != NULL)
    {
        r2sDeleteProgramsARB(1, &prog);
        CloseLibrary(R200ShadersBase);
    }
    if (ctx)
    {
        glDeleteTextures(1, &tex_q1);
        glDeleteTextures(1, &tex_q2);
        glDeleteTextures(1, &tex_soft);
        mglDeleteContext();
    }
    if (lib)
        MiniGLClose();
    if (dev)
        CloseDevice((struct IORequest *) req);
    if (req != NULL)
        DeleteIORequest((struct IORequest *) req);
    if (port != NULL)
        DeleteMsgPort(port);
    if (grab != NULL)
        FreeVec(grab);
    FreeArgs(rda);
    return rc;
}
