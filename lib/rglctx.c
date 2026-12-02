/*
 * rglctx.c -- who may delete a context, and the contexts nobody can reach
 * any more (2026-12-01, from PiStorm3D's multi-context audit).
 *
 * rgl.c records the task that creates a context as its owner, and before
 * this its delete freed a context only for that task, its LibClose only
 * that task's contexts. A program whose contexts are made or deleted by
 * another of its tasks (a render subtask, an SDL-style thread, an exit
 * handler in another task) lost them that way: a delete from the other
 * task was refused without a word, and a context made by a task that never
 * opened the library itself (it used the main task's table, as the SDK
 * allows) was freed by no LibClose at all -- its screen or window and its
 * card memory stayed until a reboot.
 *
 * Now:
 *   - a delete frees any context in the library's list, from whichever task
 *     it comes: that task takes the context over first, then rgl.c's body
 *     runs as before. With a dispatch table for every task (shell.c, W3) the
 *     context a call carries comes from the caller's own table, and the
 *     list keeps stale pointers out. (Before W3 one table served everyone,
 *     and a second program's delete freed the first one's context through
 *     the shared current context -- the audit of 2026-11-03 that brought
 *     the owner test in. The shared table is still what a task gets beyond
 *     32 openers, or when its 1.2 KB copy cannot be allocated; two programs
 *     both in that state could delete each other's contexts again.)
 *   - when the last client closes the library, the contexts still in the
 *     list are freed too: nobody can draw with them any more.
 *
 * A file of its own, linked LAST (Makefile LIB_LAST), as rglsmooth.c and
 * rglss.c are: rgl.c differs in the two functions' names alone
 * (Rgl_DeleteContextBase, Back_ClientGoneBase), so rgl.o and everything
 * behind it keep their bytes.
 */

#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/libraries.h>
#include <proto/exec.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglint.h"
#include "backend.h"

extern struct ExecBase *SysBase;

/* rgl.c's bodies, renamed */
void Rgl_DeleteContextBase(GLcontext context);
void Back_ClientGoneBase(struct Task *task);

/* rglread.c's Hook_MGLDeleteContext calls this */
void Rgl_DeleteContext(GLcontext context)
{
    struct Rgl *r;
    struct Rgl *p;

    r = (struct Rgl *) context;
    if (r != NULL)
    {
        Forbid();
        for (p = rgl_list; p != NULL && p != r; p = p->next)
            ;
        if (p != NULL)
            r->owner = FindTask(NULL);  /* the deleting task takes it over */
        Permit();
    }
    Rgl_DeleteContextBase(context);
}

/* this library's own base: the minigl.library node with our IdString (an
 * older minigl.library may still be in the list, waiting to be expunged) */
static struct Library *OwnBase(void)
{
    struct Node *n;

    for (n = SysBase->LibList.lh_Head; n->ln_Succ != NULL; n = n->ln_Succ)
        if (((struct Library *) n)->lib_IdString == (APTR) Back_IdString)
            return (struct Library *) n;
    return NULL;
}

/* shell.c's LibClose, the task's last close, under Forbid: its contexts as
 * before; and with the library's last open going, every context left */
void Back_ClientGone(struct Task *task)
{
    struct Library *base;
    struct Rgl *r;

    Back_ClientGoneBase(task);
    Prio_Reset();
    if (rgl_list == NULL)
        return;
    base = OwnBase();
    if (base == NULL || base->lib_OpenCnt > 1)
        return;                         /* (LibClose counts this close down after) */
    for (r = rgl_list; r != NULL; r = r->next)
        r->owner = task;
    Back_ClientGoneBase(task);
    Prio_Reset();
}
