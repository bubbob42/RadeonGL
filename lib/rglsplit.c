/*
 * rglsplit.c -- glLockArrays' hook (2026-12-04, big locked draws in pieces,
 * docs/concept-locked-split-2026-12.md).
 *
 * The same work as rgl.c's hook up to 0.60 (the context check,
 * Core_LockArrays, the first error's note), then one compare: a lock past
 * split_min may not fit the stream, and Rgltab_SplitLock arms the SPLIT
 * slots for it (lib/rgltable.c), whose draws go in pieces
 * (src/core/arraysplit.c). GLQuake's locks (at most 1,024 world vertices,
 * a few hundred a model) never pass it; only its first lock goes there, to
 * work split_min out.
 *
 * A file of its own, linked LAST (Makefile LIB_LAST), as rglsmooth.c took
 * glEnable's hook: rgl.c's differs from 0.60 in its name alone
 * (RglHook_GLLockArrays), so rgl.o keeps its bytes and GLQuake's hot code
 * its places. Calling it from here would put a second call on every lock.
 */

#include <exec/types.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglint.h"
#include "rgltable.h"
#include "core.h"

void Hook_GLLockArrays(GLcontext context, GLuint first, GLsizei count)
{
    struct Rgl *r;

    r = (struct Rgl *) context;
    if (r == NULL)
        return;
    Core_LockArrays(&r->core, (LONG) first, count);
    if (r->core.error != 0 && r->err_where == NULL)    /* rgl.c's NOTE */
    {
        r->err_where = "glLockArrays";
        r->err_arg = (ULONG) count;
    }
    if ((ULONG) count > r->split_min)
        Rgltab_SplitLock(r, (ULONG) count);
}
