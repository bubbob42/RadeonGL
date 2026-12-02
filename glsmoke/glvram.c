/*
 * glvram.c -- GLVram: the card running out of video memory is told
 * (RadeonGL lib/rglread.c + rglport.c, 2026-12-02; docs/concept-vram-2026-12.md).
 *
 * A context on a screen of its own (a game) uploads TEXTURES textures of
 * 512 x 512 (default 24), drawing one frame after each; with a small texture
 * heap (a test sets RadeonGLHeapMax=4) some do not fit. Checks:
 *
 *   oom     some uploads report GL_OUT_OF_MEMORY (the heap really filled)
 *   port    the public port (version 2) counts them: rp_Refused, the last
 *           program's name, and this context's entry (rc_Refused the same,
 *           rc_Heap the heap's size)
 *
 * The log's line at the first refusal ("video memory full at frame") and
 * the count at the end are checked by the test script (Search). Exit 0 on
 * PASS, 10 on FAIL, 20 when it cannot run. C89, -noixemul.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/ports.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>
#include <stdio.h>

#include "../lib/rglport.h"

static const char ver[] = "$VER: GLVram 0.1 (02.12.2026)";

#define W 320
#define H 240
#define TS 512
#define TEMPLATE "TEXTURES/N"

GLcontext mini_CurrentContext;     /* the SDK's macros draw with it */
static int fails;

static void Check(const char *what, BOOL ok, const char *detail)
{
    Printf("%-5s %s  %s\n", (LONG) what, (LONG) (ok ? "PASS" : "FAIL"), (LONG) detail);
    if (!ok)
        fails++;
}

int main(void)
{
    struct RDArgs *rda;
    LONG args[1];
    LONG ntex;
    GLcontext ctx;
    GLuint ids[64];
    UBYTE *buf;
    struct RglPort *rp;
    ULONG refused, nctx, mine, heap, i, oom, other;
    char by[24], d[96];
    GLenum e;
    int rc;

    (void) ver;
    args[0] = 0;
    rda = ReadArgs((STRPTR) TEMPLATE, args, NULL);
    ntex = (rda != NULL && args[0] != 0) ? *(LONG *) args[0] : 24;
    if (rda != NULL)
        FreeArgs(rda);
    if (ntex < 1 || ntex > 64)
        ntex = 24;
    buf = (UBYTE *) AllocVec(TS * TS * 4, MEMF_ANY);
    if (buf == NULL)
        return 20;
    for (i = 0; i < TS * TS * 4; i++)
        buf[i] = (UBYTE) (i * 7);
    if (!MiniGLOpen())
    {
        FreeVec(buf);
        PutStr("GLVram: no minigl.library\n");
        return 20;
    }
    rc = 20;
    ctx = mglCreateContext(0, 0, W, H);
    if (ctx == NULL)
    {
        PutStr("GLVram: no context\n");
        goto out;
    }
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0.0, (GLdouble) W, (GLdouble) H, 0.0, -1.0, 1.0);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_TEXTURE_2D);
    glGenTextures((GLsizei) ntex, ids);
    oom = 0;
    other = 0;
    for (i = 0; i < (ULONG) ntex; i++)
    {
        (void) glGetError();
        glBindTexture(GL_TEXTURE_2D, ids[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, TS, TS, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
        e = glGetError();
        if (e == GL_OUT_OF_MEMORY)
            oom++;
        else if (e != GL_NO_ERROR)
            other++;
        glClear(GL_COLOR_BUFFER_BIT);
        glBegin(GL_QUADS);
        glTexCoord2f(0.0f, 0.0f); glVertex2f(10.0f, 10.0f);
        glTexCoord2f(1.0f, 0.0f); glVertex2f(310.0f, 10.0f);
        glTexCoord2f(1.0f, 1.0f); glVertex2f(310.0f, 230.0f);
        glTexCoord2f(0.0f, 1.0f); glVertex2f(10.0f, 230.0f);
        glEnd();
        mglSwitchDisplay();
    }
    sprintf(d, "%lu of %ld uploads GL_OUT_OF_MEMORY, other errors %lu", (unsigned long) oom, (long) ntex,
            (unsigned long) other);
    Check("oom", oom > 0 && other == 0, d);

    /* one more frame: the refusals of the last upload are seen at its end */
    mglSwitchDisplay();
    refused = nctx = mine = heap = 0;
    by[0] = 0;
    Forbid();
    rp = (struct RglPort *) FindPort((STRPTR) RGLPORT_NAME);
    if (rp != NULL && rp->rp_Version >= 2 && rp->rp_Size >= sizeof(struct RglPort))
    {
        refused = rp->rp_Refused;
        for (i = 0; i < sizeof(by) - 1 && rp->rp_RefusedBy[i] != 0; i++)
            by[i] = rp->rp_RefusedBy[i];
        by[i] = 0;
        nctx = rp->rp_NCtx;
        for (i = 0; i < nctx && i < RGLPORT_MAXCTX; i++)
            if (rp->rp_Ctx[i].rc_Kind == 0)
            {
                mine = rp->rp_Ctx[i].rc_Refused;
                heap = rp->rp_Ctx[i].rc_Heap;
            }
    }
    Permit();
    sprintf(d, "rp_Refused %lu (by \"%s\"), its entry %lu, heap %lu KB", (unsigned long) refused, by,
            (unsigned long) mine, (unsigned long) (heap >> 10));
    Check("port", refused == oom && mine == oom && by[0] != 0 && heap != 0, d);

    rc = fails ? 10 : 0;
    Printf("GLVram: %s\n", (LONG) (fails ? "FAIL" : "PASS"));
    mglDeleteContext();
out:
    MiniGLClose();
    FreeVec(buf);
    return rc;
}
