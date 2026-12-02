/*
 * gllistfix.c -- GLListFix: RadeonGL's display-list mends (lib/rgldlfix.c,
 * 2026-12-01, from PiStorm3D's review).
 *
 *   names    glNewList(0xFFFFFFFF) and (1 << 27), glGenLists(0x7FFFFFFF):
 *            GL_OUT_OF_MEMORY and nothing else (before: a write far past the
 *            table, a tiny table overrun, a doubling that never ends)
 *   quadric  gluSphere(q) recorded, gluDeleteQuadric(q): the next
 *            gluNewQuadric must not get q's block back while the list may
 *            use it; the list replayed in line mode (the call fallback)
 *   lists    glGenLists, glNewList/glEndList, glIsList, glCallList,
 *            glDeleteLists as before
 *
 * SAFE leaves out "names" (an old library would write past its table or
 * never return): the control run. Prints PASS/FAIL per case; rc 0, 10 on a
 * FAIL, 20 when it cannot run. -noixemul, 68020.
 */

#include <exec/types.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>

static const char ver[] = "$VER: GLListFix 0.1 (01.12.2026)";

static int fails = 0;

static void Check(const char *what, int ok)
{
    Printf("%-52s %s\n", (LONG) what, (LONG) (ok ? "PASS" : "FAIL"));
    if (!ok)
        fails++;
}

static void Names(void)
{
    GLenum e;
    GLuint first;

    while (glGetError() != GL_NO_ERROR)
        ;
    glNewList(0xFFFFFFFFUL, GL_COMPILE);
    e = glGetError();
    Check("glNewList(0xFFFFFFFF): GL_OUT_OF_MEMORY", e == GL_OUT_OF_MEMORY);
    glEndList();                        /* (no list being made: an error, ignored) */
    (void) glGetError();
    glNewList(1UL << 27, GL_COMPILE);
    e = glGetError();
    Check("glNewList(1 << 27): GL_OUT_OF_MEMORY", e == GL_OUT_OF_MEMORY);
    glEndList();
    (void) glGetError();
    first = glGenLists(0x7FFFFFFF);
    e = glGetError();
    Check("glGenLists(0x7FFFFFFF): 0 and GL_OUT_OF_MEMORY", first == 0 && e == GL_OUT_OF_MEMORY);
}

static void Quadric(void)
{
    GLUquadricObj *q;
    GLUquadricObj *q2;

    q = gluNewQuadric();
    if (q == NULL)
    {
        Check("gluNewQuadric", 0);
        return;
    }
    glNewList(1, GL_COMPILE);
    gluSphere(q, 1.0, 8, 6);
    glEndList();
    gluDeleteQuadric(q);
    q2 = gluNewQuadric();
    Check("a deleted quadric a list records is not handed out again", q2 != NULL && q2 != q);
    if (q2 != NULL)
        gluQuadricDrawStyle(q2, GLU_POINT);
    /* the replay through the calls: line mode */
    glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    glCallList(1);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glCallList(1);
    mglSwitchDisplay();
    Check("the list replayed (line mode and fill), no GL error", glGetError() == GL_NO_ERROR);
    if (q2 != NULL)
        gluDeleteQuadric(q2);
}

static void Lists(void)
{
    GLuint b;

    b = glGenLists(3);
    Check("glGenLists(3) gives names", b != 0);
    glNewList(b + 1, GL_COMPILE);
    glBegin(GL_TRIANGLES);
    glVertex3f(0.0f, 0.0f, 0.0f);
    glVertex3f(1.0f, 0.0f, 0.0f);
    glVertex3f(0.0f, 1.0f, 0.0f);
    glEnd();
    glEndList();
    Check("glIsList after glNewList/glEndList", glIsList(b + 1) == GL_TRUE);
    glCallList(b + 1);
    glDeleteLists(b, 3);
    Check("glIsList after glDeleteLists", glIsList(b + 1) == GL_FALSE);
    Check("no GL error", glGetError() == GL_NO_ERROR);
}

int main(int argc, char **argv)
{
    BOOL safe;

    (void) ver;
    safe = (BOOL) (argc > 1 && (argv[1][0] == 'S' || argv[1][0] == 's'));
    if (!MiniGLOpen())
    {
        PutStr("GLListFix: no minigl.library\n");
        return 20;
    }
    if (!mglCreateContext(0, 0, 320, 240))
    {
        PutStr("GLListFix: no context\n");
        MiniGLClose();
        return 20;
    }
    if (!safe)
        Names();
    Quadric();
    Lists();
    mglDeleteContext();
    MiniGLClose();
    PutStr(fails ? "GLListFix: FAIL\n" : "GLListFix: PASS\n");
    return fails ? 10 : 0;
}
