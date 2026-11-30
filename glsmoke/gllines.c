/*
 * GLLines -- the R200's line antialiasing (GL_LINE_SMOOTH), 2026-11-30.
 *
 * One 640 x 480 picture in two halves with the same lines: on the RIGHT
 * with glEnable(GL_LINE_SMOOTH) and blending (GL_SRC_ALPHA,
 * GL_ONE_MINUS_SRC_ALPHA, as GL asks of smooth lines), on the LEFT without
 * either. Each half: a star of 36 white spokes, a yellow circle, and three
 * cyan lines that climb slowly (1 in 20, 1 in 8, 1 in 3) at widths 1, 2
 * and 3 -- the steps are worst there.
 *
 * The check does not need eyes: both halves are read back and every pixel
 * whose brightest component lies between full and black counts as an
 * edge pixel. Lines drawn opaque without smoothing have none; smooth ones
 * fade their edges, so many. PASS: none on the left, at least 500 on the
 * right. The right half is drawn first and smoothing is switched off
 * before the left one, so a switch that did not turn off shows too. Also
 * printed: what glIsEnabled and glGetIntegerv answer for GL_LINE_SMOOTH.
 *
 *   GLLines SHOT/K,WAIT/N
 *
 * SHOT: the picture as a PPM (default RAM:GLLines.ppm; mglWriteShotPPM,
 * read back from the card). WAIT: seconds the picture stays on the screen
 * for a look at the monitor (default 0).
 * GCC only: it links the MiniGL SDK's import library, as GLFog does.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>

static const char ver[] = "$VER: GLLines 0.1 (30.11.2026)";

#define TEMPLATE "SHOT/K,WAIT/N"
#define SW 640
#define SH 480
#define HALF (SW / 2)

/* the picture of one half, its left edge at x0. The spokes and the circle
 * turn by a fixed step (cos and sin of 10 and of 5.625 degrees): the 68060
 * has no FSIN/FCOS, and the step keeps the program free of FPU emulation */
static void Half(GLfloat x0)
{
    GLfloat cx;
    GLfloat cy;
    GLfloat dx;
    GLfloat dy;
    GLfloat t;
    LONG k;

    cx = x0 + 160.0f;
    cy = 300.0f;
    glLineWidth(1.0f);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glBegin(GL_LINES);
    dx = 1.0f;
    dy = 0.0f;
    for (k = 0; k < 36; k++)
    {
        glVertex2f(cx + 12.0f * dx, cy + 12.0f * dy);
        glVertex2f(cx + 120.0f * dx, cy + 120.0f * dy);
        t = dx * 0.98480775f - dy * 0.17364818f;       /* 10 degrees on */
        dy = dx * 0.17364818f + dy * 0.98480775f;
        dx = t;
    }
    glEnd();
    glColor4f(1.0f, 1.0f, 0.0f, 1.0f);
    glBegin(GL_LINE_LOOP);
    dx = 1.0f;
    dy = 0.0f;
    for (k = 0; k < 64; k++)
    {
        glVertex2f(cx + 140.0f * dx, cy + 140.0f * dy);
        t = dx * 0.99518473f - dy * 0.09801714f;       /* 5.625 degrees on */
        dy = dx * 0.09801714f + dy * 0.99518473f;
        dx = t;
    }
    glEnd();
    glColor4f(0.0f, 1.0f, 1.0f, 1.0f);
    glLineWidth(1.0f);
    glBegin(GL_LINES);
    glVertex2f(x0 + 20.0f, 120.0f);
    glVertex2f(x0 + 300.0f, 134.0f);            /* 1 in 20 */
    glEnd();
    glLineWidth(2.0f);
    glBegin(GL_LINES);
    glVertex2f(x0 + 20.0f, 70.0f);
    glVertex2f(x0 + 300.0f, 105.0f);            /* 1 in 8 */
    glEnd();
    glLineWidth(3.0f);
    glBegin(GL_LINES);
    glVertex2f(x0 + 20.0f, 20.0f);
    glVertex2f(x0 + 140.0f, 60.0f);             /* 1 in 3 */
    glEnd();
    glLineWidth(1.0f);
}

/* edge pixels of one half: the brightest component strictly between dark
 * and full (24..215 of 255 -- an RGB565 screen reads back 248 for full) */
static ULONG EdgePixels(const UBYTE *px, ULONG n)
{
    ULONG i;
    ULONG m;
    ULONG e;

    e = 0;
    for (i = 0; i < n; i++)
    {
        m = px[i * 4];
        if (px[i * 4 + 1] > m)
            m = px[i * 4 + 1];
        if (px[i * 4 + 2] > m)
            m = px[i * 4 + 2];
        if (m >= 24 && m <= 215)
            e++;
    }
    return e;
}

int main(void)
{
    struct RDArgs *rda;
    LONG args[2];
    const char *shot;
    LONG wait;
    UBYTE *px;
    ULONG left;
    ULONG right;
    GLint gi;
    GLboolean on1;
    GLboolean on0;
    BOOL lib;
    BOOL ctx;
    int rc;

    rc = RETURN_FAIL;
    lib = FALSE;
    ctx = FALSE;
    px = NULL;
    args[0] = args[1] = 0;
    rda = ReadArgs((STRPTR) TEMPLATE, args, NULL);
    if (rda == NULL)
    {
        PrintFault(IoErr(), (STRPTR) "GLLines");
        return RETURN_FAIL;
    }
    shot = args[0] ? (const char *) args[0] : "RAM:GLLines.ppm";
    wait = args[1] ? *(LONG *) args[1] : 0;
    Printf("%s\n", (LONG) (ver + 6));
    px = (UBYTE *) AllocVec(HALF * SH * 4, MEMF_ANY);
    if (px == NULL)
    {
        Printf("GLLines: no memory for the read-back\n");
        goto out;
    }
    if (!MiniGLOpen())
    {
        Printf("GLLines: minigl.library 29.1 did not open\n");
        goto out;
    }
    lib = TRUE;
    mglChoosePixelDepth(16);
    mglChooseNumberOfBuffers(2);
    if (!mglCreateContext(0, 0, SW, SH))
    {
        Printf("GLLines: no context\n");
        goto out;
    }
    ctx = TRUE;
    mglEnableSync(GL_FALSE);
    Printf("GL_RENDERER: %s\n", (LONG) glGetString(GL_RENDERER));

    glViewport(0, 0, SW, SH);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (GLdouble) SW, 0.0, (GLdouble) SH, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_CULL_FACE);
    glShadeModel(GL_FLAT);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    /* the right half smooth */
    glEnable(GL_LINE_SMOOTH);
    glHint(GL_LINE_SMOOTH_HINT, GL_NICEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    on1 = glIsEnabled(GL_LINE_SMOOTH);
    gi = -1;
    glGetIntegerv(GL_LINE_SMOOTH, &gi);
    Half((GLfloat) HALF);
    /* the left half as before: smoothing off again, no blending */
    glDisable(GL_LINE_SMOOTH);
    glDisable(GL_BLEND);
    on0 = glIsEnabled(GL_LINE_SMOOTH);
    Half(0.0f);
    glFinish();

    glReadPixels(0, 0, HALF, SH, GL_RGBA, GL_UNSIGNED_BYTE, px);
    left = EdgePixels(px, HALF * SH);
    glReadPixels(HALF, 0, HALF, SH, GL_RGBA, GL_UNSIGNED_BYTE, px);
    right = EdgePixels(px, HALF * SH);
    mglSwitchDisplay();
    mglWriteShotPPM((char *) shot);

    Printf("glIsEnabled(GL_LINE_SMOOTH): %ld after glEnable, %ld after glDisable; glGetIntegerv: %ld\n",
           (LONG) on1, (LONG) on0, (LONG) gi);
    Printf("edge pixels: left (plain) %lu, right (GL_LINE_SMOOTH) %lu\n", left, right);
    Printf("picture: %s\n", (LONG) shot);
    if (left == 0 && right >= 500 && on1 && !on0 && gi == 1)
    {
        Printf("GLLines: PASS\n");
        rc = RETURN_OK;
    }
    else
    {
        Printf("GLLines: FAIL\n");
        rc = RETURN_WARN;
    }
    Printf("GL error 0x%lx\n", (LONG) glGetError());
    if (wait > 0)
        Delay(wait * 50);

out:
    if (ctx)
        mglDeleteContext();
    if (lib)
        MiniGLClose();
    if (px != NULL)
        FreeVec(px);
    FreeArgs(rda);
    return rc;
}
