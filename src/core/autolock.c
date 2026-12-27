/*
 * autolock.c -- glDrawArrays without glLockArraysEXT, the card's way
 * (2026-12-27).
 *
 * Only a locked range took it (arrayrun.c); without a lock Core_DrawArrays
 * (array.c) sends vertex after vertex. MEASURED on the A4000D, GLSprite
 * -BENCH, 2000 vertices of quads in one draw: 25.0 ms unlocked, 7.2 ms with
 * the program's lock around each draw. But one draw says what it reads,
 * first .. first + count - 1, and the program cannot change it before the
 * call returns: here the library locks just that range for the draw.
 *
 * The lock is the draw's own. No packed vertices go into the next draw or
 * come from the one before (lk_valid 0 on both sides), and the program's
 * hints are put aside: GL_RGL_STATIC_ARRAYS_HINT and _INDICES_HINT key bytes
 * by their address, and nothing promised here that they stay -- an unlocked
 * draw never read the hints. The current colour and texture coordinates are
 * the last vertex's afterwards, as they always were: a program may go on
 * with glVertex and no glColor.
 *
 * Everything else stays Core_DrawArrays' (its errors, too): fewer vertices
 * than AUTOLOCK_MIN; a lock of the program's; line loops; what lies past
 * vertex 65535, unless it is a big draw; and the layouts the locked way
 * packs no faster than glVertex does -- Packs, below. A draw the stream
 * cannot hold goes in pieces (arraysplit.c), but for fans and polygons:
 * all their pieces would need the first vertex.
 *
 * Linked behind everything (Makefile RGL31_LAST): arrayrun.o calls in here
 * instead of Core_DrawArrays, compat.o instead of arrayrun.c's free -- calls
 * of the same size, so GLQuake's hot code keeps its bytes and its places.
 */

#include "core.h"
#include "coreint.h"

/* The fewest vertices worth a lock: it costs more once, a vertex by itself
 * more each time. MEASURED on the A4000D (GLBench, 0.76, quads of x y z,
 * four colour bytes, s t, changed before each draw): 15 us and 11.1 us a
 * vertex unlocked, 113 us and 3.0 us a vertex with the program's lock around
 * each draw -- even at 12 vertices. RadeonGLAutoLock (lib/rgl31.c) takes
 * another number, 0 for never. */
#ifndef AUTOLOCK_MIN
#define AUTOLOCK_MIN    12
#endif

/* What of such a draw goes through the upload cache: 0 nothing, 1 the index
 * list by its bytes, 2 the vertices by theirs, too (as an array.c lock
 * without hints). 0: a list or a block that differs in each frame takes an
 * entry and room from what the program locked to have it kept, and when the
 * table is full the oldest entry goes, drawn in every frame or not (array.c
 * UPop). The price is the list on the bus each time, 2 bytes and 10
 * instructions a vertex. */
#ifndef AUTOLOCK_CACHE
#define AUTOLOCK_CACHE  0
#endif

#define ASK     0UL                 /* core_auto_min: not asked yet */
#define NEVER   0xffffffffUL

ULONG core_auto_min = ASK;
ULONG (*core_auto_ask)(ULONG def) = NULL;

/* how a draw goes */
#define OLD     0UL
#define WHOLE   1UL
#define PIECES  2UL

/* array.c's PackFast takes these arrays: float positions of 2 or 3, colours
 * as bytes or none, float coordinates. The others are read value by value on
 * both ways, and packed that way a vertex costs what it does through
 * glVertex or more (counted: lit 243 instructions against 248, float colours
 * 474 against 380), the index list on top. */
static ULONG Packs(const struct Core *c, ULONG units)
{
    ULONG u;

    if (c->vnorm || c->no_fast || c->va.type != GL_FLOAT || c->va.size > 3)
        return 0;
    if (c->ca.enabled && c->ca.type != GL_UNSIGNED_BYTE && c->ca.type != MGL_UBYTE_ARGB
        && c->ca.type != MGL_UBYTE_BGRA)
        return 0;
    for (u = 0; u < CORE_NARROW; u++)
        if ((units & (1UL << u)) && c->ta[u].enabled
            && (c->ta[u].type != GL_FLOAT || c->ta[u].size < 2))
            return 0;
    return 1;
}

static ULONG Way(struct Core *c, ULONG mode, LONG first, LONG count)
{
    ULONG n;
    ULONG vd;
    ULONG units;

    if (core_auto_min == ASK)
    {
        n = (core_auto_ask != NULL) ? core_auto_ask(AUTOLOCK_MIN) : AUTOLOCK_MIN;
        core_auto_min = (n != 0) ? n : NEVER;
        if ((ULONG) count < core_auto_min)
            return OLD;
    }
    /* (wide: units above 1 and cube maps. widelock.c fetches a locked vertex
     * as tex13.c does the others: 561 instructions against 601) */
    if (count <= 0 || first < 0 || mode > GL_POLYGON || mode == GL_LINE_LOOP || IN_BEGIN(c)
        || c->lock_count != 0 || c->wide_on || !c->va.enabled || c->stream_size == 0
        || CORE_SCISSOR_EMPTY(c))
        return OLD;
    units = Core_UnitsOn(c);
    if (!Packs(c, units))
        return OLD;
    n = (ULONG) count;
    if (n <= 0xffffUL)
    {
        /* DrawLocked's own sum (array.c) */
        vd = 4 + c->x_vdw + ((units & 1) ? 2UL : 0UL) + ((units & 2) ? 2UL : 0UL);
        if (((n * vd * 4 + 31) & ~31UL) + ((((n + 1) / 2) * 4 + 31) & ~31UL) <= c->stream_size)
            return ((ULONG) first + n <= 0x10000UL) ? WHOLE : OLD;  /* 16-bit indices */
    }
    if (mode == GL_TRIANGLE_FAN || mode == GL_POLYGON || (ULONG) first + n > 0x7fffffffUL)
        return OLD;
    return PIECES;
}

/* Element i's colour and coordinates into the current ones, for the arrays
 * that are on: glArrayElement without the vertex, the normal and the edge
 * flag, which Core_DrawArrays leaves alone as well */
static void Current(struct Core *c, LONG i)
{
    ULONG va, na, ea;

    va = c->va.enabled;
    na = c->na.enabled;
    ea = c->ea.enabled;
    c->va.enabled = 0;
    c->na.enabled = 0;
    c->ea.enabled = 0;
    Core_ArrayElement(c, i);
    c->va.enabled = va;
    c->na.enabled = na;
    c->ea.enabled = ea;
}

void Core_DrawArraysAuto(struct Core *c, ULONG mode, LONG first, LONG count)
{
    struct CoreSplit sp;
    ULONG way;
    ULONG sa, si, dy, nu;
    LONG lf;

    if ((ULONG) count < core_auto_min || (way = Way(c, mode, first, count)) == OLD)
    {
        Core_DrawArrays(c, mode, first, count);
        return;
    }
    lf = c->lock_first;
    sa = c->static_arrays;
    si = c->static_indices;
    dy = c->dynamic_arrays;
    nu = c->no_ucache;
    c->static_arrays = 0;
    c->static_indices = 0;
#if AUTOLOCK_CACHE < 2
    c->dynamic_arrays = 1;
#endif
#if AUTOLOCK_CACHE < 1
    c->no_ucache = 1;
#endif
    c->lock_first = first;
    c->lock_count = count;
    c->lk_valid = 0;
    if (way == WHOLE)
        Core_DrawArraysRun(c, mode, first, count);
    else
    {
        sp.buf = NULL;
        sp.draws = 0;
        sp.pieces = 0;
        sp.slow = 0;
        Core_DrawArraysSplit(c, &sp, mode, first, count);
        Core_SplitFree(c, &sp);
    }
    c->lock_first = lf;
    c->lock_count = 0;
    c->lk_valid = 0;
    c->static_arrays = sa;
    c->static_indices = si;
    c->dynamic_arrays = dy;
    c->no_ucache = nu;
    Current(c, first + count - 1);
}

/* Compat_Free's call, at a context's end: what arrayrun.c keeps, and the
 * library's switch is asked again for the next context */
void Core_DrawArraysRunFree(struct Core *c)
{
    core_auto_min = ASK;
    Core_DrawArraysRunFreeBase(c);
}
