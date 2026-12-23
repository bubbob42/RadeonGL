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
 * between (every clear and present): whether the fixed function's lights
 * and fog at 0x028-0x05f lie over the parameter bank at 0x100, as its
 * matrices lie over the instructions (vprog.c), was never measured, and a
 * constant is not healed by the next object's matrix any more.
 */

#include <exec/types.h>
#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "r2emit.h"
#include "r2pvs.h"

/* The inverse of a column-major 4 x 4 matrix (cofactors); a singular one
 * gives the identity */
static void Inverse4(float *out, const float *m)
{
    float inv[16];
    float det;
    ULONG i;

    /* a modelview matrix as nearly all are, last row 0 0 0 1: the 3 x 3
     * part's cofactors, a fifth of the work (every object's normal matrix) */
    if (m[3] == 0.0f && m[7] == 0.0f && m[11] == 0.0f && m[15] == 1.0f)
    {
        inv[0] = m[5] * m[10] - m[9] * m[6];
        inv[1] = m[9] * m[2] - m[1] * m[10];
        inv[2] = m[1] * m[6] - m[5] * m[2];
        det = m[0] * inv[0] + m[4] * inv[1] + m[8] * inv[2];
        if (det != 0.0f)
        {
            det = 1.0f / det;
            out[0] = inv[0] * det;
            out[1] = inv[1] * det;
            out[2] = inv[2] * det;
            out[4] = (m[8] * m[6] - m[4] * m[10]) * det;
            out[5] = (m[0] * m[10] - m[8] * m[2]) * det;
            out[6] = (m[4] * m[2] - m[0] * m[6]) * det;
            out[8] = (m[4] * m[9] - m[8] * m[5]) * det;
            out[9] = (m[8] * m[1] - m[0] * m[9]) * det;
            out[10] = (m[0] * m[5] - m[4] * m[1]) * det;
            for (i = 0; i < 3; i++)
                out[12 + i] = -(out[i] * m[12] + out[4 + i] * m[13] + out[8 + i] * m[14]);
            out[3] = out[7] = out[11] = 0.0f;
            out[15] = 1.0f;
            return;
        }
    }
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15]
           + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15]
           - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15]
           + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14]
            - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15]
           - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15]
           + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15]
           - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14]
            + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15]
           + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15]
           - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15]
            + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14]
            - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11]
           - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11]
           + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11]
            - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10]
            + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det == 0.0f)
    {
        for (i = 0; i < 16; i++)
            out[i] = (i % 5 == 0) ? 1.0f : 0.0f;
        return;
    }
    det = 1.0f / det;
    for (i = 0; i < 16; i++)
        out[i] = inv[i] * det;
}

/* Four floats as bits: into d if they differ; 1 if they did */
static ULONG Put4(ULONG *d, const ULONG *v)
{
    if (d[0] == v[0] && d[1] == v[1] && d[2] == v[2] && d[3] == v[3])
        return 0;
    d[0] = v[0];
    d[1] = v[1];
    d[2] = v[2];
    d[3] = v[3];
    return 1;
}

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

static const float *MatrixOf(struct Core *c, ULONG which)
{
    float *mvp;

    mvp = c->vp->mvp;               /* per context: two tasks may draw at once */
    if (which == RVP_MTX_MODELVIEW)
        return c->mv[c->mv_top].m;
    if (which == RVP_MTX_PROJECTION)
        return c->proj[c->proj_top].m;
    if (which == RVP_MTX_MVP)
    {
        Mat_Mul(mvp, c->proj[c->proj_top].m, c->mv[c->mv_top].m);
        return mvp;
    }
    which -= RVP_MTX_TEXTURE0;
    if (which >= CORE_UNITS)
        which = 0;
    return c->texm[which][c->tex_top[which]].m;
}

/* One row of matrix m (GL keeps them column-major: m[col * 4 + row]) */
static void MatrixRow(const float *m, ULONG rowflags, float *out)
{
    ULONG row, k;

    row = rowflags & 3;
    if (rowflags & RVP_MTXF_TRANSPOSE)
        for (k = 0; k < 4; k++)
            out[k] = m[row * 4 + k];        /* row r of the transpose = column r */
    else
        for (k = 0; k < 4; k++)
            out[k] = m[k * 4 + row];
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
