/*
 * ssaa.c -- supersampling's present (2026-11-30, docs/concept-supersample-
 * 2026-11.md, decided by the user: 2 x 2 and 1 x 2, RadeonGLSupersample,
 * own screens first, no room = off with a log line).
 *
 * With supersampling, lib/rglss.c makes an own-screen context's back buffer
 * twice as wide and/or twice as tall as its screen (CardFlip_Open's
 * wrapper, before card.c allocates it), so everything is drawn at that
 * size. The present then copies it into the screen with the bilinear
 * filter: the screen rectangle's texture coordinates run over the whole
 * back buffer, so each screen pixel's centre falls where two (1 x 2) or
 * four (2 x 2) texels meet, and the filter returns their mean -- the box
 * filter of the samples. The screen is the visible one, or (2026-12-28)
 * what triple buffering keeps hidden, a third or a screen buffer, shown by a
 * pan or a switch afterwards (rglss.c CardFlip_Present).
 *
 * Core_Present here is the entry card.c calls; frame.c's own copy is
 * Core_PresentBase (renamed, its bytes unchanged) and runs for every other
 * present. This file is linked LAST (Makefile CORE_LAST): frame.o sits in
 * front of array.o, GLQuake's hottest code. SsPresent is frame.c's
 * present with the two changes (the source span and the filter); keep the
 * two alike.
 */

#include <exec/types.h>
#include "core.h"
#include "coreint.h"
#include "r200reg.h"

/* The back buffer's factor over the screen in x and y: 1 or 2 each, else 0
 * (not supersampling's shape: frame.c's present) */
static ULONG Factor(ULONG target, ULONG screen)
{
    if (target == screen)
        return 1;
    if (target == 2 * screen)
        return 2;
    return 0;
}

static void SsPresent(struct Core *c, const struct CoreScreen *s, ULONG rx, ULONG ry)
{
    struct R2Cs *cs;
    struct R2Tex t;
    ULONG v[12];
    ULONG w;
    ULONG h;
    ULONG lw;
    ULONG lh;
    ULONG cpp;
    ULONG row;
    ULONG next;
    ULONG bands;
    float ta, tb;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    lw = c->target.width / rx;          /* the screen's share of the back buffer */
    lh = c->target.height / ry;
    w = (lw < s->width) ? lw : s->width;
    h = (lh < s->height) ? lh : s->height;
    Core_Validate(c);
    cs = c->cs;
    cpp = (c->target.color_format == R_COLOR_FORMAT_ARGB8888) ? 4 : 2;

    /* everything drawn so far must be in VRAM before it is read as a texture */
    R2E_Reg(cs, R_RB3D_DSTCACHE_CTLSTAT, R_RB3D_DC_FLUSH_ALL);
    R2E_Reg(cs, R_WAIT_UNTIL, R_WAIT_3D_IDLECLEAN);

    /* vertex state of Mesa's blit: TCL off, window xy, one st pair */
    R2E_Reg(cs, R_SE_VAP_CNTL_STATUS, cs->swap ? R_VC_NO_SWAP : R_VC_32BIT_SWAP);
    R2E_VapCntl(cs, R_VAP_FORCE_W_TO_ONE | (9UL << R_VAP_VF_MAX_VTX_NUM_SHIFT));
    R2E_Reg(cs, R_SE_VTX_STATE_CNTL, 0);
    R2E_Reg(cs, R_SE_VTE_CNTL, 0);
    R2E_VertexFormat(cs, 0, 2UL << R_VTX_TEX0_COMP_CNT_SHIFT, 0, 2UL << R_VTX_TEX0_COMP_CNT_SHIFT,
                     R_OUTPUT_XYZW | R_OUTPUT_TEX_0);
    R2E_Reg(cs, R_SE_CNTL, R_DIFFUSE_SHADE_GOURAUD | R_BFACE_SOLID | R_FFACE_SOLID
                         | R_VTX_PIX_CENTER_OGL | R_ROUND_MODE_ROUND | R_ROUND_PREC_4TH_PIX);

    /* the back buffer as texture 0: NPOT, BILINEAR (frame.c: nearest), REPLACE */
    R2E_Reg(cs, R_PP_CNTL, R_TEX_0_ENABLE | R_TEX_BLEND_0_ENABLE);
    R2E_Combiner(cs, 0, (R_TXC_ARG_R0_COLOR << R_TXC_ARG_C_SHIFT) | R_TXC_OP_MADD,
                 R_TXC_CLAMP_0_1 | R_TXC_OUTPUT_REG_R0,
                 (R_TXA_ARG_R0_ALPHA << R_TXC_ARG_C_SHIFT) | R_TXC_OP_MADD,
                 R_TXC_CLAMP_0_1 | R_TXC_OUTPUT_REG_R0);
    R2E_Reg(cs, R_PP_CNTL_X, 0);
    t.filter = R_CLAMP_S_CLAMP_LAST | R_CLAMP_T_CLAMP_LAST | R_MIN_FILTER_LINEAR | R_MAG_FILTER_LINEAR;
    t.format = R_TXFORMAT_NON_POWER2
             | (cpp == 4 ? (R_TXFORMAT_ARGB8888 | R_TXFORMAT_ALPHA_IN_MAP) : R_TXFORMAT_RGB565);
    t.format_x = 0;
    t.size = (c->target.width - 1) | ((c->target.height - 1) << 16);
    t.pitch = c->target.color_pitch * cpp - 32;
    t.multi = 0;
    t.offset = c->target.color_gpu;
    R2E_Texture(cs, 0, &t);

    /* the screen as the colour target, the rectangle as the scissor */
    R2E_Reg(cs, R_RE_AUX_SCISSOR_CNTL, 0);
    R2E_Reg(cs, R_RE_CNTL, R_SCISSOR_ENABLE);
    R2E_Scissor(cs, 0, 0, w - 1, h - 1);
    R2E_Reg(cs, R_RB3D_PLANEMASK, 0xffffffffUL);
    R2E_Reg(cs, R_RB3D_BLENDCNTL, (R_BLEND_GL_ONE << R_SRC_BLEND_SHIFT)
                                | (R_BLEND_GL_ZERO << R_DST_BLEND_SHIFT));
    R2E_Reg(cs, R_RB3D_CNTL, s->format);
    R2E_ColorTarget(cs, s->gpu, s->pitch, 0);

    /* frame.c's bands (with vertical sync, small at the top, the copy ahead
     * of the beam), the texture coordinates normalised to the screen's
     * share: a screen pixel's centre (i + 0.5) samples the back buffer at
     * (i + 0.5) * factor, where the factor's texels meet */
    v[0] = R2Cs_FloatBits(0.0f);
    v[2] = R2Cs_FloatBits(0.0f);
    v[4] = R2Cs_FloatBits((float) w);
    v[6] = R2Cs_FloatBits((float) w / (float) lw);
    v[8] = v[4];
    v[10] = v[6];
    ta = 0.0f;
    bands = 0;
    for (row = 0; row < h; row = next)
    {
        next = h;
        if (c->sync && ++bands < CORE_PRESENT_BANDS)
        {
            next = row + CORE_PRESENT_BAND0 + row / CORE_PRESENT_GROW;
            if (next > h)
                next = h;
        }
        tb = (float) next / (float) lh;
        v[1] = R2Cs_FloatBits((float) next);
        v[3] = R2Cs_FloatBits(tb);
        v[5] = v[1];
        v[7] = v[3];
        v[9] = R2Cs_FloatBits((float) row);
        v[11] = R2Cs_FloatBits(ta);
        R2E_Immd(cs, R_VF_PRIM_RECT_LIST, 4, 3, v);
        ta = tb;
    }

    /* the next draw goes to the back buffer again, with the client's state */
    c->dirty |= D_INIT;
    Hw_Forget(c);
}

void Core_Present(struct Core *c, const struct CoreScreen *s, LONG x, LONG y)
{
    ULONG rx;
    ULONG ry;

    rx = Factor(c->target.width, s->width);
    ry = Factor(c->target.height, s->height);
    if (x == 0 && y == 0 && rx != 0 && ry != 0 && rx * ry > 1)
        SsPresent(c, s, rx, ry);
    else
        Core_PresentBase(c, s, x, y);
}
