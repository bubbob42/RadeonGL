/*
 * texfinal.c -- the texture environment's rare ways (2026-12-28).
 *
 * Linked behind everything (Makefile CORE_V31), so that no code moves.
 */

#include "core.h"
#include "coreint.h"

/* What Core_TexEnvi (state.c) does not take itself: every mode while a unit
 * is in GL_COMBINE, and what is no GL 1.1 mode.
 *
 * A unit that goes from GL_COMBINE to a GL 1.1 mode can change which stages
 * the combiner has: tex13.c packs the units that are on into stages 0.. (its
 * Tex13_PpCntl too), the GL 1.1 combiner gives unit 1 stage 1, with stage 0
 * passing the colour on. With unit 1 on alone these differ. Core_TexEnvi took
 * the unit out of comb_x and marked D_COMBINE alone up to 0.77: the stages
 * went out for the one way while PP_CNTL kept the other's, and the unit's
 * texture was not in the picture until something else sent PP_CNTL (GLBench's
 * state.envmat.steps on Hamiller). The way there, GL_COMBINE in tex13.c,
 * always marked both, and so does whatever switches a unit (DIRTY_UNIT). */
void Core_TexEnvRare(struct Core *c, ULONG target, ULONG pname, LONG param)
{
    ULONG u;
    ULONG bit;

    if (target != GL_TEXTURE_ENV || pname != GL_TEXTURE_ENV_MODE
        || ((ULONG) param != GL_MODULATE && (ULONG) param != GL_REPLACE
            && (ULONG) param != GL_DECAL && (ULONG) param != GL_BLEND
            && (ULONG) param != GL_ADD))
    {
        Tex13_TexEnvi(c, target, pname, param);     /* GL_COMBINE and its values (tex13.c) */
        return;
    }
    u = c->active_unit;
    if (c->tex_env[u] == (ULONG) param)
        return;
    c->tex_env[u] = (ULONG) param;
    c->dirty |= D_COMBINE;
    bit = 1UL << u;
    if ((c->comb_x & bit) != 0)
    {
        c->comb_x ^= bit;
        c->dirty |= D_PPCNTL;
    }
}
