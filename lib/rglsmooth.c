/*
 * rglsmooth.c -- glEnable/glDisable's hook (2026-11-30): GL_LINE_SMOOTH to
 * the core's line antialiasing (src/core/extras.c Core_LineSmooth), every
 * other cap to rgl.c's hook as before (RglHook_MGLSetState).
 *
 * A file of its own, linked LAST (Makefile LIB_LAST), as widelock.c and
 * extras.c are: the test in rgl.c grew the hooks behind GLQuake's hot ones
 * and moved every object behind rgl.o. rgl.c differs from 0.23 in the
 * hook's name alone, so rgl.o keeps its bytes. Display lists record and
 * replay glEnable through the dispatch, so they come here too.
 */

#include <exec/types.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglint.h"
#include "core.h"
#include "core31.h"

void Hook_MGLSetState(GLcontext context, GLenum cap, GLboolean state)
{
    struct Rgl *r;

    if (cap != GL_LINE_SMOOTH)
    {
        RglHook_MGLSetState(context, cap, state);
        if (cap == GL_STENCIL_TEST && context != NULL)
            Core31_StencilCap(&((struct Rgl *) context)->core);     /* 0.71: its registers again */
        return;
    }
    r = (struct Rgl *) context;
    if (r == NULL)
        return;
    Core_LineSmooth(&r->core, state);
    if (r->core.error != 0 && r->err_where == NULL)    /* rgl.c's NOTE */
    {
        r->err_where = "glEnable/glDisable";
        r->err_arg = (ULONG) cap;
    }
}
