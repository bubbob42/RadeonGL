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
 * Core_DrawArraysAuto (autolock.c, 2026-12-27): without a lock it locks the
 * draw's own range and comes back here, or it calls Core_DrawArrays, which
 * also reports the errors.
 *
 * A late module (Makefile CORE_LATE): the hook and Core_DrawArraysX call
 * in here instead of Core_DrawArrays (a call of the same size), so array.o
 * and rgl.o keep their bytes and GLQuake's hot code its places.
 */

#include "core.h"
#include "coreint.h"

/* 2026-12-28: tex13.o's upload code, the last in front of this file, is
 * that much shorter since its rows of 16-bit texels went to texrow.c (linked
 * last): this fills the place, and what is behind stays where 0.77 has it
 * (the vertex program path among it). Nothing reads it. Recount it when
 * Upload13 changes (build/rgl/minigl.map: Core_DrawArraysRun at 0x2ccc0). */
#if defined(__mc68060__) || defined(__mc68040__)
#define ARRAYRUN_LAYOUT_PAD 668
#else
#define ARRAYRUN_LAYOUT_PAD 760
#endif
const char ArrayRun_LayoutPad[ARRAYRUN_LAYOUT_PAD] = "layout pad (arrayrun.c)";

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
        Core_DrawArraysAuto(c, mode, first, count);
        return;
    }
    n = (ULONG) count;
    if (n > c->da_ix_n)
    {
        Core_DrawArraysRunFreeBase(c);
        want = (n + 255) & ~255UL;
        c->da_ix = (UWORD *) c->env.alloc(c->env.env, want * 2);
        if (c->da_ix == NULL)
        {
            /* no memory: the old way (the lock is held, so on to
             * Core_DrawArrays; one call for both, as GCC merges them) */
            Core_DrawArraysAuto(c, mode, first, count);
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

/* (Core_DrawArraysRunFree, a context's end: autolock.c) */
void Core_DrawArraysRunFreeBase(struct Core *c)
{
    if (c->da_ix != NULL)
        c->env.free(c->env.env, c->da_ix, c->da_ix_n * 2);
    c->da_ix = NULL;
    c->da_ix_n = 0;
}
