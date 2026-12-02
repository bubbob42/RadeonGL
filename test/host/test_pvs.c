/*
 * test_pvs.c -- vertex programs in the reference rasteriser (r200sim,
 * src/r200/r2pvs.h): every operation on hand-assembled instructions, built
 * with Mesa's source fillers (R2PVS_ZERO, R2PVS_UNUSED); the faults the
 * sim reports; the RVP loader; the input registers as the vertex fetch
 * fills them; and frames drawn through a program against the same frames
 * drawn by the fixed-function transform, pixel for pixel. PPMs go to
 * build/host/pvs-*.ppm.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "testkit.h"
#include "core.h"
#include "r200reg.h"
#include "r2pm4.h"
#include "r2pvs.h"
#include "r200sim.h"

/* --- Assembling ----------------------------------------------------------------- */

#define SRC(i, x, y, z, w, cls, neg) \
    ((ULONG) R2PVS_MAKE_SRC(i, R2PVS_SEL_##x, R2PVS_SEL_##y, R2PVS_SEL_##z, R2PVS_SEL_##w, \
                            R2PVS_IN_CLASS_##cls, neg))
#define T(i)        SRC(i, X, Y, Z, W, TMP, 0)
#define V(i)        SRC(i, X, Y, Z, W, ATTR, 0)
#define C(i)        SRC(i, X, Y, Z, W, PARAM, 0)
#define REL         0x10UL      /* a source's relative-address bit (Mesa t_src: RelAddr << 4) */
#define ZERO(s)     ((ULONG) R2PVS_ZERO(s))
#define UNUSED(s)   ((ULONG) R2PVS_UNUSED(s))
#define DST(cls, idx, mask) ((ULONG) R2PVS_MAKE_OP(0, R2PVS_OUT_CLASS_##cls, idx, mask))
#define WX          R2PVS_OUT_WRITE_X
#define WY          R2PVS_OUT_WRITE_Y
#define WZ          R2PVS_OUT_WRITE_Z
#define WW          R2PVS_OUT_WRITE_W
#define WALL        R2PVS_OUT_WRITE_ALL
#define CNTL1(start, pe, end) (((ULONG) (start) << R2PVS_CNTL_1_PROGRAM_START_SHIFT) \
                               | ((ULONG) (pe) << R2PVS_CNTL_1_POS_END_SHIFT) \
                               | ((ULONG) (end) << R2PVS_CNTL_1_PROGRAM_END_SHIFT))
#define CNTL2(off, count) (((ULONG) (off) << R2PVS_CNTL_2_PARAM_OFFSET_SHIFT) \
                           | ((ULONG) (count) << R2PVS_CNTL_2_PARAM_COUNT_SHIFT))
#define INF         ((float) HUGE_VAL)

static ULONG pg[R2PVS_MAX_INST * 4];
static ULONG npg;
static float in[16][4];
static float par[R2PVS_MAX_PARAM][4];
static struct SimPvsResult res;

static void Put(ULONG w0, ULONG s0, ULONG s1, ULONG s2)
{
    if (npg >= R2PVS_MAX_INST)
    {
        printf("FAIL: program longer than %d instructions\n", R2PVS_MAX_INST);
        tk_fail++;
        return;
    }
    pg[npg * 4 + 0] = w0;
    pg[npg * 4 + 1] = s0;
    pg[npg * 4 + 2] = s1;
    pg[npg * 4 + 3] = s2;
    npg++;
}

/* Mesa's shapes: a slot the operation does not read is the previous
 * source with class NONE; MOV is ADD src0 + ZERO(src0) */
static void I1(ULONG op, ULONG dst, ULONG s0)
{
    Put(op | dst, s0, UNUSED(s0), UNUSED(UNUSED(s0)));
}

static void I2(ULONG op, ULONG dst, ULONG s0, ULONG s1)
{
    Put(op | dst, s0, s1, UNUSED(s1));
}

static void I3(ULONG op, ULONG dst, ULONG s0, ULONG s1, ULONG s2)
{
    Put(op | dst, s0, s1, s2);
}

static void Mov(ULONG dst, ULONG s0)
{
    I2(R2PVS_OP_ADD, dst, s0, ZERO(s0));
}

static void SetV(float *v, float x, float y, float z, float w)
{
    v[0] = x;
    v[1] = y;
    v[2] = z;
    v[3] = w;
}

static void Begin(void)
{
    npg = 0;
    memset(in, 0, sizeof(in));
    memset(par, 0, sizeof(par));
    SetV(in[0], 1.0f, 2.0f, 3.0f, 1.0f);
}

/* The program so far and a last MOV of v0 into the position (Sim_PvsRun:
 * POS_END and PROGRAM_END on it), npar parameters */
static ULONG Run(ULONG npar)
{
    Mov(DST(POS, 0, WALL), V(0));
    return Sim_PvsRun(pg, npg, &par[0][0], npar, &in[0][0], &res);
}

/* --- Checking ------------------------------------------------------------------- */

static int Same(float a, float b)
{
    return memcmp(&a, &b, sizeof(a)) == 0;      /* bits: -0 is not +0 */
}

static void CheckVec(int line, const float *v, float a, float b, float c, float d)
{
    tk_run++;
    if (!Same(v[0], a) || !Same(v[1], b) || !Same(v[2], c) || !Same(v[3], d))
    {
        tk_fail++;
        printf("FAIL %s:%d: (%.9g %.9g %.9g %.9g), want (%.9g %.9g %.9g %.9g)\n", __FILE__, line,
               v[0], v[1], v[2], v[3], a, b, c, d);
    }
}
#define CHECK_VEC(v, a, b, c, d) CheckVec(__LINE__, (v), (a), (b), (c), (d))
#define CHECK_ALL(v, a) CheckVec(__LINE__, (v), (a), (a), (a), (a))

static void CheckClean(int line)
{
    tk_run++;
    if (res.errors != 0)
    {
        tk_fail++;
        printf("FAIL %s:%d: %lu faults, the first %s at %lu\n", __FILE__, line,
               (unsigned long) res.errors, Sim_PvsFaultName(res.first), (unsigned long) res.first_at);
    }
}
#define CHECK_CLEAN() CheckClean(__LINE__)

static void CheckFault(int line, ULONG code, ULONG at)
{
    tk_run++;
    if (res.errors == 0 || res.first != code || res.first_at != at)
    {
        tk_fail++;
        printf("FAIL %s:%d: first fault %s at %lu (%lu faults), want %s at %lu\n", __FILE__, line,
               Sim_PvsFaultName(res.first), (unsigned long) res.first_at, (unsigned long) res.errors,
               Sim_PvsFaultName(code), (unsigned long) at);
    }
}
#define CHECK_FAULT(code, at) CheckFault(__LINE__, (code), (at))

/* One operation on parameter 0 = (x, y, z, w) into temporary 0 */
static const float *Op1(int line, ULONG op, float x, float y, float z, float w)
{
    Begin();
    SetV(par[0], x, y, z, w);
    I1(op, DST(TMP, 0, WALL), C(0));
    Run(1);
    CheckClean(line);
    return res.tmp[0];
}
#define OP1(op, x, y, z, w) Op1(__LINE__, R2PVS_OP_##op, (x), (y), (z), (w))

/* --- The operations --------------------------------------------------------------- */

static void test_selectors(void)
{
    Begin();
    SetV(in[0], 1.0f, 2.0f, 3.0f, 4.0f);
    SetV(par[0], 10.0f, 20.0f, 30.0f, 40.0f);
    Mov(DST(TMP, 0, WALL), SRC(0, W, Z, Y, X, ATTR, 0));
    Mov(DST(TMP, 1, WALL), SRC(0, X, ZERO, ONE, W, ATTR, 2 | 8));  /* negate y and w */
    Mov(DST(TMP, 2, WALL), V(0));
    Mov(DST(TMP, 2, WX | WZ), C(0));
    I2(R2PVS_OP_ADD, DST(TMP, 3, WALL), V(0), SRC(0, X, Y, Z, W, ATTR, 15));
    Mov(DST(COLOR, 0, WY | WW), C(0));
    Run(1);
    CHECK_CLEAN();
    CHECK_VEC(res.tmp[0], 4.0f, 3.0f, 2.0f, 1.0f);
    /* ZERO negated is -0, and ZERO(src) keeps src's negates: -0 + -0 */
    CHECK_VEC(res.tmp[1], 1.0f, -0.0f, 1.0f, -4.0f);
    CHECK_VEC(res.tmp[2], 10.0f, 2.0f, 30.0f, 4.0f);
    CHECK_VEC(res.tmp[3], 0.0f, 0.0f, 0.0f, 0.0f);
    CHECK_VEC(res.out[SIM_PVS_OUT_COLOR0], 0.0f, 20.0f, 0.0f, 40.0f);   /* x, z as they started */
    CHECK_HEX(res.written[SIM_PVS_OUT_COLOR0], 0xa);
    CHECK_HEX(res.written[SIM_PVS_OUT_POS], 0xf);
    CHECK_VEC(res.out[SIM_PVS_OUT_POS], 1.0f, 2.0f, 3.0f, 4.0f);
    CHECK_HEX(res.written[SIM_PVS_OUT_TEX0], 0);
    CHECK_VEC(res.out[SIM_PVS_OUT_TEX0], 0.0f, 0.0f, 0.0f, 1.0f);
}

static void test_dot(void)
{
    Begin();
    SetV(in[0], 1.0f, 2.0f, 3.0f, 4.0f);
    SetV(in[1], 1.0f, 1.0f, 1.0f, 1.0f);
    SetV(par[0], 5.0f, 6.0f, 7.0f, 8.0f);
    SetV(par[1], 1e8f, 1.0f, -1e8f, 1.0f);
    I2(R2PVS_OP_DOT, DST(TMP, 0, WALL), C(0), V(0));                                  /* DP4 */
    I2(R2PVS_OP_DOT, DST(TMP, 1, WALL), SRC(0, X, Y, Z, ZERO, PARAM, 0),
       SRC(0, X, Y, Z, ZERO, ATTR, 0));                                               /* DP3 (Mesa) */
    I2(R2PVS_OP_DOT, DST(TMP, 2, WALL), SRC(0, X, Y, Z, ONE, ATTR, 0), C(0));          /* DPH (Mesa) */
    I2(R2PVS_OP_DOT, DST(TMP, 3, WZ), C(0), V(0));
    /* summed left to right: ((1e8 + 1) - 1e8) + 1 = 1 (pairwise would give 0) */
    I2(R2PVS_OP_DOT, DST(TMP, 4, WALL), C(1), V(1));
    Run(2);
    CHECK_CLEAN();
    CHECK_ALL(res.tmp[0], 70.0f);
    CHECK_ALL(res.tmp[1], 38.0f);
    CHECK_ALL(res.tmp[2], 46.0f);
    CHECK_VEC(res.tmp[3], 0.0f, 0.0f, 70.0f, 0.0f);
    CHECK_ALL(res.tmp[4], 1.0f);
}

static void test_arith(void)
{
    const float a = 1.0f + 1.0f / 4096.0f;         /* 1 + 2^-12 */

    Begin();
    SetV(in[0], 1.5f, -2.0f, 0.25f, 3.0f);
    SetV(par[0], 2.0f, 0.5f, -4.0f, 8.0f);
    I2(R2PVS_OP_MUL, DST(TMP, 0, WALL), V(0), C(0));
    I2(R2PVS_OP_ADD, DST(TMP, 1, WALL), V(0), C(0));
    /* MAD rounds the product: a * a = 1 + 2^-11 + 2^-24 -> 1 + 2^-11, minus
     * 1 + 2^-11 is 0; a fused multiply-add would leave 2^-24 */
    SetV(in[6], a, 2.0f, 3.0f, 4.0f);
    SetV(par[1], a, 0.5f, 0.5f, 0.5f);
    SetV(par[2], -(1.0f + 1.0f / 2048.0f), 1.0f, 1.0f, 1.0f);
    Mov(DST(TMP, 5, WALL), C(2));
    I3(R2PVS_OP_MAD, DST(TMP, 6, WALL), V(6), C(1), T(5));
    /* MAD_2: three different temporaries */
    SetV(par[3], 2.0f, 3.0f, 4.0f, 5.0f);
    SetV(par[4], 10.0f, 10.0f, 10.0f, 10.0f);
    SetV(par[5], 1.0f, 1.0f, 1.0f, 1.0f);
    Mov(DST(TMP, 7, WALL), C(3));
    Mov(DST(TMP, 8, WALL), C(4));
    Mov(DST(TMP, 9, WALL), C(5));
    I3(R2PVS_OP_MAD_2, DST(TMP, 10, WALL), T(7), T(8), T(9));
    I3(R2PVS_OP_MAD, DST(TMP, 11, WALL), T(7), T(7), T(8));        /* two temporaries: MAD */
    Run(6);
    CHECK_CLEAN();
    CHECK_VEC(res.tmp[0], 3.0f, -1.0f, -1.0f, 24.0f);
    CHECK_VEC(res.tmp[1], 3.5f, -1.5f, -3.75f, 11.0f);
    CHECK_VEC(res.tmp[6], 0.0f, 2.0f, 2.5f, 3.0f);
    CHECK_VEC(res.tmp[10], 21.0f, 31.0f, 41.0f, 51.0f);
    CHECK_VEC(res.tmp[11], 14.0f, 19.0f, 26.0f, 35.0f);

    /* MAD on three different temporaries: the card has two temp read ports */
    Begin();
    Mov(DST(TMP, 0, WALL), V(0));
    Mov(DST(TMP, 1, WALL), V(0));
    Mov(DST(TMP, 2, WALL), V(0));
    I3(R2PVS_OP_MAD, DST(TMP, 3, WALL), T(0), T(1), T(2));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_PORTS, 3);
    CHECK_VEC(res.tmp[3], 2.0f, 6.0f, 12.0f, 2.0f);                /* computed as meant */
}

static void test_minmax(void)
{
    Begin();
    SetV(in[0], 1.0f, -2.0f, 3.0f, -0.5f);
    SetV(par[0], 0.0f, -1.0f, 3.0f, -1.0f);
    I2(R2PVS_OP_MAX, DST(TMP, 0, WALL), V(0), C(0));
    I2(R2PVS_OP_MIN, DST(TMP, 1, WALL), V(0), C(0));
    I2(R2PVS_OP_SGE, DST(TMP, 2, WALL), V(0), C(0));
    I2(R2PVS_OP_SLT, DST(TMP, 3, WALL), V(0), C(0));
    Run(1);
    CHECK_CLEAN();
    CHECK_VEC(res.tmp[0], 1.0f, -1.0f, 3.0f, -0.5f);
    CHECK_VEC(res.tmp[1], 0.0f, -2.0f, 3.0f, -1.0f);
    CHECK_VEC(res.tmp[2], 1.0f, 0.0f, 1.0f, 1.0f);
    CHECK_VEC(res.tmp[3], 0.0f, 1.0f, 0.0f, 0.0f);
}

static void test_frc_dst(void)
{
    CHECK_VEC(OP1(FRC, 1.25f, -1.25f, 3.0f, -0.5f), 0.25f, 0.75f, 0.0f, 0.5f);
    Begin();
    SetV(in[0], 9.0f, 2.0f, 3.0f, 99.0f);
    SetV(par[1], 99.0f, 4.0f, 99.0f, 5.0f);
    I2(R2PVS_OP_DST, DST(TMP, 1, WALL), V(0), C(1));
    Run(2);
    CHECK_CLEAN();
    CHECK_VEC(res.tmp[1], 1.0f, 8.0f, 3.0f, 5.0f);
}

static void test_lit_pow(void)
{
    /* LIT (D3D lit on a plain source): z ignored, w clamped to 127.9961 */
    CHECK_VEC(OP1(LIT, 0.5f, 0.25f, 99.0f, 2.0f), 1.0f, 0.5f, 0.0625f, 1.0f);
    CHECK_VEC(OP1(LIT, -1.0f, 0.25f, 0.0f, 2.0f), 1.0f, 0.0f, 0.0f, 1.0f);
    CHECK_VEC(OP1(LIT, 0.5f, -0.25f, 0.0f, 2.0f), 1.0f, 0.5f, 0.0f, 1.0f);
    CHECK_VEC(OP1(LIT, 0.5f, 0.0f, 0.0f, 0.0f), 1.0f, 0.5f, 0.0f, 1.0f);    /* not 0^0 */
    CHECK_VEC(OP1(LIT, 1.0f, 2.0f, 0.0f, 200.0f), 1.0f, 1.0f,
              (float) pow(2.0, (double) 127.9961f), 1.0f);                  /* finite */
    CHECK_VEC(OP1(LIT, 1.0f, 2.0f, 0.0f, -200.0f), 1.0f, 1.0f,
              (float) pow(2.0, -(double) 127.9961f), 1.0f);
    /* POW: base in x, exponent in z (Mesa), |base| */
    CHECK_ALL(OP1(POW, 2.0f, 99.0f, 10.0f, 99.0f), 1024.0f);
    CHECK_ALL(OP1(POW, -2.0f, 0.0f, 3.0f, 0.0f), 8.0f);
    CHECK_ALL(OP1(POW, 4.0f, 0.0f, 0.5f, 0.0f), 2.0f);
    CHECK_ALL(OP1(POW, 0.0f, 0.0f, 0.0f, 0.0f), 1.0f);
    CHECK_ALL(OP1(POW, 0.0f, 0.0f, -1.0f, 0.0f), INF);
    /* Mesa's POW of two registers: x and z gathered into a temporary first */
    Begin();
    SetV(par[0], 3.0f, 7.0f, 7.0f, 7.0f);
    SetV(in[6], 4.0f, 7.0f, 7.0f, 7.0f);
    I2(R2PVS_OP_ADD, DST(TMP, 5, WALL), SRC(0, X, ZERO, ZERO, ZERO, PARAM, 0),
       SRC(6, ZERO, ZERO, X, ZERO, ATTR, 0));
    I1(R2PVS_OP_POW, DST(TMP, 6, WALL), T(5));
    Run(1);
    CHECK_CLEAN();
    CHECK_ALL(res.tmp[6], 81.0f);
}

static void test_exp_log(void)
{
    /* scalar operations take x (y, z, w are 7 here) */
    CHECK_ALL(OP1(EX2, 3.0f, 7.0f, 7.0f, 7.0f), 8.0f);
    CHECK_ALL(OP1(EX2, -1.0f, 7.0f, 7.0f, 7.0f), 0.5f);
    CHECK_ALL(OP1(EX2, 0.5f, 7.0f, 7.0f, 7.0f), (float) exp2(0.5));
    CHECK_ALL(OP1(LG2, 8.0f, 7.0f, 7.0f, 7.0f), 3.0f);
    CHECK_ALL(OP1(LG2, -8.0f, 7.0f, 7.0f, 7.0f), 3.0f);
    CHECK_ALL(OP1(LG2, 0.5f, 7.0f, 7.0f, 7.0f), -1.0f);
    CHECK_ALL(OP1(LG2, 0.0f, 7.0f, 7.0f, 7.0f), -INF);
    CHECK_VEC(OP1(EXP, 2.5f, 7.0f, 7.0f, 7.0f), 4.0f, 0.5f, (float) exp2(2.5), 1.0f);
    CHECK_VEC(OP1(EXP, -1.5f, 7.0f, 7.0f, 7.0f), 0.25f, 0.5f, (float) exp2(-1.5), 1.0f);
    CHECK_VEC(OP1(LOG, 10.0f, 7.0f, 7.0f, 7.0f), 3.0f, 1.25f, (float) log2(10.0), 1.0f);
    CHECK_VEC(OP1(LOG, -10.0f, 7.0f, 7.0f, 7.0f), 3.0f, 1.25f, (float) log2(10.0), 1.0f);
    CHECK_VEC(OP1(LOG, 0.375f, 7.0f, 7.0f, 7.0f), -2.0f, 1.5f, (float) log2(0.375), 1.0f);
    CHECK_VEC(OP1(LOG, 1.0f, 7.0f, 7.0f, 7.0f), 0.0f, 1.0f, 0.0f, 1.0f);
    CHECK_VEC(OP1(LOG, 0.0f, 7.0f, 7.0f, 7.0f), -INF, 1.0f, -INF, 1.0f);
    CHECK_ALL(OP1(EXP_E, 0.0f, 7.0f, 7.0f, 7.0f), 1.0f);
    CHECK_ALL(OP1(EXP_E, 1.0f, 7.0f, 7.0f, 7.0f), (float) exp(1.0));
    CHECK_ALL(OP1(EXP_E, -2.0f, 7.0f, 7.0f, 7.0f), (float) exp(-2.0));
}

static void test_rcp_rsq(void)
{
    CHECK_ALL(OP1(RCP, 4.0f, 7.0f, 7.0f, 7.0f), 0.25f);
    CHECK_ALL(OP1(RCP, -4.0f, 7.0f, 7.0f, 7.0f), -0.25f);
    CHECK_ALL(OP1(RCP, 3.0f, 7.0f, 7.0f, 7.0f), 1.0f / 3.0f);
    CHECK_ALL(OP1(RCP, 0.0f, 7.0f, 7.0f, 7.0f), INF);
    CHECK_ALL(OP1(RCP, -0.0f, 7.0f, 7.0f, 7.0f), INF);          /* D3D: +inf, not -inf */
    CHECK_ALL(OP1(RSQ, 4.0f, 7.0f, 7.0f, 7.0f), 0.5f);
    CHECK_ALL(OP1(RSQ, -4.0f, 7.0f, 7.0f, 7.0f), 0.5f);         /* |x| */
    CHECK_ALL(OP1(RSQ, 2.0f, 7.0f, 7.0f, 7.0f), (float) (1.0 / sqrt(2.0)));
    CHECK_ALL(OP1(RSQ, 0.0f, 7.0f, 7.0f, 7.0f), INF);
    CHECK_ALL(OP1(RSQ, -0.0f, 7.0f, 7.0f, 7.0f), INF);
}

static void test_arl(void)
{
    ULONG k;

    Begin();
    for (k = 0; k < 8; k++)
        SetV(par[k], (float) k, 10.0f * (float) k, 100.0f * (float) k, -(float) k);
    SetV(in[0], 2.7f, -1.5f, 0.0f, 1.0f);
    I1(R2PVS_OP_ARL, DST(ADDR, 0, WX), SRC(0, X, X, X, X, ATTR, 0));     /* a0.x = 2 */
    Mov(DST(TMP, 0, WALL), C(3) | REL);                                    /* c[a0.x + 3] */
    I1(R2PVS_OP_ARL, DST(ADDR, 0, WX), SRC(0, Y, Y, Y, Y, ATTR, 0));     /* floor(-1.5) = -2 */
    Mov(DST(TMP, 1, WALL), C(4) | REL);
    Run(8);
    CHECK_CLEAN();
    CHECK_INT(res.a0[0], -2);
    CHECK_VEC(res.tmp[0], 5.0f, 50.0f, 500.0f, -5.0f);
    CHECK_VEC(res.tmp[1], 2.0f, 20.0f, 200.0f, -2.0f);

    /* past PARAM_COUNT, and below 0: a fault, the value 0 */
    Begin();
    SetV(par[0], 1.0f, 1.0f, 1.0f, 1.0f);
    SetV(in[0], 8.5f, -1.0f, 0.0f, 1.0f);
    I1(R2PVS_OP_ARL, DST(ADDR, 0, WX), SRC(0, X, X, X, X, ATTR, 0));
    Mov(DST(TMP, 0, WALL), C(0) | REL);
    Run(8);
    CHECK_FAULT(SIM_PVS_E_PARAM, 1);
    CHECK_VEC(res.tmp[0], 0.0f, 0.0f, 0.0f, 0.0f);
    Begin();
    SetV(in[0], -1.0f, 0.0f, 0.0f, 1.0f);
    I1(R2PVS_OP_ARL, DST(ADDR, 0, WX), SRC(0, X, X, X, X, ATTR, 0));
    Mov(DST(TMP, 0, WALL), C(0) | REL);
    Run(8);
    CHECK_FAULT(SIM_PVS_E_PARAM, 1);

    /* relative before any ARL; relative on a temporary */
    Begin();
    Mov(DST(TMP, 0, WALL), C(0) | REL);
    Run(1);
    CHECK_FAULT(SIM_PVS_E_RELADDR, 0);
    Begin();
    Mov(DST(TMP, 0, WALL), V(0));
    Mov(DST(TMP, 1, WALL), T(0) | REL);
    Run(0);
    CHECK_FAULT(SIM_PVS_E_RELADDR, 1);
    /* ARL writes only the address register, only ARL writes it */
    Begin();
    I1(R2PVS_OP_ARL, DST(TMP, 0, WX), V(0));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_DST, 0);
    Begin();
    Mov(DST(ADDR, 0, WX), V(0));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_DST, 0);
}

/* Both instruction banks (PVS_PROG0 / PROG1) and both parameter banks */
static void test_banks(void)
{
    ULONG k;

    Begin();
    SetV(par[1], 1.0f, 2.0f, 0.5f, -1.0f);
    Mov(DST(TMP, 0, WALL), C(0));
    for (k = 0; k < 126; k++)
        I2(R2PVS_OP_ADD, DST(TMP, 0, WALL), T(0), C(1));
    Run(2);
    CHECK_INT(npg, R2PVS_MAX_INST);
    CHECK_CLEAN();
    CHECK_VEC(res.tmp[0], 126.0f, 252.0f, 63.0f, -126.0f);

    Begin();
    SetV(par[95], 1.0f, 2.0f, 3.0f, 4.0f);
    SetV(par[96], 5.0f, 6.0f, 7.0f, 8.0f);
    SetV(par[191], 9.0f, 10.0f, 11.0f, 12.0f);
    Mov(DST(TMP, 0, WALL), C(95));
    Mov(DST(TMP, 1, WALL), C(96));
    Mov(DST(TMP, 2, WALL), C(191));
    Run(192);
    CHECK_CLEAN();
    CHECK_VEC(res.tmp[0], 1.0f, 2.0f, 3.0f, 4.0f);
    CHECK_VEC(res.tmp[1], 5.0f, 6.0f, 7.0f, 8.0f);
    CHECK_VEC(res.tmp[2], 9.0f, 10.0f, 11.0f, 12.0f);
    Sim_PvsRun(pg, npg, &par[0][0], 150, &in[0][0], &res);     /* c191 past the count */
    CHECK_FAULT(SIM_PVS_E_PARAM, 2);
}

/* VAP_PVS_CNTL_1 and _2 */
static void test_cntl(void)
{
    ULONG k;

    Begin();
    for (k = 0; k < 8; k++)
        SetV(par[k], (float) k, 0.0f, 0.0f, 0.0f);
    Mov(DST(TMP, 0, WALL), C(0));
    Mov(DST(TMP, 1, WALL), C(2));
    Mov(DST(POS, 0, WALL), V(0));
    Sim_PvsRunCntl(pg, npg, &par[0][0], 8, CNTL1(0, 2, 2), CNTL2(2, 3), &in[0][0], &res);
    CHECK_CLEAN();
    CHECK_VEC(res.tmp[0], 2.0f, 0.0f, 0.0f, 0.0f);         /* parameter 0 + PARAM_OFFSET 2 */
    CHECK_VEC(res.tmp[1], 4.0f, 0.0f, 0.0f, 0.0f);
    Begin();
    Mov(DST(TMP, 0, WALL), C(3));
    Mov(DST(POS, 0, WALL), V(0));
    Sim_PvsRunCntl(pg, npg, &par[0][0], 8, CNTL1(0, 1, 1), CNTL2(2, 3), &in[0][0], &res);
    CHECK_FAULT(SIM_PVS_E_PARAM, 0);                        /* 3: not below PARAM_COUNT */

    /* PROGRAM_START skips what lies before it */
    Begin();
    SetV(par[0], 1.0f, 1.0f, 1.0f, 1.0f);
    Mov(DST(COLOR, 0, WALL), C(0));
    Mov(DST(POS, 0, WALL), V(0));
    Sim_PvsRunCntl(pg, npg, &par[0][0], 1, CNTL1(1, 1, 1), CNTL2(0, 1), &in[0][0], &res);
    CHECK_CLEAN();
    CHECK_HEX(res.written[SIM_PVS_OUT_COLOR0], 0);
    CHECK_VEC(res.out[SIM_PVS_OUT_POS], 1.0f, 2.0f, 3.0f, 1.0f);
    /* reversed, and past the program memory */
    Sim_PvsRunCntl(pg, npg, &par[0][0], 1, CNTL1(1, 1, 0), CNTL2(0, 1), &in[0][0], &res);
    CHECK_FAULT(SIM_PVS_E_RANGE, 1);
    CHECK_INT(res.errors, 2);                               /* and no position */
    Sim_PvsRunCntl(pg, npg, &par[0][0], 1, CNTL1(0, 1, 128), CNTL2(0, 1), &in[0][0], &res);
    CHECK_FAULT(SIM_PVS_E_RANGE, 0);

    /* POS_END: the last instruction writing the position; a later write is dropped */
    Begin();
    SetV(par[0], 50.0f, 50.0f, 50.0f, 50.0f);
    Mov(DST(POS, 0, WALL), V(0));
    Mov(DST(TMP, 0, WALL), C(0));
    Mov(DST(POS, 0, WX), C(0));
    Sim_PvsRunCntl(pg, npg, &par[0][0], 1, CNTL1(0, 0, 2), CNTL2(0, 1), &in[0][0], &res);
    CHECK_FAULT(SIM_PVS_E_POS_END, 2);
    CHECK_VEC(res.out[SIM_PVS_OUT_POS], 1.0f, 2.0f, 3.0f, 1.0f);
    Sim_PvsRunCntl(pg, npg, &par[0][0], 1, CNTL1(0, 2, 2), CNTL2(0, 1), &in[0][0], &res);
    CHECK_CLEAN();
    CHECK_VEC(res.out[SIM_PVS_OUT_POS], 50.0f, 2.0f, 3.0f, 1.0f);
}

static void test_faults(void)
{
    /* an opcode it does not know; bits of dword 0 it does not know */
    Begin();
    Put(11UL | DST(TMP, 0, WALL), V(0), ZERO(V(0)), UNUSED(V(0)));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_OPCODE, 0);
    Begin();
    Put(R2PVS_OP_ADD | DST(TMP, 0, WALL) | (1UL << 24), V(0), ZERO(V(0)), UNUSED(V(0)));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_OPCODE, 0);

    /* temporaries: written per component */
    Begin();
    Mov(DST(TMP, 1, WALL), T(0));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_UNSET, 0);
    Begin();
    Mov(DST(TMP, 0, WX), V(0));
    Mov(DST(TMP, 1, WALL), SRC(0, X, X, ZERO, ONE, TMP, 0));      /* fine */
    Mov(DST(TMP, 2, WALL), T(0));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_UNSET, 2);
    CHECK_VEC(res.tmp[1], 1.0f, 1.0f, 0.0f, 1.0f);

    /* input registers v1 does not define */
    Begin();
    Mov(DST(TMP, 0, WALL), V(4));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_INPUT, 0);
    Begin();
    Mov(DST(TMP, 0, WALL), V(13));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_INPUT, 0);
    Begin();
    Mov(DST(TMP, 0, WALL), V(16));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_INPUT, 0);

    /* read ports: one parameter, one attribute per instruction */
    Begin();
    I2(R2PVS_OP_ADD, DST(TMP, 0, WALL), C(0), C(1));
    Run(2);
    CHECK_FAULT(SIM_PVS_E_PORTS, 0);
    Begin();
    I2(R2PVS_OP_ADD, DST(TMP, 0, WALL), V(0), V(2));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_PORTS, 0);
    Begin();
    I2(R2PVS_OP_ADD, DST(TMP, 0, WALL), C(1), SRC(1, W, Z, Y, X, PARAM, 0));  /* the same one */
    Run(2);
    CHECK_CLEAN();
    Begin();
    I1(R2PVS_OP_ARL, DST(ADDR, 0, WX), ZERO(V(0)));
    I2(R2PVS_OP_ADD, DST(TMP, 0, WALL), C(1), C(1) | REL);         /* direct and relative */
    Run(2);
    CHECK_FAULT(SIM_PVS_E_PORTS, 1);

    /* sources and destinations out of range */
    Begin();
    Mov(DST(TMP, 12, WALL), V(0));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_DST, 0);
    Begin();
    Mov(DST(TMP, 0, WALL), T(12));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_SRC, 0);
    Begin();
    Mov(DST(TMP, 0, WALL), (V(0) & ~(7UL << R2PVS_IN_Y_SHIFT)) | (6UL << R2PVS_IN_Y_SHIFT));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_SRC, 0);
    Begin();
    Put(R2PVS_OP_ADD | (1UL << 8) | WALL, V(0), ZERO(V(0)), UNUSED(V(0)));  /* class 1 */
    Run(0);
    CHECK_FAULT(SIM_PVS_E_DST, 0);
    Begin();
    Mov(DST(COLOR, 2, WALL), V(0));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_DST, 0);
    Begin();
    Mov(DST(TEXC, 6, WALL), V(0));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_DST, 0);

    /* class NONE: never read where the operation does not use the slot
     * (here a slot naming input 4 and an unwritten temporary), a fault
     * where it does */
    Begin();
    SetV(in[0], 1.25f, 2.0f, 3.0f, 1.0f);
    Put(R2PVS_OP_FRC | DST(TMP, 0, WALL), V(0), UNUSED(V(4)), UNUSED(T(11) | REL));
    Run(0);
    CHECK_CLEAN();
    CHECK_VEC(res.tmp[0], 0.25f, 0.0f, 0.0f, 0.0f);
    Begin();
    Put(R2PVS_OP_ADD | DST(TMP, 0, WALL), V(0), UNUSED(V(0)), UNUSED(V(0)));
    Run(0);
    CHECK_FAULT(SIM_PVS_E_SRC, 0);

    /* the position: all four components, or a fault */
    Begin();
    Mov(DST(TMP, 0, WALL), V(0));
    Sim_PvsRun(pg, npg, &par[0][0], 0, &in[0][0], &res);
    CHECK_FAULT(SIM_PVS_E_NO_POS, 0);
    Begin();
    Mov(DST(POS, 0, WX | WY | WZ), V(0));
    Sim_PvsRun(pg, npg, &par[0][0], 0, &in[0][0], &res);
    CHECK_FAULT(SIM_PVS_E_NO_POS, 0);
}

static void test_outputs(void)
{
    ULONG u;

    Begin();
    SetV(par[0], 0.1f, 0.2f, 0.3f, 0.4f);
    SetV(par[1], 0.5f, 0.6f, 0.7f, 0.8f);
    SetV(par[2], 4.0f, 5.0f, 6.0f, 7.0f);
    for (u = 0; u < 6; u++)
        SetV(in[R2PVS_IN_TEX0 + u], (float) u, 1.0f, 2.0f, 3.0f);
    SetV(in[R2PVS_IN_FOG], 0.75f, 0.0f, 0.0f, 1.0f);
    Mov(DST(COLOR, 0, WALL), C(0));
    Mov(DST(COLOR, 1, WALL), C(1));
    for (u = 0; u < 6; u++)
        Mov(DST(TEXC, u, WALL), V(R2PVS_IN_TEX0 + u));
    Mov(DST(FOGC, 0, WX), V(R2PVS_IN_FOG));
    Mov(DST(POINTSIZE, 0, WX), C(2));
    Run(3);
    CHECK_CLEAN();
    CHECK_VEC(res.out[SIM_PVS_OUT_COLOR0], 0.1f, 0.2f, 0.3f, 0.4f);
    CHECK_VEC(res.out[SIM_PVS_OUT_COLOR0 + 1], 0.5f, 0.6f, 0.7f, 0.8f);
    for (u = 0; u < 6; u++)
    {
        CHECK_VEC(res.out[SIM_PVS_OUT_TEX0 + u], (float) u, 1.0f, 2.0f, 3.0f);
        CHECK_HEX(res.written[SIM_PVS_OUT_TEX0 + u], 0xf);
    }
    CHECK_VEC(res.out[SIM_PVS_OUT_FOG], 0.75f, 0.0f, 0.0f, 1.0f);
    CHECK_HEX(res.written[SIM_PVS_OUT_FOG], 0x1);
    CHECK_VEC(res.out[SIM_PVS_OUT_PSIZE], 4.0f, 0.0f, 0.0f, 1.0f);
    CHECK_HEX(res.written[SIM_PVS_OUT_PSIZE], 0x1);
}

/* --- Frames: the core's stream with a program bound ---------------------------------- */

#define W_          320
#define H_          240
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00200000UL
#define VRAM_SIZE   0x01000000UL
#define VAP_TCL     (R_VAP_TCL_ENABLE | (9UL << R_VAP_VF_MAX_VTX_NUM_SHIFT))   /* the core's */

static ULONG stream[200000];
static ULONG spliced[260000];
static ULONG bindbuf[4096];
static ULONG unbindbuf[256];
static ULONG *vram;
static struct Core core;
static struct R2Cs cs;
static struct Sim sim;
static ULONG stream_swap = 1;
static UWORD ref[W_ * H_];
static float mvp_rows[4][4];        /* the MVP the fixed-function frame used, as uploaded */
static ULONG ff_compsel;            /* its SE_TCL_OUTPUT_VTX_COMP_SEL */

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; return 0; }

static void Fresh(void)
{
    struct CoreTarget t;
    struct CoreEnv e;

    Core_Free(&core);
    memset(&core, 0, sizeof(core));
    memset(vram, 0, VRAM_SIZE);
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, stream_swap);
    t.width = W_;
    t.height = H_;
    t.color_gpu = COLOR_GPU;
    t.color_pitch = W_;
    t.color_format = R_COLOR_FORMAT_RGB565;
    t.depth_gpu = DEPTH_GPU;
    t.depth_pitch = W_;
    e.alloc = HostAlloc;
    e.alloc_raw = NULL;
    e.free = HostFree;
    e.wait_idle = HostIdle;
    e.env = NULL;
    CHECK_INT(Core_Init(&core, &cs, &e, &t, TEX_GPU, vram + TEX_GPU / 4, TEX_SIZE), GL_NO_ERROR);
    Core_Viewport(&core, 0, 0, W_, H_);
}

static ULONG Streamed(void)
{
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(cs.error, R2_OK);
    return (ULONG) (cs.ptr - stream);
}

static const UWORD *Fb(void)
{
    return (const UWORD *) (vram + COLOR_GPU / 4);
}

/* Run a stream on a cleared colour and depth buffer */
static void Render(const ULONG *st, ULONG n, const char *name, int clean)
{
    char path[128];

    memset(vram + COLOR_GPU / 4, 0, W_ * H_ * 2);
    memset(vram + DEPTH_GPU / 4, 0, W_ * H_ * 2);
    Sim_Init(&sim, vram, 0, VRAM_SIZE, stream_swap, 1);
    Sim_Run(&sim, st, n);
    snprintf(path, sizeof(path), "build/host/pvs-%s.ppm", name);
    Sim_WritePPM(&sim, path, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, W_, H_);
    CHECK_INT(sim.unsupported, 0);
    if (clean)
    {
        if (sim.pvs_errors != 0)
            printf("  %s: %lu program faults, the first %s at %lu\n", name,
                   (unsigned long) sim.pvs_errors, Sim_PvsFaultName(sim.pvs_first),
                   (unsigned long) sim.pvs_first_at);
        CHECK_INT(sim.pvs_errors, 0);
    }
}

/* The fixed-function frame: rendered, kept as the reference, its MVP and
 * output selection noted */
static void RenderRef(ULONG n, const char *name)
{
    ULONG r, c, lit, i;

    Render(stream, n, name, 1);
    CHECK_INT(sim.pvs_vertices, 0);
    memcpy(ref, Fb(), sizeof(ref));
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            memcpy(&mvp_rows[r][c], &sim.vecraw[R_VS_MATRIX_2_MVP * 4 + r * 4 + c], sizeof(float));
    ff_compsel = sim.reg[R_SE_TCL_OUTPUT_VTX_COMP_SEL >> 2];
    lit = 0;
    for (i = 0; i < W_ * H_; i++)
        if (ref[i] != ref[0])
            lit++;
    CHECK(lit > 3000);
}

static ULONG Diff(void)
{
    const UWORD *fb = Fb();
    ULONG i, d = 0;

    for (i = 0; i < W_ * H_; i++)
        if (fb[i] != ref[i])
            d++;
    return d;
}

/* the back buffer at GL coordinates (lower-left origin) */
static ULONG Px(LONG x, LONG y)
{
    return Sim_Pixel(&sim, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, (ULONG) x, (ULONG) (H_ - 1 - y));
}

static ULONG Dec(ULONG v)
{
    return stream_swap ? R2Cs_Swap32(v) : v;
}

/* The next draw at or after dword `from` that runs the TCL
 * (VF_TCL_OUTPUT_VTX_ENABLE in its control dword), or n; *len: its dwords
 * (DRAW_INDX_2 with the INDX_BUFFER after it) */
static ULONG NextTclDraw(const ULONG *s, ULONG n, ULONG from, ULONG *len)
{
    ULONG i = from;
    ULONG h, l, op;

    while (i < n)
    {
        h = Dec(s[i]);
        if (R2_PKT_TYPE(h) == 2)
        {
            i++;
            continue;
        }
        l = 2 + R2_PKT_COUNT(h);
        if (R2_PKT_TYPE(h) == 3)
        {
            op = R2_PKT3_OPCODE(h);
            if (op == R2_OP_3D_DRAW_IMMD_2 || op == R2_OP_3D_DRAW_VBUF_2 || op == R2_OP_3D_DRAW_INDX_2)
            {
                if (op == R2_OP_3D_DRAW_INDX_2 && i + l < n)
                    l += 2 + R2_PKT_COUNT(Dec(s[i + l]));
                if (Dec(s[i + 1]) & R_VF_TCL_OUTPUT_VTX_ENABLE)
                {
                    *len = l;
                    return i;
                }
            }
        }
        i += l;
    }
    *len = 0;
    return n;
}

static ULONG Copy(ULONG *out, ULONG k, const ULONG *src, ULONG n)
{
    memcpy(out + k, src, n * sizeof(ULONG));
    return k + n;
}

/* The core's stream with ins before every TCL draw */
static ULONG SpliceAll(ULONG n, const ULONG *ins, ULONG nins)
{
    ULONG at = 0, k = 0, d, len;

    while ((d = NextTclDraw(stream, n, at, &len)) < n)
    {
        k = Copy(spliced, k, stream + at, d - at);
        k = Copy(spliced, k, ins, nins);
        k = Copy(spliced, k, stream + d, len);
        at = d + len;
    }
    return Copy(spliced, k, stream + at, n - at);
}

/* The last instruction of pg writing the position (POS_END, as Mesa) */
static ULONG PosEnd(void)
{
    ULONG i, pe = 0;

    for (i = 0; i < npg; i++)
        if ((pg[i * 4] & R2PVS_OUT_CLASS_MASK) == R2PVS_OUT_CLASS_POS)
            pe = i;
    return pe;
}

/* The packets binding pg with parameters par[0 .. npar), the way the core
 * will send them (R2E_Vectors: Mesa's veclinear uploads) */
static ULONG Bind(ULONG npar, ULONG compsel)
{
    struct R2Cs b;
    static ULONG bits[R2PVS_MAX_PARAM * 4];
    ULONG i, n0;

    R2Cs_InitBuffer(&b, bindbuf, sizeof(bindbuf) / 4, stream_swap);
    n0 = npg < R2PVS_BANK_INST ? npg : R2PVS_BANK_INST;
    R2E_Vectors(&b, R2PVS_PROG0, 4 * n0, pg);
    if (npg > R2PVS_BANK_INST)
        R2E_Vectors(&b, R2PVS_PROG1, 4 * (npg - R2PVS_BANK_INST), pg + 4 * R2PVS_BANK_INST);
    for (i = 0; i < 4 * npar; i++)
        bits[i] = R2Cs_FloatBits(par[i / 4][i % 4]);
    n0 = npar < R2PVS_BANK_PARAM ? npar : R2PVS_BANK_PARAM;
    if (n0 > 0)
        R2E_Vectors(&b, R2PVS_PARAM0, 4 * n0, bits);
    if (npar > R2PVS_BANK_PARAM)
        R2E_Vectors(&b, R2PVS_PARAM1, 4 * (npar - R2PVS_BANK_PARAM), bits + 4 * R2PVS_BANK_PARAM);
    R2E_Reg(&b, R2PVS_VAP_PVS_CNTL_1, CNTL1(0, PosEnd(), npg - 1));
    R2E_Reg(&b, R2PVS_VAP_PVS_CNTL_2, CNTL2(0, npar));
    R2E_Reg(&b, R_SE_TCL_OUTPUT_VTX_COMP_SEL, compsel);
    R2E_Reg(&b, R2PVS_SE_VAP_CNTL, VAP_TCL | R2PVS_VAP_PROG_VTX_SHADER_ENABLE);
    CHECK_INT(b.error, R2_OK);
    return (ULONG) (b.ptr - bindbuf);
}

/* Unbinding: the program bit off, the fixed-function output selection
 * back, and (matrix) the MVP sent again -- the program overwrote it */
static ULONG Unbind(int matrix)
{
    struct R2Cs b;
    ULONG bits[16];
    ULONG i;

    R2Cs_InitBuffer(&b, unbindbuf, sizeof(unbindbuf) / 4, stream_swap);
    R2E_Reg(&b, R2PVS_SE_VAP_CNTL, VAP_TCL);
    R2E_Reg(&b, R_SE_TCL_OUTPUT_VTX_COMP_SEL, ff_compsel);
    if (matrix)
    {
        for (i = 0; i < 16; i++)
            bits[i] = R2Cs_FloatBits(mvp_rows[i / 4][i % 4]);
        R2E_Vectors(&b, R_VS_MATRIX_2_MVP, 16, bits);
    }
    CHECK_INT(b.error, R2_OK);
    return (ULONG) (b.ptr - unbindbuf);
}

/* position = the MVP rows in parameters 0..3 times v0 (DP4 each), colour 0
 * from colour_src, texture coordinate 0 = v6 */
static void MvpProgram(ULONG colour_src)
{
    ULONG r;

    npg = 0;
    memset(par, 0, sizeof(par));
    for (r = 0; r < 4; r++)
        memcpy(par[r], mvp_rows[r], sizeof(par[r]));
    I2(R2PVS_OP_DOT, DST(POS, 0, WX), C(0), V(R2PVS_IN_POS));
    I2(R2PVS_OP_DOT, DST(POS, 0, WY), C(1), V(R2PVS_IN_POS));
    I2(R2PVS_OP_DOT, DST(POS, 0, WZ), C(2), V(R2PVS_IN_POS));
    I2(R2PVS_OP_DOT, DST(POS, 0, WW), C(3), V(R2PVS_IN_POS));
    Mov(DST(COLOR, 0, WALL), colour_src);
    Mov(DST(TEXC, 0, WALL), V(R2PVS_IN_TEX0));
}

#define SEL_PROG    (R_OUTPUT_XYZW | R_OUTPUT_COLOR_0 | R_OUTPUT_TEX_0)

static void Checker(void)
{
    UBYTE chk[8 * 8 * 4];
    ULONG i, on;

    for (i = 0; i < 64; i++)
    {
        on = ((i % 8) / 2 + (i / 8) / 2) & 1;
        chk[i * 4 + 0] = (UBYTE) (on ? 255 : 40);
        chk[i * 4 + 1] = (UBYTE) (on ? 255 : 200);
        chk[i * 4 + 2] = (UBYTE) (on ? 255 : 90);
        chk[i * 4 + 3] = 255;
    }
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 3, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, chk);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
}

/* variant 0: as it is; 1: red and blue of every colour swapped; 2: one
 * colour (200, 100, 50) everywhere */
static void Colour(ULONG variant, ULONG r, ULONG g, ULONG b)
{
    if (variant == 1)
        Core_Color4ub(&core, b, g, r, 255);
    else if (variant == 2)
        Core_Color4ub(&core, 200, 100, 50, 255);
    else
        Core_Color4ub(&core, r, g, b, 255);
}

/* A perspective scene: a textured, coloured floor seen at an angle, a
 * triangle through it (the depth test), one reaching behind the eye (near
 * clipping). Several TCL draws. */
static ULONG PerspScene(ULONG variant)
{
    Fresh();
    Core_ClearColor(&core, 0.0f, 0.0f, 0.25f, 0.0f);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Frustum(&core, -1.0, 1.0, -0.75, 0.75, 1.0, 60.0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Rotatef(&core, 12.0f, 0.0f, 1.0f, 0.0f);
    Core_Rotatef(&core, 5.0f, 1.0f, 0.0f, 0.0f);
    Core_Translatef(&core, 0.3f, 0.0f, -1.0f);
    Core_Enable(&core, GL_DEPTH_TEST, 1);
    Checker();
    Core_Begin(&core, GL_QUADS);
    Colour(variant, 255, 64, 32);   Core_TexCoord2f(&core, 0.0f, 0.0f); Core_Vertex3f(&core, -5.0f, -1.0f, -2.0f);
    Colour(variant, 32, 255, 64);   Core_TexCoord2f(&core, 5.0f, 0.0f); Core_Vertex3f(&core, 5.0f, -1.0f, -2.0f);
    Colour(variant, 64, 32, 255);   Core_TexCoord2f(&core, 5.0f, 9.0f); Core_Vertex3f(&core, 5.0f, -1.0f, -40.0f);
    Colour(variant, 255, 255, 128); Core_TexCoord2f(&core, 0.0f, 9.0f); Core_Vertex3f(&core, -5.0f, -1.0f, -40.0f);
    Core_End(&core);
    Core_Begin(&core, GL_TRIANGLES);
    Colour(variant, 250, 120, 10);  Core_TexCoord2f(&core, 0.0f, 0.0f); Core_Vertex3f(&core, -2.0f, -2.0f, -8.0f);
    Colour(variant, 10, 120, 250);  Core_TexCoord2f(&core, 1.0f, 0.0f); Core_Vertex3f(&core, 1.5f, -2.0f, -12.0f);
    Colour(variant, 120, 250, 10);  Core_TexCoord2f(&core, 0.5f, 1.5f); Core_Vertex3f(&core, -0.5f, 1.2f, -10.0f);
    /* through the near plane: (0.2, 0.3, 1.5) lies behind the eye */
    Colour(variant, 200, 200, 255); Core_TexCoord2f(&core, 0.0f, 0.0f); Core_Vertex3f(&core, -0.6f, 0.5f, -3.0f);
    Colour(variant, 255, 200, 200); Core_TexCoord2f(&core, 2.0f, 0.0f); Core_Vertex3f(&core, 0.6f, 0.3f, -3.0f);
    Colour(variant, 200, 255, 200); Core_TexCoord2f(&core, 1.0f, 2.0f); Core_Vertex3f(&core, 0.2f, 0.3f, 1.5f);
    Core_End(&core);
    return Streamed();
}

/* One textured, coloured triangle in perspective: a single TCL draw */
static ULONG OneTriangle(void)
{
    Fresh();
    Core_ClearColor(&core, 0.1f, 0.1f, 0.1f, 0.0f);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Frustum(&core, -1.0, 1.0, -0.75, 0.75, 1.0, 20.0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Rotatef(&core, 30.0f, 0.0f, 1.0f, 0.0f);
    Checker();
    Core_Begin(&core, GL_TRIANGLES);
    Core_Color4ub(&core, 255, 80, 40, 255);  Core_TexCoord2f(&core, 0.0f, 0.0f); Core_Vertex3f(&core, -1.5f, -1.0f, -3.0f);
    Core_Color4ub(&core, 40, 255, 80, 255);  Core_TexCoord2f(&core, 3.0f, 0.0f); Core_Vertex3f(&core, 1.5f, -1.2f, -5.0f);
    Core_Color4ub(&core, 80, 40, 255, 255);  Core_TexCoord2f(&core, 1.5f, 2.0f); Core_Vertex3f(&core, 0.0f, 1.3f, -4.0f);
    Core_End(&core);
    return Streamed();
}

/* GLQuake's alias models, shaped (test_sim's AliasScene): arrays, packed
 * colours, a modulated texture, depth, glDrawElements in two halves;
 * locked: from the stream in VRAM (3D_DRAW_INDX_2), else immediate */
#define GRID 9
static ULONG AliasScene(ULONG locked)
{
    static float pos[GRID * GRID * 3];
    static float st[GRID * GRID * 2];
    static UBYTE col[GRID * GRID * 4];
    static UWORD idx[(GRID - 1) * (GRID - 1) * 6];
    UBYTE tex[8 * 8 * 4];
    ULONG x, y, i, n;

    Fresh();
    for (y = 0; y < GRID; y++)
        for (x = 0; x < GRID; x++)
        {
            i = y * GRID + x;
            pos[i * 3 + 0] = 40.0f + (float) x * 25.0f + (float) ((x * y) % 3);
            pos[i * 3 + 1] = 20.0f + (float) y * 25.0f;
            pos[i * 3 + 2] = (float) ((x + y) % 4) - 2.0f;
            st[i * 2 + 0] = (float) x / (GRID - 1);
            st[i * 2 + 1] = (float) y / (GRID - 1);
            col[i * 4 + 0] = 255;
            col[i * 4 + 1] = (UBYTE) (64 + x * 20);
            col[i * 4 + 2] = (UBYTE) (64 + y * 20);
            col[i * 4 + 3] = (UBYTE) (255 - x * 10);
        }
    n = 0;
    for (y = 0; y + 1 < GRID; y++)
        for (x = 0; x + 1 < GRID; x++)
        {
            i = y * GRID + x;
            idx[n++] = (UWORD) i;
            idx[n++] = (UWORD) (i + 1);
            idx[n++] = (UWORD) (i + GRID);
            idx[n++] = (UWORD) (i + 1);
            idx[n++] = (UWORD) (i + GRID + 1);
            idx[n++] = (UWORD) (i + GRID);
        }
    for (i = 0; i < 64; i++)
    {
        tex[i * 4 + 0] = (UBYTE) ((i & 1) ? 255 : 128);
        tex[i * 4 + 1] = (UBYTE) ((i & 8) ? 255 : 160);
        tex[i * 4 + 2] = 200;
        tex[i * 4 + 3] = 255;
    }
    Core_ClearColor(&core, 0.0f, 0.0f, 0.25f, 0.0f);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Ortho(&core, 0, W_, 0, H_, -10, 10);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Enable(&core, GL_DEPTH_TEST, 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
    Core_TexCoordPointer(&core, 2, GL_FLOAT, 0, st);
    Core_ColorPointer(&core, 4, MGL_UBYTE_ARGB, 0, col);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
    if (locked)
        Core_LockArrays(&core, 0, GRID * GRID);
    Core_DrawElements(&core, GL_TRIANGLES, (LONG) (n / 2), GL_UNSIGNED_SHORT, idx);
    Core_DrawElements(&core, GL_TRIANGLES, (LONG) (n - n / 2), GL_UNSIGNED_SHORT, idx + n / 2);
    if (locked)
        Core_UnlockArrays(&core);
    CHECK_INT(core.stat_lock_draws, locked ? 2 : 0);
    return Streamed();
}

/* The fixed-function frame of a scene, then the same stream with the MVP
 * program bound before every TCL draw: the same pixels */
static void SameFrame(ULONG n, const char *ff, const char *pv)
{
    ULONG nb, ns;

    RenderRef(n, ff);
    MvpProgram(V(R2PVS_IN_COLOR0));
    nb = Bind(4, SEL_PROG);
    ns = SpliceAll(n, bindbuf, nb);
    CHECK(ns > n);
    Render(spliced, ns, pv, 1);
    CHECK(sim.pvs_vertices > 0);
    CHECK_INT(Diff(), 0);
}

static void test_frames(void)
{
    ULONG n;

    n = PerspScene(0);
    SameFrame(n, "persp-ff", "persp-prog");
    stream_swap = 0;                    /* the other stream byte order */
    n = PerspScene(0);
    SameFrame(n, "persp-ff-noswap", "persp-prog-noswap");
    stream_swap = 1;
    n = AliasScene(0);
    SameFrame(n, "alias-ff", "alias-prog");
    n = AliasScene(1);
    SameFrame(n, "alias-locked-ff", "alias-locked-prog");
}

/* A program that changes the colour really runs: colour 0 = v2.zyxw gives
 * the frame the fixed-function path draws with red and blue swapped at the
 * source; colour 0 = a parameter, the frame with that one colour */
static void test_colour_programs(void)
{
    ULONG n, nb, ns;
    static UWORD plain[W_ * H_];

    n = PerspScene(0);
    RenderRef(n, "persp-ff");
    memcpy(plain, ref, sizeof(plain));
    MvpProgram(SRC(R2PVS_IN_COLOR0, Z, Y, X, W, ATTR, 0));
    nb = Bind(4, SEL_PROG);
    ns = SpliceAll(n, bindbuf, nb);
    n = PerspScene(1);
    RenderRef(n, "persp-ff-swapped");
    Render(spliced, ns, "persp-prog-swapped", 1);
    CHECK_INT(Diff(), 0);
    memcpy(ref, plain, sizeof(ref));
    CHECK(Diff() > 3000);               /* and not the plain picture */

    n = PerspScene(2);
    RenderRef(n, "persp-ff-one");
    n = PerspScene(0);
    MvpProgram(C(4));
    SetV(par[4], (float) 200 / 255.0f, (float) 100 / 255.0f, (float) 50 / 255.0f, 1.0f);
    nb = Bind(5, SEL_PROG);
    ns = SpliceAll(n, bindbuf, nb);
    Render(spliced, ns, "persp-prog-one", 1);
    CHECK_INT(Diff(), 0);
}

/* Unbinding returns to the fixed-function result -- once the MVP the
 * program's instructions overwrote (vector 0x88 = instruction 8) is sent
 * again. The bound draw swaps red and blue, the same draw follows
 * unbound over it. */
static void test_unbind(void)
{
    ULONG n, d, len, len2, nb, nu, k;

    n = OneTriangle();
    RenderRef(n, "one-ff");
    d = NextTclDraw(stream, n, 0, &len);
    CHECK(d < n);
    CHECK_INT(NextTclDraw(stream, n, d + len, &len2), n);      /* one draw */
    MvpProgram(SRC(R2PVS_IN_COLOR0, Z, Y, X, W, ATTR, 0));
    while (npg < 20)
        Mov(DST(TMP, npg % 12, WALL), C(0));
    CHECK(R2PVS_PROG0 + npg > R_VS_MATRIX_2_MVP + 4);         /* over the whole MVP */
    nb = Bind(4, SEL_PROG);

    /* bound alone: a different picture */
    k = Copy(spliced, 0, stream, d);
    k = Copy(spliced, k, bindbuf, nb);
    k = Copy(spliced, k, stream + d, n - d);
    Render(spliced, k, "one-bound", 1);
    CHECK_INT(sim.pvs_vertices, 3);
    CHECK(Diff() > 1000);

    /* bound, drawn, unbound with the matrix sent again, drawn: as before */
    nu = Unbind(1);
    k = Copy(spliced, 0, stream, d);
    k = Copy(spliced, k, bindbuf, nb);
    k = Copy(spliced, k, stream + d, len);
    k = Copy(spliced, k, unbindbuf, nu);
    k = Copy(spliced, k, stream + d, n - d);
    Render(spliced, k, "one-unbound", 1);
    CHECK_INT(sim.pvs_vertices, 3);
    CHECK_INT(Diff(), 0);

    /* without the matrix: the program's bits as an MVP, not the picture */
    nu = Unbind(0);
    k = Copy(spliced, 0, stream, d);
    k = Copy(spliced, k, bindbuf, nb);
    k = Copy(spliced, k, stream + d, len);
    k = Copy(spliced, k, unbindbuf, nu);
    k = Copy(spliced, k, stream + d, n - d);
    Render(spliced, k, "one-unbound-nomatrix", 1);
    CHECK(Diff() > 1000);
}

/* --- Hand-made vertices: the input registers as the fetch fills them -------------- */

/* A 565 pixel as the sim writes a colour and Sim_Pixel reads it back */
static ULONG Expect(float r, float g, float b)
{
    ULONG d = ((ULONG) (r * 31.0f + 0.5f) << 11) | ((ULONG) (g * 63.0f + 0.5f) << 5)
            | (ULONG) (b * 31.0f + 0.5f);

    return ((((d >> 11) & 31) * 255 / 31) << 16) | ((((d >> 5) & 63) * 255 / 63) << 8)
         | ((d & 31) * 255 / 31);
}

static void Out(struct R2Cs *b, ULONG v)
{
    ULONG *p = R2Cs_Room(b, 1);

    if (p != NULL)
    {
        *p = R2_OUT(b, v);
        b->ptr = p + 1;
    }
}

static ULONG FloatBits(float f)
{
    return R2Cs_FloatBits(f);
}

/* One triangle around (cx, cy) in clip space, its vertex format fmt0/fmt1
 * and the dwords after x y (z) of each vertex in tail[0 .. ntail) -- the
 * same for all three */
static void HandTri(struct R2Cs *b, float cx, float cy, ULONG fmt0, ULONG fmt1,
                    const ULONG *tail, ULONG ntail)
{
    static const float dx[3] = { -0.15f, 0.15f, 0.0f };
    static const float dy[3] = { -0.15f, -0.15f, 0.15f };
    ULONG per, i, k;

    per = 2 + ((fmt0 & R_VTX_Z0) ? 1 : 0) + ((fmt0 & R_VTX_W0) ? 1 : 0) + ntail;
    R2E_Reg(b, R_SE_VTX_FMT_0, fmt0);
    R2E_Reg(b, R_SE_VTX_FMT_1, fmt1);
    Out(b, R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 3 * per));
    Out(b, R_VF_PRIM_TRIANGLES | R_VF_PRIM_WALK_RING | R_VF_TCL_OUTPUT_VTX_ENABLE
        | R_VF_COLOR_ORDER_RGBA | (3UL << R_VF_VERTEX_NUMBER_SHIFT));
    for (i = 0; i < 3; i++)
    {
        Out(b, FloatBits(cx + dx[i]));
        Out(b, FloatBits(cy + dy[i]));
        if (fmt0 & R_VTX_Z0)
            Out(b, FloatBits(0.0f));
        if (fmt0 & R_VTX_W0)
            Out(b, FloatBits(1.0f));
        for (k = 0; k < ntail; k++)
            Out(b, tail[k]);
    }
}

/* pg bound (Bind) into b */
static void BindInto(struct R2Cs *b, ULONG npar, ULONG compsel)
{
    ULONG n, i;

    n = Bind(npar, compsel);
    for (i = 0; i < n; i++)
        Out(b, Dec(bindbuf[i]));
}

/* The program: position = v0, colour 0 = src (0: none) */
static void BindColour(struct R2Cs *b, ULONG src, ULONG compsel)
{
    npg = 0;
    Mov(DST(POS, 0, WALL), V(R2PVS_IN_POS));
    if (src != 0)
        Mov(DST(COLOR, 0, WALL), src);
    BindInto(b, 1, compsel);
}

/* window pixel at clip (cx, cy - 0.05): inside HandTri's triangle */
static ULONG At(float cx, float cy)
{
    return Px((LONG) ((cx + 1.0f) * 0.5f * W_), (LONG) ((cy - 0.05f + 1.0f) * 0.5f * H_));
}

static void test_inputs(void)
{
    static struct R2Cs b;
    ULONG n, d, len, k;
    ULONG t[16];
    ULONG full0, full1;

    /* the core's state (render target, viewport, an untextured combiner)
     * up to its first TCL draw, which is replaced */
    Fresh();
    Core_ClearColor(&core, 0.5f, 0.5f, 0.5f, 0.0f);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Core_Begin(&core, GL_TRIANGLES);
    Core_Vertex3f(&core, 0.0f, 0.0f, 0.0f);
    Core_Vertex3f(&core, 0.1f, 0.0f, 0.0f);
    Core_Vertex3f(&core, 0.0f, 0.1f, 0.0f);
    Core_End(&core);
    n = Streamed();
    d = NextTclDraw(stream, n, 0, &len);
    CHECK(d < n);
    k = Copy(spliced, 0, stream, d);
    R2Cs_InitBuffer(&b, spliced + k, sizeof(spliced) / 4 - k, stream_swap);

    /* alone, each attribute: normal; colour 1 (FP_RGB: alpha 1) behind a
     * packed colour 0; fog (f, 0, 0, 1); four and two texture components */
    t[0] = FloatBits(0.3f); t[1] = FloatBits(0.6f); t[2] = FloatBits(0.9f);
    BindColour(&b, V(R2PVS_IN_NORMAL), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, -0.8f, 0.8f, R_VTX_Z0 | R_VTX_N0, 0, t, 3);
    t[0] = 0xff0000ffUL;                            /* colour 0: red */
    t[1] = FloatBits(0.9f); t[2] = FloatBits(0.3f); t[3] = FloatBits(0.6f);
    BindColour(&b, SRC(R2PVS_IN_COLOR1, X, Y, W, W, ATTR, 0), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, -0.4f, 0.8f, R_VTX_Z0 | (R_VTX_PK_RGBA << R_VTX_COLOR_0_SHIFT)
            | (R_VTX_FP_RGB << (R_VTX_COLOR_0_SHIFT + 2)), 0, t, 4);
    t[0] = FloatBits(0.6f);
    BindColour(&b, V(R2PVS_IN_FOG), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, 0.0f, 0.8f, R_VTX_Z0 | R_VTX_DISCRETE_FOG, 0, t, 1);
    t[0] = FloatBits(0.3f); t[1] = FloatBits(0.6f); t[2] = FloatBits(0.9f); t[3] = FloatBits(0.5f);
    t[4] = FloatBits(0.9f); t[5] = FloatBits(0.3f);
    BindColour(&b, V(R2PVS_IN_TEX0), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, 0.4f, 0.8f, R_VTX_Z0, 4 | (2 << 3), t, 6);
    BindColour(&b, SRC(R2PVS_IN_TEX0 + 1, Z, W, X, Y, ATTR, 0), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, 0.8f, 0.8f, R_VTX_Z0, 4 | (2 << 3), t, 6);

    /* absent: GL's defaults -- normal (0,0,1,1), colour 0 white, colour 1
     * (0,0,0,1); and a position of x, y only: (x, y, 0, 1) */
    BindColour(&b, SRC(R2PVS_IN_NORMAL, W, Z, Y, X, ATTR, 0), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, -0.8f, 0.3f, R_VTX_Z0, 0, t, 0);
    BindColour(&b, V(R2PVS_IN_COLOR0), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, -0.4f, 0.3f, R_VTX_Z0, 0, t, 0);
    BindColour(&b, SRC(R2PVS_IN_COLOR1, X, W, Y, W, ATTR, 0), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, 0.0f, 0.3f, R_VTX_Z0, 0, t, 0);
    BindColour(&b, SRC(R2PVS_IN_FOG, W, X, W, X, ATTR, 0), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, 0.4f, 0.3f, R_VTX_Z0, 0, t, 0);
    BindColour(&b, SRC(R2PVS_IN_POS, Z, W, Z, W, ATTR, 0), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, 0.8f, 0.3f, 0, 0, t, 0);

    /* everything at once, in the R200's order: position xyzw, normal, fog,
     * colour 0 packed, colour 1 FP_RGBA, texture 0 (3), texture 1 (4) */
    full0 = R_VTX_Z0 | R_VTX_W0 | R_VTX_N0 | R_VTX_DISCRETE_FOG
          | (R_VTX_PK_RGBA << R_VTX_COLOR_0_SHIFT) | (R_VTX_FP_RGBA << (R_VTX_COLOR_0_SHIFT + 2));
    full1 = 3 | (4 << 3);
    t[0] = FloatBits(0.1f); t[1] = FloatBits(0.2f); t[2] = FloatBits(0.95f);       /* normal */
    t[3] = FloatBits(0.7f);                                                         /* fog */
    t[4] = (255UL << 24) | (230UL << 16) | (77UL << 8) | 153UL;                     /* a b g r */
    t[5] = FloatBits(0.2f); t[6] = FloatBits(0.4f); t[7] = FloatBits(0.8f); t[8] = FloatBits(1.0f);
    t[9] = FloatBits(0.85f); t[10] = FloatBits(0.15f); t[11] = FloatBits(0.45f);   /* tex 0 */
    t[12] = FloatBits(0.35f); t[13] = FloatBits(0.65f); t[14] = FloatBits(0.05f); t[15] = FloatBits(0.75f);
    BindColour(&b, V(R2PVS_IN_NORMAL), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, -0.8f, -0.2f, full0, full1, t, 16);
    BindColour(&b, SRC(R2PVS_IN_FOG, X, Y, Z, Z, ATTR, 0), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, -0.4f, -0.2f, full0, full1, t, 16);
    BindColour(&b, V(R2PVS_IN_COLOR0), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, 0.0f, -0.2f, full0, full1, t, 16);
    BindColour(&b, V(R2PVS_IN_COLOR1), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, 0.4f, -0.2f, full0, full1, t, 16);
    BindColour(&b, V(R2PVS_IN_TEX0), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, 0.8f, -0.2f, full0, full1, t, 16);
    BindColour(&b, SRC(R2PVS_IN_TEX0 + 1, Y, W, Z, X, ATTR, 0), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, -0.8f, -0.7f, full0, full1, t, 16);

    /* into the pipeline: colours clamped; a colour COMP_SEL does not
     * select passes the vertex's own through */
    SetV(par[0], 2.0f, -1.0f, 0.6f, 1.0f);
    BindColour(&b, C(0), SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, -0.4f, -0.7f, R_VTX_Z0, 0, t, 0);
    t[0] = (255UL << 24) | (230UL << 16) | (77UL << 8) | 153UL;
    BindColour(&b, 0, R_OUTPUT_XYZW);
    HandTri(&b, 0.0f, -0.7f, R_VTX_Z0 | (R_VTX_PK_RGBA << R_VTX_COLOR_0_SHIFT), 0, t, 1);
    CHECK_INT(b.error, R2_OK);
    Render(spliced, (ULONG) (b.ptr - spliced), "inputs", 1);
    CHECK_INT(sim.pvs_vertices, 3 * 18);

    CHECK_HEX(At(-0.8f, 0.8f), Expect(0.3f, 0.6f, 0.9f));
    CHECK_HEX(At(-0.4f, 0.8f), Expect(0.9f, 0.3f, 1.0f));      /* (r, g, a, a): alpha 1 */
    CHECK_HEX(At(0.0f, 0.8f), Expect(0.6f, 0.0f, 0.0f));
    CHECK_HEX(At(0.4f, 0.8f), Expect(0.3f, 0.6f, 0.9f));
    CHECK_HEX(At(0.8f, 0.8f), Expect(0.0f, 1.0f, 0.9f));       /* (0.9, 0.3, 0, 1).zwx */
    CHECK_HEX(At(-0.8f, 0.3f), Expect(1.0f, 1.0f, 0.0f));      /* normal .wzy */
    CHECK_HEX(At(-0.4f, 0.3f), Expect(1.0f, 1.0f, 1.0f));
    CHECK_HEX(At(0.0f, 0.3f), Expect(0.0f, 1.0f, 0.0f));       /* colour 1 .xwy */
    CHECK_HEX(At(0.4f, 0.3f), Expect(1.0f, 0.0f, 1.0f));       /* fog .wxw */
    CHECK_HEX(At(0.8f, 0.3f), Expect(0.0f, 1.0f, 0.0f));       /* position .zwz */
    CHECK_HEX(At(-0.8f, -0.2f), Expect(0.1f, 0.2f, 0.95f));
    CHECK_HEX(At(-0.4f, -0.2f), Expect(0.7f, 0.0f, 0.0f));
    CHECK_HEX(At(0.0f, -0.2f), Expect(153.0f / 255.0f, 77.0f / 255.0f, 230.0f / 255.0f));
    CHECK_HEX(At(0.4f, -0.2f), Expect(0.2f, 0.4f, 0.8f));
    CHECK_HEX(At(0.8f, -0.2f), Expect(0.85f, 0.15f, 0.45f));
    CHECK_HEX(At(-0.8f, -0.7f), Expect(0.65f, 0.75f, 0.05f));  /* texture 1 .ywz */
    CHECK_HEX(At(-0.4f, -0.7f), Expect(1.0f, 0.0f, 0.6f));     /* clamped */
    CHECK_HEX(At(0.0f, -0.7f), Expect(153.0f / 255.0f, 77.0f / 255.0f, 230.0f / 255.0f));
    CHECK(At(0.6f, -0.7f) == Px(2, 2));                         /* nothing drawn there */
    CHECK(At(0.6f, -0.7f) != At(0.0f, -0.7f));

    /* a colour COMP_SEL selects that the program never writes: a fault */
    R2Cs_InitBuffer(&b, spliced + d, sizeof(spliced) / 4 - d, stream_swap);
    BindColour(&b, 0, SEL_PROG & ~R_OUTPUT_TEX_0);
    HandTri(&b, 0.0f, 0.0f, R_VTX_Z0, 0, t, 0);
    Render(spliced, (ULONG) (b.ptr - spliced), "inputs-unwritten", 0);
    CHECK_INT(sim.pvs_errors, 3);
    CHECK_INT(sim.pvs_first, SIM_PVS_E_OUTPUT);
}

/* --- The RVP loader ---------------------------------------------------------------- */

static unsigned char blob[16384];

static void Put32(ULONG at, ULONG v)
{
    blob[4 * at + 0] = (unsigned char) (v >> 24);
    blob[4 * at + 1] = (unsigned char) (v >> 16);
    blob[4 * at + 2] = (unsigned char) (v >> 8);
    blob[4 * at + 3] = (unsigned char) v;
}

/* pg as an RVP blob with nparams, POS_END, the bindings (2 dwords each),
 * constants and source text; returns its size */
static ULONG MakeBlob(ULONG nparams, ULONG pos_end, const ULONG *bind, ULONG nbind,
                      const float *consts, ULONG nconst, ULONG outputs, const char *text)
{
    ULONG i, at, tl, f;

    tl = (ULONG) strlen(text);
    memset(blob, 0, sizeof(blob));
    Put32(0, RVP_MAGIC);
    Put32(1, ((ULONG) RVP_VERSION << 16) | RVP_HDR_SIZE);
    Put32(2, (npg << 16) | nparams);
    Put32(3, (pos_end << 16) | nbind);
    Put32(4, nconst << 16);
    Put32(5, RVP_IN_POS | RVP_IN_COLOR0 | RVP_IN_TEX0);
    Put32(6, outputs);
    Put32(7, tl);
    at = RVP_HDR_SIZE / 4;
    for (i = 0; i < 4 * npg; i++)
        Put32(at++, pg[i]);
    for (i = 0; i < 2 * nbind; i++)
        Put32(at++, bind[i]);
    for (i = 0; i < 4 * nconst; i++)
    {
        memcpy(&f, &consts[i], 4);
        Put32(at++, f);
    }
    memcpy(blob + 4 * at, text, tl);
    return 4 * at + ((tl + 3) & ~3UL);
}

static ULONG VecWord(ULONG addr, ULONG c)
{
    return sim.vecraw[addr * 4 + c];
}

static float VecFloat(ULONG addr, ULONG c)
{
    float f;

    memcpy(&f, &sim.vecraw[addr * 4 + c], sizeof(f));
    return f;
}

static void CheckParam(int line, ULONG p, float a, float b, float c, float d)
{
    float v[4];
    ULONG k;
    ULONG addr = (p < 96) ? R2PVS_PARAM0 + p : R2PVS_PARAM1 + p - 96;

    for (k = 0; k < 4; k++)
        v[k] = VecFloat(addr, k);
    CheckVec(line, v, a, b, c, d);
}
#define CHECK_PARAM(p, a, b, c, d) CheckParam(__LINE__, (p), (a), (b), (c), (d))

#define BIND(param, kind, a, b) (((ULONG) (param) << 16) | (kind)), (((ULONG) (a) << 16) | (b))

static void test_rvp_loader(void)
{
    static const float mv[16] = { 2, 0, 0, 0,  0, 2, 0, 0,  0, 0, 2, 0,  1, 2, 3, 1 };
    static const float mvp[16] = { 1, 5, 9, 13,  2, 6, 10, 14,  3, 7, 11, 15,  4, 8, 12, 16 };
    static const float consts[8] = { 0.5f, 1.5f, 2.5f, 3.5f,  -1, -2, -3, -4 };
    static float local[96 * 4];
    static float env[96 * 4];
    static const ULONG bind[] = {
        BIND(0, RVP_BIND_CONST, 0, 0),
        BIND(99, RVP_BIND_CONST, 1, 0),
        BIND(1, RVP_BIND_LOCAL, 5, 0),
        BIND(2, RVP_BIND_ENV, 95, 0),
        BIND(3, RVP_BIND_MATRIX, RVP_MTX_MVP, 2),
        BIND(4, RVP_BIND_MATRIX, RVP_MTX_MODELVIEW, 0 | RVP_MTXF_INVERSE),
        BIND(5, RVP_BIND_MATRIX, RVP_MTX_MODELVIEW, 3 | RVP_MTXF_TRANSPOSE),
        BIND(6, RVP_BIND_MATRIX, RVP_MTX_MODELVIEW, 3 | RVP_MTXF_INVERSE | RVP_MTXF_TRANSPOSE),
        BIND(7, RVP_BIND_MATRIX, RVP_MTX_MODELVIEW, 0),
        BIND(8, RVP_BIND_MATRIX, RVP_MTX_TEXTURE0 + 5, 1)      /* NULL: the identity */
    };
    struct SimRvpState gl;
    ULONG size, k;
    ULONG empty[16];
    LONG e;

    memset(&gl, 0, sizeof(gl));
    SetV(local + 4 * 5, 7.0f, 8.0f, 9.0f, 10.0f);
    SetV(env + 4 * 95, -7.0f, -8.0f, -9.0f, -10.0f);
    gl.local = local;
    gl.env = env;
    gl.mtx[RVP_MTX_MODELVIEW] = mv;
    gl.mtx[RVP_MTX_MVP] = mvp;
    npg = 0;
    Mov(DST(POS, 0, WALL), V(0));
    for (k = 1; k < 70; k++)                    /* 70: into PVS_PROG1 */
        Mov(DST(TMP, k % 12, WALL), C(k % 10));

    Sim_Init(&sim, vram, 0, VRAM_SIZE, 1, 1);
    size = MakeBlob(100, 0, bind, 10, consts, 2, RVP_OUT_POS | RVP_OUT_COLOR0 | RVP_OUT_TEX0
                    | RVP_OUT_TEX0 << 3 | RVP_OUT_FOGC, "!!ARBvp1.0\nEND\n");
    /* malformed: nothing is sent */
    memset(empty, 0, sizeof(empty));
    CHECK_INT(Sim_LoadRvp(&sim, blob, 39, &gl), SIM_RVP_E_SIZE);
    CHECK_INT(Sim_LoadRvp(&sim, blob, size - 4, &gl), SIM_RVP_E_SIZE);
    Put32(0, 0x52565032UL);
    CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), SIM_RVP_E_MAGIC);
    Put32(0, RVP_MAGIC);
    Put32(1, (2UL << 16) | RVP_HDR_SIZE);
    CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), SIM_RVP_E_MAGIC);
    Put32(1, (1UL << 16) | RVP_HDR_SIZE);
    Put32(3, (70UL << 16) | 10);                /* POS_END past the program */
    CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), SIM_RVP_E_COUNTS);
    Put32(3, 10);
    Put32(2, (0UL << 16) | 100);
    CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), SIM_RVP_E_COUNTS);
    Put32(2, (129UL << 16) | 100);
    CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), SIM_RVP_E_COUNTS);
    Put32(2, (70UL << 16) | 193);
    CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), SIM_RVP_E_COUNTS);
    Put32(2, (70UL << 16) | 99);                /* the binding of parameter 99 past it */
    CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), SIM_RVP_E_BIND);
    Put32(2, (70UL << 16) | 100);
    k = RVP_HDR_SIZE / 4 + 4 * 70;              /* the bindings */
    Put32(k + 1, 2UL << 16);                    /* constant 2 of 2 */
    CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), SIM_RVP_E_BIND);
    Put32(k + 1, 0);
    Put32(k + 5, 96UL << 16);                   /* program.local[96] */
    CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), SIM_RVP_E_BIND);
    Put32(k + 5, 5UL << 16);
    Put32(k + 9, ((ULONG) RVP_MTX_MVP << 16) | 4);      /* row 4 */
    CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), SIM_RVP_E_BIND);
    Put32(k + 9, (9UL << 16) | 2);                      /* matrix 9 */
    CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), SIM_RVP_E_BIND);
    Put32(k + 9, ((ULONG) RVP_MTX_MVP << 16) | 0x42);   /* an unknown flag */
    CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), SIM_RVP_E_BIND);
    Put32(k + 9, ((ULONG) RVP_MTX_MVP << 16) | 2);
    Put32(k + 8, (3UL << 16) | 5);                      /* kind 5 */
    CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), SIM_RVP_E_BIND);
    Put32(k + 8, (3UL << 16) | RVP_BIND_MATRIX);
    CHECK(memcmp(&sim.vecraw[R2PVS_PROG0 * 4], empty, sizeof(empty)) == 0);
    CHECK_HEX(sim.reg[R2PVS_SE_VAP_CNTL >> 2], 0);

    /* well-formed, the stream not swapped */
    sim.swap = 0;
    e = Sim_LoadRvp(&sim, blob, size, &gl);
    CHECK_INT(e, 0);
    CHECK_HEX(sim.reg[R2PVS_SE_VAP_CNTL >> 2], R_VAP_TCL_ENABLE | R2PVS_VAP_PROG_VTX_SHADER_ENABLE);
    CHECK_HEX(sim.reg[R2PVS_VAP_PVS_CNTL_1 >> 2], CNTL1(0, 0, 69));
    CHECK_HEX(sim.reg[R2PVS_VAP_PVS_CNTL_2 >> 2], CNTL2(0, 100));
    CHECK_HEX(sim.reg[R_SE_TCL_OUTPUT_VTX_COMP_SEL >> 2], R_OUTPUT_XYZW | R_OUTPUT_COLOR_0
              | R_OUTPUT_TEX_0 | (R_OUTPUT_TEX_0 << 3) | (1UL << 24));
    for (k = 0; k < 4; k++)
    {
        CHECK_HEX(VecWord(R2PVS_PROG0, k), pg[k]);
        CHECK_HEX(VecWord(R2PVS_PROG0 + 63, k), pg[63 * 4 + k]);
        CHECK_HEX(VecWord(R2PVS_PROG1 + 5, k), pg[69 * 4 + k]);
    }
    CHECK_PARAM(0, 0.5f, 1.5f, 2.5f, 3.5f);
    CHECK_PARAM(99, -1.0f, -2.0f, -3.0f, -4.0f);        /* in PVS_PARAM1 */
    CHECK_PARAM(1, 7.0f, 8.0f, 9.0f, 10.0f);
    CHECK_PARAM(2, -7.0f, -8.0f, -9.0f, -10.0f);
    CHECK_PARAM(3, 9.0f, 10.0f, 11.0f, 12.0f);          /* mvp row 2 (column-major) */
    CHECK_PARAM(4, 0.5f, 0.0f, 0.0f, -0.5f);            /* modelview^-1 row 0 */
    CHECK_PARAM(5, 1.0f, 2.0f, 3.0f, 1.0f);             /* modelview^T row 3 */
    CHECK_PARAM(6, -0.5f, -1.0f, -1.5f, 1.0f);          /* (modelview^-1)^T row 3 */
    CHECK_PARAM(7, 2.0f, 0.0f, 0.0f, 1.0f);
    CHECK_PARAM(8, 0.0f, 1.0f, 0.0f, 0.0f);
    CHECK_PARAM(50, 0.0f, 0.0f, 0.0f, 0.0f);            /* no binding names it */
}

/* A compiled program end to end: the one-triangle frame drawn by the
 * fixed-function path, then its state up to the draw, the blob loaded
 * (MVP rows bound by RVP_BIND_MATRIX from the GL matrix), the draw: the
 * same pixels, in both stream byte orders */
static void test_rvp_frame(void)
{
    static const float one[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    static const ULONG bind[] = {
        BIND(0, RVP_BIND_MATRIX, RVP_MTX_MVP, 0),
        BIND(1, RVP_BIND_MATRIX, RVP_MTX_MVP, 1),
        BIND(2, RVP_BIND_MATRIX, RVP_MTX_MVP, 2),
        BIND(3, RVP_BIND_MATRIX, RVP_MTX_MVP, 3),
        BIND(4, RVP_BIND_CONST, 0, 0)
    };
    struct SimRvpState gl;
    float m[16];
    ULONG n, d, len, size, r, c, sw;

    for (sw = 0; sw < 2; sw++)
    {
        stream_swap = sw;
        n = OneTriangle();
        RenderRef(n, sw ? "rvp-ff" : "rvp-ff-noswap");
        for (r = 0; r < 4; r++)
            for (c = 0; c < 4; c++)
                m[c * 4 + r] = mvp_rows[r][c];          /* GL's column-major */
        memset(&gl, 0, sizeof(gl));
        gl.mtx[RVP_MTX_MVP] = m;
        npg = 0;
        I2(R2PVS_OP_DOT, DST(POS, 0, WX), C(0), V(R2PVS_IN_POS));
        I2(R2PVS_OP_DOT, DST(POS, 0, WY), C(1), V(R2PVS_IN_POS));
        I2(R2PVS_OP_DOT, DST(POS, 0, WZ), C(2), V(R2PVS_IN_POS));
        I2(R2PVS_OP_DOT, DST(POS, 0, WW), C(3), V(R2PVS_IN_POS));
        I2(R2PVS_OP_MUL, DST(COLOR, 0, WALL), V(R2PVS_IN_COLOR0), C(4));
        Mov(DST(TEXC, 0, WALL), V(R2PVS_IN_TEX0));
        size = MakeBlob(5, 3, bind, 5, one, 1, RVP_OUT_POS | RVP_OUT_COLOR0 | RVP_OUT_TEX0,
                        "!!ARBvp1.0\n# mvp, colour, texcoord 0\nEND\n");
        d = NextTclDraw(stream, n, 0, &len);
        memset(vram + COLOR_GPU / 4, 0, W_ * H_ * 2);
        memset(vram + DEPTH_GPU / 4, 0, W_ * H_ * 2);
        Sim_Init(&sim, vram, 0, VRAM_SIZE, stream_swap, 1);
        Sim_Run(&sim, stream, d);
        CHECK_INT(Sim_LoadRvp(&sim, blob, size, &gl), 0);
        Sim_Run(&sim, stream + d, n - d);
        Sim_WritePPM(&sim, sw ? "build/host/pvs-rvp-prog.ppm" : "build/host/pvs-rvp-prog-noswap.ppm",
                     COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, W_, H_);
        CHECK_INT(sim.unsupported, 0);
        CHECK_INT(sim.pvs_errors, 0);
        CHECK_INT(sim.pvs_vertices, 3);
        CHECK_INT(Diff(), 0);
    }
    stream_swap = 1;
}

int main(void)
{
    vram = (ULONG *) calloc(1, VRAM_SIZE);
    memset(&core, 0, sizeof(core));
    test_selectors();
    test_dot();
    test_arith();
    test_minmax();
    test_frc_dst();
    test_lit_pow();
    test_exp_log();
    test_rcp_rsq();
    test_arl();
    test_banks();
    test_cntl();
    test_faults();
    test_outputs();
    test_rvp_loader();
    test_frames();
    test_colour_programs();
    test_unbind();
    test_inputs();
    test_rvp_frame();
    Core_Free(&core);
    free(vram);
    return tk_done("test_pvs");
}
