/*
 * vpmatrix.h -- a vertex program's parameters from the matrices: vpparam.c's
 * helpers (a small program), for vplarge.c too (2026-12-27).
 *
 * Not a header: those two alone include it.
 */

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
