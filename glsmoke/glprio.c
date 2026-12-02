/*
 * glprio.c -- GLPrio: a game on a screen of its own has the Radeon to itself
 * (RadeonGL lib/rglread.c, 2026-12-02; docs/concept-own-screen-priority-2026-12.md).
 *
 * Two tasks of one program play two programs:
 *
 *   the game     a subprocess: a context on a screen of its own
 *                (mglCreateContext), then one more context of its own (a
 *                bitmap), which must be allowed (the game's own program)
 *   the other    the main task: a bitmap context made BEFORE the game
 *                (HELD while the game lives) and one asked for DURING it
 *                (REFUSED), like a Herald card
 *
 * Checks, in order:
 *   port    the public port "RadeonGL" counts one game (rp_ScreenContexts)
 *   refuse  a new bitmap context of the other task: NULL
 *   held    the held context's mglSwitchDisplay: GL_INVALID_OPERATION
 *   read    its glReadPixels: GL_INVALID_OPERATION
 *   own     the game's own bitmap context: made
 *   after   the game gone: the port counts 0, a new bitmap context is made,
 *           the old one draws again (no error)
 *
 * On the null card (FS-UAE) the rule and the port count a null card's
 * screen context as a game only with RadeonGLPrioNull=1 (the test sets it);
 * a test also sets RadeonGLCard=n for the bitmap contexts. Both tasks call
 * through the main task's table (the subprocess never opens the library), so
 * a context is made current by the table's currentContext, as the SDK's calls
 * pass *MiniGLDispatch->currentContext. Exit 0 on PASS,
 * 10 on FAIL, 20 when it cannot run. C89, -noixemul.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <exec/ports.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <graphics/gfx.h>
#include <intuition/screens.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/minigl.h>
#include <stdio.h>

#include "../lib/rglport.h"

static const char ver[] = "$VER: GLPrio 0.1 (02.12.2026)";

#define W 320
#define H 240
#define SIG_GO   SIGBREAKF_CTRL_E
#define SIG_DONE SIGBREAKF_CTRL_F

GLcontext mini_CurrentContext;     /* the SDK's macros draw with it */
static struct Task *main_task;
static struct Task *game_task;
static volatile LONG game_made;     /* the game's screen context made */
static volatile LONG game_own;      /* its own bitmap context made */
static volatile LONG game_ended;
static struct BitMap *game_bm;
static int fails;

static void Check(const char *what, BOOL ok, const char *detail)
{
    Printf("%-7s %s  %s\n", (LONG) what, (LONG) (ok ? "PASS" : "FAIL"), (LONG) detail);
    if (!ok)
        fails++;
}

/* MiniGL deletes the current context: make c current first */
static void Del(GLcontext c)
{
    *MiniGLDispatch->currentContext = c;   /* the calls pass the table's current context */
    mglDeleteContext();
}

static LONG PortGames(void)
{
    struct RglPort *rp;
    LONG n;

    n = -1;
    Forbid();
    rp = (struct RglPort *) FindPort((STRPTR) RGLPORT_NAME);
    if (rp != NULL)
        n = (LONG) rp->rp_ScreenContexts;
    Permit();
    return n;
}

/* the game: a screen of its own, one bitmap context of its own, then it
 * waits for the main task's word, deletes both and ends */
static void GameEntry(void)
{
    GLcontext g, b;

    b = NULL;
    g = mglCreateContext(0, 0, W, H);
    game_made = (g != NULL) ? 1 : 0;
    if (g != NULL && game_bm != NULL)
    {
        b = mglCreateContextFromBitMap(game_bm);
        game_own = (b != NULL) ? 1 : 0;
    }
    Signal(main_task, SIG_DONE);
    Wait(SIG_GO);
    if (b != NULL)
        Del(b);
    if (g != NULL)
        Del(g);
    Forbid();
    game_ended = 1;
    Signal(main_task, SIG_DONE);
}

static struct BitMap *NewBm(struct Screen *wb)
{
    return AllocBitMap(64, 64, GetBitMapAttr(wb->RastPort.BitMap, BMA_DEPTH), BMF_CLEAR,
                       wb->RastPort.BitMap);
}

/* one frame on c: clear, show; the GL error afterwards */
static GLenum Frame(GLcontext c)
{
    *MiniGLDispatch->currentContext = c;   /* the calls pass the table's current context */
    (void) glGetError();
    glClearColor(0.2f, 0.4f, 0.6f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    mglSwitchDisplay();
    return glGetError();
}

int main(void)
{
    struct Screen *wb;
    struct BitMap *bm0, *bm1;
    GLcontext held, late;
    struct Process *p;
    GLenum e;
    GLubyte px[4];
    LONG n;
    char d[64];
    int rc;

    (void) ver;
    rc = 20;
    bm0 = bm1 = NULL;
    held = late = NULL;
    main_task = FindTask(NULL);
    if (!MiniGLOpen())
    {
        PutStr("GLPrio: no minigl.library\n");
        return 20;
    }
    wb = LockPubScreen(NULL);
    if (wb == NULL)
        goto out;
    bm0 = NewBm(wb);
    bm1 = NewBm(wb);
    game_bm = NewBm(wb);
    UnlockPubScreen(NULL, wb);
    if (bm0 == NULL || bm1 == NULL || game_bm == NULL)
    {
        PutStr("GLPrio: no bitmaps\n");
        goto out;
    }

    /* the other program's context, made before the game */
    held = mglCreateContextFromBitMap(bm0);
    if (held == NULL)
    {
        PutStr("GLPrio: no bitmap context before the game (RadeonGLCard=n on the null card?)\n");
        goto out;
    }
    Check("before", Frame(held) == GL_NO_ERROR, "the bitmap context draws before the game");

    /* the game */
    SetSignal(0, SIG_DONE);
    p = CreateNewProcTags(NP_Entry, (ULONG) GameEntry, NP_Name, (ULONG) "GLPrio game",
                          NP_StackSize, 16384, TAG_DONE);
    if (p == NULL)
    {
        PutStr("GLPrio: no game process\n");
        goto out;
    }
    game_task = (struct Task *) p;
    Wait(SIG_DONE);
    if (!game_made)
    {
        PutStr("GLPrio: the game's screen context was not made\n");
        Signal(game_task, SIG_GO);
        Wait(SIG_DONE);
        goto out;
    }

    n = PortGames();
    sprintf(d, "rp_ScreenContexts %ld (1 expected)", (long) n);
    Check("port", n == 1, d);

    late = mglCreateContextFromBitMap(bm1);
    Check("refuse", late == NULL, "a new bitmap context of another task while the game runs: NULL");
    if (late != NULL)
    {
        Del(late);
        late = NULL;
    }

    e = Frame(held);
    sprintf(d, "its mglSwitchDisplay: GL error 0x%lx (0x502 expected)", (unsigned long) e);
    Check("held", e == GL_INVALID_OPERATION, d);

    *MiniGLDispatch->currentContext = held;
    (void) glGetError();
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    e = glGetError();
    sprintf(d, "its glReadPixels: GL error 0x%lx (0x502 expected)", (unsigned long) e);
    Check("read", e == GL_INVALID_OPERATION, d);

    Check("own", game_own != 0, "the game's own bitmap context is made");

    /* the game ends */
    Signal(game_task, SIG_GO);
    Wait(SIG_DONE);

    n = PortGames();
    late = mglCreateContextFromBitMap(bm1);
    e = Frame(held);
    sprintf(d, "port %ld, new context %s, held one draws: 0x%lx", (long) n,
            late != NULL ? "made" : "NULL", (unsigned long) e);
    Check("after", n == 0 && late != NULL && e == GL_NO_ERROR, d);

    rc = fails ? 10 : 0;
    Printf("GLPrio: %s\n", (LONG) (fails ? "FAIL" : "PASS"));
out:
    if (late != NULL)
        Del(late);
    if (held != NULL)
        Del(held);
    if (game_bm != NULL)
        FreeBitMap(game_bm);
    if (bm1 != NULL)
        FreeBitMap(bm1);
    if (bm0 != NULL)
        FreeBitMap(bm0);
    MiniGLClose();
    return rc;
}
