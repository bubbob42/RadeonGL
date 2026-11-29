/*
 * arrayrun.c -- glDrawArrays on locked arrays (2026-11-29).
 *
 * GLBench's Car Showroom drew a lit car with glDrawArrays inside
 * glLockArraysEXT at ~100K vertices a second: Core_DrawArrays (array.c)
 * draws vertex by vertex through the immediate path, locked or not; only
 * Core_DrawElements takes the card's way (DrawLocked: the locked range
 * packed once into the stream, the TCL lighting it, the upload cache with
 * the static hints). GLQuake draws with glDrawElements, so it never
 * mattered there.
 *
 * Here a run inside the lock becomes the 16-bit index list
 * first .. first + count - 1 and goes through Core_DrawElements, which
 * draws it the card's way (or, where DrawLocked declines, the immediate
 * way -- the same picture either way). Anything else goes to
 * Core_DrawArrays, which also reports the errors.
 *
 * A late module (Makefile CORE_LATE): the hook and Core_DrawArraysX call
 * in here instead of Core_DrawArrays (a call of the same size), so array.o
 * and rgl.o keep their bytes and GLQuake's hot code its places.
 */

#include "core.h"
#include "coreint.h"

void Core_DrawArraysRun(struct Core *c, ULONG mode, LONG first, LONG count)
{
    UWORD *ix;
    ULONG n;
    ULONG want;
    ULONG i;
    ULONG si;

    if (c->lock_count <= 0 || IN_BEGIN(c) || c->wide_on || first < 0 || count <= 0
        || mode > GL_POLYGON || mode == GL_LINE_LOOP || !c->va.enabled
        || first < c->lock_first || first + count > c->lock_first + c->lock_count
        || first + count > 0x10000L)
    {
        Core_DrawArrays(c, mode, first, count);
        return;
    }
    n = (ULONG) count;
    if (n > c->da_ix_n)
    {
        Core_DrawArraysRunFree(c);
        want = (n + 255) & ~255UL;
        c->da_ix = (UWORD *) c->env.alloc(c->env.env, want * 2);
        if (c->da_ix == NULL)
        {
            Core_DrawArrays(c, mode, first, count);    /* no memory: the old way */
            return;
        }
        c->da_ix_n = want;
    }
    ix = c->da_ix;
    for (i = 0; i < n; i++)
        ix[i] = (UWORD) ((ULONG) first + i);
    /* GL_RGL_STATIC_INDICES_HINT keys a list by its address, unread: this
     * buffer is the same address for every run, with other bytes -- read
     * it as bytes for this draw */
    si = c->static_indices;
    c->static_indices = 0;
    Core_DrawElements(c, mode, count, GL_UNSIGNED_SHORT, ix);
    c->static_indices = si;
}

void Core_DrawArraysRunFree(struct Core *c)
{
    if (c->da_ix != NULL)
        c->env.free(c->env.env, c->da_ix, c->da_ix_n * 2);
    c->da_ix = NULL;
    c->da_ix_n = 0;
}
