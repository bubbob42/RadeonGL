/*
 * autolock.c -- glDrawArrays and glDrawElements without glLockArraysEXT, the
 * card's way (2026-12-27).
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
 * glDrawElements says less: its range is in the indices, read once more for
 * it (Range), and the whole of it is packed: a list that uses few vertices of
 * a wide range stays the old way (AUTOLOCK_IX_*). No pieces here. Its
 * locked draws are GLQuake's hottest call, and nothing was added to them:
 * the library's hook (lib/rgl31.c Hook_GLDrawElements) asks here, and leaves
 * the task's table at the context's first glLockArraysEXT.
 *
 * Linked behind everything (Makefile RGL31_LAST): arrayrun.o calls in here
 * instead of Core_DrawArrays, compat.o instead of arrayrun.c's free -- calls
 * of the same size, so GLQuake's hot code keeps its bytes and its places.
 */

#include "core.h"
#include "coreint.h"
#define ARRAYFETCH_ATTRIBS
#include "arrayfetch.h"

/* The fewest vertices worth a lock: it costs more once, a vertex by itself
 * more each time. MEASURED on the A4000D (GLBench, 0.76, quads of x y z,
 * four colour bytes, s t, changed before each draw): 15 us and 11.1 us a
 * vertex unlocked, 113 us and 3.0 us a vertex with the program's lock around
 * each draw -- even at 12 vertices. RadeonGLAutoLock (lib/rgl31.c) takes
 * another number, 0 for never. */
#ifndef AUTOLOCK_MIN
#define AUTOLOCK_MIN    12
#endif

/* glDrawElements, in microseconds: the old way pays by the index, the locked
 * one by the vertex of the range, used or not, and by its indices, which go
 * over the bus with each draw. MEASURED as above (2026-12-27, quads of 4
 * vertices and 6 indices, RadeonGLDirect=1: a Picasso96 lock a draw, which a
 * staged stream does not take): 17 us and 11.4 us an index unlocked, 120 us
 * and 3.3 (small draws) to 4.6 us (3000 indices) a vertex with this file's
 * lock. A lock where
 *     AUTOLOCK_IX_FIXED + AUTOLOCK_IX_VERTEX * range < AUTOLOCK_IX_INDEX * count:
 * 19 vertices at 18 indices, 35 at 24, 244 at 100. The margin of 18 us is
 * for the lock itself, which read up to 15 us dearer in other runs of the
 * same library. Fewer than 18 indices stay the old way, whatever their range
 * (core_autoix_least below). GLBench on it, old way against this one: 18
 * indices on 12 vertices 224 and 180 us, 24 on 16 293 and 193. A vertex
 * counts 4: a shift, no division.
 * RadeonGLAutoElements (lib/rgl31.c) takes another AUTOLOCK_IX_FIXED: 1
 * nearly always, 0 never. */
#ifndef AUTOLOCK_IX_FIXED
#define AUTOLOCK_IX_FIXED   121UL   /* 120 - 17, and the margin */
#endif
#ifndef AUTOLOCK_IX_INDEX
#define AUTOLOCK_IX_INDEX   11UL
#endif
#ifndef AUTOLOCK_IX_VERTEX
#define AUTOLOCK_IX_VERTEX  4UL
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
ULONG core_autoix_fixed = ASK;
ULONG core_autoix_least = 0;        /* fewer indices never take a lock (rgl31.c's hook) */
ULONG (*core_autoix_ask)(ULONG def) = NULL;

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

/* What neither call takes a lock for, whatever its range. (wide: units above
 * 1 and cube maps. widelock.c fetches a locked vertex as tex13.c does the
 * others: 561 instructions against 601) */
static ULONG Not(struct Core *c, ULONG mode)
{
    return (mode > GL_POLYGON || mode == GL_LINE_LOOP || IN_BEGIN(c) || c->lock_count != 0
            || c->wide_on || !c->va.enabled || c->stream_size == 0 || CORE_SCISSOR_EMPTY(c)
            || !Packs(c, Core_UnitsOn(c))) ? 1UL : 0UL;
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
    if (count <= 0 || first < 0 || Not(c, mode))
        return OLD;
    units = Core_UnitsOn(c);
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

/* The lock for one draw, and everything back as it was */
static void Take(struct Core *c, struct CoreAuto *a, LONG first, LONG count)
{
    a->lock_first = c->lock_first;
    a->static_arrays = c->static_arrays;
    a->static_indices = c->static_indices;
    a->dynamic_arrays = c->dynamic_arrays;
    a->no_ucache = c->no_ucache;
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
}

static void Back(struct Core *c, const struct CoreAuto *a)
{
    c->lock_first = a->lock_first;
    c->lock_count = 0;
    c->lk_valid = 0;
    c->static_arrays = a->static_arrays;
    c->static_indices = a->static_indices;
    c->dynamic_arrays = a->dynamic_arrays;
    c->no_ucache = a->no_ucache;
}

void Core_DrawArraysAuto(struct Core *c, ULONG mode, LONG first, LONG count)
{
    struct CoreSplit sp;
    struct CoreAuto a;
    ULONG way;

    if ((ULONG) count < core_auto_min || (way = Way(c, mode, first, count)) == OLD)
    {
        Core_DrawArrays(c, mode, first, count);
        return;
    }
    Take(c, &a, first, count);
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
    Back(c, &a);
    FetchAttribs(c, (ULONG) (first + count - 1));  /* the last vertex's are the current ones */
}

/* The smallest and the largest index into l and h, eight at a time. A range
 * of more than most shows after a few indices of a list spread over a big
 * array: no lock, and the rest of it is not read. The largest first: in most
 * lists it grows (COUNTED, gcc 6.5: 5.0 instructions an index for quads, 7.7
 * the other way round, 8.7 one at a time). */
#define SEE(k)  v = p[k]; if (v > h) h = v; else if (v < l) l = v;
#define RANGE(T) \
    { \
        const T *p; \
        T v, l, h; \
        p = (const T *) idx; \
        l = h = p[0]; \
        while (n >= 8) \
        { \
            SEE(0) SEE(1) SEE(2) SEE(3) SEE(4) SEE(5) SEE(6) SEE(7) \
            if ((ULONG) h - (ULONG) l >= most) \
                return 0; \
            p += 8; \
            n -= 8; \
        } \
        for (; n != 0; n--) \
        { \
            SEE(0) \
            p++; \
        } \
        lo = l; \
        hi = h; \
        last = p[-1]; \
    }

/* glDrawElements without a lock: 1 with the lock taken for this draw, which
 * the caller makes now as with any lock, Core_AutoDone behind it; 0 to draw
 * it as before (its errors, too). Polygons as lines or points stay the old
 * way: polymode.c has a way of its own for locked arrays. */
ULONG Core_AutoElements(struct Core *c, struct CoreAuto *a, ULONG mode, LONG count, ULONG type,
                        const void *idx)
{
    ULONG n, most;
    ULONG lo, hi, last;

    if (core_autoix_fixed == ASK)
    {
        n = (core_autoix_ask != NULL) ? core_autoix_ask(AUTOLOCK_IX_FIXED) : AUTOLOCK_IX_FIXED;
        core_autoix_fixed = (n != 0) ? n : NEVER;
        /* (the first count worth a lock even where no vertex is used twice,
         * a strip's: 18. To read fewer and then refuse them costs 12 us of
         * 190, MEASURED 2026-12-27 at 15 indices on 11 vertices, and a lock
         * for them would save no more. Fewer than 4 never: 4 make a
         * primitive in every mode, and one that draws nothing would not tell
         * Core_AutoDone from one refused) */
        n = (n != 0) ? core_autoix_fixed / (AUTOLOCK_IX_INDEX - AUTOLOCK_IX_VERTEX) + 1 : NEVER;
        core_autoix_least = (n < 4) ? 4 : n;
    }
    if (count < 4 || count > 0xffffL)
        return 0;
    n = (ULONG) count;
    most = n * AUTOLOCK_IX_INDEX;
    if (n < core_autoix_least || most <= core_autoix_fixed || idx == NULL || c->pm_mask != 0 || Not(c, mode))
        return 0;
    /* a range below this many vertices + 1, and 16-bit indices in the lock */
    most = (most - core_autoix_fixed - 1) / AUTOLOCK_IX_VERTEX;
    if (most > 0xffffUL)
        most = 0xffffUL;
    if (type == GL_UNSIGNED_SHORT)
        RANGE(UWORD)
    else if (type == GL_UNSIGNED_INT)
        RANGE(ULONG)
    else if (type == GL_UNSIGNED_BYTE)
        RANGE(UBYTE)
    else
        return 0;
    if (hi - lo >= most || hi > 0x7fffffffUL)
        return 0;                   /* (too big for the stream: DrawLocked says so itself) */
    a->last = last;
    a->draws = c->stat_lock_draws;
    Take(c, a, (LONG) lo, (LONG) (hi - lo + 1));
    return 1;
}

void Core_AutoDone(struct Core *c, const struct CoreAuto *a)
{
    Back(c, a);
    /* drawn from the lock: what the old way leaves. Else that way was taken
     * after all, or a vertex program refused the draw */
    if (c->stat_lock_draws != a->draws)
        FetchAttribs(c, a->last);
}

/* Compat_Free's call, at a context's end: what arrayrun.c keeps, and the
 * library's switches are asked again for the next context */
void Core_DrawArraysRunFree(struct Core *c)
{
    core_auto_min = ASK;
    core_autoix_fixed = ASK;
    core_autoix_least = 0;
    Core_DrawArraysRunFreeBase(c);
}
