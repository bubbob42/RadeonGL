/*
 * texswap.c -- textures swapped out to fast RAM (2026-12-04, branch
 * vram-experimental; docs/concept-texture-memory-2026-12.md, step C).
 *
 * Up to 0.60 a texture that found no room in the heap was simply missing
 * (drawn white: a tester's Quake mod showed its menu that way). Now, after
 * a grown upload cache has given back what it can, the least recently drawn
 * textures give their card memory away, and come back when they are bound
 * again:
 *
 *  - copies after pressure (the user, 2026-12-04, after the first A/B: a
 *    copy at every upload cost GLQuake 6 to 11 %, its lightmaps go up every
 *    frame): no copies while every texture fits. The first time the heap
 *    runs short (the first Core_TexSwapOut call) swap_armed is set; from
 *    then on every texture allocated keeps a copy of its storage in fast
 *    RAM, kept current by every upload (texture.c Upload writes the copy
 *    first and then its rows to the card -- no card reads). A texture with
 *    no copy (from before, or fast RAM was short) is read back from the
 *    card when it goes (the fallback);
 *  - who goes: bound on no unit, not drawn since the GPU was last idle
 *    (use_epoch: the GPU may still read it), the oldest use_epoch first;
 *    never a bitmap view (texview.c) or a texture tex13.c stores (cube
 *    maps, ARGB1555): those stay as they were;
 *  - back: Core_BindTexture brings a swapped-out texture back before it is
 *    bound, so a draw never meets one (a bound texture is never swapped out).
 *    A texture that cannot come back is drawn white, as before.
 *  - RadeonGLSwap=0 (swap_off): no copies, no swapping -- 0.60's way.
 *
 * Linked last (Makefile CORE_LAST). Nothing here runs while every texture
 * fits: no copy is made, Upload takes its 0.60 path.
 */

#include "core.h"

ULONG *Core_TexShadowAlloc(struct Core *c, struct CoreTex *t)
{
    if (c->swap_off || !c->swap_armed || t->view != 0 || t->x13 || t->bytes == 0 || t->shadow != NULL)
        return t->shadow;
    t->shadow = (ULONG *) c->env.alloc(c->env.env, t->bytes);
    if (t->shadow != NULL)
        c->stat_shadow_bytes += t->bytes;
    return t->shadow;
}

void Core_TexShadowFree(struct Core *c, struct CoreTex *t)
{
    if (t->shadow != NULL)
    {
        c->env.free(c->env.env, t->shadow, t->bytes);
        c->stat_shadow_bytes -= t->bytes;
        t->shadow = NULL;
    }
    t->out = 0;
}

/* where the heap is now: a back end's video RAM may have moved (Upload's
 * way). 0: out of reach */
static ULONG Reach(struct Core *c)
{
    ULONG *p;

    if (c->vram_begin == NULL)
        return 1;
    p = c->vram_begin(c->env.env);
    if (p == NULL)
    {
        c->stat_vram_lost++;
        return 0;
    }
    c->heap.cpu = p;
    return 1;
}

static void Leave(struct Core *c)
{
    if (c->vram_end != NULL)
        c->vram_end(c->env.env);
}

ULONG Core_TexToVram(struct Core *c, struct CoreTex *t, ULONG off, ULONG bytes)
{
    ULONG *d;
    const ULONG *s;
    ULONG n;

    if (t->gpu == 0 || t->shadow == NULL || !Reach(c))
        return 0;
    d = c->heap.cpu + (t->gpu - c->heap.gpu + off) / 4;
    s = t->shadow + off / 4;
    for (n = (bytes + 3) / 4; n != 0; n--)
        *d++ = *s++;
    Leave(c);
    return 1;
}

/* no copy (fast RAM was short at its allocation): read the card back now */
static ULONG ReadBack(struct Core *c, struct CoreTex *t)
{
    ULONG *d;
    const ULONG *s;
    ULONG n;

    t->shadow = (ULONG *) c->env.alloc(c->env.env, t->bytes);
    if (t->shadow == NULL)
        return 0;
    if (!Reach(c))
    {
        c->env.free(c->env.env, t->shadow, t->bytes);
        t->shadow = NULL;
        return 0;
    }
    s = c->heap.cpu + (t->gpu - c->heap.gpu) / 4;
    d = t->shadow;
    for (n = t->bytes / 4; n != 0; n--)
        *d++ = *s++;
    Leave(c);
    c->stat_shadow_bytes += t->bytes;
    c->stat_swap_back++;
    return 1;
}

ULONG Core_TexSwapOut(struct Core *c, const struct CoreTex *keep)
{
    struct CoreTex *t;
    struct CoreTex *best;
    ULONG i;
    ULONG u;
    ULONG bound;

    if (c->swap_off || c->tex == NULL)
        return 0;
    c->swap_armed = 1;              /* the heap ran short: copies from now on */
    best = NULL;
    for (i = 1; i < CORE_MAX_TEX; i++)
    {
        t = c->tex[i];
        if (t == NULL || t == keep || t->gpu == 0 || t->view != 0 || t->x13
            || t->use_epoch == c->epoch)
            continue;
        bound = 0;
        for (u = 0; u < CORE_UNITS; u++)
            if (c->bound[u] == i)
                bound = 1;
        if (bound)
            continue;
        if (best == NULL || t->use_epoch < best->use_epoch)
            best = t;
    }
    if (best == NULL)
        return 0;
    if (best->shadow == NULL && !ReadBack(c, best))
        return 0;                   /* no fast RAM either: it stays */
    Heap_Free(c, best->gpu - c->heap.gpu);
    best->gpu = 0;
    best->out = 1;
    c->stat_swap_out++;
    return 1;
}

ULONG Core_TexSwapIn(struct Core *c, struct CoreTex *t)
{
    ULONG off;

    if (!t->out || t->shadow == NULL)
        return 0;
    off = Heap_Alloc(c, t->bytes, 32);
    while (off == 0xffffffffUL && (Core_UCacheShrink(c) || Core_TexSwapOut(c, t)))
        off = Heap_Alloc(c, t->bytes, 32);
    if (off == 0xffffffffUL)
        return 0;                   /* no room even so: it stays out, drawn white */
    t->gpu = c->heap.gpu + off;
    if (!Core_TexToVram(c, t, 0, t->bytes))
    {
        Heap_Free(c, off);
        t->gpu = 0;
        return 0;
    }
    t->out = 0;
    c->stat_swap_in++;
    c->stat_swap_bytes += t->bytes;
    return 1;
}
