/*
 * test_fshader.c -- ATI_fragment_shader on the R200 (src/core/fshader.c):
 *  1. the API's state machine and errors, each case with the line of
 *     Mesa amber's main/atifragshader.c that raises it;
 *  2. register images of whole shaders, every word of struct R2AfsImage
 *     against values worked out by hand from Mesa's r200_fragshader.c
 *     (the working is in the comments; the numbers are r200_reg.h's, as
 *     literals, so a wrong macro shows as well as a wrong bit).
 *
 * Bit map used in the working (r200_reg.h):
 *   TXCBLEND/TXABLEND  arg A 0-4, B 5-9, C 10-14; per argument (A 16, B
 *     20, C 24) COMP +0, BIAS +1, SCALE +2, NEG +3; op 28-30: MADD 0,
 *     CND0 2, LERP 3, DOT3 4, DOT4 5, CONDITIONAL 6, DOT2_ADD 7.
 *     Arguments: ZERO 0, DIFFUSE 4, SPECULAR 6, TFACTOR 8, R0 10 .. R5 20,
 *     TFACTOR1 26; +1 = the odd one (colour half: alpha; alpha half:
 *     blue).
 *   TXCBLEND2/TXABLEND2  TFACTOR_SEL 0-2, TFACTOR1_SEL 4-6, scale 8-10
 *     (2X 1, 4X 2, 8X 3, /2 5, /4 6, /8 7), clamp 12-13 (0_1 1, 8_8 2),
 *     output reg 16-18 (R0 = 1), colour mask 20-22 (RGB 0, RG 1, RB 2, R
 *     3, GB 4, G 5, B 6), TXA_DOT_ALPHA 20, replicate A 26, B 28, C 30
 *     (RED 1, GREEN 2, BLUE 3).
 *   PP_CNTL  TEX_n_ENABLE 0x10 << n, TEX_BLEND_0..6 bits 12-18, TEX_BLEND_7
 *     bit 11, MULTI_PASS 0x80000.
 *   PP_CNTL_X  PPX_TEX_n 1 << n, OUTPUT_REG_n 1 << (6 + n), PFS_INST_n
 *     1 << (12 + n).
 *   TXFORMAT  ST_ROUTE n << 24, LOOKUP_DISABLE 0x08000000; TXFORMAT_X
 *     NONPROJ 0, VOLUME 0x20000, PROJ 0x30000.
 *   TXMULTI_CTL  PASS1_LOOKUP_DISABLE 1, PASS1 coords k << 1 (NONPROJ 0,
 *     VOLUME 4, PROJ 6), PASS1_ST_ROUTE n << 4, PASS2_COORDS_REG
 *     (r + 2) << 24.
 */

#include <stdio.h>
#include <string.h>
#include "testkit.h"
#include "glconst.h"
#include "gl13.h"
#include "fshader.h"

#define REG(n)      (R2AFS_GL_REG_0_ATI + (n))
#define CON(n)      (R2AFS_GL_CON_0_ATI + (n))
#define TEX(n)      (GL_TEXTURE0_ARB + (n))
#define PRI         GL_PRIMARY_COLOR
#define SEC         R2AFS_GL_SECONDARY_INTERPOLATOR_ATI
#define ZERO        GL_ZERO
#define ONE         GL_ONE
#define NONE        GL_NONE
#define RED         GL_RED
#define GREEN       GL_GREEN
#define BLUE        GL_BLUE
#define ALPHA       GL_ALPHA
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
#define RBIT        R2AFS_GL_RED_BIT_ATI
#define GBIT        R2AFS_GL_GREEN_BIT_ATI
#define BBIT        R2AFS_GL_BLUE_BIT_ATI
#define X2          R2AFS_GL_2X_BIT_ATI
#define X4          R2AFS_GL_4X_BIT_ATI
#define X8          R2AFS_GL_8X_BIT_ATI
#define HALF        R2AFS_GL_HALF_BIT_ATI
#define QUARTER     R2AFS_GL_QUARTER_BIT_ATI
#define EIGHTH      R2AFS_GL_EIGHTH_BIT_ATI
#define SAT         R2AFS_GL_SATURATE_BIT_ATI
#define COMP        R2AFS_GL_COMP_BIT_ATI
#define NEG         R2AFS_GL_NEGATE_BIT_ATI
#define BIAS        R2AFS_GL_BIAS_BIT_ATI
#define E_OP        GL_INVALID_OPERATION
#define E_ENUM      GL_INVALID_ENUM
#define E_VALUE     GL_INVALID_VALUE

static struct CoreFShader fs;
static struct R2AfsImage img;
static float gc[32];                /* the context's global constants */

/* --- the GL entry points, as an application calls them ------------------- */

static ULONG Begin(void) { return FShader_Begin(&fs); }
static ULONG End(void) { return FShader_End(&fs); }
static ULONG Pass(ULONG dst, ULONG coord, ULONG swz) { return FShader_PassTexCoord(&fs, dst, coord, swz); }
static ULONG Samp(ULONG dst, ULONG interp, ULONG swz) { return FShader_SampleMap(&fs, dst, interp, swz); }

static void Arg(struct CoreFSArg *a, ULONG index, ULONG rep, ULONG mod)
{
    a->index = index;
    a->rep = rep;
    a->mod = mod;
}

static ULONG C1(ULONG op, ULONG dst, ULONG mask, ULONG mod, ULONG a1, ULONG r1, ULONG m1)
{
    struct CoreFSArg a[1];

    Arg(&a[0], a1, r1, m1);
    return FShader_ColorOp(&fs, op, dst, mask, mod, 1, a);
}

static ULONG C2(ULONG op, ULONG dst, ULONG mask, ULONG mod, ULONG a1, ULONG r1, ULONG m1,
                ULONG a2, ULONG r2, ULONG m2)
{
    struct CoreFSArg a[2];

    Arg(&a[0], a1, r1, m1);
    Arg(&a[1], a2, r2, m2);
    return FShader_ColorOp(&fs, op, dst, mask, mod, 2, a);
}

static ULONG C3(ULONG op, ULONG dst, ULONG mask, ULONG mod, ULONG a1, ULONG r1, ULONG m1,
                ULONG a2, ULONG r2, ULONG m2, ULONG a3, ULONG r3, ULONG m3)
{
    struct CoreFSArg a[3];

    Arg(&a[0], a1, r1, m1);
    Arg(&a[1], a2, r2, m2);
    Arg(&a[2], a3, r3, m3);
    return FShader_ColorOp(&fs, op, dst, mask, mod, 3, a);
}

static ULONG A1(ULONG op, ULONG dst, ULONG mod, ULONG a1, ULONG r1, ULONG m1)
{
    struct CoreFSArg a[1];

    Arg(&a[0], a1, r1, m1);
    return FShader_AlphaOp(&fs, op, dst, mod, 1, a);
}

static ULONG A2(ULONG op, ULONG dst, ULONG mod, ULONG a1, ULONG r1, ULONG m1,
                ULONG a2, ULONG r2, ULONG m2)
{
    struct CoreFSArg a[2];

    Arg(&a[0], a1, r1, m1);
    Arg(&a[1], a2, r2, m2);
    return FShader_AlphaOp(&fs, op, dst, mod, 2, a);
}

static ULONG A3(ULONG op, ULONG dst, ULONG mod, ULONG a1, ULONG r1, ULONG m1,
                ULONG a2, ULONG r2, ULONG m2, ULONG a3, ULONG r3, ULONG m3)
{
    struct CoreFSArg a[3];

    Arg(&a[0], a1, r1, m1);
    Arg(&a[1], a2, r2, m2);
    Arg(&a[2], a3, r3, m3);
    return FShader_AlphaOp(&fs, op, dst, mod, 3, a);
}

static void Global(ULONG con, float r, float g, float b, float a)
{
    float v[4];

    v[0] = r;
    v[1] = g;
    v[2] = b;
    v[3] = a;
    CHECK_INT(FShader_SetGlobalConstant(gc, con, v), 0);
}

static ULONG Local(ULONG con, float r, float g, float b, float a)
{
    float v[4];

    v[0] = r;
    v[1] = g;
    v[2] = b;
    v[3] = a;
    return FShader_SetConstant(&fs, con, v);
}

static void Fresh(void)
{
    int i;

    FShader_Init(&fs);
    for (i = 0; i < 32; i++)
        gc[i] = 0.0f;
}

/* --- comparing a whole image ----------------------------------------------- */

static void Field(const char *what, const char *name, int i, int j, int k,
                  unsigned long got, unsigned long want)
{
    tk_run++;
    if (got != want)
    {
        tk_fail++;
        printf("FAIL %s: %s", what, name);
        if (i >= 0)
            printf("[%d]", i);
        if (j >= 0)
            printf("[%d]", j);
        if (k >= 0)
            printf("[%d]", k);
        printf(" = 0x%08lx, want 0x%08lx\n", got, want);
    }
}

/* every word of img against want */
static void Same(const char *what, const struct R2AfsImage *want)
{
    int p, i, k;

    Field(what, "passes", -1, -1, -1, img.passes, want->passes);
    for (p = 0; p < R2AFS_PASSES; p++)
    {
        Field(what, "ninst", p, -1, -1, img.ninst[p], want->ninst[p]);
        for (i = 0; i < R2AFS_INST; i++)
            for (k = 0; k < 4; k++)
                Field(what, "blend", p, i, k, img.blend[p][i][k], want->blend[p][i][k]);
    }
    Field(what, "pp_cntl", -1, -1, -1, img.pp_cntl, want->pp_cntl);
    Field(what, "pp_cntl_x", -1, -1, -1, img.pp_cntl_x, want->pp_cntl_x);
    for (i = 0; i < R2AFS_UNITS; i++)
    {
        Field(what, "txformat", i, -1, -1, img.txformat[i], want->txformat[i]);
        Field(what, "txformat_x", i, -1, -1, img.txformat_x[i], want->txformat_x[i]);
        Field(what, "txmulti", i, -1, -1, img.txmulti[i], want->txmulti[i]);
    }
    Field(what, "samples", -1, -1, -1, img.samples, want->samples);
    for (i = 0; i < R2AFS_CONSTS; i++)
        Field(what, "tfactor", i, -1, -1, img.tfactor[i], want->tfactor[i]);
    Field(what, "stq_d3d", -1, -1, -1, img.stq_d3d, want->stq_d3d);
}

static void Slot(struct R2AfsImage *w, int pass, int i, unsigned long cb, unsigned long cb2,
                 unsigned long ab, unsigned long ab2)
{
    w->blend[pass][i][0] = cb;
    w->blend[pass][i][1] = cb2;
    w->blend[pass][i][2] = ab;
    w->blend[pass][i][3] = ab2;
}

static void Compile(ULONG bound)
{
    memset(&img, 0xa5, sizeof img);     /* every word must be written */
    CHECK_INT(FShader_Compile(&fs, gc, bound, 0, &img), 0);
}

/* ===== 1. The API ============================================================ */

static void test_outside(void)
{
    Fresh();
    CHECK_INT(FShader_Compiling(&fs), 0);
    CHECK_INT(End(), E_OP);                                         /* line 369 */
    CHECK_INT(Pass(REG(0), TEX(0), STR), E_OP);                     /* 441 */
    CHECK_INT(Samp(REG(0), TEX(0), STR), E_OP);                     /* 514 */
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), E_OP);   /* 595 */
    CHECK_INT(A1(MOV, REG(0), NONE, REG(0), NONE, NONE), E_OP);         /* 595 */
    CHECK_INT(fs.defined, 0);

    /* Begin inside Begin (314): the open definition goes on */
    CHECK_INT(Begin(), 0);
    CHECK_INT(FShader_Compiling(&fs), 1);
    CHECK_INT(Samp(REG(0), TEX(0), STR), 0);
    CHECK_INT(Begin(), E_OP);
    CHECK_INT(fs.regs[0], 1);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(End(), 0);
    CHECK_INT(FShader_Compiling(&fs), 0);
    CHECK_INT(fs.valid, 1);
    CHECK_INT(fs.npasses, 1);
    CHECK_INT(fs.enderr, 0);
    CHECK_INT(End(), E_OP);                                         /* 369 again */

    /* a second Begin forgets the definition (324-353) */
    CHECK_INT(Begin(), 0);
    CHECK_INT(fs.regs[0], 0);
    CHECK_INT(fs.ninst[0], 0);
    CHECK_INT(fs.setup[0][0].op, 0);
    CHECK_INT(fs.inst[0][0].op[FS_COLOR], 0);
    CHECK_INT(fs.valid, 0);

    /* no arithmetic (381): an error, but End closes the definition */
    CHECK_INT(Samp(REG(0), TEX(0), STR), 0);
    CHECK_INT(End(), E_OP);
    CHECK_INT(FShader_Compiling(&fs), 0);
    CHECK_INT(fs.valid, 1);
    CHECK_INT(fs.npasses, 1);
    CHECK_INT(fs.enderr, E_OP);
    CHECK_INT(Begin(), 0);
    CHECK_INT(End(), E_OP);                                         /* 381, cur_pass 0 */
}

static void test_passes(void)
{
    Fresh();
    CHECK_INT(Begin(), 0);
    CHECK_INT(Samp(REG(0), TEX(0), STR), 0);
    CHECK_INT(fs.curpass, 0);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(fs.curpass, 1);
    /* a setup instruction after arithmetic starts the second pass (446) */
    CHECK_INT(Samp(REG(1), TEX(1), STR), 0);
    CHECK_INT(fs.curpass, 2);
    CHECK_INT(fs.regs[1], 2);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(fs.curpass, 3);
    /* a third pass (448 / 521) */
    CHECK_INT(Samp(REG(2), TEX(2), STR), E_OP);
    CHECK_INT(Pass(REG(2), TEX(2), STR), E_OP);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(fs.ninst[1], 2);
    CHECK_INT(End(), 0);
    CHECK_INT(fs.npasses, 2);
    CHECK_INT(fs.curpass, 0);

    /* setup for a second pass and no arithmetic in it (381, cur_pass 2) */
    CHECK_INT(Begin(), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, ZERO, NONE, NONE), 0);
    CHECK_INT(Pass(REG(0), TEX(0), STR), 0);
    CHECK_INT(End(), E_OP);
    CHECK_INT(fs.npasses, 2);

    /* the same register twice in one pass (448 / 521); once per pass is fine */
    CHECK_INT(Begin(), 0);
    CHECK_INT(Samp(REG(0), TEX(0), STR), 0);
    CHECK_INT(Pass(REG(0), TEX(1), STR), E_OP);
    CHECK_INT(Samp(REG(0), TEX(1), STR), E_OP);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(Samp(REG(0), REG(0), STR), 0);
    CHECK_INT(Samp(REG(0), REG(1), STR), E_OP);
    CHECK_INT(End(), E_OP);                                         /* 381: no pass-2 arithmetic */

    /* dst (453 / 526): REG_0..5 only */
    CHECK_INT(Begin(), 0);
    CHECK_INT(Samp(REG(6), TEX(0), STR), E_ENUM);
    CHECK_INT(Pass(REG(0) - 1, TEX(0), STR), E_ENUM);               /* GL_FRAGMENT_SHADER_ATI */
    CHECK_INT(Samp(TEX(0), TEX(0), STR), E_ENUM);
    CHECK_INT(Pass(0, TEX(0), STR), E_ENUM);
    /* coord (458 / 531): TEXTURE0..5 (six units) or a register */
    CHECK_INT(Pass(REG(0), TEX(6), STR), E_ENUM);
    CHECK_INT(Samp(REG(0), TEX(7), STR), E_ENUM);
    CHECK_INT(Samp(REG(0), TEX(8), STR), E_ENUM);
    CHECK_INT(Samp(REG(0), TEX(0) - 1, STR), E_ENUM);
    CHECK_INT(Samp(REG(0), REG(6), STR), E_ENUM);
    CHECK_INT(Samp(REG(0), CON(0), STR), E_ENUM);
    /* a register in the first pass (464 / 538) */
    CHECK_INT(Samp(REG(0), REG(1), STR), E_OP);
    CHECK_INT(Pass(REG(0), REG(0), STR), E_OP);
    /* the swizzle (468 / 542) -- 0x897a is one Mesa's mis-bracketed test
     * lets through */
    CHECK_INT(Samp(REG(0), TEX(0), STR - 1), E_ENUM);
    CHECK_INT(Samp(REG(0), TEX(0), STQ_DQ + 1), E_ENUM);
    CHECK_INT(Pass(REG(0), TEX(0), 0), E_ENUM);
    /* nothing of that was recorded */
    CHECK_INT(fs.regs[0], 0);
    CHECK_INT(fs.swizzlerq, 0);
    CHECK_INT(fs.curpass, 0);

    /* one coordinate set, one swizzle kind (478 / 552): STR and STR_DR are
     * both "r", STQ and STQ_DQ both "q" -- over both passes */
    CHECK_INT(Samp(REG(0), TEX(0), STR), 0);
    CHECK_INT(fs.swizzlerq, 1);
    CHECK_INT(Samp(REG(1), TEX(0), STQ), E_OP);
    CHECK_INT(Pass(REG(1), TEX(0), STQ_DQ), E_OP);
    CHECK_INT(Pass(REG(1), TEX(0), STR_DR), 0);
    CHECK_INT(Samp(REG(2), TEX(5), STQ_DQ), 0);
    CHECK_INT(fs.swizzlerq, 0x801);                                 /* set 5: 2 << 10 */
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(Pass(REG(3), TEX(0), STQ), E_OP);                     /* in pass 2 too */
    CHECK_INT(Samp(REG(3), TEX(5), STQ), 0);
    /* a register as coordinates in pass 2: STR or STR_DR only (472 / 546) */
    CHECK_INT(Samp(REG(0), REG(1), STQ), E_OP);
    CHECK_INT(Pass(REG(0), REG(1), STQ_DQ), E_OP);
    CHECK_INT(Samp(REG(0), REG(1), STR_DR), 0);
    CHECK_INT(Pass(REG(1), REG(5), STR), 0);
    CHECK_INT(fs.setup[1][1].op, FS_SETUP_PASS);
    CHECK_INT(fs.setup[1][1].src, REG(5));
    CHECK_INT(fs.setup[1][1].swizzle, STR);
    CHECK_INT(fs.setup[1][0].op, FS_SETUP_SAMPLE);
    CHECK_INT(fs.regs[1], 0x0b);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(End(), 0);
}

static void test_slots(void)
{
    int i;

    /* colour ops each open a slot; an alpha op joins the colour op just
     * before it (611-613), else opens a slot of its own */
    Fresh();
    CHECK_INT(Begin(), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(A1(MOV, REG(1), NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(fs.ninst[0], 1);
    CHECK_INT(fs.inst[0][0].op[FS_COLOR], MOV);
    CHECK_INT(fs.inst[0][0].op[FS_ALPHA], MOV);
    CHECK_INT(fs.inst[0][0].dst[FS_ALPHA], REG(1));
    CHECK_INT(A1(MOV, REG(2), NONE, REG(0), NONE, NONE), 0);      /* alpha after alpha */
    CHECK_INT(fs.ninst[0], 2);
    CHECK_INT(fs.inst[0][1].op[FS_COLOR], 0);
    CHECK_INT(fs.inst[0][1].dst[FS_COLOR], 0);
    CHECK_INT(fs.inst[0][1].op[FS_ALPHA], MOV);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);  /* a colour op never joins */
    CHECK_INT(fs.ninst[0], 3);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(fs.ninst[0], 4);
    CHECK_INT(A1(ADD, REG(3), NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(fs.ninst[0], 4);
    CHECK_INT(fs.inst[0][3].op[FS_ALPHA], ADD);
    CHECK_INT(End(), 0);

    /* an alpha op first: its own slot, the colour op after it another */
    CHECK_INT(Begin(), 0);
    CHECK_INT(A1(MOV, REG(0), NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(fs.ninst[0], 2);
    CHECK_INT(fs.inst[0][0].op[FS_COLOR], 0);
    CHECK_INT(fs.inst[0][1].op[FS_ALPHA], 0);
    CHECK_INT(End(), 0);

    /* write masks (725-730): an alpha op writes alpha only, a colour op
     * with GL_NONE all of RGB */
    CHECK_INT(Begin(), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(A1(MOV, REG(0), NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(C1(MOV, REG(0), RBIT | BBIT, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(fs.inst[0][0].dstmask[FS_COLOR], 7);
    CHECK_INT(fs.inst[0][0].dstmask[FS_ALPHA], 8);
    CHECK_INT(fs.inst[0][1].dstmask[FS_COLOR], 5);
    CHECK_INT(End(), 0);

    /* eight slots a pass (614): the ninth colour op, the ninth alpha op
     * after an alpha op; the alpha op of slot 8 itself is fine */
    CHECK_INT(Begin(), 0);
    for (i = 0; i < 8; i++)
    {
        CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
        CHECK_INT(A1(MOV, REG(0), NONE, REG(0), NONE, NONE), 0);
    }
    CHECK_INT(fs.ninst[0], 8);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), E_OP);
    CHECK_INT(A1(MOV, REG(0), NONE, REG(0), NONE, NONE), E_OP);
    CHECK_INT(C1(MOV, REG(9), NONE, NONE, REG(0), NONE, NONE), E_OP);  /* 614 before 624 */
    /* the second pass has eight of its own */
    CHECK_INT(Samp(REG(0), TEX(0), STR), 0);
    for (i = 0; i < 8; i++)
        CHECK_INT(A1(MOV, REG(0), NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(A1(MOV, REG(0), NONE, REG(0), NONE, NONE), E_OP);
    CHECK_INT(fs.ninst[1], 8);
    CHECK_INT(End(), 0);

    CHECK_INT(Begin(), 0);
    for (i = 0; i < 8; i++)
        CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(A1(MOV, REG(0), NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(A1(MOV, REG(0), NONE, REG(0), NONE, NONE), E_OP);
    CHECK_INT(End(), 0);
}

static void test_op_errors(void)
{
    Fresh();
    CHECK_INT(Begin(), 0);
    /* dst (624) */
    CHECK_INT(C1(MOV, REG(6), NONE, NONE, REG(0), NONE, NONE), E_ENUM);
    CHECK_INT(A1(MOV, CON(0), NONE, REG(0), NONE, NONE), E_ENUM);
    CHECK_INT(C1(MOV, 0, NONE, NONE, REG(0), NONE, NONE), E_ENUM);
    /* dstMod (628): one scale bit at most, SATURATE besides */
    CHECK_INT(C1(MOV, REG(0), NONE, X2 | X4, REG(0), NONE, NONE), E_ENUM);
    CHECK_INT(A1(MOV, REG(0), HALF | EIGHTH | SAT, REG(0), NONE, NONE), E_ENUM);
    CHECK_INT(C1(MOV, REG(0), NONE, 0x80, REG(0), NONE, NONE), E_ENUM);
    /* op (636): MOV, ADD..DOT2_ADD */
    CHECK_INT(C1(0x8962, REG(0), NONE, NONE, REG(0), NONE, NONE), E_ENUM);
    CHECK_INT(C1(MOV - 1, REG(0), NONE, NONE, REG(0), NONE, NONE), E_ENUM);
    CHECK_INT(A1(DOT2_ADD + 1, REG(0), NONE, REG(0), NONE, NONE), E_ENUM);
    /* arguments (153-157) */
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, TEX(0), NONE, NONE), E_ENUM);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(6), NONE, NONE), E_ENUM);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, CON(8), NONE, NONE), E_ENUM);
    CHECK_INT(C2(ADD, REG(0), NONE, NONE, REG(0), NONE, NONE, 2, NONE, NONE), E_ENUM);
    CHECK_INT(A3(MAD, REG(0), NONE, REG(0), NONE, NONE, ONE, NONE, NONE, 0x1234, NONE, NONE), E_ENUM);
    /* SECONDARY_INTERPOLATOR's replicate (168-175) */
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, SEC, ALPHA, NONE), E_OP);
    CHECK_INT(A1(MOV, REG(0), NONE, SEC, ALPHA, NONE), E_OP);
    CHECK_INT(A1(MOV, REG(0), NONE, SEC, NONE, NONE), E_OP);
    CHECK_INT(A2(ADD, REG(0), NONE, REG(0), NONE, NONE, SEC, NONE, NONE), E_OP);
    /* DOT4 with SECONDARY_INTERPOLATOR as NONE or ALPHA (655) */
    CHECK_INT(C2(DOT4, REG(0), NONE, NONE, SEC, NONE, NONE, REG(0), NONE, NONE), E_OP);
    CHECK_INT(C2(DOT4, REG(0), NONE, NONE, REG(0), NONE, NONE, SEC, ALPHA, NONE), E_OP);
    /* three different constants (674); two the same is fine */
    CHECK_INT(C3(MAD, REG(0), NONE, NONE, CON(0), NONE, NONE, CON(1), NONE, NONE, CON(2), NONE, NONE), E_OP);
    CHECK_INT(A3(LERP, REG(0), NONE, CON(5), NONE, NONE, CON(6), NONE, NONE, CON(7), NONE, NONE), E_OP);
    /* the library's own slips */
    CHECK_INT(FShader_ColorOp(&fs, MOV, REG(0), NONE, NONE, 0, NULL), E_VALUE);
    CHECK_INT(FShader_AlphaOp(&fs, MOV, REG(0), NONE, 4, NULL), E_VALUE);
    /* none of that recorded anything */
    CHECK_INT(fs.ninst[0], 0);
    CHECK_INT(fs.curpass, 0);
    CHECK_INT(fs.lastop, FS_COLOR);

    /* the good ones */
    CHECK_INT(C3(MAD, REG(0), NONE, NONE, CON(0), NONE, NONE, CON(1), NONE, NONE, CON(0), NONE, NONE), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, HALF | SAT, SEC, NONE, NONE), 0);
    CHECK_INT(A1(MOV, REG(0), SAT, SEC, RED, NONE), 0);
    CHECK_INT(C2(DOT4, REG(0), NONE, NONE, SEC, RED, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(fs.ninst[0], 3);

    /* the dot products in alpha (641-647) */
    CHECK_INT(A2(DOT3, REG(0), NONE, REG(0), NONE, NONE, REG(0), NONE, NONE), E_OP);  /* after DOT4 */
    CHECK_INT(A1(MOV, REG(0), NONE, REG(0), NONE, NONE), E_OP);                         /* after DOT4 */
    CHECK_INT(A2(DOT4, REG(0), NONE, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(A2(DOT4, REG(0), NONE, REG(0), NONE, NONE, REG(0), NONE, NONE), E_OP);  /* own slot */
    CHECK_INT(C2(DOT3, REG(0), NONE, NONE, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(A3(DOT2_ADD, REG(0), NONE, REG(0), NONE, NONE, REG(0), NONE, NONE, ONE, NONE, NONE), E_OP);
    CHECK_INT(A2(DOT3, REG(0), NONE, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(C3(DOT2_ADD, REG(0), NONE, NONE, REG(0), NONE, NONE, REG(0), NONE, NONE, ONE, NONE, NONE), 0);
    CHECK_INT(A3(DOT2_ADD, REG(0), NONE, REG(0), NONE, NONE, REG(0), NONE, NONE, ONE, NONE, NONE), 0);
    CHECK_INT(C2(DOT3, REG(0), NONE, NONE, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(A1(MOV, REG(0), NONE, REG(0), NONE, NONE), 0);      /* any non-dot op may join DOT3 */
    CHECK_INT(fs.ninst[0], 6);
    CHECK_INT(End(), 0);

    /* an interpolator in the first pass of a two-pass shader (373): End
     * reports it and closes the definition; in a one-pass shader or the
     * second pass it is fine */
    CHECK_INT(Begin(), 0);
    CHECK_INT(C2(MUL, REG(0), NONE, NONE, REG(0), NONE, NONE, PRI, NONE, NONE), 0);
    CHECK_INT(End(), 0);
    CHECK_INT(Begin(), 0);
    CHECK_INT(C2(MUL, REG(0), NONE, NONE, REG(0), NONE, NONE, PRI, NONE, NONE), 0);
    CHECK_INT(Samp(REG(0), REG(0), STR), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(End(), E_OP);
    CHECK_INT(FShader_Compiling(&fs), 0);
    CHECK_INT(fs.npasses, 2);
    CHECK_INT(fs.enderr, E_OP);
    CHECK_INT(Begin(), 0);
    CHECK_INT(A3(LERP, REG(0), NONE, REG(0), NONE, NONE, REG(0), NONE, NONE, SEC, BLUE, NONE), 0);
    CHECK_INT(Samp(REG(0), REG(0), STR), 0);
    CHECK_INT(C2(MUL, REG(0), NONE, NONE, PRI, NONE, NONE, SEC, NONE, NONE), 0);
    CHECK_INT(End(), E_OP);
    CHECK_INT(Begin(), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(Samp(REG(0), REG(0), STR), 0);
    CHECK_INT(C2(MUL, REG(0), NONE, NONE, PRI, NONE, NONE, SEC, NONE, NONE), 0);
    CHECK_INT(End(), 0);

    /* what is recorded (695-730); a GL_ZERO second argument loses its rep
     * and mod (701: "if (arg2)") */
    CHECK_INT(Begin(), 0);
    CHECK_INT(C3(LERP, REG(4), GBIT, X4 | SAT, CON(1), GREEN, BIAS, ZERO, RED, COMP, REG(3), ALPHA, NEG), 0);
    CHECK_INT(fs.inst[0][0].op[FS_COLOR], LERP);
    CHECK_INT(fs.inst[0][0].argc[FS_COLOR], 3);
    CHECK_INT(fs.inst[0][0].arg[FS_COLOR][0].index, CON(1));
    CHECK_INT(fs.inst[0][0].arg[FS_COLOR][0].rep, GREEN);
    CHECK_INT(fs.inst[0][0].arg[FS_COLOR][0].mod, BIAS);
    CHECK_INT(fs.inst[0][0].arg[FS_COLOR][1].index, 0);
    CHECK_INT(fs.inst[0][0].arg[FS_COLOR][1].rep, 0);
    CHECK_INT(fs.inst[0][0].arg[FS_COLOR][1].mod, 0);
    CHECK_INT(fs.inst[0][0].arg[FS_COLOR][2].index, REG(3));
    CHECK_INT(fs.inst[0][0].arg[FS_COLOR][2].rep, ALPHA);
    CHECK_INT(fs.inst[0][0].arg[FS_COLOR][2].mod, NEG);
    CHECK_INT(fs.inst[0][0].dst[FS_COLOR], REG(4));
    CHECK_INT(fs.inst[0][0].dstmod[FS_COLOR], X4 | SAT);
    CHECK_INT(fs.inst[0][0].dstmask[FS_COLOR], 2);
    CHECK_INT(End(), 0);
}

static void test_constants(void)
{
    float v[4];

    Fresh();
    v[0] = 0.1f;
    v[1] = 0.2f;
    v[2] = 0.3f;
    v[3] = 0.4f;
    /* dst (805), checked before anything else */
    CHECK_INT(FShader_SetGlobalConstant(gc, CON(8), v), E_ENUM);
    CHECK_INT(FShader_SetGlobalConstant(gc, REG(0), v), E_ENUM);
    CHECK_INT(FShader_SetConstant(&fs, CON(0) - 1, v), E_ENUM);
    /* outside Begin/End the constant is the global one (817) */
    CHECK_INT(FShader_SetConstant(&fs, CON(0), v), E_OP);
    CHECK_INT(FShader_SetGlobalConstant(gc, CON(7), v), 0);
    CHECK(gc[28] == 0.1f && gc[29] == 0.2f && gc[30] == 0.3f && gc[31] == 0.4f);
    CHECK(gc[27] == 0.0f);
    /* inside, the shader's own (812-815) */
    CHECK_INT(Begin(), 0);
    CHECK_INT(Local(CON(9), 1, 1, 1, 1), E_ENUM);
    CHECK_INT(Local(CON(1), 0.5f, 0.25f, 0.125f, 1.0f), 0);
    CHECK_INT(fs.localconst, 2);
    CHECK(fs.consts[1][0] == 0.5f && fs.consts[1][1] == 0.25f && fs.consts[1][2] == 0.125f
          && fs.consts[1][3] == 1.0f);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, CON(1), NONE, NONE), 0);
    CHECK_INT(End(), 0);
    CHECK_INT(fs.localconst, 2);
    /* Begin forgets which constants were local (343) */
    CHECK_INT(Begin(), 0);
    CHECK_INT(fs.localconst, 0);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, CON(1), NONE, NONE), 0);
    CHECK_INT(End(), 0);
}

static void test_compile_refuses(void)
{
    Fresh();
    memset(&img, 0xa5, sizeof img);
    CHECK_INT(FShader_Compile(&fs, gc, 0, 0, &img), E_OP);         /* never defined */
    CHECK_HEX(img.pp_cntl, 0);
    CHECK_HEX(img.blend[1][7][3], 0);
    CHECK_HEX(img.tfactor[7], 0);
    CHECK_INT(Begin(), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    memset(&img, 0xa5, sizeof img);
    CHECK_INT(FShader_Compile(&fs, gc, 0, 0, &img), E_OP);         /* still open */
    CHECK_HEX(img.passes, 0);
    CHECK_INT(End(), 0);
    CHECK_INT(FShader_Compile(&fs, gc, 0, 0, &img), 0);
}

/* ===== 2. Register images ===================================================== */

/* MOV of a texture: unit 0 reads coordinate set 1 as s, t, q */
static void test_img_mov(void)
{
    struct R2AfsImage w;

    Fresh();
    CHECK_INT(Begin(), 0);
    CHECK_INT(Samp(REG(0), TEX(1), STQ), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(A1(MOV, REG(0), NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(End(), 0);
    Compile(0x01);

    memset(&w, 0, sizeof w);
    w.passes = 1;
    w.ninst[0] = 1;
    /* MOV puts its argument in C: R0 = 10 << 10 = 0x2800, op MADD 0.
     * TXCBLEND2: output R0 (1 << 16), mask RGB 0, the one-pass shader's
     * last slot clamps 0_1 (1 << 12). The alpha half alike: R0_ALPHA is
     * 10 too (rep NONE: the even argument). */
    Slot(&w, 0, 0, 0x00002800, 0x00011000, 0x00002800, 0x00011000);
    /* one slot: TEX_BLEND_0 (0xff >> 7) << 12; unit 0 has its texture */
    w.pp_cntl = 0x00001000 | 0x10;
    /* route set 1: 1 << 24; STQ is non-projective: NONPROJ 0 */
    w.txformat[0] = 0x01000000;
    w.samples = 0x01;
    /* set 1 is "q" (swizzlerq 2 << 2): not D3D */
    w.stq_d3d = 0;
    Same("mov", &w);

    /* no texture on unit 0 (Mesa's "if (texObj)"): routing as before, but
     * the unit stays off and samples nothing */
    Compile(0x3e);
    w.pp_cntl = 0x00001000;
    w.samples = 0;
    Same("mov unbound", &w);
}

/* texture x primary colour */
static void test_img_mul(void)
{
    struct R2AfsImage w;

    Fresh();
    CHECK_INT(Begin(), 0);
    CHECK_INT(Samp(REG(1), TEX(1), STR_DR), 0);
    CHECK_INT(C2(MUL, REG(0), NONE, NONE, REG(1), NONE, NONE, PRI, NONE, NONE), 0);
    CHECK_INT(A2(MUL, REG(0), NONE, REG(1), NONE, NONE, PRI, NONE, NONE), 0);
    CHECK_INT(End(), 0);
    Compile(0x02);

    memset(&w, 0, sizeof w);
    w.passes = 1;
    w.ninst[0] = 1;
    /* MUL: arg 1 in A (R1 = 12), arg 2 in B (DIFFUSE 4 << 5 = 0x80); the
     * alpha half reads R1_ALPHA 12, DIFFUSE_ALPHA 4 alike */
    Slot(&w, 0, 0, 0x0000008c, 0x00011000, 0x0000008c, 0x00011000);
    w.pp_cntl = 0x00001000 | 0x20;                  /* blend 0, TEX_1 */
    w.txformat[1] = 0x01000000;                     /* route set 1 */
    w.txformat_x[1] = 0x00030000;                   /* STR_DR: PROJ */
    w.samples = 0x02;
    w.stq_d3d = 0x02;                               /* set 1 "r" */
    Same("mul", &w);
}

/* LERP with a local constant, MOV of a global one, a MAD with two
 * constants (TFACTOR and TFACTOR1), the constants' packing */
static void test_img_lerp_consts(void)
{
    struct R2AfsImage w;

    Fresh();
    Global(CON(2), 0.25f, 0.5f, 0.75f, 1.0f);
    Global(CON(3), 0.0f, 1.0f, 0.0f, 1.0f);         /* the local one wins */
    Global(CON(5), 1.0f, 1.0f, 1.0f, 0.0f);
    Global(CON(7), -0.5f, 2.0f, 0.003f, 0.998f);    /* outside [0, 1]: clamped */
    CHECK_INT(Begin(), 0);
    CHECK_INT(Local(CON(3), 1.0f, 0.0f, 0.5f, 0.2f), 0);
    CHECK_INT(Samp(REG(0), TEX(0), STR), 0);
    CHECK_INT(Samp(REG(2), TEX(0), STR), 0);
    CHECK_INT(C3(LERP, REG(0), NONE, NONE, CON(3), NONE, NONE, REG(0), NONE, NONE, REG(2), NONE, NONE), 0);
    CHECK_INT(A1(MOV, REG(0), NONE, CON(2), NONE, NONE), 0);
    CHECK_INT(C3(MAD, REG(1), NONE, NONE, CON(1), NONE, NONE, REG(0), NONE, NONE, CON(5), NONE, NONE), 0);
    CHECK_INT(C2(MUL, REG(0), NONE, NONE, REG(0), NONE, NONE, REG(1), NONE, NONE), 0);
    CHECK_INT(End(), 0);
    Compile(0x05);

    memset(&w, 0, sizeof w);
    w.passes = 1;
    w.ninst[0] = 3;
    /* slot 0 LERP (arguments reversed): CON3 into C first -- no constant
     * yet, so TFACTOR 8 << 10 = 0x2000, TFACTOR_SEL 3; R0 into B 10 << 5 =
     * 0x140; R2 into A 14 = 0xe; op LERP 3 << 28. TXCBLEND2: sel 3, out R0
     * 0x10000, not the last slot: CLAMP_8_8 2 << 12.
     * Alpha MOV CON2 (the alpha half starts without a constant): C =
     * TFACTOR 0x2000, sel 2; out R0, 8_8. */
    Slot(&w, 0, 0, 0x3000214e, 0x00012003, 0x00002000, 0x00012002);
    /* slot 1 MAD: arg 3 (CON5) into C first: TFACTOR 0x2000, sel 5; arg 1
     * (CON1) into A: another constant, TFACTOR1 26 = 0x1a, TFACTOR1_SEL 1
     * << 4; arg 2 (R0) into B 0x140. TXCBLEND2 5 | 0x10 | out R1 2 << 16 |
     * 8_8. No alpha op. */
    Slot(&w, 0, 1, 0x0000215a, 0x00022015, 0, 0);
    /* slot 2 MUL R0 (A 10) x R1 (B 12 << 5 = 0x180); the last: 0_1 */
    Slot(&w, 0, 2, 0x0000018a, 0x00011000, 0, 0);
    /* three slots: 7 << 12; units 0 and 2 */
    w.pp_cntl = 0x00007000 | 0x10 | 0x40;
    w.samples = 0x05;
    w.stq_d3d = 0x01;
    /* radeonPackColor: A R G B. CON2 0.25/0.5/0.75/1: 63.75 -> 64, 127.5 ->
     * 128, 191.25 -> 191, 255. CON3 local 1/0/0.5/0.2: ff, 00, 80, 51. CON5
     * 1/1/1/0. CON7 clamped: 0, 255, 0.765 -> 1, 254.49 -> 254. CON1 never
     * set: 0. */
    w.tfactor[2] = 0xff4080bf;
    w.tfactor[3] = 0x33ff0080;
    w.tfactor[5] = 0x00ffffff;
    w.tfactor[7] = 0xfe00ff01;
    Same("lerp/consts", &w);

    /* the global constants change, the shader does not: only the TFACTORs
     * follow (Mesa updates them on every validate) */
    Global(CON(3), 0.0f, 0.0f, 0.0f, 0.0f);
    Global(CON(1), 0.0f, 0.0f, 1.0f, 0.5f);
    Compile(0x05);
    w.tfactor[1] = 0x800000ff;                      /* 127.5 -> 128 */
    Same("lerp/consts 2", &w);

    /* no global constants at all: Mesa's initial zeros */
    memset(&img, 0xa5, sizeof img);
    CHECK_INT(FShader_Compile(&fs, NULL, 0x05, 0, &img), 0);
    w.tfactor[1] = 0;
    w.tfactor[2] = 0;
    w.tfactor[5] = 0;
    w.tfactor[7] = 0;
    Same("lerp/consts NULL", &w);
}

/* DOT3 bump mapping: (2 * (N - 0.5)) . (2 * (L - 0.5)), saturated, also
 * into alpha, then times the base texture */
static void test_img_dot3(void)
{
    struct R2AfsImage w;

    Fresh();
    CHECK_INT(Begin(), 0);
    CHECK_INT(Samp(REG(0), TEX(0), STR), 0);
    CHECK_INT(Samp(REG(1), TEX(1), STR), 0);
    CHECK_INT(C2(DOT3, REG(0), NONE, SAT, REG(0), NONE, BIAS | X2, PRI, NONE, BIAS | X2), 0);
    CHECK_INT(A2(DOT3, REG(0), NONE, REG(0), NONE, NONE, PRI, NONE, NONE), 0);
    CHECK_INT(C2(MUL, REG(0), NONE, NONE, REG(0), NONE, NONE, REG(1), NONE, NONE), 0);
    CHECK_INT(End(), 0);
    Compile(0x03);

    memset(&w, 0, sizeof w);
    w.passes = 1;
    w.ninst[0] = 2;
    /* slot 0 DOT3: R0 into A 10 with BIAS_A 1 << 17, SCALE_A 1 << 18;
     * DIFFUSE into B 0x80 with BIAS_B 1 << 21, SCALE_B 1 << 22; op 4 << 28.
     * TXCBLEND2: out R0, saturated: 0_1 although not the last.
     * Alpha DOT3: no arguments of its own, TXA_DOT_ALPHA 1 << 20, out R0,
     * not saturated, not last: 8_8. */
    Slot(&w, 0, 0, 0x4066008a, 0x00011000, 0, 0x00112000);
    /* slot 1 MUL R0 (10) x R1 (12 << 5): the last, 0_1 */
    Slot(&w, 0, 1, 0x0000018a, 0x00011000, 0, 0);
    w.pp_cntl = 0x00003000 | 0x10 | 0x20;
    w.samples = 0x03;
    w.stq_d3d = 0x03;
    w.txformat[1] = 0x01000000;
    Same("dot3", &w);
}

/* CND, CND0, DOT2_ADD, DOT4, ADD, SUB and every replicate selector */
static void test_img_ops(void)
{
    struct R2AfsImage w;

    Fresh();
    CHECK_INT(Begin(), 0);
    CHECK_INT(Samp(REG(1), TEX(0), STR), 0);
    CHECK_INT(Samp(REG(2), TEX(2), STQ), 0);
    CHECK_INT(Samp(REG(5), TEX(3), STQ_DQ), 0);
    CHECK_INT(C3(CND, REG(3), NONE, NONE, REG(1), NONE, NONE, REG(2), NONE, NONE, REG(5), ALPHA, NONE), 0);
    CHECK_INT(A3(CND0, REG(3), NONE, REG(1), NONE, NONE, REG(2), RED, NONE, REG(5), BLUE, NONE), 0);
    CHECK_INT(C3(DOT2_ADD, REG(4), BBIT, NONE, REG(1), RED, NONE, REG(2), GREEN, NONE, REG(5), BLUE, NONE), 0);
    CHECK_INT(A3(DOT2_ADD, REG(4), NONE, REG(1), NONE, NONE, REG(2), NONE, NONE, REG(5), NONE, NONE), 0);
    CHECK_INT(C2(DOT4, REG(1), NONE, NONE, REG(2), NONE, NONE, CON(4), NONE, NONE), 0);
    CHECK_INT(A2(DOT4, REG(1), NONE, REG(2), NONE, NONE, CON(4), NONE, NONE), 0);
    CHECK_INT(C2(ADD, REG(0), RBIT | GBIT, NONE, REG(3), NONE, NONE, REG(4), NONE, NONE), 0);
    CHECK_INT(A2(SUB, REG(0), NONE, REG(1), GREEN, NONE, REG(3), ALPHA, NONE), 0);
    CHECK_INT(End(), 0);
    memset(&img, 0xa5, sizeof img);
    CHECK_INT(FShader_Compile(&fs, NULL, 0x26, 0, &img), 0);

    memset(&w, 0, sizeof w);
    w.passes = 1;
    w.ninst[0] = 4;
    /* slot 0, colour CND (A, B, C in order): R1 12; R2 14 << 5 = 0x1c0; R5
     * as ALPHA -- the odd argument 21 -- << 10 = 0x5400; op CONDITIONAL
     * 6 << 28. TXCBLEND2 out R3 4 << 16, 8_8.
     * Alpha CND0: R1 12; R2 as RED: REPL_RED 1 << (26 + 2) in TXABLEND2 and
     * the odd argument 15 << 5 = 0x1e0; R5 as BLUE: just odd, 21 << 10;
     * op 2 << 28. TXABLEND2 0x10000000 | out R3 | 8_8. */
    Slot(&w, 0, 0, 0x600055cc, 0x00042000, 0x200055ec, 0x10042000);
    /* slot 1, colour DOT2_ADD: R1 RED (REPL 1 << 26), R2 GREEN (2 << 28,
     * 14 << 5), R5 BLUE (3 << 30, 20 << 10); op 7 << 28. TXCBLEND2
     * 0xe4000000 | out R4 5 << 16 | mask B 6 << 20 | 8_8.
     * Alpha DOT2_ADD: DOT_ALPHA, out R4, 8_8. */
    Slot(&w, 0, 1, 0x700051cc, 0xe4652000, 0, 0x00152000);
    /* slot 2, colour DOT4: R2 in A 14, CON4 in B: TFACTOR 8 << 5, sel 4;
     * then the same two into the alpha half (CON4 is the half's constant
     * already: TFACTOR again, sel 4 in TXABLEND2); op DOT4 5 << 28 in
     * TXCBLEND. TXCBLEND2 4 | out R1 2 << 16 | 8_8.
     * Alpha DOT4: DOT_ALPHA | out R1 | 8_8 on top of sel 4. */
    Slot(&w, 0, 2, 0x5000010e, 0x00022004, 0x0000010e, 0x00122004);
    /* slot 3, colour ADD: R3 into B 16 << 5 = 0x200, R4 into C 18 << 10 =
     * 0x4800, COMP_ARG_A (A = 1 - 0). TXCBLEND2 out R0, mask RG 1 << 20,
     * the last: 0_1.
     * Alpha SUB: NEG_ARG_C 1 << 27; R1 GREEN into B: REPL_GREEN 2 << 28 in
     * TXABLEND2, odd 13 << 5 = 0x1a0; R3 ALPHA into C: even 16 << 10 =
     * 0x4000; COMP_ARG_A. TXABLEND2 0x20000000 | out R0 | 0_1. */
    Slot(&w, 0, 3, 0x00014a00, 0x00111000, 0x080141a0, 0x20011000);
    w.pp_cntl = 0x0000f000 | 0x20 | 0x40 | 0x200;   /* four slots; units 1, 2, 5 */
    w.txformat[2] = 0x02000000;                     /* set 2, STQ: NONPROJ */
    w.txformat[5] = 0x03000000;                     /* set 3 */
    w.txformat_x[5] = 0x00030000;                   /* STQ_DQ: PROJ */
    w.samples = 0x26;
    w.stq_d3d = 0x01;                               /* set 0 "r"; 2 and 3 "q" */
    Same("ops", &w);
}

/* every dstMod, SATURATE, an alpha-only slot, eight slots (TEX_BLEND_7),
 * a pass-through unit with STR (VOLUME) */
static void test_img_dstmod(void)
{
    struct R2AfsImage w;

    Fresh();
    CHECK_INT(Begin(), 0);
    CHECK_INT(Pass(REG(0), TEX(0), STR), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, X2, REG(0), NONE, NONE), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, X4, REG(0), NONE, NONE), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, X8, REG(0), NONE, NONE), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, HALF, REG(0), NONE, NONE), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, QUARTER, REG(0), NONE, NONE), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, EIGHTH | SAT, REG(0), NONE, NONE), 0);
    CHECK_INT(A1(MOV, REG(0), X4, REG(0), NONE, NONE), 0);
    CHECK_INT(A1(MOV, REG(0), SAT | HALF, REG(0), NONE, NONE), 0);
    CHECK_INT(C1(MOV, REG(0), GBIT, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(A1(MOV, REG(0), NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(End(), 0);
    Compile(0);

    memset(&w, 0, sizeof w);
    w.passes = 1;
    w.ninst[0] = 8;
    /* each MOV: C = R0 0x2800; TXCBLEND2 out R0 0x10000, 8_8 0x2000 and
     * the scale: 2X 1 << 8, 4X 2 << 8, 8X 3 << 8, /2 5 << 8, /4 6 << 8 */
    Slot(&w, 0, 0, 0x00002800, 0x00012100, 0, 0);
    Slot(&w, 0, 1, 0x00002800, 0x00012200, 0, 0);
    Slot(&w, 0, 2, 0x00002800, 0x00012300, 0, 0);
    Slot(&w, 0, 3, 0x00002800, 0x00012500, 0, 0);
    Slot(&w, 0, 4, 0x00002800, 0x00012600, 0, 0);
    /* /8 7 << 8, saturated: 0_1; its alpha op 4X, 8_8 */
    Slot(&w, 0, 5, 0x00002800, 0x00011700, 0x00002800, 0x00012200);
    /* the alpha op after an alpha op: a slot without colour; SAT | /2 */
    Slot(&w, 0, 6, 0, 0, 0x00002800, 0x00011500);
    /* the last: 0_1; colour mask G 5 << 20 */
    Slot(&w, 0, 7, 0x00002800, 0x00511000, 0x00002800, 0x00011000);
    /* eight slots: 0xff << 11 (TEX_BLEND_7 is bit 11); unit 0 passes
     * coordinates, so it is on without a texture */
    w.pp_cntl = 0x0007f800 | 0x10;
    w.txformat[0] = 0x08000000;                     /* LOOKUP_DISABLE, route 0 */
    w.txformat_x[0] = 0x00020000;                   /* STR passed: VOLUME */
    w.stq_d3d = 0x01;
    Same("dstmod", &w);
}

/* every argMod in every position, GL_ONE and GL_ZERO with them, and two
 * of Mesa's quirks: a SUB's negated second argument stays negated, a
 * GL_ZERO second argument loses its mods */
static void test_img_argmod(void)
{
    struct R2AfsImage w;

    Fresh();
    CHECK_INT(Begin(), 0);
    CHECK_INT(Samp(REG(0), TEX(0), STR), 0);
    CHECK_INT(C3(MAD, REG(0), NONE, NONE, REG(0), NONE, COMP, REG(0), NONE, NEG, REG(0), NONE, BIAS | X2), 0);
    CHECK_INT(A3(MAD, REG(1), NONE, ONE, NONE, NEG, ONE, NONE, COMP, REG(0), NONE, COMP | NEG | BIAS), 0);
    CHECK_INT(C2(SUB, REG(2), NONE, NONE, REG(0), NONE, NONE, REG(0), NONE, NEG), 0);
    CHECK_INT(A2(ADD, REG(2), NONE, ZERO, NONE, COMP, ZERO, NONE, COMP), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, ZERO, NONE, COMP | BIAS | X2 | NEG), 0);
    CHECK_INT(A1(MOV, REG(0), NONE, ONE, NONE, NONE), 0);
    CHECK_INT(End(), 0);
    Compile(0x01);

    memset(&w, 0, sizeof w);
    w.passes = 1;
    w.ninst[0] = 3;
    /* slot 0, colour MAD: arg 3 (R0, BIAS | 2X) into C: 0x2800 | BIAS_C
     * 1 << 25 | SCALE_C 1 << 26; arg 1 (R0, COMP) into A: 10 | COMP_A
     * 1 << 16; arg 2 (R0, NEGATE) into B: 0x140 | NEG_B 1 << 23.
     * Alpha MAD: arg 3 (R0, COMP | NEGATE | BIAS) into C: 0x2800 | COMP_C
     * 1 << 24 | NEG_C 1 << 27 | BIAS_C; arg 1 (ONE, NEGATE) into A:
     * COMP_A (ONE) | NEG_A 1 << 19; arg 2 (ONE, COMP) into B: ONE sets
     * COMP_B, COMP toggles it off -- B is plain 0. Out R1 2 << 16, 8_8. */
    Slot(&w, 0, 0, 0x0681294a, 0x00012000, 0x0b092800, 0x00022000);
    /* slot 1, colour SUB: R0 into B 0x140, (R0, NEGATE) into C 0x2800
     * with its NEG_C, then the op's NEG_C toggles it off: R0 - (-R0) is
     * R0 + R0 (audit fcore-6; Mesa ORs the op's in first and keeps NEG_C,
     * 0x08012940) -- and COMP_A. Out R2 3 << 16, 8_8.
     * Alpha ADD: (ZERO, COMP) into B: COMP_B 1 << 20 (= 1); the second
     * argument GL_ZERO was not recorded, its COMP is gone; COMP_A. */
    Slot(&w, 0, 1, 0x00012940, 0x00032000, 0x00110000, 0x00032000);
    /* slot 2, colour MOV (ZERO, every mod) into C: COMP_C | BIAS_C |
     * SCALE_C | NEG_C = 0x0f000000. Alpha MOV ONE into C: COMP_C. The
     * last slot: 0_1. */
    Slot(&w, 0, 2, 0x0f000000, 0x00011000, 0x01000000, 0x00011000);
    w.pp_cntl = 0x00007000 | 0x10;
    w.samples = 0x01;
    w.stq_d3d = 0x01;
    Same("argmod", &w);
}

/* PassTexCoord in a one-pass shader, SECONDARY_INTERPOLATOR, the colour
 * masks RB and R */
static void test_img_passcoord(void)
{
    struct R2AfsImage w;

    Fresh();
    CHECK_INT(Begin(), 0);
    CHECK_INT(Pass(REG(3), TEX(2), STQ_DQ), 0);
    CHECK_INT(Pass(REG(4), TEX(4), STR), 0);
    CHECK_INT(C2(ADD, REG(0), RBIT | BBIT, NONE, REG(3), NONE, NONE, SEC, NONE, NONE), 0);
    CHECK_INT(A2(SUB, REG(0), NONE, REG(4), BLUE, NONE, SEC, GREEN, NONE), 0);
    CHECK_INT(C1(MOV, REG(5), RBIT, NONE, SEC, BLUE, NONE), 0);
    CHECK_INT(A1(MOV, REG(5), NONE, SEC, RED, NONE), 0);
    CHECK_INT(End(), 0);
    Compile(0);

    memset(&w, 0, sizeof w);
    w.passes = 1;
    w.ninst[0] = 2;
    /* slot 0, colour ADD: R3 into B 16 << 5 = 0x200, SPECULAR into C 6 << 10
     * = 0x1800, COMP_A. TXCBLEND2 out R0 | mask RB 2 << 20 | 8_8.
     * Alpha SUB: NEG_C; R4 BLUE into B: odd 19 << 5 = 0x260; SPECULAR GREEN
     * into C: REPL_GREEN 2 << 30 in TXABLEND2, odd 7 << 10 = 0x1c00;
     * COMP_A. */
    Slot(&w, 0, 0, 0x00011a00, 0x00212000, 0x08011e60, 0x80012000);
    /* slot 1, colour MOV SPECULAR BLUE into C: 0x1800, REPL_BLUE 3 << 30;
     * out R5 6 << 16, mask R 3 << 20, the last: 0_1.
     * Alpha MOV SPECULAR RED into C: REPL_RED 1 << 30, odd 0x1c00. */
    Slot(&w, 0, 1, 0x00001800, 0xc0361000, 0x00001c00, 0x40061000);
    /* passing coordinates turns the units on with no texture: TEX_3, TEX_4 */
    w.pp_cntl = 0x00003000 | 0x80 | 0x100;
    w.txformat[3] = 0x0a000000;                     /* LOOKUP_DISABLE | route 2 */
    w.txformat_x[3] = 0x00030000;                   /* STQ_DQ passed: PROJ */
    w.txformat[4] = 0x0c000000;                     /* LOOKUP_DISABLE | route 4 */
    w.txformat_x[4] = 0x00020000;                   /* STR passed: VOLUME */
    w.stq_d3d = 0x10;                               /* set 4 "r", set 2 "q" */
    Same("passcoord", &w);

    /* textures on those units change nothing: passing looks nothing up */
    Compile(0x18);
    Same("passcoord bound", &w);
}

/* a colour dstMask is not checked (Mesa indexes dstmask_table with it):
 * 8 is Mesa's alpha entry, RGB; above that only RED | GREEN | BLUE count
 * here (Mesa reads past its table) */
static void test_img_dstmask_bits(void)
{
    struct R2AfsImage w;

    Fresh();
    CHECK_INT(Begin(), 0);
    CHECK_INT(C1(MOV, REG(0), 8, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(C1(MOV, REG(0), 0x19, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(End(), 0);
    CHECK_INT(fs.inst[0][0].dstmask[FS_COLOR], 8);
    CHECK_INT(fs.inst[0][1].dstmask[FS_COLOR], 0x19);
    Compile(0);
    memset(&w, 0, sizeof w);
    w.passes = 1;
    w.ninst[0] = 2;
    Slot(&w, 0, 0, 0x00002800, 0x00012000, 0, 0);   /* mask 8: RGB 0; 8_8 */
    Slot(&w, 0, 1, 0x00002800, 0x00311000, 0, 0);   /* 0x19 & 7 = RED: R 3 << 20; 0_1 */
    w.pp_cntl = 0x00003000;
    Same("dstmask bits", &w);
}

/* a dependent read: pass 1 moves coordinate set 0 by an offset texture
 * into REG_2, pass 2 samples unit 0 there */
static void test_img_dependent(void)
{
    struct R2AfsImage w;

    Fresh();
    Global(CON(0), 0.5f, 0.25f, 0.0f, 0.0f);
    CHECK_INT(Begin(), 0);
    CHECK_INT(Samp(REG(1), TEX(1), STR), 0);
    CHECK_INT(Pass(REG(2), TEX(0), STR), 0);
    CHECK_INT(C3(MAD, REG(2), NONE, NONE, REG(1), NONE, BIAS | X2, CON(0), NONE, NONE, REG(2), NONE, NONE), 0);
    CHECK_INT(Samp(REG(0), REG(2), STR), 0);
    CHECK_INT(Samp(REG(2), TEX(2), STQ_DQ), 0);
    CHECK_INT(C2(MUL, REG(0), NONE, NONE, REG(0), NONE, NONE, REG(2), NONE, NONE), 0);
    CHECK_INT(A1(MOV, REG(0), NONE, PRI, NONE, NONE), 0);
    CHECK_INT(End(), 0);
    Compile(0x07);

    memset(&w, 0, sizeof w);
    w.passes = 2;
    w.ninst[0] = 1;
    w.ninst[1] = 1;
    /* pass 1 (slots 8..), MAD: arg 3 R2 into C 14 << 10 = 0x3800; arg 1
     * (R1, BIAS | 2X) into A 12 | 0x60000; arg 2 CON0 into B TFACTOR
     * 8 << 5, sel 0. Out R2 3 << 16; the first pass of two never clamps
     * to 0_1: 8_8. */
    Slot(&w, 0, 0, 0x0006390c, 0x00032000, 0, 0);
    /* pass 2 (slots 0..), MUL R0 (10) x R2 (14 << 5); the last slot of
     * pass 2: 0_1. Alpha MOV DIFFUSE_ALPHA into C 4 << 10. */
    Slot(&w, 1, 0, 0x000001ca, 0x00011000, 0x00001000, 0x00011000);
    /* MULTI_PASS | TEX_BLEND_0 (pass 2's one slot) | TEX_0, TEX_2 */
    w.pp_cntl = 0x00080000 | 0x00001000 | 0x10 | 0x40;
    /* PFS_INST_0 (pass 1's one slot) | PPX_TEX_1 (sample, bound) |
     * PPX_TEX_2 (passes coordinates) | OUTPUT_REG_2 (pass 2 reads it) */
    w.pp_cntl_x = 0x00001000 | 0x02 | 0x04 | 0x100;
    /* unit 0: nothing in pass 1; pass 2 reads REG_2: (2 + 2) << 24 */
    w.txmulti[0] = 0x04000000;
    /* unit 1: pass 1 route set 1 1 << 4, STR NONPROJ */
    w.txmulti[1] = 0x00000010;
    /* unit 2: pass 1 passes set 0: LOOKUP 1 | VOLUME 2 << 1 */
    w.txmulti[2] = 0x00000005;
    /* unit 0 in pass 2: route 0 (from the register), STR NONPROJ; unit 2:
     * route set 2, STQ_DQ PROJ */
    w.txformat[2] = 0x02000000;
    w.txformat_x[2] = 0x00030000;
    w.samples = 0x07;
    w.stq_d3d = 0x03;                               /* sets 0, 1 "r"; 2 "q" */
    w.tfactor[0] = 0x00804000;                      /* 127.5 -> 128, 63.75 -> 64 */
    Same("dependent", &w);
}

/* two passes: eight slots in pass 1, the PROJ cases of TXMULTI, a sample
 * in pass 1 with no texture, pass-throughs in pass 2 (of a register and
 * of a coordinate set), a dependent read with STR_DR */
static void test_img_twopass(void)
{
    struct R2AfsImage w;
    int i;

    Fresh();
    CHECK_INT(Begin(), 0);
    CHECK_INT(Samp(REG(3), TEX(3), STR_DR), 0);
    CHECK_INT(Pass(REG(4), TEX(5), STQ_DQ), 0);
    for (i = 0; i < 8; i++)
        CHECK_INT(C1(MOV, REG(1), NONE, NONE, REG(4), NONE, NONE), 0);
    CHECK_INT(Pass(REG(1), REG(1), STR_DR), 0);
    CHECK_INT(Pass(REG(5), TEX(5), STQ_DQ), 0);
    CHECK_INT(Samp(REG(0), REG(4), STR_DR), 0);
    CHECK_INT(C1(MOV, REG(0), NONE, NONE, REG(0), NONE, NONE), 0);
    CHECK_INT(End(), 0);
    Compile(0x01);

    memset(&w, 0, sizeof w);
    w.passes = 2;
    w.ninst[0] = 8;
    w.ninst[1] = 1;
    /* pass 1: MOV R4 into C 18 << 10 = 0x4800, out R1 2 << 16; never 0_1
     * in the first pass of two, not even its last slot: 8_8 */
    for (i = 0; i < 8; i++)
        Slot(&w, 0, i, 0x00004800, 0x00022000, 0, 0);
    /* pass 2: MOV R0, the last: 0_1 */
    Slot(&w, 1, 0, 0x00002800, 0x00011000, 0, 0);
    /* MULTI_PASS | TEX_BLEND_0 | pass 2's units: TEX_1, TEX_5 (passing
     * coordinates), TEX_0 (sample with a texture) */
    w.pp_cntl = 0x00080000 | 0x00001000 | 0x20 | 0x200 | 0x10;
    /* PFS_INST_0..7 0xff << 12 | PPX_TEX_4 (passes; unit 3's sample has no
     * texture: off) | OUTPUT_REG_1 1 << 7 | OUTPUT_REG_4 1 << 10 */
    w.pp_cntl_x = 0x000ff000 | 0x10 | 0x80 | 0x400;
    /* unit 3 pass 1: route 3 << 4 | PROJ 3 << 1 (STR_DR) */
    w.txmulti[3] = 0x00000036;
    /* unit 4 pass 1: route 5 << 4 | LOOKUP 1 | PROJ 6 (STQ_DQ passed) */
    w.txmulti[4] = 0x00000057;
    /* units 1 and 0 read REG_1 and REG_4 in pass 2 */
    w.txmulti[1] = 0x03000000;
    w.txmulti[0] = 0x06000000;
    /* unit 1 passes REG_1: LOOKUP_DISABLE, route 0; VOLUME | PROJ = PROJ */
    w.txformat[1] = 0x08000000;
    w.txformat_x[1] = 0x00030000;
    /* unit 5 passes set 5: LOOKUP_DISABLE | route 5 << 24; PROJ */
    w.txformat[5] = 0x0d000000;
    w.txformat_x[5] = 0x00030000;
    /* unit 0 samples at REG_4 with STR_DR: PROJ */
    w.txformat_x[0] = 0x00030000;
    w.samples = 0x01;
    w.stq_d3d = 0x08;                               /* set 3 "r", set 5 "q" */
    Same("twopass", &w);
}

/* a shader whose End reported an error compiles as Mesa draws it */
static void test_img_noarith(void)
{
    struct R2AfsImage w;

    Fresh();
    CHECK_INT(Begin(), 0);
    CHECK_INT(Samp(REG(0), TEX(0), STR), 0);
    CHECK_INT(End(), E_OP);
    Compile(0x01);
    memset(&w, 0, sizeof w);
    w.passes = 1;                                   /* NumPasses 1, no slots, no blend */
    w.pp_cntl = 0x10;
    w.samples = 0x01;
    w.stq_d3d = 0x01;
    Same("noarith", &w);
}

int main(void)
{
    test_outside();
    test_passes();
    test_slots();
    test_op_errors();
    test_constants();
    test_compile_refuses();
    test_img_mov();
    test_img_mul();
    test_img_lerp_consts();
    test_img_dot3();
    test_img_ops();
    test_img_dstmod();
    test_img_argmod();
    test_img_passcoord();
    test_img_dstmask_bits();
    test_img_dependent();
    test_img_twopass();
    test_img_noarith();
    return tk_done("test_fshader");
}
