/*
 * hangwait.c -- the R200 hang's waits (Compat_HangWait)
 *
 * Linked behind everything (Makefile CORE_FINAL), so that growing it moves
 * no hot code; compat.o keeps 0.60's body as Compat_HangWaitLayout for its
 * bytes.
 */

#include "core.h"
#include "coreint.h"
#include "r200reg.h"

/* 2026-11-25, THE R200 HANG's waits (docs/audit-2026-11-24-r200-hang.md):
 * a state change between blended draws while their pixels are still in
 * flight wedges the RV280's pixel pipe (TIM/TAM/TDM/PB/RB3D busy; only an
 * RB + CP reset recovers) when unit 1 or more textures or a texture unit
 * is switched. Mesa and ATI never meet it: they write every enabled unit's
 * registers again with each state block, which waits implicitly.
 * Core_Validate calls this before a state block only while guarded pixels
 * may be in flight -- out of ValidateOnce, so a program's unguarded state
 * blocks run the code they ran in 0.18 (inside ValidateOnce the fix cost
 * GLQuake 1.3%: ab_r019, 2026-11-25). It waits for an idle 3D engine
 *   - while blending with unit 1+ textures (RadeonGLBlendWait,
 *     R2E_BlendMtWait): Pelt's blended two-unit shells, between which only
 *     the alpha reference and the TCL uploads change (6 shells: 31 hangs in
 *     1500 frames -> 0);
 *   - when the texture units change (RadeonGLPpWait, R2E_PpWait): GLMix
 *     0.2's death screen (40 in 600 -> 0), DevilutionX's fights (51 in
 *     2149 -> 0 in 3503).
 * The night's blend-only measurements (RadeonGLPpWaitBlend=1): 0 hangs in
 * GLMix and in Pelt (6 shells, 2001 frames).
 *
 * 2026-12-06: alpha-tested pixels in flight count too, for the unit
 * switch. DevilutionX's seams build switched unit 1 on right after an
 * alpha-tested unit-0 pass and off after it, with no blending anywhere:
 * 1-2 hangs a run (RBBM 0x83e9c100, the same pixel side), 0 with glFinish
 * or a GL_ONE/GL_ZERO blend around the pass (Diablo's runs). So
 * Core_Validate calls this while the alpha test is on too, and blend_since
 * carries which pixels may be in flight (HANG_BLENDED, HANG_ALPHA, cleared
 * by Core_GpuIdle); the every-block wait stays blend-only. GLQuake draws
 * its world and models with the alpha test off.
 *
 * hang_units follows every state block while guarded pixels may be in
 * flight; at the first call after an unguarded stretch none are, so a
 * stale value there can only add a wait, never miss one.
 *
 * 2026-12-06 (branch hang-stale): a block called in only for the alpha
 * test, with nothing guarded in flight (blend_since 0: no blended or
 * alpha-tested pixel since the last wait or idle), skips the unit-switch
 * wait -- the pixels in flight are unguarded. The suspect for
 * DevilutionX 1.4's ~2 extra waits a frame with the alpha guard (1,340 ->
 * 2,678 a demo-1 run): a stale hang_units at its first alpha-tested block
 * after an unguarded stretch. While blending, November's rule stands unchanged: a
 * blended block waits at a unit switch even with nothing in flight.
 *
 * 2026-12-06 (branch hang-on, Diablo's ON/OFF probe on 0.60, DevilutionX
 * seams, demo 1): under alpha-tested pixels only a unit switched ON hangs
 * -- glFinish before unit 1 went on: 2 of 2 runs clean; glFinish after the
 * pass, before it went off: 2 of 2 hung (in that glFinish's fence: 1 s,
 * then a CP reset). So with only alpha-tested pixels in flight a switch
 * waits only when it adds a unit; blended pixels keep the November rule
 * (any switch), which the probe did not cover. */
void Compat_HangWait(struct Core *c)
{
    ULONG units;
    ULONG waited;
    ULONG flight;

    units = Core_UnitsOn(c);
    waited = 0;
    if ((R2E_BlendMtWait && (units & ~1UL)
         && ((c->enables & EN_BLEND) || (c->blend_since & HANG_BLENDED)))
        || (R2E_PpWait && units != c->hang_units
            && ((c->enables & EN_BLEND) || (c->blend_since & HANG_BLENDED)
                || ((c->blend_since & HANG_ALPHA) && (units & ~c->hang_units)))))
    {
        (void) R2E_Reg(c->cs, R_WAIT_UNTIL, R_WAIT_3D_IDLE);
        c->stat_unit_waits++;
        waited = 1;
    }
    c->hang_units = units;
    /* what is drawn after this block: blended or alpha-tested pixels in
     * flight again; a wait drained the ones before it */
    flight = 0;
    if (c->enables & EN_BLEND)
        flight |= HANG_BLENDED;
    if (c->enables & EN_ALPHA_TEST)
        flight |= HANG_ALPHA;
    if (waited)
        c->blend_since = flight;
    else
        c->blend_since |= flight;
}
