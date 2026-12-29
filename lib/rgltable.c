/*
 * rgltable.c -- hooks the task's dispatch table points at only while a
 * state needs them (2026-11-12): lit vertices, polygons not filled.
 *
 * A program calls every GL function through its task's own copy of the
 * table (lib/shell.c, W3). The library's own hooks (rgl.c) are what GLQuake
 * runs, and they stay exactly as they were: the 68060's caches punish both
 * moved hot code and calls into code linked far away (Makefile, rgllight.c;
 * MEASURED 2026-11-08: ...X wrappers in front of glEnable cost GLQuake 1.1%,
 * and on 2026-11-12 polymode's in front of glBegin/glEnd and the draws cost
 * it 1.2-1.7%). A state that needs other hooks points the table's slots
 * here while it lasts, and back when it ends. This file is linked last.
 *
 * Two groups of four slots:
 *
 *   LIT  glVertex4f/3fv, glNormal3f/3fv while the vertices carry a normal
 *        (c->vnorm: lighting, sphere maps). With lighting on, the hot vertex
 *        path (vtxfast.h, vertex.c Emit) sends every vertex its slow way --
 *        rgl.c's hook, Core_VertexBits, Emit's lit branch, EmitLit's staging
 *        buffer: ~6 us a vertex on the A4000D's 68060/50 (GLTron's explosion
 *        fragments, 3,600 lit vertices a frame). These keep the normal as
 *        bits (no FPU) and write the vertex straight into the open packet
 *        (src/core/vtxlit.h); what that cannot take goes to
 *        Core_VertexBits, w != 1 to the library's own hook. The stream is
 *        the same dword for dword.
 *   PM   glBegin, glEnd, glDrawElements, glDrawArrays while a polygon mode
 *        other than GL_FILL is set (c->pm_mask): the core's ...X calls
 *        (polymode.c), which draw such polygons as edges or points.
 *   SPLIT glDrawElements, glDrawArrays, glUnlockArrays while a lock past
 *        split_min is held (2026-12-04, rglsplit.c arms it): a draw the
 *        stream cannot hold goes in pieces (src/core/arraysplit.c); the
 *        unlock hands the slots back. Under PM the big draws stay as
 *        before; under VP the program's hooks go to the split draws.
 *
 * Which slots the table holds follows the core: texgen.c (vnorm) and
 * polymode.c (pm_mask) report every change through Core_SetStateHook once a
 * context is armed. Its first glLight/glLightModel/glMaterial/
 * glColorMaterial/glTexGeni (rgllight.c) or glPolygonMode (here) arms it: a
 * program that lights without any of those calls draws its lit vertices
 * the old way, correctly. A display list being made owns the table's slots
 * (rgldlist.c): its recorders call Rgltab_GLBegin/End, its end hands the
 * slots back. A task on the shared table (lib/shell.c) never gets these
 * hooks: the library's own draw a lit vertex right but slowly; polygon
 * mode needs the PM group, so such a task draws polygons filled. Every hook
 * here checks the state itself, so a second context of the same task in
 * another state still draws right through them.
 */

#include <exec/types.h>
#include <proto/exec.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglint.h"
#include "rgltable.h"
#include "core.h"
#include "vtxlit.h"

extern const MGLDispatchTable MiniGLDispatchTable;
#define LIB MiniGLDispatchTable     /* the library's own hooks */

#define FB(f) R2_FBITS(f)
#define FV(v, i) (((const ULONG *) (const void *) (v))[i])

/* after a call that takes an enum: remember who raised the first error
 * (as rgl.c's NOTE) */
#define NOTE(c, name, arg) \
    if ((c)->error != 0 && ((struct Rgl *) (c))->err_where == NULL) \
    { \
        ((struct Rgl *) (c))->err_where = name; \
        ((struct Rgl *) (c))->err_arg = (ULONG) (arg); \
    }

#define TAB_LIT     1UL
#define TAB_PM      2UL
#define TAB_VP      4UL             /* a vertex program runs (r200shaders, vprog.c) */
#define TAB_SPLIT   8UL             /* a lock past split_min (rglsplit.c, arraysplit.c) */
#define TAB_EBO     16UL            /* an element array buffer bound (rgl31.c, minigl 31's VBOs):
                                     * glDrawElements' indices are an offset into it */
#define TAB_X31     32UL            /* the logic op, the stipple or a clip plane on (core31.c):
                                     * each draw validates first and gets their registers
                                     * (Core31_Prep) */
#define TAB_UNKNOWN 0x80000000UL    /* a list's recorders changed slots */

/* --- LIT ---------------------------------------------------------------------- */

void Rgltab_LitVertex4f(GLcontext context, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
    struct Core *c;
    ULONG bx, by, bz;

    c = (struct Core *) context;
    if (c != NULL && FB(w) == 0x3f800000UL)
    {
        bx = FB(x);
        by = FB(y);
        bz = FB(z);
        CORE_VERTEX_LIT(c, bx, by, bz);     /* glVertex3f arrives here (w 1) */
    }
    else
        LIB.GLVertex4f(context, x, y, z, w);
}

void Rgltab_LitVertex3fv(GLcontext context, GLfloat *v)
{
    struct Core *c;
    ULONG bx, by, bz;

    if ((c = (struct Core *) context) == NULL)
        return;
    bx = FV(v, 0);
    by = FV(v, 1);
    bz = FV(v, 2);
    CORE_VERTEX_LIT(c, bx, by, bz);
}

/* glNormal: the bits, without the FPU (as rgl.c's hooks move vertices) */
void Rgltab_LitNormal3f(GLcontext context, GLfloat x, GLfloat y, GLfloat z)
{
    struct Core *c;

    if ((c = (struct Core *) context) == NULL)
        return;
    CORE_NORMAL_BITS(c, FB(x), FB(y), FB(z));
}

void Rgltab_LitNormal3fv(GLcontext context, GLfloat *n)
{
    struct Core *c;

    if ((c = (struct Core *) context) == NULL)
        return;
    CORE_NORMAL_BITS(c, FV(n, 0), FV(n, 1), FV(n, 2));
}

/* --- PM ----------------------------------------------------------------------- */

/* Also what a display list records for glBegin, so its replay and
 * GL_COMPILE_AND_EXECUTE send a running program or shader first, as the VP
 * hooks do (audit fcore-1, vcore-4, lib-4: they drew without it) */
void Rgltab_GLBegin(GLcontext context, GLenum mode)
{
    struct Core *c;

    if ((c = (struct Core *) context) == NULL)
        return;
    if (c->vp != NULL && VProg_Prepare(c))
        return;                     /* enabled but not valid: refused */
    Core_BeginX(c, mode);
    NOTE(c, "glBegin", mode);
}

void Rgltab_GLEnd(GLcontext context)
{
    if (context != NULL)
        Core_EndX((struct Core *) context);
}

static void Pm_GLDrawElements(GLcontext context, GLenum mode, GLsizei count, GLenum type,
                              const GLvoid *indices)
{
    struct Core *c;

    if ((c = (struct Core *) context) == NULL)
        return;
    Core_DrawElementsX(c, mode, count, type, indices);
    NOTE(c, "glDrawElements", type);
}

static void Pm_GLDrawArrays(GLcontext context, GLenum mode, GLint first, GLsizei count)
{
    struct Core *c;

    if ((c = (struct Core *) context) == NULL)
        return;
    Core_DrawArraysX(c, mode, first, count);
    NOTE(c, "glDrawArrays", mode);
}

/* --- SPLIT ---------------------------------------------------------------------- */


/* the lock went without our unlock (a context's second task, a list's
 * recorder): the slots back */
static ULONG SplitGone(struct Rgl *r)
{
    if (r->core.lock_count > 0)
        return 0;
    r->split_lock = 0;
    Rgltab_Sync(&r->core);
    return 1;
}

static void Split_DrawElements(struct Rgl *r, GLenum mode, GLsizei count, GLenum type,
                               const GLvoid *indices)
{
    if (!r->split_lock || SplitGone(r))
        RglHook_GLDrawElements((GLcontext) r, mode, count, type, indices);
    else
    {
        Core_DrawElementsSplit(&r->core, &r->split, mode, count, type, indices);
        NOTE(&r->core, "glDrawElements", type);
    }
}

static void Split_DrawArrays(struct Rgl *r, GLenum mode, GLint first, GLsizei count)
{
    if (!r->split_lock || SplitGone(r))
        LIB.GLDrawArrays((GLcontext) r, mode, first, count);
    else
    {
        Core_DrawArraysSplit(&r->core, &r->split, mode, first, count);
        NOTE(&r->core, "glDrawArrays", mode);
    }
}

static void Split_GLDrawElements(GLcontext context, GLenum mode, GLsizei count, GLenum type,
                                 const GLvoid *indices)
{
    if (context != NULL)
        Split_DrawElements((struct Rgl *) context, mode, count, type, indices);
}

static void Split_GLDrawArrays(GLcontext context, GLenum mode, GLint first, GLsizei count)
{
    if (context != NULL)
        Split_DrawArrays((struct Rgl *) context, mode, first, count);
}

static void Split_GLUnlockArrays(GLcontext context)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    LIB.GLUnlockArrays(context);
    if (r->split_lock && r->core.lock_count == 0)
    {
        r->split_lock = 0;
        Rgltab_Sync(&r->core);
    }
}

void Rgltab_SplitLock(struct Rgl *r, ULONG count)
{
    struct Core *c;

    c = &r->core;
    if (r->split_min == 0)
    {
        /* the context's first lock: from now on one compare a lock */
        r->split_min = V31_FirstLock(c);    /* Core_SplitMin, the table's glDrawElements */
        if (count <= r->split_min)
            return;
    }
    if (c->lock_count <= 0 || r->split_lock)
        return;                     /* refused, or held already */
    r->split_lock = 1;
    if (r->tab_armed)
        Rgltab_Sync(c);
    else
        Rgltab_Arm(c);              /* arms, then Sync */
}

/* --- VP ------------------------------------------------------------------------ */
/* 2026-12-03, r200shaders: while a vertex program or a fragment shader runs,
 * the draws send its state first (VProg_Prepare: SE_VAP_CNTL's program bit
 * after a clear, the code after a rebase, parameters that changed), then
 * go where they would go without it -- the PM hooks or the library's own */

static void Vp_GLBegin(GLcontext context, GLenum mode)
{
    struct Core *c;

    if ((c = (struct Core *) context) == NULL)
        return;
    if (c->pm_mask)
        Rgltab_GLBegin(context, mode);      /* prepares itself */
    else if (!VProg_Prepare(c))
        LIB.GLBegin(context, mode);
}

static void Vp_GLDrawElements(GLcontext context, GLenum mode, GLsizei count, GLenum type,
                              const GLvoid *indices)
{
    struct Core *c;

    if ((c = (struct Core *) context) == NULL)
        return;
    if (VProg_Prepare(c))
        return;                     /* enabled but not valid: refused */
    if (c->pm_mask)
        Pm_GLDrawElements(context, mode, count, type, indices);
    else if (((struct Rgl *) c)->split_lock)
        Split_DrawElements((struct Rgl *) c, mode, count, type, indices);
    else
        RglHook_GLDrawElements(context, mode, count, type, indices);
}

static void Vp_GLDrawArrays(GLcontext context, GLenum mode, GLint first, GLsizei count)
{
    struct Core *c;

    if ((c = (struct Core *) context) == NULL)
        return;
    if (VProg_Prepare(c))
        return;                     /* enabled but not valid: refused */
    if (c->pm_mask)
        Pm_GLDrawArrays(context, mode, first, count);
    else if (((struct Rgl *) c)->split_lock)
        Split_DrawArrays((struct Rgl *) c, mode, first, count);
    else
        LIB.GLDrawArrays(context, mode, first, count);
}

static void Vp_GLMultiDrawArrays(GLcontext context, GLenum mode, const GLint *first,
                                 const GLsizei *count, GLsizei primcount)
{
    struct Core *c;

    if ((c = (struct Core *) context) == NULL)
        return;
    if (VProg_Prepare(c))
        return;
    LIB.GLMultiDrawArrays(context, mode, first, count, primcount);
}

static void Vp_MGLDrawMultitexBuffer(GLcontext context, GLenum bsrc, GLenum bdst, GLenum env)
{
    struct Core *c;

    if ((c = (struct Core *) context) == NULL)
        return;
    if (VProg_Prepare(c))
        return;
    LIB.MGLDrawMultitexBuffer(context, bsrc, bdst, env);
}

/* the core's own drawing: a shader's first pass off around it, and the
 * program bit back after it (VProg_Quiet). Also what a display list records
 * for glClear (rgldlist.c), so a list's clear gets it too (audit fcore-1,
 * lib-4) */
void Rgltab_GLClear(GLcontext context, GLbitfield mask)
{
    struct Core *c;

    if ((c = (struct Core *) context) == NULL)
        return;
    if (c->vp == NULL)
    {
        LIB.GLClear(context, mask);
        return;
    }
    VProg_Quiet(c, 1);
    LIB.GLClear(context, mask);
    VProg_Quiet(c, 0);
}

/* mglSwitchDisplay likewise: the VP slot, and glutSwapBuffers (rglglut.c),
 * whose present went past it until 2026-12-27 */
void Rgltab_SwitchDisplay(GLcontext context)
{
    struct Core *c;

    if ((c = (struct Core *) context) == NULL)
        return;
    VProg_Quiet(c, 1);
    LIB.MGLSwitchDisplay(context);
    VProg_Quiet(c, 0);
}

/* (glCallList needs no hook: the replay prepares before each of the list's
 * draws, rgldlist.c) */

static ULONG Want(struct Core *c);

/* --- minigl 31's logic op, stipple and clip planes (TAB_X31): validate, their
 * registers, then on as the table would have sent the draw ------------------- */
static void X31_GLBegin(GLcontext context, GLenum mode)
{
    ULONG want;

    if (context == NULL)
        return;
    want = Want((struct Core *) context);
    V31_Prep((struct Rgl *) context, mode);
    if (want & TAB_VP)
        Vp_GLBegin(context, mode);
    else if (want & TAB_PM)
        Rgltab_GLBegin(context, mode);
    else
        LIB.GLBegin(context, mode);
}

/* glEnd: the draw, then Core31_Post (M9's matrix stack, the table's group) */
static void X31_GLEnd(GLcontext context)
{
    if (context == NULL)
        return;
    if (Want((struct Core *) context) & TAB_PM)
        Rgltab_GLEnd(context);
    else
        LIB.GLEnd(context);
    V31_Post((struct Rgl *) context);
}

static void X31_GLDrawArrays(GLcontext context, GLenum mode, GLint first, GLsizei count)
{
    ULONG want;

    if (context == NULL)
        return;
    want = Want((struct Core *) context);
    V31_Prep((struct Rgl *) context, mode);
    if (want & TAB_VP)
        Vp_GLDrawArrays(context, mode, first, count);
    else if (want & TAB_PM)
        Pm_GLDrawArrays(context, mode, first, count);
    else if (want & TAB_SPLIT)
        Split_GLDrawArrays(context, mode, first, count);
    else
        LIB.GLDrawArrays(context, mode, first, count);
    V31_Post((struct Rgl *) context);
}

static void X31_GLMultiDrawArrays(GLcontext context, GLenum mode, const GLint *first, const GLsizei *count,
                                  GLsizei primcount)
{
    ULONG want;

    if (context == NULL)
        return;
    want = Want((struct Core *) context);
    V31_Prep((struct Rgl *) context, mode);
    if (want & TAB_VP)
        Vp_GLMultiDrawArrays(context, mode, first, count, primcount);
    else
        LIB.GLMultiDrawArrays(context, mode, first, count, primcount);
    V31_Post((struct Rgl *) context);
}

static void X31_MGLDrawMultitexBuffer(GLcontext context, GLenum bsrc, GLenum bdst, GLenum env)
{
    ULONG want;

    if (context == NULL)
        return;
    want = Want((struct Core *) context);
    V31_Prep((struct Rgl *) context, GL_QUADS);
    if (want & TAB_VP)
        Vp_MGLDrawMultitexBuffer(context, bsrc, bdst, env);
    else
        LIB.MGLDrawMultitexBuffer(context, bsrc, bdst, env);
    V31_Post((struct Rgl *) context);
}

/* --- the table ------------------------------------------------------------------ */

/* The slots a list's recorders do not own (rgldlist.c): the array draws */
static void AimArrays(MGLDispatchTable *t, ULONG want)
{
    t->GLDrawElements = (want & TAB_EBO) ? V31_Ebo_GLDrawElements
                      : (want & TAB_X31) ? Rgltab_DrawElementsNoEbo
                      : (want & TAB_VP) ? Vp_GLDrawElements
                      : (want & TAB_PM) ? Pm_GLDrawElements
                      : (want & TAB_SPLIT) ? Split_GLDrawElements : RglHook_GLDrawElements;
    t->GLDrawArrays = (want & TAB_X31) ? X31_GLDrawArrays
                    : (want & TAB_VP) ? Vp_GLDrawArrays
                    : (want & TAB_PM) ? Pm_GLDrawArrays
                    : (want & TAB_SPLIT) ? Split_GLDrawArrays : LIB.GLDrawArrays;
    t->GLUnlockArrays = (want & TAB_SPLIT) ? Split_GLUnlockArrays : LIB.GLUnlockArrays;
    t->GLMultiDrawArrays = (want & TAB_X31) ? X31_GLMultiDrawArrays
                         : (want & TAB_VP) ? Vp_GLMultiDrawArrays : LIB.GLMultiDrawArrays;
    t->MGLDrawMultitexBuffer = (want & TAB_X31) ? X31_MGLDrawMultitexBuffer
                             : (want & TAB_VP) ? Vp_MGLDrawMultitexBuffer : LIB.MGLDrawMultitexBuffer;
}

static void Aim(MGLDispatchTable *t, ULONG want)
{
    BOOL lit;

    lit = (BOOL) ((want & TAB_LIT) != 0);
    t->GLVertex4f = lit ? Rgltab_LitVertex4f : LIB.GLVertex4f;
    t->GLVertex3fv = lit ? Rgltab_LitVertex3fv : LIB.GLVertex3fv;
    t->GLNormal3f = lit ? Rgltab_LitNormal3f : LIB.GLNormal3f;
    t->GLNormal3fv = lit ? Rgltab_LitNormal3fv : LIB.GLNormal3fv;
    t->GLBegin = (want & TAB_X31) ? X31_GLBegin
               : (want & TAB_VP) ? Vp_GLBegin : (want & TAB_PM) ? Rgltab_GLBegin : LIB.GLBegin;
    t->GLEnd = (want & TAB_X31) ? X31_GLEnd : (want & TAB_PM) ? Rgltab_GLEnd : LIB.GLEnd;
    t->GLClear = (want & TAB_VP) ? Rgltab_GLClear : LIB.GLClear;
    t->MGLSwitchDisplay = (want & TAB_VP) ? Rgltab_SwitchDisplay : LIB.MGLSwitchDisplay;
    AimArrays(t, want);
}

/* The groups one context needs: the VP group while a program or shader is
 * enabled -- it runs, or its draws are refused (audit lib-7) */
static ULONG Want(struct Core *c)
{
    return (c->vnorm ? TAB_LIT : 0UL) | (c->pm_mask ? TAB_PM : 0UL)
         | ((c->vp != NULL && (c->vp->enabled || c->vp->fs_enabled)) ? TAB_VP : 0UL)
         | (((struct Rgl *) c)->split_lock ? TAB_SPLIT : 0UL)
         | V31_Want((struct Rgl *) c);     /* TAB_EBO, TAB_X31 (rgl31.c) */
}

/* 2026-12-12, v31: the EBO group (M2) and the X31 group (M3) grew this
 * object; the pad makes what follows (cardflip.o on, CORE_FINAL's hot waits
 * among it) sit 0x400 bytes behind 0.61's places with tex13.o's 48 (M3, M5),
 * so it keeps its alignment to the 68060's cache lines. Resize it with
 * every change here: cardflip.o at 0.61's place + 0x400 (build/rgl/minigl.map) */
const unsigned char Rgltab_Pad31[16] = { 0x52 };    /* M4's GLEnd and posts: 188 -> 40 (tex13.c's pad); M9's V31_Aim call in Sync: 40 -> 28;
                                                    * the draw's mode for V31_Prep: 28 -> 8; glDrawElements called by name: 8 -> 16 */

/* rgl31.c's EBO draw, the offset made an address: on as AimArrays would
 * have sent it with no element buffer bound */
void Rgltab_DrawElementsNoEbo(GLcontext context, GLenum mode, GLsizei count, GLenum type,
                              const GLvoid *indices)
{
    ULONG want;

    if (context == NULL)
        return;
    want = Want((struct Core *) context);
    if (want & TAB_X31)
        V31_Prep((struct Rgl *) context, mode);
    if (want & TAB_VP)
        Vp_GLDrawElements(context, mode, count, type, indices);
    else if (want & TAB_PM)
        Pm_GLDrawElements(context, mode, count, type, indices);
    else if (want & TAB_SPLIT)
        Split_GLDrawElements(context, mode, count, type, indices);
    else
        RglHook_GLDrawElements(context, mode, count, type, indices);
    if (want & TAB_X31)
        V31_Post((struct Rgl *) context);
}

/* The groups a task's table must hold: every armed context drawing through
 * it -- one task, two windows (audit lib-6: the second context's state took
 * the first one's VP group away). The hooks check each context's state, so
 * the union draws right for all of them. skip: a context going. */
static ULONG TableWant(MGLDispatchTable *t, struct Rgl *self, struct Rgl *skip)
{
    struct Rgl *o;
    ULONG want;

    want = (self != NULL) ? Want(&self->core) : 0UL;
    Forbid();
    for (o = rgl_list; o != NULL; o = o->next)
        if (o != self && o != skip && o->tab_armed && o->tab_table == t)
            want |= Want(&o->core);
    Permit();
    return want;
}

/* every armed context of the table: what it holds now */
static void TableHolds(MGLDispatchTable *t, ULONG want)
{
    struct Rgl *o;

    Forbid();
    for (o = rgl_list; o != NULL; o = o->next)
        if (o->tab_armed && o->tab_table == t)
            o->tab_hooks = want;
    Permit();
}

/* Core_SetStateHook's function, and the first look when armed: the calling
 * task's table follows the state of the contexts drawing through it */
void Rgltab_Sync(struct Core *c)
{
    struct Rgl *r;
    MGLDispatchTable *t;
    ULONG want;
    BOOL rec;

    r = (struct Rgl *) c;
    t = Shell_TaskTable();
    if (t == NULL)
        return;                     /* the shared table: every task's */
    r->tab_table = t;
    want = TableWant(t, r, NULL);
    rec = Rgldl_Recording(r);
    if (!rec && want == r->tab_hooks)
        return;
    if (rec)
    {
        /* the recorders own the rest; Hook_GLEndList asks again */
        AimArrays(t, want);
        TableHolds(t, TAB_UNKNOWN);
        return;
    }
    Aim(t, want);
    V31_Aim(t, want);               /* minigl 31's vertex blending (rgl31.c) */
    TableHolds(t, want);
}

void Rgltab_Arm(struct Core *c)
{
    struct Rgl *r;

    r = (struct Rgl *) c;
    if (r->tab_armed)
        return;
    r->tab_armed = 1;
    Core_SetStateHook(Rgltab_Sync);
    Rgltab_Sync(c);
}

void Rgltab_PolygonMode(struct Core *c, ULONG face, ULONG mode)
{
    Rgltab_Arm(c);
    Core_PolygonModeX(c, face, mode);   /* a change of pm_mask: Sync */
}

void Rgltab_TableReset(struct Rgl *r)
{
    r->tab_hooks = TAB_UNKNOWN;
    if (r->tab_armed)
        Rgltab_Sync(&r->core);
}

void Rgltab_Free(struct Rgl *r)
{
    MGLDispatchTable *t;
    ULONG want;

    r->split_lock = 0;
    Core_SplitFree(&r->core, &r->split);
    t = r->tab_table;
    if (r->tab_hooks != 0 && t != NULL && Shell_TaskTable() == t)
    {
        /* what the task's other contexts still need (lib-6); a list being
         * made: Rgldl_Free swaps after this */
        want = TableWant(t, NULL, r);
        Aim(t, want);
        r->tab_armed = 0;
        TableHolds(t, want);
    }
    r->tab_armed = 0;
    r->tab_hooks = 0;
    r->tab_table = NULL;
}
