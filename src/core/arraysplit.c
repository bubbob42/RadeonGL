/*
 * arraysplit.c -- big locked draws in pieces (2026-12-04,
 * docs/concept-locked-split-2026-12.md).
 *
 * DrawLocked (array.c) and the wide path (widelock.c) pack the whole
 * locked range into the stream (CORE_STREAM_BYTES). A range that does not
 * fit with its indices was drawn vertex by vertex, 10 to 20 times slower
 * (GLBench's Lotus, 14,531 lit vertices in one lock: 1,036 ms a frame).
 * Here such a draw goes as pieces: runs of whole primitives whose vertices
 * span a window of at most a quarter of the stream, each drawn by
 * Core_DrawElements (or Core_DrawArraysRun) with the lock narrowed to its
 * window. So the fast path itself packs every piece, the upload cache keys
 * it (under the static hints a piece is the same block every frame), and
 * the checker sees ordinary locked draws. The program's lock is back after
 * the last piece.
 *
 * Points, lines, line strips, triangles, triangle strips, quads and quad
 * strips keep their mode: a piece is a run of the program's own index list
 * (strips overlap the next piece by their head, triangle strips start at an
 * even triangle so the winding holds). Fans, polygons and line loops become
 * triangles and lines in a buffer of our own: a polygon as the fan the R200
 * draws it as, so GL_FLAT takes each triangle's colour from the vertex the
 * unsplit draw takes it from (test_split checks the pixels).
 * A primitive whose own vertices span more than a window, or reach outside
 * the program's lock, goes vertex by vertex, as the whole draw did before.
 *
 * Called only while a lock past Core_SplitMin is held (lib/rglsplit.c arms
 * lib/rgltable.c's SPLIT slots): GLQuake's draws never come here. Linked
 * last (Makefile CORE_LAST), so no hot function moves.
 */

#include "core.h"
#include "coreint.h"

/* where a draw's indices come from: a list, or first + i (glDrawArrays) */
struct Src
{
    ULONG type;                     /* GL_UNSIGNED_BYTE/SHORT/INT, 0: implicit */
    const void *idx;
    ULONG first;
};

struct Walk
{
    struct Core *c;
    struct CoreSplit *s;
    struct Src src;
    LONG lf, lc;                    /* the program's lock */
    ULONG w;                        /* a piece's vertices span at most this many */
};

static ULONG Ix(const struct Src *s, ULONG i)
{
    if (s->type == GL_UNSIGNED_SHORT)
        return ((const UWORD *) s->idx)[i];
    if (s->type == GL_UNSIGNED_BYTE)
        return ((const UBYTE *) s->idx)[i];
    if (s->type == GL_UNSIGNED_INT)
        return ((const ULONG *) s->idx)[i];
    return s->first + i;
}

static const void *At(const struct Src *s, ULONG i)
{
    if (s->type == GL_UNSIGNED_SHORT)
        return (const void *) ((const UWORD *) s->idx + i);
    if (s->type == GL_UNSIGNED_BYTE)
        return (const void *) ((const UBYTE *) s->idx + i);
    return (const void *) ((const ULONG *) s->idx + i);
}

/* A vertex's dwords as the fast path packs it: DrawLocked's sum, or the
 * wide path's (Tex13_Dw) */
static ULONG Vd(struct Core *c)
{
    ULONG units;

    units = Core_UnitsOn(c);
    if (c->wide_on)
        return Tex13_Dw(c, units);
    return 4 + c->x_vdw + ((units & 1) ? 2UL : 0UL) + ((units & 2) ? 2UL : 0UL);
}

/* the stream bytes of lcount vertices and n indices, reckoned as the fast
 * paths reckon them */
static ULONG Need(ULONG lcount, ULONG vd, ULONG n)
{
    return ((lcount * vd * 4 + 31) & ~31UL) + ((((n + 1) / 2) * 4 + 31) & ~31UL);
}

ULONG Core_SplitMin(struct Core *c)
{
    ULONG room;

    if (c->stream_size == 0)
        return 0xffffffffUL;        /* no stream: no fast path to split for */
    /* the indices of the largest list the fast path takes (0xffff, 16 bits) */
    room = c->stream_size - Need(0, 0, 0xffffUL);
    if (c->stream_size <= Need(0, 0, 0xffffUL))
        return 1;
    room /= CORE_SPLIT_VD_MAX * 4;
    return (room != 0) ? room : 1UL;
}

/* A piece's window: a quarter of the stream less its indices, so a few
 * pieces fit before the stream wraps (a wrap waits for the GPU) */
static ULONG Window(struct Core *c, ULONG vd)
{
    ULONG bytes, idx;

    bytes = c->stream_size / 4;
    idx = Need(0, 0, CORE_SPLIT_MAX_IDX);
    if (bytes < idx + vd * 4 * 16)
        bytes = idx + vd * 4 * 16;  /* a tiny stream (tests): at least 16 vertices */
    return (bytes - idx) / (vd * 4);
}

/* Is this draw one the fast path declines only for its size? */
static ULONG Big(struct Core *c, ULONG mode, ULONG count)
{
    ULONG n;

    if (c->lock_count <= 0 || c->stream_size == 0 || IN_BEGIN(c) || mode > GL_POLYGON
        || count == 0 || !c->va.enabled || CORE_SCISSOR_EMPTY(c))
        return 0;
    if (c->wide_on && !c->array_xform)
        return 0;                   /* little-endian arrays: vertex by vertex anyway */
    if (mode == GL_LINE_LOOP)
        return 1;                   /* never the fast way whole: lines, in pieces */
    n = Vtx_Whole(mode, count);
    if (n == 0)
        return 0;
    if (n > 0xffffUL || (ULONG) c->lock_count > 0xffffUL)
        return 1;
    return (ULONG) (Need((ULONG) c->lock_count, Vd(c), n) > c->stream_size);
}

/* our index buffer, made at its first use (freed by Core_SplitFree) */
static ULONG *Buf(struct Walk *k)
{
    if (k->s->buf == NULL)
        k->s->buf = (ULONG *) k->c->env.alloc(k->c->env.env, CORE_SPLIT_MAX_IDX * 4);
    return k->s->buf;
}

/* one piece the fast way: the lock narrowed to [lo, hi] */
static void Fast(struct Walk *k, ULONG mode, ULONG n, ULONG type, const void *ix, ULONG start,
                 ULONG lo, ULONG hi, ULONG own)
{
    struct Core *c;
    ULONG si, i, f;
    ULONG *b;

    c = k->c;
    c->lock_first = (LONG) lo;
    c->lock_count = (LONG) (hi - lo + 1);
    c->lk_valid = 0;                /* the stream holds another range now */
    f = k->src.first + start;
    if (type == 0 && f + n > 0x10000UL && (b = Buf(k)) != NULL)
    {
        /* past 16-bit indices arrayrun.c draws vertex by vertex: a list */
        for (i = 0; i < n; i++)
            b[i] = f + i;
        type = GL_UNSIGNED_INT;
        ix = b;
        own = 1;
    }
    if (type == 0)
        Core_DrawArraysRun(c, mode, (LONG) f, (LONG) n);
    else
    {
        si = c->static_indices;
        if (own)
            c->static_indices = 0;  /* our buffer: the same address, other bytes */
        Core_DrawElements(c, mode, (LONG) n, type, ix);
        c->static_indices = si;
    }
    c->lock_first = k->lf;
    c->lock_count = k->lc;
    c->lk_valid = 0;
    k->s->pieces++;
}

/* vertex by vertex, as the whole draw went before: the lock off */
static void Slow(struct Walk *k, ULONG mode, ULONG n, ULONG type, const void *ix, ULONG start)
{
    struct Core *c;

    c = k->c;
    c->lock_count = 0;
    if (type == 0)
        Core_DrawArrays(c, mode, (LONG) (k->src.first + start), (LONG) n);
    else
        Core_DrawElements(c, mode, (LONG) n, type, ix);
    c->lock_count = k->lc;
    c->lk_valid = 0;
    k->s->slow++;
}

/* Fold indices [a, b) into the window [*lo, *hi]; 0 when one is outside
 * the program's lock */
static ULONG Span(const struct Walk *k, ULONG a, ULONG b, ULONG *lo, ULONG *hi)
{
    ULONG i, x;

    for (i = a; i < b; i++)
    {
        x = Ix(&k->src, i);
        if (x - (ULONG) k->lf >= (ULONG) k->lc)
            return 0;
        if (x < *lo)
            *lo = x;
        if (x > *hi)
            *hi = x;
    }
    return 1;
}

/* Modes that keep themselves: primitive p is indices [p*u, p*u + h + u);
 * a piece grows g primitives at a time (2 for triangle strips: every piece
 * starts at an even triangle) */
static void Direct(struct Walk *k, ULONG mode, ULONG count, ULONG u, ULONG h, ULONG g)
{
    ULONG prims, p0, p, pe, lo, hi, nlo, nhi;

    prims = (count >= h + u) ? (count - h) / u : 0;
    p0 = 0;
    while (p0 < prims)
    {
        /* the first grain, with the head */
        pe = (p0 + g < prims) ? p0 + g : prims;
        lo = 0xffffffffUL;
        hi = 0;
        if (!Span(k, p0 * u, pe * u + h, &lo, &hi) || hi - lo + 1 > k->w)
        {
            Slow(k, mode, (pe - p0) * u + h, k->src.type, At(&k->src, p0 * u), p0 * u);
            p0 = pe;
            continue;
        }
        p = pe;
        while (p < prims)
        {
            pe = (p + g < prims) ? p + g : prims;
            nlo = lo;
            nhi = hi;
            if (!Span(k, p * u + h, pe * u + h, &nlo, &nhi) || nhi - nlo + 1 > k->w
                || (pe - p0) * u + h > CORE_SPLIT_MAX_IDX)
                break;
            lo = nlo;
            hi = nhi;
            p = pe;
        }
        Fast(k, mode, (p - p0) * u + h, k->src.type,
             (k->src.type != 0) ? At(&k->src, p0 * u) : NULL, p0 * u, lo, hi, 0);
        p0 = p;
    }
}

/* group j of a converted mode: its indices (positions in the source) */
static ULONG Group(ULONG mode, ULONG count, ULONG j, ULONG *at)
{
    if (mode == GL_LINE_LOOP)
    {
        at[0] = j;
        at[1] = (j + 1 < count) ? j + 1 : 0;
        return 2;
    }
    (void) mode;                    /* GL_TRIANGLE_FAN, GL_POLYGON: the fan */
    at[0] = 0;
    at[1] = j + 1;
    at[2] = j + 2;
    return 3;
}

static void Put(ULONG *buf, ULONG wide, ULONG i, ULONG x)
{
    if (wide)
        buf[i] = x;
    else
        ((UWORD *) buf)[i] = (UWORD) x;
}

/* Fans, polygons, line loops: triangles or lines in our buffer */
static void Converted(struct Walk *k, ULONG mode, ULONG count)
{
    ULONG groups, j, m, i, n, x, lo, hi, nlo, nhi, ok, wide, type, omode;
    ULONG at[3];
    ULONG one[3];

    if (Buf(k) == NULL)
    {
        Slow(k, mode, count, k->src.type, k->src.idx, 0);      /* no memory: the old way */
        return;
    }
    groups = (mode == GL_LINE_LOOP) ? count : count - 2;
    omode = (mode == GL_LINE_LOOP) ? GL_LINES : GL_TRIANGLES;
    wide = (ULONG) ((ULONG) k->lf + (ULONG) k->lc > 0x10000UL);
    type = wide ? GL_UNSIGNED_INT : GL_UNSIGNED_SHORT;
    n = 0;
    lo = 0xffffffffUL;
    hi = 0;
    for (j = 0; j < groups; j++)
    {
        m = Group(mode, count, j, at);
        nlo = lo;
        nhi = hi;
        ok = 1;
        for (i = 0; i < m && ok; i++)
            ok = Span(k, at[i], at[i] + 1, &nlo, &nhi);
        if (ok && nhi - nlo + 1 <= k->w && n + m <= CORE_SPLIT_MAX_IDX)
        {
            for (i = 0; i < m; i++)
                Put(k->s->buf, wide, n++, Ix(&k->src, at[i]));
            lo = nlo;
            hi = nhi;
            continue;
        }
        if (n != 0)
            Fast(k, omode, n, type, k->s->buf, 0, lo, hi, 1);
        n = 0;
        lo = 0xffffffffUL;
        hi = 0;
        /* the group alone */
        nlo = lo;
        nhi = hi;
        ok = 1;
        for (i = 0; i < m && ok; i++)
            ok = Span(k, at[i], at[i] + 1, &nlo, &nhi);
        if (ok && nhi - nlo + 1 <= k->w)
        {
            for (i = 0; i < m; i++)
                Put(k->s->buf, wide, n++, Ix(&k->src, at[i]));
            lo = nlo;
            hi = nhi;
        }
        else
        {
            for (i = 0; i < m; i++)
            {
                x = Ix(&k->src, at[i]);
                one[i] = x;
            }
            Slow(k, omode, m, GL_UNSIGNED_INT, one, 0);
        }
    }
    if (n != 0)
        Fast(k, omode, n, type, k->s->buf, 0, lo, hi, 1);
}

static void Walk(struct Core *c, struct CoreSplit *s, ULONG mode, ULONG count, ULONG type,
                 const void *idx, ULONG first)
{
    struct Walk k;

    k.c = c;
    k.s = s;
    k.src.type = type;
    k.src.idx = idx;
    k.src.first = first;
    k.lf = c->lock_first;
    k.lc = c->lock_count;
    k.w = Window(c, Vd(c));
    s->draws++;
    switch (mode)
    {
    case GL_POINTS:         Direct(&k, mode, count, 1, 0, 1); break;
    case GL_LINES:          Direct(&k, mode, count, 2, 0, 1); break;
    case GL_LINE_STRIP:     Direct(&k, mode, count, 1, 1, 1); break;
    case GL_TRIANGLES:      Direct(&k, mode, count, 3, 0, 1); break;
    case GL_TRIANGLE_STRIP: Direct(&k, mode, count, 1, 2, 2); break;
    case GL_QUADS:          Direct(&k, mode, count, 4, 0, 1); break;
    case GL_QUAD_STRIP:     Direct(&k, mode, count, 2, 2, 1); break;
    case GL_LINE_LOOP:
        if (count >= 2)
            Converted(&k, mode, count);
        break;
    default:                /* GL_TRIANGLE_FAN, GL_POLYGON */
        if (count >= 3)
            Converted(&k, mode, count);
        break;
    }
}

void Core_DrawElementsSplit(struct Core *c, struct CoreSplit *s, ULONG mode, LONG count,
                            ULONG type, const void *idx)
{
    if (count <= 0 || idx == NULL
        || (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT)
        || !Big(c, mode, (ULONG) count))
    {
        Core_DrawElements(c, mode, count, type, idx);   /* fits, or its errors */
        return;
    }
    Walk(c, s, mode, (ULONG) count, type, idx, 0);
}

void Core_DrawArraysSplit(struct Core *c, struct CoreSplit *s, ULONG mode, LONG first,
                          LONG count)
{
    if (first < 0 || count <= 0 || first < c->lock_first
        || first + count > c->lock_first + c->lock_count || !Big(c, mode, (ULONG) count))
    {
        Core_DrawArraysRun(c, mode, first, count);      /* fits, or its errors */
        return;
    }
    Walk(c, s, mode, (ULONG) count, 0, NULL, (ULONG) first);
}

void Core_SplitFree(struct Core *c, struct CoreSplit *s)
{
    if (s->buf != NULL)
        c->env.free(c->env.env, s->buf, CORE_SPLIT_MAX_IDX * 4);
    s->buf = NULL;
}
