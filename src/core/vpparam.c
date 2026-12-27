/*
 * vpparam.c -- a vertex program's parameters: what a client sets, and what
 * the card gets before a draw (2026-12-23, out of vprog.c, linked last).
 *
 * MEASURED (OMEGA TIDE on Hamiller, docs/hw/radeongl-opportunities-2026-
 * 12-23.md): each object's new modelview matrix sent every parameter of
 * the program again, constants included, 2.2 ms a frame. Now the card gets
 * the vectors whose bits differ from what it holds (CoreVPState.pbuf), in
 * runs: a run's header is five dwords, a vector four, so runs one vector
 * apart go as one.
 *
 * Everything goes out again (p_serial 0) with a program's bind or load,
 * after a rebase, and whenever SE_VAP_CNTL's program bit was off in
 * between (every clear and present): the fixed function's lights and fog
 * at 0x028-0x05f land in the parameter bank at 0x100 as well, as its
 * matrices land in the instructions (vprog.c; MEASURED 2026-12-24, GLBank),
 * and a constant is not healed by the next object's matrix any more. Over
 * 96 parameters: vplarge.c.
 *
 * The other way round (2026-12-27): row 93 of a program here is 0x15d, the
 * copy of the fog's vector the fixed function reads. A program that wrote it
 * asks for D_FOG at its end (b0_used, vpfinal.c), or fog that stayed on had
 * its coefficients from the program up to the next glFog or the frame's end.
 */

#include <exec/types.h>
#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "r2emit.h"
#include "r2pvs.h"

#include "vpmatrix.h"               /* Inverse4, Put4, MatrixOf, MatrixRow */

/* A value set again is no change: nothing to send */
void VProg_Env(struct Core *c, ULONG i, const float *v)
{
    struct CoreVPState *s;

    s = VProg_State(c);
    if (s == NULL || i >= VP_MAX_PARAM)
        return;
    if (Put4((ULONG *) (void *) s->env[i], (const ULONG *) (const void *) v))
        s->env_ver++;
}

void VProg_Local(struct CoreVProg *p, ULONG i, const float *v)
{
    if (i >= VP_MAX_PARAM)
        return;
    if (Put4((ULONG *) (void *) p->local[i], (const ULONG *) (const void *) v))
        p->local_ver++;
}

/* The parameters' sources changed since they were sent? The texture
 * matrices carry no version (matrix.c sets D_TEXGEN alone: GLQuake's hot
 * code stays as it is), so a program that binds one keeps a copy of it and
 * compares (audit vcore-3) */
static ULONG ParamsStale(struct Core *c, struct CoreVPState *s, const struct CoreVProg *p)
{
    const ULONG *m;
    ULONG u, k;

    if (s->p_serial != p->serial || s->p_local != p->local_ver || s->p_env != s->env_ver
        || s->p_mv != c->mv[c->mv_top].ver || s->p_proj != c->proj[c->proj_top].ver)
        return 1;
    for (u = 0; u < CORE_UNITS && u < 6; u++)
        if (p->texm_mask & (1UL << u))
        {
            m = (const ULONG *) (const void *) c->texm[u][c->tex_top[u]].m;
            for (k = 0; k < 16; k++)
                if (m[k] != s->p_texm[u][k])
                    return 1;
        }
    return 0;
}

/* The parameters the card lacks */
void VProg_SendParams(struct Core *c, struct CoreVPState *s, const struct CoreVProg *p)
{
    ULONG changed[(VP_MAX_PARAM + 31) / 32];
    float inv[16];
    float f[4];
    const float *m;
    const ULONG *src;
    ULONG *v;
    ULONG i, k, n, kind, a, b, w, prm, key, mkey, base, first, full, mv, proj, local, env;

    if (p->nparams == 0 || !ParamsStale(c, s, p))
        return;
    v = s->pbuf;                    /* what the card holds, unless full */
    full = (s->p_serial != p->serial || VProg_Bank0) ? 1UL : 0UL;
    mv = (s->p_mv != c->mv[c->mv_top].ver) ? 1UL : 0UL;
    proj = (s->p_proj != c->proj[c->proj_top].ver) ? 1UL : 0UL;
    local = (s->p_local != p->local_ver) ? 1UL : 0UL;
    env = (s->p_env != s->env_ver) ? 1UL : 0UL;
    if (full)
        for (i = 0; i < p->nparams * 4; i++)
            v[i] = 0;
    for (i = 0; i < (VP_MAX_PARAM + 31) / 32; i++)
        changed[i] = 0;
    m = NULL;
    mkey = 0xffffffffUL;
    n = full ? p->nbind : p->nlive;         /* the constants with the program alone */
    for (i = 0; i < n; i++)
    {
        w = p->bind[i * 2];
        prm = RVP_HI(w);
        kind = RVP_LO(w);
        a = RVP_HI(p->bind[i * 2 + 1]);
        b = RVP_LO(p->bind[i * 2 + 1]);
        if (kind == RVP_BIND_MATRIX)
        {
            if (!full && ((a == RVP_MTX_MODELVIEW && !mv) || (a == RVP_MTX_PROJECTION && !proj)
                          || (a == RVP_MTX_MVP && !mv && !proj)))
                continue;
            /* a matrix's rows come one after the other: its product or
             * inverse once, not once a row */
            key = (a << 16) | (b & RVP_MTXF_INVERSE);
            if (key != mkey)
            {
                m = MatrixOf(c, a);
                if (b & RVP_MTXF_INVERSE)
                {
                    Inverse4(inv, m);
                    m = inv;
                }
                mkey = key;
            }
            MatrixRow(m, b, f);
            src = (const ULONG *) (const void *) f;
        }
        else if (kind == RVP_BIND_LOCAL)
        {
            if (!full && !local)
                continue;
            src = (const ULONG *) (const void *) p->local[a];
        }
        else if (kind == RVP_BIND_ENV)
        {
            if (!full && !env)
                continue;
            src = (const ULONG *) (const void *) s->env[a];
        }
        else
            src = (const ULONG *) (const void *) p->konst[a];
        if (Put4(v + prm * 4, src))
            changed[prm >> 5] |= 1UL << (prm & 31);
    }
    base = VProg_Bank0 ? R2PVS_PARAM0 : R2PVS_PARAM1;
    if (full)
    {
        R2E_Vectors(c->cs, base, p->nparams * 4, v);
        if (p->nparams > VP_FOG_ROW)
            s->b0_used |= D_FOG;
        s->stat_param_vecs += p->nparams;
        s->stat_param_uploads++;
    }
    else
    {
        k = 0;                              /* the run: first .. k - 1, none while k is 0 */
        first = 0;
        for (i = 0; i < p->nparams; i++)
        {
            if (changed[i >> 5] == 0)
            {
                i |= 31;                    /* none in this word */
                continue;
            }
            if (!(changed[i >> 5] & (1UL << (i & 31))))
                continue;
            if (k != 0 && i > k + 1)
            {
                R2E_Vectors(c->cs, base + first, (k - first) * 4, v + first * 4);
                s->stat_param_vecs += k - first;
                k = 0;
            }
            if (k == 0)
                first = i;
            k = i + 1;
        }
        if (k != 0)
        {
            R2E_Vectors(c->cs, base + first, (k - first) * 4, v + first * 4);
            s->stat_param_vecs += k - first;
            s->stat_param_uploads++;
        }
    }
    s->p_serial = p->serial;
    s->p_local = p->local_ver;
    s->p_env = s->env_ver;
    s->p_mv = c->mv[c->mv_top].ver;
    s->p_proj = c->proj[c->proj_top].ver;
    for (i = 0; i < CORE_UNITS && i < 6; i++)
        if (p->texm_mask & (1UL << i))
            for (k = 0; k < 16; k++)
                s->p_texm[i][k] = ((const ULONG *) (const void *) c->texm[i][c->tex_top[i]].m)[k];
}

/* 2026-12-27: with VP_FOG_ROW's test 32 bytes longer, not 20: what is linked
 * behind keeps its place in the 68060's cache lines, and vplarge.c's pad puts
 * autolock.o and fogfinal.o back where they were */
const unsigned char VpParam_Pad[12] = { 0x52 };
