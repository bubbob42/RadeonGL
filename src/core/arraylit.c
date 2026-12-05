/*
 * arraylit.c -- the rare layouts of locked arrays (2026-11-08, for
 * Reflector's lit meshes): lit or sphere-mapped vertices, which carry a
 * normal after the position, into the stream; and the upload cache's key
 * for them under GL_RGL_STATIC_ARRAYS_HINT.
 *
 * Not in array.c: code added there moved everything linked after it and
 * cost GLQuake ~0.8% on the 68060, the work dword for dword the same
 * (MEASURED 2026-11-08; the same layout effect as lib/rgllight.c's the
 * night before). The Makefile links this module last. A static key for
 * unlit layouts GLQuake does not use as well (VertexKey's fall-through)
 * grew the inlined VertexKey and was 0.7% slow again (measured with vsync
 * on, 2026-11-08): lit only. Since 2026-11-12 also unlit draws with no
 * texture unit on (GLTron's shadows), through VertexKey's first test.
 * Since 2026-12-05 the packing itself is in litpack.c (see the pad below).
 */
#include "core.h"
#include "coreint.h"
#include "r200reg.h"

#define UK_STATIC_ANY 0x53544134UL   /* a lit layout keyed by address */

/* Core_PackLit lives in litpack.c, linked behind everything (2026-12-05):
 * this pad keeps the functions below and every object behind this one at
 * 0.60's places -- the bytes of Core_PackLit and the helpers it inlined
 * from arrayfetch.h (0x69c; check with objdump -t that KeyArray stays at
 * 0x69c and the object at 0x93c). Remove with the next accepted layout
 * change. */
const char Core_PackLitPad[0x69c] = "layout pad";

/* One array of the draw into a static key: where it is, the first vertex,
 * its stride, type and size */
static void KeyArray(const struct CoreArray *a, ULONG first, ULONG *h)
{
    UMIX(h[0], h[1], (ULONG) (unsigned long) a->ptr);
    UMIX(h[0], h[1], (ULONG) ((((unsigned long) a->ptr) >> 16) >> 16));
    UMIX(h[0], h[1], first);
    UMIX(h[0], h[1], (a->stride << 16) ^ (a->type << 4) ^ a->size);
}

/* Under GL_RGL_STATIC_ARRAYS_HINT a lit draw is keyed by its arrays'
 * addresses and by the current values that stand in for disabled ones;
 * nothing is read. The program promised the bytes stay. Returns 1 (a key
 * in h[0], h[1]). */
ULONG Core_StaticKey(struct Core *c, ULONG first, ULONG lcount, ULONG units, ULONG *h)
{
    ULONG u;

    h[0] = 2166136261UL ^ UK_STATIC_ANY ^ c->static_gen;
    h[1] = UK_STATIC_ANY ^ lcount;
    UMIX(h[0], h[1], c->static_tag);
    UMIX(h[0], h[1], units | (c->vnorm << 8) | (c->ca.enabled << 9) | (c->na.enabled << 10));
    KeyArray(&c->va, first, h);
    if (c->ca.enabled)
        KeyArray(&c->ca, first, h);
    else
        UMIX(h[0], h[1], c->cur_color);
    for (u = 0; u < CORE_NARROW; u++)
    {
        if (!(units & (1UL << u)))
            continue;
        if (c->ta[u].enabled)
            KeyArray(&c->ta[u], first, h);
        else
        {
            UMIX(h[0], h[1], R2_FBITS(c->cur_st[u][0]));
            UMIX(h[0], h[1], R2_FBITS(c->cur_st[u][1]));
        }
    }
    if (c->vnorm)
    {
        if (c->na.enabled)
            KeyArray(&c->na, first, h);
        else
        {
            UMIX(h[0], h[1], R2_FBITS(c->cur_normal[0]));
            UMIX(h[0], h[1], R2_FBITS(c->cur_normal[1]));
            UMIX(h[0], h[1], R2_FBITS(c->cur_normal[2]));
        }
    }
    return 1;
}

/* The upload cache (array.c UAlloc) has no room in this epoch. 2026-11-14 (Reflector's 64,703-vertex model under
 * the static hint, the checker: indices past the arrays): the search had
 * moved the entries it passed over (this epoch's) to the queue's tail, but
 * ucache_pos stayed where the search began -- the queue no longer ran in
 * the ring's order from it, and UClear, which looks at the head only, then
 * gave a later allocation room on top of an entry this epoch still draws
 * from. The position goes to where the search stopped, after the entries
 * it moved: the order holds again (test_static_lit_overflow). */
ULONG Core_UFull(struct Core *c, ULONG next)
{
    if (next != 0)
        c->ucache_pos = (next >= c->ucache_size) ? 0 : next;
    c->ufull_epoch = c->epoch;
    return 0xffffffffUL;
}
