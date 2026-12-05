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
 */
#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "arrayfetch.h"

#define UK_STATIC_ANY 0x53544134UL   /* a lit layout keyed by address */

/* A big-endian longword at p (array.c's LOAD_BE32: the 68k's own load,
 * byte by byte elsewhere so the host tests read what the 68k reads) */
#if defined(__GNUC__) && defined(__mc68000__)
#define LIT_BE32(p) (*(const ULONG *) (const void *) (p))
#else
#define LIT_BE32(p) (((ULONG) (p)[0] << 24) | ((ULONG) (p)[1] << 16) | ((ULONG) (p)[2] << 8) \
                     | (ULONG) (p)[3])
#endif

/* GLQuake's interpolated models (card effects step 4: alerp.vp takes pose
 * 2 in the normal): x y z and nx ny nz floats, a colour of A R G B bytes,
 * unit 0's s t floats, into a byte-swapping stream -- every dword moves as
 * bits, as array.c's PackXyzArgbSt does for the unlit layout (the colour:
 * the source longword rotated left by 8 = Core_Color4ub's dword swapped).
 * MEASURED 2026-12-05 (Hamiller, GLQuake demo1, PC samples): the general
 * loop below, a Fetch per vertex, was 1.3 % of the frame. */
static void PackXyzNArgbSt(ULONG *out, ULONG vd, const UBYTE *vp, ULONG vs, const UBYTE *np,
                           ULONG ns, const UBYTE *cp, ULONG cs, const UBYTE *tp, ULONG ts,
                           ULONG count)
{
    const ULONG *v;
    ULONG b0, b1, b2;

    while (count-- > 0)
    {
        v = (const ULONG *) (const void *) vp;
        b0 = v[0];
        b1 = v[1];
        b2 = v[2];
        R2_SWAPI(b0);
        R2_SWAPI(b1);
        R2_SWAPI(b2);
        out[0] = b0;
        out[1] = b1;
        out[2] = b2;
        v = (const ULONG *) (const void *) np;
        b0 = v[0];
        b1 = v[1];
        b2 = v[2];
        R2_SWAPI(b0);
        R2_SWAPI(b1);
        R2_SWAPI(b2);
        out[3] = b0;
        out[4] = b1;
        out[5] = b2;
        b0 = LIT_BE32(cp);
        out[6] = (b0 << 8) | (b0 >> 24);
        v = (const ULONG *) (const void *) tp;
        b0 = v[0];
        b1 = v[1];
        R2_SWAPI(b0);
        R2_SWAPI(b1);
        out[7] = b0;
        out[8] = b1;
        out += vd;
        vp += vs;
        np += ns;
        cp += cs;
        tp += ts;
    }
}

/* Vertices first .. first + n - 1 of the arrays into the stream at p, vd
 * dwords apart, as vertex.c's EmitLit sends them: x y z, nx ny nz, colour,
 * s t per unit on. Without a normal array every vertex takes the current
 * normal. */
void Core_PackLit(struct Core *c, ULONG *p, ULONG first, ULONG n, ULONG vd, ULONG units)
{
    float pos[4];
    ULONG b[11];
    ULONG i;
    ULONG k;
    ULONG m;

    if (units == 1 && c->cs->swap && !c->no_fast && c->va.type == GL_FLOAT && c->va.size == 3
        && c->na.enabled && c->na.type == GL_FLOAT && c->ca.enabled
        && c->ca.type == MGL_UBYTE_ARGB && c->ta[0].enabled && c->ta[0].type == GL_FLOAT
        && c->ta[0].size >= 2)
    {
        PackXyzNArgbSt(p, vd, Elem(&c->va, first), c->va.stride ? c->va.stride : 12,
                       Elem(&c->na, first), c->na.stride ? c->na.stride : 12,
                       Elem(&c->ca, first), c->ca.stride ? c->ca.stride : 4,
                       Elem(&c->ta[0], first),
                       c->ta[0].stride ? c->ta[0].stride : c->ta[0].size * 4, n);
        return;
    }
    for (i = 0; i < n; i++, p += vd)
    {
        Fetch(c, first + i, pos);
        if (c->na.enabled)
            FetchNormal(c, first + i);
        b[0] = R2_FBITS(pos[0]);
        b[1] = R2_FBITS(pos[1]);
        b[2] = R2_FBITS(pos[2]);
        b[3] = R2_FBITS(c->cur_normal[0]);
        b[4] = R2_FBITS(c->cur_normal[1]);
        b[5] = R2_FBITS(c->cur_normal[2]);
        b[6] = c->cur_color;
        m = 7;
        if (units & 1)
        {
            b[m++] = R2_FBITS(c->cur_st[0][0]);
            b[m++] = R2_FBITS(c->cur_st[0][1]);
        }
        if (units & 2)
        {
            b[m++] = R2_FBITS(c->cur_st[1][0]);
            b[m++] = R2_FBITS(c->cur_st[1][1]);
        }
        for (k = 0; k < m; k++)
        {
            if (c->cs->swap)
                R2_SWAPI(b[k]);
            p[k] = b[k];
        }
    }
}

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
