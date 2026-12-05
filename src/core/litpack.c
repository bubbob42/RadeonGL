/*
 * litpack.c -- the lit layouts of locked arrays packed into the stream
 * (Core_PackLit, from arraylit.c 2026-12-05), with GLQuake's
 * interpolated-model layout straight through (PackXyzNArgbSt, card
 * effects step 4).
 *
 * LINKED BEHIND EVERY OTHER OBJECT (Makefile CORE_FINAL): the fast path
 * grew arraylit.o by 380 bytes, which moved every object behind it --
 * cardflip.o, cardwait.o and rgltable.o among them -- and cost GLQuake,
 * which never comes here, 0.78 % (MEASURED 2026-12-05, Hamiller, six
 * pads against 0.60; branch lerp-pack). arraylit.o keeps its 0.60 bytes
 * with a pad where Core_PackLit was.
 */
#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "arrayfetch.h"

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

