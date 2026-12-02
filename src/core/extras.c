/*
 * extras.c -- what lighting, fog, texgen and (since 2026-11-30) line
 * smoothing add to the vertex format, the TCL's outputs and PP_CNTL
 * (Core_Extras, the x_* fields the hot paths OR in without a test), and
 * glEnable(GL_LINE_SMOOTH) (Core_LineSmooth).
 *
 * Core_Extras came from light.c on 2026-11-30, and this file is linked LAST
 * (Makefile CORE_LAST): line smoothing grew Core_Extras, and in light.c that
 * moved every late module behind it -- tex13.o among them, whose moving is
 * the likeliest cost of the wide fast path's second build (0.8 % in GLQuake,
 * docs/TODO.md). light.o keeps its 0.23 size (Light_LayoutPad).
 */

#include <exec/types.h>
#include "core.h"
#include "coreint.h"
#include "r200reg.h"

void Core_Extras(struct Core *c)
{
    c->x_vdw = c->vnorm ? 3UL : 0UL;
    c->x_fmt0 = c->vnorm ? R_VTX_N0 : 0;
    c->x_compsel = c->tcl_tex << 16;
    if (c->enables & EN_LIGHTING)
        c->x_compsel |= R_OUTPUT_COLOR_0;
    c->x_out0 = 0;
    c->x_pp &= R_ANTI_ALIAS_LINE;                   /* GL_LINE_SMOOTH stays (Core_LineSmooth) */
    c->x_ucp = 0;
    if (c->enables & EN_FOG)
    {
        c->x_compsel |= R_OUTPUT_COLOR_1;           /* the fog factor (fog.c) */
        c->x_out0 = R_VTX_FP_RGBA << (R_VTX_COLOR_0_SHIFT + 2);
        c->x_pp |= 0x00400000UL;                    /* FOG_ENABLE */
        c->x_ucp = c->fog_tcl;
    }
    if (c->spec_sep && (c->enables & EN_LIGHTING))
    {
        /* separate specular (tex13.c): the TCL's second colour, added after
         * texturing (Mesa r200UpdateSpecular); with fog it carries the factor
         * in its alpha as before */
        c->x_compsel |= R_OUTPUT_COLOR_1;
        c->x_out0 = R_VTX_FP_RGBA << (R_VTX_COLOR_0_SHIFT + 2);
        c->x_pp |= 0x00200000UL;                    /* SPECULAR_ENABLE */
    }
    c->x_se = c->wide_line ? (1UL << 20) : 0;       /* WIDELINE_ENABLE */
    c->x_eye = ((c->enables & (EN_LIGHTING | EN_FOG)) || c->tg_eyepos) ? 1UL : 0UL;
    if (c->vp != NULL)
        VProg_Extras(c);            /* dx81shaders: a running program's outputs and inputs (vprog.c) */
}

/* GL_LINE_SMOOTH: the R200 antialiases lines itself -- PP_CNTL's
 * ANTI_ALIAS_LINE puts each pixel's coverage into the fragment's alpha (Mesa
 * r200_state.c r200Enable does the same), so with blending (GL_SRC_ALPHA,
 * GL_ONE_MINUS_SRC_ALPHA, as GL asks of smooth lines) the edges fade; without
 * blending nothing changes. lib/rglsmooth.c's glEnable hook brings the cap
 * here and not to state.c, whose Core_Enable is hot for GLQuake. The queries
 * read EN_SMOOTH as before, which GL_POINT_SMOOTH and GL_POLYGON_SMOOTH
 * (stored only) share: the last of the three enabled or disabled answers. */
void Core_LineSmooth(struct Core *c, ULONG on)
{
    ULONG bit;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (on)
        c->enables |= EN_SMOOTH;
    else
        c->enables &= ~EN_SMOOTH;
    bit = on ? R_ANTI_ALIAS_LINE : 0UL;
    if ((c->x_pp & R_ANTI_ALIAS_LINE) == bit)
        return;
    c->x_pp = (c->x_pp & ~R_ANTI_ALIAS_LINE) | bit;    /* the state itself: no field of its own,
                                                         * so struct Core keeps its layout */
    c->dirty |= D_PPCNTL;
}
