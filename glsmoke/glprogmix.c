/*
 * glprogmix.c -- GLProgMix: what a vertex program and a fragment shader do to
 * the fixed function's drawing between theirs, on the card, and what a
 * glDisable of a cube map costs. Four bugs of 0.76, mended on 2026-12-27; the
 * host's tests are test_fbolist (swap, texr, pxprog) and test_vplarge
 * (fogrow).
 *
 *   GLProgMix [SCENES=letters]          (without: all of them, in this order)
 *
 *   t  100000 glTexCoord2f + glVertex2f in triangles, before and after a
 *      glDisable(GL_TEXTURE_CUBE_MAP) with none ever enabled: microseconds a
 *      pair, no verdict. 0.76: about 0.6 more afterwards
 *   r  GL_FOG on all the time: a fixed-function quad, one of a program with 96
 *      parameters, the first again. 0.76: the second one's fog has its
 *      coefficients from the program's row 93. The same with 192 parameters,
 *      where the library takes them
 *   p  glDrawPixels and glBitmap right behind a draw of a 64-instruction
 *      program and of a fragment shader, 500 times each, 100 of both, the
 *      matrix changed before every step; the program draws on behind them.
 *      0.76: the pixels go through program and shader, and the rectangle's
 *      matrices over the program's code
 *   g  1500 frames of the program's quads, the matrix changed behind the last
 *      one, by mglSwitchDisplay (the control) and by glutSwapBuffers. 0.76:
 *      the latter turns the program off without the TCL's flush, which can
 *      stop the card
 *
 * It draws in a window of GLUT's, 640 x 480 on the Workbench, so that both
 * ways to end a frame show the same context. The pictures are judged by
 * pixels read back, a line with PASS or FAIL each. A scene's name is printed
 * before it draws: if the card stops, the last line names what stopped it. A
 * step or a frame of 0.4 seconds or more is counted as one the card stopped in
 * (the library waits 0.5 and starts it again; its log says so); a scene ends
 * at the third. The program ends itself after 90 seconds.
 *
 * rc 0 PASS, 5 stopped (Ctrl-C, the time), 10 FAIL, 20 no setup. GCC only: it
 * links the MiniGL SDK's import library.
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <devices/timer.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/timer.h>
#include <proto/minigl.h>
#include <proto/r200shaders.h>
#include <r200shaders.h>
#include "vp_long.h"                /* build/glsmoke: tools/vpcompile.py --c-array */
#include "vp_rows96.h"
#include "vp_rows192.h"             /* ... --large */

static const char ver[] = "$VER: GLProgMix 0.1 (27.12.2026)";

#ifndef GL_TEXTURE_CUBE_MAP
#define GL_TEXTURE_CUBE_MAP 0x8513
#endif

#define W 640
#define H 480
#define COLS 20                     /* cells of 32 x 48 pixels, 24 x 36 of them drawn */
#define LINES 10
#define CELLS (COLS * LINES)
#define PW 24
#define PH 36
#define NEAR 12                     /* a 16 bit screen's steps */
#define SLOW 400                    /* ms: the card stopped in this frame */

struct Library *R200ShadersBase = NULL;
struct Device *TimerBase = NULL;

static int fails, passes, stopped, slow;
static struct DateStamp begun;
static ULONG freq;                  /* the E clock's */
static GLuint longvp, shader;

/* --- the verdicts --------------------------------------------------------------- */

static void Check(const char *what, int ok)
{
    Printf("  %-62s %s\n", (LONG) what, (LONG) (ok ? "PASS" : "FAIL"));
    Flush(Output());
    if (ok)
        passes++;
    else
        fails++;
}

static int NoError(void)
{
    GLenum e;

    e = glGetError();
    if (e != GL_NO_ERROR)
        Printf("  GL error 0x%04lx\n", (LONG) e);
    while (glGetError() != GL_NO_ERROR)
        ;
    return e == GL_NO_ERROR;
}

static void Scene(const char *what)
{
    Printf("%s\n", (LONG) what);
    Flush(Output());                /* on paper before the card gets it */
}

/* Ctrl-C, or 90 seconds over: the scenes end */
static int Stop(void)
{
    struct DateStamp now;
    LONG ticks;

    if (stopped)
        return 1;
    if (SetSignal(0L, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
    {
        Printf("*** Break\n");
        stopped = 1;
    }
    DateStamp(&now);
    ticks = (now.ds_Days - begun.ds_Days) * 1440L * 60L * TICKS_PER_SECOND
          + (now.ds_Minute - begun.ds_Minute) * 60L * TICKS_PER_SECOND + now.ds_Tick - begun.ds_Tick;
    if (ticks > 90L * TICKS_PER_SECOND)
    {
        Printf("*** 90 seconds over\n");
        stopped = 1;
    }
    return stopped;
}

static ULONG Clock(void)
{
    struct EClockVal ev;

    freq = ReadEClock(&ev);
    return ev.ev_lo;
}

static ULONG Millis(ULONG ticks)
{
    return ticks / (freq / 1000UL);
}

/* --- the picture ------------------------------------------------------------------ */

/* what a cell has to be at four points: low left, low right, high left, high
 * right, 0xrrggbb; the card's rows, two for a line of cells */
static ULONG want[CELLS][4];
static GLubyte line[LINES * 2][W * 4];

static void Want(int cell, ULONG ll, ULONG lr, ULONG hl, ULONG hr)
{
    want[cell][0] = ll;
    want[cell][1] = lr;
    want[cell][2] = hl;
    want[cell][3] = hr;
}

static void Clean(void)
{
    int i;

    glClear(GL_COLOR_BUFFER_BIT);
    for (i = 0; i < CELLS; i++)
        Want(i, 0, 0, 0, 0);
}

static const GLubyte *At(int cell, int point)
{
    return &line[cell / COLS * 2 + point / 2][(cell % COLS * 32 + ((point & 1) ? 23 : 9)) * 4];
}

static int Off(const GLubyte *p, ULONG c)
{
    int i, v;

    for (i = 0; i < 3; i++)
    {
        v = (int) ((c >> (16 - 8 * i)) & 255UL);
        if (p[i] > v + NEAR || p[i] < v - NEAR)
            return 1;
    }
    return 0;
}

/* the whole picture, read back; says the first cells that are wrong */
static int Wrong(int say)
{
    const GLubyte *p;
    int i, k, bad;

    for (i = 0; i < LINES; i++)
    {
        glReadPixels(0, i * 48 + 15, W, 1, GL_RGBA, GL_UNSIGNED_BYTE, line[2 * i]);
        glReadPixels(0, i * 48 + 33, W, 1, GL_RGBA, GL_UNSIGNED_BYTE, line[2 * i + 1]);
    }
    bad = 0;
    for (i = 0; i < CELLS; i++)
        for (k = 0; k < 4; k++)
        {
            p = At(i, k);
            if (!Off(p, want[i][k]))
                continue;
            if (bad < say)
                Printf("  cell %ld, %s: %ld %ld %ld, want %ld %ld %ld\n", (LONG) i,
                       (LONG) (k == 0 ? "low left" : k == 1 ? "low right" : k == 2 ? "high left" : "high right"),
                       (LONG) p[0], (LONG) p[1], (LONG) p[2], (LONG) (want[i][k] >> 16),
                       (LONG) ((want[i][k] >> 8) & 255), (LONG) (want[i][k] & 255));
            bad++;
            break;
        }
    return bad;
}

/* the modelview for a cell: its corner is 0, 0 */
static void Place(int cell)
{
    glLoadIdentity();
    glTranslatef((GLfloat) (cell % COLS * 32 + 4), (GLfloat) (cell / COLS * 48 + 6), -5.0f);
}

/* the cell in 48 quads, so that the card is still at it when the next command
 * comes; the matrix is the cell's */
static void Grid(void)
{
    GLfloat x, y;
    int i;

    glBegin(GL_QUADS);
    for (i = 0; i < 48; i++)
    {
        x = (GLfloat) (i % 6) * 4.0f;
        y = (GLfloat) (i / 6) * 4.5f;
        glVertex3f(x, y, 0.0f);
        glVertex3f(x + 4.0f, y, 0.0f);
        glVertex3f(x + 4.0f, y + 4.5f, 0.0f);
        glVertex3f(x, y + 4.5f, 0.0f);
    }
    glEnd();
}

/* --- t: glTexCoord2f -------------------------------------------------------------- */

#define PAIRS  100000L
#define ROUNDS 5

/* the best and the worst of the rounds, in 1/1000 us a pair */
static void Pairs(const char *what)
{
    static const GLfloat xy[3][2] = { { 10.0f, 10.0f }, { 11.0f, 10.0f }, { 10.0f, 11.0f } };
    ULONG t, ns, best, worst;
    LONG n, k;
    int i, round;

    best = 0xffffffffUL;
    worst = 0;
    for (round = 0; round < ROUNDS && !Stop(); round++)
    {
        glFinish();
        t = Clock();
        for (n = PAIRS; n > 0; n -= k)
        {
            k = n > 1500 ? 1500 : n;
            glBegin(GL_TRIANGLES);
            for (i = 0; i < (int) k; i++)
            {
                glTexCoord2f(0.5f, 0.5f);
                glVertex2f(xy[i % 3][0], xy[i % 3][1]);
            }
            glEnd();
        }
        t = Clock() - t;
        ns = t * 1000UL / (freq / 10UL);        /* (over PAIRS; t is below 6 seconds) */
        if (ns < best)
            best = ns;
        if (ns > worst)
            worst = ns;
    }
    if (worst != 0)
        Printf("  %-46s %ld.%03ld us a pair (%ld.%03ld at worst)\n", (LONG) what, (LONG) (best / 1000),
               (LONG) (best % 1000), (LONG) (worst / 1000), (LONG) (worst % 1000));
    Flush(Output());
}

static void Coordinates(void)
{
    static GLubyte texel[2 * 2 * 4] = {
        255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255
    };
    GLuint tex;

    Scene("t  glTexCoord2f + glVertex2f, 100000 pairs in triangles");
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    glEnable(GL_TEXTURE_2D);
    glLoadIdentity();
    glTranslatef(0.0f, 0.0f, -5.0f);
    Pairs("before");
    glDisable(GL_TEXTURE_CUBE_MAP);
    Pairs("after glDisable(GL_TEXTURE_CUBE_MAP)");
    glDisable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, 0);
    glDeleteTextures(1, &tex);
    Check("no error", NoError());
}

/* --- the programs ----------------------------------------------------------------- */

static int Load(const void *blob, LONG size)
{
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, size, blob);
    if (glGetError() == GL_NO_ERROR)
        return 1;
    Printf("  refused: %s\n", (LONG) r2sGetProgramErrorStringARB());
    return 0;
}

#define BY_PROGRAM 1
#define BY_SHADER  2

/* long.vp adds 58/128 to red; the shader gives each colour's complement */
static void Turn(int kind, int on)
{
    if (kind & BY_PROGRAM)
    {
        if (on)
            r2sEnable(GL_VERTEX_PROGRAM_ARB);
        else
            r2sDisable(GL_VERTEX_PROGRAM_ARB);
    }
    if (kind & BY_SHADER)
    {
        if (on)
            r2sEnable(GL_FRAGMENT_SHADER_ATI);
        else
            r2sDisable(GL_FRAGMENT_SHADER_ATI);
    }
}

static void Draw(int kind, int cell, int k)
{
    ULONG r, g, b;

    r = 40;
    g = 200;
    b = 64 + (ULONG) (k & 3) * 48;
    Place(cell);
    glColor4ub((GLubyte) r, (GLubyte) g, (GLubyte) b, 255);
    Grid();
    if (kind & BY_PROGRAM)
        r += 116;                           /* 255 * 58 / 128 */
    if (kind & BY_SHADER)
    {
        r = 255 - r;
        g = 255 - g;
        b = 255 - b;
    }
    r = (r << 16) | (g << 8) | b;
    Want(cell, r, r, r, r);
}

static int Programs(void)
{
    int ok;

    r2sGenProgramsARB(1, &longvp);
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, longvp);
    ok = Load(vp_long, (LONG) sizeof(vp_long));
    shader = r2sGenFragmentShadersATI(1);
    r2sBindFragmentShaderATI(shader);
    r2sBeginFragmentShaderATI();
    r2sColorFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE, GL_PRIMARY_COLOR_ARB, GL_NONE,
                           GL_COMP_BIT_ATI);
    r2sAlphaFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
    r2sEndFragmentShaderATI();
    return NoError() && ok;
}

/* --- r: row 93 --------------------------------------------------------------------- */

static GLuint rowsvp;

static void Row(int row, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    GLfloat v[4];

    v[0] = x;
    v[1] = y;
    v[2] = z;
    v[3] = w;
    r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, (ULONG) row, v);
}

/* plain 200 40 120, half of it the fog's green */
static void Fogged(int cell)
{
    Place(cell);
    glColor4ub(200, 40, 120, 255);
    Grid();
    Want(cell, 0x64933cUL, 0x64933cUL, 0x64933cUL, 0x64933cUL);
}

/* fixed, program, fixed in a frame of its own: 0.76 mends itself at its end.
 * end is what row 93 says of the fog, as the fixed function reads it: 0 all
 * fog, 1 none. The program's vertices are the window's own; its colour is
 * 128 0 200, half the time out of row 7, else with row 93 added; no fog */
static int FogCase(int rows, GLfloat end)
{
    ULONG c;
    int k;

    Clean();
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, rowsvp);
    Row(rows - 1, 255.0f, 0.5f, 0.0f, 1.0f);
    Row(rows - 2, 2.0f / (GLfloat) W, 2.0f / (GLfloat) H, 0.0f, 1.0f);
    Row(rows - 4, -1.0f, -1.0f, 0.0f, 0.0f);
    Row(rows - 3, 0.0f, end, 0.0f, 0.0f);
    Row(93, 0.0f, end, 0.0f, 0.0f);
    Row(7, 0.5f, 0.0f, 0.784f, 0.0f);
    glEnable(GL_FOG);
    for (k = 0; k < 4; k++)
    {
        Fogged(k * 2);
        r2sEnable(GL_VERTEX_PROGRAM_ARB);
        if (k & 1)
            glColor4ub(128, 0, 200, 93);        /* its row 93: the program's again */
        else
            glColor4ub(0, 0, 0, 7);
        glBegin(GL_QUADS);
        glVertex3f((GLfloat) (k * 64 + 36), 6.0f, 0.0f);
        glVertex3f((GLfloat) (k * 64 + 60), 6.0f, 0.0f);
        glVertex3f((GLfloat) (k * 64 + 60), 42.0f, 0.0f);
        glVertex3f((GLfloat) (k * 64 + 36), 42.0f, 0.0f);
        glEnd();
        r2sDisable(GL_VERTEX_PROGRAM_ARB);
        c = (k & 1) && end != 0.0f ? 0x80ffc8UL : 0x8000c8UL;
        Want(k * 2 + 1, c, c, c, c);
    }
    Fogged(k * 2);
    glDisable(GL_FOG);
    k = Wrong(3);
    mglSwitchDisplay();
    return k == 0;
}

static void FogRow(void)
{
    LONG most;

    Scene("r  row 93 of a program under the fixed function's fog");
    r2sGenProgramsARB(1, &rowsvp);
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, rowsvp);
    if (Load(vp_rows96, (LONG) sizeof(vp_rows96)))
    {
        Check("96 parameters, a row 93 that says all fog", FogCase(96, 0.0f));
        Check("96 parameters, a row 93 that says no fog", FogCase(96, 1.0f));
    }
    else
        Check("the program with 96 parameters loads", 0);
    most = 0;
    r2sGetProgramivARB(GL_VERTEX_PROGRAM_ARB, GL_MAX_PROGRAM_NATIVE_PARAMETERS_ARB, &most);
    if (most < 192)
        Printf("  no programs with 192 parameters in this library: left out\n");
    else if (Load(vp_rows192, (LONG) sizeof(vp_rows192)))
    {
        Check("192 parameters, rows 93 and 189 that say all fog", FogCase(192, 0.0f));
        Check("192 parameters, rows 93 and 189 that say no fog", FogCase(192, 1.0f));
    }
    else
        Check("the program with 192 parameters loads", 0);
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, longvp);
    r2sDeleteProgramsARB(1, &rowsvp);
    Check("no error", NoError());
}

/* --- p: glDrawPixels and glBitmap ------------------------------------------------- */

static GLubyte image[PH][PW][4];
static GLubyte bits[PH][PW / 8];

/* low red-brown, high blue; the bits whole below, the left half above */
static void Images(void)
{
    int x, y;

    for (y = 0; y < PH; y++)
    {
        for (x = 0; x < PW; x++)
        {
            image[y][x][0] = (GLubyte) (y < PH / 2 ? 250 : 10);
            image[y][x][1] = (GLubyte) (y < PH / 2 ? 130 : 90);
            image[y][x][2] = (GLubyte) (y < PH / 2 ? 10 : 220);
            image[y][x][3] = 255;
        }
        bits[y][0] = 0xff;
        bits[y][1] = (GLubyte) (y < PH / 2 ? 0xff : 0xf0);
        bits[y][2] = (GLubyte) (y < PH / 2 ? 0xff : 0x00);
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
}

/* draw, glDrawPixels, draw, glBitmap: four cells */
static void Step(int kind, int cell, int k)
{
    Draw(kind, cell, k);
    Place(cell + 1);
    glRasterPos4f(0.0f, 0.0f, 0.0f, 1.0f);
    glDrawPixels(PW, PH, GL_RGBA, GL_UNSIGNED_BYTE, image);
    Want(cell + 1, 0xfa820aUL, 0xfa820aUL, 0x0a5adcUL, 0x0a5adcUL);
    Draw(kind, cell + 2, k + 1);
    Place(cell + 3);
    glColor4ub(240, 230, 20, 255);
    glRasterPos4f(0.0f, 0.0f, 0.0f, 1.0f);
    glBitmap(PW, PH, 0.0f, 0.0f, 0.0f, 0.0f, bits[0]);
    Want(cell + 3, 0xf0e614UL, 0xf0e614UL, 0xf0e614UL, 0);
}

/* a scene the time or Ctrl-C ended, nothing wrong up to there, has no verdict */
static void Verdict(const char *what, int ok, int done)
{
    if (ok && !done && stopped)
        Printf("  %s: stopped, right as far as it came\n", (LONG) what);
    else
        Check(what, ok && done);
}

/* the time since t: a slow step is the card's stop */
static ULONG Slow(ULONG t, const char *what, int f)
{
    t = Millis(Clock() - t);
    if (t >= SLOW)
    {
        Printf("  %s: %ld ms in frame %ld, the card stopped?\n", (LONG) what, (LONG) t, (LONG) f);
        Flush(Output());
        slow++;
    }
    return t;
}

static void Pixels(int kind, int times, const char *what)
{
    ULONG t;
    int n, i, f, k, bad, frames, was;

    was = slow;
    bad = frames = 0;
    Turn(kind, 1);
    for (n = f = 0; n < times && slow - was < 3 && !Stop(); f++)
    {
        Clean();
        for (i = 0; i < CELLS && n < times && slow - was < 3; i += 4, n++)
        {
            t = Clock();
            Step(kind, i, n);
            (void) Slow(t, what, f);
        }
        t = Clock();
        k = Wrong(frames < 2 ? 4 : 0);
        mglSwitchDisplay();
        (void) Slow(t, what, f);
        bad += k;
        frames += k != 0;
    }
    /* then the program alone */
    Clean();
    for (i = 0; i < CELLS; i++)
        Draw(kind, i, i);
    i = Wrong(4);
    mglSwitchDisplay();
    Turn(kind, 0);
    Printf("  %s: %ld times in %ld frames; %ld frames wrong, %ld cells in them\n", (LONG) what, (LONG) n, (LONG) f,
           (LONG) frames, (LONG) bad);
    Verdict(what, frames == 0 && slow == was, n == times);
    Check("  a frame without them behind it", i == 0);
    /* and the fixed function */
    Clean();
    for (i = 0; i < COLS; i++)
        Draw(0, i, i);
    Check("  the fixed function afterwards", Wrong(4) == 0 && NoError());
    mglSwitchDisplay();
}

static void AllPixels(void)
{
    Scene("p  glDrawPixels and glBitmap right behind a program's draw");
    Images();
    Pixels(BY_PROGRAM, 500, "behind the vertex program");
    if (!Stop())
        Pixels(BY_SHADER, 500, "behind the fragment shader");
    if (!Stop())
        Pixels(BY_PROGRAM | BY_SHADER, 100, "behind both");
}

/* --- g: the frame's end ----------------------------------------------------------- */

#define FRAMES 1500

static void Swaps(int glut, const char *what)
{
    ULONG t, begin, ms, longest;
    int f, k, was;

    Scene(glut ? "g  1500 frames by glutSwapBuffers" : "g  1500 frames by mglSwitchDisplay, the control");
    was = slow;
    longest = 0;
    Turn(BY_PROGRAM, 1);
    begin = Clock();
    for (f = 0; f < FRAMES && slow - was < 3 && !Stop(); f++)
    {
        t = Clock();
        glClear(GL_COLOR_BUFFER_BIT);
        for (k = 0; k < 4; k++)
            Draw(BY_PROGRAM, (f + k * 53) % CELLS, k);
        /* the next frame's matrix already, behind the last draw */
        glLoadIdentity();
        glTranslatef((GLfloat) (f & 63), 7.0f, -5.0f);
        if (glut)
            glutSwapBuffers();
        else
            mglSwitchDisplay();
        ms = Slow(t, what, f);
        if (ms > longest)
            longest = ms;
    }
    begin = Clock() - begin;
    if (f > 0)
        Printf("  %ld frames, %ld us each, the longest %ld ms\n", (LONG) f,
               (LONG) (Millis(begin) * 1000UL / (ULONG) f), (LONG) longest);
    Verdict(what, slow == was, f == FRAMES);
    Clean();
    for (k = 0; k < 40; k++)
        Draw(BY_PROGRAM, k, k);
    Check("  a frame's picture behind them", Wrong(4) == 0 && NoError());
    Turn(BY_PROGRAM, 0);
    if (glut)
        glutSwapBuffers();
    else
        mglSwitchDisplay();
}

/* --- the frame around them --------------------------------------------------------- */

static int Wanted(const char *scenes, char c)
{
    if (Stop())
        return 0;
    if (scenes == NULL)
        return 1;
    while (*scenes != '\0')
        if ((*scenes++ | 0x20) == c)
            return 1;
    return 0;
}

static void State(void)
{
    static GLfloat green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };

    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (GLdouble) W, 0.0, (GLdouble) H, 1.0, 20.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_DITHER);
    glDisable(GL_CULL_FACE);
    glDisable(GL_TEXTURE_2D);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 0.0f);
    glFogf(GL_FOG_END, 10.0f);
    glFogfv(GL_FOG_COLOR, green);
}

/* everything between the window and its end. t is first whatever was asked
 * for: nothing has touched the library's table yet */
static void Scenes(const char *scenes)
{
    State();
    if (Wanted(scenes, 't'))
        Coordinates();
    if (!Wanted(scenes, 'r') && !Wanted(scenes, 'p') && !Wanted(scenes, 'g'))
        return;
    R200ShadersBase = OpenLibrary((STRPTR) R200SHADERS_NAME, R200SHADERS_VERSION);
    if (R200ShadersBase == NULL)
    {
        Printf("  no %s of this library's\n", (LONG) R200SHADERS_NAME);
        Check("r, p and g", 0);
        return;
    }
    if (Programs())
    {
        if (Wanted(scenes, 'r'))
            FogRow();
        if (Wanted(scenes, 'p'))
            AllPixels();
        if (Wanted(scenes, 'g'))
        {
            Swaps(0, "by mglSwitchDisplay");
            if (!Stop())
                Swaps(1, "by glutSwapBuffers");
        }
        r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, 0);
        r2sDeleteProgramsARB(1, &longvp);
        r2sBindFragmentShaderATI(0);
        r2sDeleteFragmentShaderATI(shader);
    }
    else
        Check("the program and the shader load", 0);
    glFinish();
    Check("no error at the end", NoError());
    CloseLibrary(R200ShadersBase);
}

/* GLUT's window; it goes with the library's (glglut.c) */
static int Window640(void)
{
    static char name[] = "GLProgMix";
    static char *argv[2] = { name, NULL };
    int argc;

    argc = 1;
    glutInit(&argc, argv);
    glutInitDisplayMode(GLUT_RGB | GLUT_DOUBLE | GLUT_DEPTH);
    glutInitWindowSize(W, H);
    glutInitWindowPosition(20, 20);
    if (!glutCreateWindow("GLProgMix"))
    {
        Printf("GLProgMix: no window\n");
        return 0;
    }
    if (glutGet(GLUT_WINDOW_WIDTH) != W || glutGet(GLUT_WINDOW_HEIGHT) != H)
    {
        Printf("GLProgMix: the window is %ld x %ld, %ld x %ld is needed\n", (LONG) glutGet(GLUT_WINDOW_WIDTH),
               (LONG) glutGet(GLUT_WINDOW_HEIGHT), (LONG) W, (LONG) H);
        return 0;
    }
    return 1;
}

int main(void)
{
    static LONG args[1];
    struct RDArgs *rda;
    struct MsgPort *port;
    struct timerequest *req;
    int rc, setup;

    (void) ver;
    rda = ReadArgs((STRPTR) "SCENES/K", args, NULL);
    if (rda == NULL)
    {
        PrintFault(IoErr(), (STRPTR) "GLProgMix");
        return 20;
    }
    setup = 0;
    req = NULL;
    port = CreateMsgPort();
    if (port != NULL)
        req = (struct timerequest *) CreateIORequest(port, sizeof(*req));
    if (req != NULL && OpenDevice((STRPTR) TIMERNAME, UNIT_MICROHZ, (struct IORequest *) req, 0) == 0)
    {
        TimerBase = req->tr_node.io_Device;
        if (MiniGLOpen())
        {
            if (Window640())
            {
                setup = 1;
                mglEnableSync(GL_FALSE);
                Printf("GLProgMix: %s, %s\n", (LONG) glGetString(GL_RENDERER), (LONG) glGetString(GL_VERSION));
                Flush(Output());
                DateStamp(&begun);
                Scenes((const char *) args[0]);
            }
            MiniGLClose();
        }
        else
            Printf("GLProgMix: no minigl.library\n");
        CloseDevice((struct IORequest *) req);
    }
    else
        Printf("GLProgMix: no timer.device\n");
    if (req != NULL)
        DeleteIORequest((struct IORequest *) req);
    if (port != NULL)
        DeleteMsgPort(port);
    FreeArgs(rda);
    if (!setup)
        return 20;
    rc = fails ? 10 : stopped ? 5 : 0;
    Printf("GLProgMix: %ld PASS, %ld FAIL%s\n", (LONG) passes, (LONG) fails, (LONG) (stopped ? ", stopped" : ""));
    return rc;
}
