/*
 * fogfinal.c -- the fog's registers as one group (2026-12-27)
 *
 * MEASURED on Hamiller (Radeon 9200, GLFogSw, 2026-12-27): 0.76 loses a
 * switch of the fog now and then, up to 10 of 100 with one small draw between
 * two of them. Not late: every draw up to the next switch kept the old state.
 * The switch, wrong of 7031 (scenes a, b, x: 300 in 0.76):
 *   PP_CNTL twice, or again before the draw as bad
 *   four empty packets ahead of PP_CNTL     297
 *   PP_MISC, PP_CNTL                        333
 *   PP_FOG_COLOR, PP_CNTL                   283
 *   PP_CNTL, then either of these pairs     none
 *   PP_CNTL behind a WAIT_UNTIL 3D_IDLE     none
 *   PP_MISC, PP_FOG_COLOR, PP_CNTL          none, a PP_CNTL ahead of it or not
 * The colour, the fog staying on, of 4000 (scene c: 181 and 175 in 0.76):
 *   PP_FOG_COLOR twice                      173
 *   PP_MISC, PP_FOG_COLOR                   159
 *   PP_FOG_COLOR, PP_CNTL                   lost as well (the count is not known)
 *   PP_MISC, PP_FOG_COLOR, PP_CNTL          none
 * Why the chip wants it so is not known. Never lost: PP_CNTL's alpha test and
 * texture bits, the TCL's fog mode, the fog vector, and the switches at
 * a clear (scene y, 0 of 4000 in 0.76). Mesa's r200 and ATI's driver always
 * send PP_MISC and PP_FOG_COLOR ahead of PP_CNTL; we sent each only when it
 * changed.
 *
 * So whatever changes the fog on the card -- the switch, the colour, a
 * clear while it is on -- ends with these three registers in this order,
 * all from the state and the shadows. They go out at the end of the fog's
 * part of the state block (Hw_Rare, D_FOG), behind the block's own PP_CNTL:
 * that one is in ValidateOnce, GLQuake's hot code, which stays as it is. A
 * clear writes a PP_CNTL of its own, with the two others ahead of it.
 * MEASURED with this module: all 15 scenes of GLFogSw right.
 *
 * hw_fog[0] tells what the card has:
 *   0xffffffff  no fog
 *   0           fog perhaps, the colour forgotten (D_INIT)
 *   else        fog, and this PP_FOG_COLOR (never 0: FOG_USE_SPEC_ALPHA)
 *
 * Linked behind everything (Makefile CORE_V31), so that no hot code moves;
 * fog.o keeps its bytes. A program without fog sends what it always sent.
 */

#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#ifdef RGL_FOGPROBE
#include "r2pm4.h"                  /* R2_PKT2 */
#endif

#define FOG_USE_SPEC_ALPHA (3UL << 25)
#define NO_FOG             0xffffffffUL

/* PP_FOG_COLOR for the program's colour */
static ULONG FogColor(struct Core *c)
{
    return (Core_Unit255(c->fog_color[0]) << 16) | (Core_Unit255(c->fog_color[1]) << 8)
         | Core_Unit255(c->fog_color[2]) | FOG_USE_SPEC_ALPHA;
}

/* PP_MISC: the alpha test's reference and function, as hwvalid.h (D_ALPHA) */
static ULONG Misc(struct Core *c)
{
    return Core_Unit255(c->alpha_ref) | (Hw_DepthFunc(c->alpha_func) << R_ALPHA_TEST_SHIFT);
}

/* PP_MISC and PP_FOG_COLOR, neighbours: one packet */
static void Lead(struct Core *c, ULONG col)
{
    ULONG v[2];

    v[0] = Misc(c);
    v[1] = col;
    R2E_Regs(c->cs, R_PP_MISC, 2, v);
}

/* PP_CNTL as the state block just wrote it, or as a fragment shader's image
 * left it (FsSend keeps the shadow) */
static void Cntl(struct Core *c)
{
    if (c->hw_ppcntl != 0xffffffffUL)       /* (forgotten: the tests' no_shadow only) */
        R2E_Reg(c->cs, R_PP_CNTL, c->hw_ppcntl);
}

#ifdef RGL_FOGPROBE
static void ProbeEmit(struct Core *c);
#endif

/* D_INIT: the registers are the defaults', but PP_CNTL's fog bit is what it was */
void Fog_Forget(struct Core *c)
{
    ULONG had;

    had = c->hw_fog[0];
    Fog_ForgetBase(c);                      /* fog.c */
#ifdef RGL_FOGPROBE
    if (R2E_FogMode != FOGM_FIX)
        return;
#endif
    if (had != NO_FOG)
        c->hw_fog[0] = 0;
}

void Fog_Emit(struct Core *c)
{
    ULONG had;
    ULONG col;

#ifdef RGL_FOGPROBE
    if (R2E_FogMode != FOGM_FIX)
    {
        ProbeEmit(c);
        return;
    }
#endif
    had = c->hw_fog[0];
    if (c->enables & EN_FOG)
    {
        col = FogColor(c);
        c->hw_fog[0] = col;                 /* the group's: fog.c finds it there already */
        Fog_EmitBase(c);
        if (col == had)
            return;                         /* the vector, the line width: nothing of the group */
    }
    else
    {
        Fog_EmitBase(c);
        if (had == NO_FOG)
            return;
        col = FogColor(c);
        c->hw_fog[0] = NO_FOG;
    }
    Lead(c, col);
    Cntl(c);
#ifdef RGL_FOGPROBE
    R2E_FogExtra += 2;
#endif
}

/* A clear while the card has the fog on, right ahead of its own PP_CNTL
 * without it (clrfinal.c); the next draw brings the fog back */
void Fog_Lead(struct Core *c)
{
#ifdef RGL_FOGPROBE
    if (R2E_FogMode != FOGM_FIX)
        return;
    R2E_FogExtra++;
#endif
    Lead(c, FogColor(c));
    c->hw_fog[0] = NO_FOG;
    c->dirty |= D_FOG;
}

#ifdef RGL_FOGPROBE
/* the probes' second round (r2emit.h, RadeonGLFogProbe=2001..2010) */

static void Fill(struct Core *c)
{
    ULONG *p;
    ULONG i;

    p = R2Cs_Room(c->cs, 4);
    if (p == NULL)
        return;
    for (i = 0; i < 4; i++)
        p[i] = R2_OUT(c->cs, R2_PKT2);
    c->cs->ptr = p + 4;
}

/* the fog's switch, right ahead of ValidateOnce's PP_CNTL */
void Fog_Ahead(struct Core *c)
{
    if (R2E_FogMode == FOGM_SW_MISC)
        R2E_Reg(c->cs, R_PP_MISC, Misc(c));
    else if (R2E_FogMode == FOGM_SW_COLOR)
        R2E_Reg(c->cs, R_PP_FOG_COLOR, FogColor(c));
    else if (R2E_FogMode == FOGM_FILL)
        Fill(c);
    else
        return;
    R2E_FogExtra++;
}

ULONG Fog_Color(struct Core *c)
{
    return FogColor(c);
}

static void ProbeEmit(struct Core *c)
{
    ULONG had;
    ULONG col;

    had = c->hw_fog[0];
    col = FogColor(c);
    if ((c->enables & EN_FOG) && !R2E_FogPend && had != NO_FOG && had != col)
    {
        /* the colour alone, the fog staying on */
        switch (R2E_FogMode)
        {
            case FOGM_COL_GROUP:
                Lead(c, col);
                Cntl(c);
                break;
            case FOGM_COL_MISC:
                Lead(c, col);
                break;
            case FOGM_COL_CNTL:
                R2E_Reg(c->cs, R_PP_FOG_COLOR, col);
                Cntl(c);
                break;
            case FOGM_COL_TWICE:
                R2E_Reg(c->cs, R_PP_FOG_COLOR, col);
                R2E_Reg(c->cs, R_PP_FOG_COLOR, col);
                break;
            case FOGM_FILL:
                Fill(c);
                R2E_Reg(c->cs, R_PP_FOG_COLOR, col);
                break;
            default:
                col = had;                  /* the release's: fog.c writes it, alone */
        }
        if (col != had)
        {
            c->hw_fog[0] = col;
            R2E_FogExtra++;
        }
    }
    Fog_EmitBase(c);
    if (R2E_FogPend && (R2E_FogMode == FOGM_SW_MISC_B || R2E_FogMode == FOGM_SW_COLOR_B))
    {
        /* the switch, behind the block's PP_CNTL: the fix's place */
        if (R2E_FogMode == FOGM_SW_MISC_B)
            R2E_Reg(c->cs, R_PP_MISC, Misc(c));
        else
            R2E_Reg(c->cs, R_PP_FOG_COLOR, FogColor(c));
        Cntl(c);
        R2E_FogExtra += 2;
    }
}
#endif
