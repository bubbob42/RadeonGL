/*
 * glvpedge.c -- GLVPEdge: what the R200 really does at the edges, for
 * Archipel's water concept (2026-12-04; CarrierCommand asked, three points
 * RadeonGL had only from its simulator and from Mesa):
 *
 *   V  vertex program glsmoke/vp/edge.vp: FRC (negative inputs, 0.5), SGE
 *      (ties, negative values) and ABS on parameter values, each into one
 *      colour channel of a quad, read back at its centre. FRC prints whether
 *      the card takes x - floor(x) or x - trunc(x) (a negative remainder
 *      clamps to 0 in the colour).
 *   P  ATI fragment shader, two passes: pass 1 writes R1 = CON_0 by
 *      arithmetic, pass 2 samples into R2 and copies R1 to R0 -- does a
 *      pass-1 register that pass 2 does NOT use as coordinates keep its
 *      value? (RadeonGL marks as kept only the coordinate registers.)
 *   A  the alpha test while the fragment shader runs: the shader's alpha 0.3
 *      against GL_GREATER 0.5 must leave the background; 0.7 must draw.
 *
 * A 32-bit screen asked for (8 bits a channel); a cleared grey read back
 * first tells, and a 16-bit screen gets RGB565's wider tolerance. On the null card glReadPixels sees no pixels: errors only.
 *
 *   GLVPEdge
 *
 * rc 0 PASS, 10 FAIL, 20 no setup.
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>
#include <proto/r200shaders.h>
#include <r200shaders.h>
#include "vpe_edge.h"               /* build/glsmoke: tools/vpcompile.py --c-array */

static const char ver[] = "$VER: GLVPEdge 0.1 (04.12.2026)";

#ifndef GL_PRIMARY_COLOR_ARB
#define GL_PRIMARY_COLOR_ARB 0x8577
#endif
#ifndef GL_TEXTURE0_ARB
#define GL_TEXTURE0_ARB 0x84C0
#endif

#define W 640
#define H 480

struct Library *R200ShadersBase;

static int fails;
static int pixels_seen;
static int tol = 2;

struct Case
{
    float frc_in, sge_a, sge_b, abs_in;
};

static const struct Case cases[] = {
    { -1.75f,  0.5f,   0.5f,   -0.4f  },
    { -1.25f, -0.5f,  -0.5f,    0.4f  },
    { -0.5f,   0.49f,  0.5f,   -1.0f  },
    { -0.25f, -0.25f, -0.5f,    0.0f  },
    {  0.0f,  -0.5f,  -0.25f,  -0.75f },
    {  0.5f,   0.0f,   0.0f,    0.25f },
    {  1.5f,   0.5f,   0.4999f,-0.5f  },
    {  0.75f, -1.0f,  -1.0f,    0.6f  }
};

static float Floor(float x)
{
    LONG n;

    n = (LONG) x;
    if ((float) n > x)
        n--;
    return (float) n;
}

static int U8(float v)
{
    if (v < 0.0f)
        v = 0.0f;
    if (v > 1.0f)
        v = 1.0f;
    return (int) (v * 255.0f + 0.5f);
}

static int Near(int a, int b)
{
    return a - b <= tol && b - a <= tol;
}

static void Sample(GLubyte px[4])
{
    glFinish();
    px[0] = px[1] = px[2] = px[3] = 0;
    glReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    if (px[0] | px[1] | px[2])
        pixels_seen = 1;
}

static void Quad(void)
{
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 0.0f); glVertex3f(-0.8f, -0.8f, 0.0f);
    glTexCoord2f(1.0f, 0.0f); glVertex3f(0.8f, -0.8f, 0.0f);
    glTexCoord2f(1.0f, 1.0f); glVertex3f(0.8f, 0.8f, 0.0f);
    glTexCoord2f(0.0f, 1.0f); glVertex3f(-0.8f, 0.8f, 0.0f);
    glEnd();
}

static void Frame(GLubyte px[4])
{
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    Quad();
    Sample(px);
    mglSwitchDisplay();
}

static void Verdict(const char *name, int ok, GLubyte px[4])
{
    if (!pixels_seen)
    {
        Printf("%-40s (no pixels: null card)\n", (LONG) name);
        return;
    }
    Printf("%-40s %s  read %3ld %3ld %3ld %3ld\n", (LONG) name, (LONG) (ok ? "PASS" : "FAIL"),
           (LONG) px[0], (LONG) px[1], (LONG) px[2], (LONG) px[3]);
    if (!ok)
        fails++;
}

static void Vertex(void)
{
    GLuint prog;
    GLubyte px[4];
    GLfloat v[4];
    ULONG i;
    int er, eg, eb, trunc_frc, floor_frc;
    const struct Case *k;
    float t;

    r2sGenProgramsARB(1, (ULONG *) &prog);
    r2sBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog);
    r2sProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_RVP_RGL, sizeof(vpe_edge),
                        (CONST_APTR) vpe_edge);
    if (glGetError() != GL_NO_ERROR)
    {
        PutStr("V  edge.vp refused\n");
        fails++;
        return;
    }
    r2sEnable(GL_VERTEX_PROGRAM_ARB);
    glDisable(GL_TEXTURE_2D);
    trunc_frc = floor_frc = 0;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        k = &cases[i];
        v[0] = k->frc_in; v[1] = v[2] = 0.0f; v[3] = 1.0f;
        r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 0, v);
        v[0] = k->sge_a; v[1] = k->sge_b;
        r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 1, v);
        v[0] = k->abs_in; v[1] = 0.0f;
        r2sProgramLocalParameter4fvARB(GL_VERTEX_PROGRAM_ARB, 2, v);
        Frame(px);
        er = U8(k->frc_in - Floor(k->frc_in));
        eg = (k->sge_a >= k->sge_b) ? 255 : 0;
        eb = U8(k->abs_in < 0.0f ? -k->abs_in : k->abs_in);
        /* x - trunc(x): negative for a negative fraction, clamped to 0 */
        t = k->frc_in - (float) (LONG) k->frc_in;
        if (k->frc_in < 0.0f && k->frc_in != Floor(k->frc_in))
        {
            if (Near(px[0], U8(t)) && !Near(px[0], er))
                trunc_frc++;
            if (Near(px[0], er))
                floor_frc++;
        }
        Printf("V%ld FRC(%ld/100) SGE(%ld/100,%ld/100) ABS(%ld/100): want %3ld %3ld %3ld\n",
               (LONG) i, (LONG) (k->frc_in * 100.0f), (LONG) (k->sge_a * 100.0f), (LONG) (k->sge_b * 100.0f),
               (LONG) (k->abs_in * 100.0f), (LONG) er, (LONG) eg, (LONG) eb);
        Verdict("   FRC, SGE, ABS", Near(px[0], er) && Near(px[1], eg) && Near(px[2], eb), px);
    }
    if (pixels_seen)
        Printf("V  FRC of negative inputs: %ld as x - floor(x), %ld as x - trunc(x)\n",
               (LONG) floor_frc, (LONG) trunc_frc);
    r2sDisable(GL_VERTEX_PROGRAM_ARB);
    r2sDeleteProgramsARB(1, (const ULONG *) &prog);
}

static void Fragment(GLuint tex)
{
    static const GLfloat c0[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
    static const GLfloat green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
    static const GLfloat a03[4] = { 0.0f, 0.0f, 0.0f, 0.3f };
    static const GLfloat a07[4] = { 0.0f, 0.0f, 0.0f, 0.7f };
    GLubyte px[4];
    GLuint s;

    glBindTexture(GL_TEXTURE_2D, tex);
    glEnable(GL_TEXTURE_2D);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    s = r2sGenFragmentShadersATI(4);

    /* P: R1 written by pass 1's arithmetic, read by pass 2's */
    r2sBindFragmentShaderATI(s);
    r2sBeginFragmentShaderATI();
    r2sSetFragmentShaderConstantATI(GL_CON_0_ATI, c0);
    r2sPassTexCoordATI(GL_REG_0_ATI, GL_TEXTURE0_ARB, GL_SWIZZLE_STR_ATI);
    r2sColorFragmentOp1ATI(GL_MOV_ATI, GL_REG_1_ATI, GL_NONE, GL_NONE, GL_CON_0_ATI, GL_NONE, GL_NONE);
    r2sSampleMapATI(GL_REG_2_ATI, GL_TEXTURE0_ARB, GL_SWIZZLE_STR_ATI);
    r2sColorFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE, GL_REG_1_ATI, GL_NONE, GL_NONE);
    r2sAlphaFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_ONE, GL_NONE, GL_NONE);
    r2sEndFragmentShaderATI();
    if (glGetError() != GL_NO_ERROR)
    {
        PutStr("P  the two-pass shader was refused\n");
        fails++;
    }
    else
    {
        r2sEnable(GL_FRAGMENT_SHADER_ATI);
        Frame(px);
        Verdict("P  pass-1 R1 read in pass 2 (64 128 191)", Near(px[0], 64) && Near(px[1], 128)
                && Near(px[2], 191), px);
        r2sDisable(GL_FRAGMENT_SHADER_ATI);
    }

    /* P2: the same, R1 routed into pass 2 by PassTexCoordATI(REG_1, REG_1) --
     * the ATI_fragment_shader way to carry a pass-1 result (is P's FAIL the
     * card's rule, and does this workaround hold?) */
    r2sBindFragmentShaderATI(s + 3);
    r2sBeginFragmentShaderATI();
    r2sSetFragmentShaderConstantATI(GL_CON_0_ATI, c0);
    r2sPassTexCoordATI(GL_REG_0_ATI, GL_TEXTURE0_ARB, GL_SWIZZLE_STR_ATI);
    r2sColorFragmentOp1ATI(GL_MOV_ATI, GL_REG_1_ATI, GL_NONE, GL_NONE, GL_CON_0_ATI, GL_NONE, GL_NONE);
    r2sSampleMapATI(GL_REG_2_ATI, GL_TEXTURE0_ARB, GL_SWIZZLE_STR_ATI);
    r2sPassTexCoordATI(GL_REG_1_ATI, GL_REG_1_ATI, GL_SWIZZLE_STR_ATI);
    r2sColorFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE, GL_REG_1_ATI, GL_NONE, GL_NONE);
    r2sAlphaFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_ONE, GL_NONE, GL_NONE);
    r2sEndFragmentShaderATI();
    if (glGetError() != GL_NO_ERROR)
    {
        PutStr("P2 the two-pass shader with PassTexCoord(REG_1) was refused\n");
        fails++;
    }
    else
    {
        r2sEnable(GL_FRAGMENT_SHADER_ATI);
        Frame(px);
        Verdict("P2 R1 routed by PassTexCoord (64 128 191)", Near(px[0], 64) && Near(px[1], 128)
                && Near(px[2], 191), px);
        r2sDisable(GL_FRAGMENT_SHADER_ATI);
    }

    /* A: the alpha test on the shader's alpha */
    r2sBindFragmentShaderATI(s + 1);
    r2sBeginFragmentShaderATI();
    r2sSetFragmentShaderConstantATI(GL_CON_0_ATI, green);
    r2sSetFragmentShaderConstantATI(GL_CON_1_ATI, a03);
    r2sSampleMapATI(GL_REG_0_ATI, GL_TEXTURE0_ARB, GL_SWIZZLE_STR_ATI);
    r2sColorFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE, GL_CON_0_ATI, GL_NONE, GL_NONE);
    r2sAlphaFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_CON_1_ATI, GL_NONE, GL_NONE);
    r2sEndFragmentShaderATI();
    r2sBindFragmentShaderATI(s + 2);
    r2sBeginFragmentShaderATI();
    r2sSetFragmentShaderConstantATI(GL_CON_0_ATI, green);
    r2sSetFragmentShaderConstantATI(GL_CON_1_ATI, a07);
    r2sSampleMapATI(GL_REG_0_ATI, GL_TEXTURE0_ARB, GL_SWIZZLE_STR_ATI);
    r2sColorFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_NONE, GL_CON_0_ATI, GL_NONE, GL_NONE);
    r2sAlphaFragmentOp1ATI(GL_MOV_ATI, GL_REG_0_ATI, GL_NONE, GL_CON_1_ATI, GL_NONE, GL_NONE);
    r2sEndFragmentShaderATI();
    if (glGetError() != GL_NO_ERROR)
    {
        PutStr("A  the alpha shaders were refused\n");
        fails++;
        return;
    }
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    r2sBindFragmentShaderATI(s + 1);
    r2sEnable(GL_FRAGMENT_SHADER_ATI);
    Frame(px);
    /* (a black read sees no pixels: the null card and this case look alike;
     * the 0.7 case below decides whether pixels come back at all) */
    {
        int black = Near(px[0], 0) && Near(px[1], 0) && Near(px[2], 0);
        r2sBindFragmentShaderATI(s + 2);
        Frame(px);
        Verdict("A  alpha 0.7 > 0.5 with the shader: drawn", Near(px[1], 255) && Near(px[0], 0), px);
        if (pixels_seen)
            Printf("A  alpha 0.3 > 0.5 with the shader: %s\n", (LONG) (black ? "PASS (kept out)" : "FAIL (drawn)"));
        if (pixels_seen && !black)
            fails++;
    }
    r2sDisable(GL_FRAGMENT_SHADER_ATI);
    glDisable(GL_ALPHA_TEST);
    r2sDeleteFragmentShaderATI(s);
    r2sDeleteFragmentShaderATI(s + 1);
    r2sDeleteFragmentShaderATI(s + 2);
    r2sDeleteFragmentShaderATI(s + 3);
}

int main(void)
{
    static GLubyte img[8 * 8 * 4];
    GLuint tex;
    int i;

    (void) ver;
    if (!MiniGLOpen())
    {
        PutStr("GLVPEdge: no minigl.library\n");
        return 20;
    }
    mglChoosePixelDepth(32);
    if (!mglCreateContext(0, 0, W, H))
    {
        PutStr("GLVPEdge: no context\n");
        MiniGLClose();
        return 20;
    }
    mglEnableSync(GL_FALSE);
    R200ShadersBase = OpenLibrary((STRPTR) R200SHADERS_NAME, R200SHADERS_VERSION);
    if (R200ShadersBase == NULL)
    {
        PutStr("GLVPEdge: no r200shaders.library (RadeonGL 0.60's)\n");
        mglDeleteContext();
        MiniGLClose();
        return 20;
    }
    Printf("GLVPEdge: %s, %s\n", (LONG) glGetString(GL_RENDERER), (LONG) R200ShadersBase->lib_IdString);
    for (i = 0; i < 8 * 8 * 4; i++)
        img[i] = 255;                   /* a white texture for the samples */
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glShadeModel(GL_SMOOTH);

    /* the screen's depth from a known grey: 8 bits a channel read back exact */
    {
        GLubyte px[4];

        glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        Sample(px);
        mglSwitchDisplay();
        if (pixels_seen && !(Near(px[0], 64) && Near(px[1], 128) && Near(px[2], 191)))
        {
            tol = 12;
            PutStr("GLVPEdge: not 8 bits a channel (a 16-bit screen?): tolerance 12\n");
        }
        pixels_seen = 0;
    }

    Vertex();
    Fragment(tex);

    Printf("GLVPEdge: GL error 0x%04lx at the end; %ld failed\n", (LONG) glGetError(), (LONG) fails);
    glDeleteTextures(1, &tex);
    CloseLibrary(R200ShadersBase);
    mglDeleteContext();
    MiniGLClose();
    return fails ? 10 : 0;
}
