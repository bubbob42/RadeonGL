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
 * S, T, R and Q share one input on the R200: a unit whose S and T ask for
 * different modes is drawn with S's (Mesa falls back to software there), and
 * an R or Q in another linear mode is the vertex's (texproj.c Generated).
 * A sphere map needs the normals in the vertices (c->vnorm) and the
 * local viewer (light.c), and both it and GL_EYE_LINEAR need the modelview
 * in the TCL (light.c Light_Matrices).
 */

#include "core.h"
#include "coreint.h"
#include "r200reg.h"

/* 2026-12-28: glTexGen and glEnable's part went to texproj.c, to the code that
 * makes registers of them. What is left has kept its place */
CORE_FILL(Texgen_FillI, 62)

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

/* Needs was here (texproj.c): its place, for Core_UpdateVnorm behind it */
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

CORE_FILL(Texgen_Fill3, 292)

ULONG Core_TexGenEnabled(struct Core *c, ULONG cap)
{
    return (c->tg_on[c->active_unit] & ((cap == GL_TEXTURE_GEN_S) ? 1UL : (cap == GL_TEXTURE_GEN_T) ? 2UL
                                        : (cap == GL_TEXTURE_GEN_R) ? 4UL : 8UL)) ? 1UL : 0UL;
}

/* RadeonGLTexgenFix=1 (branch hang-watchdog, audit finding 5): a disabled
 * unit's texture matrix or texgen stays out of TEX_PROC_CTL / COMP_SEL, as
 * Mesa's disable_tex_obj_state clears it (r200_texstate.c:944-972) -- else
 * the TCL computes a texcoord set the output format has no slot for
 * (GLBench Pelt: unit 1's matrix while only unit 0 draws). */
#ifdef RGL_PROBES
ULONG Texgen_FixUnits = 0;
#endif

/* glTexGen, Texgen_Update: texproj.c (2026-12-28). What is linked behind stays
 * where it was */
CORE_FILL(Texgen_Fill2, 2380)
