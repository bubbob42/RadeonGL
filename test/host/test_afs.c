/*
 * test_afs.c -- the R200 pixel pipeline as ATI_fragment_shader drives it
 * (src/r200/r2afs.h, 2026-12-03) in the reference rasteriser (r200sim):
 * every combiner operation and modifier on single fragments (Sim_Shade),
 * the two passes, pass-through coordinates, dependent reads, the image
 * loader (Sim_LoadAfs), and frames drawn through a shader against the
 * fixed-function ones and against hand-computed pictures
 * (build/host/afs-*.ppm).
 *
 * The shaders are encoded here the way Mesa's r200_fragshader.c encodes
 * them (r200SetFragShaderArg, r200UpdateFSArith, r200UpdateFSRouting,
 * ported below from ATI_fragment_shader's calls), so the tests do not
 * lean on src/core/fshader.c: they check the simulator against the spec
 * through Mesa's encoding. Expected values come from the spec's formulas,
 * computed in double from the input bytes: a float result is accepted
 * within 1e-5 (every wrong answer the tests could meet is at least
 * 1/255 away), a framebuffer byte within one.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "testkit.h"
#include "core.h"
#include "r200reg.h"
#include "r2pm4.h"
#include "r200sim.h"
#include "r2afs.h"

/* --- ATI_fragment_shader's calls, encoded as Mesa does ------------------------- */

#define GREG(n)     (R2AFS_GL_REG_0_ATI + (n))
#define GCON(n)     (R2AFS_GL_CON_0_ATI + (n))
#define GPRIMARY    0x8577UL                    /* GL_PRIMARY_COLOR_ARB */
#define GSECONDARY  R2AFS_GL_SECONDARY_INTERPOLATOR_ATI
#define GTEX(n)     (GL_TEXTURE0_ARB + (n))
#define STR         R2AFS_GL_SWIZZLE_STR_ATI
#define STQ         R2AFS_GL_SWIZZLE_STQ_ATI
#define STR_DR      R2AFS_GL_SWIZZLE_STR_DR_ATI
#define STQ_DQ      R2AFS_GL_SWIZZLE_STQ_DQ_ATI
#define MOV         R2AFS_GL_MOV_ATI
#define ADD         R2AFS_GL_ADD_ATI
#define MUL         R2AFS_GL_MUL_ATI
#define SUB         R2AFS_GL_SUB_ATI
#define DOT3        R2AFS_GL_DOT3_ATI
#define DOT4        R2AFS_GL_DOT4_ATI
#define MAD         R2AFS_GL_MAD_ATI
#define LERP        R2AFS_GL_LERP_ATI
#define CND         R2AFS_GL_CND_ATI
#define CND0        R2AFS_GL_CND0_ATI
#define DOT2_ADD    R2AFS_GL_DOT2_ADD_ATI
#define M_2X        R2AFS_GL_2X_BIT_ATI
#define M_COMP      R2AFS_GL_COMP_BIT_ATI
#define M_NEG       R2AFS_GL_NEGATE_BIT_ATI
#define M_BIAS      R2AFS_GL_BIAS_BIT_ATI
#define D_2X        R2AFS_GL_2X_BIT_ATI
#define D_4X        R2AFS_GL_4X_BIT_ATI
#define D_8X        R2AFS_GL_8X_BIT_ATI
#define D_HALF      R2AFS_GL_HALF_BIT_ATI
#define D_QUARTER   R2AFS_GL_QUARTER_BIT_ATI
#define D_EIGHTH    R2AFS_GL_EIGHTH_BIT_ATI
#define D_SAT       R2AFS_GL_SATURATE_BIT_ATI

#define SETUP_SAMPLE 1
#define SETUP_PASS   2

struct AfsArg
{
    ULONG index;                /* GL_REG_n_ATI, GL_CON_n_ATI, GL_ZERO, GL_ONE, primary, secondary */
    ULONG rep;                  /* GL_NONE, GL_RED .. GL_ALPHA */
    ULONG mod;                  /* argMod bits */
};

struct AfsInst
{
    ULONG op[2];                /* the colour and the alpha operation, 0: none */
    struct AfsArg src[2][3];
    ULONG dst[2];
    ULONG mask[2];              /* Mesa's dstMask: colour RGB bits (NONE -> 7), alpha 8 */
    ULONG dmod[2];
};

struct AfsSetup
{
    ULONG op;                   /* SETUP_SAMPLE, SETUP_PASS, 0 */
    ULONG src;                  /* GL_TEXTUREn_ARB or GL_REG_n_ATI */
    ULONG swizzle;
};

struct Shader
{
    struct AfsSetup setup[2][6];
    struct AfsInst inst[2][8];
    ULONG ninst[2];
    ULONG pass;                 /* the pass being written */
    ULONG last_optype;          /* Mesa's pairing of colour and alpha operations */
    ULONG con[8];               /* PP_TFACTOR_n, A R G B bytes */
    ULONG bound;                /* bit u: a texture bound on unit u (Mesa's texObj) */
    struct R2AfsImage img;      /* ShEnd's result */
};

static const struct AfsArg NO = { 0, 0, 0 };

static struct AfsArg Ar(ULONG index, ULONG rep, ULONG mod)
{
    struct AfsArg a;

    a.index = index;
    a.rep = rep;
    a.mod = mod;
    return a;
}

static struct AfsArg X(ULONG index)
{
    return Ar(index, GL_NONE, 0);
}

static void ShBegin(struct Shader *sh)
{
    memset(sh, 0, sizeof(*sh));
    sh->bound = 0x3f;
    sh->last_optype = 2;
}

static void ShNextPass(struct Shader *sh)
{
    sh->pass = 1;
    sh->last_optype = 2;
}

static void ShSample(struct Shader *sh, ULONG dst, ULONG interp, ULONG swizzle)
{
    struct AfsSetup *s = &sh->setup[sh->pass][dst - GREG(0)];

    s->op = SETUP_SAMPLE;
    s->src = interp;
    s->swizzle = swizzle;
}

static void ShPass(struct Shader *sh, ULONG dst, ULONG coord, ULONG swizzle)
{
    struct AfsSetup *s = &sh->setup[sh->pass][dst - GREG(0)];

    s->op = SETUP_PASS;
    s->src = coord;
    s->swizzle = swizzle;
}

static void ShConst(struct Shader *sh, ULONG n, ULONG r, ULONG g, ULONG b, ULONG a)
{
    sh->con[n] = (a << 24) | (r << 16) | (g << 8) | b;
}

/* _mesa_FragmentOpXATI's bookkeeping */
static void ShOp(struct Shader *sh, ULONG optype, ULONG op, ULONG dst, ULONG mask, ULONG dmod,
                 struct AfsArg a1, struct AfsArg a2, struct AfsArg a3)
{
    ULONG p = sh->pass;
    struct AfsInst *in;

    if (optype == 0 || sh->last_optype == optype || sh->ninst[p] == 0)
        sh->ninst[p]++;
    in = &sh->inst[p][sh->ninst[p] - 1];
    in->op[optype] = op;
    in->src[optype][0] = a1;
    in->src[optype][1] = a2;
    in->src[optype][2] = a3;
    in->dst[optype] = dst;
    in->mask[optype] = (optype == 1) ? 8 : (mask == GL_NONE ? 7 : mask);
    in->dmod[optype] = dmod;
    sh->last_optype = optype;
}

static void C1(struct Shader *sh, ULONG op, ULONG dst, ULONG mask, ULONG dmod, struct AfsArg a1)
{
    ShOp(sh, 0, op, dst, mask, dmod, a1, NO, NO);
}

static void C2(struct Shader *sh, ULONG op, ULONG dst, ULONG mask, ULONG dmod, struct AfsArg a1,
               struct AfsArg a2)
{
    ShOp(sh, 0, op, dst, mask, dmod, a1, a2, NO);
}

static void C3(struct Shader *sh, ULONG op, ULONG dst, ULONG mask, ULONG dmod, struct AfsArg a1,
               struct AfsArg a2, struct AfsArg a3)
{
    ShOp(sh, 0, op, dst, mask, dmod, a1, a2, a3);
}

static void A1(struct Shader *sh, ULONG op, ULONG dst, ULONG dmod, struct AfsArg a1)
{
    ShOp(sh, 1, op, dst, 0, dmod, a1, NO, NO);
}

static void A2(struct Shader *sh, ULONG op, ULONG dst, ULONG dmod, struct AfsArg a1, struct AfsArg a2)
{
    ShOp(sh, 1, op, dst, 0, dmod, a1, a2, NO);
}

static void A3(struct Shader *sh, ULONG op, ULONG dst, ULONG dmod, struct AfsArg a1, struct AfsArg a2,
               struct AfsArg a3)
{
    ShOp(sh, 1, op, dst, 0, dmod, a1, a2, a3);
}

/* r200SetFragShaderArg: w = the instruction's four words (CBLEND, CBLEND2,
 * ABLEND, ABLEND2) */
static void SetArg(unsigned long *w, ULONG optype, const struct AfsArg *a, ULONG pos, ULONG *tfactor)
{
    ULONG reg0 = 0;
    ULONG reg2 = 0;
    ULONG odd = 0;

    switch (a->rep)
    {
        case GL_RED:
            reg2 |= (ULONG) R200_TXC_REPL_RED << (R200_TXC_REPL_ARG_A_SHIFT + 2 * pos);
            if (optype)
                odd = 1;
            break;
        case GL_GREEN:
            reg2 |= (ULONG) R200_TXC_REPL_GREEN << (R200_TXC_REPL_ARG_A_SHIFT + 2 * pos);
            if (optype)
                odd = 1;
            break;
        case GL_BLUE:
            if (!optype)
                reg2 |= (ULONG) R200_TXC_REPL_BLUE << (R200_TXC_REPL_ARG_A_SHIFT + 2 * pos);
            else
                odd = 1;
            break;
        case GL_ALPHA:
            if (!optype)
                odd = 1;
            break;
    }
    if (a->index >= GREG(0) && a->index <= GREG(5))
        reg0 |= ((a->index - GREG(0)) * 2 + 10 + odd) << (5 * pos);
    else if (a->index >= GCON(0) && a->index <= GCON(7))
    {
        if (*tfactor == 0 || a->index == *tfactor)
        {
            reg0 |= (R200_TXC_ARG_A_TFACTOR_COLOR + odd) << (5 * pos);
            reg2 |= (a->index - GCON(0)) << R200_TXC_TFACTOR_SEL_SHIFT;
            *tfactor = a->index;
        }
        else
        {
            reg0 |= (R200_TXC_ARG_A_TFACTOR1_COLOR + odd) << (5 * pos);
            reg2 |= (a->index - GCON(0)) << R200_TXC_TFACTOR1_SEL_SHIFT;
        }
    }
    else if (a->index == GPRIMARY)
        reg0 |= (R200_TXC_ARG_A_DIFFUSE_COLOR + odd) << (5 * pos);
    else if (a->index == GSECONDARY)
        reg0 |= (R200_TXC_ARG_A_SPECULAR_COLOR + odd) << (5 * pos);
    else if (a->index == GL_ONE)
        reg0 |= (ULONG) R200_TXC_COMP_ARG_A << (4 * pos);
    if (a->mod & M_COMP)
        reg0 ^= (ULONG) R200_TXC_COMP_ARG_A << (4 * pos);
    if (a->mod & M_BIAS)
        reg0 |= (ULONG) R200_TXC_BIAS_ARG_A << (4 * pos);
    if (a->mod & M_2X)
        reg0 |= (ULONG) R200_TXC_SCALE_ARG_A << (4 * pos);
    if (a->mod & M_NEG)
        reg0 ^= (ULONG) R200_TXC_NEG_ARG_A << (4 * pos);
    w[optype * 2] |= reg0;
    w[optype * 2 + 1] |= reg2;
}

static const ULONG DstMask[9] = {
    R200_TXC_OUTPUT_MASK_RGB, R200_TXC_OUTPUT_MASK_R, R200_TXC_OUTPUT_MASK_G, R200_TXC_OUTPUT_MASK_RG,
    R200_TXC_OUTPUT_MASK_B, R200_TXC_OUTPUT_MASK_RB, R200_TXC_OUTPUT_MASK_GB, R200_TXC_OUTPUT_MASK_RGB,
    R200_TXC_OUTPUT_MASK_RGB
};

static int Plain(ULONG swizzle)
{
    return swizzle == STR || swizzle == STQ;
}

/* r200UpdateFSArith, r200UpdateFSRouting and r200UpdateFSConstants into sh->img */
static void ShEnd(struct Shader *sh)
{
    struct R2AfsImage *im = &sh->img;
    ULONG passes = sh->pass + 1;
    ULONG p, pc, optype, tf, u, last, multi, fmt, fmtx, coord, dstreg;
    unsigned long *w;
    struct AfsInst *in;
    const struct AfsSetup *su;

    memset(im, 0, sizeof(*im));
    im->passes = passes;
    im->ninst[0] = sh->ninst[0];
    im->ninst[1] = sh->ninst[1];
    for (p = 0; p < passes; p++)
        for (pc = 0; pc < sh->ninst[p]; pc++)
        {
            w = im->blend[p][pc];
            in = &sh->inst[p][pc];
            for (optype = 0; optype < 2; optype++)
            {
                tf = 0;
                switch (in->op[optype])
                {
                    case SUB:
                        w[optype * 2] |= R200_TXC_NEG_ARG_C;
                        /* fall through */
                    case ADD:
                        SetArg(w, optype, &in->src[optype][0], 1, &tf);
                        SetArg(w, optype, &in->src[optype][1], 2, &tf);
                        w[optype * 2] |= R200_TXC_COMP_ARG_A | R200_TXC_OP_MADD;
                        break;
                    case MOV:
                        SetArg(w, optype, &in->src[optype][0], 2, &tf);
                        w[optype * 2] |= R200_TXC_OP_MADD;
                        break;
                    case MAD:
                        SetArg(w, optype, &in->src[optype][2], 2, &tf);
                        /* fall through */
                    case MUL:
                        SetArg(w, optype, &in->src[optype][0], 0, &tf);
                        SetArg(w, optype, &in->src[optype][1], 1, &tf);
                        w[optype * 2] |= R200_TXC_OP_MADD;
                        break;
                    case LERP:
                        SetArg(w, optype, &in->src[optype][0], 2, &tf);
                        SetArg(w, optype, &in->src[optype][1], 1, &tf);
                        SetArg(w, optype, &in->src[optype][2], 0, &tf);
                        w[optype * 2] |= R200_TXC_OP_LERP;
                        break;
                    case CND:
                    case CND0:
                        SetArg(w, optype, &in->src[optype][0], 0, &tf);
                        SetArg(w, optype, &in->src[optype][1], 1, &tf);
                        SetArg(w, optype, &in->src[optype][2], 2, &tf);
                        w[optype * 2] |= (in->op[optype] == CND) ? R200_TXC_OP_CONDITIONAL : R200_TXC_OP_CND0;
                        break;
                    case DOT2_ADD:
                        if (optype)
                            w[3] |= R200_TXA_DOT_ALPHA;
                        else
                        {
                            SetArg(w, 0, &in->src[0][0], 0, &tf);
                            SetArg(w, 0, &in->src[0][1], 1, &tf);
                            SetArg(w, 0, &in->src[0][2], 2, &tf);
                            w[0] |= R200_TXC_OP_DOT2_ADD;
                        }
                        break;
                    case DOT3:
                        if (optype)
                            w[3] |= R200_TXA_DOT_ALPHA;
                        else
                        {
                            SetArg(w, 0, &in->src[0][0], 0, &tf);
                            SetArg(w, 0, &in->src[0][1], 1, &tf);
                            w[0] |= R200_TXC_OP_DOT3;
                        }
                        break;
                    case DOT4:
                        if (optype)
                            w[3] |= R200_TXA_DOT_ALPHA;
                        else
                        {
                            SetArg(w, 0, &in->src[0][0], 0, &tf);
                            SetArg(w, 0, &in->src[0][1], 1, &tf);
                            SetArg(w, 1, &in->src[0][0], 0, &tf);
                            SetArg(w, 1, &in->src[0][1], 1, &tf);
                            w[0] |= R200_TXC_OP_DOT4;
                        }
                        break;
                }
                if (in->dst[optype])
                {
                    dstreg = in->dst[optype] - GREG(0);
                    w[optype * 2 + 1] |= (dstreg + 1) << R200_TXC_OUTPUT_REG_SHIFT;
                    w[optype * 2 + 1] |= DstMask[in->mask[optype]];
                    if ((in->dmod[optype] & D_SAT)
                        || (pc == sh->ninst[p] - 1 && (p == 1 || passes == 1)))
                        w[optype * 2 + 1] |= R200_TXC_CLAMP_0_1;
                    else
                        w[optype * 2 + 1] |= R200_TXC_CLAMP_8_8;
                    switch (in->dmod[optype] & ~D_SAT)
                    {
                        case D_2X: w[optype * 2 + 1] |= R200_TXC_SCALE_2X; break;
                        case D_4X: w[optype * 2 + 1] |= R200_TXC_SCALE_4X; break;
                        case D_8X: w[optype * 2 + 1] |= R200_TXC_SCALE_8X; break;
                        case D_HALF: w[optype * 2 + 1] |= R200_TXC_SCALE_INV2; break;
                        case D_QUARTER: w[optype * 2 + 1] |= R200_TXC_SCALE_INV4; break;
                        case D_EIGHTH: w[optype * 2 + 1] |= R200_TXC_SCALE_INV8; break;
                    }
                }
            }
        }
    /* routing: the third coordinate r or q per coordinate set (swizzlerq) */
    for (p = 0; p < passes; p++)
        for (u = 0; u < 6; u++)
        {
            su = &sh->setup[p][u];
            if (su->op && su->src <= GTEX(7) && (su->swizzle == STR || su->swizzle == STR_DR))
                im->stq_d3d |= 1UL << (su->src - GTEX(0));
            if (su->op == SETUP_SAMPLE)
                im->samples |= 1UL << u;
        }
    last = sh->ninst[passes - 1];
    im->pp_cntl = (last == 8) ? 0xffUL << (R200_TEX_BLEND_0_ENABLE_SHIFT - 1)
                              : (0xffUL >> (8 - last)) << R200_TEX_BLEND_0_ENABLE_SHIFT;
    if (passes == 1)
    {
        for (u = 0; u < 6; u++)
        {
            su = &sh->setup[0][u];
            if (!su->op)
                continue;
            fmt = (su->src - GTEX(0)) << R200_TXFORMAT_ST_ROUTE_SHIFT;
            if (su->op == SETUP_PASS)
            {
                fmt |= R200_TXFORMAT_LOOKUP_DISABLE;
                fmtx = Plain(su->swizzle) ? R200_TEXCOORD_VOLUME : R200_TEXCOORD_PROJ;
                im->pp_cntl |= R_TEX_0_ENABLE << u;
            }
            else
                fmtx = Plain(su->swizzle) ? R200_TEXCOORD_NONPROJ : R200_TEXCOORD_PROJ;
            im->txformat[u] = fmt;
            im->txformat_x[u] = fmtx;
            if (sh->bound & (1UL << u))
                im->pp_cntl |= R_TEX_0_ENABLE << u;
        }
    }
    else
    {
        im->pp_cntl |= R200_MULTI_PASS_ENABLE;
        im->pp_cntl_x |= (0xffUL >> (8 - sh->ninst[0])) << R200_PPX_FPS_INST0_ENABLE_SHIFT;
        for (u = 0; u < 6; u++)
        {
            su = &sh->setup[0][u];
            multi = 0;
            if (su->op)
            {
                multi |= (su->src - GTEX(0)) << R200_PASS1_ST_ROUTE_SHIFT;
                if (su->op == SETUP_PASS)
                {
                    multi |= R200_PASS1_TXFORMAT_LOOKUP_DISABLE;
                    multi |= Plain(su->swizzle) ? R200_PASS1_TEXCOORD_VOLUME : R200_PASS1_TEXCOORD_PROJ;
                    im->pp_cntl_x |= R200_PPX_TEX_0_ENABLE << u;
                }
                else
                    multi |= Plain(su->swizzle) ? R200_PASS1_TEXCOORD_NONPROJ : R200_PASS1_TEXCOORD_PROJ;
                if (sh->bound & (1UL << u))
                    im->pp_cntl_x |= R200_PPX_TEX_0_ENABLE << u;
            }
            im->txmulti[u] = multi;
        }
        for (u = 0; u < 6; u++)
        {
            su = &sh->setup[1][u];
            if (!su->op)
                continue;
            coord = su->src;
            fmt = 0;
            fmtx = 0;
            if (su->op == SETUP_PASS)
            {
                fmt |= R200_TXFORMAT_LOOKUP_DISABLE;
                fmtx |= R200_TEXCOORD_VOLUME;
                fmtx |= Plain(su->swizzle) ? R200_TEXCOORD_VOLUME : R200_TEXCOORD_PROJ;
                im->pp_cntl |= R_TEX_0_ENABLE << u;
            }
            else
                fmtx |= Plain(su->swizzle) ? R200_TEXCOORD_NONPROJ : R200_TEXCOORD_PROJ;
            if (coord >= GREG(0))
            {
                im->txmulti[u] |= (coord - GREG(0) + 2) << R200_PASS2_COORDS_REG_SHIFT;
                im->pp_cntl_x |= 1UL << (R200_PPX_OUTPUT_REG_0_SHIFT + coord - GREG(0));
            }
            else
                fmt |= (coord - GTEX(0)) << R200_TXFORMAT_ST_ROUTE_SHIFT;
            im->txformat[u] = fmt;
            im->txformat_x[u] = fmtx;
            if (sh->bound & (1UL << u))
                im->pp_cntl |= R_TEX_0_ENABLE << u;
        }
    }
    for (u = 0; u < R2AFS_CONSTS; u++)
        im->tfactor[u] = sh->con[u];        /* unsigned long: 64 bits on the host */
}

/* --- Single fragments ------------------------------------------------------------ */

#define FTEX_GPU    0x1000UL

static ULONG fvram[0x4000];             /* 64 KB of video RAM at GPU address 0 */
static struct Sim fsim;
static struct SimFragIn fin;
static struct SimFragOut fout;

static const ULONG K0[4] = { 51, 102, 153, 204 };       /* r g b a bytes */
static const ULONG K1[4] = { 255, 128, 0, 64 };
static const ULONG K2[4] = { 10, 200, 90, 128 };
static const ULONG K3[4] = { 30, 60, 90, 120 };
static const ULONG K5[4] = { 250, 5, 100, 160 };
static const ULONG K6[4] = { 0, 0, 0, 77 };
static const ULONG K7[4] = { 0, 0, 0, 230 };

static double B(ULONG b)
{
    return (double) b / 255.0;
}

/* unit u's 2 x 2 ARGB8888 texture: texel (x, y), distinct everywhere */
static ULONG TexelVal(ULONG u, ULONG x, ULONG y)
{
    return ((0x30UL + 0x20UL * u) << 24) | ((0x10UL + 0x60UL * x + 0x08UL * u) << 16)
         | ((0x20UL + 0x50UL * y + 0x04UL * u) << 8) | (0x40UL + 0x10UL * u + 0x30UL * x + 0x0cUL * y);
}

static double TexelCh(ULONG u, ULONG x, ULONG y, int ch)
{
    ULONG v = TexelVal(u, x, y);
    static const int sh[4] = { 16, 8, 0, 24 };

    return B((v >> sh[ch]) & 255);
}

static void SetReg(ULONG reg, ULONG v)
{
    fsim.reg[reg >> 2] = v;
}

static ULONG GetReg(ULONG reg)
{
    return fsim.reg[reg >> 2];
}

static void FragFresh(void)
{
    ULONG u, x, y;

    memset(fvram, 0, sizeof(fvram));
    Sim_Init(&fsim, fvram, 0, sizeof(fvram), 0, 0);
    for (u = 0; u < 6; u++)
    {
        SetReg(R_PP_TXFILTER_0 + u * R_PP_TXUNIT_STRIDE, 0);       /* nearest, wrap */
        SetReg(R_PP_TXFORMAT_0 + u * R_PP_TXUNIT_STRIDE, R_TXFORMAT_ARGB8888 | R_TXFORMAT_ALPHA_IN_MAP
               | (1UL << R_TXFORMAT_WIDTH_SHIFT) | (1UL << R_TXFORMAT_HEIGHT_SHIFT));
        SetReg(R_PP_TXOFFSET_0 + u * R_PP_TXOFFSET_STRIDE, FTEX_GPU + u * 0x100);
        for (y = 0; y < 2; y++)
            for (x = 0; x < 2; x++)
                fvram[(FTEX_GPU + u * 0x100 + y * 32 + x * 4) / 4] = TexelVal(u, x, y);
    }
    memset(&fin, 0, sizeof(fin));
    fin.col[0] = 0.25f; fin.col[1] = 0.5f; fin.col[2] = 0.75f; fin.col[3] = 0.125f;
    fin.spec[0] = 0.9f; fin.spec[1] = 0.1f; fin.spec[2] = 0.3f; fin.spec[3] = 0.7f;
}

static void Consts(struct Shader *sh)
{
    ShConst(sh, 0, K0[0], K0[1], K0[2], K0[3]);
    ShConst(sh, 1, K1[0], K1[1], K1[2], K1[3]);
    ShConst(sh, 2, K2[0], K2[1], K2[2], K2[3]);
    ShConst(sh, 3, K3[0], K3[1], K3[2], K3[3]);
    ShConst(sh, 5, K5[0], K5[1], K5[2], K5[3]);
    ShConst(sh, 6, K6[0], K6[1], K6[2], K6[3]);
    ShConst(sh, 7, K7[0], K7[1], K7[2], K7[3]);
}

/* the last instruction: R5 = 0 (Mesa clamps the last one to [0, 1]; the
 * results under test sit in earlier ones, clamped to [-8, 8]) */
static void Tail(struct Shader *sh)
{
    C1(sh, MOV, GREG(5), GL_NONE, 0, X(GL_ZERO));
    A1(sh, MOV, GREG(5), 0, X(GL_ZERO));
}

static void Run(struct Shader *sh, ULONG want_unsupported)
{
    ShEnd(sh);
    CHECK_INT(Sim_LoadAfs(&fsim, &sh->img), 0);
    fsim.unsupported = 0;
    Sim_Shade(&fsim, &fin, &fout);
    if (want_unsupported)
        CHECK(fsim.unsupported != 0);
    else
        CHECK_INT(fsim.unsupported, 0);
}

static void CheckF(int line, const char *what, int ch, float got, double want)
{
    tk_run++;
    if (!(fabs((double) got - want) <= 1e-5))
    {
        tk_fail++;
        printf("FAIL %s:%d: %s[%d] = %.7f, want %.7f\n", __FILE__, line, what, ch, (double) got, want);
    }
}

/* register v's rgb (a < -99: alpha not checked) */
static void CheckV(int line, const char *what, const float *v, double r, double g, double b, double a)
{
    CheckF(line, what, 0, v[0], r);
    CheckF(line, what, 1, v[1], g);
    CheckF(line, what, 2, v[2], b);
    if (a > -99.0)
        CheckF(line, what, 3, v[3], a);
}

#define CHECK_V(v, r, g, b, a) CheckV(__LINE__, #v, (v), (r), (g), (b), (a))
#define NOA (-100.0)

/* --- Per operation ---------------------------------------------------------------- */

static void test_ops(void)
{
    struct Shader sh;
    double c0[4], c1[4], col[4], d;
    int k;

    FragFresh();
    for (k = 0; k < 4; k++)
    {
        c0[k] = B(K0[k]);
        c1[k] = B(K1[k]);
        col[k] = fin.col[k];
    }

    /* MOV */
    ShBegin(&sh); Consts(&sh);
    C1(&sh, MOV, GREG(1), GL_NONE, 0, X(GCON(0)));
    A1(&sh, MOV, GREG(1), 0, X(GCON(0)));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c0[0], c0[1], c0[2], c0[3]);
    CHECK_V(fout.reg[5], 0, 0, 0, 0);
    CHECK_V(fout.out, 0, 0, 0, 0);                      /* R0: never written */

    /* ADD: past 1, as [-8, 8] keeps it */
    ShBegin(&sh); Consts(&sh);
    C2(&sh, ADD, GREG(1), GL_NONE, 0, X(GCON(0)), X(GCON(1)));
    A2(&sh, ADD, GREG(1), 0, X(GCON(0)), X(GCON(1)));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c0[0] + c1[0], c0[1] + c1[1], c0[2] + c1[2], c0[3] + c1[3]);

    /* SUB: below 0 */
    ShBegin(&sh); Consts(&sh);
    C2(&sh, SUB, GREG(1), GL_NONE, 0, X(GCON(0)), X(GCON(1)));
    A2(&sh, SUB, GREG(1), 0, X(GCON(0)), X(GCON(1)));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c0[0] - c1[0], c0[1] - c1[1], c0[2] - c1[2], c0[3] - c1[3]);
    /* ADD of a negated argument (NEG on C). Not SUB of one: Mesa sets SUB's
     * NEG_ARG_C in the word and r200SetFragShaderArg XORs the argument's
     * NEGATE into a local word it then ORs in -- SUB(a, -b) comes out
     * a - b there, not the spec's a + b (fshader.c must toggle instead) */
    ShBegin(&sh); Consts(&sh);
    C2(&sh, ADD, GREG(1), GL_NONE, 0, X(GCON(0)), Ar(GCON(1), GL_NONE, M_NEG));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c0[0] - c1[0], c0[1] - c1[1], c0[2] - c1[2], NOA);

    /* MUL */
    ShBegin(&sh); Consts(&sh);
    C2(&sh, MUL, GREG(1), GL_NONE, 0, X(GCON(0)), X(GCON(1)));
    A2(&sh, MUL, GREG(1), 0, X(GCON(0)), X(GCON(1)));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c0[0] * c1[0], c0[1] * c1[1], c0[2] * c1[2], c0[3] * c1[3]);

    /* MAD (two constants and the primary colour) */
    ShBegin(&sh); Consts(&sh);
    C3(&sh, MAD, GREG(1), GL_NONE, 0, X(GCON(0)), X(GCON(1)), X(GPRIMARY));
    A3(&sh, MAD, GREG(1), 0, X(GCON(0)), X(GCON(1)), X(GPRIMARY));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c0[0] * c1[0] + col[0], c0[1] * c1[1] + col[1], c0[2] * c1[2] + col[2],
            c0[3] * c1[3] + col[3]);

    /* LERP: a1 a2 + (1 - a1) a3 */
    ShBegin(&sh); Consts(&sh);
    C3(&sh, LERP, GREG(1), GL_NONE, 0, X(GCON(1)), X(GCON(0)), X(GPRIMARY));
    A3(&sh, LERP, GREG(1), 0, X(GCON(1)), X(GCON(0)), X(GPRIMARY));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c1[0] * c0[0] + (1 - c1[0]) * col[0], c1[1] * c0[1] + (1 - c1[1]) * col[1],
            c1[2] * c0[2] + (1 - c1[2]) * col[2], c1[3] * c0[3] + (1 - c1[3]) * col[3]);

    /* CND: a3 > 0.5 ? a1 : a2 -- the primary colour (0.25, 0.5, 0.75, 0.125):
     * green sits on 0.5 exactly, which is not greater */
    ShBegin(&sh); Consts(&sh);
    C3(&sh, CND, GREG(1), GL_NONE, 0, X(GCON(0)), X(GCON(1)), X(GPRIMARY));
    A3(&sh, CND, GREG(1), 0, X(GCON(0)), X(GCON(1)), X(GPRIMARY));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c1[0], c1[1], c0[2], c1[3]);
    /* ONE biased is 0.5: not greater either; the alpha 0.75 is */
    ShBegin(&sh); Consts(&sh);
    C3(&sh, CND, GREG(1), GL_NONE, 0, X(GCON(0)), X(GCON(1)), Ar(GL_ONE, GL_NONE, M_BIAS));
    A3(&sh, CND, GREG(1), 0, X(GCON(0)), X(GCON(1)), Ar(GPRIMARY, GL_BLUE, 0));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c1[0], c1[1], c1[2], c0[3]);

    /* CND0: a3 >= 0 ? a1 : a2 -- the primary colour biased (-0.25, 0, 0.25,
     * -0.375): green on 0 exactly, which counts */
    ShBegin(&sh); Consts(&sh);
    C3(&sh, CND0, GREG(1), GL_NONE, 0, X(GCON(0)), X(GCON(1)), Ar(GPRIMARY, GL_NONE, M_BIAS));
    A3(&sh, CND0, GREG(1), 0, X(GCON(0)), X(GCON(1)), Ar(GPRIMARY, GL_NONE, M_BIAS));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c1[0], c0[1], c0[2], c1[3]);
    ShBegin(&sh); Consts(&sh);
    C3(&sh, CND0, GREG(1), GL_NONE, 0, X(GCON(0)), X(GCON(1)), X(GL_ZERO));
    A3(&sh, CND0, GREG(1), 0, X(GCON(0)), X(GCON(1)), Ar(GL_ZERO, GL_NONE, M_NEG));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c0[0], c0[1], c0[2], c0[3]);      /* -0 >= 0 too */

    /* DOT3, the alpha taking the colour's result */
    ShBegin(&sh); Consts(&sh);
    C2(&sh, DOT3, GREG(1), GL_NONE, 0, X(GCON(0)), X(GCON(1)));
    A2(&sh, DOT3, GREG(1), 0, X(GCON(0)), X(GCON(1)));
    Tail(&sh);
    Run(&sh, 0);
    d = c0[0] * c1[0] + c0[1] * c1[1] + c0[2] * c1[2];
    CHECK_V(fout.reg[1], d, d, d, d);
    CHECK(sh.img.blend[0][0][3] & R200_TXA_DOT_ALPHA);
    /* without the alpha DOT3 the alpha half does its own thing */
    ShBegin(&sh); Consts(&sh);
    C2(&sh, DOT3, GREG(1), GL_NONE, 0, X(GCON(0)), X(GCON(1)));
    A1(&sh, MOV, GREG(1), 0, X(GCON(1)));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], d, d, d, c1[3]);

    /* DOT4: the alpha products from the alpha half's arguments */
    ShBegin(&sh); Consts(&sh);
    C2(&sh, DOT4, GREG(1), GL_NONE, 0, X(GCON(0)), X(GCON(1)));
    A2(&sh, DOT4, GREG(1), 0, X(GCON(0)), X(GCON(1)));
    Tail(&sh);
    Run(&sh, 0);
    d = c0[0] * c1[0] + c0[1] * c1[1] + c0[2] * c1[2] + c0[3] * c1[3];
    CHECK_V(fout.reg[1], d, d, d, d);
    /* DOT4 of a register and the primary colour, 2x-biased (signed vectors) */
    ShBegin(&sh); Consts(&sh);
    C1(&sh, MOV, GREG(2), GL_NONE, 0, X(GCON(0)));
    A1(&sh, MOV, GREG(2), 0, X(GCON(0)));
    C2(&sh, DOT4, GREG(1), GL_NONE, 0, Ar(GREG(2), GL_NONE, M_BIAS | M_2X), Ar(GPRIMARY, GL_NONE, M_BIAS | M_2X));
    A2(&sh, DOT4, GREG(1), 0, X(GL_ZERO), X(GL_ZERO));
    Tail(&sh);
    Run(&sh, 0);
    d = 0;
    for (k = 0; k < 4; k++)
        d += (c0[k] - 0.5) * 2 * (col[k] - 0.5) * 2;
    CHECK_V(fout.reg[1], d, d, d, d);

    /* DOT2_ADD: a1.r a2.r + a1.g a2.g + a3.b */
    ShBegin(&sh); Consts(&sh);
    C3(&sh, DOT2_ADD, GREG(1), GL_NONE, 0, X(GCON(0)), X(GCON(1)), X(GPRIMARY));
    A3(&sh, DOT2_ADD, GREG(1), 0, X(GCON(0)), X(GCON(1)), X(GPRIMARY));
    Tail(&sh);
    Run(&sh, 0);
    d = c0[0] * c1[0] + c0[1] * c1[1] + col[2];
    CHECK_V(fout.reg[1], d, d, d, d);
}

static void test_arg_mods_and_sources(void)
{
    struct Shader sh;
    double c0[4];
    int k;

    FragFresh();
    for (k = 0; k < 4; k++)
        c0[k] = B(K0[k]);
    ShBegin(&sh); Consts(&sh);
    C1(&sh, MOV, GREG(1), GL_NONE, 0, Ar(GCON(0), GL_NONE, M_COMP));
    A1(&sh, MOV, GREG(1), 0, Ar(GCON(0), GL_NONE, M_COMP));
    C1(&sh, MOV, GREG(2), GL_NONE, 0, Ar(GCON(0), GL_NONE, M_BIAS));
    A1(&sh, MOV, GREG(2), 0, Ar(GCON(0), GL_NONE, M_BIAS));
    C1(&sh, MOV, GREG(3), GL_NONE, 0, Ar(GCON(0), GL_NONE, M_2X));
    A1(&sh, MOV, GREG(3), 0, Ar(GCON(0), GL_NONE, M_2X));
    C1(&sh, MOV, GREG(4), GL_NONE, 0, Ar(GCON(0), GL_NONE, M_NEG));
    A1(&sh, MOV, GREG(4), 0, Ar(GCON(0), GL_NONE, M_NEG));
    /* all four: -(2 ((1 - x) - 0.5)), the spec's order */
    C1(&sh, MOV, GREG(0), GL_NONE, 0, Ar(GCON(0), GL_NONE, M_COMP | M_BIAS | M_2X | M_NEG));
    A1(&sh, MOV, GREG(0), 0, Ar(GCON(0), GL_NONE, M_COMP | M_BIAS | M_2X | M_NEG));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], 1 - c0[0], 1 - c0[1], 1 - c0[2], 1 - c0[3]);
    CHECK_V(fout.reg[2], c0[0] - 0.5, c0[1] - 0.5, c0[2] - 0.5, c0[3] - 0.5);
    CHECK_V(fout.reg[3], 2 * c0[0], 2 * c0[1], 2 * c0[2], 2 * c0[3]);
    CHECK_V(fout.reg[4], -c0[0], -c0[1], -c0[2], -c0[3]);
    CHECK_V(fout.reg[0], -(2 * ((1 - c0[0]) - 0.5)), -(2 * ((1 - c0[1]) - 0.5)),
            -(2 * ((1 - c0[2]) - 0.5)), -(2 * ((1 - c0[3]) - 0.5)));
    /* bias then scale, not the other way: 2 (x - 0.5) */
    ShBegin(&sh); Consts(&sh);
    C1(&sh, MOV, GREG(1), GL_NONE, 0, Ar(GCON(0), GL_NONE, M_BIAS | M_2X));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], 2 * (c0[0] - 0.5), 2 * (c0[1] - 0.5), 2 * (c0[2] - 0.5), NOA);

    /* the constant sources: ONE (zero complemented), ZERO, and their modifiers */
    ShBegin(&sh); Consts(&sh);
    C1(&sh, MOV, GREG(1), GL_NONE, 0, X(GL_ONE));
    A1(&sh, MOV, GREG(1), 0, X(GL_ONE));
    C1(&sh, MOV, GREG(2), GL_NONE, 0, Ar(GL_ONE, GL_NONE, M_COMP));
    A1(&sh, MOV, GREG(2), 0, Ar(GL_ZERO, GL_NONE, M_COMP));
    C1(&sh, MOV, GREG(3), GL_NONE, 0, Ar(GL_ONE, GL_NONE, M_NEG));
    A1(&sh, MOV, GREG(3), 0, Ar(GL_ONE, GL_NONE, M_BIAS));
    C1(&sh, MOV, GREG(4), GL_NONE, 0, Ar(GL_ZERO, GL_NONE, M_COMP | M_2X));
    A1(&sh, MOV, GREG(4), 0, Ar(GL_ZERO, GL_NONE, M_BIAS | M_NEG));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], 1, 1, 1, 1);
    CHECK_V(fout.reg[2], 0, 0, 0, 1);
    CHECK_V(fout.reg[3], -1, -1, -1, 0.5);
    CHECK_V(fout.reg[4], 2, 2, 2, 0.5);

    /* the interpolated colours; the secondary's alpha is no source (the
     * spec), its blue and red are */
    ShBegin(&sh); Consts(&sh);
    C1(&sh, MOV, GREG(1), GL_NONE, 0, X(GPRIMARY));
    A1(&sh, MOV, GREG(1), 0, X(GPRIMARY));
    C1(&sh, MOV, GREG(2), GL_NONE, 0, X(GSECONDARY));
    A1(&sh, MOV, GREG(2), 0, Ar(GSECONDARY, GL_BLUE, 0));
    C1(&sh, MOV, GREG(3), GL_NONE, 0, Ar(GSECONDARY, GL_GREEN, 0));
    A1(&sh, MOV, GREG(3), 0, Ar(GSECONDARY, GL_RED, 0));
    C1(&sh, MOV, GREG(4), GL_NONE, 0, Ar(GPRIMARY, GL_ALPHA, 0));
    A1(&sh, MOV, GREG(4), 0, Ar(GPRIMARY, GL_GREEN, 0));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], fin.col[0], fin.col[1], fin.col[2], fin.col[3]);
    CHECK_V(fout.reg[2], fin.spec[0], fin.spec[1], fin.spec[2], fin.spec[2]);
    CHECK_V(fout.reg[3], fin.spec[1], fin.spec[1], fin.spec[1], fin.spec[0]);
    CHECK_V(fout.reg[4], fin.col[3], fin.col[3], fin.col[3], fin.col[1]);
}

static void test_replicate(void)
{
    struct Shader sh;
    double c0[4], t[4];
    int k;

    FragFresh();
    for (k = 0; k < 4; k++)
        c0[k] = B(K0[k]);
    ShBegin(&sh); Consts(&sh);
    C1(&sh, MOV, GREG(1), GL_NONE, 0, Ar(GCON(0), GL_RED, 0));
    A1(&sh, MOV, GREG(1), 0, Ar(GCON(0), GL_RED, 0));
    C1(&sh, MOV, GREG(2), GL_NONE, 0, Ar(GCON(0), GL_GREEN, 0));
    A1(&sh, MOV, GREG(2), 0, Ar(GCON(0), GL_GREEN, 0));
    C1(&sh, MOV, GREG(3), GL_NONE, 0, Ar(GCON(0), GL_BLUE, 0));
    A1(&sh, MOV, GREG(3), 0, Ar(GCON(0), GL_BLUE, 0));
    C1(&sh, MOV, GREG(4), GL_NONE, 0, Ar(GCON(0), GL_ALPHA, 0));
    A1(&sh, MOV, GREG(4), 0, Ar(GCON(0), GL_ALPHA, 0));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c0[0], c0[0], c0[0], c0[0]);
    CHECK_V(fout.reg[2], c0[1], c0[1], c0[1], c0[1]);
    CHECK_V(fout.reg[3], c0[2], c0[2], c0[2], c0[2]);
    CHECK_V(fout.reg[4], c0[3], c0[3], c0[3], c0[3]);
    /* replication of a register (a texel), with a modifier after it */
    fin.st[0][0] = 0.75f;
    fin.st[0][1] = 0.25f;
    for (k = 0; k < 4; k++)
        t[k] = TexelCh(0, 1, 0, k);
    ShBegin(&sh); Consts(&sh);
    ShSample(&sh, GREG(0), GTEX(0), STR);
    C1(&sh, MOV, GREG(1), GL_NONE, 0, Ar(GREG(0), GL_GREEN, M_COMP));
    A1(&sh, MOV, GREG(1), 0, Ar(GREG(0), GL_BLUE, M_2X));
    C1(&sh, MOV, GREG(2), GL_NONE, 0, Ar(GREG(0), GL_ALPHA, M_NEG));
    A1(&sh, MOV, GREG(2), 0, Ar(GREG(0), GL_RED, 0));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], 1 - t[1], 1 - t[1], 1 - t[1], 2 * t[2]);
    CHECK_V(fout.reg[2], -t[3], -t[3], -t[3], t[0]);
}

static void test_dst_mods(void)
{
    struct Shader sh;
    double c0[4];
    int k;

    FragFresh();
    for (k = 0; k < 4; k++)
        c0[k] = B(K0[k]);
    ShBegin(&sh); Consts(&sh);
    C1(&sh, MOV, GREG(1), GL_NONE, D_2X, X(GCON(0)));
    A1(&sh, MOV, GREG(1), D_2X, X(GCON(0)));
    C1(&sh, MOV, GREG(2), GL_NONE, D_4X, X(GCON(0)));
    A1(&sh, MOV, GREG(2), D_4X, X(GCON(0)));
    C1(&sh, MOV, GREG(3), GL_NONE, D_8X, X(GCON(0)));
    A1(&sh, MOV, GREG(3), D_8X, X(GCON(0)));
    C1(&sh, MOV, GREG(4), GL_NONE, D_HALF, X(GCON(0)));
    A1(&sh, MOV, GREG(4), D_HALF, X(GCON(0)));
    C1(&sh, MOV, GREG(0), GL_NONE, D_QUARTER, X(GCON(0)));
    A1(&sh, MOV, GREG(0), D_EIGHTH, X(GCON(0)));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], 2 * c0[0], 2 * c0[1], 2 * c0[2], 2 * c0[3]);
    CHECK_V(fout.reg[2], 4 * c0[0], 4 * c0[1], 4 * c0[2], 4 * c0[3]);
    CHECK_V(fout.reg[3], 8 * c0[0], 8 * c0[1], 8 * c0[2], 8 * c0[3]);
    CHECK_V(fout.reg[4], c0[0] / 2, c0[1] / 2, c0[2] / 2, c0[3] / 2);
    CHECK_V(fout.reg[0], c0[0] / 4, c0[1] / 4, c0[2] / 4, c0[3] / 8);
    /* saturate after the scale; [-8, 8] between instructions; [0, 1] on the last */
    ShBegin(&sh); Consts(&sh);
    C1(&sh, MOV, GREG(1), GL_NONE, D_4X | D_SAT, X(GCON(0)));
    A1(&sh, MOV, GREG(1), D_SAT, Ar(GCON(0), GL_NONE, M_NEG));
    C2(&sh, MUL, GREG(2), GL_NONE, D_8X, Ar(GL_ONE, GL_NONE, M_2X), Ar(GL_ONE, GL_NONE, M_2X));
    A2(&sh, MUL, GREG(2), D_8X, Ar(GL_ONE, GL_NONE, M_2X | M_NEG), Ar(GL_ONE, GL_NONE, M_2X));
    C1(&sh, MOV, GREG(3), GL_NONE, D_HALF, X(GREG(2)));           /* reads the clamped 8 */
    A1(&sh, MOV, GREG(3), D_HALF, X(GREG(2)));
    C1(&sh, MOV, GREG(0), GL_NONE, D_2X, X(GCON(0)));             /* the last: [0, 1] */
    A1(&sh, MOV, GREG(0), 0, Ar(GCON(0), GL_NONE, M_NEG));
    Run(&sh, 0);
    CHECK_V(fout.reg[1], 4 * c0[0], 1, 1, 0);
    CHECK_V(fout.reg[2], 8, 8, 8, -8);
    CHECK_V(fout.reg[3], 4, 4, 4, -4);
    CHECK_V(fout.out, 2 * c0[0], 2 * c0[1], 1, 0);
    CHECK_HEX(sh.img.blend[0][3][1] & R200_TXC_CLAMP_MASK, R200_TXC_CLAMP_0_1);
    CHECK_HEX(sh.img.blend[0][1][1] & R200_TXC_CLAMP_MASK, R200_TXC_CLAMP_8_8);
}

static void test_masks_and_outputs(void)
{
    struct Shader sh;
    static const ULONG masks[6] = {
        R2AFS_GL_RED_BIT_ATI, R2AFS_GL_GREEN_BIT_ATI, R2AFS_GL_BLUE_BIT_ATI,
        R2AFS_GL_RED_BIT_ATI | R2AFS_GL_GREEN_BIT_ATI, R2AFS_GL_RED_BIT_ATI | R2AFS_GL_BLUE_BIT_ATI,
        R2AFS_GL_GREEN_BIT_ATI | R2AFS_GL_BLUE_BIT_ATI
    };
    double c0[4], c1[4];
    ULONG u;
    int k;

    FragFresh();
    for (k = 0; k < 4; k++)
    {
        c0[k] = B(K0[k]);
        c1[k] = B(K1[k]);
    }
    /* every unit samples texel (0, 0) into its register (free setup), then
     * six masked writes of CON0 -- the last clamps, all within [0, 1] */
    ShBegin(&sh); Consts(&sh);
    for (u = 0; u < 6; u++)
    {
        ShSample(&sh, GREG(u), GTEX(u), STR);
        fin.st[u][0] = 0.25f;
        fin.st[u][1] = 0.25f;
    }
    for (u = 0; u < 6; u++)
        C1(&sh, MOV, GREG(u), masks[u], 0, X(GCON(0)));
    Run(&sh, 0);
    for (u = 0; u < 6; u++)
    {
        k = (int) u;
        CheckF(__LINE__, "masked red", k, fout.reg[u][0], (masks[u] & 1) ? c0[0] : TexelCh(u, 0, 0, 0));
        CheckF(__LINE__, "masked green", k, fout.reg[u][1], (masks[u] & 2) ? c0[1] : TexelCh(u, 0, 0, 1));
        CheckF(__LINE__, "masked blue", k, fout.reg[u][2], (masks[u] & 4) ? c0[2] : TexelCh(u, 0, 0, 2));
        CheckF(__LINE__, "alpha untouched", k, fout.reg[u][3], TexelCh(u, 0, 0, 3));
    }
    /* colour and alpha into different registers: each writes only its part */
    ShBegin(&sh); Consts(&sh);
    C1(&sh, MOV, GREG(3), GL_NONE, 0, X(GCON(0)));
    A1(&sh, MOV, GREG(4), 0, X(GCON(1)));
    Run(&sh, 0);
    CHECK_V(fout.reg[3], c0[0], c0[1], c0[2], 0);
    CHECK_V(fout.reg[4], 0, 0, 0, c1[3]);
    /* an alpha-only instruction, then a colour-only one: two instructions */
    ShBegin(&sh); Consts(&sh);
    A1(&sh, MOV, GREG(1), 0, X(GCON(0)));
    C1(&sh, MOV, GREG(1), GL_NONE, 0, X(GCON(1)));
    Run(&sh, 0);
    CHECK_INT(sh.img.ninst[0], 2);
    CHECK_V(fout.reg[1], c1[0], c1[1], c1[2], c0[3]);
}

/* Two different constants in one instruction (TFACTOR and TFACTOR1), and
 * the alpha half's own selection; the halves of a pair run in parallel */
static void test_constants_and_pairs(void)
{
    struct Shader sh;
    double c0[4], c2[4], c3[4], c5[4];
    int k;

    FragFresh();
    for (k = 0; k < 4; k++)
    {
        c0[k] = B(K0[k]);
        c2[k] = B(K2[k]);
        c3[k] = B(K3[k]);
        c5[k] = B(K5[k]);
    }
    ShBegin(&sh); Consts(&sh);
    C3(&sh, MAD, GREG(1), GL_NONE, 0, X(GCON(3)), X(GCON(5)), X(GCON(3)));
    A2(&sh, MUL, GREG(1), 0, X(GCON(6)), X(GCON(7)));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c3[0] * c5[0] + c3[0], c3[1] * c5[1] + c3[1], c3[2] * c5[2] + c3[2],
            B(K6[3]) * B(K7[3]));
    CHECK_HEX(sh.img.blend[0][0][1] & (R200_TXC_TFACTOR_SEL_MASK | R200_TXC_TFACTOR1_SEL_MASK),
              3UL | (5UL << R200_TXC_TFACTOR1_SEL_SHIFT));
    CHECK_HEX(sh.img.blend[0][0][3] & (R200_TXA_TFACTOR_SEL_MASK | R200_TXA_TFACTOR1_SEL_MASK),
              6UL | (7UL << R200_TXA_TFACTOR1_SEL_SHIFT));
    CHECK_HEX(sh.img.blend[0][0][0] & R200_TXC_ARG_B_MASK, R200_TXC_ARG_B_TFACTOR1_COLOR);
    /* the alpha half reads R1's blue as it was before the colour half
     * overwrote it; the colour half R2's alpha before the alpha half did */
    fin.st[2][0] = 0.25f;
    fin.st[2][1] = 0.25f;
    ShBegin(&sh); Consts(&sh);
    ShSample(&sh, GREG(2), GTEX(2), STR);
    C1(&sh, MOV, GREG(1), GL_NONE, 0, X(GCON(2)));
    C1(&sh, MOV, GREG(1), GL_NONE, 0, X(GCON(0)));
    A1(&sh, MOV, GREG(1), 0, Ar(GREG(1), GL_BLUE, 0));
    C1(&sh, MOV, GREG(2), GL_NONE, 0, Ar(GREG(2), GL_ALPHA, 0));
    A1(&sh, MOV, GREG(2), 0, X(GCON(0)));
    Tail(&sh);
    Run(&sh, 0);
    CHECK_V(fout.reg[1], c0[0], c0[1], c0[2], c2[2]);
    CHECK_V(fout.reg[2], TexelCh(2, 0, 0, 3), TexelCh(2, 0, 0, 3), TexelCh(2, 0, 0, 3), c0[3]);
}

/* --- Texture units: sampling, routes, pass-through ------------------------------------ */

static void test_units(void)
{
    struct Shader sh;
    int k;

    FragFresh();
    /* unit 0 at its own set, unit 1 at set 3 (the route), unit 2 at a
     * projected set: (0.375 / 0.5, 0.875 / 0.5) = (0.75, 1.75) wraps to
     * texel (1, 1); unit 4 with STQ_DQ: q is 1 */
    fin.st[0][0] = 0.75f; fin.st[0][1] = 0.25f;
    fin.st[3][0] = 0.25f; fin.st[3][1] = 0.75f;
    fin.st[2][0] = 0.375f; fin.st[2][1] = 0.875f; fin.st[2][2] = 0.5f;
    fin.st[4][0] = 0.75f; fin.st[4][1] = 0.75f; fin.st[4][2] = 9.0f;
    ShBegin(&sh); Consts(&sh);
    ShSample(&sh, GREG(0), GTEX(0), STR);
    ShSample(&sh, GREG(1), GTEX(3), STQ);
    ShSample(&sh, GREG(2), GTEX(2), STR_DR);
    ShSample(&sh, GREG(4), GTEX(4), STQ_DQ);
    C2(&sh, MUL, GREG(3), GL_NONE, 0, X(GREG(0)), X(GREG(1)));
    A2(&sh, MUL, GREG(3), 0, X(GREG(0)), X(GREG(1)));
    Run(&sh, 0);
    for (k = 0; k < 4; k++)
    {
        CheckF(__LINE__, "unit 0 texel (1, 0)", k, fout.reg[0][k], TexelCh(0, 1, 0, k));
        CheckF(__LINE__, "unit 1 at set 3, texel (0, 1)", k, fout.reg[1][k], TexelCh(1, 0, 1, k));
        CheckF(__LINE__, "unit 2 projected, texel (1, 1)", k, fout.reg[2][k], TexelCh(2, 1, 1, k));
        CheckF(__LINE__, "unit 4, texel (1, 1)", k, fout.reg[4][k], TexelCh(4, 1, 1, k));
        CheckF(__LINE__, "R3 = R0 R1", k, fout.reg[3][k], TexelCh(0, 1, 0, k) * TexelCh(1, 0, 1, k));
    }
    CHECK_HEX(sh.img.stq_d3d, 0x05UL);                  /* sets 0 and 2: r */
    CHECK_HEX(GetReg(R_RE_CNTL) & 0x0fff0000UL, R_VTX_STQ0_D3D | (R_VTX_STQ0_D3D << 4));
    CHECK_HEX(sh.img.pp_cntl & R200_TEX_ENABLE_MASK, 0x17UL * R_TEX_0_ENABLE);
    CHECK_INT(fout.reg[5][0], 0);                       /* no unit 5: zero */

    /* pass-through: (s, t, r) and (s, t, q), the projections, the clamp */
    FragFresh();
    fin.st[0][0] = 0.3f; fin.st[0][1] = -1.25f; fin.st[0][2] = 2.5f;
    fin.st[1][0] = 0.6f; fin.st[1][1] = 0.7f; fin.st[1][2] = 0.9f;
    fin.st[2][0] = 1.0f; fin.st[2][1] = 0.5f; fin.st[2][2] = 0.25f;
    fin.st[3][0] = 0.5f; fin.st[3][1] = 0.25f; fin.st[3][2] = 7.0f;
    fin.st[4][0] = 12.0f; fin.st[4][1] = -9.0f; fin.st[4][2] = 0.5f;
    fin.st[5][0] = 1.0f; fin.st[5][1] = -0.5f; fin.st[5][2] = 0.1f;
    ShBegin(&sh); Consts(&sh);
    ShPass(&sh, GREG(0), GTEX(0), STR);
    ShPass(&sh, GREG(1), GTEX(1), STQ);
    ShPass(&sh, GREG(2), GTEX(2), STR_DR);
    ShPass(&sh, GREG(3), GTEX(3), STQ_DQ);
    ShPass(&sh, GREG(4), GTEX(4), STR);
    ShPass(&sh, GREG(5), GTEX(5), STR_DR);
    A1(&sh, MOV, GREG(0), 0, X(GL_ONE));                /* one instruction: R0's alpha */
    Run(&sh, 0);
    CHECK_V(fout.reg[0], 0.3, -1.25, 2.5, 1);
    CHECK_V(fout.reg[1], 0.6, 0.7, 1.0, 0);             /* q = 1; the alpha undefined: 0 */
    CHECK_V(fout.reg[2], 4.0, 2.0, 4.0, 0);
    CHECK_V(fout.reg[3], 0.5, 0.25, 1.0, 0);
    CHECK_V(fout.reg[4], 8.0, -8.0, 0.5, 0);            /* the registers' [-8, 8] */
    CHECK_V(fout.reg[5], 8.0, -5.0, 8.0, 0);
    CHECK_HEX(sh.img.txformat_x[0], R200_TEXCOORD_VOLUME);
    CHECK_HEX(sh.img.txformat_x[2], R200_TEXCOORD_PROJ);
    CHECK_HEX(sh.img.txformat[3], (3UL << R200_TXFORMAT_ST_ROUTE_SHIFT) | R200_TXFORMAT_LOOKUP_DISABLE);
    /* NONPROJ pass-through loses the third (Mesa's comment), ZERO is zero
     * -- kinds Mesa does not send for a pass, set here by hand */
    sh.img.txformat_x[0] = R200_TEXCOORD_NONPROJ;
    sh.img.txformat_x[1] = R200_TEXCOORD_ZERO;
    CHECK_INT(Sim_LoadAfs(&fsim, &sh.img), 0);
    Sim_Shade(&fsim, &fin, &fout);
    CHECK_V(fout.reg[0], 0.3, -1.25, 0, 1);
    CHECK_V(fout.reg[1], 0, 0, 0, 0);
}

/* --- Two passes ---------------------------------------------------------------------- */

static void test_two_pass(void)
{
    struct Shader sh;
    struct R2AfsImage im;
    double c0[4], c1[4];
    int k;

    FragFresh();
    for (k = 0; k < 4; k++)
    {
        c0[k] = B(K0[k]);
        c1[k] = B(K1[k]);
    }
    fin.st[1][0] = 0.125f; fin.st[1][1] = 0.625f;
    /* pass 1 fills R1 (coordinates) and R2 (arithmetic); pass 2 keeps R2
     * through a PassTexCoord of itself, R1 not */
    ShBegin(&sh); Consts(&sh);
    ShPass(&sh, GREG(1), GTEX(1), STR);
    C1(&sh, MOV, GREG(2), GL_NONE, 0, X(GCON(0)));
    A1(&sh, MOV, GREG(2), 0, X(GCON(0)));
    ShNextPass(&sh);
    ShPass(&sh, GREG(2), GREG(2), STR);
    C1(&sh, MOV, GREG(0), GL_NONE, 0, X(GREG(2)));
    A1(&sh, MOV, GREG(0), 0, X(GL_ONE));
    Run(&sh, 0);
    CHECK_V(fout.pass1[1], 0.125, 0.625, 0, 0);
    CHECK_V(fout.pass1[2], c0[0], c0[1], c0[2], c0[3]);
    CHECK_V(fout.reg[2], c0[0], c0[1], c0[2], 0);       /* three components passed; alpha undefined */
    CHECK_V(fout.reg[1], 0, 0, 0, 0);                   /* not passed on: undefined, zero */
    CHECK_V(fout.out, c0[0], c0[1], c0[2], 1);
    CHECK_HEX(sh.img.pp_cntl_x, R200_PPX_TEX_1_ENABLE | R200_PPX_OUTPUT_REG_2 | R200_PPX_PFS_INST0_ENABLE);
    CHECK_HEX(sh.img.txmulti[2], R200_PASS2_COORDS_REG_2);
    CHECK_HEX(sh.img.pp_cntl, R200_MULTI_PASS_ENABLE | R200_TEX_BLEND_0_ENABLE | R200_TEX_2_ENABLE);
    /* the image's first pass in slots 8.., its second in 0.. */
    CHECK_HEX(GetReg(R200_PP_TXCBLEND_8), sh.img.blend[0][0][0]);
    CHECK_HEX(GetReg(R200_PP_TXABLEND2_8), sh.img.blend[0][0][3]);
    CHECK_HEX(GetReg(R200_PP_TXCBLEND2_0), sh.img.blend[1][0][1]);
    /* without PPX_OUTPUT_REG_2 the register does not reach the second pass */
    im = sh.img;
    im.pp_cntl_x &= ~R200_PPX_OUTPUT_REG_2;
    CHECK_INT(Sim_LoadAfs(&fsim, &im), 0);
    fsim.unsupported = 0;
    Sim_Shade(&fsim, &fin, &fout);
    CHECK(fsim.unsupported != 0);
    CHECK_V(fout.reg[2], 0, 0, 0, 0);

    /* eight instructions in each pass: slot 15 (PFS_INST7) and slot 7
     * (TEX_BLEND_7_ENABLE, bit 11) run */
    ShBegin(&sh); Consts(&sh);
    for (k = 0; k < 7; k++)
        C1(&sh, MOV, GREG(2), GL_NONE, 0, X(GCON(1)));
    C1(&sh, MOV, GREG(2), GL_NONE, 0, X(GCON(0)));
    ShNextPass(&sh);
    ShPass(&sh, GREG(2), GREG(2), STR);
    for (k = 0; k < 7; k++)
        C1(&sh, MOV, GREG(0), GL_NONE, 0, X(GCON(1)));
    C2(&sh, ADD, GREG(0), GL_NONE, D_HALF, X(GREG(2)), X(GL_ZERO));
    Run(&sh, 0);
    CHECK_V(fout.out, c0[0] / 2, c0[1] / 2, c0[2] / 2, NOA);
    CHECK_HEX(sh.img.pp_cntl & R200_TEX_BLEND_ENABLE_MASK, R200_TEX_BLEND_ENABLE_MASK);
    CHECK_HEX(sh.img.pp_cntl_x & R200_PPX_PFS_INST_ENABLE_MASK, R200_PPX_PFS_INST_ENABLE_MASK);
    /* and eight in one pass: slot 7 again */
    ShBegin(&sh); Consts(&sh);
    for (k = 0; k < 7; k++)
        C1(&sh, MOV, GREG(0), GL_NONE, 0, X(GCON(1)));
    C1(&sh, MOV, GREG(0), GL_NONE, 0, X(GCON(0)));
    Run(&sh, 0);
    CHECK_V(fout.out, c0[0], c0[1], c0[2], NOA);
    CHECK_HEX(sh.img.pp_cntl & (R200_TEX_BLEND_7_ENABLE | R200_MULTI_PASS_ENABLE), R200_TEX_BLEND_7_ENABLE);
    im = sh.img;
    /* three after eight: slots 3..7 keep the old instructions (MOV R0 =
     * CON1 .. CON0), disabled -- R0 stays CON2 */
    ShBegin(&sh); Consts(&sh);
    C1(&sh, MOV, GREG(0), GL_NONE, 0, X(GCON(1)));
    C1(&sh, MOV, GREG(1), GL_NONE, 0, X(GCON(1)));
    C1(&sh, MOV, GREG(0), GL_NONE, 0, X(GCON(2)));
    Run(&sh, 0);
    CHECK_V(fout.out, B(K2[0]), B(K2[1]), B(K2[2]), NOA);
    CHECK_HEX(GetReg(R200_PP_TXCBLEND_7), im.blend[0][7][0]);
    CHECK_HEX(GetReg(R200_PP_TXCBLEND2_7), im.blend[0][7][1]);
    CHECK_V(fout.reg[1], c1[0], c1[1], c1[2], NOA);
}

/* A dependent read on one fragment: pass 1 offsets coordinates set 0 by
 * CON4, pass 2 samples unit 3 there -- plainly and projected */
static void test_dependent_fragment(void)
{
    struct Shader sh;
    int k;

    FragFresh();
    fin.st[0][0] = 0.1f; fin.st[0][1] = 0.2f;
    ShBegin(&sh); Consts(&sh);
    ShConst(&sh, 4, 128, 255, 0, 0);                    /* (+0.502, +1, 0) */
    ShPass(&sh, GREG(0), GTEX(0), STR);
    C2(&sh, ADD, GREG(0), GL_NONE, 0, X(GREG(0)), X(GCON(4)));
    ShNextPass(&sh);
    ShSample(&sh, GREG(3), GREG(0), STR);
    C1(&sh, MOV, GREG(0), GL_NONE, 0, X(GREG(3)));
    A1(&sh, MOV, GREG(0), 0, X(GREG(3)));
    Run(&sh, 0);
    CHECK_V(fout.pass1[0], 0.1 + B(128), 0.2 + 1.0, 0, 0);
    /* (0.602, 1.2) -> texel (1, 2 & 1 = 0) */
    for (k = 0; k < 4; k++)
        CheckF(__LINE__, "dependent texel (1, 0)", k, fout.out[k], TexelCh(3, 1, 0, k));
    CHECK_HEX(sh.img.pp_cntl & R200_TEX_ENABLE_MASK, R200_TEX_3_ENABLE);
    CHECK_HEX(sh.img.pp_cntl_x & R200_PPX_TEX_ENABLE_MASK, R200_PPX_TEX_0_ENABLE);

    /* projected by the register's blue: (0.3, 0.1, 0.5) -> (0.6, 0.2) ->
     * texel (1, 0); and passed on projected: (r / b, g / b, 1 / b) */
    fin.st[0][0] = 0.3f; fin.st[0][1] = 0.1f; fin.st[0][2] = 0.5f;
    ShBegin(&sh); Consts(&sh);
    ShPass(&sh, GREG(0), GTEX(0), STR);
    C1(&sh, MOV, GREG(0), GL_NONE, 0, X(GREG(0)));
    ShNextPass(&sh);
    ShSample(&sh, GREG(3), GREG(0), STR_DR);
    ShPass(&sh, GREG(1), GREG(0), STR_DR);
    C1(&sh, MOV, GREG(5), GL_NONE, 0, X(GREG(3)));
    Run(&sh, 0);
    for (k = 0; k < 3; k++)
        CheckF(__LINE__, "projected dependent texel (1, 0)", k, fout.reg[5][k], TexelCh(3, 1, 0, k));
    CHECK_V(fout.reg[1], 0.6, 0.2, 2.0, 0);
    CHECK_HEX(sh.img.txformat_x[3], R200_TEXCOORD_PROJ);
}

/* --- The loader -------------------------------------------------------------------------- */

static void test_loader(void)
{
    struct Shader sh;
    struct R2AfsImage im;
    ULONG fmt0;

    FragFresh();
    ShBegin(&sh); Consts(&sh);
    ShSample(&sh, GREG(0), GTEX(1), STR);
    C2(&sh, MUL, GREG(0), GL_NONE, 0, X(GREG(0)), X(GPRIMARY));
    ShEnd(&sh);
    /* the registers' other bits survive */
    SetReg(R_PP_CNTL, R_ALPHA_TEST_ENABLE | R200_TEX_5_ENABLE | (0x7fUL * R200_TEX_BLEND_0_ENABLE));
    SetReg(R_RE_CNTL, R_PERSPECTIVE_ENABLE | R_SCISSOR_ENABLE | (R_VTX_STQ0_D3D << 6));
    SetReg(R_PP_TXFORMAT_X_0, R_LOD_BIAS_CORRECTION | R200_TEXCOORD_CUBIC_ENV);
    fmt0 = GetReg(R_PP_TXFORMAT_0);
    SetReg(R_PP_TXFORMAT_0, fmt0 | R200_TXFORMAT_ST_ROUTE_STQ5 | R200_TXFORMAT_LOOKUP_DISABLE);
    CHECK_INT(Sim_LoadAfs(&fsim, &sh.img), 0);
    CHECK_HEX(GetReg(R_PP_CNTL), R_ALPHA_TEST_ENABLE | R_TEX_0_ENABLE | R200_TEX_BLEND_0_ENABLE);
    CHECK_HEX(GetReg(R_RE_CNTL), R_PERSPECTIVE_ENABLE | R_SCISSOR_ENABLE | (R_VTX_STQ0_D3D << 2));
    CHECK_HEX(GetReg(R_PP_TXFORMAT_X_0), R_LOD_BIAS_CORRECTION | R200_TEXCOORD_NONPROJ);
    CHECK_HEX(GetReg(R_PP_TXFORMAT_0), fmt0 | R200_TXFORMAT_ST_ROUTE_STQ1);
    CHECK_HEX(GetReg(R_PP_TFACTOR_0 + 4), sh.con[1]);
    CHECK_HEX(GetReg(R_PP_CNTL_X), 0);
    /* refused, nothing sent */
    im = sh.img; im.passes = 0;
    CHECK_INT(Sim_LoadAfs(&fsim, &im), SIM_AFS_E_PASSES);
    im = sh.img; im.passes = 3;
    CHECK_INT(Sim_LoadAfs(&fsim, &im), SIM_AFS_E_PASSES);
    im = sh.img; im.ninst[0] = 9;
    CHECK_INT(Sim_LoadAfs(&fsim, &im), SIM_AFS_E_PASSES);
    im = sh.img; im.pp_cntl |= R_ALPHA_TEST_ENABLE;
    CHECK_INT(Sim_LoadAfs(&fsim, &im), SIM_AFS_E_BITS);
    im = sh.img; im.txformat[2] |= R_TXFORMAT_ARGB8888;
    CHECK_INT(Sim_LoadAfs(&fsim, &im), SIM_AFS_E_BITS);
    im = sh.img; im.txformat_x[1] |= R_LOD_BIAS_CORRECTION;
    CHECK_INT(Sim_LoadAfs(&fsim, &im), SIM_AFS_E_BITS);
    im = sh.img; im.txmulti[0] |= 1UL << 8;
    CHECK_INT(Sim_LoadAfs(&fsim, &im), SIM_AFS_E_BITS);
    im = sh.img; im.stq_d3d |= 0x40;
    CHECK_INT(Sim_LoadAfs(&fsim, &im), SIM_AFS_E_BITS);
    im = sh.img; im.pp_cntl |= R200_TEX_BLEND_1_ENABLE;
    CHECK_INT(Sim_LoadAfs(&fsim, &im), SIM_AFS_E_ENABLES);
    im = sh.img; im.pp_cntl |= R200_MULTI_PASS_ENABLE;
    CHECK_INT(Sim_LoadAfs(&fsim, &im), SIM_AFS_E_ENABLES);
    im = sh.img; im.pp_cntl_x |= R200_PPX_TEX_2_ENABLE;
    CHECK_INT(Sim_LoadAfs(&fsim, &im), SIM_AFS_E_ENABLES);
    im = sh.img; im.passes = 2; im.ninst[1] = 1; im.pp_cntl |= R200_MULTI_PASS_ENABLE;
    CHECK_INT(Sim_LoadAfs(&fsim, &im), SIM_AFS_E_ENABLES);     /* no PFS_INST for pass 0's one */
    CHECK_HEX(GetReg(R_PP_CNTL), R_ALPHA_TEST_ENABLE | R_TEX_0_ENABLE | R200_TEX_BLEND_0_ENABLE);
}

/* Encodings the sim does not know are counted, not guessed */
static void test_unsupported(void)
{
    FragFresh();
    SetReg(R_PP_CNTL, R200_TEX_BLEND_0_ENABLE);
    SetReg(R_PP_TXCBLEND_0, (1UL << 28));                           /* colour op 1 */
    SetReg(R_PP_TXCBLEND2_0, R200_TXC_OUTPUT_REG_R0 | R200_TXC_CLAMP_0_1);
    SetReg(R_PP_TXABLEND_0, 0);
    SetReg(R_PP_TXABLEND2_0, 0);
    fsim.unsupported = 0;
    Sim_Shade(&fsim, &fin, &fout);
    CHECK(fsim.unsupported != 0);
    SetReg(R_PP_TXCBLEND_0, R200_TXC_ARG_C_CURRENT_COLOR);          /* "guess" in Mesa */
    fsim.unsupported = 0;
    Sim_Shade(&fsim, &fin, &fout);
    CHECK(fsim.unsupported != 0);
    SetReg(R_PP_TXCBLEND_0, R200_TXC_ARG_C_DIFFUSE_COLOR);
    SetReg(R_PP_TXCBLEND2_0, R200_TXC_OUTPUT_REG_R0 | R200_TXC_CLAMP_0_1 | R200_TXC_OUTPUT_ROTATE_GBA);
    fsim.unsupported = 0;
    Sim_Shade(&fsim, &fin, &fout);
    CHECK(fsim.unsupported != 0);
    SetReg(R_PP_TXCBLEND2_0, R200_TXC_OUTPUT_REG_R0 | R200_TXC_CLAMP_0_1);
    SetReg(R_PP_TXABLEND2_0, R200_TXA_DOT_ALPHA);                   /* with a MADD colour op */
    fsim.unsupported = 0;
    Sim_Shade(&fsim, &fin, &fout);
    CHECK(fsim.unsupported != 0);
    SetReg(R_PP_TXABLEND2_0, 0);
    fsim.unsupported = 0;
    Sim_Shade(&fsim, &fin, &fout);
    CHECK_INT(fsim.unsupported, 0);
    CHECK_V(fout.out, fin.col[0], fin.col[1], fin.col[2], 0);
    SetReg(R_PP_CNTL_X, R200_PPX_PFS_INST0_ENABLE);                 /* without MULTI_PASS */
    fsim.unsupported = 0;
    Sim_Shade(&fsim, &fin, &fout);
    CHECK(fsim.unsupported != 0);
}

/* --- Frames ---------------------------------------------------------------------------- */

#define W_          160
#define H_          120
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00200000UL
#define VRAM_SIZE   0x01000000UL

static ULONG stream[100000];
static ULONG *vram;
static struct Core core;
static struct R2Cs cs;
static struct Sim sim;
static ULONG ref[W_ * H_];

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; return 0; }

static void Fresh(void)
{
    struct CoreTarget t;
    struct CoreEnv e;

    Core_Free(&core);
    memset(&core, 0, sizeof(core));
    memset(&e, 0, sizeof(e));
    memset(vram, 0, VRAM_SIZE);
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, 1);
    t.width = W_;
    t.height = H_;
    t.color_gpu = COLOR_GPU;
    t.color_pitch = W_;
    t.color_format = R_COLOR_FORMAT_ARGB8888;
    t.depth_gpu = DEPTH_GPU;
    t.depth_pitch = W_;
    e.alloc = HostAlloc;
    e.free = HostFree;
    e.wait_idle = HostIdle;
    e.env = NULL;
    CHECK_INT(Core_Init(&core, &cs, &e, &t, TEX_GPU, vram + TEX_GPU / 4, TEX_SIZE), GL_NO_ERROR);
    Core_Viewport(&core, 0, 0, W_, H_);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Ortho(&core, 0, W_, 0, H_, -10, 10);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
}

static ULONG Streamed(void)
{
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(cs.error, R2_OK);
    return (ULONG) (cs.ptr - stream);
}

static ULONG Dec(ULONG v)
{
    return cs.swap ? R2Cs_Swap32(v) : v;
}

/* The last draw packet's first dword in the stream (n: none) */
static ULONG LastDraw(ULONG n)
{
    ULONG i = 0;
    ULONG last = n;
    ULONG h, op;

    while (i < n)
    {
        h = Dec(stream[i]);
        if (R2_PKT_TYPE(h) == 2)
        {
            i++;
            continue;
        }
        if (R2_PKT_TYPE(h) == 3)
        {
            op = R2_PKT3_OPCODE(h);
            if (op == R2_OP_3D_DRAW_IMMD_2 || op == R2_OP_3D_DRAW_VBUF_2 || op == R2_OP_3D_DRAW_INDX_2)
                last = i;
        }
        i += (R2_PKT_TYPE(h) == 1) ? 3 : 2 + R2_PKT_COUNT(h);
    }
    CHECK(last < n);
    return last;
}

static const ULONG *Fb(void)
{
    return vram + COLOR_GPU / 4;
}

/* The stream on cleared buffers; img != NULL: loaded just before the last draw */
static void Render(ULONG n, const struct R2AfsImage *img, const char *name)
{
    char path[128];
    ULONG d;

    memset(vram + COLOR_GPU / 4, 0, W_ * H_ * 4);
    memset(vram + DEPTH_GPU / 4, 0, W_ * H_ * 2);
    Sim_Init(&sim, vram, 0, VRAM_SIZE, cs.swap, 1);
    if (img == NULL)
        Sim_Run(&sim, stream, n);
    else
    {
        d = LastDraw(n);
        Sim_Run(&sim, stream, d);
        CHECK_INT(Sim_LoadAfs(&sim, img), 0);
        Sim_Run(&sim, stream + d, n - d);
    }
    snprintf(path, sizeof(path), "build/host/afs-%s.ppm", name);
    Sim_WritePPM(&sim, path, COLOR_GPU, W_, R_COLOR_FORMAT_ARGB8888, W_, H_);
    CHECK_INT(sim.unsupported, 0);
}

static void Keep(void)
{
    ULONG i, lit = 0;

    memcpy(ref, Fb(), sizeof(ref));
    for (i = 0; i < W_ * H_; i++)
        if (ref[i] != 0)
            lit++;
    CHECK(lit > 5000);
}

/* pixels (all 32 bits) that differ from the kept frame */
static ULONG Diff(void)
{
    const ULONG *fb = Fb();
    ULONG i, d = 0;

    for (i = 0; i < W_ * H_; i++)
        if (fb[i] != ref[i])
            d++;
    return d;
}

/* at GL coordinates (lower-left origin): 0xRRGGBB */
static ULONG Px(LONG x, LONG y)
{
    return Sim_Pixel(&sim, COLOR_GPU, W_, R_COLOR_FORMAT_ARGB8888, (ULONG) x, (ULONG) (H_ - 1 - y));
}

/* an RGBA8 texture (ARGB8888 in video RAM: GL_RGBA alone is ARGB4444),
 * nearest, enabled on the active unit */
static void NearestTex(ULONG name, ULONG w, ULONG h, const UBYTE *rgba)
{
    Core_BindTexture(&core, GL_TEXTURE_2D, name);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, (LONG) w, (LONG) h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
}

/* One pass, MUL(texture, primary colour), against GL_MODULATE: the same
 * frame, pixel for pixel (and ADD instead does not give it) */
static void frame_modulate(void)
{
    UBYTE tex[8 * 8 * 4];
    struct Shader sh;
    ULONG i, n;

    Fresh();
    for (i = 0; i < 64; i++)
    {
        tex[i * 4 + 0] = (UBYTE) (i * 4);
        tex[i * 4 + 1] = (UBYTE) (255 - i * 3);
        tex[i * 4 + 2] = (UBYTE) ((i * 37) & 255);
        tex[i * 4 + 3] = (UBYTE) (128 + i);
    }
    NearestTex(1, 8, 8, tex);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Core_ShadeModel(&core, GL_SMOOTH);
    Core_Begin(&core, GL_QUADS);
    Core_Color4ub(&core, 255, 0, 0, 255);   Core_TexCoord2f(&core, 0, 0); Core_Vertex3f(&core, 10, 10, 0);
    Core_Color4ub(&core, 0, 255, 0, 200);   Core_TexCoord2f(&core, 2, 0); Core_Vertex3f(&core, 150, 10, 0);
    Core_Color4ub(&core, 0, 0, 255, 255);   Core_TexCoord2f(&core, 2, 2); Core_Vertex3f(&core, 150, 110, 0);
    Core_Color4ub(&core, 255, 255, 255, 64); Core_TexCoord2f(&core, 0, 2); Core_Vertex3f(&core, 10, 110, 0);
    Core_End(&core);
    n = Streamed();
    Render(n, NULL, "modulate-ff");
    Keep();
    ShBegin(&sh);
    ShSample(&sh, GREG(0), GTEX(0), STR);
    C2(&sh, MUL, GREG(0), GL_NONE, 0, X(GREG(0)), X(GPRIMARY));
    A2(&sh, MUL, GREG(0), 0, X(GREG(0)), X(GPRIMARY));
    ShEnd(&sh);
    Render(n, &sh.img, "modulate-afs");
    CHECK_INT(Diff(), 0);
    ShBegin(&sh);
    ShSample(&sh, GREG(0), GTEX(0), STR);
    C2(&sh, ADD, GREG(0), GL_NONE, 0, X(GREG(0)), X(GPRIMARY));
    A2(&sh, MUL, GREG(0), 0, X(GREG(0)), X(GPRIMARY));
    ShEnd(&sh);
    Render(n, &sh.img, "modulate-add");
    CHECK(Diff() > 5000);
}

/* Two passes: the first passes coordinates set 0 through (LOOKUP_DISABLE),
 * the second samples unit 0 at them -- the plain textured frame (REPLACE) */
static void frame_pass_through(void)
{
    UBYTE tex[8 * 8 * 4];
    struct Shader sh;
    ULONG i, n;

    Fresh();
    for (i = 0; i < 64; i++)
    {
        tex[i * 4 + 0] = (UBYTE) (i * 3 + 20);
        tex[i * 4 + 1] = (UBYTE) ((i * 53) & 255);
        tex[i * 4 + 2] = (UBYTE) (250 - i * 2);
        tex[i * 4 + 3] = (UBYTE) (255 - i);
    }
    NearestTex(1, 8, 8, tex);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    Core_Begin(&core, GL_QUADS);
    Core_TexCoord2f(&core, -0.5f, -0.25f); Core_Vertex3f(&core, 5, 8, 0);
    Core_TexCoord2f(&core, 2.0f, -0.25f);  Core_Vertex3f(&core, 155, 4, 0);
    Core_TexCoord2f(&core, 2.0f, 1.75f);   Core_Vertex3f(&core, 150, 115, 0);
    Core_TexCoord2f(&core, -0.5f, 1.75f);  Core_Vertex3f(&core, 12, 110, 0);
    Core_End(&core);
    n = Streamed();
    Render(n, NULL, "pass-ff");
    Keep();
    ShBegin(&sh);
    ShPass(&sh, GREG(0), GTEX(0), STR);
    C1(&sh, MOV, GREG(0), GL_NONE, 0, X(GREG(0)));
    ShNextPass(&sh);
    ShSample(&sh, GREG(0), GREG(0), STR);
    C1(&sh, MOV, GREG(0), GL_NONE, 0, X(GREG(0)));
    A1(&sh, MOV, GREG(0), 0, X(GREG(0)));
    ShEnd(&sh);
    CHECK_HEX(sh.img.txmulti[0], R200_PASS1_TXFORMAT_LOOKUP_DISABLE | R200_PASS1_TEXCOORD_VOLUME
              | R200_PASS1_ST_ROUTE_STQ0 | R200_PASS2_COORDS_REG_0);
    Render(n, &sh.img, "pass-afs");
    CHECK_INT(Diff(), 0);
    /* STQ_DQ in the first pass (q = 1) gives it too */
    ShBegin(&sh);
    ShPass(&sh, GREG(1), GTEX(0), STQ_DQ);
    C1(&sh, MOV, GREG(1), GL_NONE, 0, X(GREG(1)));
    ShNextPass(&sh);
    ShSample(&sh, GREG(0), GREG(1), STR);
    C1(&sh, MOV, GREG(0), GL_NONE, 0, X(GREG(0)));
    A1(&sh, MOV, GREG(0), 0, X(GREG(0)));
    ShEnd(&sh);
    Render(n, &sh.img, "pass-afs-dq");
    CHECK_INT(Diff(), 0);
}

/* A dependent read: unit 0's 2 x 2 offset map moves the coordinates of
 * unit 1's 8 x 8 picture (pass 1: R2 = 2 (R0 - 0.5) CON0 + coordinates),
 * pass 2 samples the picture there. CON0 = 64/255, so an offset byte of
 * 255 is +2.008 texels, 0 is -2.008, 128 +0.008; every sample point stays
 * 0.05 texels or more inside a texel. */
static void frame_dependent(void)
{
    static const UBYTE off[2 * 2 * 4] = {
        255, 128, 0, 255,     0, 255, 0, 255,       /* row 0: (+2, 0), (-2, +2) */
        128, 0, 0, 255,       255, 255, 0, 255      /* row 1: (0, -2), (+2, +2) */
    };
    static const LONG dx[2][2] = { { 2, -2 }, { 0, 2 } };   /* [oy][ox] */
    static const LONG dy[2][2] = { { 0, 2 }, { -2, 2 } };
    UBYTE pic[8 * 8 * 4];
    struct Shader sh;
    ULONG i, n, bad, want, got;
    LONG x, y, xi, yi, ox, oy, px, py;

    Fresh();
    for (i = 0; i < 64; i++)
    {
        pic[i * 4 + 0] = (UBYTE) ((i % 8) * 32 + 8);
        pic[i * 4 + 1] = (UBYTE) ((i / 8) * 32 + 4);
        pic[i * 4 + 2] = (UBYTE) (((i % 8) ^ (i / 8)) * 30 + 10);
        pic[i * 4 + 3] = 255;
    }
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    NearestTex(1, 2, 2, off);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + 1);
    NearestTex(2, 8, 8, pic);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Core_Begin(&core, GL_QUADS);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 0, 0); Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + 1, 0, 0);
    Core_Vertex3f(&core, 32, 16, 0);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 1, 0); Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + 1, 1, 0);
    Core_Vertex3f(&core, 96, 16, 0);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 1, 1); Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + 1, 1, 1);
    Core_Vertex3f(&core, 96, 80, 0);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 0, 1); Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + 1, 0, 1);
    Core_Vertex3f(&core, 32, 80, 0);
    Core_End(&core);
    n = Streamed();
    ShBegin(&sh);
    ShConst(&sh, 0, 64, 64, 64, 64);
    ShSample(&sh, GREG(0), GTEX(0), STR);
    ShPass(&sh, GREG(1), GTEX(1), STR);
    C3(&sh, MAD, GREG(2), GL_NONE, 0, Ar(GREG(0), GL_NONE, M_BIAS | M_2X), X(GCON(0)), X(GREG(1)));
    ShNextPass(&sh);
    ShSample(&sh, GREG(1), GREG(2), STR);
    C1(&sh, MOV, GREG(0), GL_NONE, 0, X(GREG(1)));
    A1(&sh, MOV, GREG(0), 0, X(GREG(1)));
    ShEnd(&sh);
    Render(n, &sh.img, "dependent");
    bad = 0;
    for (y = 0; y < H_; y++)
        for (x = 0; x < W_; x++)
        {
            got = Px(x, y);
            if (x < 32 || x >= 96 || y < 16 || y >= 80)
                want = 0;
            else
            {
                /* the texel the pixel centre falls in, of the picture and the offset map */
                xi = (x - 32) / 8;
                yi = (y - 16) / 8;
                ox = (x - 32) / 32;
                oy = (y - 16) / 32;
                px = (xi + dx[oy][ox]) & 7;
                py = (yi + dy[oy][ox]) & 7;
                i = (ULONG) (py * 8 + px);
                want = ((ULONG) pic[i * 4] << 16) | ((ULONG) pic[i * 4 + 1] << 8) | pic[i * 4 + 2];
            }
            if (got != want)
            {
                if (bad < 5)
                    printf("  dependent: (%ld, %ld) = %06lx, want %06lx\n", (long) x, (long) y,
                           (unsigned long) got, (unsigned long) want);
                bad++;
            }
        }
    CHECK_INT(bad, 0);
}

/* DOT3 bump mapping: N (unit 0, 2 x 2) . L (CON0), both 2x-biased,
 * saturated, times the base colour (unit 1, 2 x 2), against the formula in
 * double from the bytes, within one per channel */
static void frame_bump(void)
{
    static const UBYTE nrm[2 * 2 * 4] = {
        128, 128, 255, 255,   255, 128, 128, 255,   /* up, +x */
        0, 128, 128, 255,     218, 128, 218, 255    /* -x (dark), between */
    };
    static const UBYTE base[2 * 2 * 4] = {
        255, 255, 255, 255,   200, 100, 50, 255,
        40, 220, 120, 255,    255, 0, 128, 255
    };
    static const ULONG L[3] = { 204, 128, 230 };    /* (0.6, 0, 0.8) as 0.5 v + 0.5 */
    struct Shader sh;
    ULONG n, bad, got, t;
    LONG x, y, tx, ty, ch, want, g;
    double d, v;

    Fresh();
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    NearestTex(1, 2, 2, nrm);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + 1);
    NearestTex(2, 2, 2, base);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Core_Begin(&core, GL_QUADS);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 0, 0); Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + 1, 0, 0);
    Core_Vertex3f(&core, 40, 20, 0);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 1, 0); Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + 1, 1, 0);
    Core_Vertex3f(&core, 120, 20, 0);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 1, 1); Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + 1, 1, 1);
    Core_Vertex3f(&core, 120, 100, 0);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 0, 1); Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + 1, 0, 1);
    Core_Vertex3f(&core, 40, 100, 0);
    Core_End(&core);
    n = Streamed();
    ShBegin(&sh);
    ShConst(&sh, 0, L[0], L[1], L[2], 255);
    ShSample(&sh, GREG(0), GTEX(0), STR);
    ShSample(&sh, GREG(1), GTEX(1), STR);
    C2(&sh, DOT3, GREG(2), GL_NONE, D_SAT, Ar(GREG(0), GL_NONE, M_BIAS | M_2X), Ar(GCON(0), GL_NONE, M_BIAS | M_2X));
    C2(&sh, MUL, GREG(0), GL_NONE, 0, X(GREG(2)), X(GREG(1)));
    A1(&sh, MOV, GREG(0), 0, X(GREG(1)));
    ShEnd(&sh);
    Render(n, &sh.img, "bump");
    bad = 0;
    for (y = 20; y < 100; y++)
        for (x = 40; x < 120; x++)
        {
            tx = (x - 40) / 40;
            ty = (y - 20) / 40;
            t = (ULONG) (ty * 2 + tx) * 4;
            d = 0;
            for (ch = 0; ch < 3; ch++)
                d += (nrm[t + ch] / 255.0 - 0.5) * 2 * ((double) L[ch] / 255.0 - 0.5) * 2;
            d = d < 0 ? 0 : (d > 1 ? 1 : d);
            got = Px(x, y);
            for (ch = 0; ch < 3; ch++)
            {
                v = d * (base[t + ch] / 255.0);
                want = (LONG) floor(v * 255.0 + 0.5);
                g = (LONG) ((got >> (16 - 8 * ch)) & 255);
                if (g - want > 1 || want - g > 1)
                {
                    if (bad < 5)
                        printf("  bump: (%ld, %ld) channel %ld = %ld, want %ld\n", (long) x, (long) y,
                               (long) ch, (long) g, (long) want);
                    bad++;
                }
            }
        }
    CHECK_INT(bad, 0);
    /* the -x texel is black, the flat one 0.806 white (205.6) */
    CHECK_HEX(Px(50, 70), 0x000000UL);
    CHECK_HEX(Px(50, 30), 0xcececeUL);
}

int main(void)
{
    test_ops();
    test_arg_mods_and_sources();
    test_replicate();
    test_dst_mods();
    test_masks_and_outputs();
    test_constants_and_pairs();
    test_units();
    test_two_pass();
    test_dependent_fragment();
    test_loader();
    test_unsupported();
    vram = (ULONG *) calloc(1, VRAM_SIZE);
    memset(&core, 0, sizeof(core));
    frame_modulate();
    frame_pass_through();
    frame_dependent();
    frame_bump();
    Core_Free(&core);
    free(vram);
    return tk_done("test_afs");
}
