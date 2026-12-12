/*
 * rgl31.c -- minigl.library 31.0's slots 206-275 (docs/plan-v31-2026-12.md,
 * 2026-12-12). Linked behind everything (Makefile RGL31_LAST), so none of
 * this moves the code GLQuake runs; the stubs of the slots still without
 * code sit in the generated rgl_dispatch31.c, also linked last.
 */
#include <exec/types.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglint.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"

extern const MGLDispatchTable MiniGLDispatchTable;     /* rgl_dispatch.c */

/* --- 258 glDrawRangeElements (M0) ------------------------------------------
 * The range is a promise about the indices, nothing more: the call is
 * glDrawElements. It goes through the task's table, not straight to the
 * hook, so whatever the table points glDrawElements at right now (a display
 * list being recorded, a polygon mode, a vertex program, a big lock in
 * pieces: rgltable.c, rgldlist.c) sees this draw too. */
void Hook_GLDrawRangeElements(GLcontext context, GLenum mode, GLuint start, GLuint end,
                              GLsizei count, GLenum type, const GLvoid *indices)
{
    struct Rgl *r;
    MGLDispatchTable *t;

    r = (struct Rgl *) context;
    if (r == NULL)
        return;
    if (end < start || count < 0)
    {
        Core_Error(&r->core, GL_INVALID_VALUE);
        return;
    }
    t = Shell_TaskTable();
    if (t != NULL)
        t->GLDrawElements(context, mode, count, type, indices);
    else
        MiniGLDispatchTable.GLDrawElements(context, mode, count, type, indices);
}

/* --- The glGet slots: the names of minigl.library 31's features ------------
 * rgl31.c holds the five glGet slots; a name of the 31 slots is answered
 * here, every other one goes on to the hook that held the slot before
 * (renamed alone, so rgl.o, rglss.o and rglcompat.o keep their bytes). A
 * feature without code answers what a program must see to leave it alone:
 * 0 stencil and accumulation bits (GLBench reads 0 bits as "not offered"). */
static ULONG V31Query(struct Rgl *r, GLenum pname, float *v)
{
    (void) r;
    switch (pname)
    {
        case GL_STENCIL_BITS:
        case GL_ACCUM_RED_BITS:
        case GL_ACCUM_GREEN_BITS:
        case GL_ACCUM_BLUE_BITS:
        case GL_ACCUM_ALPHA_BITS:
            v[0] = 0.0f;
            return 1;
        /* glDrawRangeElements: the sizes it draws best at -- a lock's
         * vertices go through in pieces anyway (rglsplit.c) */
        case GL_MAX_ELEMENTS_VERTICES:
        case GL_MAX_ELEMENTS_INDICES:
            v[0] = 65536.0f;
            return 1;
    }
    return 0;
}

void Hook_GLGetFloatv(GLcontext context, GLenum pname, GLfloat *params)
{
    float v[16];
    ULONG n;
    ULONG i;

    if (context != NULL && params != NULL && (n = V31Query((struct Rgl *) context, pname, v)) != 0)
    {
        for (i = 0; i < n; i++)
            params[i] = v[i];
        return;
    }
    RglHook_GLGetFloatv(context, pname, params);
}

void Hook_GLGetIntegerv(GLcontext context, GLenum pname, GLint *params)
{
    float v[16];
    ULONG n;
    ULONG i;

    if (context != NULL && params != NULL && (n = V31Query((struct Rgl *) context, pname, v)) != 0)
    {
        for (i = 0; i < n; i++)
            params[i] = (GLint) Core_Floor(v[i] + 0.5f);
        return;
    }
    RglHook_GLGetIntegerv(context, pname, params);
}

void Hook_GLGetBooleanv(GLcontext context, GLenum pname, GLboolean *params)
{
    float v[16];
    ULONG n;
    ULONG i;

    if (context != NULL && params != NULL && (n = V31Query((struct Rgl *) context, pname, v)) != 0)
    {
        for (i = 0; i < n; i++)
            params[i] = (v[i] != 0.0f) ? GL_TRUE : GL_FALSE;
        return;
    }
    RglHook_GLGetBooleanv(context, pname, params);
}

void Hook_GLGetDoublev(GLcontext context, GLenum pname, GLdouble *params)
{
    float v[16];
    ULONG n;
    ULONG i;

    if (context != NULL && params != NULL && (n = V31Query((struct Rgl *) context, pname, v)) != 0)
    {
        for (i = 0; i < n; i++)
            params[i] = (GLdouble) v[i];
        return;
    }
    SsHook_GLGetDoublev(context, pname, params);
}

/* glGetString: the extension names of the 31 features come in here as
 * their milestones land; nothing yet */
const GLubyte *Hook_GLGetString(GLcontext context, GLenum name)
{
    return SsHook_GLGetString(context, name);
}

/* --- M1: texture parameters as floats and vectors, the palette's sub-table --
 * The core's part is core31.c. Like rgl.c's hooks, each notes the first GL
 * error with its call for the log. (Inside a display list these run at
 * once: rgldlist.c records the 29.1 calls only.) */
#define NOTE31(r, name, arg) \
    if ((r)->core.error != 0 && (r)->err_where == NULL) \
    { \
        (r)->err_where = (name); \
        (r)->err_arg = (ULONG) (arg); \
    }

void Hook_GLTexParameterf(GLcontext context, GLenum target, GLenum pname, GLfloat param)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_TexParameterf(&r->core, target, pname, param);
    NOTE31(r, "glTexParameterf", pname);
}

void Hook_GLTexParameterfv(GLcontext context, GLenum target, GLenum pname, const GLfloat *params)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_TexParameterfv(&r->core, target, pname, params);
    NOTE31(r, "glTexParameterfv", pname);
}

void Hook_GLTexParameteriv(GLcontext context, GLenum target, GLenum pname, const GLint *params)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_TexParameteriv(&r->core, target, pname, (const LONG *) params);
    NOTE31(r, "glTexParameteriv", pname);
}

void Hook_GLGetTexParameterfv(GLcontext context, GLenum target, GLenum pname, GLfloat *params)
{
    struct Rgl *r;
    float v[4];
    ULONG n;
    ULONG i;

    if ((r = (struct Rgl *) context) == NULL || params == NULL)
        return;
    n = Core31_GetTexParameter(&r->core, target, pname, v);
    for (i = 0; i < n; i++)
        params[i] = v[i];
    NOTE31(r, "glGetTexParameterfv", pname);
}

void Hook_GLGetTexParameteriv(GLcontext context, GLenum target, GLenum pname, GLint *params)
{
    struct Rgl *r;
    float v[4];
    ULONG n;
    ULONG i;

    if ((r = (struct Rgl *) context) == NULL || params == NULL)
        return;
    n = Core31_GetTexParameter(&r->core, target, pname, v);
    for (i = 0; i < n; i++)
    {
        /* a colour maps to the whole integer range (GL 1.1 6.1.2) */
        if (pname == GL_TEXTURE_BORDER_COLOR)
            params[i] = (v[i] >= 1.0f) ? 0x7fffffffL : (GLint) Core_Floor(v[i] * 2147483647.0f);
        else
            params[i] = (GLint) Core_Floor(v[i] + 0.5f);
    }
    NOTE31(r, "glGetTexParameteriv", pname);
}

void Hook_GLColorSubTable(GLcontext context, GLenum target, GLsizei start, GLsizei count,
                          GLenum format, GLenum type, const GLvoid *data)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_ColorSubTable(&r->core, target, start, count, format, type, data);
    NOTE31(r, "glColorSubTable", target);
}

void Hook_GLGetColorTable(GLcontext context, GLenum target, GLenum format, GLenum type, GLvoid *table)
{
    struct Rgl *r;

    if ((r = (struct Rgl *) context) == NULL)
        return;
    Core31_GetColorTable(&r->core, target, format, type, table);
    NOTE31(r, "glGetColorTable", target);
}

void Hook_GLGetColorTableParameterfv(GLcontext context, GLenum target, GLenum pname, GLfloat *params)
{
    struct Rgl *r;
    float v[4];
    ULONG n;
    ULONG i;

    if ((r = (struct Rgl *) context) == NULL || params == NULL)
        return;
    n = Core31_GetColorTableParameter(&r->core, target, pname, v);
    for (i = 0; i < n; i++)
        params[i] = v[i];
    NOTE31(r, "glGetColorTableParameterfv", pname);
}

void Hook_GLGetColorTableParameteriv(GLcontext context, GLenum target, GLenum pname, GLint *params)
{
    struct Rgl *r;
    float v[4];
    ULONG n;
    ULONG i;

    if ((r = (struct Rgl *) context) == NULL || params == NULL)
        return;
    n = Core31_GetColorTableParameter(&r->core, target, pname, v);
    for (i = 0; i < n; i++)
        params[i] = (GLint) Core_Floor(v[i] + 0.5f);
    NOTE31(r, "glGetColorTableParameteriv", pname);
}
