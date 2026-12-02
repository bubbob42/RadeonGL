/*
 * glalphaz.c -- GLAlphaZ: does a fragment the alpha test rejects still
 * write depth on the R200? (2026-12-01. Background: DevilutionX's black
 * half-tile triangles of 2026-11-28 were in null-card dumps only -- r200sim
 * wrote depth before the alpha test, fixed then; GL puts the alpha test
 * before the depth write, and Mesa's r200 driver sets it as RadeonGL does.
 * This asks the card itself.)
 *
 * Per case: depth test LESS, the depth buffer cleared to 1, the colour to
 * black; a NEAR quad (z -0.5) whose fragments the alpha test rejects
 * (GREATER 0.5, alpha 0), then a FAR green quad (z +0.5) over the same
 * pixels. The centre pixel read back: green -- the rejected fragments wrote
 * no depth (right); black -- they did. Cases: the alpha from the colour,
 * from a texture (RGBA, alpha 0, GL_REPLACE), and from a texture with
 * GL_MODULATE.
 *
 * On the card 2026-12-01 (A4000D, RadeonGL 0.27): PASS x3. On the null card
 * it checks the simulator's order (test/host/r200sim.c, alpha test before
 * the depth write). PASS/FAIL per case; rc 0 / 10 / 20.
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>

static const char ver[] = "$VER: GLAlphaZ 0.1 (01.12.2026)";

#define W 320
#define H 240

static GLuint tex;
static int fails;

static void Quad(GLfloat z, GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    glColor4f(r, g, b, a);
    glBegin(GL_QUADS);
    glTexCoord2f(0.0f, 0.0f); glVertex3f(-0.5f, -0.5f, z);
    glTexCoord2f(1.0f, 0.0f); glVertex3f(0.5f, -0.5f, z);
    glTexCoord2f(1.0f, 1.0f); glVertex3f(0.5f, 0.5f, z);
    glTexCoord2f(0.0f, 1.0f); glVertex3f(-0.5f, 0.5f, z);
    glEnd();
}

/* mode 0: colour alpha; 1: texture alpha, REPLACE; 2: texture alpha, MODULATE */
static void Case(int mode, const char *name)
{
    GLubyte px[4];

    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    if (mode == 0)
    {
        glDisable(GL_TEXTURE_2D);
        Quad(-0.5f, 1.0f, 0.0f, 0.0f, 0.0f);    /* near, red, alpha 0: rejected */
    }
    else
    {
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, mode == 1 ? GL_REPLACE : GL_MODULATE);
        Quad(-0.5f, 1.0f, 1.0f, 1.0f, 1.0f);    /* near, the texture's alpha 0: rejected */
        glDisable(GL_TEXTURE_2D);
    }
    Quad(0.5f, 0.0f, 1.0f, 0.0f, 1.0f);         /* far, green, alpha 1 */
    glFinish();
    px[0] = px[1] = px[2] = px[3] = 0;
    glReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    Printf("%-34s centre %3ld %3ld %3ld: %s\n", (LONG) name, (LONG) px[0], (LONG) px[1], (LONG) px[2],
           (LONG) (px[1] > 128 && px[0] < 64 ? "PASS (no depth written)" : "FAIL (the rejected quad wrote depth)"));
    if (!(px[1] > 128 && px[0] < 64))
        fails++;
    mglSwitchDisplay();
}

int main(void)
{
    static GLubyte img[16 * 16 * 4];
    int i;

    (void) ver;
    if (!MiniGLOpen())
    {
        PutStr("GLAlphaZ: no minigl.library\n");
        return 20;
    }
    if (!mglCreateContext(0, 0, W, H))
    {
        PutStr("GLAlphaZ: no context\n");
        MiniGLClose();
        return 20;
    }
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(-1.0, 1.0, -1.0, 1.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    for (i = 0; i < 16 * 16; i++)       /* white, alpha 0 */
    {
        img[i * 4 + 0] = 255;
        img[i * 4 + 1] = 255;
        img[i * 4 + 2] = 255;
        img[i * 4 + 3] = 0;
    }
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, img);
    Case(0, "alpha from the colour");
    Case(1, "alpha from a texture (REPLACE)");
    Case(2, "alpha from a texture (MODULATE)");
    mglDeleteContext();
    MiniGLClose();
    PutStr(fails ? "GLAlphaZ: FAIL\n" : "GLAlphaZ: PASS\n");
    return fails ? 10 : 0;
}
