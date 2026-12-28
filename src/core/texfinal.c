/*
 * texfinal.c -- the texture environment's rare ways, and its colours
 * (2026-12-28).
 *
 * The rule for GL_TEXTURE_ENV_COLOR, unit u's in PP_TFACTOR_u:
 *
 *   c->hw_tfs[u] == c->tf_color[u] only if the card's PP_TFACTOR_u is that.
 *
 * So whoever writes the register says so in hw_tfs (the combiner in tex13.c,
 * Core_CombExtra, a fragment shader's constants in vprog.c), and where the
 * registers are lost (D_INIT: Texgen_Forget) or the colour is new hw_tfs gets
 * the complement. Up to 0.77 it was tex13.c's alone: Core_CombExtra sent
 * GL_BLEND's constant without a word, so a unit that went to GL_COMBINE with
 * the colour of its last GL_COMBINE drew with GL_BLEND's; after the card's
 * state was lost a colour could stay away; and a shader left the shadow
 * 0xffffffff, which is white too.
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

/* --- GL_TEXTURE_ENV_COLOR ------------------------------------------------------------- */

static ULONG Byte01(float v)
{
    if (!(v > 0.0f))
        return 0;
    if (v >= 1.0f)
        return 255;
    return (ULONG) Core_Floor(v * 255.0f + 0.5f);
}

void Core_TexEnvfv(struct Core *c, ULONG target, ULONG pname, const float *v)
{
    ULONG u;
    ULONG i;

    if (v == NULL)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE)
    {
        Core_TexEnvi(c, target, pname, Core_Floor(v[0] + 0.5f));
        return;
    }
    if (target != GL_TEXTURE_ENV || pname != GL_TEXTURE_ENV_COLOR)
    {
        Tex13_TexEnvfv(c, target, pname, v);    /* the combiner's, the LOD bias (tex13.c) */
        return;
    }
    u = c->active_unit;
    for (i = 0; i < 4; i++)
        c->tex_env_color[u][i] = (float) Byte01(v[i]) / 255.0f;
    c->tf_color[u] = (Byte01(v[3]) << 24) | (Byte01(v[0]) << 16) | (Byte01(v[1]) << 8) | Byte01(v[2]);
    c->hw_tfs[u] = ~c->tf_color[u];         /* not on the card */
    c->hw_comb[u][0] = 0xffffffffUL;        /* the stage goes out with it */
    c->dirty |= D_COMBINE;
}

/* D_INIT: the texgen registers as R2E_TclDefaults leaves them; the matrices
 * and the environment colours unknown */
void Texgen_Forget(struct Core *c)
{
    ULONG u;
    ULONG i;

    c->hw_tg[0] = 0x00ffffffUL;
    c->hw_tg[1] = 0x00543210UL;
    c->hw_tg[2] = 0;
    c->hw_tg[3] = 0x00543210UL;
    c->hw_tg[4] = 0;
    for (u = 0; u < CORE_UNITS; u++)
    {
        for (i = 0; i < 16; i++)
            c->hw_tm[u][i] = -12345.0f;
        c->hw_tfs[u] = ~c->tf_color[u];
    }
}
