/*
 * vpfinal.c -- a vertex program switched on or off (VProg_Update)
 *
 * Moved out of vprog.c on 2026-12-06 and linked behind everything (Makefile
 * CORE_FINAL): tcl-flush made it 132 bytes longer (the TCL state flush, the
 * fixed function's vectors forgotten), which moved every object behind
 * vprog.o; the 0.61 candidate built that way ran GLQuake about 0.3 %
 * slower than 0.60 while hang-alpha on 0.60's layout ran as fast. vprog.o
 * keeps 0.60's size with VProg_LayoutPad. GLQuake never calls this.
 */

#include <exec/types.h>
#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "r2emit.h"
#include "r2pvs.h"

/* What the fixed function keeps in the TCL's vector memory, forgotten when
 * a program goes off: the next draw sends it again although the shadows
 * say it is there. MEASURED 2026-12-05 (GLBench shader.vp.toggle,
 * Hamiller; RadeonGL docs/TODO.md): after long.vp (64 instructions,
 * temporaries) ran, every fixed-function grid drew 5 of its 10 strips:
 * the program's code (0x180 + i) IS the fixed function's vector
 * 0x080 + i (see the top of this file), so its upload overwrote the MVP
 * and the rest. Forgetting the matrix versions alone fixed it (the light
 * controls, vertex-format units, texture and combiner registers did not);
 * the lights, materials, texture matrices and fog parameters live in the
 * same memory and are forgotten with them. Registers are not: their
 * shadows stay. */
static void ForgetFixedVectors(struct Core *c)
{
    c->hw_mv_ver = 0xffffffffUL;    /* MVP (hwvalid.h) */
    c->hw_proj_ver = 0xffffffffUL;
    c->hw_mvl_ver = 0xffffffffUL;   /* MV and its inverse transpose (Light_Matrices) */
    c->light_dirty = LD_ALL;        /* lights, materials, the light model (Light_Emit) */
    c->hw_fog[1] = 0xffffffffUL;    /* VS_FOG_PARAM (Fog_Emit) */
    c->hw_fog[2] = 0xffffffffUL;
    c->tg_known = 0;                /* the texture matrices (texfinal.c) */
    c->tg_look = TG_ALL;
}

/* active follows enabled, the bound program and whether it was loaded;
 * when it changes the vertex format, COMP_SEL and SE_VAP_CNTL follow */
void VProg_Update(struct Core *c, struct CoreVPState *s, ULONG force)
{
    ULONG on;

    on = (s->enabled && s->prog != NULL && s->prog->loaded) ? 1UL : 0UL;
    if (on != s->active || force)
    {
        /* Every activation sends it all, as its first use does: SE_VAP_CNTL
         * with the program bit, the code with its TCL state flush and
         * VAP_PVS_CNTL_1/2, the parameters. MEASURED 2026-12-03 (GLBench,
         * Hamiller): a program with temporaries enabled AGAIN after fixed-
         * function drawing, with only the program bit and parameters sent
         * (the code was still in bank 1), stopped the CP at its first draw;
         * its first use never did (transform.vp, no temporaries, survived
         * both). VProg_Rare does not run while the program is off. */
        if (on)
            s->sent_gen = ~c->rebase_gen;
        s->active = on;
        s->sent_vap = 0;
        Core_UpdateVnorm(c);        /* vnorm from the state, then Core_Extras: VProg_Extras */
        c->dirty |= D_VTXFMT;
        if (!on)
        {
            /* the TCL state flushed now, ahead of the fixed function's
             * SE_VAP_CNTL the next draw's ValidateOnce writes (see Send):
             * the draws in between are none, only state */
            R2E_Reg(c->cs, R_SE_TCL_STATE_FLUSH, 0);
            ForgetFixedVectors(c);  /* the program's run spoilt them (see there) */
            c->dirty |= D_VAP;      /* SE_VAP_CNTL without the program bit (ValidateOnce) */
            c->dirty |= D_MATRIX | D_LIGHT | D_TEXGEN;  /* held while it ran (HoldFixed) */
            /* a program that sat on the fixed function's vectors itself.
             * RadeonGLVProgBank0=1, its matrices and lights: D_INIT, all
             * of the TCL's state as at a present (audit vcore-10). One with
             * more than 93 rows (2026-12-27), the fog's too: D_FOG, and the
             * rest is forgotten above */
            if (s->b0_used)
            {
                c->dirty |= s->b0_used;
                s->b0_used = 0;
            }
        }
    }
    if (core_state_hook != NULL)
        core_state_hook(c);         /* the task's table: the VP group (vprog.c Hook) */
}

/* 2026-12-27: what is linked behind keeps its place (4 until ForgetFixedVectors
 * had less to forget, 2026-12-28) */
const unsigned char VpFinal_Pad[40] = { 0x52 };
