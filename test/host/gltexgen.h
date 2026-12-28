#ifndef GLTEXGEN_H
#define GLTEXGEN_H

/* gltexgen.h -- glTexGen's linear modes as GL defines them, in double, for the
 * tests that hold the library against them (test_texmatrix.c, test_texfinal.c;
 * 2026-12-28). Which of it the TCL can do is written down here once more, from
 * Mesa's r200_validate_texgen, not taken from texproj.c. */

#include <math.h>
#include <string.h>

struct GlTexGen
{
    unsigned long on;                   /* S 1, T 2, R 4, Q 8 */
    unsigned long mode[4];
    double plane[2][4][4];              /* GL_OBJECT_PLANE; GL_EYE_PLANE in eye coordinates */
};

static void GlTexGen_Init(struct GlTexGen *g)
{
    int k;

    memset(g, 0, sizeof(*g));
    for (k = 0; k < 4; k++)
        g->mode[k] = GL_EYE_LINEAR;
    g->plane[0][0][0] = g->plane[0][1][1] = g->plane[1][0][0] = g->plane[1][1][1] = 1.0;
}

/* column-major; by cofactors; 0: singular */
static int GlTexGen_Inverse(double *o, const double *m)
{
    double s[6], c[6], d;
    int i;

    s[0] = m[0] * m[5] - m[1] * m[4];   c[0] = m[8] * m[13] - m[9] * m[12];
    s[1] = m[0] * m[6] - m[2] * m[4];   c[1] = m[8] * m[14] - m[10] * m[12];
    s[2] = m[0] * m[7] - m[3] * m[4];   c[2] = m[8] * m[15] - m[11] * m[12];
    s[3] = m[1] * m[6] - m[2] * m[5];   c[3] = m[9] * m[14] - m[10] * m[13];
    s[4] = m[1] * m[7] - m[3] * m[5];   c[4] = m[9] * m[15] - m[11] * m[13];
    s[5] = m[2] * m[7] - m[3] * m[6];   c[5] = m[10] * m[15] - m[11] * m[14];
    d = s[0] * c[5] - s[1] * c[4] + s[2] * c[3] + s[3] * c[2] - s[4] * c[1] + s[5] * c[0];
    if (fabs(d) < 1e-12)
        return 0;
    o[0] = m[5] * c[5] - m[6] * c[4] + m[7] * c[3];
    o[1] = -m[1] * c[5] + m[2] * c[4] - m[3] * c[3];
    o[2] = m[13] * s[5] - m[14] * s[4] + m[15] * s[3];
    o[3] = -m[9] * s[5] + m[10] * s[4] - m[11] * s[3];
    o[4] = -m[4] * c[5] + m[6] * c[2] - m[7] * c[1];
    o[5] = m[0] * c[5] - m[2] * c[2] + m[3] * c[1];
    o[6] = -m[12] * s[5] + m[14] * s[2] - m[15] * s[1];
    o[7] = m[8] * s[5] - m[10] * s[2] + m[11] * s[1];
    o[8] = m[4] * c[4] - m[5] * c[2] + m[7] * c[0];
    o[9] = -m[0] * c[4] + m[1] * c[2] - m[3] * c[0];
    o[10] = m[12] * s[4] - m[13] * s[2] + m[15] * s[0];
    o[11] = -m[8] * s[4] + m[9] * s[2] - m[11] * s[0];
    o[12] = -m[4] * c[3] + m[5] * c[1] - m[6] * c[0];
    o[13] = m[0] * c[3] - m[1] * c[1] + m[2] * c[0];
    o[14] = -m[12] * s[3] + m[13] * s[1] - m[14] * s[0];
    o[15] = m[8] * s[3] - m[9] * s[1] + m[10] * s[0];
    for (i = 0; i < 16; i++)
        o[i] /= d;
    return 1;
}

/* glTexGenfv with GL_EYE_PLANE: p times the inverse of the modelview mv */
static void GlTexGen_EyePlane(struct GlTexGen *g, int k, const double *p, const double *mv)
{
    double inv[16];
    int i, j;

    if (!GlTexGen_Inverse(inv, mv))
        return;
    for (i = 0; i < 4; i++)
        for (g->plane[1][k][i] = 0.0, j = 0; j < 4; j++)
            g->plane[1][k][i] += p[j] * inv[i * 4 + j];
}

/* the mode of the first coordinate that is on, 0: none is */
static unsigned long GlTexGen_Mode(const struct GlTexGen *g)
{
    int k;

    for (k = 0; k < 4; k++)
        if ((g->on >> k) & 1)
            return g->mode[k];
    return 0;
}

/* The coordinates in front of the texture matrix: obj and eye are the vertex's
 * places, tc its own s t r q. 0: S or T cannot be done and nothing is said of
 * them (a mode other than the first one's, S alone from a plane with a y),
 * or an x or y is 0 but for the inverse's last bits and decides.
 * An R or a Q that cannot be done is the vertex's: the library says so. A q
 * that is not generated beside a plane with a w is the place's, 1 but under a
 * modelview with a last row of its own (Mesa's, too).
 * *done: the coordinates that are generated */
static int GlTexGen_Coord(const struct GlTexGen *g, const double *obj, const double *eye, const double *tc,
                          double *in, unsigned long *done)
{
    const double *p, *at;
    unsigned long mode;
    int k, ok, w;

    memcpy(in, tc, 4 * sizeof(double));
    *done = 0;
    mode = GlTexGen_Mode(g);
    if (mode != GL_OBJECT_LINEAR && mode != GL_EYE_LINEAR)
        return mode == 0;
    at = (mode == GL_OBJECT_LINEAR) ? obj : eye;
    w = 0;
    for (k = 0; k < 4; k++)
    {
        if (!((g->on >> k) & 1))
            continue;
        p = g->plane[mode == GL_EYE_LINEAR][k];
        if ((!(g->on & 1) && p[0] != 0.0 && fabs(p[0]) < 1e-7)
            || (!(g->on & 2) && p[1] != 0.0 && fabs(p[1]) < 1e-7))
            return 0;
        ok = g->mode[k] == mode && (p[0] == 0.0 || (g->on & 1)) && (p[1] == 0.0 || (g->on & 2));
        if (!ok && k < 2)
            return 0;
        if (!ok)
            continue;
        in[k] = p[0] * at[0] + p[1] * at[1] + p[2] * at[2] + p[3] * at[3];
        *done |= 1UL << k;
        w |= p[3] != 0.0;
    }
    if (w && !(*done & 8))
        in[3] = at[3];
    return 1;
}

#endif
