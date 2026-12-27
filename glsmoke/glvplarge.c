/*
 * glvplarge.c -- GLVPLarge: large vertex programs (128 instructions, 192
 * parameters; src/core/vplarge.c, 2026-12-27) on the card, between small
 * programs and the fixed function. The host's twin is
 * test/host/test_vplarge.c; the banks were measured by GLBank and GLCode.
 *
 *   GLVPLarge [SCENES=letters]          (without: all of them, in order)
 *
 *   q  the limits the library names; on a library without large programs:
 *      the load refused with GL_INVALID_OPERATION, a small program draws on
 *   r  the fixed function's own pictures before any program ran: plain, lit,
 *      fogged, cut by a clip plane -- what they have to be later
 *   c  128 instructions: red counts the first bank's, green the second's
 *   p  192 parameters: a cell for each of 187 rows; changed rows on both
 *      sides of row 96, everything drawn again
 *   b  128 instructions and 126 rows; each instruction in turn lights a cell
 *   m  128 instructions and 192 rows, the same
 *   f  GL_FOG on, glFog between the draws: rows 88 to 95 and 184 to 186
 *   t  large, small and fixed-function draws in turn: in one frame, over a
 *      frame's end, a glClear, a glFlush, a glReadPixels
 *   x  1000 random switches, 50 a frame, over all of them
 *
 * Every picture is judged by pixels read back, a line with PASS or FAIL
 * each. A scene's name is printed before it draws: if the card stops, the
 * last line names what stopped it. It ends itself after 50 seconds.
 *
 * rc 0 PASS, 5 stopped (Ctrl-C, the time) or no large programs here, 10
 * FAIL, 20 no setup. GCC only: it links the MiniGL SDK's import library.
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>
#include <proto/r200shaders.h>
#include <r200shaders.h>
#include "vp_transform.h"           /* build/glsmoke: tools/vpcompile.py --c-array */
#include "vp_largerows.h"           /* ... --large */
#include "vp_vplcode.h"
#include "vp_vplboth.h"
#include "vp_vplmax.h"

static const char ver[] = "$VER: GLVPLarge 0.1 (27.12.2026)";

#define W 640
#define H 480
#define COLS 20                     /* cells of 32 x 48 pixels */
#define LINES 10
#define CELLS (COLS * LINES)
#define NEAR 12                     /* a 16 bit screen's steps */

struct Library *R200ShadersBase = NULL;

static int fails, passes, stopped;
static struct DateStamp begun;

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

/* Ctrl-C, or 50 seconds over: the scenes end */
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
    if (ticks > 50L * TICKS_PER_SECOND)
    {
        Printf("*** 50 seconds over\n");
        stopped = 1;
    }
    return stopped;
}

/* --- the programs ---------------------------------------------------------------- */

enum { FIXED, SMALL, CODE, ROWS, BOTH, MAXI, NPROG };
static GLuint prog[NPROG];
static int bound, on;
static GLfloat rows[NPROG][187][4];     /* what program.local holds */

static int Load(int n, const void *blob, LONG size)
{
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[n]);
    bound = n;
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, size, blob);
    if (glGetError() == GL_NO_ERROR)
        return 1;
    Printf("  refused: %s\n", (LONG) r2sGetProgramErrorStringARB());
    return 0;
}

static void Use(int n)
{
    if (n == FIXED)
    {
        if (on)
            r2sDisable(GL_VERTEX_PROGRAM_ARB);
        on = 0;
        return;
    }
    if (bound != n)
        r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[n]);
    bound = n;
    if (!on)
        r2sEnable(GL_VERTEX_PROGRAM_ARB);
    on = 1;
}

static void Row(int n, int row, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    GLfloat v[4];

    v[0] = x;
    v[1] = y;
    v[2] = z;
    v[3] = w;
    if (bound != n)
        r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[n]);
    bound = n;
    r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, (ULONG) row, v);
    rows[n][row][0] = x;
    rows[n][row][1] = y;
    rows[n][row][2] = z;
    rows[n][row][3] = w;
}

/* --- the picture ------------------------------------------------------------------- */

struct Colour { int r, g, b; };
static struct Colour want[CELLS];
static char drawn[CELLS];               /* 0 nothing, 1 the whole cell, 2 its left half */
static GLubyte line[LINES][W * 4];

/* a cell's quad with vertex colour r, g, b, a in 0..255 */
static void Quad(int cell, int r, int g, int b, int a)
{
    GLfloat x, y;

    x = (GLfloat) (cell % COLS * 32 + 4);
    y = (GLfloat) (cell / COLS * 48 + 6);
    glColor4ub((GLubyte) r, (GLubyte) g, (GLubyte) b, (GLubyte) a);
    glNormal3f(0.0f, 0.0f, 1.0f);
    glBegin(GL_QUADS);
    glVertex3f(x, y, -5.0f);
    glVertex3f(x + 24.0f, y, -5.0f);
    glVertex3f(x + 24.0f, y + 36.0f, -5.0f);
    glVertex3f(x, y + 36.0f, -5.0f);
    glEnd();
}

static void Want(int cell, int how, GLfloat r, GLfloat g, GLfloat b)
{
    if (r > 255.0f) r = 255.0f;
    if (g > 255.0f) g = 255.0f;
    if (b > 255.0f) b = 255.0f;
    want[cell].r = (int) (r + 0.5f);
    want[cell].g = (int) (g + 0.5f);
    want[cell].b = (int) (b + 0.5f);
    drawn[cell] = (char) how;
}

/* A cell by program n: the vertex names row k (the programs with such a
 * row), else k varies the blue. What it has to be follows from the rows. */
static void ByProgram(int n, int cell, int k)
{
    GLfloat r, g, b;
    int i;

    Use(n);
    b = (GLfloat) (64 + (k & 3) * 48);
    if (n == SMALL)
    {
        Quad(cell, 40, 200, (int) b, 255);
        Want(cell, 1, 40.0f, 200.0f, b);
    }
    else if (n == CODE)
    {
        Quad(cell, 0, 0, (int) b, 255);
        Want(cell, 1, 59.0f * 255.0f / 64.0f, 63.0f * 255.0f / 64.0f, b);
    }
    else
    {
        Quad(cell, 0, 0, 0, k);
        r = g = b = 0.0f;
        if (n == BOTH)
            for (i = 0; i < 122; i++)
            {
                r += rows[n][i][0];
                g += rows[n][i][1];
                b += rows[n][i][2];
            }
        else
        {
            r = rows[n][k][2];
            g = rows[n][k][3];
            if (n == MAXI)
                for (i = 0; i < 118; i++)
                {
                    r += rows[n][i][2];
                    g += rows[n][i][3];
                }
        }
        Want(cell, 1, r * 255.0f, g * 255.0f, b * 255.0f);
    }
}

/* the fixed function's four pictures, and what they were at the start */
enum { PLAIN, LIT, FOGGED, CUT, NFIXED };
static struct Colour fixed[NFIXED];

static void ByFixed(int kind, int cell)
{
    GLdouble eq[4];

    Use(FIXED);
    if (kind == LIT)
        glEnable(GL_LIGHTING);
    else if (kind == FOGGED)
        glEnable(GL_FOG);
    else if (kind == CUT)
    {
        eq[0] = -1.0;                   /* the left half stays */
        eq[1] = eq[2] = 0.0;
        eq[3] = (GLdouble) (cell % COLS * 32 + 16);
        glClipPlane(GL_CLIP_PLANE0, eq);
        glEnable(GL_CLIP_PLANE0);
    }
    Quad(cell, 200, 40, 120, 255);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glDisable(GL_CLIP_PLANE0);
    Want(cell, kind == CUT ? 2 : 1, (GLfloat) fixed[kind].r, (GLfloat) fixed[kind].g, (GLfloat) fixed[kind].b);
}

static void Clean(void)
{
    int i;

    glClear(GL_COLOR_BUFFER_BIT);
    for (i = 0; i < CELLS; i++)
        drawn[i] = 0;
}

static void Frame(void)
{
    mglSwitchDisplay();
    Clean();
}

static void Grab(void)
{
    int i;

    for (i = 0; i < LINES; i++)
        glReadPixels(0, i * 48 + 24, W, 1, GL_RGBA, GL_UNSIGNED_BYTE, line[i]);
}

static int Off(const GLubyte *p, int r, int g, int b)
{
    return p[0] > r + NEAR || p[0] < r - NEAR || p[1] > g + NEAR || p[1] < g - NEAR
        || p[2] > b + NEAR || p[2] < b - NEAR;
}

/* the whole grid, read back; says the first cells that are wrong */
static int Wrong(void)
{
    const GLubyte *p, *q;
    int i, bad;

    Grab();
    bad = 0;
    for (i = 0; i < CELLS; i++)
    {
        p = &line[i / COLS][(i % COLS * 32 + 9) * 4];
        q = &line[i / COLS][(i % COLS * 32 + 23) * 4];
        if ((drawn[i] ? Off(p, want[i].r, want[i].g, want[i].b) : Off(p, 0, 0, 0))
            || (drawn[i] == 1 ? Off(q, want[i].r, want[i].g, want[i].b) : Off(q, 0, 0, 0)))
        {
            if (bad < 4)
                Printf("  cell %ld: %ld %ld %ld and %ld %ld %ld, want %ld %ld %ld%s\n", (LONG) i, (LONG) p[0],
                       (LONG) p[1], (LONG) p[2], (LONG) q[0], (LONG) q[1], (LONG) q[2],
                       (LONG) (drawn[i] ? want[i].r : 0), (LONG) (drawn[i] ? want[i].g : 0),
                       (LONG) (drawn[i] ? want[i].b : 0), (LONG) (drawn[i] == 2 ? ", then black" : ""));
            bad++;
        }
    }
    if (bad > 4)
        Printf("  %ld cells are wrong\n", (LONG) bad);
    return bad;
}

/* --- the scenes ---------------------------------------------------------------------- */

static LONG Limit(ULONG name)
{
    LONG v;

    v = -1;
    r2sGetProgramivARB(GL_VERTEX_PROGRAM_ARB, name, &v);
    return v;
}

/* 1: the library takes large programs */
static int Limits(void)
{
    static const struct { ULONG name; const char *text; } q[] = {
        { GL_MAX_PROGRAM_INSTRUCTIONS_ARB, "instructions" },
        { GL_MAX_PROGRAM_NATIVE_INSTRUCTIONS_ARB, "native instructions" },
        { GL_MAX_PROGRAM_PARAMETERS_ARB, "parameters" },
        { GL_MAX_PROGRAM_NATIVE_PARAMETERS_ARB, "native parameters" },
        { GL_MAX_PROGRAM_LOCAL_PARAMETERS_ARB, "locals" },
        { GL_MAX_PROGRAM_ENV_PARAMETERS_ARB, "environment" }
    };
    GLfloat v[4];
    int i, large;

    Scene("q  the limits");
    for (i = 0; i < 6; i++)
        Printf("  at most %ld %s\n", Limit(q[i].name), (LONG) q[i].text);
    Check("the queries raise nothing", NoError());
    large = Limit(GL_MAX_PROGRAM_NATIVE_INSTRUCTIONS_ARB) >= 128
         && Limit(GL_MAX_PROGRAM_NATIVE_PARAMETERS_ARB) >= 192;
    v[0] = v[1] = v[2] = v[3] = 0.0f;
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog[SMALL]);
    bound = SMALL;
    r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, (ULONG) Limit(GL_MAX_PROGRAM_LOCAL_PARAMETERS_ARB), v);
    Check("a local past the last one: GL_INVALID_VALUE", glGetError() == GL_INVALID_VALUE);
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, (LONG) sizeof(vp_vplcode) - 16, vp_vplcode);
    Check("a blob cut short: GL_INVALID_OPERATION", glGetError() == GL_INVALID_OPERATION);
    Frame();
    ByProgram(SMALL, 0, 0);
    Check("the small program in that object draws on", Wrong() == 0 && NoError());
    if (large)
        return 1;
    Printf("  no large programs in this library\n");
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, (LONG) sizeof(vp_vplcode), vp_vplcode);
    Check("a large one is refused: GL_INVALID_OPERATION", glGetError() == GL_INVALID_OPERATION);
    Frame();
    ByProgram(SMALL, 0, 0);
    Check("the small program draws on", Wrong() == 0 && NoError());
    return 0;
}

static void Reference(void)
{
    static const char *const name[NFIXED] = { "plain", "lit", "fogged", "cut" };
    const GLubyte *p;
    int i;

    Scene("r  the fixed function before the large programs");
    Frame();
    for (i = 0; i < NFIXED; i++)
        ByFixed(i, i);
    Grab();
    for (i = 0; i < NFIXED; i++)
    {
        p = &line[0][(i * 32 + 9) * 4];
        fixed[i].r = p[0];
        fixed[i].g = p[1];
        fixed[i].b = p[2];
        Printf("  %-8s %3ld %3ld %3ld\n", (LONG) name[i], (LONG) p[0], (LONG) p[1], (LONG) p[2]);
    }
    Check("plain and cut have the vertex's colour",
          !Off(&line[0][9 * 4], 200, 40, 120) && !Off(&line[0][(96 + 9) * 4], 200, 40, 120));
    Check("the lit one differs", Off(&line[0][(32 + 9) * 4], 200, 40, 120));
    Check("the fogged one differs", Off(&line[0][(64 + 9) * 4], 200, 40, 120));
    Check("the clip plane cuts", !Off(&line[0][(96 + 23) * 4], 0, 0, 0));
    Check("no error", NoError());
}

static void Code(void)
{
    int i;

    Scene("c  128 instructions");
    if (!Load(CODE, vp_vplcode, (LONG) sizeof(vp_vplcode)))
    {
        Check("it loads", 0);
        return;
    }
    Check("it loads, and says 128 instructions", Limit(GL_PROGRAM_INSTRUCTIONS_ARB) == 128);
    Frame();
    ByProgram(CODE, 0, 0);
    Check("one draw", Wrong() == 0);
    Frame();
    for (i = 0; i < 20; i++)
        ByProgram(CODE, i, i);
    Check("the next frame, 20 draws", Wrong() == 0);
    ByFixed(PLAIN, 20);
    Check("the fixed function behind it", Wrong() == 0);
    ByProgram(CODE, 21, 1);
    ByFixed(LIT, 22);
    ByProgram(CODE, 23, 2);
    Check("and the program behind that", Wrong() == 0 && NoError());
}

/* a colour for a row, never black: rows 96 apart, and neighbours, differ */
static void RowColour(int k, int turn)
{
    Row(ROWS, k, 0.0f, 0.0f, (GLfloat) (1 + ((k + turn) & 7)) * 0.12f,
        (GLfloat) (1 + (((k >> 3) + turn) & 7)) * 0.12f);
}

static void Rows(void)
{
    static const UBYTE some[] = { 0, 5, 63, 64, 90, 95, 96, 100, 101, 159, 160, 186 };
    int i;

    Scene("p  192 parameters");
    if (!Load(ROWS, vp_largerows, (LONG) sizeof(vp_largerows)))
    {
        Check("it loads", 0);
        return;
    }
    Check("it loads, and says 192 parameters", Limit(GL_PROGRAM_PARAMETERS_ARB) == 192);
    for (i = 0; i < 187; i++)
        RowColour(i, 0);
    Frame();
    for (i = 0; i < 187; i++)
        ByProgram(ROWS, i, i);
    Check("each of 187 rows", Wrong() == 0);
    for (i = 0; i < 12; i++)
        RowColour(some[i], 3);
    for (i = 0; i < 187; i++)
        ByProgram(ROWS, i, i);
    Check("12 of them changed, all drawn again", Wrong() == 0);
    for (i = 0; i < 12; i++)
    {
        RowColour(some[i], 5);
        ByProgram(ROWS, some[i], some[i]);
    }
    for (i = 0; i < 187; i++)
        ByProgram(ROWS, i, i);
    Check("one change a draw", Wrong() == 0 && NoError());
}

/* n's instructions one after the other: each adds its own row, all rows 0
 * but one */
static void EachRow(int n, int count, const char *what)
{
    int i;

    for (i = 0; i < count; i++)
        Row(n, i, 0.0f, 0.0f, 0.0f, 0.0f);
    if (n == MAXI)
        for (i = 118; i < 187; i++)
            Row(n, i, 0.0f, 0.0f, (GLfloat) (1 + (i & 3)) * 0.2f, (GLfloat) (1 + ((i >> 2) & 3)) * 0.2f);
    Frame();
    for (i = 0; i < count; i++)
    {
        if (n == BOTH)
            Row(n, i, 0.75f, (GLfloat) (i & 1) * 0.5f, 0.0f, 0.0f);
        else
            Row(n, i, 0.0f, 0.0f, 0.75f, (GLfloat) (i & 1) * 0.5f);
        ByProgram(n, i, 10);
        Row(n, i, 0.0f, 0.0f, 0.0f, 0.0f);
    }
    if (n == MAXI)
        for (i = 118; i < 187; i++)
            ByProgram(n, i, i);
    Check(what, Wrong() == 0 && NoError());
}

static void Both(void)
{
    Scene("b  128 instructions, 126 rows");
    if (!Load(BOTH, vp_vplboth, (LONG) sizeof(vp_vplboth)))
    {
        Check("it loads", 0);
        return;
    }
    EachRow(BOTH, 122, "each of 122 instructions with its own row");
    EachRow(BOTH, 122, "again in the next frame");
    Row(BOTH, 0, 0.25f, 0.0f, 0.0f, 0.0f);      /* its colour from here on */
    Row(BOTH, 60, 0.0f, 0.5f, 0.0f, 0.0f);
    Row(BOTH, 121, 0.0f, 0.0f, 0.75f, 0.0f);
    ByProgram(BOTH, 130, 0);
    Check("three of them together", Wrong() == 0 && NoError());
}

static void Most(void)
{
    Scene("m  128 instructions, 192 rows");
    if (!Load(MAXI, vp_vplmax, (LONG) sizeof(vp_vplmax)))
    {
        Check("it loads", 0);
        return;
    }
    EachRow(MAXI, 118, "each of 118 instructions with its own row, 69 rows more");
    EachRow(MAXI, 118, "again in the next frame");
}

/* the fixed function's fog vector is 0x05d: row 93, and its copy row 189 */
static void Fogs(void)
{
    static const UBYTE at[11] = { 88, 89, 90, 91, 92, 93, 94, 95, 184, 185, 186 };
    int i, k;

    Scene("f  rows 88 to 95 with fog");
    Frame();
    for (k = 0; k < 11; k++)
        RowColour(at[k], 1);
    for (i = 0; i < 4; i++)
    {
        ByFixed(FOGGED, i * COLS);              /* its vector there */
        glEnable(GL_FOG);
        for (k = 0; k < 11; k++)
            ByProgram(ROWS, i * COLS + 1 + k, at[k]);
        glDisable(GL_FOG);
        ByFixed(FOGGED, i * COLS + 12);         /* and there again */
    }
    Check("GL_FOG on, all of them", Wrong() == 0);
    glEnable(GL_FOG);
    for (i = 4; i < 8; i++)
        for (k = 0; k < 11; k++)
        {
            glFogf(GL_FOG_END, 11.0f + (GLfloat) (i * 11 + k));     /* while the program runs */
            ByProgram(ROWS, i * COLS + 1 + k, at[(k + i) % 11]);
        }
    glDisable(GL_FOG);
    glFogf(GL_FOG_END, 10.0f);
    ByFixed(FOGGED, 8 * COLS);
    Check("a glFog before every draw", Wrong() == 0);
    ByFixed(PLAIN, 8 * COLS + 1);
    ByProgram(SMALL, 8 * COLS + 2, 1);
    ByFixed(FOGGED, 8 * COLS + 3);
    Check("the fixed function's fog afterwards", Wrong() == 0 && NoError());
}

static void One(int what, int cell, int k)
{
    if (what < NFIXED)
        ByFixed(what, cell);
    else
        ByProgram(what - NFIXED + SMALL, cell, what - NFIXED + SMALL >= ROWS ? 118 + k % 69 : k);
}

#define THINGS (NFIXED + NPROG - SMALL)

static void Turns(void)
{
    /* fixed plain, lit, fogged, cut; small, code, rows, both, max */
    static const UBYTE order[] = { 4, 8, 0, 8, 1, 7, 2, 6, 3, 5, 4, 5, 6, 7, 8, 4, 0, 5, 1, 6, 2, 7, 3, 8, 8, 2 };
    int i, n, bad;

    n = (int) sizeof(order);
    Scene("t  in turn");
    Frame();
    for (i = 0; i < n; i++)
        One(order[i], i, i);
    Check("in one frame", Wrong() == 0);
    for (bad = i = 0; i < THINGS; i++)          /* the last of a frame, the first of the next */
    {
        One(i, i, i);
        Frame();
        One(i, i + 20, i);
        bad += Wrong() != 0;
    }
    Check("each over a frame's end", bad == 0);
    Clean();
    for (i = 0; i < n; i++)
        One(order[i], i, i);
    Clean();                                    /* in the middle of a frame */
    for (i = 0; i < n; i++)
    {
        One(order[n - 1 - i], i, i);
        if (i % 5 == 4)
        {
            glClear(GL_DEPTH_BUFFER_BIT);
            One(order[n - 1 - i], i + 40, i);
        }
    }
    Check("over a glClear", Wrong() == 0);
    Frame();
    for (i = 0; i < n; i++)
    {
        One(order[i], i, i);
        glFlush();
        One(order[i], i + 40, i + 1);
    }
    Check("over a glFlush", Wrong() == 0);
    Frame();
    for (i = 0; i < n; i++)
    {
        One(order[i], i, i);
        glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, line[0]);
        One(order[i], i + 40, i + 2);
    }
    Check("over a glReadPixels", Wrong() == 0 && NoError());
}

static ULONG seed = 20261227UL;

static int Random(int n)
{
    seed = seed * 1103515245UL + 12345UL;
    return (int) (((seed >> 12) & 0xfffffUL) % (ULONG) n);
}

static void Many(void)
{
    int f, i, bad, last, what, sw;

    Scene("x  1000 switches");
    bad = 0;
    last = -1;
    for (sw = f = 0; f < 20 && !Stop(); f++)
    {
        Frame();
        for (i = 0; i < 50; i++)
        {
            do
                what = Random(THINGS);
            while (what == last);
            last = what;
            sw++;
            if (what >= NFIXED + 2 && Random(3) == 0)
                RowColour(Random(187), Random(8));
            if (Random(12) == 0)
                glFlush();
            One(what, i * 4 + Random(4), Random(200));
        }
        if (Wrong() != 0)
        {
            Printf("  in frame %ld\n", (LONG) f);
            bad++;
        }
    }
    Printf("  %ld switches in %ld frames\n", (LONG) sw, (LONG) f);
    Check("every frame", bad == 0 && f == 20);
    Check("no error", NoError());
}

static int Wanted(const char *scenes, char c)
{
    if (Stop())
        return 0;
    if (scenes == NULL)
        return 1;
    while (*scenes != '\0')
        if (*scenes++ == c)
            return 1;
    return 0;
}

static void State(void)
{
    static GLfloat amb[4] = { 0.0f, 0.0f, 0.75f, 1.0f };
    static GLfloat dif[4] = { 0.5f, 0.0f, 0.0f, 1.0f };
    static GLfloat white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    static GLfloat dir[4] = { 0.0f, 0.0f, 1.0f, 0.0f };
    static GLfloat haze[4] = { 0.0f, 1.0f, 0.0f, 1.0f };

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
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, dif);
    glLightfv(GL_LIGHT0, GL_POSITION, dir);
    glEnable(GL_LIGHT0);
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, white);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogf(GL_FOG_START, 0.0f);
    glFogf(GL_FOG_END, 10.0f);
    glFogfv(GL_FOG_COLOR, haze);
}

/* everything between the library's OpenLibrary and its CloseLibrary */
static void Scenes(const char *scenes)
{
    int large, need;

    r2sGenProgramsARB(NPROG - 1, prog + 1);
    if (!Load(SMALL, vp_transform, (LONG) sizeof(vp_transform)))
        Check("a small program loads", 0);
    large = Limits();
    if (!large)
        stopped = 1;
    if (large)
        Reference();
    need = 0;
    if (Wanted(scenes, 'c') || Wanted(scenes, 't') || Wanted(scenes, 'x'))
        Code();
    if (Wanted(scenes, 'p') || Wanted(scenes, 'f') || Wanted(scenes, 't') || Wanted(scenes, 'x'))
        Rows();
    if (Wanted(scenes, 'b') || Wanted(scenes, 't') || Wanted(scenes, 'x'))
        Both();
    if (Wanted(scenes, 'm') || Wanted(scenes, 't') || Wanted(scenes, 'x'))
        Most();
    need = fails;
    if (Wanted(scenes, 'f'))
        Fogs();
    if (Wanted(scenes, 't'))
        Turns();
    if (Wanted(scenes, 'x'))
        Many();
    if (need != 0)
        Printf("(a program alone was wrong already: read those lines first)\n");
    Use(FIXED);
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, 0);
    r2sDeleteProgramsARB(NPROG - 1, prog + 1);
    glFinish();
    Check("no error at the end", NoError());
}

int main(void)
{
    static LONG args[1];
    struct RDArgs *rda;
    int rc, setup;

    (void) ver;
    rda = ReadArgs((STRPTR) "SCENES", args, NULL);
    if (rda == NULL)
    {
        PrintFault(IoErr(), (STRPTR) "GLVPLarge");
        return 20;
    }
    DateStamp(&begun);
    setup = 0;
    if (MiniGLOpen())
    {
        if (mglCreateContext(0, 0, W, H))
        {
            R200ShadersBase = OpenLibrary((STRPTR) R200SHADERS_NAME, R200SHADERS_VERSION);
            if (R200ShadersBase != NULL)
            {
                setup = 1;
                Printf("GLVPLarge: %s, %s\n", (LONG) glGetString(GL_RENDERER), (LONG) glGetString(GL_VERSION));
                Flush(Output());
                State();
                Scenes((const char *) args[0]);
                CloseLibrary(R200ShadersBase);
            }
            else
                Printf("GLVPLarge: no %s\n", (LONG) R200SHADERS_NAME);
            mglDeleteContext();
        }
        else
            Printf("GLVPLarge: no context\n");
        MiniGLClose();
    }
    else
        Printf("GLVPLarge: no minigl.library\n");
    FreeArgs(rda);
    if (!setup)
        return 20;
    rc = fails ? 10 : stopped ? 5 : 0;
    Printf("GLVPLarge: %ld PASS, %ld FAIL%s\n", (LONG) passes, (LONG) fails, (LONG) (stopped ? ", stopped" : ""));
    return rc;
}
