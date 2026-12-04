/*
 * fshader.c -- ATI_fragment_shader on the R200: the API's calls recorded
 * as Mesa records them, and the register image Mesa's r200 driver makes
 * of them (r200shaders phase 4, 2026-12-03; docs/concept-shaders-2026-11.md,
 * contract src/r200/r2afs.h, declarations fshader.h).
 *
 * THE REFERENCE is Mesa amber, line for line:
 *   main/atifragshader.c   the API: _mesa_BeginFragmentShaderATI ..
 *                          _mesa_SetFragmentShaderConstantATI; the line
 *                          numbers quoted below are that file's
 *   r200_fragshader.c      r200SetFragShaderArg, r200UpdateFSArith,
 *                          r200UpdateFSRouting, r200UpdateFSConstants
 * Where Mesa's code has undefined behaviour or a slip, the choice made
 * here is marked "MESA:" with what Mesa does.
 *
 * WHAT COMPILE PRODUCES AND WHAT IT LEAVES TO THE CORE: the combiner
 * words of every slot used, PP_CNTL's MULTI_PASS / TEX_BLEND_n / TEX_n
 * bits, PP_CNTL_X, PP_TXMULTI_CTL_n, the routing and lookup-disable bits
 * of PP_TXFORMAT_n and the coordinate kind of PP_TXFORMAT_X_n (the rest of
 * both registers is the core's texture state: Mesa reads it back from its
 * hardware shadow and keeps it), the eight PP_TFACTOR_n, and which
 * coordinate sets are D3D-style (RE_CNTL's STQn_D3D bits, which Mesa sets
 * through set_re_cntl_d3d). The core keeps everything about the textures
 * themselves (offset, filter, size, pitch, format) and RE_CNTL's other
 * bits.
 *
 * No allocation, no OS calls; C89 for both Amiga compilers and the host
 * tests (test/host/test_fshader.c).
 */

#include <exec/types.h>
#include "glconst.h"
#include "gl13.h"
#include "fshader.h"

/* r200_reg.h's PP_CNTL texture enables for units 0 and 1, which r2afs.h
 * leaves out (it starts at R200_TEX_2_ENABLE) */
#ifndef R200_TEX_0_ENABLE
#define R200_TEX_0_ENABLE   0x00000010
#endif

#define REG_0       R2AFS_GL_REG_0_ATI
#define REG_LAST    (R2AFS_GL_REG_0_ATI + R2AFS_REGS - 1)       /* GL_REG_5_ATI */
#define CON_0       R2AFS_GL_CON_0_ATI
#define CON_LAST    (R2AFS_GL_CON_0_ATI + R2AFS_CONSTS - 1)     /* GL_CON_7_ATI */
#define TEX_0       GL_TEXTURE0_ARB
#define TEX_7       (GL_TEXTURE0_ARB + 7)                       /* GL_TEXTURE7_ARB */
#define SAT_BIT     R2AFS_GL_SATURATE_BIT_ATI

#define IS_REG(x)   ((x) >= REG_0 && (x) <= REG_LAST)
#define IS_CON(x)   ((x) >= CON_0 && (x) <= CON_LAST)

/* --- the API (main/atifragshader.c) -------------------------------------------- */

static void ClearDefinition(struct CoreFShader *s)
{
    ULONG p, i, h, k;

    for (p = 0; p < R2AFS_PASSES; p++)
    {
        for (i = 0; i < R2AFS_INST; i++)
        {
            struct CoreFSInst *in = &s->inst[p][i];

            for (h = 0; h < 2; h++)
            {
                in->op[h] = 0;
                in->argc[h] = 0;
                in->dst[h] = 0;
                in->dstmod[h] = 0;
                in->dstmask[h] = 0;
                for (k = 0; k < 3; k++)
                {
                    in->arg[h][k].index = 0;
                    in->arg[h][k].rep = 0;
                    in->arg[h][k].mod = 0;
                }
            }
        }
        for (i = 0; i < R2AFS_REGS; i++)
        {
            s->setup[p][i].op = 0;
            s->setup[p][i].src = 0;
            s->setup[p][i].swizzle = 0;
        }
        s->ninst[p] = 0;
        s->regs[p] = 0;
    }
    s->localconst = 0;
    s->npasses = 0;
    s->curpass = 0;
    s->lastop = FS_COLOR;
    s->interp1 = FALSE;
    s->swizzlerq = 0;
    s->valid = FALSE;
    s->enderr = 0;
}

void FShader_Init(struct CoreFShader *s)
{
    ULONG i, c;

    ClearDefinition(s);
    for (i = 0; i < R2AFS_CONSTS; i++)
        for (c = 0; c < 4; c++)
            s->consts[i][c] = 0.0f;
    s->defined = FALSE;
    s->compiling = FALSE;
}

ULONG FShader_Compiling(const struct CoreFShader *s)
{
    return s->compiling ? TRUE : FALSE;
}

ULONG FShader_Begin(struct CoreFShader *s)
{
    if (s->compiling)
        return GL_INVALID_OPERATION;                    /* line 314 */
    /* lines 324-353: the old definition goes (Mesa frees and callocs the
     * instruction arrays: everything reads as zero again); the local
     * constants' values stay, but LocalConstDef forgets them */
    ClearDefinition(s);
    s->defined = TRUE;
    s->compiling = TRUE;
    return 0;
}

/* match_pair_inst (line 77): after a pass ends, an alpha op cannot join
 * the last colour op */
static void MatchPair(struct CoreFShader *s, ULONG optype)
{
    if (optype == s->lastop)
        s->lastop = FS_ALPHA;
}

ULONG FShader_End(struct CoreFShader *s)
{
    ULONG err = 0;

    if (!s->compiling)
        return GL_INVALID_OPERATION;                    /* line 369 */
    /* line 373: "according to spec, DON'T return here" -- the first
     * error is the one glGetError reports, the definition closes anyway */
    if (s->interp1 && s->curpass > 1)
        err = GL_INVALID_OPERATION;
    MatchPair(s, FS_COLOR);
    s->compiling = FALSE;
    s->valid = TRUE;                                    /* line 380 */
    if ((s->curpass == 0 || s->curpass == 2) && err == 0)
        err = GL_INVALID_OPERATION;                     /* line 381: noarithinst */
    s->npasses = (s->curpass > 1) ? 2 : 1;              /* lines 385-388 */
    s->curpass = 0;
    s->enderr = err;
    /* lines 424-430: r200ProgramStringNotify accepts every shader */
    return err;
}

/* PassTexCoordATI (op FS_SETUP_PASS, lines 434-504) and SampleMapATI
 * (FS_SETUP_SAMPLE, lines 507-578): the same checks, in the same order */
static ULONG SetupInst(struct CoreFShader *s, ULONG op, ULONG dst, ULONG coord, ULONG swizzle)
{
    ULONG new_pass, set, field;

    if (!s->compiling)
        return GL_INVALID_OPERATION;                    /* 441 / 514 */
    new_pass = s->curpass;
    if (s->curpass == 1)
        new_pass = 2;
    /* 448 / 521. MESA: tests the register bit before it checks dst (a
     * shift by dst - GL_REG_0_ATI, undefined for a dst out of range);
     * here an out-of-range dst has no bit and fails at 453 */
    if (new_pass > 2 || (IS_REG(dst) && (s->regs[new_pass >> 1] & (1UL << (dst - REG_0))) != 0))
        return GL_INVALID_OPERATION;
    if (!IS_REG(dst) || dst - REG_0 >= R2AFS_UNITS)
        return GL_INVALID_ENUM;                         /* 453 / 526 */
    if (!IS_REG(coord) && (coord < TEX_0 || coord > TEX_7 || coord - TEX_0 >= R2AFS_UNITS))
        return GL_INVALID_ENUM;                         /* 458 / 531 */
    if (new_pass == 0 && coord >= REG_0)
        return GL_INVALID_OPERATION;                    /* 464 / 538 */
    /* 468 / 542. MESA: "!(swizzle >= STR) && (swizzle <= STQ_DQ)" only
     * rejects values below STR (the ! binds to the first test); the
     * message says what was meant, the whole range is checked here */
    if (swizzle < R2AFS_GL_SWIZZLE_STR_ATI || swizzle > R2AFS_GL_SWIZZLE_STQ_DQ_ATI)
        return GL_INVALID_ENUM;
    if ((swizzle & 1) != 0 && coord >= REG_0)
        return GL_INVALID_OPERATION;                    /* 472 / 546 */
    if (coord <= TEX_7)
    {
        set = coord - TEX_0;
        field = (s->swizzlerq >> (set * 2)) & 3;
        if (field != 0 && (swizzle & 1) + 1 != field)
            return GL_INVALID_OPERATION;                /* 478 / 552 */
        s->swizzlerq |= ((swizzle & 1) + 1) << (set * 2);
    }

    if (s->curpass == 1)
        MatchPair(s, FS_COLOR);
    s->curpass = new_pass;
    s->regs[new_pass >> 1] |= 1UL << (dst - REG_0);
    s->setup[new_pass >> 1][dst - REG_0].op = op;
    s->setup[new_pass >> 1][dst - REG_0].src = coord;
    s->setup[new_pass >> 1][dst - REG_0].swizzle = swizzle;
    return 0;
}

ULONG FShader_PassTexCoord(struct CoreFShader *s, ULONG dst, ULONG coord, ULONG swizzle)
{
    return SetupInst(s, FS_SETUP_PASS, dst, coord, swizzle);
}

ULONG FShader_SampleMap(struct CoreFShader *s, ULONG dst, ULONG interp, ULONG swizzle)
{
    return SetupInst(s, FS_SETUP_SAMPLE, dst, interp, swizzle);
}

/* check_arith_arg (line 148) */
static ULONG CheckArg(ULONG optype, ULONG arg, ULONG rep)
{
    if (!IS_CON(arg) && !IS_REG(arg) && arg != GL_ZERO && arg != GL_ONE
        && arg != GL_PRIMARY_COLOR && arg != R2AFS_GL_SECONDARY_INTERPOLATOR_ATI)
        return GL_INVALID_ENUM;                         /* 157 */
    if (arg == R2AFS_GL_SECONDARY_INTERPOLATOR_ATI)
    {
        if (optype == FS_COLOR && rep == GL_ALPHA)
            return GL_INVALID_OPERATION;                /* 169 */
        if (optype == FS_ALPHA && (rep == GL_ALPHA || rep == GL_NONE))
            return GL_INVALID_OPERATION;                /* 173 */
    }
    return 0;
}

/* check_arg_color (line 181): an interpolator read in the first pass */
static ULONG ArgIsColor(ULONG pass, ULONG arg)
{
    return (pass == 1 && (arg == GL_PRIMARY_COLOR || arg == R2AFS_GL_SECONDARY_INTERPOLATOR_ATI))
           ? TRUE : FALSE;
}

/* _mesa_FragmentOpXATI (line 581) */
static ULONG FragmentOp(struct CoreFShader *s, ULONG optype, ULONG argc, ULONG op, ULONG dst,
                        ULONG dstMask, ULONG dstMod, const struct CoreFSArg *args)
{
    struct CoreFSArg a[3];
    struct CoreFSInst *in;
    ULONG modtemp, new_pass, pass, n, i, err;

    if (argc < 1 || argc > 3 || args == NULL)
        return GL_INVALID_VALUE;                        /* the library's slip, not GL's */
    /* the entry points pass 0, 0, 0 for the arguments they do not have */
    for (i = 0; i < 3; i++)
    {
        if (i < argc)
            a[i] = args[i];
        else
        {
            a[i].index = 0;
            a[i].rep = 0;
            a[i].mod = 0;
        }
    }
    modtemp = dstMod & ~SAT_BIT;

    if (!s->compiling)
        return GL_INVALID_OPERATION;                    /* 595 */
    new_pass = s->curpass;
    if (s->curpass == 0)
        new_pass = 1;
    else if (s->curpass == 2)
        new_pass = 3;
    pass = new_pass >> 1;

    /* 611-620: every colour op opens a slot; an alpha op joins the colour
     * op just before it, else opens one */
    n = s->ninst[pass];
    if (optype == FS_COLOR || s->lastop == optype || s->ninst[pass] == 0)
    {
        if (s->ninst[pass] > R2AFS_INST - 1)
            return GL_INVALID_OPERATION;                /* 614: instrCount */
        n++;
    }
    in = &s->inst[pass][n - 1];

    if (!IS_REG(dst))
        return GL_INVALID_ENUM;                         /* 624 */
    if (modtemp != GL_NONE && modtemp != R2AFS_GL_2X_BIT_ATI && modtemp != R2AFS_GL_4X_BIT_ATI
        && modtemp != R2AFS_GL_8X_BIT_ATI && modtemp != R2AFS_GL_HALF_BIT_ATI
        && modtemp != R2AFS_GL_QUARTER_BIT_ATI && modtemp != R2AFS_GL_EIGHTH_BIT_ATI)
        return GL_INVALID_ENUM;                         /* 628 */
    if ((op < R2AFS_GL_ADD_ATI || op > R2AFS_GL_DOT2_ADD_ATI) && op != R2AFS_GL_MOV_ATI)
        return GL_INVALID_ENUM;                         /* 636 */
    if (optype == FS_ALPHA)
    {
        /* 641-647: the dot products write alpha only after the same colour
         * op in the slot; after a colour DOT4 only DOT4 may follow */
        if ((op == R2AFS_GL_DOT2_ADD_ATI && in->op[FS_COLOR] != R2AFS_GL_DOT2_ADD_ATI)
            || (op == R2AFS_GL_DOT3_ATI && in->op[FS_COLOR] != R2AFS_GL_DOT3_ATI)
            || (op == R2AFS_GL_DOT4_ATI && in->op[FS_COLOR] != R2AFS_GL_DOT4_ATI)
            || (op != R2AFS_GL_DOT4_ATI && in->op[FS_COLOR] == R2AFS_GL_DOT4_ATI))
            return GL_INVALID_OPERATION;
    }
    if (optype == FS_COLOR && op == R2AFS_GL_DOT4_ATI
        && ((a[0].index == R2AFS_GL_SECONDARY_INTERPOLATOR_ATI && (a[0].rep == GL_ALPHA || a[0].rep == GL_NONE))
            || (a[1].index == R2AFS_GL_SECONDARY_INTERPOLATOR_ATI && (a[1].rep == GL_ALPHA || a[1].rep == GL_NONE))))
        return GL_INVALID_OPERATION;                    /* 655: sec_interpDOT4 */

    err = CheckArg(optype, a[0].index, a[0].rep);
    if (err != 0)
        return err;                                     /* 662 */
    if (a[1].index != 0)
    {
        err = CheckArg(optype, a[1].index, a[1].rep);
        if (err != 0)
            return err;                                 /* 665 */
    }
    if (a[2].index != 0)
    {
        err = CheckArg(optype, a[2].index, a[2].rep);
        if (err != 0)
            return err;                                 /* 670 */
        if (IS_CON(a[0].index) && IS_CON(a[1].index) && IS_CON(a[2].index)
            && a[0].index != a[1].index && a[0].index != a[2].index && a[1].index != a[2].index)
            return GL_INVALID_OPERATION;                /* 674: 3Consts */
    }

    /* 685-730: recorded */
    if (ArgIsColor(new_pass, a[0].index))
        s->interp1 = TRUE;
    if (a[1].index != 0 && ArgIsColor(new_pass, a[1].index))
        s->interp1 = TRUE;
    if (a[2].index != 0 && ArgIsColor(new_pass, a[2].index))
        s->interp1 = TRUE;
    s->ninst[pass] = n;
    s->lastop = optype;
    s->curpass = new_pass;

    in->op[optype] = op;
    in->arg[optype][0] = a[0];
    in->argc[optype] = argc;
    /* MESA: lines 701 and 707 record arguments 2 and 3 only when they are
     * not 0 -- GL_ZERO is 0, so a GL_ZERO there loses its rep and mod and
     * reads as plain zero. Kept: the image is Mesa's. */
    if (a[1].index != 0)
        in->arg[optype][1] = a[1];
    if (a[2].index != 0)
        in->arg[optype][2] = a[2];
    in->dst[optype] = dst;
    in->dstmod[optype] = dstMod;
    if (optype == FS_ALPHA)
        in->dstmask[optype] = FS_MASK_A;
    else if (dstMask == GL_NONE)
        in->dstmask[optype] = FS_MASK_RGB;
    else
        in->dstmask[optype] = dstMask;
    return 0;
}

ULONG FShader_ColorOp(struct CoreFShader *s, ULONG op, ULONG dst, ULONG dstMask, ULONG dstMod,
                      ULONG argc, const struct CoreFSArg *args)
{
    return FragmentOp(s, FS_COLOR, argc, op, dst, dstMask, dstMod, args);
}

ULONG FShader_AlphaOp(struct CoreFShader *s, ULONG op, ULONG dst, ULONG dstMod,
                      ULONG argc, const struct CoreFSArg *args)
{
    return FragmentOp(s, FS_ALPHA, argc, op, dst, 0, dstMod, args);
}

ULONG FShader_SetConstant(struct CoreFShader *s, ULONG dst, const float *rgba)
{
    ULONG i, c;

    if (!IS_CON(dst))
        return GL_INVALID_ENUM;                         /* 805 */
    if (!s->compiling)
        return GL_INVALID_OPERATION;                    /* the global one's case (817) */
    i = dst - CON_0;
    for (c = 0; c < 4; c++)
        s->consts[i][c] = rgba[c];                      /* 814-815 */
    s->localconst |= 1UL << i;
    return 0;
}

ULONG FShader_SetGlobalConstant(float *global, ULONG dst, const float *rgba)
{
    ULONG i, c;

    if (!IS_CON(dst))
        return GL_INVALID_ENUM;                         /* 805 */
    i = dst - CON_0;
    for (c = 0; c < 4; c++)
        global[4 * i + c] = rgba[c];                    /* 819 */
    return 0;
}

/* --- the compiler (r200_fragshader.c) ---------------------------------------------- */

/* The word of a slot: [0] TXCBLEND, [1] TXCBLEND2, [2] TXABLEND,
 * [3] TXABLEND2 -- Mesa's SET_INST(opnum, type) is w[2 * type],
 * SET_INST_2 w[2 * type + 1] */
#define INST(w, t)      ((w)[2 * (t)])
#define INST2(w, t)     ((w)[2 * (t) + 1])

/* r200SetFragShaderArg: one argument into position pos (0 A, 1 B, 2 C)
 * of the colour (optype 0) or alpha (1) half. tfactor is the first
 * constant the half used (0: none yet): it gets TFACTOR, another one
 * TFACTOR1. */
static void SetArg(unsigned long *w, ULONG optype, const struct CoreFSArg *a, ULONG pos, ULONG *tfactor)
{
    ULONG index, srcmod, reg0, reg2, odd;

    index = a->index;
    srcmod = a->mod;
    reg0 = 0;
    reg2 = 0;
    odd = 0;

    /* The R200's arguments come as pairs, even = colour (alpha half:
     * alpha), odd = alpha (alpha half: blue); the replicate field picks
     * one channel of the colour */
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
        default:                /* GL_NONE (and, unchecked, anything else) */
            break;
    }

    if (IS_REG(index))
        reg0 |= ((index - REG_0) * 2 + R200_TXC_ARG_A_R0_COLOR + odd) << (5 * pos);
    else if (IS_CON(index))
    {
        if (*tfactor == 0 || index == *tfactor)
        {
            reg0 |= (R200_TXC_ARG_A_TFACTOR_COLOR + odd) << (5 * pos);
            reg2 |= (index - CON_0) << R200_TXC_TFACTOR_SEL_SHIFT;
            *tfactor = index;
        }
        else
        {
            reg0 |= (R200_TXC_ARG_A_TFACTOR1_COLOR + odd) << (5 * pos);
            reg2 |= (index - CON_0) << R200_TXC_TFACTOR1_SEL_SHIFT;
        }
    }
    else if (index == GL_PRIMARY_COLOR)
        reg0 |= (R200_TXC_ARG_A_DIFFUSE_COLOR + odd) << (5 * pos);
    else if (index == R2AFS_GL_SECONDARY_INTERPOLATOR_ATI)
        reg0 |= (R200_TXC_ARG_A_SPECULAR_COLOR + odd) << (5 * pos);
    else if (index == GL_ONE)
        reg0 |= (ULONG) R200_TXC_COMP_ARG_A << (4 * pos);      /* 1 = complement of 0 */
    /* GL_ZERO: argument 0 is R200_TXC_ARG_A_ZERO */

    /* The complement and negate toggle (ONE with COMP_BIT is 0 again).
     * A SUB's own NEG_ARG_C is toggled after its arguments (ArithSlot), so
     * a second argument with GL_NEGATE_BIT_ATI gives a + b -- MESA ORs it
     * in before and draws a - b (audit fcore-6) */
    if (srcmod & R2AFS_GL_COMP_BIT_ATI)
        reg0 ^= (ULONG) R200_TXC_COMP_ARG_A << (4 * pos);
    if (srcmod & R2AFS_GL_BIAS_BIT_ATI)
        reg0 |= (ULONG) R200_TXC_BIAS_ARG_A << (4 * pos);
    if (srcmod & R2AFS_GL_2X_BIT_ATI)
        reg0 |= (ULONG) R200_TXC_SCALE_ARG_A << (4 * pos);
    if (srcmod & R2AFS_GL_NEGATE_BIT_ATI)
        reg0 ^= (ULONG) R200_TXC_NEG_ARG_A << (4 * pos);

    INST(w, optype) |= reg0;
    INST2(w, optype) |= reg2;
}

/* dstmask_table: Mesa's write mask -> TXC_OUTPUT_MASK. [8] is the alpha
 * ops' (TXABLEND2 has no mask field: R200_TXC_OUTPUT_MASK_RGB is 0) */
static const ULONG dstmask_table[9] =
{
    R200_TXC_OUTPUT_MASK_RGB,
    R200_TXC_OUTPUT_MASK_R,
    R200_TXC_OUTPUT_MASK_G,
    R200_TXC_OUTPUT_MASK_RG,
    R200_TXC_OUTPUT_MASK_B,
    R200_TXC_OUTPUT_MASK_RB,
    R200_TXC_OUTPUT_MASK_GB,
    R200_TXC_OUTPUT_MASK_RGB,
    R200_TXC_OUTPUT_MASK_RGB
};

/* r200UpdateFSArith: one slot of one pass */
static void ArithSlot(const struct CoreFShader *s, ULONG pass, ULONG pc, unsigned long *w)
{
    const struct CoreFSInst *in = &s->inst[pass][pc];
    ULONG optype, tfactor, dstreg, dstmask, sat, dstmod;

    w[0] = 0;
    w[1] = 0;
    w[2] = 0;
    w[3] = 0;
    for (optype = 0; optype < 2; optype++)
    {
        tfactor = 0;
        switch (in->op[optype])
        {
            /* MADD is A * B + C: ADD is (1 - 0) * B + C, SUB the same with
             * C negated, MOV uses C alone, MUL A and B */
            case R2AFS_GL_SUB_ATI:
            case R2AFS_GL_ADD_ATI:
                SetArg(w, optype, &in->arg[optype][0], 1, &tfactor);
                SetArg(w, optype, &in->arg[optype][1], 2, &tfactor);
                INST(w, optype) |= R200_TXC_COMP_ARG_A;
                INST(w, optype) |= R200_TXC_OP_MADD;
                if (in->op[optype] == R2AFS_GL_SUB_ATI)
                    INST(w, optype) ^= R200_TXC_NEG_ARG_C;  /* toggles the argument's own */
                break;
            case R2AFS_GL_MOV_ATI:
                SetArg(w, optype, &in->arg[optype][0], 2, &tfactor);
                INST(w, optype) |= R200_TXC_OP_MADD;
                break;
            case R2AFS_GL_MAD_ATI:
                SetArg(w, optype, &in->arg[optype][2], 2, &tfactor);
                /* fall through */
            case R2AFS_GL_MUL_ATI:
                SetArg(w, optype, &in->arg[optype][0], 0, &tfactor);
                SetArg(w, optype, &in->arg[optype][1], 1, &tfactor);
                INST(w, optype) |= R200_TXC_OP_MADD;
                break;
            case R2AFS_GL_LERP_ATI:
                /* the chip's order is the API's reversed: arg 1 in C */
                SetArg(w, optype, &in->arg[optype][0], 2, &tfactor);
                SetArg(w, optype, &in->arg[optype][1], 1, &tfactor);
                SetArg(w, optype, &in->arg[optype][2], 0, &tfactor);
                INST(w, optype) |= R200_TXC_OP_LERP;
                break;
            case R2AFS_GL_CND_ATI:
                SetArg(w, optype, &in->arg[optype][0], 0, &tfactor);
                SetArg(w, optype, &in->arg[optype][1], 1, &tfactor);
                SetArg(w, optype, &in->arg[optype][2], 2, &tfactor);
                INST(w, optype) |= R200_TXC_OP_CONDITIONAL;
                break;
            case R2AFS_GL_CND0_ATI:
                SetArg(w, optype, &in->arg[optype][0], 0, &tfactor);
                SetArg(w, optype, &in->arg[optype][1], 1, &tfactor);
                SetArg(w, optype, &in->arg[optype][2], 2, &tfactor);
                INST(w, optype) |= R200_TXC_OP_CND0;
                break;
            /* the dot products: the alpha op only routes the colour op's
             * result to alpha */
            case R2AFS_GL_DOT2_ADD_ATI:
                if (optype)
                    INST2(w, FS_ALPHA) |= R200_TXA_DOT_ALPHA;
                else
                {
                    SetArg(w, FS_COLOR, &in->arg[FS_COLOR][0], 0, &tfactor);
                    SetArg(w, FS_COLOR, &in->arg[FS_COLOR][1], 1, &tfactor);
                    SetArg(w, FS_COLOR, &in->arg[FS_COLOR][2], 2, &tfactor);
                    INST(w, FS_COLOR) |= R200_TXC_OP_DOT2_ADD;
                }
                break;
            case R2AFS_GL_DOT3_ATI:
                if (optype)
                    INST2(w, FS_ALPHA) |= R200_TXA_DOT_ALPHA;
                else
                {
                    SetArg(w, FS_COLOR, &in->arg[FS_COLOR][0], 0, &tfactor);
                    SetArg(w, FS_COLOR, &in->arg[FS_COLOR][1], 1, &tfactor);
                    INST(w, FS_COLOR) |= R200_TXC_OP_DOT3;
                }
                break;
            case R2AFS_GL_DOT4_ATI:
                /* Mesa: "for dot4 setup of alpha args is needed" -- the
                 * colour op's arguments go into the alpha half too */
                if (optype)
                    INST2(w, FS_ALPHA) |= R200_TXA_DOT_ALPHA;
                else
                {
                    SetArg(w, FS_COLOR, &in->arg[FS_COLOR][0], 0, &tfactor);
                    SetArg(w, FS_COLOR, &in->arg[FS_COLOR][1], 1, &tfactor);
                    SetArg(w, FS_ALPHA, &in->arg[FS_COLOR][0], 0, &tfactor);
                    SetArg(w, FS_ALPHA, &in->arg[FS_COLOR][1], 1, &tfactor);
                    INST(w, FS_COLOR) |= R200_TXC_OP_DOT4;
                }
                break;
            default:            /* 0: this half is empty */
                break;
        }

        if (in->dst[optype] != 0)
        {
            dstreg = in->dst[optype] - REG_0;
            dstmask = in->dstmask[optype];
            sat = in->dstmod[optype] & SAT_BIT;
            dstmod = in->dstmod[optype] & ~SAT_BIT;

            /* MESA: a colour dstMask is not checked, and a value above 8
             * reads past dstmask_table; here only RED | GREEN | BLUE count */
            if (dstmask > FS_MASK_A)
                dstmask &= FS_MASK_RGB;
            INST2(w, optype) |= (dstreg + 1) << R200_TXC_OUTPUT_REG_SHIFT;
            INST2(w, optype) |= dstmask_table[dstmask];
            /* "fglrx does clamp the last instructions to 0_1 it seems":
             * the last slot of the last pass, and every saturated one;
             * the rest keeps the 8.8 range */
            if (sat || (pc == s->ninst[pass] - 1 && (pass == 1 || s->npasses == 1)))
                INST2(w, optype) |= R200_TXC_CLAMP_0_1;
            else
                INST2(w, optype) |= R200_TXC_CLAMP_8_8;
            switch (dstmod)
            {
                case R2AFS_GL_2X_BIT_ATI:
                    INST2(w, optype) |= R200_TXC_SCALE_2X;
                    break;
                case R2AFS_GL_4X_BIT_ATI:
                    INST2(w, optype) |= R200_TXC_SCALE_4X;
                    break;
                case R2AFS_GL_8X_BIT_ATI:
                    INST2(w, optype) |= R200_TXC_SCALE_8X;
                    break;
                case R2AFS_GL_HALF_BIT_ATI:
                    INST2(w, optype) |= R200_TXC_SCALE_INV2;
                    break;
                case R2AFS_GL_QUARTER_BIT_ATI:
                    INST2(w, optype) |= R200_TXC_SCALE_INV4;
                    break;
                case R2AFS_GL_EIGHTH_BIT_ATI:
                    INST2(w, optype) |= R200_TXC_SCALE_INV8;
                    break;
                default:
                    break;
            }
        }
    }
}

/* PP_CNTL's TEX_BLEND_n enables for n slots: slot 7's bit (11) sits below
 * slot 0's (12) */
static ULONG BlendEnables(ULONG n)
{
    if (n == R2AFS_INST)
        return 0xffUL << (R200_TEX_BLEND_0_ENABLE_SHIFT - 1);
    return (0xffUL >> (R2AFS_INST - n)) << R200_TEX_BLEND_0_ENABLE_SHIFT;
}

/* STR and STQ read the coordinates as they are; STR_DR and STQ_DQ
 * divide by the last one */
static ULONG NonProj(ULONG swizzle)
{
    return (swizzle == R2AFS_GL_SWIZZLE_STR_ATI || swizzle == R2AFS_GL_SWIZZLE_STQ_ATI) ? TRUE : FALSE;
}

/* r200UpdateFSRouting. Mesa clears PP_CNTL's MULTI_PASS, TEX_BLEND and
 * TEX_n bits and PP_CNTL_X's PFS_INST, PPX_TEX and OUTPUT_REG bits and
 * sets them anew; the routing masks of PP_TXFORMAT and PP_TXFORMAT_X it
 * sets only for units with a setup instruction in the last pass -- the
 * others keep the core's bits, and stay off in PP_CNTL for that pass, so
 * their 0 here does not matter. A sample from a cube map reads its
 * coordinates as a cube's (CUBIC_ENV, Mesa's texObj->Target case; audit
 * fcore-5: a 2D kind over the core's CUBIC_MAP_ENABLE read wrong faces);
 * the vertices carry s, t, r for a cube unit and RE_CNTL its STQn_D3D
 * (tex13.c), so v1 takes a cube unit read from its own coordinate set. 3D
 * textures are not in the core. */
static void Routing(const struct CoreFShader *s, ULONG bound, ULONG cube, struct R2AfsImage *out)
{
    const struct CoreFSSetup *su;
    ULONG reg, coord, txformat, txformat_x, multi;

    /* the D3D coordinate order for sets read with an STR-type swizzle */
    for (reg = 0; reg < R2AFS_UNITS; reg++)
        if (s->swizzlerq & (1UL << (2 * reg)))
            out->stq_d3d |= 1UL << reg;

    /* slots 8-15 for a first pass, but a one-pass shader's in 0-7 */
    if (s->npasses < 2)
        out->pp_cntl |= BlendEnables(s->ninst[0]);
    else
    {
        out->pp_cntl |= R200_MULTI_PASS_ENABLE;
        out->pp_cntl |= BlendEnables(s->ninst[1]);
        out->pp_cntl_x |= (0xffUL >> (R2AFS_INST - s->ninst[0])) << R200_PPX_FPS_INST0_ENABLE_SHIFT;
    }

    if (s->npasses < 2)
    {
        for (reg = 0; reg < R2AFS_UNITS; reg++)
        {
            su = &s->setup[0][reg];
            out->txmulti[reg] = 0;
            if (su->op == 0)
                continue;
            /* the first pass reads texture coordinates only (line 464) */
            txformat = (su->src - TEX_0) << R200_TXFORMAT_ST_ROUTE_SHIFT;
            if (su->op == FS_SETUP_PASS)
            {
                /* passing coordinates needs VOLUME, or one is lost */
                txformat |= R200_TXFORMAT_LOOKUP_DISABLE;
                txformat_x = NonProj(su->swizzle) ? R200_TEXCOORD_VOLUME : R200_TEXCOORD_PROJ;
                out->pp_cntl |= (ULONG) R200_TEX_0_ENABLE << reg;
            }
            else
            {
                txformat_x = NonProj(su->swizzle) ? R200_TEXCOORD_NONPROJ : R200_TEXCOORD_PROJ;
                if (cube & (1UL << reg))
                    txformat_x = R200_TEXCOORD_CUBIC_ENV;
                if (bound & (1UL << reg))
                    out->samples |= 1UL << reg;
            }
            out->txformat[reg] = txformat;
            out->txformat_x[reg] = txformat_x;
            /* "enabling texturing when unit isn't correctly configured may
             * not be safe": a sample enables its unit only with a texture */
            if (bound & (1UL << reg))
                out->pp_cntl |= (ULONG) R200_TEX_0_ENABLE << reg;
        }
        return;
    }

    /* first pass: PP_TXMULTI_CTL_n, PP_CNTL_X's unit enables */
    for (reg = 0; reg < R2AFS_UNITS; reg++)
    {
        su = &s->setup[0][reg];
        multi = 0;
        if (su->op != 0)
        {
            multi |= (su->src - TEX_0) << R200_PASS1_ST_ROUTE_SHIFT;
            if (su->op == FS_SETUP_PASS)
            {
                multi |= R200_PASS1_TXFORMAT_LOOKUP_DISABLE;
                multi |= NonProj(su->swizzle) ? R200_PASS1_TEXCOORD_VOLUME : R200_PASS1_TEXCOORD_PROJ;
                out->pp_cntl_x |= (ULONG) R200_PPX_TEX_0_ENABLE << reg;
            }
            else
            {
                if (cube & (1UL << reg))
                    multi |= R200_PASS1_TEXCOORD_CUBIC_ENV;
                else
                    multi |= NonProj(su->swizzle) ? R200_PASS1_TEXCOORD_NONPROJ : R200_PASS1_TEXCOORD_PROJ;
                if (bound & (1UL << reg))
                    out->samples |= 1UL << reg;
            }
            if (bound & (1UL << reg))
                out->pp_cntl_x |= (ULONG) R200_PPX_TEX_0_ENABLE << reg;
        }
        out->txmulti[reg] = multi;
    }

    /* second pass: PP_TXFORMAT(_X)_n, PP_CNTL's unit enables; a register
     * as coordinates is a dependent read (PASS2_COORDS_REG, the register
     * kept from the first pass by PPX_OUTPUT_REG_n) */
    for (reg = 0; reg < R2AFS_UNITS; reg++)
    {
        su = &s->setup[1][reg];
        if (su->op == 0)
            continue;
        coord = su->src;
        txformat = 0;
        if (su->op == FS_SETUP_PASS)
        {
            /* Mesa ORs in VOLUME first, then VOLUME or PROJ (VOLUME | PROJ
             * is PROJ): the same as the one-pass case */
            txformat |= R200_TXFORMAT_LOOKUP_DISABLE;
            txformat_x = R200_TEXCOORD_VOLUME;
            txformat_x |= NonProj(su->swizzle) ? R200_TEXCOORD_VOLUME : R200_TEXCOORD_PROJ;
            out->pp_cntl |= (ULONG) R200_TEX_0_ENABLE << reg;
        }
        else
        {
            txformat_x = NonProj(su->swizzle) ? R200_TEXCOORD_NONPROJ : R200_TEXCOORD_PROJ;
            if (cube & (1UL << reg))
                txformat_x = R200_TEXCOORD_CUBIC_ENV;
            if (bound & (1UL << reg))
                out->samples |= 1UL << reg;
        }
        if (coord >= REG_0)
        {
            out->txmulti[reg] |= (coord - REG_0 + 2) << R200_PASS2_COORDS_REG_SHIFT;
            out->pp_cntl_x |= 1UL << (R200_PPX_OUTPUT_REG_0_SHIFT + coord - REG_0);
        }
        else
            txformat |= (coord - TEX_0) << R200_TXFORMAT_ST_ROUTE_SHIFT;
        out->txformat_x[reg] = txformat_x;
        out->txformat[reg] = txformat;
        if (bound & (1UL << reg))
            out->pp_cntl |= (ULONG) R200_TEX_0_ENABLE << reg;
    }
}

/* CLAMPED_FLOAT_TO_UBYTE: round to nearest of f * 255. MESA: assumes f is
 * in [0, 1] already (the spec leaves other values undefined; Mesa's IEEE
 * trick then gives wrapped bytes) -- clamped here first. The floor is
 * corrected by hand: (LONG) rounds by the FPCR on some 68k builds
 * (Core_Floor, core.c). */
static ULONG Unit255(float f)
{
    float x;
    LONG n;

    if (!(f > 0.0f))
        return 0;
    if (f >= 1.0f)
        return 255;
    x = f * 255.0f + 0.5f;
    n = (LONG) x;
    if ((float) n > x)
        n--;
    return (ULONG) n;
}

/* r200UpdateFSConstants: a local constant wins over the global one;
 * radeonPackColor(4, r, g, b, a) is A R G B from the top byte down */
static void Constants(const struct CoreFShader *s, const float *global, struct R2AfsImage *out)
{
    ULONG i;
    const float *v;
    static const float zero4[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

    for (i = 0; i < R2AFS_CONSTS; i++)
    {
        if ((s->localconst >> i) & 1)
            v = s->consts[i];
        else if (global != NULL)
            v = &global[4 * i];
        else
            v = zero4;
        out->tfactor[i] = (Unit255(v[3]) << 24) | (Unit255(v[0]) << 16)
                        | (Unit255(v[1]) << 8) | Unit255(v[2]);
    }
}

static void ClearImage(struct R2AfsImage *out)
{
    ULONG p, i, k;

    out->passes = 0;
    for (p = 0; p < R2AFS_PASSES; p++)
    {
        out->ninst[p] = 0;
        for (i = 0; i < R2AFS_INST; i++)
            for (k = 0; k < 4; k++)
                out->blend[p][i][k] = 0;
    }
    out->pp_cntl = 0;
    out->pp_cntl_x = 0;
    for (i = 0; i < R2AFS_UNITS; i++)
    {
        out->txformat[i] = 0;
        out->txformat_x[i] = 0;
        out->txmulti[i] = 0;
    }
    out->samples = 0;
    for (i = 0; i < R2AFS_CONSTS; i++)
        out->tfactor[i] = 0;
    out->stq_d3d = 0;
}

ULONG FShader_Compile(const struct CoreFShader *s, const float *global, ULONG tex2d_bound,
                      ULONG cube_bound, struct R2AfsImage *out)
{
    ULONG pass, pc;

    ClearImage(out);
    if (!s->defined || s->compiling)
        return GL_INVALID_OPERATION;
    tex2d_bound &= (1UL << R2AFS_UNITS) - 1;
    cube_bound &= tex2d_bound;

    /* r200UpdateFSArith: slots never used stay 0 (Mesa leaves them as
     * they were; PP_CNTL keeps them off) */
    out->passes = s->npasses;
    for (pass = 0; pass < s->npasses; pass++)
    {
        out->ninst[pass] = s->ninst[pass];
        for (pc = 0; pc < s->ninst[pass]; pc++)
            ArithSlot(s, pass, pc, out->blend[pass][pc]);
    }
    Routing(s, tex2d_bound, cube_bound, out);
    Constants(s, global, out);
    return 0;
}
