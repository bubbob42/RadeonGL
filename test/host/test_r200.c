/*
 * test_r200.c -- host tests for the R200 packet layer: encodings against
 * the drivers' own values, the emitter against the checker, the checker
 * against streams it must refuse, and the ring against a simulated CP.
 */

#include <stdio.h>
#include <string.h>
#include "testkit.h"
#include "r2cs.h"
#include "r2emit.h"
#include "r2ring.h"
#include "r2cp.h"
#include "r2check.h"
#include "r2pm4.h"
#include "r200reg.h"
#include "r2pvs.h"
#include "r2afs.h"
#include "simcp.h"

/* --- A fake VRAM map ----------------------------------------------------------- */

#define COLOR_GPU  0x00100000UL
#define COLOR_SIZE 0x00140000UL     /* 640 x 480 x 4 = 0x12c000 */
#define DEPTH_GPU  0x00280000UL
#define DEPTH_SIZE 0x000a0000UL     /* 640 x 480 x 2 = 0x96000 */
#define TEX_GPU    0x00400000UL
#define TEX_SIZE   0x00400000UL
#define VTX_GPU    0x00800000UL
#define VTX_SIZE   0x00100000UL
#define IDX_GPU    0x00900000UL
#define IDX_SIZE   0x00010000UL
#define RING_GPU   0x01000000UL
#define FENCE_REG  R_SCRATCH_REG2

/* host copy of the vertex and index ranges, for the checker's peek */
static ULONG vram[(IDX_GPU + IDX_SIZE - VTX_GPU) / 4];

static LONG Peek(APTR ctx, ULONG gpu, ULONG *val)
{
    (void) ctx;
    if (gpu < VTX_GPU || gpu >= IDX_GPU + IDX_SIZE || (gpu & 3) != 0)
        return -1;
    *val = vram[(gpu - VTX_GPU) / 4];
    return 0;
}

static void Cfg(struct R2ChkCfg *cfg, int with_peek)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->range[0].gpu = COLOR_GPU; cfg->range[0].size = COLOR_SIZE; cfg->range[0].kinds = R2K_COLOR;
    cfg->range[1].gpu = DEPTH_GPU; cfg->range[1].size = DEPTH_SIZE; cfg->range[1].kinds = R2K_DEPTH;
    cfg->range[2].gpu = TEX_GPU;   cfg->range[2].size = TEX_SIZE;   cfg->range[2].kinds = R2K_TEXTURE;
    cfg->range[3].gpu = VTX_GPU;   cfg->range[3].size = VTX_SIZE;   cfg->range[3].kinds = R2K_VERTEX;
    cfg->range[4].gpu = IDX_GPU;   cfg->range[4].size = IDX_SIZE;   cfg->range[4].kinds = R2K_INDEX;
    cfg->range[5].gpu = RING_GPU;  cfg->range[5].size = 0x10000;    cfg->range[5].kinds = R2K_RING;
    cfg->nranges = 6;
    cfg->fence_reg = FENCE_REG;
    if (with_peek)
    {
        cfg->peek = Peek;
        cfg->peek_ctx = NULL;
    }
}

static ULONG lcg = 12345;

static ULONG Rand(void)
{
    lcg = lcg * 1103515245UL + 12345UL;
    return (lcg >> 8) & 0xffffffUL;
}

/* xyz + packed colour in, TCL on: 4 dwords a vertex */
#define FMT0_XYZC   (R_VTX_Z0 | (R_VTX_PK_RGBA << R_VTX_COLOR_0_SHIFT))
#define TRI_CNTL    (R_VF_PRIM_TRIANGLES | R_VF_COLOR_ORDER_RGBA | R_VF_TCL_OUTPUT_VTX_ENABLE)

static const float identity[16] =
{
    1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1
};

/* Everything a TCL draw into a 640x480 ARGB8888 + Z16 target needs. */
static LONG SetupFrame(struct R2Cs *cs)
{
    R2E_TclDefaults(cs);
    R2E_RasterDefaults(cs);
    R2E_ColorTarget(cs, COLOR_GPU, 640, 0);
    R2E_DepthTarget(cs, DEPTH_GPU, 640);
    R2E_Scissor(cs, 0, 0, 639, 479);
    R2E_Viewport(cs, 0, 0, 640, 480, 0, 1, 480);
    R2E_Reg(cs, R_RB3D_CNTL, R_COLOR_FORMAT_ARGB8888 | R_Z_ENABLE);
    R2E_Reg(cs, R_PP_CNTL, R_TEX_BLEND_0_ENABLE);
    R2E_VertexFormat(cs, FMT0_XYZC, 0,
                     R_VTX_Z0 | R_VTX_W0 | (R_VTX_FP_RGBA << R_VTX_COLOR_0_SHIFT), 0,
                     R_OUTPUT_XYZW | R_OUTPUT_COLOR_0);
    return R2E_Matrix(cs, R_VS_MATRIX_2_MVP, identity);
}

static LONG Triangle(struct R2Cs *cs, float z)
{
    ULONG v[12];
    ULONG i;

    for (i = 0; i < 3; i++)
    {
        v[i * 4 + 0] = R2Cs_FloatBits(i == 1 ? 1.0f : -1.0f);
        v[i * 4 + 1] = R2Cs_FloatBits(i == 2 ? 1.0f : -1.0f);
        v[i * 4 + 2] = R2Cs_FloatBits(z);
        v[i * 4 + 3] = 0xff0000ffUL;
    }
    return R2E_Immd(cs, TRI_CNTL, 4, 3, v);
}

static LONG CheckBuf(const ULONG *buf, ULONG n, ULONG swap, int with_peek,
                     struct R2ChkState *st, struct R2ChkError *err)
{
    struct R2ChkCfg cfg;

    Cfg(&cfg, with_peek);
    return R2Chk_Run(&cfg, st, buf, n, swap, 0, err);
}

/* --- Encodings ----------------------------------------------------------------- */

static void test_headers(void)
{
    /* Linux r100_ring_test: PACKET0(scratch, 0) */
    CHECK_HEX(R2_PKT0(R_SCRATCH_REG0, 0), 0x00000578UL);
    CHECK_HEX(R2_PKT0(R_SE_VAP_CNTL, 0), 0x00000820UL);
    /* Mesa OUT_VEC of a matrix: CP_PACKET0_ONE(VECTOR_DATA, 16 - 1) */
    CHECK_HEX(R2_PKT0_ONE(R_SE_TCL_VECTOR_DATA_REG, 15), 0x000f8881UL);
    /* Mesa r200_blit: R200_CP_CMD_3D_DRAW_IMMD_2 | (12 << 16) */
    CHECK_HEX(R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 12), 0xc00c3500UL);
    /* Mesa R200_CP_CMD_* carry the type bits */
    CHECK_HEX(R2_PKT3(R2_OP_NOP, 0), 0xc0001000UL);
    CHECK_HEX(R2_PKT3(R2_OP_3D_LOAD_VBPNTR, 0), 0xc0002f00UL);
    CHECK_HEX(R2_PKT3(R2_OP_INDX_BUFFER, 0), 0xc0003300UL);
    CHECK_HEX(R2_PKT3(R2_OP_3D_DRAW_VBUF_2, 0), 0xc0003400UL);
    CHECK_HEX(R2_PKT3(R2_OP_3D_DRAW_INDX_2, 0), 0xc0003600UL);
    /* and the decoders read them back */
    CHECK_INT(R2_PKT_TYPE(R2_PKT3(R2_OP_NOP, 7)), 3);
    CHECK_INT(R2_PKT_COUNT(R2_PKT3(R2_OP_NOP, 0x3fff)), 0x3fff);
    CHECK_HEX(R2_PKT0_REG(R2_PKT0(R_PP_TXOFFSET_0 + 5 * R_PP_TXOFFSET_STRIDE, 0)), 0x2d78UL);
    CHECK_INT(R2_PKT0_ONE_REG_WR(R2_PKT0_ONE(R_SE_TCL_SCALAR_DATA_REG, 3)), 1);
    CHECK_INT(R2_PKT0_ONE_REG_WR(R2_PKT0(R_SE_TCL_SCALAR_DATA_REG, 3)), 0);
    CHECK_INT(R2_PKT3_OPCODE(R2_PKT3(R2_OP_3D_DRAW_INDX_2, 5)), R2_OP_3D_DRAW_INDX_2);
    /* the highest register a type-0 header reaches */
    CHECK_HEX(R2_PKT0_REG(R2_PKT0(0x7ffcUL, 0)), 0x7ffcUL);
}

static void test_swap(void)
{
    ULONG buf[4];
    struct R2Cs cs;

    CHECK_HEX(R2Cs_Swap32(0x11223344UL), 0x44332211UL);
    CHECK_HEX(R2Cs_FloatBits(1.0f), 0x3f800000UL);
    CHECK_HEX(R2Cs_FloatBits(-2.0f), 0xc0000000UL);
    R2Cs_InitBuffer(&cs, buf, 4, 1);
    CHECK_INT(R2E_Reg(&cs, R_PP_CNTL, 0x00001010UL), R2_OK);
    CHECK_HEX(buf[0], R2Cs_Swap32(R2_PKT0(R_PP_CNTL, 0)));
    CHECK_HEX(buf[1], 0x10100000UL);
    R2Cs_InitBuffer(&cs, buf, 4, 0);
    R2E_Reg(&cs, R_PP_CNTL, 0x00001010UL);
    CHECK_HEX(buf[1], 0x00001010UL);
}

static void test_vtx_sizes(void)
{
    ULONG i;
    ULONG f0;
    ULONG f1;
    int same;

    CHECK_INT(R2E_VtxDwords(0, 0), 2);
    CHECK_INT(R2E_VtxDwords(R_VTX_Z0, 0), 3);
    CHECK_INT(R2E_VtxDwords(FMT0_XYZC, 0), 4);
    /* Mesa blit: XY + one 2-component texture coordinate */
    CHECK_INT(R2E_VtxDwords(0, 2UL << R_VTX_TEX0_COMP_CNT_SHIFT), 4);
    /* GLQuake multitexture world vertex: xyz, colour, st0, st1 */
    CHECK_INT(R2E_VtxDwords(FMT0_XYZC, 2 | (2UL << 3)), 8);
    /* with a normal and float RGBA */
    CHECK_INT(R2E_VtxDwords(R_VTX_Z0 | R_VTX_N0 | (R_VTX_FP_RGBA << R_VTX_COLOR_0_SHIFT), 0), 10);
    /* texture component counts 5..7 count nothing (Linux) */
    CHECK_INT(R2E_VtxDwords(0, 7), 2);
    same = 1;
    for (i = 0; i < 4000; i++)
    {
        f0 = (Rand() << 8) ^ Rand();
        f1 = Rand();
        if (R2E_VtxDwords(f0, f1) != R2Chk_VtxDwords(f0, f1))
            same = 0;
    }
    CHECK(same);
}

/* --- Emitter output, checked ---------------------------------------------------- */

static void test_frame(ULONG swap)
{
    ULONG buf[1024];
    struct R2Cs cs;
    struct R2ChkState st;
    struct R2ChkError err;
    ULONG *tri;
    ULONG n;
    LONG e;

    R2Cs_InitBuffer(&cs, buf, 1024, swap);
    CHECK_INT(SetupFrame(&cs), R2_OK);
    tri = cs.ptr;
    CHECK_INT(Triangle(&cs, 0.5f), R2_OK);
    CHECK_INT(R2E_Fence(&cs, FENCE_REG, 1), R2_OK);
    n = (ULONG) (cs.ptr - buf);
    CHECK_HEX(swap ? R2Cs_Swap32(tri[0]) : tri[0], R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 12));
    CHECK_HEX(swap ? R2Cs_Swap32(tri[1]) : tri[1],
              TRI_CNTL | R_VF_PRIM_WALK_RING | (3UL << R_VF_VERTEX_NUMBER_SHIFT));
    R2Chk_Reset(&st);
    e = CheckBuf(buf, n, swap, 0, &st, &err);
    CHECK_INT(e, R2CE_OK);
    if (e != R2CE_OK)
        printf("  frame: %s at %lu what 0x%lx value 0x%lx\n", R2Chk_ErrorName(e),
               (unsigned long) err.at, (unsigned long) err.what, (unsigned long) err.value);
    CHECK_INT(st.draws, 1);
    CHECK_INT(st.vertices, 3);
    CHECK_INT(st.dw_reg + st.dw_draw + st.dw_nop, n);
    /* the same stream read in the wrong byte order is refused */
    R2Chk_Reset(&st);
    CHECK(CheckBuf(buf, n, !swap, 0, &st, &err) != R2CE_OK);
}

/* Mesa 21.3 r200_blit(): the 3D-engine copy RadeonGL presents with. Its
 * state and draw, rebuilt with our emitter, must give Mesa's dwords and
 * pass the checker. */
static void test_mesa_blit(void)
{
    ULONG buf[256];
    struct R2Cs cs;
    struct R2Tex t;
    struct R2ChkState st;
    struct R2ChkError err;
    ULONG verts[12];
    ULONG *draw;
    ULONG *re_cntl;
    ULONG i;
    LONG e;

    R2Cs_InitBuffer(&cs, buf, 256, 0);
    /* emit_vtx_state (a TCL chip) */
    R2E_Reg(&cs, R_SE_VAP_CNTL_STATUS, 0);
    R2E_Reg(&cs, R_SE_VAP_CNTL, R_VAP_FORCE_W_TO_ONE | (9UL << R_VAP_VF_MAX_VTX_NUM_SHIFT));
    CHECK_HEX(buf[3], 0x00250000UL);
    R2E_Reg(&cs, R_SE_VTX_STATE_CNTL, 0);
    R2E_Reg(&cs, R_SE_VTE_CNTL, 0);
    R2E_Reg(&cs, R_SE_VTX_FMT_0, 0);
    R2E_Reg(&cs, R_SE_VTX_FMT_1, 2UL << R_VTX_TEX0_COMP_CNT_SHIFT);
    R2E_Reg(&cs, R_SE_CNTL, R_DIFFUSE_SHADE_GOURAUD | R_BFACE_SOLID | R_FFACE_SOLID
                          | R_VTX_PIX_CENTER_OGL | R_ROUND_MODE_ROUND | R_ROUND_PREC_4TH_PIX);
    /* emit_tx_setup: REPLACE from texture 0, 256 x 256 RGB565 NPOT */
    R2E_Reg(&cs, R_PP_CNTL, R_TEX_0_ENABLE | R_TEX_BLEND_0_ENABLE);
    R2E_Combiner(&cs, 0,
                 (R_TXC_ARG_R0_COLOR << R_TXC_ARG_C_SHIFT) | R_TXC_OP_MADD,
                 R_TXC_CLAMP_0_1 | R_TXC_OUTPUT_REG_R0,
                 (R_TXA_ARG_R0_ALPHA << R_TXC_ARG_C_SHIFT) | R_TXC_OP_MADD,
                 R_TXC_CLAMP_0_1 | R_TXC_OUTPUT_REG_R0);
    R2E_Reg(&cs, R_PP_CNTL_X, 0);
    t.filter = R_CLAMP_S_CLAMP_LAST | R_CLAMP_T_CLAMP_LAST;
    t.format = R_TXFORMAT_NON_POWER2 | R_TXFORMAT_RGB565;
    t.format_x = 0;
    t.size = 255 | (255UL << 16);
    t.pitch = 256 * 2 - 32;
    t.multi = 0;
    t.offset = TEX_GPU;
    R2E_Texture(&cs, 0, &t);
    /* emit_cb_setup: 640 x 480 RGB565 */
    R2E_Reg(&cs, R_RE_AUX_SCISSOR_CNTL, 0);
    re_cntl = cs.ptr + 1;
    R2E_Reg(&cs, R_RE_CNTL, 0);
    R2E_Scissor(&cs, 0, 0, 639, 479);
    R2E_Reg(&cs, R_RB3D_PLANEMASK, 0xffffffffUL);
    R2E_Reg(&cs, R_RB3D_BLENDCNTL, (R_BLEND_GL_ONE << R_SRC_BLEND_SHIFT)
                                 | (R_BLEND_GL_ZERO << R_DST_BLEND_SHIFT));
    R2E_Reg(&cs, R_RB3D_CNTL, R_COLOR_FORMAT_RGB565);
    R2E_ColorTarget(&cs, COLOR_GPU, 640, 0);
    /* emit_draw_packet: a RECT_LIST of three window-space vertices */
    for (i = 0; i < 12; i++)
        verts[i] = R2Cs_FloatBits((float) (i * 16));
    draw = cs.ptr;
    CHECK_INT(R2E_Immd(&cs, R_VF_PRIM_RECT_LIST, 4, 3, verts), R2_OK);
    CHECK_HEX(draw[0], 0xc00c3500UL);
    CHECK_HEX(draw[1], 0x00030038UL);   /* RADEON_CP_VC_CNTL_PRIM_WALK_RING | RECT_LIST | 3 << 16 */
    /* Mesa's RE_CNTL 0: whether the box then clips is not known, so the
     * checker wants SCISSOR_ENABLE, as RadeonGL's present sends it (audit
     * 2026-11-03) */
    R2Chk_Reset(&st);
    CHECK_INT(CheckBuf(buf, (ULONG) (cs.ptr - buf), 0, 0, &st, &err), R2CE_VALUE);
    CHECK_HEX(err.what, R_RE_CNTL);
    *re_cntl = R_SCISSOR_ENABLE;
    R2Chk_Reset(&st);
    e = CheckBuf(buf, (ULONG) (cs.ptr - buf), 0, 0, &st, &err);
    CHECK_INT(e, R2CE_OK);
    if (e != R2CE_OK)
        printf("  blit: %s at %lu what 0x%lx value 0x%lx\n", R2Chk_ErrorName(e),
               (unsigned long) err.at, (unsigned long) err.what, (unsigned long) err.value);
}

static void test_nop(void)
{
    ULONG buf[0x4010];
    struct R2Cs cs;
    struct R2ChkState st;
    struct R2ChkError err;

    R2Cs_InitBuffer(&cs, buf, 0x4010, 0);
    CHECK_INT(R2E_Nop(&cs, 1, 1), R2_OK);
    CHECK_HEX(buf[0], R2_PKT2);
    R2Cs_InitBuffer(&cs, buf, 0x4010, 0);
    buf[1] = 0x12345678UL;
    R2E_Nop(&cs, 5, 1);
    CHECK_HEX(buf[0], R2_PKT3(R2_OP_NOP, 3));
    CHECK_HEX(buf[1], 0x12345678UL);    /* the payload is never written */
    CHECK_INT(cs.ptr - buf, 5);
    R2Cs_InitBuffer(&cs, buf, 0x4010, 0);
    R2E_Nop(&cs, 5, 0);
    CHECK_HEX(buf[4], R2_PKT2);
    /* longer than one NOP can carry, with a remainder of one dword folded in */
    R2Cs_InitBuffer(&cs, buf, 0x4010, 0);
    CHECK_INT(R2E_Nop(&cs, 0x4002, 1), R2_OK);
    CHECK_HEX(buf[0], R2_PKT3(R2_OP_NOP, 0x3ffe));
    CHECK_HEX(buf[0x4000], R2_PKT3(R2_OP_NOP, 0));
    R2Chk_Reset(&st);
    CHECK_INT(CheckBuf(buf, 0x4002, 0, 0, &st, &err), R2CE_OK);
    CHECK_INT(st.dw_nop, 0x4002);
}

static void test_immd(void)
{
    static ULONG big[0x4100];
    ULONG buf[64];
    ULONG ref[14];
    struct R2Cs cs;
    ULONG *v;
    ULONG i;

    R2Cs_InitBuffer(&cs, buf, 64, 0);
    v = R2E_ImmdOpen(&cs, 4, 3);
    CHECK(v == buf + 2);
    CHECK_INT(R2E_ImmdClose(&cs, v, TRI_CNTL), R2_OK);
    CHECK(cs.ptr == buf);                       /* no vertex, no packet */
    v = R2E_ImmdOpen(&cs, 4, 3);
    CHECK(R2E_ImmdOpen(&cs, 4, 3) == NULL);
    CHECK_INT(cs.error, R2_ESTATE);
    R2Cs_InitBuffer(&cs, buf, 64, 0);
    CHECK(R2E_ImmdOpen(&cs, 4, 100) == NULL);   /* 402 dwords in a 64-dword buffer */
    CHECK_INT(cs.error, R2_EFULL);
    R2Cs_InitBuffer(&cs, buf, 64, 0);
    CHECK(R2E_ImmdOpen(&cs, 4, R2E_IMMD_MAX_VERTS(4) + 1) == NULL);
    CHECK_INT(cs.error, R2_EARG);
    R2Cs_InitBuffer(&cs, buf, 64, 0);
    v = R2E_ImmdOpen(&cs, 4, 3);
    CHECK_INT(R2E_ImmdClose(&cs, v + 5, TRI_CNTL), R2_EARG);    /* not whole vertices */
    /* the largest packet still opens; 3 dwords x 0x1555 = 0x3fff */
    R2Cs_InitBuffer(&cs, big, sizeof(big) / 4, 0);
    CHECK(R2E_ImmdOpen(&cs, 3, R2E_IMMD_MAX_VERTS(3)) != NULL);
    R2Cs_InitBuffer(&cs, big, sizeof(big) / 4, 0);
    CHECK(R2E_ImmdOpen(&cs, 3, R2E_IMMD_MAX_VERTS(3) + 1) == NULL);
    CHECK_INT(cs.error, R2_EARG);

    /* R2E_ImmdCloseN: the count instead of the end pointer, the same packet */
    R2Cs_InitBuffer(&cs, buf, 64, 1);
    v = R2E_ImmdOpen(&cs, 4, 3);
    for (i = 0; i < 12; i++)
        v[i] = R2_OUT(&cs, i * 0x01010101UL);
    CHECK_INT(R2E_ImmdClose(&cs, v + 12, TRI_CNTL), R2_OK);
    for (i = 0; i < 14; i++)
        ref[i] = buf[i];
    R2Cs_InitBuffer(&cs, buf, 64, 1);
    v = R2E_ImmdOpen(&cs, 4, 3);
    for (i = 0; i < 12; i++)
        v[i] = R2_OUT(&cs, i * 0x01010101UL);
    CHECK_INT(R2E_ImmdCloseN(&cs, 3, TRI_CNTL), R2_OK);
    CHECK(cs.ptr == buf + 14);
    for (i = 0; i < 14; i++)
        CHECK_HEX(buf[i], ref[i]);
    v = R2E_ImmdOpen(&cs, 4, 3);
    CHECK_INT(R2E_ImmdCloseN(&cs, 0, TRI_CNTL), R2_OK);
    CHECK(cs.ptr == buf + 14);                  /* no vertex, no packet */
    CHECK_INT(R2E_ImmdCloseN(&cs, 1, TRI_CNTL), R2_ESTATE);    /* none open */
    R2Cs_InitBuffer(&cs, buf, 64, 0);
    v = R2E_ImmdOpen(&cs, 4, 3);
    CHECK_INT(R2E_ImmdCloseN(&cs, 20, TRI_CNTL), R2_EARG);     /* past the room */
}

static void test_arrays(void)
{
    ULONG buf[256];
    struct R2Cs cs;
    struct R2Aos aos[3];
    struct R2ChkState st;
    struct R2ChkError err;
    ULONG start;
    ULONG i;
    LONG e;

    R2Cs_InitBuffer(&cs, buf, 256, 0);
    aos[0].comps = 3; aos[0].stride = 3; aos[0].gpu = VTX_GPU;
    aos[1].comps = 1; aos[1].stride = 1; aos[1].gpu = VTX_GPU + 0x10000;
    aos[2].comps = 2; aos[2].stride = 2; aos[2].gpu = VTX_GPU + 0x20000;
    /* Mesa r200EmitAOS: sz = 1 + (nr >> 1) * 3 + (nr & 1) * 2 */
    R2E_LoadVbpntr(&cs, 1, aos);
    CHECK_HEX(buf[0], R2_PKT3(R2_OP_3D_LOAD_VBPNTR, 2));
    CHECK_HEX(buf[1], 1);
    CHECK_HEX(buf[2], 3 | (3 << 8));
    CHECK_HEX(buf[3], VTX_GPU);
    start = (ULONG) (cs.ptr - buf);
    R2E_LoadVbpntr(&cs, 3, aos);
    CHECK_HEX(buf[start], R2_PKT3(R2_OP_3D_LOAD_VBPNTR, 5));
    CHECK_HEX(buf[start + 2], 3 | (3 << 8) | (1UL << 16) | (1UL << 24));
    CHECK_HEX(buf[start + 5], 2 | (2 << 8));
    CHECK_HEX(buf[start + 6], VTX_GPU + 0x20000);
    CHECK_INT(cs.ptr - buf, start + 7);

    /* a whole indexed draw: setup, arrays, indices, checked with peek */
    R2Cs_InitBuffer(&cs, buf, 256, 0);
    SetupFrame(&cs);
    R2E_VertexFormat(&cs, FMT0_XYZC, 2,
                     R_VTX_Z0 | R_VTX_W0 | (R_VTX_FP_RGBA << R_VTX_COLOR_0_SHIFT), 2,
                     R_OUTPUT_XYZW | R_OUTPUT_COLOR_0 | R_OUTPUT_TEX_0);
    R2E_LoadVbpntr(&cs, 3, aos);
    for (i = 0; i < 3; i++)
        vram[(IDX_GPU - VTX_GPU) / 4 + i] = (2 * i) | ((2 * i + 1) << 16);
    start = (ULONG) (cs.ptr - buf);
    CHECK_INT(R2E_DrawIndexed(&cs, TRI_CNTL, 6, IDX_GPU, 6), R2_OK);
    CHECK_INT(cs.ptr - buf, start + 8);
    CHECK_HEX(buf[start + 0], R2_PKT0(R_SE_VF_MAX_VTX_INDX, 0));
    CHECK_HEX(buf[start + 4], R2_PKT3(R2_OP_INDX_BUFFER, 2));
    CHECK_HEX(buf[start + 5], 0x80000810UL);
    CHECK_HEX(buf[start + 7], 3);
    R2Chk_Reset(&st);
    e = CheckBuf(buf, (ULONG) (cs.ptr - buf), 0, 1, &st, &err);
    CHECK_INT(e, R2CE_OK);
    if (e != R2CE_OK)
        printf("  indexed: %s at %lu what 0x%lx value 0x%lx\n", R2Chk_ErrorName(e),
               (unsigned long) err.at, (unsigned long) err.what, (unsigned long) err.value);
    CHECK_INT(st.index_unchecked, 0);
    /* index 6 into 6 vertices */
    vram[(IDX_GPU - VTX_GPU) / 4 + 2] = 4 | (6UL << 16);
    R2Chk_Reset(&st);
    CHECK_INT(CheckBuf(buf, (ULONG) (cs.ptr - buf), 0, 1, &st, &err), R2CE_INDEX);
    CHECK_INT(err.what, 5);
    CHECK_INT(err.value, 6);
    /* without peek the draw passes on its declared bounds, and says so */
    R2Chk_Reset(&st);
    CHECK_INT(CheckBuf(buf, (ULONG) (cs.ptr - buf), 0, 0, &st, &err), R2CE_OK);
    CHECK_INT(st.index_unchecked, 1);
    /* a VBUF draw of the same arrays */
    R2Cs_InitBuffer(&cs, buf, 256, 0);
    SetupFrame(&cs);
    R2E_VertexFormat(&cs, FMT0_XYZC, 2,
                     R_VTX_Z0 | R_VTX_W0 | (R_VTX_FP_RGBA << R_VTX_COLOR_0_SHIFT), 2,
                     R_OUTPUT_XYZW | R_OUTPUT_COLOR_0 | R_OUTPUT_TEX_0);
    R2E_LoadVbpntr(&cs, 3, aos);
    R2E_DrawVbuf(&cs, TRI_CNTL, 30);
    R2Chk_Reset(&st);
    CHECK_INT(CheckBuf(buf, (ULONG) (cs.ptr - buf), 0, 0, &st, &err), R2CE_OK);
}

/* --- The checker refuses -------------------------------------------------------- */

static ULONG good[1024];
static ULONG good_n;

/* Run the good set-up, then words[0..n), and give the checker's verdict. */
static LONG Verdict(const ULONG *words, ULONG n, struct R2ChkError *err)
{
    struct R2ChkCfg cfg;
    struct R2ChkState st;
    LONG e;

    Cfg(&cfg, 1);
    R2Chk_Reset(&st);
    e = R2Chk_Run(&cfg, &st, good, good_n, 0, 0, err);
    if (e != R2CE_OK)
        return 100 + e;
    return R2Chk_Run(&cfg, &st, words, n, 0, good_n, err);
}

#define W(...) do { ULONG w_[] = { __VA_ARGS__ }; \
    e = Verdict(w_, sizeof(w_) / sizeof(w_[0]), &err); } while (0)

static void test_rejects(void)
{
    struct R2Cs cs;
    struct R2ChkError err;
    struct R2Aos aos;
    ULONG one = 1;
    LONG e;
    ULONG fl1;
    ULONG fl0;

    R2Cs_InitBuffer(&cs, good, 1024, 0);
    SetupFrame(&cs);
    good_n = (ULONG) (cs.ptr - good);
    fl1 = R2Cs_FloatBits(1.0f);
    fl0 = R2Cs_FloatBits(0.0f);
    (void) one;

    /* registers that are not ours: display, 2D, CP, memory controller,
     * surfaces, host path, an indirect buffer */
    W(R2_PKT0(R_CRTC_OFFSET, 0), 0);                        CHECK_INT(e, R2CE_REG);
    W(R2_PKT0(R_DP_GUI_MASTER_CNTL, 0), 0);                 CHECK_INT(e, R2CE_REG);
    W(R2_PKT0(R_CP_RB_WPTR, 0), 0);                         CHECK_INT(e, R2CE_REG);
    W(R2_PKT0(R_CP_IB_BASE, 1), RING_GPU, 16);              CHECK_INT(e, R2CE_REG);
    W(R2_PKT0(R_MC_FB_LOCATION, 0), 0);                     CHECK_INT(e, R2CE_REG);
    W(R2_PKT0(R_SURFACE_CNTL, 0), 0);                       CHECK_INT(e, R2CE_REG);
    W(R2_PKT0(R_HOST_PATH_CNTL, 0), 0);                     CHECK_INT(e, R2CE_REG);
    W(R2_PKT0(R_RB2D_DSTCACHE_CTLSTAT, 0), 0xf);            CHECK_INT(e, R2CE_REG);
    /* a run that walks off the list: CBLENDCNTL then 0x3224 */
    W(R2_PKT0(R_RB3D_CBLENDCNTL, 1), 0, 0);                 CHECK_INT(e, R2CE_REG);
    CHECK_HEX(err.what, 0x3224UL);
    CHECK_INT(err.at, good_n);
    /* ONE_REG_WR into a control register */
    W(R2_PKT0_ONE(R_PP_CNTL, 1), 0, 0);                     CHECK_INT(e, R2CE_ONEREG);
    /* opcodes we never send: 2D blits, microcode, the old draw packets */
    W(R2_PKT3(0x9b, 0), 0);                                 CHECK_INT(e, R2CE_OPCODE);
    W(R2_PKT3(0x24, 0), 0);                                 CHECK_INT(e, R2CE_OPCODE);
    W(R2_PKT3(0x29, 0), 0);                                 CHECK_INT(e, R2CE_OPCODE);
    /* truncated, type 1 */
    W(R2_PKT0(R_PP_CNTL, 3), 0, 0);                         CHECK_INT(e, R2CE_TRUNC);
    W(0x40000000UL);                                        CHECK_INT(e, R2CE_TYPE);
    /* immediate draws: size, walk, primitive, TCL flag */
    W(R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 4), TRI_CNTL | R_VF_PRIM_WALK_RING | (3UL << 16),
      fl0, fl0, fl0, 0);                                    CHECK_INT(e, R2CE_SIZE);
    W(R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 12), TRI_CNTL | R_VF_PRIM_WALK_LIST | (3UL << 16),
      0,0,0,0, 0,0,0,0, 0,0,0,0);                           CHECK_INT(e, R2CE_WALK);
    W(R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 16), TRI_CNTL | R_VF_PRIM_WALK_RING | (4UL << 16),
      0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0);                  CHECK_INT(e, R2CE_PRIM);
    W(R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 12), (TRI_CNTL & ~R_VF_PRIM_MASK) | 7UL | R_VF_PRIM_WALK_RING | (3UL << 16),
      0,0,0,0, 0,0,0,0, 0,0,0,0);                           CHECK_INT(e, R2CE_PRIM);
    W(R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 12), R_VF_PRIM_TRIANGLES | R_VF_PRIM_WALK_RING | (3UL << 16),
      0,0,0,0, 0,0,0,0, 0,0,0,0);                           CHECK_INT(e, R2CE_VALUE);
    /* arrays: none loaded, too short, not the vertex size */
    W(R2_PKT3(R2_OP_3D_DRAW_VBUF_2, 0), TRI_CNTL | R_VF_PRIM_WALK_LIST | (3UL << 16));
    CHECK_INT(e, R2CE_ARRAYS);
    W(R2_PKT3(R2_OP_3D_LOAD_VBPNTR, 2), 1, 4 | (4 << 8), VTX_GPU + VTX_SIZE - 64,
      R2_PKT3(R2_OP_3D_DRAW_VBUF_2, 0), TRI_CNTL | R_VF_PRIM_WALK_LIST | (6UL << 16));
    CHECK_INT(e, R2CE_ARRAYS);
    W(R2_PKT3(R2_OP_3D_LOAD_VBPNTR, 2), 1, 3 | (3 << 8), VTX_GPU,
      R2_PKT3(R2_OP_3D_DRAW_VBUF_2, 0), TRI_CNTL | R_VF_PRIM_WALK_LIST | (3UL << 16));
    CHECK_INT(e, R2CE_ARRAYS);
    W(R2_PKT3(R2_OP_3D_LOAD_VBPNTR, 2), 1, 4 | (4 << 8), COLOR_GPU);
    CHECK_INT(e, R2CE_ADDR);
    W(R2_PKT3(R2_OP_3D_LOAD_VBPNTR, 3), 1, 4 | (4 << 8), VTX_GPU, 0);
    CHECK_INT(e, R2CE_SIZE);
    /* index buffers: alone, separated from their draw, wrong control word */
    W(R2_PKT3(R2_OP_INDX_BUFFER, 2), R2_INDX_BUFFER_CNTL, IDX_GPU, 2);
    CHECK_INT(e, R2CE_INDX);
    W(R2_PKT3(R2_OP_3D_DRAW_INDX_2, 0), TRI_CNTL | R_VF_PRIM_WALK_IND | (3UL << 16),
      R2_PKT0(R_PP_CNTL, 0), 0);
    CHECK_INT(e, R2CE_INDX);
    W(R2_PKT3(R2_OP_3D_DRAW_INDX_2, 0), TRI_CNTL | R_VF_PRIM_WALK_IND | (3UL << 16), R2_PKT2);
    CHECK_INT(e, R2CE_INDX);
    W(R2_PKT3(R2_OP_3D_DRAW_INDX_2, 0), TRI_CNTL | R_VF_PRIM_WALK_IND | (3UL << 16),
      R2_PKT3(R2_OP_INDX_BUFFER, 2), 0x80000800UL, IDX_GPU, 2);
    CHECK_INT(e, R2CE_INDX);
    W(R2_PKT3(R2_OP_3D_DRAW_INDX_2, 0), TRI_CNTL | R_VF_PRIM_WALK_IND | (3UL << 16),
      R2_PKT3(R2_OP_INDX_BUFFER, 2), R2_INDX_BUFFER_CNTL, IDX_GPU, 1);
    CHECK_INT(e, R2CE_SIZE);
    W(R2_PKT3(R2_OP_3D_DRAW_INDX_2, 0), TRI_CNTL | R_VF_PRIM_WALK_IND | (3UL << 16),
      R2_PKT3(R2_OP_INDX_BUFFER, 2), R2_INDX_BUFFER_CNTL, TEX_GPU, 2);
    CHECK_INT(e, R2CE_ADDR);
    /* targets: outside, misaligned, too small for the scissor */
    W(R2_PKT0(R_RB3D_COLOROFFSET, 0), 0x00f00000UL);        CHECK_INT(e, R2CE_ADDR);
    W(R2_PKT0(R_RB3D_COLOROFFSET, 0), COLOR_GPU + 8);       CHECK_INT(e, R2CE_ALIGN);
    W(R2_PKT0(R_RB3D_DEPTHOFFSET, 0), COLOR_GPU);           CHECK_INT(e, R2CE_ADDR);
    W(R2_PKT0(R_RB3D_COLOROFFSET, 0), COLOR_GPU + 0x20000,
      R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 12), TRI_CNTL | R_VF_PRIM_WALK_RING | (3UL << 16),
      0,0,0,0, 0,0,0,0, 0,0,0,0);                           CHECK_INT(e, R2CE_TARGET);
    W(R2_PKT0(R_RB3D_COLORPITCH, 0), 640 | R_COLOR_TILE_ENABLE,
      R2_PKT0(R_RB3D_COLOROFFSET, 0), COLOR_GPU + 0x10,
      R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 12), TRI_CNTL | R_VF_PRIM_WALK_RING | (3UL << 16),
      0,0,0,0, 0,0,0,0, 0,0,0,0);                           CHECK_INT(e, R2CE_ALIGN);
    W(R2_PKT0(R_RB3D_CNTL, 0), R_COLOR_FORMAT_ARGB8888 | R_DEPTHXY_OFFSET_ENABLE);
    CHECK_INT(e, R2CE_VALUE);
    W(R2_PKT0(R_RB3D_CNTL, 0), 8UL << R_COLOR_FORMAT_SHIFT);  CHECK_INT(e, R2CE_FORMAT);
    /* textures: enabled without an address, too big for texture memory,
     * an address in colour memory */
    W(R2_PKT0(R_PP_CNTL, 0), R_TEX_0_ENABLE | R_TEX_BLEND_0_ENABLE,
      R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 12), TRI_CNTL | R_VF_PRIM_WALK_RING | (3UL << 16),
      0,0,0,0, 0,0,0,0, 0,0,0,0);                           CHECK_INT(e, R2CE_TEXTURE);
    W(R2_PKT0(R_PP_TXFORMAT_0, 0), R_TXFORMAT_ARGB8888 | (8UL << 8) | (8UL << 12),
      R2_PKT0(R_PP_TXOFFSET_0, 0), TEX_GPU + TEX_SIZE - 0x40000,
      R2_PKT0(R_PP_CNTL, 0), R_TEX_0_ENABLE | R_TEX_BLEND_0_ENABLE,
      R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 12), TRI_CNTL | R_VF_PRIM_WALK_RING | (3UL << 16),
      0,0,0,0, 0,0,0,0, 0,0,0,0);                           CHECK_INT(e, R2CE_OK);
    W(R2_PKT0(R_PP_TXFILTER_0, 0), 1UL << R_MAX_MIP_LEVEL_SHIFT,
      R2_PKT0(R_PP_TXFORMAT_0, 0), R_TXFORMAT_ARGB8888 | (8UL << 8) | (8UL << 12),
      R2_PKT0(R_PP_TXOFFSET_0, 0), TEX_GPU + TEX_SIZE - 0x40000,
      R2_PKT0(R_PP_CNTL, 0), R_TEX_0_ENABLE | R_TEX_BLEND_0_ENABLE,
      R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 12), TRI_CNTL | R_VF_PRIM_WALK_RING | (3UL << 16),
      0,0,0,0, 0,0,0,0, 0,0,0,0);                           CHECK_INT(e, R2CE_TEXTURE);
    W(R2_PKT0(R_PP_TXOFFSET_0 + R_PP_TXOFFSET_STRIDE, 0), COLOR_GPU);
    CHECK_INT(e, R2CE_ADDR);
    /* TCL memory: past the end, an odd count, a stride we do not use */
    W(R2_PKT0(R_SE_TCL_VECTOR_INDX_REG, 0), 0x1bfUL | (1UL << 16),
      R2_PKT0_ONE(R_SE_TCL_VECTOR_DATA_REG, 7), fl1,fl1,fl1,fl1, fl1,fl1,fl1,fl1);
    CHECK_INT(e, R2CE_TCLMEM);
    W(R2_PKT0(R_SE_TCL_VECTOR_INDX_REG, 0), 0x88UL | (1UL << 16),
      R2_PKT0_ONE(R_SE_TCL_VECTOR_DATA_REG, 2), fl1, fl1, fl1);
    CHECK_INT(e, R2CE_TCLMEM);
    W(R2_PKT0(R_SE_TCL_VECTOR_INDX_REG, 0), 0x88UL | (2UL << 16));
    CHECK_INT(e, R2CE_VALUE);
    /* scratch registers: only the fence's */
    W(R2_PKT0(R_SCRATCH_REG0, 0), 1);                       CHECK_INT(e, R2CE_FENCE);
    W(R2_PKT0(FENCE_REG, 0), 1);                            CHECK_INT(e, R2CE_OK);
    /* a draw before any vertex format: a fresh state */
    {
        struct R2ChkCfg cfg;
        struct R2ChkState st;
        static const ULONG w[] = { R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 12),
                                   TRI_CNTL | R_VF_PRIM_WALK_RING | (3UL << 16),
                                   0,0,0,0, 0,0,0,0, 0,0,0,0 };
        Cfg(&cfg, 0);
        R2Chk_Reset(&st);
        CHECK_INT(R2Chk_Run(&cfg, &st, w, 14, 0, 0, &err), R2CE_FORMAT);
    }
    (void) aos;
}

/* --- Compressed textures ---------------------------------------------------------- */

/* The bytes of a chain of blocks counted block by block, not by the
 * checker's formula: a row of blocks is stored in whole 32-byte pieces. */
static ULONG BlockChain(ULONG lw, ULONG lh, ULONG levels, ULONG block)
{
    ULONG l;
    ULONG x;
    ULONG y;
    ULONG row;
    ULONG n;

    n = 0;
    for (l = 0; l < levels; l++)
        for (y = 0; y == 0 || y < ((1UL << lh) >> l); y += 4)
        {
            row = 0;
            for (x = 0; x == 0 || x < ((1UL << lw) >> l); x += 4)
                row += block;
            while (row % 32 != 0)
                row++;
            n += row;
        }
    return n;
}

/* One draw with a texture of this format, its last byte at the end of the
 * texture memory or past it, as gpu says. */
static LONG TexVerdict(ULONG format, ULONG lw, ULONG lh, ULONG levels, ULONG gpu, struct R2ChkError *err)
{
    LONG e;

    e = 0;
    {
        ULONG w[] = { R2_PKT0(R_PP_TXFILTER_0, 0), (levels - 1) << R_MAX_MIP_LEVEL_SHIFT,
                      R2_PKT0(R_PP_TXFORMAT_0, 0), format | (lw << R_TXFORMAT_WIDTH_SHIFT)
                                                          | (lh << R_TXFORMAT_HEIGHT_SHIFT),
                      R2_PKT0(R_PP_TXOFFSET_0, 0), gpu,
                      R2_PKT0(R_PP_CNTL, 0), R_TEX_0_ENABLE | R_TEX_BLEND_0_ENABLE,
                      R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 12), TRI_CNTL | R_VF_PRIM_WALK_RING | (3UL << 16),
                      0,0,0,0, 0,0,0,0, 0,0,0,0 };
        e = Verdict(w, sizeof(w) / sizeof(w[0]), err);
    }
    return e;
}

static void test_blocks(void)
{
    static const ULONG fmt[3] = { 12, 14, 15 };         /* DXT1, DXT2/3, DXT4/5 */
    static const ULONG block[3] = { 8, 16, 16 };
    struct R2ChkError err;
    ULONG f;
    ULONG lw;
    ULONG lh;
    ULONG levels;
    ULONG bytes;
    ULONG end;
    ULONG n;
    ULONG fits;
    ULONG over;
    LONG e;

    end = TEX_GPU + TEX_SIZE;
    n = fits = over = 0;
    for (f = 0; f < 3; f++)
        for (lw = 0; lw <= 10; lw++)
            for (lh = 0; lh <= 10; lh++)
                for (levels = 1; levels <= (lw > lh ? lw : lh) + 1; levels++)
                {
                    bytes = BlockChain(lw, lh, levels, block[f]);
                    n++;
                    /* exactly to the end of the texture memory, then 32 past it */
                    fits += TexVerdict(fmt[f] | R_TXFORMAT_ALPHA_IN_MAP, lw, lh, levels,
                                       end - bytes, &err) == R2CE_OK;
                    e = TexVerdict(fmt[f], lw, lh, levels, end - bytes + 32, &err);
                    /* (a chain of 32: that is no address of the memory's at all) */
                    over += bytes == 32 ? e == R2CE_ADDR : (e == R2CE_TEXTURE && err.value == bytes);
                }
    CHECK_INT(fits, n);
    CHECK_INT(over, n);
    /* 256 x 256 of 8-byte blocks: 32 KB, an eighth of its ARGB8888 */
    CHECK_INT(BlockChain(8, 8, 1, 8), 32768);
    CHECK_INT(TexVerdict(12, 8, 8, 1, end - 32768, &err), R2CE_OK);
    CHECK_INT(TexVerdict(R_TXFORMAT_ARGB8888, 8, 8, 1, end - 32768, &err), R2CE_TEXTURE);
    /* no blocks in a rectangle; formats nobody sends (YUV 10, 11, 13, a bump map) */
    CHECK_INT(TexVerdict(12 | R_TXFORMAT_NON_POWER2, 6, 6, 1, TEX_GPU, &err), R2CE_FORMAT);
    CHECK_INT(TexVerdict(15 | R_TXFORMAT_NON_POWER2, 6, 6, 1, TEX_GPU, &err), R2CE_FORMAT);
    CHECK_INT(TexVerdict(10, 6, 6, 1, TEX_GPU, &err), R2CE_FORMAT);
    CHECK_INT(TexVerdict(11, 6, 6, 1, TEX_GPU, &err), R2CE_FORMAT);
    CHECK_INT(TexVerdict(13, 6, 6, 1, TEX_GPU, &err), R2CE_FORMAT);
    CHECK_INT(TexVerdict(16, 6, 6, 1, TEX_GPU, &err), R2CE_FORMAT);
}

/* glPolygonStipple as core31.c sends it: the address, then 32 rows; and
 * nothing of what lies around the two registers */
static void test_stipple(void)
{
    struct R2ChkError err;
    ULONG w[66];
    ULONG i;
    LONG e;

    w[0] = R2_PKT0(0x1cc8UL, 0);
    w[1] = 0;
    for (i = 0; i < 32; i++)
    {
        w[2 + 2 * i] = R2_PKT0(0x1cccUL, 0);
        w[3 + 2 * i] = 0xaaaaaaaaUL;
    }
    CHECK_INT(Verdict(w, 66, &err), R2CE_OK);
    W(R2_PKT0(0x1cc4UL, 0), 0);                             CHECK_INT(e, R2CE_REG);
    W(R2_PKT0(0x1cd0UL, 0), 0);                             CHECK_INT(e, R2CE_REG);
    W(R2_PKT0(0x1cc8UL, 2), 0, 0, 0);                       CHECK_INT(e, R2CE_REG);
    CHECK_HEX(err.what, 0x1cd0UL);
    W(R2_PKT0_ONE(0x1cccUL, 1), 0, 0);                      CHECK_INT(e, R2CE_ONEREG);
}

/* --- The ring against a simulated CP -------------------------------------------- */

#define RING_DW 4096

static ULONG ring_mem[RING_DW];
static ULONG ring_shadow[RING_DW];

struct RingRun
{
    struct SimCp sim;
    struct R2Ring ring;
    ULONG emitted;          /* dwords handed to the emitter (excluding filler) */
};

static void RingSetup(struct RingRun *rr, ULONG swap, ULONG rate, ULONG flags, ULONG kick)
{
    struct R2ChkCfg cfg;

    Cfg(&cfg, 1);
    SimCp_Init(&rr->sim, ring_mem, ring_shadow, RING_DW, swap, FENCE_REG, 0x7ffffff0UL, rate, &cfg);
    CHECK_INT(R2Ring_Init(&rr->ring, ring_mem, RING_GPU, RING_DW, &rr->sim.hw, swap,
                          FENCE_REG, 100000), R2_OK);
    rr->ring.flags = flags;
    rr->ring.kick = kick;
    rr->emitted = 0;
}

/* A random immediate primitive of 1..300 triangles' worth of vertices. */
static LONG RandomPrim(struct R2Cs *cs)
{
    ULONG n;
    ULONG *v;
    ULONG i;

    n = 3 * (1 + Rand() % 100);
    v = R2E_ImmdOpen(cs, 4, n);
    if (v == NULL)
        return cs->error;
    for (i = 0; i < n; i++)
    {
        v[i * 4 + 0] = R2_OUT(cs, R2Cs_FloatBits((float) (i % 7) * 0.1f));
        v[i * 4 + 1] = R2_OUT(cs, R2Cs_FloatBits((float) (i % 5) * 0.1f));
        v[i * 4 + 2] = R2_OUT(cs, R2Cs_FloatBits(0.5f));
        v[i * 4 + 3] = R2_OUT(cs, 0xffffffffUL);
    }
    return R2E_ImmdClose(cs, v + 4 * n, TRI_CNTL);
}

static void test_ring_basic(void)
{
    struct RingRun rr;
    ULONG seq;

    RingSetup(&rr, 1, 1000000, 0, 0);
    CHECK_INT(SetupFrame(&rr.ring.cs), R2_OK);
    CHECK_INT(Triangle(&rr.ring.cs, 0.25f), R2_OK);
    CHECK_INT(R2Ring_Fence(&rr.ring, &seq), R2_OK);
    CHECK(!R2Ring_FenceDone(&rr.ring, seq));
    CHECK_INT(R2Ring_Commit(&rr.ring), R2_OK);
    CHECK_INT(rr.ring.committed & 15, 0);
    CHECK_INT(R2Ring_WaitFence(&rr.ring, seq), R2_OK);
    CHECK(R2Ring_FenceDone(&rr.ring, seq));
    CHECK_INT(rr.sim.fence_val, seq);
    CHECK_INT(rr.sim.rptr, rr.ring.committed);
    CHECK(SimCp_Clean(&rr.sim));
    CHECK_INT(rr.sim.st.draws, 1);
    /* the fence baseline was the register's old value, wrapping past 2^31 */
    CHECK_HEX(seq, 0x7ffffff1UL);
    /* a commit with nothing new writes nothing */
    CHECK_INT(R2Ring_Commit(&rr.ring), R2_OK);
    CHECK_INT(rr.sim.wptr_writes, 1);
}

static void RingStress(ULONG swap, ULONG rate, ULONG flags, ULONG kick, const char *name)
{
    struct RingRun rr;
    ULONG frame;
    ULONG p;
    ULONG seq;
    ULONG last;
    LONG e;
    int clean;

    RingSetup(&rr, swap, rate, flags, kick);
    e = R2_OK;
    last = 0;
    for (frame = 0; frame < 120 && e == R2_OK; frame++)
    {
        e = SetupFrame(&rr.ring.cs);
        for (p = 0; p < 6 && e == R2_OK; p++)
            e = RandomPrim(&rr.ring.cs);
        if (e == R2_OK)
            e = R2Ring_Fence(&rr.ring, &seq);
        if (e == R2_OK && frame % 4 == 3)
            e = R2Ring_WaitFence(&rr.ring, seq);       /* a frame-paced client */
        last = seq;
    }
    CHECK_INT(e, R2_OK);
    if (e != R2_OK)
        printf("  %s: error %ld in frame %lu: w %lu committed %lu rptr %lu, sim rptr %lu wptr %lu,"
               " fence %lx seq %lx\n", name, (long) e, (unsigned long) frame,
               (unsigned long) (rr.ring.cs.ptr - rr.ring.base), (unsigned long) rr.ring.committed,
               (unsigned long) rr.ring.rptr, (unsigned long) rr.sim.rptr, (unsigned long) rr.sim.wptr,
               (unsigned long) rr.sim.fence_val, (unsigned long) seq);
    CHECK_INT(R2Ring_WaitFence(&rr.ring, last), R2_OK);
    SimCp_Drain(&rr.sim);
    clean = SimCp_Clean(&rr.sim);
    CHECK(clean);
    CHECK_INT(rr.sim.rptr, rr.ring.committed);
    CHECK_INT(rr.sim.fence_val, last);
    CHECK_INT(rr.sim.st.draws, 120 * 6);
    CHECK(rr.ring.stats.wraps > 0);
    if (flags & R2RING_TYPE2_FILL)
        CHECK_INT(rr.sim.st.dw_nop, rr.ring.stats.fill_dw + rr.ring.stats.pad_dw);
    if (kick != 0)
        CHECK(rr.ring.stats.commits > rr.sim.consumed / (kick + RING_DW / 2));
    printf("  %s: %lu dwords through a %u-dword ring, %lu commits, %lu wraps (%lu filler), "
           "%lu pad, %lu RPTR reads, %lu stalls\n", name,
           (unsigned long) rr.sim.consumed, RING_DW, (unsigned long) rr.ring.stats.commits,
           (unsigned long) rr.ring.stats.wraps, (unsigned long) rr.ring.stats.fill_dw,
           (unsigned long) rr.ring.stats.pad_dw, (unsigned long) rr.ring.stats.rptr_reads,
           (unsigned long) rr.ring.stats.stalls);
}

/* Regression (2026-11-02): 2900 dwords pending, a request for 1190. It
 * fits before the ring end (1196) only until the commit that makes room
 * pads the writer to 2912 -- then it must wrap. The first writer kept
 * waiting for room the end could not give and timed out. */
static void test_ring_pad_moves_writer(void)
{
    struct RingRun rr;
    ULONG *p;

    RingSetup(&rr, 1, 1000000, 0, 0);
    CHECK_INT(R2E_Nop(&rr.ring.cs, 1450, 1), R2_OK);
    CHECK_INT(R2E_Nop(&rr.ring.cs, 1450, 1), R2_OK);
    p = R2Cs_Room(&rr.ring.cs, 1190);
    CHECK(p == rr.ring.base);               /* wrapped, after the padding */
    CHECK_INT(rr.ring.stats.pad_dw, 12);
    CHECK_INT(rr.ring.stats.wraps, 1);
    CHECK_INT(rr.ring.stats.fill_dw, 4096 - 2912);
    CHECK_INT(R2E_Nop(&rr.ring.cs, 1190, 1), R2_OK);
    CHECK_INT(R2Ring_Idle(&rr.ring), R2_OK);
    CHECK(SimCp_Clean(&rr.sim));
}

static void test_ring_hang(void)
{
    struct RingRun rr;
    ULONG i;
    LONG e;
    ULONG seq;

    /* a GPU that never reads: the writer must give up, not spin */
    RingSetup(&rr, 0, 0, 0, 0);
    e = R2_OK;
    for (i = 0; i < 100 && e == R2_OK; i++)
        e = RandomPrim(&rr.ring.cs);
    CHECK_INT(e, R2_ETIMEOUT);
    CHECK_INT(rr.ring.cs.error, R2_ETIMEOUT);
    CHECK(rr.sim.clock < 400000);           /* gave up after about the timeout */
    CHECK(SimCp_Clean(&rr.sim));

    RingSetup(&rr, 0, 0, 0, 0);
    R2Ring_Fence(&rr.ring, &seq);
    CHECK_INT(R2Ring_WaitFence(&rr.ring, seq), R2_ETIMEOUT);
}

/* Regression (2026-11-28, GLBench 0.2's fog tests on Hamiller): a frame
 * with more GPU work than the timeout is no hang. The waits used to give
 * up timeout_us after they began, and the library reset an engine that
 * was still drawing. A slow CP here -- one packet at every 100th register
 * read, a frame of about ten timeouts -- must be waited out, by the fence
 * wait and by the writer waiting for room, because RPTR keeps moving. */
static void test_ring_slow(void)
{
    struct RingRun rr;
    ULONG i;
    ULONG seq;

    /* the fence wait: 1000 packets, 100000 polls of 10 us */
    RingSetup(&rr, 0, 1, 0, 0);
    rr.sim.every = 100;
    for (i = 0; i < 1000; i++)
        CHECK_INT(R2E_Nop(&rr.ring.cs, 3, 1), R2_OK);
    CHECK_INT(R2Ring_Fence(&rr.ring, &seq), R2_OK);
    CHECK_INT(R2Ring_WaitFence(&rr.ring, seq), R2_OK);
    CHECK(rr.sim.clock > 5 * 100000UL);     /* far past one timeout */
    CHECK(SimCp_Clean(&rr.sim));

    /* the writer: the ring nearly full of small packets, then 2000 dwords
     * at its start -- room only after ~670 packets more */
    RingSetup(&rr, 0, 1, 0, 0);
    rr.sim.every = 100;
    for (i = 0; i < 1300; i++)
        CHECK_INT(R2E_Nop(&rr.ring.cs, 3, 1), R2_OK);
    CHECK_INT(R2E_Nop(&rr.ring.cs, 2000, 1), R2_OK);
    CHECK(rr.sim.clock > 3 * 100000UL);
    CHECK_INT(R2Ring_Idle(&rr.ring), R2_OK);
    CHECK(SimCp_Clean(&rr.sim));
}

/* ... and a CP that stops halfway through such a frame (a hang mid-draw,
 * RPTR standing still from then on) is still given up: within two
 * timeouts of the stop, by the fence wait and by the writer. */
static void test_ring_hang_midway(void)
{
    struct RingRun rr;
    ULONG i;
    ULONG seq;
    LONG e;

    RingSetup(&rr, 0, 1, 0, 0);
    rr.sim.every = 100;
    rr.sim.halt_at = 1500;                  /* after 500 packets: at ~500000 us */
    for (i = 0; i < 1000; i++)
        CHECK_INT(R2E_Nop(&rr.ring.cs, 3, 1), R2_OK);
    CHECK_INT(R2Ring_Fence(&rr.ring, &seq), R2_OK);
    CHECK_INT(R2Ring_WaitFence(&rr.ring, seq), R2_ETIMEOUT);
    CHECK_INT(rr.sim.consumed, 1500);
    CHECK(rr.sim.clock > 450000UL && rr.sim.clock < 500000UL + 2 * 100000UL + 20000UL);
    CHECK(SimCp_Clean(&rr.sim));

    RingSetup(&rr, 0, 1, 0, 0);
    rr.sim.every = 100;
    rr.sim.halt_at = 1500;
    e = R2_OK;
    for (i = 0; i < 3000 && e == R2_OK; i++)
        e = R2E_Nop(&rr.ring.cs, 3, 1);
    CHECK_INT(e, R2_ETIMEOUT);
    CHECK_INT(rr.sim.consumed, 1500);
    CHECK(rr.sim.clock < 500000UL + 2 * 100000UL + 20000UL);
    CHECK(SimCp_Clean(&rr.sim));
}

static void test_ring_errors(void)
{
    struct RingRun rr;
    ULONG *v;

    RingSetup(&rr, 0, 1000, 0, 0);
    v = R2E_ImmdOpen(&rr.ring.cs, 4, 3);
    CHECK(v != NULL);
    CHECK_INT(R2Ring_Commit(&rr.ring), R2_ESTATE);
    CHECK_INT(R2E_ImmdClose(&rr.ring.cs, v, TRI_CNTL), R2_OK);
    CHECK_INT(R2Ring_Commit(&rr.ring), R2_OK);
    RingSetup(&rr, 0, 1000, 0, 0);
    CHECK(R2Cs_Room(&rr.ring.cs, RING_DW / 2 + 1) == NULL);
    CHECK_INT(rr.ring.cs.error, R2_ETOOBIG);
    CHECK_INT(R2Ring_Init(&rr.ring, ring_mem, RING_GPU + 0x800, RING_DW, &rr.sim.hw, 0, FENCE_REG, 1),
              R2_EARG);
    CHECK_INT(R2Ring_Init(&rr.ring, ring_mem, RING_GPU, 3000, &rr.sim.hw, 0, FENCE_REG, 1),
              R2_EARG);
}

/* --- What packets cost on the bus (feeds tools/census.py) ----------------------- */

static ULONG Size(LONG (*fn)(struct R2Cs *))
{
    ULONG buf[256];
    struct R2Cs cs;

    R2Cs_InitBuffer(&cs, buf, 256, 0);
    fn(&cs);
    return (ULONG) (cs.ptr - buf);
}

static LONG OneState(struct R2Cs *cs) { return R2E_Reg(cs, R_PP_CNTL, 0); }
static LONG OneMatrix(struct R2Cs *cs) { return R2E_Matrix(cs, R_VS_MATRIX_2_MVP, identity); }
static LONG OneFence(struct R2Cs *cs) { return R2E_Fence(cs, FENCE_REG, 1); }
static LONG OneTri(struct R2Cs *cs) { return Triangle(cs, 0); }
static LONG OneBind(struct R2Cs *cs)
{
    struct R2Tex t;

    memset(&t, 0, sizeof(t));
    t.offset = TEX_GPU;
    return R2E_Texture(cs, 0, &t);
}
static LONG OneIndexed(struct R2Cs *cs)
{
    struct R2Aos aos[3];

    memset(aos, 0, sizeof(aos));
    R2E_LoadVbpntr(cs, 3, aos);
    return R2E_DrawIndexed(cs, TRI_CNTL, 6, IDX_GPU, 6);
}

static void test_sizes(void)
{
    CHECK_INT(Size(OneState), 2);
    CHECK_INT(Size(OneMatrix), 21);
    CHECK_INT(Size(OneFence), R2E_FENCE_DWORDS);
    CHECK_INT(Size(OneTri), 2 + 3 * 4);
    CHECK_INT(Size(OneBind), 10);
    CHECK_INT(Size(OneIndexed), 7 + 8);
    printf("  bytes on the bus: state call %lu, matrix %lu, texture bind %lu, immediate header %lu,"
           " 3-array indexed draw %lu (+ 2 an index), fence %lu\n",
           (unsigned long) Size(OneState) * 4, (unsigned long) Size(OneMatrix) * 4,
           (unsigned long) Size(OneBind) * 4, 8UL,
           (unsigned long) Size(OneIndexed) * 4, (unsigned long) Size(OneFence) * 4);
}

/* --- CP start and stop (r2cp.c) ----------------------------------------------- */

/* A register file with the microcode RAM behind CP_ME_RAM_*, an engine that
 * is idle or stuck busy, a microsecond clock that advances per call, and a
 * log of every write. */
#define CPLOG 2048
static struct
{
    ULONG reg[0x10000 / 4];
    ULONG me[R2CP_UCODE_DWORDS];
    ULONG me_addr;
    ULONG me_raddr;
    ULONG busy;
    ULONG clock;
    ULONG log_reg[CPLOG], log_val[CPLOG];
    ULONG nlog;
} cpf;

static ULONG CpfRead(APTR hw, ULONG reg)
{
    (void) hw;
    if (reg == R_RBBM_STATUS)
        return cpf.busy ? (R_RBBM_ACTIVE | 12) : 64;
    if (reg == R_CP_ME_RAM_DATAH)
        return cpf.me[2 * (cpf.me_raddr & 0xff)];
    if (reg == R_CP_ME_RAM_DATAL)
        return cpf.me[2 * (cpf.me_raddr & 0xff) + 1];
    return cpf.reg[reg / 4];
}

static void CpfWrite(APTR hw, ULONG reg, ULONG val)
{
    (void) hw;
    if (cpf.nlog < CPLOG)
    {
        cpf.log_reg[cpf.nlog] = reg;
        cpf.log_val[cpf.nlog] = val;
        cpf.nlog++;
    }
    if (reg == R_CP_ME_RAM_ADDR)
        cpf.me_addr = val;
    else if (reg == R_CP_ME_RAM_RADDR)
        cpf.me_raddr = val;
    else if (reg == R_CP_ME_RAM_DATAH)
        cpf.me[2 * (cpf.me_addr & 0xff)] = val;
    else if (reg == R_CP_ME_RAM_DATAL)
        cpf.me[2 * (cpf.me_addr++ & 0xff) + 1] = val;     /* DATAL steps the address */
    else
        cpf.reg[reg / 4] = val;
}

static ULONG CpfClock(APTR hw)
{
    (void) hw;
    return cpf.clock++;
}

static ULONG CpfReadBack(APTR hw, volatile ULONG *p)
{
    (void) hw;
    return *p;
}

static const struct R2Hw cpf_hw = { CpfRead, CpfWrite, CpfReadBack, CpfClock, NULL };

static void CpfReset(void)
{
    memset(&cpf, 0, sizeof(cpf));
}

static void test_cp(void)
{
    static const ULONG want_start[][2] =
    {
        { R_CP_RB_CNTL,       0x0004090BUL | R_RB_NO_UPDATE },
        { R_CP_RB_BASE,       0x00123000UL },
        { R_CP_RB_CNTL,       0x0004090BUL | R_RB_RPTR_WR_ENA | R_RB_NO_UPDATE },
        { R_CP_RB_RPTR_WR,    0 },
        { R_CP_RB_WPTR,       0 },
        { R_CP_RB_RPTR_ADDR,  0 },
        { R_SCRATCH_UMSK,     0 },
        { R_CP_RB_CNTL,       0x0004090BUL | R_RB_NO_UPDATE },
        { R_CP_RB_WPTR_DELAY, 0 },
        { R_CP_CSQ_MODE,      0x00004D4DUL },
        { R_CP_CSQ_CNTL,      R_CSQ_PRIBM_INDBM }
    };
    struct R2CpSaved sv;
    ULONG reset;
    ULONG i;
    ULONG same;

    /* CP_RB_CNTL: 4096 dwords = 2^(11 + 1), 512-byte blocks, MAX_FETCH 1 */
    CHECK_HEX(R2Cp_RbCntl(4096, 0), 0x0004090BUL);
    CHECK_HEX(R2Cp_RbCntl(4096, R2CP_GPU_SWAP), 0x0004090BUL | R_BUF_SWAP_32BIT);
    CHECK_HEX(R2Cp_RbCntl(1024, 0) & R_RB_BUFSZ_MASK, 9);
    CHECK_HEX(R2Cp_RbCntl(1000, 0), 0);
    CHECK_HEX(R2Cp_RbCntl(512, 0), 0);
    CHECK_HEX(R2Cp_RbCntl(3072, 0), 0);

    /* the microcode lands word for word, high half first */
    CpfReset();
    R2Cp_LoadMicrocode(&cpf_hw, R2Cp_Microcode);
    CHECK_INT(cpf.nlog, 1 + R2CP_UCODE_DWORDS);
    CHECK_HEX(cpf.log_reg[0], R_CP_ME_RAM_ADDR);
    CHECK_HEX(cpf.log_reg[1], R_CP_ME_RAM_DATAH);
    CHECK_HEX(cpf.log_reg[2], R_CP_ME_RAM_DATAL);
    CHECK_HEX(cpf.log_val[1], 0x00000000UL);      /* word 0: (0, 0x21007000) */
    CHECK_HEX(cpf.log_val[2], 0x21007000UL);
    CHECK(memcmp(cpf.me, R2Cp_Microcode, sizeof(cpf.me)) == 0);
    CHECK_INT(R2Cp_CheckMicrocode(&cpf_hw, R2Cp_Microcode), 0);
    cpf.me[2 * 17 + 1] ^= 1;
    cpf.me[2 * 200] ^= 0x100;
    CHECK_INT(R2Cp_CheckMicrocode(&cpf_hw, R2Cp_Microcode), 2);

    /* start: Linux r100_cp_init's writes, in its order */
    CpfReset();
    CHECK_INT(R2Cp_Start(&cpf_hw, 0x00123000UL, 4096, 0), R2_OK);
    CHECK_INT(cpf.nlog, sizeof(want_start) / sizeof(want_start[0]));
    same = 1;
    for (i = 0; i < cpf.nlog && i < sizeof(want_start) / sizeof(want_start[0]); i++)
        if (cpf.log_reg[i] != want_start[i][0] || cpf.log_val[i] != want_start[i][1])
        {
            printf("  start write %lu: reg 0x%04lx = 0x%08lx, want 0x%04lx = 0x%08lx\n",
                   (unsigned long) i, (unsigned long) cpf.log_reg[i],
                   (unsigned long) cpf.log_val[i], (unsigned long) want_start[i][0],
                   (unsigned long) want_start[i][1]);
            same = 0;
        }
    CHECK(same);
    CHECK(cpf.clock >= 10);                      /* the 10 us before the CSQ */
    CpfReset();
    CHECK_INT(R2Cp_Start(&cpf_hw, 0x00123800UL, 4096, 0), R2_EARG);    /* not 4 KB aligned */
    CHECK_INT(R2Cp_Start(&cpf_hw, 0x00123000UL, 3000, 0), R2_EARG);
    CHECK_INT(cpf.nlog, 0);                      /* refused before any write */

    /* save, in use, stop with an idle engine: everything as found */
    CpfReset();
    cpf.reg[R_CP_CSQ_CNTL / 4] = 0x02010080UL;   /* A4000D: mode 0, queue status bits */
    cpf.reg[R_CP_CSQ_MODE / 4] = 0x00004D4DUL;
    cpf.reg[R_CP_RB_BASE / 4] = 0xCDCDCDCCUL;
    cpf.reg[R_CP_RB_CNTL / 4] = 0;
    R2Cp_Save(&cpf_hw, &sv);
    CHECK(!R2Cp_InUse(&sv));
    CHECK_INT(R2Cp_Start(&cpf_hw, 0x00123000UL, 4096, R2CP_GPU_SWAP), R2_OK);
    CHECK_HEX(cpf.reg[R_CP_RB_CNTL / 4], 0x0004090BUL | R_BUF_SWAP_32BIT | R_RB_NO_UPDATE);
    CHECK_INT(R2Cp_Stop(&cpf_hw, &sv, 1000, &reset), R2_OK);
    CHECK_INT(reset, 0);
    CHECK_HEX(cpf.reg[R_CP_CSQ_CNTL / 4], 0);                /* mode 0, no status bits written */
    CHECK_HEX(cpf.reg[R_CP_CSQ_MODE / 4], 0x00004D4DUL);
    CHECK_HEX(cpf.reg[R_CP_RB_BASE / 4], 0xCDCDCDCCUL);
    CHECK_HEX(cpf.reg[R_CP_RB_CNTL / 4], 0);
    CHECK_HEX(cpf.reg[R_RBBM_SOFT_RESET / 4], 0);
    for (i = 0, same = 0; i < cpf.nlog; i++)
        if (cpf.log_reg[i] == R_RBBM_SOFT_RESET)
            same++;
    CHECK_INT(same, 0);                                       /* no reset when idle */
    sv.csq_cntl = R_CSQ_PRIBM_INDBM;
    CHECK(R2Cp_InUse(&sv));

    /* a CP left running by a crashed run: stopped, and stays stopped */
    CpfReset();
    cpf.reg[R_CP_CSQ_CNTL / 4] = R_CSQ_PRIBM_INDBM | 0x00010080UL;
    cpf.reg[R_CP_CSQ_MODE / 4] = 0x00004D4DUL;
    cpf.reg[R_CP_RB_BASE / 4] = 0x00456000UL;
    R2Cp_Save(&cpf_hw, &sv);
    CHECK(R2Cp_InUse(&sv));
    CHECK_INT(R2Cp_Reclaim(&cpf_hw, &sv, 1000, &reset), R2_OK);
    CHECK_INT(reset, 0);
    CHECK(!R2Cp_InUse(&sv));
    CHECK_HEX(cpf.reg[R_CP_CSQ_CNTL / 4], 0);
    CHECK_INT(R2Cp_Start(&cpf_hw, 0x00123000UL, 4096, 0), R2_OK);
    CHECK_INT(R2Cp_Stop(&cpf_hw, &sv, 1000, &reset), R2_OK);
    CHECK_HEX(cpf.reg[R_CP_CSQ_CNTL / 4], 0);                /* stopped at the end too */
    CHECK_HEX(cpf.reg[R_CP_RB_BASE / 4], 0x00456000UL);
    CpfReset();
    cpf.reg[R_CP_CSQ_CNTL / 4] = R_CSQ_PRIBM_INDBM;
    R2Cp_Save(&cpf_hw, &sv);
    cpf.busy = 1;
    CHECK_INT(R2Cp_Reclaim(&cpf_hw, &sv, 500, &reset), R2_ETIMEOUT);
    CHECK_INT(reset, 1);
    CHECK_HEX(cpf.reg[R_CP_CSQ_CNTL / 4], 0);
    cpf.busy = 0;

    /* stop with the engine stuck busy: bounded wait, then the CP alone is reset */
    CpfReset();
    R2Cp_Save(&cpf_hw, &sv);
    cpf.busy = 1;
    CHECK_INT(R2Cp_Stop(&cpf_hw, &sv, 500, &reset), R2_ETIMEOUT);
    CHECK_INT(reset, 1);
    CHECK(cpf.clock > 500 && cpf.clock < 1000);
    for (i = 0, same = 0; i < cpf.nlog; i++)
        if (cpf.log_reg[i] == R_RBBM_SOFT_RESET)
        {
            CHECK(cpf.log_val[i] == R_SOFT_RESET_CP || cpf.log_val[i] == 0);
            same++;
        }
    CHECK_INT(same, 2);                                       /* set, then cleared */
    CHECK_HEX(cpf.reg[R_RBBM_SOFT_RESET / 4], 0);
    CHECK_INT(R2Cp_WaitIdle(&cpf_hw, 300), R2_ETIMEOUT);
    cpf.busy = 0;
    CHECK_INT(R2Cp_WaitIdle(&cpf_hw, 300), R2_OK);
}

/* The streams the audit of 2026-11-03 slipped past the checker: each must
 * now be refused, and the same stream with RadeonGL's own values pass. */
static ULONG hb[8192];

static LONG HardRun(struct R2Cs *cs)
{
    struct R2ChkState st;
    struct R2ChkError err;
    LONG e;

    R2Chk_Reset(&st);
    e = CheckBuf(hb, (ULONG) (cs->ptr - hb), 0, 0, &st, &err);
    if (e == R2CE_OK)
        e = R2Chk_End(&st, &err);
    return e;
}

static void HardState(struct R2Cs *cs);

static void HardSetup(struct R2Cs *cs)
{
    R2Cs_InitBuffer(cs, hb, 8192, 0);
    HardState(cs);
}

/* a frame's state, as RadeonGL sets it */
static void HardState(struct R2Cs *cs)
{
    R2E_TclDefaults(cs);
    R2E_RasterDefaults(cs);
    R2E_ColorTarget(cs, COLOR_GPU, 640, 0);
    R2E_DepthTarget(cs, DEPTH_GPU, 640);
    R2E_Scissor(cs, 0, 0, 639, 479);
    R2E_Reg(cs, R_RB3D_CNTL, R_COLOR_FORMAT_ARGB8888 | R_Z_ENABLE);
    R2E_Reg(cs, R_PP_CNTL, R_TEX_BLEND_0_ENABLE);
    R2E_VertexFormat(cs, FMT0_XYZC, 0, 0, 0, R_OUTPUT_XYZW | R_OUTPUT_COLOR_0);
}

static void HardTri(struct R2Cs *cs)
{
    ULONG v[12];

    memset(v, 0, sizeof(v));
    R2E_Immd(cs, TRI_CNTL, 4, 3, v);
}

static void HardTex(struct R2Cs *cs, ULONG filter, ULONG format, ULONG format_x, ULONG size,
                    ULONG pitch, ULONG offset)
{
    struct R2Tex t;

    memset(&t, 0, sizeof(t));
    t.filter = filter;
    t.format = format;
    t.format_x = format_x;
    t.size = size;
    t.pitch = pitch;
    t.offset = offset;
    R2E_Texture(cs, 0, &t);
    R2E_Reg(cs, R_PP_CNTL, R_TEX_BLEND_0_ENABLE | R_TEX_0_ENABLE);
    HardTri(cs);
}

static void test_checker_hardening(void)
{
    struct R2Cs cs;
    struct R2Aos aos;
    ULONG *p;

    HardSetup(&cs);
    HardTri(&cs);
    CHECK_INT(HardRun(&cs), R2CE_OK);           /* the control */

    /* SE_VF_MAX_VTX_INDX 0x20000000: 4 * (2 * (n - 1) + 2) wrapped to 0 */
    HardSetup(&cs);
    R2E_VertexFormat(&cs, 0, 0, 0, 0, R_OUTPUT_XYZW);
    aos.comps = 2;
    aos.stride = 2;
    aos.gpu = VTX_GPU + VTX_SIZE - 8;
    R2E_LoadVbpntr(&cs, 1, &aos);
    R2E_DrawIndexed(&cs, TRI_CNTL, 3, IDX_GPU, 0x20000000UL);
    CHECK_INT(HardRun(&cs), R2CE_ARRAYS);

    /* NPOT pitches whose (pitch + 32) * h wraps; mip levels on NPOT */
    HardSetup(&cs);
    HardTex(&cs, 0, R_TXFORMAT_ARGB8888 | R_TXFORMAT_NON_POWER2, R_LOD_BIAS_CORRECTION,
            255 | (1UL << 16), 0x80000000UL - 32, TEX_GPU + TEX_SIZE - 32);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);
    HardSetup(&cs);
    HardTex(&cs, 0, R_TXFORMAT_ARGB8888 | R_TXFORMAT_NON_POWER2, 0,
            255 | (255UL << 16), 0x01000000UL - 32, TEX_GPU + TEX_SIZE - 32);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);
    HardSetup(&cs);
    HardTex(&cs, 10UL << 16, R_TXFORMAT_ARGB8888 | R_TXFORMAT_NON_POWER2, 0,
            1023 | (1023UL << 16), 4096 - 32, TEX_GPU);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);
    HardSetup(&cs);
    HardTex(&cs, 0, R_TXFORMAT_ARGB8888 | R_TXFORMAT_NON_POWER2, R_LOD_BIAS_CORRECTION,
            255 | (255UL << 16), 1024 - 32, TEX_GPU);
    CHECK_INT(HardRun(&cs), R2CE_OK);           /* the present's kind */

    /* a 256 x 256 texture as a volume 2048 deep (PP_TXFORMAT_X) */
    HardSetup(&cs);
    HardTex(&cs, 0, R_TXFORMAT_ARGB8888 | (8UL << R_TXFORMAT_WIDTH_SHIFT)
            | (8UL << R_TXFORMAT_HEIGHT_SHIFT), (2UL << 16) | 11, 0, 0,
            TEX_GPU + TEX_SIZE - 256 * 256 * 4);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);
    /* a tiled texture */
    HardSetup(&cs);
    HardTex(&cs, 0, R_TXFORMAT_ARGB8888 | (8UL << R_TXFORMAT_WIDTH_SHIFT)
            | (8UL << R_TXFORMAT_HEIGHT_SHIFT), 0, 0, 0, TEX_GPU | 4);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);

    /* PP_CNTL_X: first-pass units without a first pass's instructions (its
     * rules: test_checker_afs) */
    HardSetup(&cs);
    R2E_Reg(&cs, R_PP_CNTL_X, 0x3f);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);

    /* the scissor: off, and x2 past the pitch */
    HardSetup(&cs);
    R2E_Reg(&cs, R_RE_CNTL, R_PERSPECTIVE_ENABLE);
    HardTri(&cs);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);
    HardSetup(&cs);
    R2E_Scissor(&cs, 0, 0, 2047, 479);
    HardTri(&cs);
    CHECK_INT(HardRun(&cs), R2CE_TARGET);

    /* stencil: only with Z24S8's 8 bits, checked at the draw (2026-12-12,
     * minigl 31's stencil; its buffer may sit in our texture memory) */
    HardSetup(&cs);
    R2E_Reg(&cs, R_RB3D_CNTL, R_COLOR_FORMAT_ARGB8888 | R_STENCIL_ENABLE);
    HardTri(&cs);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);                /* Z16: no stencil bits */
    HardSetup(&cs);
    R2E_Reg(&cs, R_RB3D_CNTL, R_COLOR_FORMAT_ARGB8888 | R_STENCIL_ENABLE);
    R2E_Reg(&cs, R_RB3D_ZSTENCILCNTL, R_DEPTH_FORMAT_24BIT_INT_Z | R_STENCIL_TEST_ALWAYS);
    R2E_DepthTarget(&cs, TEX_GPU, 640);
    HardTri(&cs);
    CHECK_INT(HardRun(&cs), R2CE_OK);                   /* Z24S8 in texture memory */
    HardSetup(&cs);
    R2E_Reg(&cs, R_RB3D_CNTL, R_COLOR_FORMAT_ARGB8888 | R_STENCIL_ENABLE);
    R2E_Reg(&cs, R_RB3D_ZSTENCILCNTL, R_DEPTH_FORMAT_24BIT_INT_Z | R_STENCIL_TEST_ALWAYS);
    R2E_DepthTarget(&cs, TEX_GPU + TEX_SIZE - 0x1000, 640);
    HardTri(&cs);
    CHECK_INT(HardRun(&cs), R2CE_TARGET);               /* past its end */
    /* a tiled depth buffer */
    HardSetup(&cs);
    R2E_Reg(&cs, R_RB3D_DEPTHPITCH, 640 | (1UL << 16));
    CHECK_INT(HardRun(&cs), R2CE_VALUE);

    /* SE_VTX_FMT_1: count code 7, a bit above the six counts */
    HardSetup(&cs);
    R2E_VertexFormat(&cs, FMT0_XYZC, 7, 0, 0, R_OUTPUT_XYZW | R_OUTPUT_COLOR_0);
    CHECK_INT(HardRun(&cs), R2CE_FORMAT);
    HardSetup(&cs);
    R2E_VertexFormat(&cs, FMT0_XYZC, 1UL << 20, 0, 0, R_OUTPUT_XYZW | R_OUTPUT_COLOR_0);
    CHECK_INT(HardRun(&cs), R2CE_FORMAT);
    HardSetup(&cs);
    R2E_VertexFormat(&cs, FMT0_XYZC, 2 | (2UL << 3), 0, 0, R_OUTPUT_XYZW | R_OUTPUT_COLOR_0);
    CHECK_INT(HardRun(&cs), R2CE_OK);           /* two units of s t */

    /* WAIT_UNTIL on the display (CRTC_PFLIP, OV0_FLIP); the fence's own */
    HardSetup(&cs);
    R2E_Reg(&cs, R_WAIT_UNTIL, 1UL | (1UL << 11));
    CHECK_INT(HardRun(&cs), R2CE_VALUE);
    HardSetup(&cs);
    R2E_Reg(&cs, R_WAIT_UNTIL, R_WAIT_2D_IDLECLEAN | R_WAIT_3D_IDLECLEAN);
    CHECK_INT(HardRun(&cs), R2CE_OK);

    /* the present's vertical sync (2026-11-07): R2E_WaitVline passes, for
     * either CRTC; a wait needs a window of its own, of the same CRTC; a
     * window must end and say INV */
    HardSetup(&cs);
    R2E_WaitVline(&cs, 0, 0, 480);
    CHECK_INT(HardRun(&cs), R2CE_OK);
    HardSetup(&cs);
    R2E_WaitVline(&cs, 1, 0, 1080);
    CHECK_INT(HardRun(&cs), R2CE_OK);
    HardSetup(&cs);
    R2E_Reg(&cs, R_WAIT_UNTIL, R_WAIT_CRTC_VLINE);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);        /* no window */
    HardSetup(&cs);
    R2E_WaitVline(&cs, 0, 0, 480);
    R2E_Reg(&cs, R_WAIT_UNTIL, R_WAIT_CRTC_VLINE);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);        /* the window was used up */
    HardSetup(&cs);
    R2E_Reg(&cs, R_CRTC_GUI_TRIG_VLINE, (480UL << R_TRIG_VLINE_END_SHIFT) | R_TRIG_VLINE_INV);
    R2E_Reg(&cs, R_WAIT_UNTIL, R_WAIT_CRTC_VLINE | R_ENG_DISPLAY_CRTC2);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);        /* CRTC's window, CRTC2's wait */
    HardSetup(&cs);
    R2E_Reg(&cs, R_CRTC_GUI_TRIG_VLINE, (480UL << R_TRIG_VLINE_START_SHIFT) | (480UL << R_TRIG_VLINE_END_SHIFT)
                                        | R_TRIG_VLINE_INV);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);        /* a window that never ends */
    HardSetup(&cs);
    R2E_Reg(&cs, R_CRTC_GUI_TRIG_VLINE, 480UL << R_TRIG_VLINE_END_SHIFT);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);        /* not INV: wait INSIDE the screen */
    HardSetup(&cs);
    R2E_Reg(&cs, R_CRTC_GUI_TRIG_VLINE, (480UL << R_TRIG_VLINE_END_SHIFT) | R_TRIG_VLINE_INV);
    R2E_Reg(&cs, R_WAIT_UNTIL, R_WAIT_CRTC_VLINE | R_WAIT_3D_IDLECLEAN);
    CHECK_INT(HardRun(&cs), R2CE_VALUE);        /* the vline wait goes alone */

    /* SE_VF_MIN_VTX_INDX: off the whitelist */
    HardSetup(&cs);
    R2E_Reg(&cs, R_SE_VF_MIN_VTX_INDX, 0x100);
    CHECK_INT(HardRun(&cs), R2CE_REG);

    /* LOAD_VBPNTR's attribute bit 15 */
    HardSetup(&cs);
    R2E_VertexFormat(&cs, 0, 0, 0, 0, R_OUTPUT_XYZW);
    p = cs.ptr;
    p[0] = R2_PKT3(R2_OP_3D_LOAD_VBPNTR, 2);
    p[1] = 1;
    p[2] = 2 | (2UL << 8) | (1UL << 15);
    p[3] = VTX_GPU;
    cs.ptr = p + 4;
    CHECK_INT(HardRun(&cs), R2CE_ARRAYS);

    /* PKT0 header bits 13-14 */
    HardSetup(&cs);
    p = cs.ptr;
    p[0] = R2_PKT0(R_PP_TFACTOR_0, 0) | 0x2000UL;
    p[1] = 0;
    cs.ptr = p + 2;
    CHECK_INT(HardRun(&cs), R2CE_REG);

    /* a DRAW_INDX_2 at the very end: its INDX_BUFFER never comes */
    HardSetup(&cs);
    R2E_VertexFormat(&cs, 0, 0, 0, 0, R_OUTPUT_XYZW);
    aos.gpu = VTX_GPU;
    R2E_LoadVbpntr(&cs, 1, &aos);
    R2E_DrawIndexed(&cs, TRI_CNTL, 3, IDX_GPU, 3);
    cs.ptr -= 4;                                /* without INDX_BUFFER */
    CHECK_INT(HardRun(&cs), R2CE_INDX);
}

/* --- Vertex programs (r200shaders, r2pvs.h) and the second combiner pass ------- */

/* filler for instructions and parameters (the checker does not read
 * them): the whole vector memory */
static ULONG pvs_fill[4 * R_VS_MAX];

#define PVS_VAP     (R_VAP_TCL_ENABLE | (9UL << R_VAP_VF_MAX_VTX_NUM_SHIFT))   /* R2E_TclDefaults' */
#define PVS_CNTL1(start, pos_end, end) (((ULONG) (start) << R2PVS_CNTL_1_PROGRAM_START_SHIFT) | \
    ((ULONG) (pos_end) << R2PVS_CNTL_1_POS_END_SHIFT) | ((ULONG) (end) << R2PVS_CNTL_1_PROGRAM_END_SHIFT))
#define PVS_CNTL2(offset, count) (((ULONG) (offset) << R2PVS_CNTL_2_PARAM_OFFSET_SHIFT) | \
    ((ULONG) (count) << R2PVS_CNTL_2_PARAM_COUNT_SHIFT))

static void PvsVap(struct R2Cs *cs, ULONG prog)
{
    R2E_Reg(cs, R_SE_VAP_CNTL, PVS_VAP | (prog ? R2PVS_VAP_PROG_VTX_SHADER_ENABLE : 0));
}

/* instructions 0..n-1 as Mesa sends them (r200_vertprog.c): bank 0 at
 * R2PVS_PROG0, the rest at R2PVS_PROG1 */
static void PvsInstr(struct R2Cs *cs, ULONG n)
{
    R2E_Vectors(cs, R2PVS_PROG0, 4 * (n > R2PVS_BANK_INST ? R2PVS_BANK_INST : n), pvs_fill);
    if (n > R2PVS_BANK_INST)
        R2E_Vectors(cs, R2PVS_PROG1, 4 * (n - R2PVS_BANK_INST), pvs_fill);
}

static void PvsParams(struct R2Cs *cs, ULONG n)
{
    R2E_Vectors(cs, R2PVS_PARAM0, 4 * (n > R2PVS_BANK_PARAM ? R2PVS_BANK_PARAM : n), pvs_fill);
    if (n > R2PVS_BANK_PARAM)
        R2E_Vectors(cs, R2PVS_PARAM1, 4 * (n - R2PVS_BANK_PARAM), pvs_fill);
}

/* a bind in Mesa's atom order: SE_VAP_CNTL, VAP_PVS_CNTL_1/2, parameters,
 * instructions */
static void PvsBind(struct R2Cs *cs, ULONG ninstr, ULONG pos_end, ULONG nparam)
{
    PvsVap(cs, 1);
    R2E_Reg(cs, R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, pos_end, ninstr - 1));
    R2E_Reg(cs, R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0, nparam));
    if (nparam != 0)
        PvsParams(cs, nparam);
    PvsInstr(cs, ninstr);
}

/* everything the fixed-function core uploads into TCL memory (light.c,
 * fog.c, texgen.c, hwvalid.h): matrices 0x80..0xa3, eight lights,
 * materials, ambient, fog, eye, the scalars */
static void FixedUploads(struct R2Cs *cs)
{
    ULONG k;

    R2E_Matrix(cs, R_VS_MATRIX_0_MV, identity);
    R2E_Matrix(cs, R_VS_MATRIX_1_INV_MV, identity);
    R2E_Matrix(cs, R_VS_MATRIX_2_MVP, identity);
    for (k = 0; k < 6; k++)
        R2E_Matrix(cs, R_VS_MATRIX_3_TEX0 + 4 * k, identity);
    for (k = 0; k < 6; k++)
        R2E_Vectors(cs, 0x28 + k * 8, 8 * 4, pvs_fill);         /* VS_LIGHT_AMBIENT .. */
    R2E_Scalars(cs, 0x00, 0x30 + 8, pvs_fill);
    R2E_Vectors(cs, 0xb0, 32, pvs_fill);                        /* VS_MAT_0 */
    R2E_Scalars(cs, 0x100, 2, pvs_fill);                        /* SS_MAT_0_SHININESS */
    R2E_Vectors(cs, 0x5c, 4, pvs_fill);                         /* VS_GLOBAL_AMBIENT */
    R2E_Vectors(cs, 0x5d, 4, pvs_fill);                         /* VS_FOG_PARAM */
    R2E_Vectors(cs, 0x5e, 4, pvs_fill);                         /* VS_EYE_VECTOR */
}

static LONG PvsRun(struct R2Cs *cs, struct R2ChkError *err)
{
    struct R2ChkState st;
    LONG e;

    R2Chk_Reset(&st);
    e = CheckBuf(hb, (ULONG) (cs->ptr - hb), 0, 0, &st, err);
    if (e == R2CE_OK)
        e = R2Chk_End(&st, err);
    return e;
}

/* One register write after a frame's state */
static LONG PvsReg(ULONG reg, ULONG val)
{
    struct R2Cs cs;

    HardSetup(&cs);
    R2E_Reg(&cs, reg, val);
    return HardRun(&cs);
}

static void test_checker_pvs(void)
{
    struct R2Cs cs;
    struct R2ChkState st;
    struct R2ChkError err;
    ULONG *p;
    ULONG n;
    ULONG i;

    /* --- what passes ---------------------------------------------------- */

    /* every fixed-function upload, then a draw; and in a burst the checker
     * moves 0x1c0 vectors (the scalars 0x200) at most */
    HardSetup(&cs);
    FixedUploads(&cs);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_OK);
    HardSetup(&cs);
    R2E_Vectors(&cs, 0, 4 * R_VS_MAX, pvs_fill);
    R2E_Scalars(&cs, 0, 0x200, pvs_fill);
    CHECK_INT(HardRun(&cs), R2CE_OK);

    /* a small program (4 instructions, the position final at the last, 2
     * parameters), drawn */
    HardSetup(&cs);
    PvsBind(&cs, 4, 3, 2);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_OK);
    /* the largest: 128 instructions and 192 parameters, each in Mesa's two
     * chunks, both banks to their last vector */
    HardSetup(&cs);
    PvsBind(&cs, 128, 127, 192);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_OK);
    /* a program from START 64, the second bank alone */
    HardSetup(&cs);
    PvsVap(&cs, 1);
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(64, 65, 70));
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(96, 96));
    R2E_Vectors(&cs, R2PVS_PROG1, 4 * 7, pvs_fill);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_OK);
    /* VAP_PVS_CNTL_1 and _2 in one run (Linux R200_EMIT_VAP_PVS_CNTL) */
    HardSetup(&cs);
    p = cs.ptr;
    p[0] = R2_PKT0(R2PVS_VAP_PVS_CNTL_1, 1);
    p[1] = PVS_CNTL1(0, 0, 0);
    p[2] = PVS_CNTL2(0, 0);
    cs.ptr = p + 3;
    CHECK_INT(HardRun(&cs), R2CE_OK);

    /* bound in one flush, drawn in the next: the checker keeps the program
     * with its state; a reset state (Drop, Core_Forget) knows none, the
     * core must send it again */
    HardSetup(&cs);
    PvsBind(&cs, 10, 9, 4);
    R2Chk_Reset(&st);
    CHECK_INT(CheckBuf(hb, (ULONG) (cs.ptr - hb), 0, 0, &st, &err), R2CE_OK);
    R2Cs_InitBuffer(&cs, hb, 8192, 0);
    HardTri(&cs);
    CHECK_INT(CheckBuf(hb, (ULONG) (cs.ptr - hb), 0, 0, &st, &err), R2CE_OK);
    CHECK_INT(st.draws, 1);
    R2Chk_Reset(&st);
    R2Cs_InitBuffer(&cs, hb, 8192, 0);
    HardState(&cs);
    PvsVap(&cs, 1);
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 9, 9));
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0, 4));
    HardTri(&cs);
    CHECK_INT(CheckBuf(hb, (ULONG) (cs.ptr - hb), 0, 0, &st, &err), R2CE_PROGRAM);

    /* unbinding: the fixed function draws again at once, its matrices
     * overwrite bank 0; binding again needs the instructions again */
    HardSetup(&cs);
    PvsBind(&cs, 16, 15, 8);
    HardTri(&cs);
    PvsVap(&cs, 0);
    R2E_Matrix(&cs, R_VS_MATRIX_0_MV, identity);
    R2E_Matrix(&cs, R_VS_MATRIX_1_INV_MV, identity);
    R2E_Matrix(&cs, R_VS_MATRIX_2_MVP, identity);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_OK);
    PvsVap(&cs, 1);
    p = cs.ptr;
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_PROGRAM);
    CHECK_HEX(err.what, R2PVS_VAP_PVS_CNTL_1);
    CHECK_INT(err.value, 0);                    /* MV's four vectors went first */
    cs.ptr = p;                                 /* again, without that draw */
    PvsInstr(&cs, 16);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_OK);

    /* --- VAP_PVS_CNTL_1 ---------------------------------------------------- */
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 0, 0)), R2CE_OK);
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 127, 127)), R2CE_OK);      /* POS_END = END */
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(127, 127, 127)), R2CE_OK);
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(5, 4, 4)), R2CE_VALUE);       /* START > END */
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0x200, 4, 4)), R2CE_VALUE);
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 0, 128)), R2CE_VALUE);     /* END past 127 */
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 0, 0x3ff)), R2CE_VALUE);
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 5, 4)), R2CE_VALUE);       /* POS_END > END */
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 0x200, 4)), R2CE_VALUE);
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 3, 3) | (1UL << 30)), R2CE_VALUE);   /* unused bits */
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 3, 3) | (1UL << 31)), R2CE_VALUE);

    /* --- VAP_PVS_CNTL_2 ---------------------------------------------------- */
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0, 0)), R2CE_OK);
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0, 192)), R2CE_OK);
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(96, 96)), R2CE_OK);
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(192, 0)), R2CE_OK);
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0, 193)), R2CE_VALUE);       /* COUNT past 192 */
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(1, 192)), R2CE_VALUE);       /* OFFSET + COUNT */
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(96, 97)), R2CE_VALUE);
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(193, 0)), R2CE_VALUE);
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0xffff, 0xffff)), R2CE_VALUE);
    CHECK_INT(PvsReg(R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0, 0x8000)), R2CE_VALUE);

    /* --- SE_VAP_CNTL: the program only with the TCL ------------------------ */
    CHECK_INT(PvsReg(R_SE_VAP_CNTL, R2PVS_VAP_PROG_VTX_SHADER_ENABLE), R2CE_VALUE);
    CHECK_INT(PvsReg(R_SE_VAP_CNTL, PVS_VAP | R2PVS_VAP_PROG_VTX_SHADER_ENABLE), R2CE_OK);

    /* --- uploads ---------------------------------------------------------- */
    /* not whole vectors */
    HardSetup(&cs);
    R2E_Reg(&cs, R_SE_TCL_VECTOR_INDX_REG, R2PVS_PROG0 | (1UL << R_VEC_INDX_OCTWORD_STRIDE_SHIFT));
    p = cs.ptr;
    p[0] = R2_PKT0_ONE(R_SE_TCL_VECTOR_DATA_REG, 5);
    cs.ptr = p + 1 + 6;
    CHECK_INT(PvsRun(&cs, &err), R2CE_TCLMEM);
    CHECK_INT(err.value, 6);
    /* 65 instructions into the second bank: past 0x1bf */
    HardSetup(&cs);
    R2E_Vectors(&cs, R2PVS_PROG1, 4 * 65, pvs_fill);
    CHECK_INT(PvsRun(&cs, &err), R2CE_TCLMEM);
    CHECK_HEX(err.what, R_SE_TCL_VECTOR_DATA_REG);
    CHECK_HEX(err.value, R_VS_MAX);
    /* 97 parameters into the second parameter bank: 0x160 is no parameter
     * but inside the memory, as every address below 0x1c0 (Mesa's UCP and
     * point-sprite vectors live between the banks) */
    HardSetup(&cs);
    R2E_Vectors(&cs, R2PVS_PARAM1, 4 * 97, pvs_fill);
    CHECK_INT(HardRun(&cs), R2CE_OK);
    /* starting at 0x1c0; at 0x1bf, two vectors */
    HardSetup(&cs);
    R2E_Vectors(&cs, R_VS_MAX, 4, pvs_fill);
    CHECK_INT(HardRun(&cs), R2CE_TCLMEM);
    HardSetup(&cs);
    R2E_Vectors(&cs, R_VS_MAX - 1, 8, pvs_fill);
    CHECK_INT(HardRun(&cs), R2CE_TCLMEM);
    HardSetup(&cs);
    R2E_Vectors(&cs, R_VS_MAX - 1, 4, pvs_fill);
    CHECK_INT(HardRun(&cs), R2CE_OK);
    /* a single data dword in a run, alone or after the index (Linux and
     * Mesa: ONE_REG_WR always) */
    HardSetup(&cs);
    R2E_Reg(&cs, R_SE_TCL_VECTOR_INDX_REG, R2PVS_PROG0 | (1UL << R_VEC_INDX_OCTWORD_STRIDE_SHIFT));
    R2E_Reg(&cs, R_SE_TCL_VECTOR_DATA_REG, 0);
    CHECK_INT(PvsRun(&cs, &err), R2CE_TCLMEM);
    CHECK_HEX(err.value, R2PVS_PROG0);
    HardSetup(&cs);
    p = cs.ptr;
    p[0] = R2_PKT0(R_SE_TCL_VECTOR_INDX_REG, 1);
    p[1] = R2PVS_PROG0 | (1UL << R_VEC_INDX_OCTWORD_STRIDE_SHIFT);
    p[2] = 0;
    cs.ptr = p + 3;
    CHECK_INT(HardRun(&cs), R2CE_TCLMEM);
    /* the index's DWORD_COUNT bits */
    CHECK_INT(PvsReg(R_SE_TCL_VECTOR_INDX_REG, R2PVS_PROG0 | (1UL << R_VEC_INDX_OCTWORD_STRIDE_SHIFT)
                     | (1UL << 28)), R2CE_VALUE);
    CHECK_INT(PvsReg(R_SE_TCL_VECTOR_INDX_REG, R2PVS_PROG0 | (1UL << R_VEC_INDX_OCTWORD_STRIDE_SHIFT)
                     | (8UL << 28)), R2CE_VALUE);
    /* a burst before any index (a fresh state) */
    {
        static ULONG w[5];

        w[0] = R2_PKT0_ONE(R_SE_TCL_VECTOR_DATA_REG, 3);
        R2Chk_Reset(&st);
        CHECK_INT(CheckBuf(w, 5, 0, 0, &st, &err), R2CE_TCLMEM);
        w[0] = R2_PKT0_ONE(R_SE_TCL_SCALAR_DATA_REG, 3);
        R2Chk_Reset(&st);
        CHECK_INT(CheckBuf(w, 5, 0, 0, &st, &err), R2CE_TCLMEM);
    }
    /* scalars: to the end, one past */
    HardSetup(&cs);
    R2E_Scalars(&cs, 0x1ff, 1, pvs_fill);
    CHECK_INT(HardRun(&cs), R2CE_OK);
    HardSetup(&cs);
    R2E_Scalars(&cs, 0x1ff, 2, pvs_fill);
    CHECK_INT(PvsRun(&cs, &err), R2CE_TCLMEM);
    CHECK_HEX(err.value, 0x200);

    /* --- a draw with the program on --------------------------------------- */
    /* no instructions at all */
    HardSetup(&cs);
    PvsVap(&cs, 1);
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 3, 3));
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0, 2));
    n = (ULONG) (cs.ptr - hb);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_PROGRAM);
    CHECK_INT(err.at, n);                       /* at the draw */
    CHECK_HEX(err.what, R2PVS_VAP_PVS_CNTL_1);
    CHECK_INT(err.value, 0);
    /* three of four */
    HardSetup(&cs);
    PvsVap(&cs, 1);
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 3, 3));
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0, 2));
    PvsInstr(&cs, 3);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_PROGRAM);
    CHECK_INT(err.value, 3);
    /* 71 instructions, the second bank never sent */
    HardSetup(&cs);
    PvsVap(&cs, 1);
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 70, 70));
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0, 2));
    PvsInstr(&cs, 64);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_PROGRAM);
    CHECK_INT(err.value, 64);
    /* the right amount, but at the wrong place (128 instructions from
     * PROG0 run into 0x0c0..0x0ff, not into the second bank) */
    HardSetup(&cs);
    PvsVap(&cs, 1);
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 127, 127));
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0, 2));
    R2E_Vectors(&cs, R2PVS_PROG0, 4 * 128, pvs_fill);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_PROGRAM);
    CHECK_INT(err.value, 64);
    /* the instructions sent before SE_VAP_CNTL switched the program on */
    HardSetup(&cs);
    PvsInstr(&cs, 4);
    PvsVap(&cs, 1);
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 3, 3));
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0, 2));
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_PROGRAM);
    /* one control register never written */
    HardSetup(&cs);
    PvsVap(&cs, 1);
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0, 2));
    PvsInstr(&cs, 4);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_PROGRAM);
    CHECK_HEX(err.what, R2PVS_VAP_PVS_CNTL_1);
    HardSetup(&cs);
    PvsVap(&cs, 1);
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 3, 3));
    PvsInstr(&cs, 4);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_PROGRAM);
    CHECK_HEX(err.what, R2PVS_VAP_PVS_CNTL_2);
    /* a vertex format is still needed with a program */
    {
        static ULONG w[64];

        R2Cs_InitBuffer(&cs, w, 64, 0);
        PvsVap(&cs, 1);
        R2E_Reg(&cs, R_PP_CNTL, R_TEX_BLEND_0_ENABLE);
        HardTri(&cs);
        R2Chk_Reset(&st);
        CHECK_INT(CheckBuf(w, (ULONG) (cs.ptr - w), 0, 0, &st, &err), R2CE_FORMAT);
    }

    /* --- the combiner's slots 8-15 (0x2f80..0x2ffc) ------------------------- */
    HardSetup(&cs);
    p = cs.ptr;
    p[0] = R2_PKT0(0x2f80, 31);
    for (i = 0; i < 32; i++)
        p[1 + i] = 0;
    cs.ptr = p + 33;
    HardTri(&cs);
    CHECK_INT(HardRun(&cs), R2CE_OK);
    HardSetup(&cs);
    p = cs.ptr;
    p[0] = R2_PKT0(0x2ff0, 4);                  /* walks on to 0x3000 */
    for (i = 0; i < 5; i++)
        p[1 + i] = 0;
    cs.ptr = p + 6;
    CHECK_INT(PvsRun(&cs, &err), R2CE_REG);
    CHECK_HEX(err.what, 0x3000UL);
    CHECK(R2Chk_RegName(0x2f80) != NULL);
    CHECK(R2Chk_RegName(0x2ffc) != NULL);
    CHECK(R2Chk_RegName(0x3000) == NULL);
    CHECK(R2Chk_RegName(R2PVS_VAP_PVS_CNTL_1) != NULL);
    CHECK(R2Chk_RegName(R2PVS_VAP_PVS_CNTL_2) != NULL);
    CHECK(R2Chk_RegName(0x22cc) == NULL);
    CHECK(R2Chk_RegName(0x22d8) == NULL);
    CHECK(strcmp(R2Chk_ErrorName(R2CE_PROGRAM), "unknown") != 0);
}

/* --- ATI_fragment_shader's registers (r200shaders, r2afs.h) ------------------- */

#define AFS_GL_TEXTURE0 0x84c0UL
#define AFS_SAMPLE      1           /* glSampleMapATI */
#define AFS_PASS        2           /* glPassTexCoordATI */

/* the setup instruction of one REG_n in one pass */
struct AfsSetup
{
    ULONG op;           /* 0, AFS_SAMPLE, AFS_PASS */
    ULONG src;          /* AFS_GL_TEXTURE0 + n or R2AFS_GL_REG_0_ATI + n */
    ULONG swizzle;      /* R2AFS_GL_SWIZZLE_* */
};

/* the textures bound: 256 x 256 ARGB8888, one level, 256 KB apart */
#define AFS_TEX(u)      (TEX_GPU + (ULONG) (u) * 0x40000UL)
#define AFS_FMT         (R_TXFORMAT_ARGB8888 | (8UL << R_TXFORMAT_WIDTH_SHIFT) | (8UL << R_TXFORMAT_HEIGHT_SHIFT))

static void AfsSet(struct AfsSetup *s, ULONG op, ULONG src, ULONG swizzle)
{
    s->op = op;
    s->src = src;
    s->swizzle = swizzle;
}

static int AfsStr(ULONG swizzle)
{
    return swizzle == R2AFS_GL_SWIZZLE_STR_ATI || swizzle == R2AFS_GL_SWIZZLE_STQ_ATI;
}

/* A compiled shader's register image (r2afs.h) as Mesa's r200UpdateFSRouting
 * computes it, line by line (r200_fragshader.c; 2D textures; bound: bit n =
 * a texture on unit n), its slots filled with ninst[pass] instructions and
 * its eight constants. */
static void AfsImage(struct R2AfsImage *im, ULONG passes, ULONG ninst0, ULONG ninst1,
                     struct AfsSetup setup[2][6], ULONG bound)
{
    ULONG reg;
    ULONG n;
    ULONG p;
    ULONG i;
    ULONG multi;
    ULONG coord;

    memset(im, 0, sizeof(*im));
    im->passes = passes;
    im->ninst[0] = ninst0;
    im->ninst[1] = ninst1;
    n = passes < 2 ? ninst0 : ninst1;
    im->pp_cntl = n == 8 ? 0xffUL << (R200_TEX_BLEND_0_ENABLE_SHIFT - 1)
                         : (0xffUL >> (8 - n)) << R200_TEX_BLEND_0_ENABLE_SHIFT;
    if (passes < 2)
    {
        for (reg = 0; reg < 6; reg++)
        {
            if (!setup[0][reg].op)
                continue;
            im->txformat[reg] = (setup[0][reg].src - AFS_GL_TEXTURE0) << R200_TXFORMAT_ST_ROUTE_SHIFT;
            if (setup[0][reg].op == AFS_PASS)
            {
                im->txformat[reg] |= R200_TXFORMAT_LOOKUP_DISABLE;
                im->txformat_x[reg] = AfsStr(setup[0][reg].swizzle) ? R200_TEXCOORD_VOLUME : R200_TEXCOORD_PROJ;
                im->pp_cntl |= R_TEX_0_ENABLE << reg;
            }
            else
                im->txformat_x[reg] = AfsStr(setup[0][reg].swizzle) ? R200_TEXCOORD_NONPROJ : R200_TEXCOORD_PROJ;
            if (bound & (1UL << reg))
                im->pp_cntl |= R_TEX_0_ENABLE << reg;
        }
    }
    else
    {
        im->pp_cntl |= R200_MULTI_PASS_ENABLE;
        im->pp_cntl_x = (0xffUL >> (8 - ninst0)) << R200_PPX_FPS_INST0_ENABLE_SHIFT;
        for (reg = 0; reg < 6; reg++)           /* the first pass */
        {
            multi = 0;
            if (setup[0][reg].op)
            {
                multi = (setup[0][reg].src - AFS_GL_TEXTURE0) << R200_PASS1_ST_ROUTE_SHIFT;
                if (setup[0][reg].op == AFS_PASS)
                {
                    multi |= R200_PASS1_TXFORMAT_LOOKUP_DISABLE;
                    multi |= AfsStr(setup[0][reg].swizzle) ? R200_PASS1_TEXCOORD_VOLUME : R200_PASS1_TEXCOORD_PROJ;
                    im->pp_cntl_x |= R200_PPX_TEX_0_ENABLE << reg;
                }
                else
                    multi |= AfsStr(setup[0][reg].swizzle) ? R200_PASS1_TEXCOORD_NONPROJ : R200_PASS1_TEXCOORD_PROJ;
                if (bound & (1UL << reg))
                    im->pp_cntl_x |= R200_PPX_TEX_0_ENABLE << reg;
            }
            im->txmulti[reg] = multi;
        }
        for (reg = 0; reg < 6; reg++)           /* the second */
        {
            if (!setup[1][reg].op)
                continue;
            coord = setup[1][reg].src;
            if (setup[1][reg].op == AFS_PASS)
            {
                /* Mesa ORs VOLUME in first: VOLUME | PROJ is PROJ */
                im->txformat[reg] = R200_TXFORMAT_LOOKUP_DISABLE;
                im->txformat_x[reg] = R200_TEXCOORD_VOLUME
                                    | (AfsStr(setup[1][reg].swizzle) ? R200_TEXCOORD_VOLUME : R200_TEXCOORD_PROJ);
                im->pp_cntl |= R_TEX_0_ENABLE << reg;
            }
            else
                im->txformat_x[reg] = AfsStr(setup[1][reg].swizzle) ? R200_TEXCOORD_NONPROJ : R200_TEXCOORD_PROJ;
            if (coord >= R2AFS_GL_REG_0_ATI)
            {
                im->txmulti[reg] |= (coord - R2AFS_GL_REG_0_ATI + 2) << R200_PASS2_COORDS_REG_SHIFT;
                im->pp_cntl_x |= 1UL << (R200_PPX_OUTPUT_REG_0_SHIFT + coord - R2AFS_GL_REG_0_ATI);
            }
            else
                im->txformat[reg] |= (coord - AFS_GL_TEXTURE0) << R200_TXFORMAT_ST_ROUTE_SHIFT;
            if (bound & (1UL << reg))
                im->pp_cntl |= R_TEX_0_ENABLE << reg;
        }
    }
    for (p = 0; p < 2; p++)
        for (reg = 0; reg < 6; reg++)
            if (setup[p][reg].op == AFS_SAMPLE && (bound & (1UL << reg)))
                im->samples |= 1UL << reg;
    /* the arithmetic (not the checker's business): REG_0 = REG_0 * REG_1 + 0 */
    for (p = 0; p < passes; p++)
        for (i = 0; i < im->ninst[p]; i++)
        {
            im->blend[p][i][0] = R200_TXC_ARG_A_R0_COLOR | R200_TXC_ARG_B_R1_COLOR | R200_TXC_OP_MADD;
            im->blend[p][i][1] = R200_TXC_CLAMP_0_1 | R200_TXC_OUTPUT_REG_R0;
            im->blend[p][i][2] = R200_TXA_ARG_A_R0_ALPHA | R200_TXA_ARG_B_R1_ALPHA | R200_TXA_OP_MADD;
            im->blend[p][i][3] = R200_TXA_CLAMP_0_1 | R200_TXA_OUTPUT_REG_R0;
        }
    for (i = 0; i < R2AFS_CONSTS; i++)
        im->tfactor[i] = 0x80402010UL + i;
}

/* The image sent in Mesa's atom order (r200_state_init.c: ctx, tex, cst,
 * afs, atf): PP_CNTL; a bound unit's texture under the routing bits, an
 * unbound routed unit's routing registers alone (no TXOFFSET, ever);
 * PP_CNTL_X; the slots -- the last pass at 0.., a two-pass shader's first
 * at 8.. (0x2f80) --; PP_TFACTOR_0..7. */
static void AfsSend(struct R2Cs *cs, const struct R2AfsImage *im, ULONG bound)
{
    struct R2Tex t;
    ULONG v[R2AFS_CONSTS];      /* the image's unsigned long is 64 bits on the host */
    ULONG u;
    ULONG p;
    ULONG i;
    ULONG k;

    R2E_Reg(cs, R_PP_CNTL, im->pp_cntl);
    for (u = 0; u < 6; u++)
    {
        if (bound & (1UL << u))
        {
            memset(&t, 0, sizeof(t));
            t.format = AFS_FMT | im->txformat[u];
            t.format_x = R_LOD_BIAS_CORRECTION | im->txformat_x[u];
            t.multi = im->txmulti[u];
            t.offset = AFS_TEX(u);
            R2E_Texture(cs, u, &t);
        }
        else if ((im->txformat[u] | im->txformat_x[u] | im->txmulti[u]) != 0)
        {
            R2E_Reg(cs, R_PP_TXFORMAT_0 + u * R_PP_TXUNIT_STRIDE, im->txformat[u]);
            R2E_Reg(cs, R_PP_TXFORMAT_X_0 + u * R_PP_TXUNIT_STRIDE, im->txformat_x[u]);
            R2E_Reg(cs, R_PP_TXMULTI_CTL_0 + u * R_PP_TXUNIT_STRIDE, im->txmulti[u]);
        }
    }
    R2E_Reg(cs, R_PP_CNTL_X, im->pp_cntl_x);
    for (p = 0; p < im->passes; p++)
        for (i = 0; i < im->ninst[p]; i++)
        {
            for (k = 0; k < 4; k++)
                v[k] = im->blend[p][i][k];
            R2E_Regs(cs, R200_PP_TXCBLEND_0 + 16 * (i + (p + 1 < im->passes ? 8 : 0)), 4, v);
        }
    for (k = 0; k < R2AFS_CONSTS; k++)
        v[k] = im->tfactor[k];
    R2E_Regs(cs, R200_PP_TFACTOR_0, R2AFS_CONSTS, v);
}

/* A frame's state, the image, a draw: the checker's verdict (err.at: the
 * draw's dword when *at is set) */
static LONG AfsDraw(const struct R2AfsImage *im, ULONG bound, struct R2ChkError *err, ULONG *at)
{
    struct R2Cs cs;

    HardSetup(&cs);
    AfsSend(&cs, im, bound);
    if (at != NULL)
        *at = (ULONG) (cs.ptr - hb);
    HardTri(&cs);
    return PvsRun(&cs, err);
}

/* Image B below: REG_0 = texture coordinate 0 passed (STR), REG_1 = texture
 * 1 (an offset map); pass 1 (slot 8): REG_0 = REG_0 + REG_1; then REG_2 =
 * texture 2 read at REG_0 -- the dependent read --, pass 2 (slot 0): REG_0 =
 * REG_2. Units 1 and 2 have textures, unit 0 none. */
static void AfsTwoPass(struct R2AfsImage *im)
{
    struct AfsSetup setup[2][6];

    memset(setup, 0, sizeof(setup));
    AfsSet(&setup[0][0], AFS_PASS, AFS_GL_TEXTURE0, R2AFS_GL_SWIZZLE_STR_ATI);
    AfsSet(&setup[0][1], AFS_SAMPLE, AFS_GL_TEXTURE0 + 1, R2AFS_GL_SWIZZLE_STR_ATI);
    AfsSet(&setup[1][2], AFS_SAMPLE, R2AFS_GL_REG_0_ATI, R2AFS_GL_SWIZZLE_STR_ATI);
    AfsImage(im, 2, 1, 1, setup, 0x6);
}

/* One register write after a frame's state (no draw) */
#define AfsReg PvsReg

static void test_checker_afs(void)
{
    struct AfsSetup setup[2][6];
    struct R2AfsImage im;
    struct R2Cs cs;
    struct R2ChkState st;
    struct R2ChkError err;
    struct R2Tex t;
    ULONG *p;
    ULONG at;
    ULONG u;
    ULONG i;
    ULONG bad;
    LONG e;

    /* --- the images: what passes ------------------------------------------ */

    /* A: one pass, two textures: REG_0 = texture 0 (STR), REG_1 = texture 1
     * (STQ_DQ: projective); two instructions in slots 0 and 1 */
    memset(setup, 0, sizeof(setup));
    AfsSet(&setup[0][0], AFS_SAMPLE, AFS_GL_TEXTURE0, R2AFS_GL_SWIZZLE_STR_ATI);
    AfsSet(&setup[0][1], AFS_SAMPLE, AFS_GL_TEXTURE0 + 1, R2AFS_GL_SWIZZLE_STQ_DQ_ATI);
    AfsImage(&im, 1, 2, 0, setup, 0x3);
    CHECK_HEX(im.pp_cntl, R_TEX_0_ENABLE | (R_TEX_0_ENABLE << 1) | R200_TEX_BLEND_0_ENABLE
                          | R200_TEX_BLEND_1_ENABLE);
    CHECK_HEX(im.pp_cntl_x, 0);
    CHECK_HEX(im.txformat[0], R200_TXFORMAT_ST_ROUTE_STQ0);
    CHECK_HEX(im.txformat[1], R200_TXFORMAT_ST_ROUTE_STQ1);
    CHECK_HEX(im.txformat_x[0], R200_TEXCOORD_NONPROJ);
    CHECK_HEX(im.txformat_x[1], R200_TEXCOORD_PROJ);
    CHECK_HEX(im.txmulti[0] | im.txmulti[1], 0);
    e = AfsDraw(&im, 0x3, &err, NULL);
    CHECK_INT(e, R2CE_OK);
    if (e != R2CE_OK)
        printf("  afs A: %s what 0x%lx value 0x%lx\n", R2Chk_ErrorName(e),
               (unsigned long) err.what, (unsigned long) err.value);
    /* ... with a passed coordinate on unit 3 that has no texture (TXFORMAT
     * LOOKUP_DISABLE, VOLUME): TEX_3_ENABLE without a texture */
    AfsSet(&setup[0][3], AFS_PASS, AFS_GL_TEXTURE0 + 3, R2AFS_GL_SWIZZLE_STQ_ATI);
    AfsImage(&im, 1, 2, 0, setup, 0x3);
    CHECK_HEX(im.pp_cntl & (R_TEX_0_ENABLE << 3), R_TEX_0_ENABLE << 3);
    CHECK_HEX(im.txformat[3], R200_TXFORMAT_ST_ROUTE_STQ3 | R200_TXFORMAT_LOOKUP_DISABLE);
    CHECK_HEX(im.txformat_x[3], R200_TEXCOORD_VOLUME);
    CHECK_INT(AfsDraw(&im, 0x3, &err, NULL), R2CE_OK);
    /* the largest one-pass shader: eight instructions (TEX_BLEND_7 is bit 11) */
    AfsImage(&im, 1, 8, 0, setup, 0x3);
    CHECK_HEX(im.pp_cntl & R200_TEX_BLEND_ENABLE_MASK, R200_TEX_BLEND_ENABLE_MASK);
    CHECK_INT(AfsDraw(&im, 0x3, &err, NULL), R2CE_OK);

    /* B: two passes, a passed coordinate and a dependent read */
    AfsTwoPass(&im);
    CHECK_HEX(im.pp_cntl, R200_MULTI_PASS_ENABLE | R200_TEX_BLEND_0_ENABLE | R200_TEX_2_ENABLE);
    CHECK_HEX(im.pp_cntl_x, R200_PPX_PFS_INST0_ENABLE | R200_PPX_TEX_0_ENABLE | R200_PPX_TEX_1_ENABLE
                            | R200_PPX_OUTPUT_REG_0);
    CHECK_HEX(im.txmulti[0], R200_PASS1_TXFORMAT_LOOKUP_DISABLE | R200_PASS1_TEXCOORD_VOLUME
                             | R200_PASS1_ST_ROUTE_STQ0);
    CHECK_HEX(im.txmulti[1], R200_PASS1_TEXCOORD_NONPROJ | R200_PASS1_ST_ROUTE_STQ1);
    CHECK_HEX(im.txmulti[2], R200_PASS2_COORDS_REG_0);
    CHECK_HEX(im.txformat[2], 0);
    CHECK_HEX(im.txformat_x[2], R200_TEXCOORD_NONPROJ);
    CHECK_HEX(im.samples, 0x6);
    HardSetup(&cs);
    AfsSend(&cs, &im, 0x6);
    HardTri(&cs);
    R2Chk_Reset(&st);
    e = CheckBuf(hb, (ULONG) (cs.ptr - hb), 0, 0, &st, &err);
    CHECK_INT(e, R2CE_OK);
    if (e != R2CE_OK)
        printf("  afs B: %s what 0x%lx value 0x%lx\n", R2Chk_ErrorName(e),
               (unsigned long) err.what, (unsigned long) err.value);
    CHECK_INT(st.draws, 1);
    CHECK_HEX(st.pp_cntl_x, im.pp_cntl_x);
    CHECK_HEX(st.txmulti, 0x01);                /* unit 0's first pass reads nothing */
    CHECK(st.have & R2CHK_HAVE_PPX);
    CHECK(!(st.have & R2CHK_HAVE_PPCNTL));      /* off the fixed function's test */
    /* PP_CNTL_X before PP_CNTL: Mesa's order is not the checker's business */
    HardSetup(&cs);
    R2E_Reg(&cs, R_PP_CNTL_X, im.pp_cntl_x);
    AfsSend(&cs, &im, 0x6);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_OK);
    /* bound in one flush, drawn in the next (the state keeps it) */
    HardSetup(&cs);
    AfsSend(&cs, &im, 0x6);
    R2Chk_Reset(&st);
    CHECK_INT(CheckBuf(hb, (ULONG) (cs.ptr - hb), 0, 0, &st, &err), R2CE_OK);
    R2Cs_InitBuffer(&cs, hb, 8192, 0);
    HardTri(&cs);
    CHECK_INT(CheckBuf(hb, (ULONG) (cs.ptr - hb), 0, 0, &st, &err), R2CE_OK);
    CHECK_INT(st.draws, 1);
    /* with a vertex program: both of CheckShaders' halves */
    HardSetup(&cs);
    PvsBind(&cs, 4, 3, 2);
    AfsSend(&cs, &im, 0x6);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_OK);
    HardSetup(&cs);
    PvsVap(&cs, 1);
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_1, PVS_CNTL1(0, 3, 3));
    R2E_Reg(&cs, R2PVS_VAP_PVS_CNTL_2, PVS_CNTL2(0, 2));
    AfsSend(&cs, &im, 0x6);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_PROGRAM);    /* the program's instructions never came */

    /* C: everything at once: pass 1 samples six textures, pass 2 reads all
     * six again at REG_0..5, eight instructions each */
    memset(setup, 0, sizeof(setup));
    for (u = 0; u < 6; u++)
    {
        AfsSet(&setup[0][u], AFS_SAMPLE, AFS_GL_TEXTURE0 + u, R2AFS_GL_SWIZZLE_STR_ATI);
        AfsSet(&setup[1][u], AFS_SAMPLE, R2AFS_GL_REG_0_ATI + u, R2AFS_GL_SWIZZLE_STR_ATI);
    }
    AfsImage(&im, 2, 8, 8, setup, 0x3f);
    CHECK_HEX(im.pp_cntl, R200_MULTI_PASS_ENABLE | R200_TEX_BLEND_ENABLE_MASK | R200_TEX_ENABLE_MASK);
    CHECK_HEX(im.pp_cntl_x, R200_PPX_TEX_ENABLE_MASK | R200_PPX_OUTPUT_REG_MASK | R200_PPX_PFS_INST_ENABLE_MASK);
    CHECK_HEX(im.txmulti[5], R200_PASS1_ST_ROUTE_STQ5 | R200_PASS2_COORDS_REG_5);
    e = AfsDraw(&im, 0x3f, &err, NULL);
    CHECK_INT(e, R2CE_OK);
    if (e != R2CE_OK)
        printf("  afs C: %s what 0x%lx value 0x%lx\n", R2Chk_ErrorName(e),
               (unsigned long) err.what, (unsigned long) err.value);

    /* --- the first pass's textures ----------------------------------------- */

    /* B with unit 0's first pass sampling (no PASS1 lookup disable): unit 0
     * has no texture */
    AfsTwoPass(&im);
    im.txmulti[0] &= ~(ULONG) R200_PASS1_TXFORMAT_LOOKUP_DISABLE;
    CHECK_INT(AfsDraw(&im, 0x6, &err, &at), R2CE_TEXTURE);
    CHECK_INT(err.at, at);
    CHECK_HEX(err.what, R_PP_TXOFFSET_0);
    CHECK_INT(err.value, 0);
    /* B with unit 1's texture too big for where it lies */
    AfsTwoPass(&im);
    HardSetup(&cs);
    AfsSend(&cs, &im, 0x6);
    R2E_Reg(&cs, R_PP_TXOFFSET_0 + R_PP_TXOFFSET_STRIDE, TEX_GPU + TEX_SIZE - 0x100);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_TEXTURE);
    CHECK_HEX(err.what, R_PP_TXOFFSET_0 + R_PP_TXOFFSET_STRIDE);
    CHECK_HEX(err.value, 256 * 256 * 4);
    /* ... of a format the checker does not know */
    HardSetup(&cs);
    AfsSend(&cs, &im, 0x6);
    R2E_Reg(&cs, R_PP_TXFORMAT_0 + R_PP_TXUNIT_STRIDE, 0x1f | (8UL << 8) | (8UL << 12));
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_FORMAT);
    CHECK_HEX(err.what, R_PP_TXFORMAT_0 + R_PP_TXUNIT_STRIDE);
    /* a unit's two lookup bits are each its own pass's: unit 1 without a
     * texture but PPX_TEX_1 on, its TXFORMAT saying LOOKUP_DISABLE (the
     * second pass's bit) -- the first pass still reads; PASS1's bit then
     * passes it (Mesa's T0 workaround sets PPX_TEX_1 so) */
    AfsTwoPass(&im);
    im.pp_cntl_x |= R200_PPX_TEX_1_ENABLE;
    im.txformat[1] = R200_TXFORMAT_LOOKUP_DISABLE;
    CHECK_INT(AfsDraw(&im, 0x4, &err, NULL), R2CE_TEXTURE);
    CHECK_HEX(err.what, R_PP_TXOFFSET_0 + R_PP_TXOFFSET_STRIDE);
    im.txmulti[1] |= R200_PASS1_TXFORMAT_LOOKUP_DISABLE;
    CHECK_INT(AfsDraw(&im, 0x4, &err, NULL), R2CE_OK);
    /* the other way round: unit 2's second pass samples without a texture,
     * its PASS1 bit set does not excuse it */
    AfsTwoPass(&im);
    im.txmulti[2] |= R200_PASS1_TXFORMAT_LOOKUP_DISABLE;
    CHECK_INT(AfsDraw(&im, 0x2, &err, NULL), R2CE_TEXTURE);
    CHECK_HEX(err.what, R_PP_TXOFFSET_0 + 2 * R_PP_TXOFFSET_STRIDE);
    im.txformat[2] |= R200_TXFORMAT_LOOKUP_DISABLE;
    CHECK_INT(AfsDraw(&im, 0x2, &err, NULL), R2CE_OK);
    /* a first pass reading a cube map (its own coordinate kind): faces 1..5 */
    AfsTwoPass(&im);
    im.txmulti[1] = (im.txmulti[1] & ~(ULONG) R200_PASS1_TEXCOORD_MASK) | R200_PASS1_TEXCOORD_CUBIC_ENV;
    CHECK_INT(AfsDraw(&im, 0x6, &err, NULL), R2CE_TEXTURE);
    CHECK_HEX(err.what, R_PP_TXOFFSET_0 + R_PP_TXOFFSET_STRIDE + 4);
    HardSetup(&cs);
    AfsSend(&cs, &im, 0x6);
    for (i = 1; i <= 5; i++)
        R2E_Reg(&cs, R_PP_TXOFFSET_0 + R_PP_TXOFFSET_STRIDE + 4 * i, AFS_TEX(1) + i * 0x40000UL);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_OK);
    /* the cube's coordinate kind on another unit's register says nothing
     * about unit 1 */
    AfsTwoPass(&im);
    im.txmulti[3] = R200_PASS1_TEXCOORD_CUBIC_ENV;
    CHECK_INT(AfsDraw(&im, 0x6, &err, NULL), R2CE_OK);

    /* --- PP_CNTL and PP_CNTL_X agree at the draw ----------------------------- */

    /* two passes without a first one */
    AfsTwoPass(&im);
    im.pp_cntl_x = 0;
    CHECK_INT(AfsDraw(&im, 0x6, &err, &at), R2CE_VALUE);
    CHECK_INT(err.at, at);
    CHECK_HEX(err.what, R_PP_CNTL_X);
    /* a first pass in a one-pass draw */
    AfsTwoPass(&im);
    im.pp_cntl &= ~(ULONG) R200_MULTI_PASS_ENABLE;
    CHECK_INT(AfsDraw(&im, 0x6, &err, &at), R2CE_VALUE);
    CHECK_INT(err.at, at);
    CHECK_HEX(err.what, R_PP_CNTL);
    /* back to the fixed function in Mesa's order (PP_CNTL, the units'
     * routing and TXMULTI_CTL 0, PP_CNTL_X 0), then a draw */
    AfsTwoPass(&im);
    HardSetup(&cs);
    AfsSend(&cs, &im, 0x6);
    HardTri(&cs);
    R2E_Reg(&cs, R_PP_CNTL, R_TEX_BLEND_0_ENABLE | R_TEX_0_ENABLE);
    memset(&t, 0, sizeof(t));
    t.format = AFS_FMT;
    t.offset = AFS_TEX(0);
    R2E_Texture(&cs, 0, &t);
    R2E_Reg(&cs, R_PP_TXMULTI_CTL_0 + R_PP_TXUNIT_STRIDE, 0);
    R2E_Reg(&cs, R_PP_TXMULTI_CTL_0 + 2 * R_PP_TXUNIT_STRIDE, 0);
    R2E_Reg(&cs, R_PP_CNTL_X, 0);
    HardTri(&cs);
    R2Chk_Reset(&st);
    CHECK_INT(CheckBuf(hb, (ULONG) (cs.ptr - hb), 0, 0, &st, &err), R2CE_OK);
    CHECK_INT(st.draws, 2);
    CHECK(st.have & R2CHK_HAVE_PPCNTL);
    CHECK(!(st.have & R2CHK_HAVE_PPX));
    CHECK_HEX(st.txmulti, 0);
    /* ... with a draw before PP_CNTL_X went back to 0 */
    AfsTwoPass(&im);
    HardSetup(&cs);
    AfsSend(&cs, &im, 0x6);
    R2E_Reg(&cs, R_PP_CNTL, R_TEX_BLEND_0_ENABLE);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_VALUE);
    CHECK_HEX(err.what, R_PP_CNTL);
    /* a fresh state: PP_CNTL_X never written counts as 0, as it always
     * did (the frame's state without R2E_RasterDefaults' PP_CNTL_X 0);
     * two passes then want one */
    HardSetup(&cs);
    bad = 1;
    for (i = 0; i + 1 < (ULONG) (cs.ptr - hb); i++)
        if (hb[i] == R2_PKT0(R_PP_CNTL_X, 0))
        {
            hb[i] = hb[i + 1] = R2_PKT2;
            bad = 0;
        }
    CHECK_INT(bad, 0);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_OK);
    HardSetup(&cs);
    R2E_Reg(&cs, R_PP_CNTL, R200_MULTI_PASS_ENABLE | R_TEX_BLEND_0_ENABLE);
    HardTri(&cs);
    CHECK_INT(PvsRun(&cs, &err), R2CE_VALUE);
    CHECK_HEX(err.what, R_PP_CNTL_X);
    /* the slow path still wants the vertex set-up */
    {
        static ULONG w[64];

        AfsTwoPass(&im);
        R2Cs_InitBuffer(&cs, w, 64, 0);
        R2E_Reg(&cs, R_PP_CNTL, im.pp_cntl);
        R2E_Reg(&cs, R_PP_CNTL_X, im.pp_cntl_x);
        HardTri(&cs);
        R2Chk_Reset(&st);
        CHECK_INT(CheckBuf(w, (ULONG) (cs.ptr - w), 0, 0, &st, &err), R2CE_FORMAT);
        R2Cs_InitBuffer(&cs, w, 64, 0);
        R2E_Reg(&cs, R_PP_CNTL_X, im.pp_cntl_x);
        R2E_Reg(&cs, R_SE_VAP_CNTL, PVS_VAP);
        R2E_VertexFormat(&cs, FMT0_XYZC, 0, 0, 0, R_OUTPUT_XYZW | R_OUTPUT_COLOR_0);
        HardTri(&cs);
        R2Chk_Reset(&st);
        CHECK_INT(CheckBuf(w, (ULONG) (cs.ptr - w), 0, 0, &st, &err), R2CE_FORMAT);  /* no PP_CNTL */
    }

    /* --- PP_CNTL_X's values ---------------------------------------------------- */
    CHECK_INT(AfsReg(R_PP_CNTL_X, 0), R2CE_OK);
    CHECK_INT(AfsReg(R_PP_CNTL_X, R200_PPX_PFS_INST0_ENABLE), R2CE_OK);
    CHECK_INT(AfsReg(R_PP_CNTL_X, R200_PPX_TEX_ENABLE_MASK | R200_PPX_OUTPUT_REG_MASK
                                  | R200_PPX_PFS_INST_ENABLE_MASK), R2CE_OK);
    bad = 0;
    for (i = 1; i <= 8; i++)                    /* every run from INST0 */
        if (AfsReg(R_PP_CNTL_X, (0xffUL >> (8 - i)) << R200_PPX_FPS_INST0_ENABLE_SHIFT
                                | R200_PPX_TEX_2_ENABLE) != R2CE_OK)
            bad++;
    CHECK_INT(bad, 0);
    bad = 0;
    for (i = 20; i < 32; i++)                   /* the bits above */
        if (AfsReg(R_PP_CNTL_X, R200_PPX_PFS_INST0_ENABLE | (1UL << i)) != R2CE_VALUE)
            bad++;
    CHECK_INT(bad, 0);
    CHECK_INT(AfsReg(R_PP_CNTL_X, R200_PPX_PFS_INST0_ENABLE | R200_PPX_PFS_INST2_ENABLE), R2CE_VALUE);
    CHECK_INT(AfsReg(R_PP_CNTL_X, R200_PPX_PFS_INST1_ENABLE), R2CE_VALUE);
    CHECK_INT(AfsReg(R_PP_CNTL_X, R200_PPX_PFS_INST7_ENABLE), R2CE_VALUE);
    CHECK_INT(AfsReg(R_PP_CNTL_X, R200_PPX_TEX_0_ENABLE), R2CE_VALUE);          /* no instruction */
    CHECK_INT(AfsReg(R_PP_CNTL_X, R200_PPX_OUTPUT_REG_0), R2CE_VALUE);
    /* PP_CNTL: MULTI_PASS_ENABLE is a draw's question, not a write's */
    CHECK_INT(AfsReg(R_PP_CNTL, R200_MULTI_PASS_ENABLE | R200_TEX_BLEND_ENABLE_MASK), R2CE_OK);

    /* --- PP_TXMULTI_CTL_n ------------------------------------------------------ */
    bad = 0;
    for (u = 0; u < 6; u++)
    {
        if (AfsReg(R_PP_TXMULTI_CTL_0 + u * R_PP_TXUNIT_STRIDE, 0) != R2CE_OK)
            bad++;
        if (AfsReg(R_PP_TXMULTI_CTL_0 + u * R_PP_TXUNIT_STRIDE, R200_PASS1_TXFORMAT_LOOKUP_DISABLE
                   | R200_PASS1_TEXCOORD_PROJ | R200_PASS1_ST_ROUTE_STQ5 | R200_PASS2_COORDS_REG_5) != R2CE_OK)
            bad++;
        for (i = 0; i < 8; i++)                 /* coordinate kinds: Mesa's four */
            if (AfsReg(R_PP_TXMULTI_CTL_0 + u * R_PP_TXUNIT_STRIDE, i << 1)
                != (i <= 3 ? R2CE_OK : R2CE_VALUE))
                bad++;
        for (i = 0; i < 8; i++)                 /* ST routes 0..5 */
            if (AfsReg(R_PP_TXMULTI_CTL_0 + u * R_PP_TXUNIT_STRIDE, i << R200_PASS1_ST_ROUTE_SHIFT)
                != (i <= 5 ? R2CE_OK : R2CE_VALUE))
                bad++;
        for (i = 0; i < 8; i++)                 /* the second pass's REG_0..5 (2..7) or none */
            if (AfsReg(R_PP_TXMULTI_CTL_0 + u * R_PP_TXUNIT_STRIDE, i << R200_PASS2_COORDS_REG_SHIFT)
                != (i != 1 ? R2CE_OK : R2CE_VALUE))
                bad++;
        for (i = 7; i < 32; i++)                /* nothing else */
            if ((i < 24 || i > 26)
                && AfsReg(R_PP_TXMULTI_CTL_0 + u * R_PP_TXUNIT_STRIDE, 1UL << i) != R2CE_VALUE)
                bad++;
    }
    CHECK_INT(bad, 0);

    /* --- PP_TXFORMAT_X: Mesa's kinds; a depth only with VOLUME ------------- */
    bad = 0;
    for (i = 0; i < 8; i++)
        if (AfsReg(R_PP_TXFORMAT_X_0 + 3 * R_PP_TXUNIT_STRIDE, R_LOD_BIAS_CORRECTION | (i << 16))
            != (i <= 3 ? R2CE_OK : R2CE_VALUE))
            bad++;
    CHECK_INT(bad, 0);
    /* 2026-12-12, minigl 31's 3D textures: a depth with VOLUME (up to 256
     * slices), the draw counting every slice */
    CHECK_INT(AfsReg(R_PP_TXFORMAT_X_0, R200_TEXCOORD_VOLUME | 1), R2CE_OK);      /* 2 slices */
    CHECK_INT(AfsReg(R_PP_TXFORMAT_X_0, R200_TEXCOORD_VOLUME | 8), R2CE_OK);
    CHECK_INT(AfsReg(R_PP_TXFORMAT_X_0, R200_TEXCOORD_VOLUME | 9), R2CE_VALUE);   /* 512 */
    CHECK_INT(AfsReg(R_PP_TXFORMAT_X_0, R200_TEXCOORD_NONPROJ | 1), R2CE_VALUE);  /* a depth, no volume */
    CHECK_INT(AfsReg(R_PP_TXFORMAT_X_0, R200_TEXCOORD_CUBIC_ENV | 1), R2CE_VALUE);
    HardSetup(&cs);
    HardTex(&cs, 0, AFS_FMT, R200_TEXCOORD_VOLUME | 1, 0, 0, TEX_GPU + TEX_SIZE - 0x80000UL);
    CHECK_INT(HardRun(&cs), R2CE_OK);                                   /* 2 slices of 0x40000 */
    HardSetup(&cs);
    HardTex(&cs, 0, AFS_FMT, R200_TEXCOORD_VOLUME | 1, 0, 0, TEX_GPU + TEX_SIZE - 0x40000UL);
    CHECK_INT(HardRun(&cs), R2CE_TEXTURE);                              /* the second past the end */
    HardSetup(&cs);
    HardTex(&cs, 0, AFS_FMT, R200_TEXCOORD_VOLUME, 0, 0, TEX_GPU + TEX_SIZE - 0x40000UL);
    CHECK_INT(HardRun(&cs), R2CE_OK);                                   /* one slice fits */
    /* a volume of depth 1 samples a 2D texture's bytes: the same checks */
    HardSetup(&cs);
    HardTex(&cs, 0, AFS_FMT, R200_TEXCOORD_VOLUME, 0, 0, AFS_TEX(0));
    CHECK_INT(HardRun(&cs), R2CE_OK);
    HardSetup(&cs);
    HardTex(&cs, 0, AFS_FMT, R200_TEXCOORD_VOLUME, 0, 0, TEX_GPU + TEX_SIZE - 0x100);
    CHECK_INT(HardRun(&cs), R2CE_TEXTURE);

    /* --- PP_TXFORMAT: ST routes and LOOKUP_DISABLE; the fixed function -------- */
    /* a passed coordinate (LOOKUP_DISABLE) needs no texture, as before */
    HardSetup(&cs);
    R2E_Reg(&cs, R_PP_TXFORMAT_0 + 4 * R_PP_TXUNIT_STRIDE, R200_TXFORMAT_ST_ROUTE_STQ5
                                                         | R200_TXFORMAT_LOOKUP_DISABLE);
    R2E_Reg(&cs, R_PP_CNTL, R_TEX_BLEND_0_ENABLE | (R_TEX_0_ENABLE << 4));
    HardTri(&cs);
    CHECK_INT(HardRun(&cs), R2CE_OK);
    /* ... and without it, no texture there: refused, as before */
    HardSetup(&cs);
    R2E_Reg(&cs, R_PP_TXFORMAT_0 + 4 * R_PP_TXUNIT_STRIDE, R200_TXFORMAT_ST_ROUTE_STQ5);
    R2E_Reg(&cs, R_PP_CNTL, R_TEX_BLEND_0_ENABLE | (R_TEX_0_ENABLE << 4));
    HardTri(&cs);
    CHECK_INT(HardRun(&cs), R2CE_TEXTURE);
    /* the fixed function's units as hwvalid.h sends them: route u,
     * TXMULTI_CTL 0, a texture each, all six on */
    HardSetup(&cs);
    for (u = 0; u < 6; u++)
    {
        memset(&t, 0, sizeof(t));
        t.format = AFS_FMT | (u << R_TXFORMAT_ST_ROUTE_SHIFT);
        t.format_x = R_LOD_BIAS_CORRECTION;
        t.offset = AFS_TEX(u);
        R2E_Texture(&cs, u, &t);
    }
    R2E_Reg(&cs, R_PP_CNTL_X, 0);
    R2E_Reg(&cs, R_PP_CNTL, R_TEX_BLEND_0_ENABLE | R200_TEX_ENABLE_MASK);
    HardTri(&cs);
    R2Chk_Reset(&st);
    CHECK_INT(CheckBuf(hb, (ULONG) (cs.ptr - hb), 0, 0, &st, &err), R2CE_OK);
    CHECK_INT(st.draws, 1);
    CHECK(st.have & R2CHK_HAVE_PPCNTL);

    /* --- PP_TFACTOR_0..7 and the slots: any value ---------------------------- */
    HardSetup(&cs);
    for (i = 0; i < R2AFS_CONSTS; i++)
        R2E_Reg(&cs, R200_PP_TFACTOR_0 + 4 * i, 0xffffffffUL - i);
    p = cs.ptr;
    p[0] = R2_PKT0(R200_PP_TFACTOR_0, R2AFS_CONSTS - 1);      /* and as one run */
    for (i = 0; i < R2AFS_CONSTS; i++)
        p[1 + i] = i * 0x01010101UL;
    cs.ptr = p + 1 + R2AFS_CONSTS;
    HardTri(&cs);
    CHECK_INT(HardRun(&cs), R2CE_OK);
    CHECK(R2Chk_RegName(R200_PP_TFACTOR_6) != NULL);
    CHECK(R2Chk_RegName(R200_PP_TFACTOR_7) != NULL);
    CHECK(R2Chk_RegName(R200_PP_TFACTOR_0 - 4) == NULL);
    CHECK_INT(AfsReg(R200_PP_TFACTOR_0 - 4, 0), R2CE_REG);
    CHECK(R2Chk_RegName(R200_PP_TXMULTI_CTL_5) != NULL);
    CHECK(R2Chk_RegName(R200_PP_CNTL_X) != NULL);
}

/* The panning tear's wait (2026-11-14, lib/cardflip.c BeamPacket and
 * CardFlip_Beam): built byte-reversed into exactly four dwords, the vsync
 * copy's own pair; the checker passes it alone (BeamPacket runs it so on
 * the flush's checker state), in a state a frame left, at the head of a
 * frame and twice in one stream (the ring of two flushes), for every
 * displayed line count on both CRTCs, and no window is left behind */
static void test_beam_wait(void)
{
    ULONG pkt[4];
    struct R2Cs cs;
    struct R2ChkState st;
    struct R2ChkError err;
    ULONG crtc;
    ULONG disp;
    ULONG bad;

    for (crtc = 0; crtc < 2; crtc++)
    {
        R2Cs_InitBuffer(&cs, pkt, 4, 1);
        CHECK_INT(R2E_WaitVline(&cs, crtc, 0, 768), R2_OK);
        CHECK_INT(cs.error, R2_OK);
        CHECK(cs.ptr == pkt + 4);
        CHECK_HEX(pkt[0], R2Cs_Swap32(R2_PKT0(crtc ? R_CRTC2_GUI_TRIG_VLINE : R_CRTC_GUI_TRIG_VLINE, 0)));
        CHECK_HEX(pkt[1], R2Cs_Swap32((768UL << R_TRIG_VLINE_END_SHIFT) | R_TRIG_VLINE_INV | R_TRIG_VLINE_STALL));
        CHECK_HEX(pkt[2], R2Cs_Swap32(R2_PKT0(R_WAIT_UNTIL, 0)));
        CHECK_HEX(pkt[3], R2Cs_Swap32(R_WAIT_CRTC_VLINE | (crtc ? R_ENG_DISPLAY_CRTC2 : 0)));
        R2Chk_Reset(&st);
        CHECK_INT(CheckBuf(pkt, 4, 1, 0, &st, &err), R2CE_OK);
        CHECK_INT(st.have & (R2CHK_HAVE_VLINE1 | R2CHK_HAVE_VLINE2), 0);
        CHECK_INT(R2Chk_End(&st, &err), R2CE_OK);
        bad = 0;
        for (disp = 2; disp <= R_TRIG_VLINE_LINE_MASK; disp++)
        {
            R2Cs_InitBuffer(&cs, pkt, 4, 1);
            (void) R2E_WaitVline(&cs, crtc, 0, disp);
            R2Chk_Reset(&st);
            if (cs.error != R2_OK || cs.ptr != pkt + 4 || CheckBuf(pkt, 4, 1, 0, &st, &err) != R2CE_OK
                || (st.have & (R2CHK_HAVE_VLINE1 | R2CHK_HAVE_VLINE2)) != 0)
                bad++;
        }
        CHECK_INT(bad, 0);
    }
    /* one dword short: the buffer says so (BeamPacket then refuses) */
    R2Cs_InitBuffer(&cs, pkt, 3, 1);
    (void) R2E_WaitVline(&cs, 0, 0, 768);
    CHECK(cs.error != R2_OK);

    /* on the state a frame left, checked in pieces as the flush does */
    R2Cs_InitBuffer(&cs, hb, 8192, 1);
    HardState(&cs);
    HardTri(&cs);
    R2Chk_Reset(&st);
    CHECK_INT(CheckBuf(hb, (ULONG) (cs.ptr - hb), 1, 0, &st, &err), R2CE_OK);
    R2Cs_InitBuffer(&cs, pkt, 4, 1);
    (void) R2E_WaitVline(&cs, 0, 0, 768);
    CHECK_INT(CheckBuf(pkt, 4, 1, 0, &st, &err), R2CE_OK);
    R2Cs_InitBuffer(&cs, hb, 8192, 1);
    HardTri(&cs);
    CHECK_INT(CheckBuf(hb, (ULONG) (cs.ptr - hb), 1, 0, &st, &err), R2CE_OK);
    CHECK_INT(R2Chk_End(&st, &err), R2CE_OK);

    /* at a frame's head, and again before the next one in the same stream */
    R2Cs_InitBuffer(&cs, hb, 8192, 1);
    (void) R2E_WaitVline(&cs, 1, 0, 1080);
    HardState(&cs);
    HardTri(&cs);
    (void) R2E_WaitVline(&cs, 1, 0, 1080);
    HardTri(&cs);
    CHECK_INT(cs.error, R2_OK);
    R2Chk_Reset(&st);
    CHECK_INT(CheckBuf(hb, (ULONG) (cs.ptr - hb), 1, 0, &st, &err), R2CE_OK);
    CHECK_INT(st.have & (R2CHK_HAVE_VLINE1 | R2CHK_HAVE_VLINE2), 0);
    CHECK_INT(R2Chk_End(&st, &err), R2CE_OK);
}

int main(void)
{
    test_headers();
    test_swap();
    test_vtx_sizes();
    test_frame(0);
    test_frame(1);
    test_mesa_blit();
    test_nop();
    test_immd();
    test_arrays();
    test_rejects();
    test_blocks();
    test_stipple();
    test_checker_hardening();
    test_checker_pvs();
    test_checker_afs();
    test_beam_wait();
    test_ring_basic();
    RingStress(1, 97, 0, 0, "swap, NOP filler, slow GPU");
    RingStress(0, 97, R2RING_TYPE2_FILL, 0, "no swap, PACKET2 filler, slow GPU");
    RingStress(1, 300, 0, 512, "swap, kick 512");
    RingStress(1, 5000, 0, 0, "swap, fast GPU");
    test_ring_pad_moves_writer();
    test_ring_hang();
    test_ring_slow();
    test_ring_hang_midway();
    test_ring_errors();
    test_sizes();
    test_cp();
    return tk_done("test_r200");
}
