/*
 * clrfinal.c -- glClear (Core_Clear), linked behind everything.
 *
 * Moved out of frame.c on 2026-12-06 (Makefile CORE_FINAL; frame.o keeps
 * 0.60's body as Core_ClearLayout, so nothing behind it moves). The only
 * change: the clear leaves the R200 hang's in-flight bits as it found
 * them. GLQuake (gl_ztrick 0) clears the depth buffer at the start of
 * every frame with the alpha test still on from the last frame's 2D pass;
 * with the alpha guard (hang-alpha, hangwait.c) that clear marked
 * alpha-tested pixels in flight, and the world's first switch to unit 1
 * waited for nothing -- about one of hang-alpha's ~1.3 extra waits a
 * frame (demo1: ~1,743 waits a run on 0.60, ~3,003 with hang-alpha).
 *
 * Clearing is a draw: one window-space RECT_LIST over the target, with TCL
 * off for that one draw (Mesa r200_blit's vertex state) and the colour,
 * depth test and masks set to what the clear needs. The scissor box applies
 * as GL wants. Every block the clear changed is marked dirty, so the next
 * draw restores the client's state.
 *
 * A target 2048 rows high (supersampling at 1024 rows, a 2048 framebuffer
 * object) is drawn above the R200's row 2048 (r2emit.h R2E_COORD_MAX,
 * MEASURED 2026-12-16; x has no such limit): the clear's corner held at
 * R2E_COORD_MAX, and the viewport's rows squeezed by Core_ViewportFit,
 * which hwvalid.h calls instead of R2E_Viewport for such a target only --
 * here, behind everything, so that no hot code moves.
 */

#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "core31.h"

#define CLEAR_BITS (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT \
                    | GL_ACCUM_BUFFER_BIT)

void Core_Clear(struct Core *c, ULONG mask)
{
    struct R2Cs *cs;
    ULONG v[12];
    ULONG rb3d;
    ULONG plane;
    ULONG color;
    float x1;
    float y1;
    float z;
    ULONG before;
    ULONG waits;
    ULONG gen;
    ULONG z24;
    ULONG zst;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (mask & ~CLEAR_BITS)
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    /* minigl 31 M4: a Z24S8 context clears its stencil too (core31.c, the
     * target pointed at its buffer before the validate below sends it) */
    z24 = Core31_Z24On(c);
    if (!z24)
        mask &= ~GL_STENCIL_BUFFER_BIT;
    if (mask & GL_ACCUM_BUFFER_BIT)
        Core31_AccumClear(c);       /* M10: in fast RAM (core31.c) */
    if (!(mask & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)))
        return;                     /* no stencil (Z16) or accumulation buffer */
    if ((mask & GL_DEPTH_BUFFER_BIT) && !c->depth_mask)
        mask &= ~GL_DEPTH_BUFFER_BIT;   /* glDepthMask(FALSE) masks clears too */
    if ((mask & GL_COLOR_BUFFER_BIT) && c->color_mask == 0)
        mask &= ~GL_COLOR_BUFFER_BIT;
    if (mask == 0 || CORE_SCISSOR_EMPTY(c))
        return;                     /* the scissor box limits clears too */
    CORE_ROOM(c, CORE_DRAW_DW);
    /* The client's state is validated here, but the clear draws none of
     * it: its own PP_CNTL has no alpha test and no texture, its RB3D_CNTL
     * no blending. So the R200 hang's bits (hangwait.c) stay as they were
     * -- Compat_HangWait, called from Core_Validate while the client has
     * the alpha test or blending on, would mark that kind of pixel in
     * flight, and the next unit switch would wait for nothing. A wait in
     * here, or an idle engine, drained everything before the clear. */
    before = c->blend_since;
    waits = c->stat_unit_waits;
    gen = c->stream_gen;
    Core_Validate(c);               /* scissor, target and the rest up to date */
    if (c->stat_unit_waits != waits || c->stream_gen != gen)
        c->blend_since = 0;
    else
        c->blend_since = before;
    cs = c->cs;
    Core31_ClearFbo(c);             /* minigl 31 M8: an FBO's box upright */

    rb3d = c->target.color_format;
    plane = 0;
    if (mask & GL_COLOR_BUFFER_BIT)
    {
        if (c->color_mask != 0xf)
            rb3d |= R_PLANE_MASK_ENABLE;
        plane = Core_PlaneMask(c->target.color_format, c->color_mask);
    }
    else
        rb3d |= R_PLANE_MASK_ENABLE;    /* depth only: no colour writes at all */
    if (mask & GL_DEPTH_BUFFER_BIT)
        rb3d |= R_Z_ENABLE;
    zst = R_DEPTH_FORMAT_16BIT_INT_Z | R_Z_TEST_ALWAYS | R_STENCIL_TEST_ALWAYS | R_Z_WRITE_ENABLE;
    if (z24)
        zst = Core31_ClearZst(c, mask, &rb3d);  /* STENCILREFMASK sent, STENCIL_ENABLE */

    /* TCL off, window coordinates in (Mesa r200_blit emit_vtx_state) */
    R2E_VapCntl(cs, R_VAP_FORCE_W_TO_ONE | (9UL << R_VAP_VF_MAX_VTX_NUM_SHIFT));
    R2E_Reg(cs, R_SE_VTE_CNTL, R_VTX_XY_FMT | R_VTX_Z_FMT);
    R2E_VertexFormat(cs, R_VTX_Z0 | (R_VTX_PK_RGBA << R_VTX_COLOR_0_SHIFT), 0,
                     R_VTX_Z0 | (R_VTX_PK_RGBA << R_VTX_COLOR_0_SHIFT), 0,
                     R_OUTPUT_XYZW | R_OUTPUT_COLOR_0);
    if (c->hw_fog[0] != 0xffffffffUL)
        Fog_Lead(c);                /* the fog goes off with PP_CNTL: its group (fogfinal.c) */
    R2E_Reg(cs, R_PP_CNTL, R_TEX_BLEND_0_ENABLE);
    R2E_Combiner(cs, 0, (R_TXC_ARG_DIFFUSE_COLOR << R_TXC_ARG_C_SHIFT) | R_TXC_OP_MADD,
                 R_TXC_CLAMP_0_1 | R_TXC_OUTPUT_REG_R0,
                 (R_TXA_ARG_DIFFUSE_ALPHA << R_TXC_ARG_C_SHIFT) | R_TXC_OP_MADD,
                 R_TXC_CLAMP_0_1 | R_TXC_OUTPUT_REG_R0);
    R2E_Reg(cs, R_RB3D_CNTL, rb3d);
    R2E_Reg(cs, R_RB3D_PLANEMASK, plane);
    R2E_Reg(cs, R_RB3D_ZSTENCILCNTL, zst);
    R2E_Reg(cs, R_SE_CNTL, R_BFACE_SOLID | R_FFACE_SOLID | R_FLAT_SHADE_VTX_LAST
                         | R_DIFFUSE_SHADE_GOURAUD | R_ALPHA_SHADE_GOURAUD
                         | R_VTX_PIX_CENTER_OGL | R_ROUND_MODE_TRUNC | R_ROUND_PREC_8TH_PIX);

    /* three corners of the target; the rect list's fourth is implied */
    x1 = (float) c->target.width;
    y1 = (float) c->target.height;
    if (y1 > R2E_COORD_MAX)             /* 2048 rows (above) */
        y1 = R2E_COORD_MAX;
    z = c->clear_depth;
    color = (Core_Unit255(c->clear_color[3]) << 24) | (Core_Unit255(c->clear_color[2]) << 16)
          | (Core_Unit255(c->clear_color[1]) << 8) | Core_Unit255(c->clear_color[0]);
    v[0] = R2Cs_FloatBits(0.0f); v[1] = R2Cs_FloatBits(y1); v[2] = R2Cs_FloatBits(z); v[3] = color;
    v[4] = R2Cs_FloatBits(x1);   v[5] = R2Cs_FloatBits(y1); v[6] = R2Cs_FloatBits(z); v[7] = color;
    v[8] = R2Cs_FloatBits(x1);   v[9] = R2Cs_FloatBits(0.0f); v[10] = R2Cs_FloatBits(z); v[11] = color;
    R2E_Immd(cs, R_VF_PRIM_RECT_LIST | R_VF_COLOR_ORDER_RGBA, 4, 3, v);
    /* RadeonGLTclFlush=1 (branch hang-watchdog): the TCL-off clear drained
     * before TCL comes back, as the DRM's R200 depth clear ends
     * (linux-ums radeon_state.c:1367, less HOST_IDLECLEAN, which the checker
     * refuses and the fence does not use either) */
#ifdef RGL_PROBES
    if (R2E_TclFlushOn)
        R2E_Reg(cs, R_WAIT_UNTIL, R_WAIT_2D_IDLECLEAN | R_WAIT_3D_IDLECLEAN);   /* as the fence */
#endif

    /* back to the client's state at the next draw */
    c->dirty |= D_VAP | D_VTXFMT | D_PPCNTL | D_COMBINE | D_RB3D | D_PLANEMASK
              | D_ZSTENCIL | D_SECNTL;
    Hw_Forget(c);
}

/* The viewport's y scale and offset (s[0], s[1]) for a target of fb rows:
 * squeezed about row 0, so that fb lands on R2E_COORD_MAX -- the same
 * mapping for every viewport into that target, no seams between them */
void Core_CoordFit(float *s, ULONG fb)
{
    float k;

    if ((float) fb <= R2E_COORD_MAX)
        return;
    k = R2E_COORD_MAX / (float) fb;
    s[0] *= k;
    s[1] *= k;
}

/* R2E_Viewport's registers (Mesa r200UpdateWindow, y flipped) for a target
 * 2048 rows high, the rows squeezed. Float locals: SAS/C evaluates float
 * expressions as double. */
void Core_ViewportFit(struct Core *c)
{
    ULONG v[6];
    float f[6];
    ULONG i;

    f[0] = (float) c->vp_w * 0.5f;
    f[1] = (float) c->vp_x + (float) c->vp_w * 0.5f;
    f[2] = -(float) c->vp_h * 0.5f;
    f[3] = (float) c->target.height - ((float) c->vp_y + (float) c->vp_h * 0.5f);
    f[4] = (c->depth_far - c->depth_near) * 0.5f;
    f[5] = (c->depth_far + c->depth_near) * 0.5f;
    Core_CoordFit(f + 2, c->target.height);
    for (i = 0; i < 6; i++)
        v[i] = R2Cs_FloatBits(f[i]);
    (void) R2E_Regs(c->cs, R_SE_VPORT_XSCALE, 6, v);
}

/* 2026-12-27: glClear came out 154 bytes shorter with the fog's group in it, and
 * vpparam.o behind (VProg_Env, VProg_Local, VProg_SendParams: hot with a vertex
 * program, and no function tools/hot_layout.ref knows) slid by as much, off
 * their lines and cache sets on the 68060. Here they are where 0.76 had them.
 * Resize it with every change to this file (build/rgl/minigl.map). */
const unsigned char Clear_Pad[156] = { 0x52 };
