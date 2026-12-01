/*
 * glctxtask.c -- GLCtxTask: contexts made and deleted by different tasks of
 * one program (RadeonGL lib/rglctx.c, 2026-12-01, from PiStorm3D's
 * multi-context audit).
 *
 * The program's main task opens minigl.library; a subtask that never opens
 * it calls mglCreateContext through the main task's table (the SDK's
 * MiniGLDispatch, which the whole program shares) and ends. Three cases:
 *
 *   own      the main task creates and deletes (the control; it also
 *            measures what one context holds)
 *   delete   the subtask creates, the main task deletes -- before rglctx.c
 *            the delete was refused (the owner was the subtask) and the
 *            context stayed
 *   close    the subtask creates, the main task closes the library without
 *            a delete -- before rglctx.c no LibClose freed it (its creator
 *            never opened the library): it stayed until a reboot
 *
 * A context that stays holds its memory: free memory (AvailMem) is counted
 * before and after each case. RadeonGL's port counts only contexts on a
 * Radeon, not the null card's (FS-UAE), so the memory decides: a case FAILs
 * when more than half a context's memory is missing afterwards. Exit 0 on
 * PASS, 10 on FAIL, 20 when it cannot run. The library from LIBS: (a test
 * assigns its drawer). C89, -noixemul.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/minigl.h>

static const char ver[] = "$VER: GLCtxTask 0.2 (01.12.2026)";

#define W 320
#define H 240

static struct Task *main_task;
static volatile LONG sub_made;          /* the subtask's mglCreateContext result */

/* free memory, after a moment for what was just freed */
static LONG Free(void)
{
    Delay(10);
    return (LONG) AvailMem(MEMF_ANY);
}

/* the subtask: one context through the main task's table, then it ends */
static void SubEntry(void)
{
    sub_made = mglCreateContext(0, 0, W, H) ? 1 : 0;
    Forbid();                           /* the signal and the end in one go */
    Signal(main_task, SIGBREAKF_CTRL_F);
}

static BOOL SubCreate(void)
{
    struct Process *p;

    sub_made = -1;
    SetSignal(0, SIGBREAKF_CTRL_F);
    p = CreateNewProcTags(NP_Entry, (ULONG) SubEntry, NP_Name, (ULONG) "GLCtxTask sub",
                          NP_StackSize, 32768, NP_Output, Output(), NP_CloseOutput, FALSE,
                          TAG_DONE);
    if (p == NULL)
        return FALSE;
    Wait(SIGBREAKF_CTRL_F);
    return (BOOL) (sub_made == 1);
}

/* PASS when no more than half a context's memory is missing */
static int Report(const char *name, LONG before, LONG after, LONG ctx)
{
    LONG lost;

    lost = before - after;
    Printf("%-7s free %ld -> %ld, %ld bytes missing (a context: %ld): %s\n",
           (LONG) name, before, after, lost, ctx,
           (LONG) (lost <= ctx / 2 ? "PASS" : "FAIL"));
    return (lost <= ctx / 2) ? 0 : 1;
}

int main(void)
{
    LONG before;
    LONG with;
    LONG ctx;
    int fails;

    main_task = FindTask(NULL);
    fails = 0;
    if (!MiniGLOpen())
    {
        PutStr("GLCtxTask: no minigl.library\n");
        return 20;
    }

    /* own: the control, and what one context holds */
    if (!mglCreateContext(0, 0, W, H))  /* once to warm up (the library's first allocations) */
    {
        PutStr("GLCtxTask: own: no context\n");
        MiniGLClose();
        return 20;
    }
    mglDeleteContext();
    before = Free();
    if (!mglCreateContext(0, 0, W, H))
    {
        PutStr("GLCtxTask: own: no context\n");
        MiniGLClose();
        return 20;
    }
    with = Free();
    ctx = before - with;
    mglDeleteContext();
    if (ctx < 4096)
    {
        Printf("GLCtxTask: a context holds only %ld bytes: memory cannot tell\n", ctx);
        MiniGLClose();
        return 20;
    }
    fails += Report("own", before, Free(), ctx);

    /* delete: the subtask creates, the main task deletes */
    before = Free();
    if (!SubCreate())
    {
        PutStr("GLCtxTask: delete: the subtask made no context\n");
        MiniGLClose();
        return 20;
    }
    mglDeleteContext();
    fails += Report("delete", before, Free(), ctx);

    /* close: the subtask creates, the main task closes without a delete
     * (before: with the library open, its task table included -- it goes
     * with the close, so it counts for the library) */
    before = Free();
    if (!SubCreate())
    {
        PutStr("GLCtxTask: close: the subtask made no context\n");
        MiniGLClose();
        return 20;
    }
    MiniGLClose();
    fails += Report("close", before, Free(), ctx);

    PutStr(fails ? "GLCtxTask: FAIL\n" : "GLCtxTask: PASS\n");
    (void) ver;
    return fails ? 10 : 0;
}
