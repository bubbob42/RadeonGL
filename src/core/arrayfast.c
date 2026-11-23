/*
 * arrayfast.c -- glDrawArrays and the unlocked glDrawElements for the
 * usual narrow layout, without a call per vertex (2026-11-24).
 *
 * MEASURED by Zod (2026-11-23, a PC profile on the FS-UAE null card): the
 * general array loop (array.c: ArrayVertex -> FetchAttribs -> Elem() a
 * call per attribute -> Core_VertexBits -> Emit) cost ~1.75x immediate
 * mode per vertex, so glDrawArrays lost to glBegin/glEnd. For the layout
 * most programs use this file sets the pointers and strides up once per
 * draw and writes the open immediate packet as Emit's hot path does:
 *
 *   positions          GL_FLOAT, two or three
 *   colours            off, or GL_UNSIGNED_BYTE x 4
 *   texture coords     off, or GL_FLOAT (two or more) on units 0 and 1
 *   and                no lighting (vslow), not the wide format, the
 *                      byte-swapped stream (the card's, the null card's)
 *
 * Every other draw goes to array.c unchanged, and so does every error and
 * empty draw (array.c's own checks decide them). The dwords are Emit's
 * (test_core.c test_array_fast), splits and the first vertex of fans,
 * polygons and line loops included; the current colour and texture
 * coordinates end as the last vertex left them, as FetchAttribs leaves
 * them. Only a position of two differs, for a signalling NaN: array.c
 * passes it through an FPU register, this file copies its bits.
 *
 * A file of its own, linked last (Makefile RGL_OBJS): array.c and the hot
 * objects keep their places (tools/hot_layout.py), and the hooks call the
 * ...Fast entries with calls of the same size.
 */

#include <stddef.h>
#include "core.h"
#include "coreint.h"
#include "r200reg.h"

/* A big-endian longword at p: the 68k's own load; byte by byte on the
 * test host, so it reads what the 68k reads (array.c LOAD_BE32) */
#if defined(__GNUC__) && defined(__mc68000__)
#define AF_BE32(p) (*(const ULONG *) (const void *) (p))
#else
#define AF_BE32(p) (((ULONG) (p)[0] << 24) | ((ULONG) (p)[1] << 16) | ((ULONG) (p)[2] << 8) \
                    | (ULONG) (p)[3])
#endif

/* float k at p as its bits */
#define AF_U32(p, k) (((const ULONG *) (const void *) (p))[k])

/* flags: what each vertex carries */
#define AF_Z    1UL     /* positions of three (else z = 0.0f) */
#define AF_T0   2UL     /* unit 0 textures this draw: s0, t0 */
#define AF_T1   4UL     /* unit 1: s1, t1 */

/* Where one draw's attributes come from: an array, or (stride 0) the
 * value the colour or a unit keeps for every vertex. The colour as the
 * stream wants it: bytes r, g, b, a (a colour array's own order). */
struct AfSrc
{
    const UBYTE *v;
    const UBYTE *col;
    const UBYTE *t0;
    const UBYTE *t1;
    ULONG vs;
    ULONG cs;
    ULONG t0s;
    ULONG t1s;
    ULONG flags;
    UBYTE cur[4];       /* the current colour, r, g, b, a */
};

/* One vertex at p, Emit's dwords (swapped stream). z: positions of three
 * (a variable); units: AF_T0 | AF_T1 as a CONSTANT, so that every compiler
 * drops the unit a loop does not draw with (and its pointer) */
#define AF_PUT(p, v, col, t0, t1, z, units, a, tp) \
    do \
    { \
        (a) = AF_U32(v, 0); \
        R2_SWAPI(a); \
        (p)[0] = (a); \
        (a) = AF_U32(v, 1); \
        R2_SWAPI(a); \
        (p)[1] = (a); \
        (a) = 0; \
        if (z) \
        { \
            (a) = AF_U32(v, 2); \
            R2_SWAPI(a); \
        } \
        (p)[2] = (a); \
        (p)[3] = AF_BE32(col); \
        (p) += 4; \
        if ((units) & AF_T0) \
        { \
            (tp) = (t0); \
            (a) = AF_U32(tp, 0); \
            R2_SWAPI(a); \
            (p)[0] = (a); \
            (a) = AF_U32(tp, 1); \
            R2_SWAPI(a); \
            (p)[1] = (a); \
            (p) += 2; \
        } \
        if ((units) & AF_T1) \
        { \
            (tp) = (t1); \
            (a) = AF_U32(tp, 0); \
            R2_SWAPI(a); \
            (p)[0] = (a); \
            (a) = AF_U32(tp, 1); \
            R2_SWAPI(a); \
            (p)[1] = (a); \
            (p) += 2; \
        } \
    } while (0)

/* The draw this file takes: TRUE for the narrow layout (see the top) */
ULONG Core_ArraysNarrow(const struct Core *c)
{
    ULONG u;

    if (c->wide_on || c->vslow || !c->cs->swap || !c->va.enabled || c->va.type != GL_FLOAT
        || c->va.size < 2 || c->va.size > 3)
        return 0;
    if (c->ca.enabled && (c->ca.type != GL_UNSIGNED_BYTE || c->ca.size != 4))
        return 0;
    for (u = 0; u < CORE_NARROW; u++)
        if (c->ta[u].enabled && (c->ta[u].type != GL_FLOAT || c->ta[u].size < 2))
            return 0;
    return 1;
}

/* An array's step from one element to the next (array.c Elem) */
static ULONG Stride(const struct CoreArray *a, ULONG packed)
{
    return a->stride ? a->stride : packed;
}

/* The sources at element i0, after Core_Begin (units_on) */
static void Sources(struct Core *c, struct AfSrc *s, ULONG i0)
{
    ULONG k;

    s->vs = Stride(&c->va, c->va.size * 4);
    s->v = c->va.ptr + i0 * s->vs;
    s->flags = (c->va.size == 3) ? AF_Z : 0;
    if (c->units_on & 1)
        s->flags |= AF_T0;
    if (c->units_on & 2)
        s->flags |= AF_T1;
    if (c->ca.enabled)
    {
        s->cs = Stride(&c->ca, 4);
        s->col = c->ca.ptr + i0 * s->cs;
    }
    else
    {
        k = c->cur_color;           /* a << 24 | b << 16 | g << 8 | r */
        s->cur[0] = (UBYTE) k;
        s->cur[1] = (UBYTE) (k >> 8);
        s->cur[2] = (UBYTE) (k >> 16);
        s->cur[3] = (UBYTE) (k >> 24);
        s->col = s->cur;
        s->cs = 0;
    }
    if (c->ta[0].enabled)
    {
        s->t0s = Stride(&c->ta[0], c->ta[0].size * 4);
        s->t0 = c->ta[0].ptr + i0 * s->t0s;
    }
    else
    {
        s->t0 = (const UBYTE *) (const void *) c->cur_st[0];
        s->t0s = 0;
    }
    if (c->ta[1].enabled)
    {
        s->t1s = Stride(&c->ta[1], c->ta[1].size * 4);
        s->t1 = c->ta[1].ptr + i0 * s->t1s;
    }
    else
    {
        s->t1 = (const UBYTE *) (const void *) c->cur_st[1];
        s->t1s = 0;
    }
}

/* The packet is full: Emit's split. Returns the new write position, NULL
 * when the split found no room (the rest of the draw goes nowhere, as in
 * Emit). */
static ULONG *Split(struct Core *c, ULONG *p)
{
    c->vptr = p;
    c->nverts = (ULONG) (p - c->vbase) / c->vtx_dw;
    Vtx_Split(c);
    return c->vptr;
}

/* Kept out of line: inlined into one function the four loops below shared
 * its registers, and GCC kept the unit flags on the stack, tested at every
 * vertex (the first build's disassembly, 2026-11-24). SAS/C decides by
 * itself. */
#if defined(__GNUC__)
#define AF_NOINLINE __attribute__((noinline))
#else
#define AF_NOINLINE
#endif

/* n > 0 vertices from consecutive elements; the sources move on. One loop
 * per unit combination (units: AF_T0 | AF_T1, a constant), so a vertex
 * tests only its z. */
#define AF_RUN_ARRAYS(name, units) \
static AF_NOINLINE void name(struct Core *c, struct AfSrc *s, ULONG n) \
{ \
    ULONG *p; \
    const UBYTE *v; \
    const UBYTE *col; \
    const UBYTE *t0; \
    const UBYTE *t1; \
    ULONG vs; \
    ULONG cs; \
    ULONG t0s; \
    ULONG t1s; \
    ULONG z; \
    ULONG a; \
    const UBYTE *tp; \
 \
    p = c->vptr; \
    v = s->v; \
    col = s->col; \
    t0 = s->t0; \
    t1 = s->t1; \
    vs = s->vs; \
    cs = s->cs; \
    t0s = s->t0s; \
    t1s = s->t1s; \
    z = s->flags & AF_Z; \
    do \
    { \
        if (p >= c->vlimit) \
        { \
            p = Split(c, p); \
            if (p == NULL) \
                break; \
        } \
        AF_PUT(p, v, col, t0, t1, z, (units), a, tp); \
        v += vs; \
        col += cs; \
        if ((units) & AF_T0) \
            t0 += t0s; \
        if ((units) & AF_T1) \
            t1 += t1s; \
    } while (--n != 0); \
    c->vptr = p; \
    if (p != NULL) \
        c->nverts = (ULONG) (p - c->vbase) / c->vtx_dw; \
    s->v = v; \
    s->col = col; \
    s->t0 = t0; \
    s->t1 = t1; \
}

AF_RUN_ARRAYS(RunArrays0, 0)
AF_RUN_ARRAYS(RunArraysT0, AF_T0)
AF_RUN_ARRAYS(RunArraysT1, AF_T1)
AF_RUN_ARRAYS(RunArraysT01, AF_T0 | AF_T1)

static void RunArrays(struct Core *c, struct AfSrc *s, ULONG n)
{
    switch (s->flags & (AF_T0 | AF_T1))
    {
        case 0:         RunArrays0(c, s, n); return;
        case AF_T0:     RunArraysT0(c, s, n); return;
        case AF_T1:     RunArraysT1(c, s, n); return;
        default:        RunArraysT01(c, s, n); return;
    }
}

/* GL_UNSIGNED_SHORT, the index type of nearly every program: the branch
 * GCC lays out in line */
#if defined(__GNUC__)
#define AF_LIKELY(x) __builtin_expect((x) != 0, 1)
#else
#define AF_LIKELY(x) (x)
#endif

/* n > 0 vertices from the indices from i on (sources at element 0), one
 * loop per unit combination as above */
#define AF_RUN_ELEMENTS(name, units) \
static AF_NOINLINE void name(struct Core *c, const struct AfSrc *s, ULONG n, ULONG type, \
                             const void *idx, ULONG i) \
{ \
    ULONG *p; \
    const UBYTE *v; \
    const UBYTE *col; \
    const UBYTE *tp; \
    ULONG z; \
    ULONG k; \
    ULONG a; \
 \
    p = c->vptr; \
    z = s->flags & AF_Z; \
    do \
    { \
        if (p >= c->vlimit) \
        { \
            p = Split(c, p); \
            if (p == NULL) \
                break; \
        } \
        if (AF_LIKELY(type == GL_UNSIGNED_SHORT)) \
            k = ((const UWORD *) idx)[i]; \
        else if (type == GL_UNSIGNED_BYTE) \
            k = ((const UBYTE *) idx)[i]; \
        else \
            k = ((const ULONG *) idx)[i]; \
        i++; \
        v = s->v + k * s->vs; \
        col = s->col + k * s->cs; \
        AF_PUT(p, v, col, s->t0 + k * s->t0s, s->t1 + k * s->t1s, z, (units), a, tp); \
    } while (--n != 0); \
    c->vptr = p; \
    if (p != NULL) \
        c->nverts = (ULONG) (p - c->vbase) / c->vtx_dw; \
}

AF_RUN_ELEMENTS(RunElements0, 0)
AF_RUN_ELEMENTS(RunElementsT0, AF_T0)
AF_RUN_ELEMENTS(RunElementsT1, AF_T1)
AF_RUN_ELEMENTS(RunElementsT01, AF_T0 | AF_T1)

static void RunElements(struct Core *c, const struct AfSrc *s, ULONG n, ULONG type,
                        const void *idx, ULONG i)
{
    switch (s->flags & (AF_T0 | AF_T1))
    {
        case 0:         RunElements0(c, s, n, type, idx, i); return;
        case AF_T0:     RunElementsT0(c, s, n, type, idx, i); return;
        case AF_T1:     RunElementsT1(c, s, n, type, idx, i); return;
        default:        RunElementsT01(c, s, n, type, idx, i); return;
    }
}

/* Fans, polygons and line loops keep their first vertex (Emit, for a
 * split and glEnd's closing vertex) */
static ULONG NeedsFirst(ULONG mode)
{
    return (mode == GL_TRIANGLE_FAN || mode == GL_POLYGON || mode == GL_LINE_LOOP) ? 1UL : 0UL;
}

static void KeepFirst(struct Core *c)
{
    ULONG k;

    if (c->vbase == NULL)
        return;
    for (k = 0; k < c->vtx_dw; k++)
        c->first[k] = c->vbase[k];      /* CORE_FIRST: not vslow here */
}

/* The current colour and texture coordinates as element k left them
 * (FetchAttribs for every vertex) */
static void Current(struct Core *c, ULONG k)
{
    const UBYTE *p;
    ULONG u;

    if (c->ca.enabled)
    {
        p = c->ca.ptr + k * Stride(&c->ca, 4);
        Core_Color4ub(c, p[0], p[1], p[2], p[3]);
    }
    for (u = 0; u < CORE_NARROW; u++)
        if (c->ta[u].enabled)
        {
            p = c->ta[u].ptr + k * Stride(&c->ta[u], c->ta[u].size * 4);
            CORE_TEXCOORD_BITS(c, u, AF_U32(p, 0), AF_U32(p, 1));
        }
}

void Core_DrawArraysFast(struct Core *c, ULONG mode, LONG first, LONG count)
{
    struct AfSrc s;
    ULONG n;

    if (IN_BEGIN(c) || count <= 0 || first < 0 || mode > GL_POLYGON || !Core_ArraysNarrow(c)
        || CORE_SCISSOR_EMPTY(c))
    {
        Core_DrawArrays(c, mode, first, count);     /* errors, empty draws, other layouts */
        return;
    }
    Core_Begin(c, mode);
    Sources(c, &s, (ULONG) first);
    n = (ULONG) count;
    if (c->vptr != NULL && NeedsFirst(mode))
    {
        RunArrays(c, &s, 1);
        KeepFirst(c);
        n--;
    }
    if (c->vptr != NULL && n != 0)
        RunArrays(c, &s, n);
    Current(c, (ULONG) first + (ULONG) count - 1);
    Core_End(c);
}

void Core_DrawElementsFast(struct Core *c, ULONG mode, LONG count, ULONG type, const void *idx)
{
    struct AfSrc s;
    ULONG n;
    ULONG i;
    ULONG k;

    /* the lock first: GLQuake's models (DrawLocked) pass with one test */
    if (c->lock_count > 0 || IN_BEGIN(c) || count <= 0 || mode > GL_POLYGON || idx == NULL
        || (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT)
        || !Core_ArraysNarrow(c) || CORE_SCISSOR_EMPTY(c))
    {
        Core_DrawElements(c, mode, count, type, idx);   /* errors, empty draws, other layouts */
        return;
    }
    Core_Begin(c, mode);
    Sources(c, &s, 0);
    n = (ULONG) count;
    i = 0;
    if (c->vptr != NULL && NeedsFirst(mode))
    {
        RunElements(c, &s, 1, type, idx, 0);
        KeepFirst(c);
        n--;
        i = 1;
    }
    if (c->vptr != NULL && n != 0)
        RunElements(c, &s, n, type, idx, i);
    i = (ULONG) count - 1;
    if (type == GL_UNSIGNED_SHORT)
        k = ((const UWORD *) idx)[i];
    else if (type == GL_UNSIGNED_BYTE)
        k = ((const UBYTE *) idx)[i];
    else
        k = ((const ULONG *) idx)[i];
    Current(c, k);
    Core_End(c);
}
