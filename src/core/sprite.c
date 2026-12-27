/*
 * sprite.c -- GL_ARB_point_sprite and GL_VERTEX_PROGRAM_POINT_SIZE_ARB
 * (2026-12-26)
 *
 * GL_POINTS have gone out as POINT_SPRITES since 2026-11-29 (fog.c), so a
 * sprite is a matter of registers:
 *
 *   SE_TCL_POINT_SPRITE_CNTL  PS_GEN_TEX_n while GL_POINT_SPRITE_ARB is on
 *     and unit n has GL_COORD_REPLACE_ARB and a texture: the rasteriser
 *     stretches coordinate set n over the point, (0, 0) at its top left
 *     corner, (1, 1) at its bottom right one, whatever the vertex carries.
 *     The vertex format keeps the unit's coordinates (Hw_VertexFormat goes
 *     by the units, not by the arrays), so the rasteriser never misses an
 *     input, which would lock the chip (Mesa r200_tcl.c).
 *   RE_CNTL  PERSPECTIVE_ENABLE off for such points alone: the generated
 *     coordinates are not divided by w, and the rasteriser would multiply
 *     them by it. Mesa (r200TclPrimitive) and ATI's driver both do this.
 *   the size  RE_POINTSIZE's (PS_SE_SEL_STATE), or the vertex's own: with
 *     GL_VERTEX_PROGRAM_POINT_SIZE_ARB on and a running program that
 *     writes result.pointsize, SE_SEL_STATE goes off and the TCL's output
 *     format gets VTX_POINT_SIZE (COMP_SEL has OUTPUT_PT_SIZE already,
 *     vprog.c). ATI's fglrx 8.28.8 leaves PS_MULT_CONST in then (its
 *     UpdatePointState and program load clear bit 16 and nothing else);
 *     Mesa writes ATTENCONST | LIN_ATT_ZERO and says that only SE_SEL_STATE
 *     matters under a program. ATI's is taken: it shipped.
 *
 * A program's sizes are window pixels; with a 2 x 2 supersampled back
 * buffer they must double, as glPointSize's do (lib/rglss.c). Neither
 * driver has a multiplier in the chip that works under a program (both
 * leave its vectors alone then), so the program doubles them itself (Twice).
 *
 * Limits: a framebuffer object is drawn upright (core31.c), and the chip
 * counts t from the target's first row: there a sprite's t runs from the
 * bottom up. Polygon modes that draw points on one face and lines or
 * triangles on the other keep the perspective.
 *
 * Linked behind everything (Makefile CORE_V31): a program without sprites
 * runs none of this but Sprite_Emit, once a frame.
 */

#include <exec/types.h>
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "sprite.h"
#include "r200reg.h"
#include "r2emit.h"
#include "r2pvs.h"

#define PS_BASE (R_PS_SE_SEL_STATE | R_PS_MULT_CONST)

void (*sprite_tell)(struct Core *c) = NULL;

#ifdef RGL_SPRITE_PROBE
ULONG Sprite_ProbeMult = R_PS_MULT_CONST;
ULONG Sprite_ProbePersp = 0;
ULONG Sprite_ProbeNoWait = 0;
#endif

/* --- the state ---------------------------------------------------------------- */

/* what of it a draw can see: the replaced units, bit 8 for the program's size */
static ULONG Effect(const struct CoreSprite *s)
{
    return (s->on ? s->replace : 0UL) | (s->vpsize ? 0x100UL : 0UL);
}

/* The state changed (was: Effect before it): SE_TCL_POINT_SPRITE_CNTL goes
 * with the next state block, beside the line width (Fog_Emit) */
static void Changed(struct Core *c, const struct CoreSprite *s, ULONG was)
{
    ULONG now;

    now = Effect(s);
    if (now == was)
        return;
    if (!(now & 0x100UL) && (c->x_out0 & R_VTX_POINT_SIZE))
    {
        c->x_out0 &= ~R_VTX_POINT_SIZE;
        c->dirty |= D_VTXFMT;
    }
    c->hw_linew = 0xffffffffUL;
    c->dirty |= D_FOG;
    if (now != 0 && sprite_tell != NULL)
        sprite_tell(c);             /* (off: Core31_Post tells, after the next draw) */
}

ULONG Sprite_Enable(struct Core *c, ULONG cap, ULONG on)
{
    struct CoreSprite *s;
    ULONG *p;
    ULONG was;

    if (cap != GL_POINT_SPRITE_ARB && cap != GL_VERTEX_PROGRAM_POINT_SIZE_ARB)
        return 0;
    on = on ? 1UL : 0UL;
    s = Core31_Sprite(c, on);       /* off, and never on: nothing to do */
    if (s == NULL)
        return 1;
    p = (cap == GL_POINT_SPRITE_ARB) ? &s->on : &s->vpsize;
    if (*p == on)
        return 1;
    was = Effect(s);
    *p = on;
    Changed(c, s, was);
    return 1;
}

ULONG Sprite_IsEnabled(struct Core *c, ULONG cap, ULONG *on)
{
    struct CoreSprite *s;

    if (cap != GL_POINT_SPRITE_ARB && cap != GL_VERTEX_PROGRAM_POINT_SIZE_ARB)
        return 0;
    s = Core31_Sprite(c, 0);
    *on = (s == NULL) ? 0UL : (cap == GL_POINT_SPRITE_ARB) ? s->on : s->vpsize;
    return 1;
}

/* glTexEnv of GL_POINT_SPRITE_ARB: GL_COORD_REPLACE_ARB of the active unit */
static void Replace(struct Core *c, ULONG pname, LONG param)
{
    struct CoreSprite *s;
    ULONG bit;
    ULONG was;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (pname != GL_COORD_REPLACE_ARB)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    s = Core31_Sprite(c, param != 0);
    if (s == NULL)
        return;
    bit = 1UL << c->active_unit;
    if (((s->replace & bit) != 0) == (param != 0))
        return;
    was = Effect(s);
    s->replace ^= bit;
    Changed(c, s, was);
}

/* What state.c and compat.c do not take themselves of glTexEnv: tex13.c's,
 * but for the new target (its object keeps its bytes and its place) */
void Tex13_TexEnvi(struct Core *c, ULONG target, ULONG pname, LONG param)
{
    if (target == GL_POINT_SPRITE_ARB)
        Replace(c, pname, param);
    else
        Tex13_TexEnviBase(c, target, pname, param);
}

void Tex13_TexEnvfv(struct Core *c, ULONG target, ULONG pname, const float *v)
{
    if (target == GL_POINT_SPRITE_ARB)
        Replace(c, pname, v[0] != 0.0f);
    else
        Tex13_TexEnvfvBase(c, target, pname, v);
}

ULONG Sprite_Active(struct Core *c)
{
    const struct CoreSprite *s;

    s = Core31_Sprite(c, 0);
    return (s != NULL && Effect(s) != 0) ? 1UL : 0UL;
}

/* --- the registers -------------------------------------------------------------- */

/* the point's size is the running program's */
static ULONG ProgramSize(const struct Core *c, const struct CoreSprite *s)
{
    return (s->vpsize && c->vp != NULL && c->vp->active
            && (c->vp->prog->outputs & RVP_OUT_PSIZE)) ? 1UL : 0UL;
}

static ULONG Cntl(struct Core *c, const struct CoreSprite *s)
{
    ULONG v;

    v = PS_BASE;
    if (ProgramSize(c, s))
#ifdef RGL_SPRITE_PROBE
        v = Sprite_ProbeMult;
#else
        v = R_PS_MULT_CONST;
#endif
    if (s->on && s->replace)
        v |= (s->replace & Core_UnitsOn(c)) << R_PS_GEN_TEX_0_SHIFT;
    return v;
}

void Sprite_Emit(struct Core *c)
{
    struct CoreSprite *s;
    ULONG v;

    s = Core31_Sprite(c, 0);
    v = PS_BASE;
    if (s != NULL)
    {
        v = Cntl(c, s);
        s->sent = v;
        /* the buffer went in the middle of a draw: the new one's defaults
         * (before this, in the same block) wrote RE_CNTL as it always is */
        if (s->flat)
            (void) R2E_Reg(c->cs, R_RE_CNTL, Core31_ReCntl(c) & ~R_PERSPECTIVE_ENABLE);
    }
    (void) R2E_Reg(c->cs, R_SE_TCL_POINT_SPRITE_CNTL, v);
}

/* the program's code, where it is (more than 64 instructions: vplarge.c) */
static ULONG *Code(const struct CoreVProg *p)
{
    return (p->lg != NULL && p->lg->instr != p->instr) ? p->lg->instr : (ULONG *) p->instr;
}

static void NewCode(struct CoreVProg *p)
{
    p->serial++;                    /* the code again (vprog.c Send) */
    if (p->serial == 0)
        p->serial = 1;
    p->ps2_serial = p->serial;
}

/* result.pointsize doubled by the program itself: its writes go to a
 * temporary of their own, and one ADD behind the last instruction writes the
 * output. ps2_serial says which load was treated; a program without an
 * instruction or a temporary to spare keeps its sizes. */
static void Twice(struct CoreVProg *p)
{
    ULONG *instr;
    ULONG *w;
    ULONG max;
    ULONG src;
    ULONG t;
    ULONG n;
    ULONG i;

    p->ps2_add = 0;
    p->ps2_serial = p->serial;
    t = p->ntemps;
    instr = Code(p);
    max = (instr != p->instr) ? VPL_MAX_INST : VP_MAX_INST;
    if (p->ninstr >= max || t >= R2PVS_MAX_TEMPS)
        return;
    n = 0;
    for (i = 0; i < p->ninstr; i++)
    {
        w = &instr[i * 4];
        if ((*w & R2PVS_OUT_CLASS_MASK) != R2PVS_OUT_CLASS_POINTSIZE)
            continue;
        *w = (*w & ~(R2PVS_OUT_CLASS_MASK | R2PVS_OUT_INDEX_MASK))
           | R2PVS_OUT_CLASS_TMP | (t << R2PVS_OUT_INDEX_SHIFT);
        n++;
    }
    if (n == 0)
        return;
    src = R2PVS_MAKE_SRC(t, R2PVS_SEL_X, R2PVS_SEL_X, R2PVS_SEL_X, R2PVS_SEL_X, R2PVS_IN_CLASS_TMP, 0);
    w = &instr[p->ninstr * 4];
    w[0] = R2PVS_MAKE_OP(R2PVS_OP_ADD, R2PVS_OUT_CLASS_POINTSIZE, 0, R2PVS_OUT_WRITE_X);
    w[1] = src;
    w[2] = src;
    w[3] = R2PVS_UNUSED(src);
    p->ninstr++;
    p->ps2_add = p->ninstr;
    p->ntemps = t + 1;
    NewCode(p);
}

/* The program's sizes for the target of now: twice as many of its pixels in
 * a 2 x 2 back buffer, the program's own in a framebuffer object, in another
 * context, after a resize without supersampling: the ADD of nothing then */
static void Sizes(struct CoreVProg *p, ULONG twice)
{
    ULONG *w;
    ULONG v;

    if (p->ps2_serial != p->serial)
    {
        if (twice)
            Twice(p);               /* a load not seen yet */
        return;
    }
    if (p->ps2_add == 0)
        return;
    w = Code(p) + (p->ps2_add - 1) * 4;
    v = twice ? w[1] : (ULONG) R2PVS_ZERO(w[1]);
    if (w[2] == v)
        return;
    w[2] = v;
    NewCode(p);
}

/* Before a draw: the output format and SE_TCL_POINT_SPRITE_CNTL follow the
 * program and the units of now. Only dirty bits: the draw's own state block
 * (or core31.c's, or the program's) sends them. */
void Sprite_Sync(struct Core *c)
{
    struct CoreSprite *s;
    ULONG bit;

    s = Core31_Sprite(c, 0);
    if (s == NULL || IN_BEGIN(c))
        return;
    if (s->flat)
        Sprite_Post(c);             /* a glEnd that did not come through the hooks */
    if (Effect(s) == 0)
        return;
    bit = 0;
    if (ProgramSize(c, s))
    {
        bit = R_VTX_POINT_SIZE;
        Sizes(c->vp->prog, s->twice && Core31_FboBound(c) == 0);
    }
    if ((c->x_out0 & R_VTX_POINT_SIZE) != bit)
    {
        c->x_out0 ^= R_VTX_POINT_SIZE;
        c->dirty |= D_VTXFMT;
    }
    if (Cntl(c, s) != s->sent)
    {
        c->hw_linew = 0xffffffffUL;
        c->dirty |= D_FOG;
    }
}

/* mode draws points and nothing else: GL_POINTS, or polygons whose faces
 * that are drawn are all in GL_POINT mode (the extension's own rule: those
 * are sprites too) */
static ULONG AllPoints(const struct Core *c, ULONG mode)
{
    ULONG front;
    ULONG back;

    if (mode == GL_POINTS)
        return 1;
    if (mode < GL_TRIANGLES || mode > GL_POLYGON || c->pm_mask == 0)
        return 0;
    front = back = 1;
    if (c->enables & EN_CULL_FACE)
    {
        front = (c->cull_mode == GL_BACK) ? 1UL : 0UL;
        back = (c->cull_mode == GL_FRONT) ? 1UL : 0UL;
    }
    return ((front || back) && (!front || c->pm_front == GL_POINT)
            && (!back || c->pm_back == GL_POINT)) ? 1UL : 0UL;
}

/* RE_CNTL switched under pixels in flight: the R200 hang's own rule
 * (hangwait.c), taken wider -- one unit too, and alpha-tested pixels.
 * blend_since stays: at worst the next block waits once more. */
static void ReCntl(struct Core *c, ULONG v)
{
#ifdef RGL_SPRITE_PROBE
    if (!Sprite_ProbeNoWait)
#endif
    if ((c->enables & (EN_BLEND | EN_ALPHA_TEST)) || c->blend_since)
        (void) R2E_Reg(c->cs, R_WAIT_UNTIL, R_WAIT_3D_IDLE);
    (void) R2E_Reg(c->cs, R_RE_CNTL, v);
}

/* The draw's state goes out here, so that RE_CNTL can follow it: the draw's
 * own validate finds nothing left. A running program prepares itself, never
 * behind a fixed-function validate (that stopped the card, core31.c). */
void Sprite_Points(struct Core *c, ULONG mode)
{
    struct CoreSprite *s;
    ULONG units;
    ULONG dw;
    ULONG i;

    s = Core31_Sprite(c, 0);
    if (s == NULL || IN_BEGIN(c) || Effect(s) == 0 || CORE_SCISSOR_EMPTY(c) || !AllPoints(c, mode))
        return;
    /* the second round only when the first one's state block took the output
     * format's point size back (Core_Extras, after a texgen change) */
    for (i = 0; i < 2; i++)
    {
        if (VProg_Enabled(c))
        {
            if (VProg_Prepare(c))
                return;             /* refused: the draw is, too */
        }
        else
        {
            units = Core_UnitsOn(c);
            dw = 4 + c->x_vdw + ((units & 1) ? 2UL : 0UL) + ((units & 2) ? 2UL : 0UL);
            if (c->wide_on)
                dw = Tex13_Dw(c, units);
            /* the state's room twice: the draw asks for it once more, and
             * must not flush what goes out here (vprog.c does the same) */
            CORE_ROOM(c, CORE_STATE_MAX + 2 + dw * (CORE_IMMD_VERTS + 1));
            (void) Core_Validate(c);
            Hw_VertexFormat(c, units);
        }
        Sprite_Sync(c);
        if ((c->dirty & (D_VTXFMT | D_FOG)) == 0)
            break;
    }
    if ((s->sent & R_PS_GEN_TEX_MASK) == 0)
        return;                     /* no unit replaced: as any point */
#ifdef RGL_SPRITE_PROBE
    if (Sprite_ProbePersp)
        return;
#endif
    ReCntl(c, Core31_ReCntl(c) & ~R_PERSPECTIVE_ENABLE);
    s->flat = 1;
}

void Sprite_Post(struct Core *c)
{
    struct CoreSprite *s;

    s = Core31_Sprite(c, 0);
    if (s == NULL || !s->flat || IN_BEGIN(c))
        return;                     /* (an open packet: glEnd's Post) */
    s->flat = 0;
    ReCntl(c, Core31_ReCntl(c));
}
