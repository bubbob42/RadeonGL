/*
 * texfinal.c -- the texture environment's rare ways and its colours, a new
 * colour alone, a new texture matrix alone (2026-12-28).
 *
 * The rule for GL_TEXTURE_ENV_COLOR, unit u's in PP_TFACTOR_u:
 *
 *   c->hw_tfs[u] == c->tf_color[u] only if the card's PP_TFACTOR_u is that.
 *
 * So whoever writes the register says so in hw_tfs (Colors here, the combiner
 * in tex13.c, Core_CombExtra, a fragment shader's constants in vprog.c), and
 * where the registers are lost (D_INIT: Texgen_Forget) or the colour is new
 * hw_tfs gets the complement. Up to 0.77 it was tex13.c's alone:
 * Core_CombExtra sent GL_BLEND's constant without a word, so a unit that went
 * to GL_COMBINE with the colour of its last GL_COMBINE drew with GL_BLEND's;
 * after the card's state was lost a colour could stay away; and a shader left
 * the shadow 0xffffffff, which is white too.
 *
 * A new colour alone: GLQuake's light pass (gl_dlightpass 1) draws every lit
 * surface again with a new constant colour on unit 0. The colour marked
 * D_COMBINE and forgot the combiner stage, so each of these draws worked out
 * the blend words of every unit again and sent the stage with them. MEASURED
 * on Hamiller (0.77, demo3, 21,900 such draws): 1.58 s in tex13.c and 0.42 s
 * in compat.c, whose Core_TexEnvfv turned each component into its byte twice
 * and divided four times for a copy nothing read. Now the colour has a dirty
 * bit of its own, D_TFACTOR, and PP_TFACTOR_n goes out alone, one register.
 * The combiner looks at hw_tfs whenever it runs (D_COMBINE: a unit switched,
 * another texture, another environment), for the units it runs for; D_TFACTOR
 * is for the draws where nothing of that changed. It is no part of D_ALL:
 * after D_INIT the combiner sends the colours.
 *
 * With a unit above 0 on its combiner stage goes behind the colour, all four
 * registers and unchanged, as up to 0.77 (2026-12-29, the R200's hang).
 * MEASURED: Doom 64 on the A4000D (68060, Radeon 9200) with the register
 * alone: the engine stopped 10 times in 11 runs of 770 frames, with 0.77 and
 * older not once in 29. Its walls set unit 0's colour for each draw (the light
 * level) with units 0 to 2 in GL_COMBINE, the alpha test on and no blending,
 * so no wait goes in front of these state blocks (hangwait.c). The same calls
 * through both versions on the host: these four registers were all that the
 * packets lacked. GLQuake's light pass did not hang with the register alone
 * (8 runs of demo3): units 0 and 1, but blended, a wait in front of each.
 * INFERRED, not measured: writing a stage makes the chip wait until the pixels
 * in flight are through, as the rewrites of Mesa and ATI would
 * (docs/audit-2026-11-24-r200-hang.md), and writing PP_TFACTOR_n does not.
 * So wherever a colour goes out (Colors, tex13.c's combiner, Core_CombExtra)
 * its stage follows. Unit 0 alone sends the one register: every hang found so
 * far had a unit above 0 on, or one being switched on.
 *
 * While a fragment shader runs, PP_TFACTOR_n are its constants: a colour marks
 * nothing then (the rare part of a state block ends in VProg_Rare, which sends
 * a running shader whole). It stays unequal, and the combiner sends it when
 * the shader goes off (vprog.c FsOff marks D_COMBINE).
 *
 * A new texture matrix alone (the light pass loads one before each draw too):
 * any change marked D_TEXGEN, and Texgen_Update (now texproj.c) worked
 * out all six units and sent a matrix whole when one element had changed.
 * Now c->tg_look has a bit for each unit whose matrix or texgen changed since
 * Texgen_Update last ran, set where that happens (Core_TexmChanged from
 * matrix.c, texgen.c's calls), and hw_tm is the card's matrix by rows, as
 * bits: only those units are worked out, and from the first row that differs
 * to the last goes out, one packet. c->tg_known has a bit for each unit whose
 * rows hw_tm really has. Where the card's copies are lost both start afresh
 * (Texgen_Forget; ForgetFixedVectors in vpfinal.c, after a vertex program).
 *
 * Hw_Rare came from light.c with this: the rare part of the state block, for
 * D_TFACTOR too. ValidateOnce's test for it names one bit more, the same
 * instruction, so a draw without any of them runs what it ran.
 *
 * Linked behind everything (Makefile CORE_V31), so that no code moves.
 */

#include "core.h"
#include "coreint.h"
#include "r200reg.h"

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

void Core_TexEnvfv(struct Core *c, ULONG target, ULONG pname, const float *v)
{
    const float *p;
    float x;
    ULONG col;
    ULONG b;
    ULONG i;
    ULONG u;
    LONG n;

    if (v == NULL)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_COLOR)
    {
        /* A R G B, each as Core_Unit255 has it. The bits tell 0 and 1, what is
         * outside and a NaN (0) without the FPU; the compare is Core_Floor's:
         * right whichever way the compiler converts */
        col = 0;
        p = v + 3;
        for (i = 0; i < 4; i++)
        {
            b = R2_FBITS(*p);
            if (b >= 0x3f800000UL)
                b = (b <= 0x7f800000UL) ? 255UL : 0UL;
            else if (b != 0)
            {
                x = *p * 255.0f + 0.5f;
                n = (LONG) x;
                if ((float) n > x)
                    n--;
                b = (ULONG) n;
            }
            col = (col << 8) | b;
            p = v + i;
        }
        u = c->active_unit;
        if (col == c->tf_color[u])
            return;
        c->tf_color[u] = col;
        c->hw_tfs[u] = ~col;            /* not on the card */
        if (c->vp == NULL || !c->vp->fs_active)
            c->dirty |= D_TFACTOR;
        return;
    }
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE)
    {
        Core_TexEnvi(c, target, pname, Core_Floor(v[0] + 0.5f));
        return;
    }
    Tex13_TexEnvfv(c, target, pname, v);    /* the combiner's, the LOD bias (tex13.c) */
}

/* --- Texture coordinate generation and texture matrices --------------------------------- */

/* the identity until 2026-12-28 (texproj.c): what follows stays where it was */
CORE_FILL(TexFinal_Fill0, 62)

/* The active unit's texture matrix changed (matrix.c) */
void Core_TexmChanged(struct Core *c)
{
    c->dirty |= D_TEXGEN;           /* the TCL applies it */
    c->tg_look |= 1UL << c->active_unit;
}

/* D_INIT: the texgen registers as R2E_TclDefaults leaves them; the matrices
 * and the environment colours unknown */
void Texgen_Forget(struct Core *c)
{
    ULONG u;

    c->hw_tg[0] = 0x00ffffffUL;
    c->hw_tg[1] = 0x00543210UL;
    c->hw_tg[2] = 0;
    c->hw_tg[3] = 0x00543210UL;
    c->hw_tg[4] = 0;
    c->tg_known = 0;
    c->tg_look = TG_ALL;
    for (u = 0; u < CORE_UNITS; u++)
        c->hw_tfs[u] = ~c->tf_color[u];
}

/* --- An environment colour alone -------------------------------------------------------- */

/* Not in Hw_Rare: there its registers would be saved for each lit draw too */
#if defined(__GNUC__) && defined(__mc68000__)
#define COLORS_APART __attribute__((noinline))
#else
#define COLORS_APART
#endif

/* D_TFACTOR: the new colours of the units that are on. One that is off gets
 * its colour with its stage, when it is switched on (D_COMBINE).
 *
 * With a unit above 0 on the colour's stage goes behind it, as the card has it
 * (hw_comb): see above. The stage is the unit's own in the GL 1.1 combiner
 * (hwvalid.h, unit 1 alone has stage 1); tex13.c's packs the units that are
 * on, for GL_COMBINE and units 2.. */
static COLORS_APART void Colors(struct Core *c)
{
    const ULONG *sh;
    ULONG units;
    ULONG left;
    ULONG packed;
    ULONG u;
    ULONG s;
    ULONG k;

    if (c->vp != NULL && c->vp->fs_active)
        return;
    units = Core_UnitsOn(c);
    packed = (units & ~3UL) | (c->comb_x & units);      /* HWV(EmitCombiner)'s test */
    s = 0;
    left = units;
    for (u = 0; left != 0; u++)
    {
        if ((left & 1) != 0)
        {
            if (c->hw_tfs[u] != c->tf_color[u])
            {
                c->hw_tfs[u] = c->tf_color[u];
                (void) R2E_Reg(c->cs, R_PP_TFACTOR_0 + R_PP_TFACTOR_STRIDE * u, c->tf_color[u]);
                k = packed ? s : u;
                sh = c->hw_comb[k];
                if ((units & ~1UL) != 0 && sh[0] != 0xffffffffUL)   /* (forgotten: D_COMBINE sends it) */
                    (void) R2E_Regs(c->cs, R_PP_TXCBLEND_0 + R_PP_TXBLEND_STRIDE * k, 4, sh);
            }
            s++;
        }
        left >>= 1;
    }
}

/* Texgen_Update: texproj.c (2026-12-28). Hw_Rare and what is linked behind
 * stay where they were */
CORE_FILL(TexFinal_Fill1, 1224)

/* --- The rare part of the state block --------------------------------------------------- */

ULONG Hw_Rare(struct Core *c, ULONG d)
{
    if (d & D_TFACTOR)
        Colors(c);
    if (d & D_LIGHT)
        Light_Emit(c);
    if ((d & D_TEXGEN) && Texgen_Update(c))
    {
        Core_Extras(c);
        d |= D_VTXFMT;              /* COMP_SEL names the units the TCL computes */
    }
    if (d & D_FOG)
        Fog_Emit(c);
#ifdef RGL_FOGPROBE
    if ((d & D_FOG) && R2E_FogPend && (R2E_FogProbe & FOGP_FIX) && c->hw_ppcntl != 0xffffffffUL)
    {
        R2E_Reg(c->cs, R_WAIT_UNTIL, R_WAIT_3D_IDLE);
        R2E_Reg(c->cs, R_PP_CNTL, c->hw_ppcntl);
        R2E_FogExtra += 2;
    }
#endif
    if (c->vp != NULL)
        d = VProg_Rare(c, d);       /* r200shaders: a running program back after a rebase (vprog.c) */
    return d;
}

/* (Colors is in front of Fill1 since 2026-12-29) */
CORE_FILL(TexFinal_Fill2, 82)
