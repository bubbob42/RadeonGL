/*
 * rglcoord4.c -- glTexCoord2f and glMultiTexCoord2f set r to 0 and q to 1
 * (2026-12-23 r, 2026-12-29 q)
 *
 * rgl.c's hooks, GLQuake's every vertex, store s and t alone. That is GL's
 * rule as long as nothing reads r and q:
 *   r  a cube map's and a 3D texture's lookup. An earlier glTexCoord3f's r went
 *      on into it (GLBench tnl.blend.4.cube4)
 *   q  every texture's, once glTexCoord4f gave one (src/core/coord4.c)
 * So the task's table gets these hooks at the first glEnable of such a target
 * (V31_TexR) or at the first q (Slots), and keeps them to the context's end:
 * a glTexCoord4f, then a glTexCoord2f with nothing on that reads it, must
 * leave 0 and 1 for the next glEnable. A program with neither never has them.
 *
 * c->q_slots says which: TAB_R, rgltable.c's group, and TAB_Q beside it (no
 * group of its own: rgl31.c's Hook_GLDrawElements masks the groups in one
 * instruction less while they are eight). A task on the library's shared
 * table cannot have them: Slots says 0, and coord4.c divides by q at the call.
 *
 * Linked behind everything (Makefile RGL31_LAST). r's part came from rgl31.c,
 * a filler keeps its place.
 */
#include <exec/types.h>
#include <proto/exec.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglint.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "rgltable.h"

extern const MGLDispatchTable MiniGLDispatchTable;     /* rgl_dispatch.c */
#define LIB MiniGLDispatchTable
#define C ((struct Core *) context)

static void R_GLTexCoord2f(GLcontext context, GLfloat s, GLfloat t)
{
    LIB.GLTexCoord2f(context, s, t);
    if (context != NULL)
        C->cur_r[0] = 0.0f;
}

static void R_GLTexCoord2fv(GLcontext context, GLfloat *v)
{
    LIB.GLTexCoord2fv(context, v);
    if (context != NULL)
        C->cur_r[0] = 0.0f;
}

static void R_GLMultiTexCoord2fARB(GLcontext context, GLenum unit, GLfloat s, GLfloat t)
{
    LIB.GLMultiTexCoord2fARB(context, unit, s, t);
    if (context != NULL && unit - GL_TEXTURE0_ARB < CORE_UNITS)
        C->cur_r[unit - GL_TEXTURE0_ARB] = 0.0f;
}

static void R_GLMultiTexCoord2fvARB(GLcontext context, GLenum unit, GLfloat *v)
{
    LIB.GLMultiTexCoord2fvARB(context, unit, v);
    if (context != NULL && unit - GL_TEXTURE0_ARB < CORE_UNITS)
        C->cur_r[unit - GL_TEXTURE0_ARB] = 0.0f;
}

/* ... and q */
static void Q_GLTexCoord2f(GLcontext context, GLfloat s, GLfloat t)
{
    LIB.GLTexCoord2f(context, s, t);
    if (context != NULL)
    {
        C->cur_r[0] = 0.0f;
        C->cur_qx[0] = 0;
    }
}

static void Q_GLTexCoord2fv(GLcontext context, GLfloat *v)
{
    LIB.GLTexCoord2fv(context, v);
    if (context != NULL)
    {
        C->cur_r[0] = 0.0f;
        C->cur_qx[0] = 0;
    }
}

static void Q_GLMultiTexCoord2fARB(GLcontext context, GLenum unit, GLfloat s, GLfloat t)
{
    LIB.GLMultiTexCoord2fARB(context, unit, s, t);
    unit -= GL_TEXTURE0_ARB;
    if (context != NULL && unit < CORE_UNITS)
    {
        C->cur_r[unit] = 0.0f;
        C->cur_qx[unit] = 0;
    }
}

static void Q_GLMultiTexCoord2fvARB(GLcontext context, GLenum unit, GLfloat *v)
{
    LIB.GLMultiTexCoord2fvARB(context, unit, v);
    unit -= GL_TEXTURE0_ARB;
    if (context != NULL && unit < CORE_UNITS)
    {
        C->cur_r[unit] = 0.0f;
        C->cur_qx[unit] = 0;
    }
}

/* what a display list's glTexCoord2f and glMultiTexCoord2f run as (rgl31.c
 * V31_Replay), whatever the context */
APTR rgl_list_tc2f = (APTR) R_GLTexCoord2f;
APTR rgl_list_mtc2f = (APTR) R_GLMultiTexCoord2fARB;

/* a context that draws through t has had a q. (No walk until any had one) */
static BOOL TableQ(const MGLDispatchTable *t)
{
    const struct Rgl *o;
    BOOL yes;

    if (rgl_list_tc2f != (APTR) Q_GLTexCoord2f)
        return FALSE;
    yes = FALSE;
    Forbid();
    for (o = rgl_list; o != NULL; o = o->next)
        if (o->tab_table == t && (o->core.q_slots & TAB_Q))
            yes = TRUE;
    Permit();
    return yes;
}

/* rgl31.c AimOurs, at each switch of a program or shader where the table
 * needs them or has them */
void V31_AimRQ(MGLDispatchTable *t, ULONG want)
{
    if ((want & TAB_R) && TableQ(t))
    {
        t->GLTexCoord2f = Q_GLTexCoord2f;
        t->GLTexCoord2fv = Q_GLTexCoord2fv;
        t->GLMultiTexCoord2fARB = Q_GLMultiTexCoord2fARB;
        t->GLMultiTexCoord2fvARB = Q_GLMultiTexCoord2fvARB;
    }
    else if (want & TAB_R)
    {
        t->GLTexCoord2f = R_GLTexCoord2f;
        t->GLTexCoord2fv = R_GLTexCoord2fv;
        t->GLMultiTexCoord2fARB = R_GLMultiTexCoord2fARB;
        t->GLMultiTexCoord2fvARB = R_GLMultiTexCoord2fvARB;
    }
    else
    {
        t->GLTexCoord2f = LIB.GLTexCoord2f;
        t->GLTexCoord2fv = LIB.GLTexCoord2fv;
        t->GLMultiTexCoord2fARB = LIB.GLMultiTexCoord2fARB;
        t->GLMultiTexCoord2fvARB = LIB.GLMultiTexCoord2fvARB;
    }
}

/* One of the groups for good, into the table at once */
static void Ask(struct Core *c, ULONG tab)
{
    if ((c->q_slots & tab) == tab)
        return;
    c->q_slots |= tab;
    core31_tab_used = 1;                /* rgltable.c asks V31_Want from now on */
    if (((struct Rgl *) c)->tab_armed)
        Rgltab_TableReset((struct Rgl *) c);
    else
        Rgltab_Arm(c);
}

/* tex13.c Tex13_Enable, after every glEnable and glDisable of a cube map or a
 * 3D texture, the masks as they are now. Until 2026-12-27 a glDisable with
 * none ever on set the slots for good, too: 0.6 us a glTexCoord2f for a
 * program that only makes sure cube maps are off */
void V31_TexR(struct Core *c)
{
    if (c->cube_on == 0 && c->vol_on == 0)
        return;
    Ask(c, TAB_R);
}

/* coord4.c, a context's first q, inside glBegin and glEnd as well (nothing
 * goes out here). A list being made has the slots for its recorders: they
 * come with glEndList, until then the recorders run what V31_Replay says */
ULONG Coord4_Slots(struct Core *c)
{
    if (Shell_TaskTable() == NULL)
        return 0;
    rgl_list_tc2f = (APTR) Q_GLTexCoord2f;
    rgl_list_mtc2f = (APTR) Q_GLMultiTexCoord2fARB;
    Ask(c, TAB_R | TAB_Q);
    return 1;
}
