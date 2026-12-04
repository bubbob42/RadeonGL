/*
 * glfprog.c -- GLFProg: ATI_fragment_shader on the R200 through
 * r200shaders.library (2026-12-03, branch r200shaders; phase 4).
 *
 * A quad over a 2 x 2 checker texture (red | blue / blue | red, nearest),
 * colour (0.5, 0.5, 0.5), sampled at four points well inside the cells:
 *   FF  GL_MODULATE: half red / half blue                 (the baseline)
 *   S1  one pass: SampleMap(R0, tex0), MUL(R0, R0, primary) -- = FF
 *   S2  one pass: MOV(R0, CON_0), CON_0 magenta           -- magenta
 *   S3  two passes: pass 1 PassTexCoord(R1, tex0), MOV(R1, R1); pass 2
 *       SampleMap(R0, R1) -- a dependent read at unchanged coordinates
 *       -- = FF after MUL with primary
 *   S4  as S3 with pass 1 ADD(R1.rg, R1, CON_1 = (0.5, 0, 0)): the
 *       coordinates moved half the texture in s -- red and blue swapped
 *   S5  DOT3(R0, CON_2 bias 2x, CON_3 bias 2x): (1,0,0) . (0.5,0,0) = 0.5
 *       -- grey 128
 *   off disabled = FF
 *   and the API's refusals: an op outside Begin/End, Begin inside Begin.
 * A 16-bit screen reads back in RGB565 steps with dither: a tolerance of 12.
 * On the null card glReadPixels sees no pixels: errors only (the log has the
 * checker's verdict). rc 0 PASS, 10 FAIL, 20 no setup.
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>
#include <proto/r200shaders.h>
#include <r200shaders.h>
#include "rglport.h"              /* lib/: the public port (OnRadeon) */

static const char ver[] = "$VER: GLFProg 0.1 (03.12.2026)";

#ifndef GL_PRIMARY_COLOR_ARB
#define GL_PRIMARY_COLOR_ARB 0x8577
#endif
#ifndef GL_TEXTURE0_ARB
#define GL_TEXTURE0_ARB 0x84C0
#endif

#define W 320
#define H 240

struct Library *R200ShadersBase;

static int fails;
static int pixels_seen;
static GLuint tex;

#define NPT 4
/* inside the four cells of the quad (which spans x 40..280, y 30..210) */
static const int pts[NPT][2] = { { 100, 75 }, { 220, 75 }, { 100, 165 }, { 220, 165 } };
static GLubyte last[NPT][4];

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

static int Near(int a, int b)
{
    return a - b <= 12 && b - a <= 12;
}

static void Verdict(const char *name, int ok)
{
    int i;

    if (!pixels_seen)
    {
        if (card == 1)
        {
            Printf("%-44s FAIL (no pixels read back on the Radeon)\n", (LONG) name);
            fails++;
        }
        else
            Printf("%-44s (no pixels: null card)\n", (LONG) name);
        return;
    }
    Printf("%-44s %s\n", (LONG) name, (LONG) (ok ? "PASS" : "FAIL"));
    for (i = 0; i < NPT; i++)
        Printf("%s%3ld %3ld %3ld", (LONG) (i == 0 ? "      " : " | "), (LONG) last[i][0], (LONG) last[i][1],
               (LONG) last[i][2]);
    PutStr("\n");
    if (!ok)
        fails++;
}

static void ErrCheck(const char *where, GLenum want)
{
    GLenum e;

    e = glGetError();
    if (e != want)
    {
        Printf("%-44s FAIL GL error 0x%04lx (wanted 0x%04lx)\n", (LONG) where, (LONG) e, (LONG) want);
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

static int Is(GLubyte a[4], int r, int g, int b)
{
    return Near(a[0], r) && Near(a[1], g) && Near(a[2], b);
}

static void Quad(void)
{
    glColor4f(0.5f, 0.5f, 0.5f, 1.0f);
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 0.0f); glVertex3f(-0.75f, -0.75f, 0.0f);
    glTexCoord2f(1.0f, 0.0f); glVertex3f(0.75f, -0.75f, 0.0f);
    glTexCoord2f(1.0f, 1.0f); glVertex3f(0.75f, 0.75f, 0.0f);
    glTexCoord2f(0.0f, 1.0f); glVertex3f(-0.75f, 0.75f, 0.0f);
    glEnd();
}

static void Frame(GLubyte out[NPT][4])
{
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    Quad();
    Sample(out);
    mglSwitchDisplay();
}

int main(void)
{
    static GLubyte img[64 * 64 * 4];
    static const GLfloat magenta[4] = { 1.0f, 0.0f, 1.0f, 1.0f };
    static const GLfloat shift[4] = { 0.5f, 0.0f, 0.0f, 0.0f };
    static const GLfloat d1[4] = { 1.0f, 0.5f, 0.5f, 1.0f };     /* bias 2x: (1, 0, 0) */
    static const GLfloat d2[4] = { 0.75f, 0.5f, 0.5f, 1.0f };    /* bias 2x: (0.5, 0, 0) */
    GLubyte ff[NPT][4], px[NPT][4];
    GLuint s;
    int x, y, red;

    (void) ver;
    if (!MiniGLOpen())
    {
        PutStr("GLFProg: no minigl.library\n");
        return 20;
    }
    if (!mglCreateContext(0, 0, W, H))
    {
        PutStr("GLFProg: no context\n");
        MiniGLClose();
        return 20;
    }
    card = OnRadeon("GLFProg");
    R200ShadersBase = OpenLibrary((STRPTR) R200SHADERS_NAME, R200SHADERS_VERSION);
    if (R200ShadersBase == NULL)
    {
        PutStr("GLFProg: no r200shaders.library (or not this RadeonGL's)\n");
        mglDeleteContext();
        MiniGLClose();
        return 20;
    }
    Printf("GLFProg: %s\n", (LONG) R200ShadersBase->lib_IdString);
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(-1.0, 1.0, -1.0, 1.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    for (y = 0; y < 64; y++)
        for (x = 0; x < 64; x++)
        {
            red = ((x < 32) == (y < 32));
            img[(y * 64 + x) * 4 + 0] = red ? 255 : 0;
            img[(y * 64 + x) * 4 + 1] = 0;
            img[(y * 64 + x) * 4 + 2] = red ? 0 : 255;
            img[(y * 64 + x) * 4 + 3] = 255;
        }
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

    Frame(ff);
    Printf("fixed function: %ld %ld %ld | %ld %ld %ld | %ld %ld %ld | %ld %ld %ld\n",
           (LONG) ff[0][0], (LONG) ff[0][1], (LONG) ff[0][2], (LONG) ff[1][0], (LONG) ff[1][1], (LONG) ff[1][2],
           (LONG) ff[2][0], (LONG) ff[2][1], (LONG) ff[2][2], (LONG) ff[3][0], (LONG) ff[3][1], (LONG) ff[3][2]);
    ErrCheck("fixed function", GL_NO_ERROR);

    /* S1: texture x primary */
    s = r2sGenFragmentShadersATI(5);
    r2sBindFragmentShaderATI(s);
    r2sBeginFragmentShaderATI();
    r2sSampleMapATI(GL_REG_0_ATI, GL_TEXTURE0_ARB, GL_SWIZZLE_STR_ATI);
    r2sColorFragmentOp2ATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
                           GL_REG_0_ATI, GL_NONE, GL_NONE, GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
    r2sAlphaFragmentOp2ATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE,
                           GL_REG_0_ATI, GL_NONE, GL_NONE, GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
    r2sEndFragmentShaderATI();
    ErrCheck("S1 defined", GL_NO_ERROR);
    r2sEnable(GL_FRAGMENT_SHADER_ATI);
    Frame(px);
    Verdict("S1 texture x primary = GL_MODULATE", SameAs(px, ff));
    ErrCheck("S1", GL_NO_ERROR);

    /* S2: a constant */
    r2sBindFragmentShaderATI(s + 1);
    r2sBeginFragmentShaderATI();
    r2sSetFragmentShaderConstantATI(GL_CON_0_ATI, magenta);
    r2sColorFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE, GL_CON_0_ATI, GL_NONE, GL_NONE);
    r2sEndFragmentShaderATI();
    Frame(px);
    Verdict("S2 constant (magenta)", Is(px[0], 255, 0, 255) && Is(px[1], 255, 0, 255)
            && Is(px[2], 255, 0, 255) && Is(px[3], 255, 0, 255));
    ErrCheck("S2", GL_NO_ERROR);

    /* S3: two passes, a dependent read at the same coordinates */
    r2sBindFragmentShaderATI(s + 2);
    r2sBeginFragmentShaderATI();
    r2sPassTexCoordATI(GL_REG_1_ATI, GL_TEXTURE0_ARB, GL_SWIZZLE_STR_ATI);
    r2sColorFragmentOp1ATI(GL_MOV_ATI, GL_REG_1_ATI, GL_NONE, GL_NONE, GL_REG_1_ATI, GL_NONE, GL_NONE);
    r2sSampleMapATI(GL_REG_0_ATI, GL_REG_1_ATI, GL_SWIZZLE_STR_ATI);
    r2sColorFragmentOp2ATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
                           GL_REG_0_ATI, GL_NONE, GL_NONE, GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
    r2sEndFragmentShaderATI();
    ErrCheck("S3 defined", GL_NO_ERROR);
    Frame(px);
    Verdict("S3 two passes, dependent read = GL_MODULATE", SameAs(px, ff));
    ErrCheck("S3", GL_NO_ERROR);

    /* S4: the coordinates moved half the texture in s */
    r2sBindFragmentShaderATI(s + 3);
    r2sBeginFragmentShaderATI();
    r2sSetFragmentShaderConstantATI(GL_CON_1_ATI, shift);
    r2sPassTexCoordATI(GL_REG_1_ATI, GL_TEXTURE0_ARB, GL_SWIZZLE_STR_ATI);
    r2sColorFragmentOp2ATI(GL_ADD_ATI, GL_REG_1_ATI, GL_RED_BIT_ATI | GL_GREEN_BIT_ATI, GL_NONE,
                           GL_REG_1_ATI, GL_NONE, GL_NONE, GL_CON_1_ATI, GL_NONE, GL_NONE);
    r2sSampleMapATI(GL_REG_0_ATI, GL_REG_1_ATI, GL_SWIZZLE_STR_ATI);
    r2sColorFragmentOp2ATI(GL_MUL_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
                           GL_REG_0_ATI, GL_NONE, GL_NONE, GL_PRIMARY_COLOR_ARB, GL_NONE, GL_NONE);
    r2sEndFragmentShaderATI();
    Frame(px);
    Verdict("S4 dependent read, s + 0.5: cells swapped",
            Is(px[0], ff[1][0], ff[1][1], ff[1][2]) && Is(px[1], ff[0][0], ff[0][1], ff[0][2])
            && Is(px[2], ff[3][0], ff[3][1], ff[3][2]) && Is(px[3], ff[2][0], ff[2][1], ff[2][2]));
    ErrCheck("S4", GL_NO_ERROR);

    /* S5: DOT3 with bias and 2x */
    r2sBindFragmentShaderATI(s + 4);
    r2sBeginFragmentShaderATI();
    r2sSetFragmentShaderConstantATI(GL_CON_2_ATI, d1);
    r2sSetFragmentShaderConstantATI(GL_CON_3_ATI, d2);
    r2sColorFragmentOp2ATI(GL_DOT3_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE,
                           GL_CON_2_ATI, GL_NONE, GL_BIAS_BIT_ATI | GL_2X_BIT_ATI,
                           GL_CON_3_ATI, GL_NONE, GL_BIAS_BIT_ATI | GL_2X_BIT_ATI);
    r2sEndFragmentShaderATI();
    Frame(px);
    Verdict("S5 DOT3 bias 2x (grey 128)", Is(px[0], 128, 128, 128) && Is(px[3], 128, 128, 128));
    ErrCheck("S5", GL_NO_ERROR);

    /* off */
    r2sDisable(GL_FRAGMENT_SHADER_ATI);
    Frame(px);
    Verdict("disabled = GL_MODULATE again", SameAs(px, ff));
    ErrCheck("disabled", GL_NO_ERROR);

    /* refusals */
    r2sColorFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE, GL_CON_0_ATI, GL_NONE, GL_NONE);
    ErrCheck("an op outside Begin/End refused", GL_INVALID_OPERATION);
    r2sBindFragmentShaderATI(s);
    r2sBeginFragmentShaderATI();
    r2sBeginFragmentShaderATI();
    ErrCheck("Begin inside Begin refused", GL_INVALID_OPERATION);
    r2sEndFragmentShaderATI();
    glGetError();

    r2sBindFragmentShaderATI(0);
    for (x = 0; x < 5; x++)
        r2sDeleteFragmentShaderATI(s + x);
    CloseLibrary(R200ShadersBase);
    mglDeleteContext();
    MiniGLClose();
    PutStr(fails ? "GLFProg: FAIL\n" : (pixels_seen ? "GLFProg: PASS\n" : "GLFProg: PASS (errors only: no pixels)\n"));
    return fails ? 10 : 0;
}
