/*
 * texgen.c -- texture coordinate generation and texture matrices on the
 * R200's TCL (2026-11-07, for Reflector's chrome and planar mapping).
 *
 * Per texture unit the TCL either passes the vertex's coordinates through
 * or computes them: from the object or eye position through a matrix
 * (GL_OBJECT_LINEAR, GL_EYE_LINEAR: the planes are the matrix's rows), as
 * a sphere map (GL_SPHERE_MAP: from the eye position and the normal), and
 * any of these times the texture matrix. The registers and the rules are
 * Mesa's r200 driver's (r200_texstate.c r200_validate_texgen,
 * set_texgen_matrix; r200_state.c update_texturematrix), MIT licensed:
 *
 *   SE_TCL_TEX_PROC_CTL_2  per unit 4 bits, one per INPUT component (x/s,
 *                          y/t, z/r, w/q): set = taken from the vertex's
 *                          texture coordinates, clear = from the texgen
 *                          input -- chosen BEFORE the matrix (Mesa
 *                          r200_validate_texgen, r200_need_dis_texgen;
 *                          MEASURED 2026-11-07: the opposite polarity gave
 *                          s = t = 0). So a plane's z or w term needs that
 *                          component cleared too (2026-11-29, GLBench's
 *                          wheel: T from z came out 0.5 everywhere -- the
 *                          vertex's r, 0, in place of the object's z)
 *   SE_TCL_TEX_PROC_CTL_3  per unit: which vertex coordinate set it reads
 *   SE_TCL_TEX_PROC_CTL_0  bit u: the TCL computes unit u's coordinates;
 *                          bit 8 + u: through the unit's matrix
 *   SE_TCL_TEX_PROC_CTL_1  per unit 4 bits: the input -- a coordinate set,
 *                          8 the object position, 9 the eye position,
 *                          0xd the sphere map
 *   the matrices at R_VS_MATRIX_3_TEX0 + 4 u; OUTPUT_TEX_u in the vertex
 *   format's COMP_SEL (hwstate.c Hw_VertexFormat, from c->tcl_tex)
 *
 * S and T share one input on the R200: a unit whose S and T ask for
 * different modes is drawn with S's (Mesa falls back to software there).
 * A sphere map needs the normals in the vertices (c->vnorm) and the
 * local viewer (light.c), and both it and GL_EYE_LINEAR need the modelview
 * in the TCL (light.c Light_Matrices).
 */

#include "core.h"
#include "coreint.h"
#include "r200reg.h"

static const float ident[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };

void Texgen_Defaults(struct Core *c)
{
    ULONG u;
    ULONG k;

    for (u = 0; u < CORE_UNITS; u++)
    {
        c->tg_on[u] = 0;
        for (k = 0; k < 2; k++)
        {
            c->tg_mode[u][k] = GL_EYE_LINEAR;
            c->tg_obj[u][k][0] = c->tg_eye[u][k][0] = (k == 0) ? 1.0f : 0.0f;
            c->tg_obj[u][k][1] = c->tg_eye[u][k][1] = (k == 1) ? 1.0f : 0.0f;
            c->tg_obj[u][k][2] = c->tg_eye[u][k][2] = 0.0f;
            c->tg_obj[u][k][3] = c->tg_eye[u][k][3] = 0.0f;
        }
    }
    Texgen_Forget(c);
}

/* Texgen_Forget: texfinal.c (2026-12-28). What is behind it stays where it was */
CORE_FILL(Texgen_Fill0, 118)

/* Which units take a sphere map (they need normals and the local viewer),
 * and whether any needs the eye position (sphere or eye linear) */
static void Needs(struct Core *c)
{
    ULONG u;
    ULONG m;

    c->tg_sphere = 0;
    c->tg_eyepos = 0;
    for (u = 0; u < CORE_UNITS; u++)
    {
        if ((c->tg_on[u] & 7) == 0)
            continue;
        m = TEXGEN_MODE(c, u);
        /* tg_sphere: the units whose coordinates need the normals (and the
         * local viewer): sphere, reflection and normal maps */
        if (m == GL_SPHERE_MAP || m == GL_REFLECTION_MAP || m == GL_NORMAL_MAP)
            c->tg_sphere |= 1UL << u;
        if (m != GL_OBJECT_LINEAR)
            c->tg_eyepos |= 1UL << u;
    }
}

/* Needs is in line where it is called since Changed is a function of its own
 * (2026-12-28): its place, for Core_UpdateVnorm behind it */
CORE_FILL(Texgen_Fill1, 142)

/* Who hears of a vnorm or pm_mask change (the library's task table, lib/
 * rgltable.c): one function for every context, set once */
CoreStateHook core_state_hook = NULL;

void Core_SetStateHook(CoreStateHook fn)
{
    core_state_hook = fn;
}

/* lighting on, or a sphere map: the vertices carry normals (vertex.c) */
void Core_UpdateVnorm(struct Core *c)
{
    ULONG v;

    v = ((c->enables & EN_LIGHTING) || c->tg_sphere) ? 1UL : 0UL;
    if (v != c->vnorm)
    {
        c->vnorm = v;
        c->dirty |= D_VTXFMT;
        if (core_state_hook != NULL)
            core_state_hook(c);
    }
    c->vslow = (c->vnorm || c->wide_on) ? 1UL : 0UL;    /* vertex.c's slow way (tex13.c) */
    if (c->tg_sphere)
        c->dirty |= D_TEXGEN;       /* as up to 0.22 (it followed the lit negation) */
    Core_Extras(c);
}

static void Changed(struct Core *c)
{
    Needs(c);
    Core_UpdateVnorm(c);            /* and Core_Extras: x_eye follows tg_eyepos */
    Core_TexmChanged(c);            /* the active unit is looked at again (texfinal.c) */
    c->dirty |= D_VTXFMT | D_MATRIX | D_LIGHT;
}

void Core_TexGenEnable(struct Core *c, ULONG cap, ULONG on)
{
    ULONG bit;
    ULONG u;

    bit = (cap == GL_TEXTURE_GEN_S) ? 1UL : (cap == GL_TEXTURE_GEN_T) ? 2UL
        : (cap == GL_TEXTURE_GEN_R) ? 4UL : 8UL;
    u = c->active_unit;
    if (((c->tg_on[u] & bit) != 0) == (on != 0))
        return;
    c->tg_on[u] ^= bit;
    Changed(c);
}

ULONG Core_TexGenEnabled(struct Core *c, ULONG cap)
{
    return (c->tg_on[c->active_unit] & ((cap == GL_TEXTURE_GEN_S) ? 1UL : (cap == GL_TEXTURE_GEN_T) ? 2UL
                                        : (cap == GL_TEXTURE_GEN_R) ? 4UL : 8UL)) ? 1UL : 0UL;
}

/* The inverse of a 4 x 4 column-major matrix by Gauss-Jordan; FALSE when
 * it is singular (out is then the identity) */
static BOOL Invert(float *out, const float *m)
{
    float a[4][8];
    float t;
    float f;
    ULONG r, col, k, p;

    for (r = 0; r < 4; r++)
        for (col = 0; col < 4; col++)
        {
            a[r][col] = m[col * 4 + r];
            a[r][col + 4] = (r == col) ? 1.0f : 0.0f;
        }
    for (col = 0; col < 4; col++)
    {
        p = col;
        for (r = col + 1; r < 4; r++)
            if ((a[r][col] < 0.0f ? -a[r][col] : a[r][col]) > (a[p][col] < 0.0f ? -a[p][col] : a[p][col]))
                p = r;
        if (a[p][col] == 0.0f)
        {
            for (k = 0; k < 16; k++)
                out[k] = ident[k];
            return FALSE;
        }
        if (p != col)
            for (k = 0; k < 8; k++)
            {
                t = a[col][k];
                a[col][k] = a[p][k];
                a[p][k] = t;
            }
        f = 1.0f / a[col][col];
        for (k = 0; k < 8; k++)
            a[col][k] *= f;
        for (r = 0; r < 4; r++)
        {
            if (r == col || a[r][col] == 0.0f)
                continue;
            f = a[r][col];
            for (k = 0; k < 8; k++)
                a[r][k] -= f * a[col][k];
        }
    }
    for (r = 0; r < 4; r++)
        for (col = 0; col < 4; col++)
            out[col * 4 + r] = a[r][col + 4];
    return TRUE;
}

void Core_TexGenfv(struct Core *c, ULONG coord, ULONG pname, const float *v, ULONG n)
{
    ULONG u;
    ULONG k;
    ULONG mode;
    float inv[16];

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if ((coord != GL_S && coord != GL_T && coord != GL_R && coord != GL_Q) || v == NULL)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    u = c->active_unit;
    if (coord == GL_R || coord == GL_Q)
    {
        /* R: reflection and normal maps for cube maps (GL 1.3 phase 1);
         * linear modes and Q are stored, not generated */
        if (pname == GL_TEXTURE_GEN_MODE)
        {
            mode = (ULONG) v[0];
            if (mode != GL_OBJECT_LINEAR && mode != GL_EYE_LINEAR && mode != GL_REFLECTION_MAP
                && mode != GL_NORMAL_MAP && (mode != GL_SPHERE_MAP || coord == GL_Q))
            {
                Core_Error(c, GL_INVALID_ENUM);
                return;
            }
            if (coord == GL_R)
                c->tg_r_mode[u] = mode;
        }
        else if ((pname != GL_OBJECT_PLANE && pname != GL_EYE_PLANE) || n < 4)
        {
            Core_Error(c, GL_INVALID_ENUM);
            return;
        }
        Changed(c);
        return;
    }
    k = (coord == GL_S) ? 0 : 1;
    switch (pname)
    {
        case GL_TEXTURE_GEN_MODE:
            mode = (ULONG) v[0];
            if (mode != GL_OBJECT_LINEAR && mode != GL_EYE_LINEAR && mode != GL_SPHERE_MAP
                && mode != GL_REFLECTION_MAP && mode != GL_NORMAL_MAP)
            {
                Core_Error(c, GL_INVALID_ENUM);
                return;
            }
            c->tg_mode[u][k] = mode;
            break;
        case GL_OBJECT_PLANE:
            if (n < 4)
            {
                Core_Error(c, GL_INVALID_ENUM);
                return;
            }
            c->tg_obj[u][k][0] = v[0];
            c->tg_obj[u][k][1] = v[1];
            c->tg_obj[u][k][2] = v[2];
            c->tg_obj[u][k][3] = v[3];
            break;
        case GL_EYE_PLANE:
            if (n < 4)
            {
                Core_Error(c, GL_INVALID_ENUM);
                return;
            }
            /* GL: the plane times the inverse of the modelview of the call */
            (void) Invert(inv, c->mv[c->mv_top].m);
            for (n = 0; n < 4; n++)
                c->tg_eye[u][k][n] = v[0] * inv[n * 4 + 0] + v[1] * inv[n * 4 + 1]
                                   + v[2] * inv[n * 4 + 2] + v[3] * inv[n * 4 + 3];
            break;
        default:
            Core_Error(c, GL_INVALID_ENUM);
            return;
    }
    Changed(c);
}

void Core_TexGeni(struct Core *c, ULONG coord, ULONG pname, ULONG param)
{
    float f;

    if (pname != GL_TEXTURE_GEN_MODE)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    f = (float) param;
    Core_TexGenfv(c, coord, pname, &f, 1);
}

/* RadeonGLTexgenFix=1 (branch hang-watchdog, audit finding 5): a disabled
 * unit's texture matrix or texgen stays out of TEX_PROC_CTL / COMP_SEL, as
 * Mesa's disable_tex_obj_state clears it (r200_texstate.c:944-972) -- else
 * the TCL computes a texcoord set the output format has no slot for
 * (GLBench Pelt: unit 1's matrix while only unit 0 draws). */
#ifdef RGL_PROBES
ULONG Texgen_FixUnits = 0;
#endif

/* Texgen_Update: texfinal.c (2026-12-28). What is linked behind stays where it was */
CORE_FILL(Texgen_Fill2, 1126)
