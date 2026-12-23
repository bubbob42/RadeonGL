/*
 * rgldlfix.c -- two display-list faults (2026-12-01, from PiStorm3D's
 * review of its port of rgldlist.c), mended from outside:
 *
 *   - Names past what a table can hold. rgldlist.c's Grow doubled its size
 *     until it covered the name: for 2^31 and up the doubling never ended
 *     (it wraps to 0), from 2^27 the size in bytes wrapped (a tiny
 *     AllocVec, then CopyMem past it), and glNewList(0xFFFFFFFF) asked for
 *     list + 1 = 0 names, which "fit", and wrote list[0xFFFFFFFF]. GL allows
 *     every name; a program that uses a pointer as one meets them. Here
 *     glNewList with a name of 2^20 or more, and glGenLists of 2^20 names or
 *     more, report GL_OUT_OF_MEMORY (as a table that cannot grow does) and
 *     go no further.
 *   - A quadric deleted while a list records it. Lists keep a quadric by its
 *     pointer (gluSphere(q) inside glNewList); gluDeleteQuadric freed it,
 *     and a replay that falls back to the calls (inside glBegin, inside the
 *     program's own lock, a polygon mode other than fill) used the freed
 *     block -- likely the next gluNewQuadric's by then. Now a quadric
 *     deleted while its task's context has lists is kept until the
 *     context's lists go (Rgldl_Free: the context ends): a few dozen bytes
 *     each, for a call programs make rarely.
 *
 * Linked last (Makefile LIB_LAST): rgldlist.c and rglcompat.c differ in the
 * four functions' names alone (RglHook_GLNewList, RglHook_GLGenLists,
 * RglHook_GLUDeleteQuadric, Rgldl_FreeBase), so their objects and
 * everything behind them keep their bytes.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglprog.h"
#include "rglint.h"
#include "core.h"

#define DL_NAMES    (1UL << 20)     /* the most names a context's table holds */

/* rgldlist.c's and rglcompat.c's bodies, renamed */
void RglHook_GLNewList(GLcontext context, GLuint list, GLenum mode);
GLuint RglHook_GLGenLists(GLcontext context, GLsizei range);
void RglHook_GLUDeleteQuadric(GLUquadricObj *q);
void Rgldl_FreeBase(struct Rgl *r);

/* (2026-12-23: rgl31.c's Hook_GLNewList calls it, then puts its own recorders in) */
void FixHook_GLNewList(GLcontext context, GLuint list, GLenum mode)
{
    if (context != NULL && list >= DL_NAMES)
    {
        Core_Error((struct Core *) context, GL_OUT_OF_MEMORY);
        return;
    }
    RglHook_GLNewList(context, list, mode);
}

GLuint Hook_GLGenLists(GLcontext context, GLsizei range)
{
    if (context != NULL && range > 0 && (ULONG) range >= DL_NAMES)
    {
        Core_Error((struct Core *) context, GL_OUT_OF_MEMORY);
        return 0;
    }
    return RglHook_GLGenLists(context, range);
}

/* --- quadrics a list may still use ------------------------------------------------------- */

struct Kept
{
    struct Kept *next;
    struct Rgl *owner;          /* the context whose lists may use it */
    GLUquadricObj *q;
};

static struct Kept *kept = NULL;

/* the calling task's context (GLU calls carry none) */
static struct Rgl *TaskContext(void)
{
    MGLDispatchTable *t;

    t = Shell_TaskTable();
    if (t != NULL && t->currentContext != NULL)
        return (struct Rgl *) *t->currentContext;
    return (struct Rgl *) Rgl_CurrentContext;
}

void Hook_GLUDeleteQuadric(GLUquadricObj *q)
{
    struct Rgl *r;
    struct Kept *k;

    if (q == NULL)
        return;
    r = TaskContext();
    if (r != NULL && r->dl != NULL)
    {
        k = (struct Kept *) AllocVec(sizeof(*k), MEMF_ANY);
        if (k != NULL)
        {
            k->owner = r;
            k->q = q;
            Forbid();
            k->next = kept;
            kept = k;
            Permit();
            return;             /* freed with the context's lists */
        }
    }
    RglHook_GLUDeleteQuadric(q);
}

/* rgl.c FreeRgl: the context's lists, then the quadrics they kept */
void Rgldl_Free(struct Rgl *r)
{
    struct Kept **pp;
    struct Kept *k;
    struct Kept *mine;

    RglProg_Free(r);                /* r200shaders: its vertex programs (rglprog.c) */
    Rgldl_FreeBase(r);
    mine = NULL;
    Forbid();
    for (pp = &kept; *pp != NULL; )
    {
        k = *pp;
        if (k->owner != r)
        {
            pp = &k->next;
            continue;
        }
        *pp = k->next;
        k->next = mine;
        mine = k;
    }
    Permit();
    while (mine != NULL)
    {
        k = mine;
        mine = k->next;
        RglHook_GLUDeleteQuadric(k->q);
        FreeVec(k);
    }
}
