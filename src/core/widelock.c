/*
 * widelock.c -- the locked-array fast path of the wide draws (2026-11-30):
 * glDrawArrays and glDrawElements with a cube map or a unit above 1 on
 * (tex13.c sets wide_on) pack each locked vertex once into the stream and
 * let the card walk the indices (Tex13_DrawLocked, below). Without it they
 * go vertex by vertex as before, in tex13.c (Tex13_DrawArraysEach,
 * Tex13_DrawElementsEach).
 *
 * Kept out of tex13.c and linked LAST, behind every other object of the
 * library (Makefile CORE_LAST): GLQuake never draws wide, but it measured
 * 0.4 % slower with the fast path inside tex13.c (ab_wide.sh, six pads: the
 * library's objects behind it moved), and still 0.8 % with tex13.o padded
 * to its 0.23 size (ab_wide2.sh: tex13's own functions had moved). tex13.c
 * now differs from 0.23 in the two names alone, so tex13.o keeps 0.23's
 * bytes and nothing GLQuake runs moves. FetchWide is tex13.c's, copied:
 * sharing it would change tex13.o.
 */

#include <exec/types.h>
#include <stddef.h>
#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "arrayfetch.h"

/* --- tex13.c's FetchWide (a copy, see above) ---------------------------------------------- */

/* pos NULL: the attributes alone (glArrayElement without a vertex array,
 * which must not read the vertex pointer: compat.c's way does the same) */
static void FetchWide(struct Core *c, ULONG i, float *pos)
{
    const UBYTE *p;
    ULONG u;
    ULONG t;

    if (pos != NULL)
        Fetch(c, i, pos);           /* the colour, units 0 and 1's s and t, the position */
    else
        FetchAttribs(c, i);
    for (u = 0; u < CORE_UNITS; u++)
    {
        if (!c->ta[u].enabled)
            continue;
        p = Elem(&c->ta[u], i);
        t = c->ta[u].type;
        if (u >= CORE_NARROW)
        {
            c->cur_st[u][0] = Comp(p, t, 0);
            c->cur_st[u][1] = (c->ta[u].size >= 2) ? Comp(p, t, 1) : 0.0f;
        }
        c->cur_r[u] = (c->ta[u].size >= 3) ? Comp(p, t, 2) : 0.0f;
    }
}

/* --- Wide draws on locked arrays (2026-11-30) ----------------------------------------------
 * GLBench's Motherboard (7.6 fps) and Demo Party: a sphere with a cube map,
 * a mesh range with reflection-map texgen, a board on four units -- every
 * draw with a cube map or a unit above 1 is wide, and wide draws went
 * vertex by vertex above: the full fetch and the full vertex on the bus
 * for every INDEX, locked arrays or not (a 28 x 18 sphere: ~3,000 fetches
 * and ~145 KB a frame). Here a draw inside the program's lock packs each
 * locked vertex once into the stream, in the wide layout Tex13_Emit
 * writes (x y z, the normal when lit, the colour, s t and a cube unit's r
 * for every unit on), and the card walks the indices (as DrawLocked does
 * for the narrow layout, array.c). No upload cache yet: its entries are
 * keyed for units 0 and 1 only, and array.c holds GLQuake's hot code.
 * FALSE: not this way, the caller goes vertex by vertex as before (V30's
 * little-endian arrays, no lock or stream, an index outside the lock). */

static ULONG WideIndex(ULONG type, const void *idx, ULONG i)
{
    if (type == GL_UNSIGNED_BYTE)
        return ((const UBYTE *) idx)[i];
    if (type == GL_UNSIGNED_SHORT)
        return ((const UWORD *) idx)[i];
    return ((const ULONG *) idx)[i];
}

static ULONG Tex13_DrawLocked(struct Core *c, ULONG mode, ULONG n, ULONG type, const void *idx,
                              ULONG first, ULONG lcount)
{
    struct R2Aos aos;
    ULONG units, vd, vbytes, ibytes, voff, ioff, k, i, a, b, g;
    ULONG *base, *heap, *p;
    float pos[4];

    if (n == 0)
        return 1;                   /* GL draws nothing */
    if (n > 0xffffUL || lcount > 0xffffUL || lcount == 0)
        return 0;
    for (i = 0; i < n; i++)
        if (WideIndex(type, idx, i) - first >= lcount)
            return 0;               /* outside the lock: vertex by vertex */
    units = Core_UnitsOn(c);
    c->units_on = units;            /* what Tex13_Emit packs (Core_Begin sets it for glBegin) */
    vd = Tex13_Dw(c, units);
    vbytes = (lcount * vd * 4 + 31) & ~31UL;
    ibytes = (((n + 1) / 2) * 4 + 31) & ~31UL;
    if (vbytes + ibytes > c->stream_size)
        return 0;                   /* never fits */
    CORE_ROOM(c, CORE_DRAW_DW);
    if (c->stream_pos + vbytes + ibytes > c->stream_size)
    {
        /* the stream is full: wait for the GPU, then from 0 (array.c StreamWrap) */
        if (c->env.wait_idle != NULL)
            c->env.wait_idle(c->env.env);
        c->stat_idle_waits++;
        c->stat_stream_wraps++;
        Core_GpuIdle(c);
    }
    base = c->stream_cpu;
    if (c->stream_direct)
    {
        heap = c->vram_begin(c->env.env);
        if (heap == NULL)
        {
            c->stat_vram_lost++;
            return 0;
        }
        c->heap.cpu = heap;
        base = heap + c->stream_off / 4;
    }
    voff = c->stream_off + c->stream_pos;
    c->stream_pos += vbytes;
    p = base + (voff - c->stream_off) / 4;
    for (k = 0; k < lcount; k++)
    {
        if (c->vnorm && c->na.enabled)
            FetchNormal(c, first + k);
        FetchWide(c, first + k, pos);   /* the current values: what Tex13_Emit packs */
        Tex13_Emit(c, p + k * vd, R2_FBITS(pos[0]), R2_FBITS(pos[1]), R2_FBITS(pos[2]));
    }
    /* the indices rebased to the lock, two to a dword, the first in the
     * low half (array.c DrawLocked) */
    ioff = c->stream_off + c->stream_pos;
    c->stream_pos += ibytes;
    p = base + (ioff - c->stream_off) / 4;
    for (i = 0; i < n; i += 2)
    {
        a = WideIndex(type, idx, i) - first;
        b = (i + 1 < n) ? WideIndex(type, idx, i + 1) - first : 0;
        g = (b << 16) | a;
        if (c->cs->swap)
            R2_SWAPI(g);
        p[i / 2] = g;
    }
    if (c->stream_direct)
        c->vram_end(c->env.env);    /* before anything that may flush */
    c->lk_valid = 0;                /* the narrow lock's packed copy is not this */
    Core_Validate(c);
    Hw_VertexFormat(c, units);
    Core_MarkTextures(c, units);
    aos.comps = vd;
    aos.stride = vd;
    aos.gpu = c->heap.gpu + voff;
    R2E_LoadVbpntr(c->cs, 1, &aos);
    R2E_DrawIndexed(c->cs, Vtx_HwPrim(mode) | R_VF_COLOR_ORDER_RGBA | R_VF_TCL_OUTPUT_VTX_ENABLE,
                    n, c->heap.gpu + ioff, lcount);
    c->stat_lock_draws++;
    c->stat_lock_uploads++;
    c->stat_stream_bytes += lcount * vd * 4 + ((n + 1) / 2) * 4;
    return 1;
}

/* the wide fast path's conditions (the caller checked the vertex array,
 * the count and the scissor) */
static BOOL WideLockable(struct Core *c, ULONG mode)
{
    return (BOOL) (c->lock_count > 0 && c->stream_size != 0 && c->array_xform && !IN_BEGIN(c)
                   && mode != GL_LINE_LOOP && mode <= GL_POLYGON);
}

void Tex13_DrawArrays(struct Core *c, ULONG mode, LONG first, LONG count)
{
    LONG i;
    UWORD *ix;
    ULONG n;

    /* inside the lock: its run as 16-bit indices (arrayrun.c's buffer) */
    if (c->va.enabled && count > 0 && !CORE_SCISSOR_EMPTY(c) && WideLockable(c, mode)
        && first >= c->lock_first && first + count <= c->lock_first + c->lock_count
        && first + count <= 0x10000L)
    {
        n = (ULONG) count;
        if (n > c->da_ix_n)
        {
            Core_DrawArraysRunFreeBase(c);
            c->da_ix = (UWORD *) c->env.alloc(c->env.env, ((n + 255) & ~255UL) * 2);
            if (c->da_ix != NULL)
                c->da_ix_n = (n + 255) & ~255UL;
        }
        if (c->da_ix != NULL)
        {
            ix = c->da_ix;
            for (i = 0; i < count; i++)
                ix[i] = (UWORD) (first + i);
            if (Tex13_DrawLocked(c, mode, Vtx_Whole(mode, n), GL_UNSIGNED_SHORT, ix,
                                 (ULONG) c->lock_first, (ULONG) c->lock_count))
                return;
        }
    }
    Tex13_DrawArraysEach(c, mode, first, count);
}

void Tex13_DrawElements(struct Core *c, ULONG mode, LONG count, ULONG type, const void *idx)
{
    if (c->va.enabled && count > 0 && idx != NULL && !CORE_SCISSOR_EMPTY(c) && WideLockable(c, mode)
        && Tex13_DrawLocked(c, mode, Vtx_Whole(mode, (ULONG) count), type, idx, (ULONG) c->lock_first,
                            (ULONG) c->lock_count))
        return;
    Tex13_DrawElementsEach(c, mode, count, type, idx);
}
