/*
 * test_texfinal.c -- what changes with every draw of a textured pass, sent
 * alone (src/core/texfinal.c, 2026-12-28): a texture environment colour, the
 * rows of a texture matrix.
 *
 *   worlds     the same random calls to two contexts, each with a model of
 *              the card that runs its stream. The second forgets everything
 *              before each draw and sends it whole. At every draw packet of
 *              the first every register and every dword of the TCL's memory
 *              the second one sent must be what the second's card has, and
 *              the constants its combiners read the colours GL was given
 *   lightpass  what GLQuake's light pass sends for a draw, dword for dword
 *   stages     Doom 64's walls, and every way a combiner stage gets its number:
 *              with a unit above 0 on a colour's stage follows it before the
 *              draw (the R200's hang, texfinal.c), with unit 0 alone it does
 *              not. At every draw of both worlds as well
 *   colours    the bytes of a colour against Core_Unit255's arithmetic
 *
 *   kinds      in both: which units divide by q, from the card's matrices
 *              (texproj.c)
 *   planes     in both: a place and a vertex's own coordinates through the
 *              card's texgen registers and matrices, against glTexGen as GL
 *              has it (gltexgen.h); the memory R's and Q's planes take
 *
 * The first context's stream goes through the packet checker as well. The
 * calls: environment colours, modes and combiner state, texture matrices and
 * their stack, texgen modes and planes for S, T, R and Q, units on and off,
 * binds of textures of every base format and of a cube map, point sprites, a
 * fragment shader and its constants, vertex programs, lights, fog, clears,
 * presents, the library's own rectangles (VProg_Aside), and in the first
 * context alone the card's state lost, between the draws and in the middle of
 * one.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "testkit.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "sprite.h"
#include "r200reg.h"
#include "r2pm4.h"
#include "r2check.h"
#include "fshader.h"
#include "gltexgen.h"
#include "r2pvs.h"
#include "vp_transform.h"
#include "vpr_93.h"
#include "vpr_94.h"
#include "vp_largerows.h"
#include "vp_long.h"

#define W_          320
#define H_          240
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define SCREEN_GPU  0x00300000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00200000UL
#define VRAM_SIZE   0x00800000UL
#define STREAM_DW   131072UL
#define PROGS       5
#define TEXTURES    8

/* what the light pass's parts add to a draw, in dwords */
#define WANT_COLOUR 2                   /* PP_TFACTOR_0 */
#define WANT_STAGE  5                   /* and its combiner stage, with a unit above 0 on */
#define WANT_MATRIX 13                  /* the rows for s and t */
#define WANT_PLANE  20                  /* the same, and the vertex format again */
#define WANT_QROW   9                   /* a matrix whose q row alone is new */
#define WANT_TEXGEN 6                   /* the units the TCL has a matrix for */
#define WANT_KIND   2                   /* PP_TXFORMAT_X: who divides */
#define WANT_FORMAT 7                   /* the vertex format */
#define WANT_OUT    2                   /* four coordinates out of the TCL */

/* --- The card ----------------------------------------------------------------------------- */

#define ST_VEC      8192UL              /* behind the registers: the TCL's vector memory */
#define ST_SCAL     (ST_VEC + 2048UL)
#define ST_N        (ST_SCAL + 512UL)
#define SNAPS       64

struct State
{
    ULONG val[ST_N];
    UBYTE known[ST_N];                  /* written since the state was last lost */
};

struct World
{
    struct Core core;
    struct R2Cs cs;
    struct CoreVProg *prog[PROGS];
    struct CoreFShader fs[2];
    struct State st;
    ULONG vec_at, scal_at;
    ULONG seen;                         /* the stream up to here ran */
    ULONG late;                         /* bit u: PP_TFACTOR_u came, its stage not yet */
    ULONG came;                         /* bit u: it came since the last draw */
    struct GlTexGen gen[CORE_UNITS];    /* GL's state, kept by Texgen */
    ULONG stream[STREAM_DW];
    ULONG *vram;
};

static struct World *wo[2];
static struct World *w;
static struct State *snap;              /* the second context's state at a step's draw packets, */
static ULONG snap_call[SNAPS], snaps;   /* and which of the step's calls each was in */
static ULONG call, snap_at;
static ULONG whole;                     /* 1: w is the context that forgets */
static ULONG lossy;                     /* the first loses the card's state now and then */
static ULONG single;                    /* 1: there is no second context to compare with */
static ULONG draws, flushes, lost, oracle_tf, oracle_tm, errors_shown;
static ULONG made[4];                   /* a generated R or Q, by S 1 and T 2 beside it */
static ULONG narrow;                    /* draws that the narrow validate has */
static ULONG staged[2];                 /* draws behind a new colour with a unit above 0 on: GL 1.1's */
                                        /* combiner, tex13.c's */
static ULONG divided[2], sprites;       /* units with a q row in one, two coordinates; replaced */
static ULONG step_no, run_no;
#define PLAIN       ((run_no & 3) == 1) /* a run in the narrow context: units 0 and 1, no GL_COMBINE */
static struct R2ChkCfg chk;
static struct R2ChkState chk_st;

static ULONG rnd, rnd_card;
static ULONG Next(ULONG *r, ULONG n) { *r = (*r * 1103515245UL + 12345UL) & 0xffffffffUL; return (*r >> 16) % n; }
static ULONG Rand(ULONG n) { return Next(&rnd, n); }

static ULONG refuse;                    /* 1: no memory */
static LONG held[2];                    /* the library's blocks and their bytes */

static APTR HostAlloc(APTR env, ULONG size)
{
    (void) env;
    if (refuse)
        return NULL;
    held[0]++;
    held[1] += (LONG) size;
    return calloc(1, size);
}

static void HostFree(APTR env, APTR mem, ULONG size)
{
    (void) env;
    held[0]--;
    held[1] -= (LONG) size;
    free(mem);
}

static LONG HostIdle(APTR env) { (void) env; return 0; }

/* the PP_TFACTOR_n that the combiner stages that are on read */
static ULONG Constants(const struct State *s)
{
    ULONG k, j, sh, n, cb, sel, read;

    read = 0;
    for (k = 0; k < 8; k++)
        if ((s->val[R_PP_CNTL >> 2] >> (12 + k)) & 1)   /* TEX_BLEND_n */
            for (j = 0; j < 2; j++)                     /* TXCBLEND, TXABLEND */
            {
                cb = s->val[(R_PP_TXCBLEND_0 + 16 * k + 8 * j) >> 2];
                sel = s->val[(R_PP_TXCBLEND_0 + 16 * k + 8 * j + 4) >> 2];
                for (sh = 0; sh < 15; sh += 5)
                {
                    n = (cb >> sh) & 31;
                    if (n == 8 || n == 9)               /* TFACTOR_COLOR, _ALPHA */
                        read |= 1UL << (sel & 7);
                    else if (n == 26 || n == 27)        /* TFACTOR1_COLOR, _ALPHA */
                        read |= 1UL << ((sel >> 4) & 7);
                }
            }
    return read;
}

/* what says nothing about a draw: ports, waits, flushes. A clear has the TCL
 * off; with a vertex program on count its code and parameters, not the
 * fixed function's lights and texgen (vprog.c HoldFixed) */
static int Port(const struct State *s, ULONG i)
{
    ULONG n, first, last, vap;

    vap = s->val[R_SE_VAP_CNTL >> 2];
    if (!(vap & R_VAP_TCL_ENABLE) || (vap & R2PVS_VAP_PROG_VTX_SHADER_ENABLE))
    {
        if (i >= ST_SCAL || ((i << 2) >= R_SE_TCL_LIGHT_MODEL_CTL_0 && (i << 2) <= R_SE_TC_TEX_CYL_WRAP_CTL))
            return 1;
        if (i >= ST_VEC && !(vap & R_VAP_TCL_ENABLE))
            return 1;
        if (i >= ST_VEC)
        {
            i = (i - ST_VEC) / 4;
            n = (i & 0x7f) + ((i & 0x100) ? ((i & 0x80) ? 64 : 96) : 0);    /* the second bank */
            if (i & 0x80)
            {
                first = s->val[R2PVS_VAP_PVS_CNTL_1 >> 2] & 0x3ff;
                last = (s->val[R2PVS_VAP_PVS_CNTL_1 >> 2] >> R2PVS_CNTL_1_PROGRAM_END_SHIFT) & 0x3ff;
            }
            else
            {
                last = (s->val[R2PVS_VAP_PVS_CNTL_2 >> 2] >> R2PVS_CNTL_2_PARAM_COUNT_SHIFT) - 1;
                first = last + 1 - w->core.vp->prog->nparams;
            }
            return n < first || n > last;
        }
    }
    if (i >= ST_VEC)
        return 0;
    if (((i << 2) == R2PVS_VAP_PVS_CNTL_1 || (i << 2) == R2PVS_VAP_PVS_CNTL_2) && !(vap & R2PVS_VAP_PROG_VTX_SHADER_ENABLE))
        return 1;
    if ((i << 2) >= R_PP_TXCBLEND_0 && (i << 2) < R_PP_TXCBLEND_0 + 6 * 16)     /* a stage that is off */
        return !((s->val[R_PP_CNTL >> 2] >> (12 + (i - (R_PP_TXCBLEND_0 >> 2)) / 4)) & 1);
    if ((i << 2) == R_SE_TCL_POINT_SPRITE_CNTL && !(vap & R_VAP_TCL_ENABLE))
        return 1;                                   /* no points in a clear or a present */
    if ((i << 2) == R_PP_FOG_COLOR && !(s->val[R_PP_CNTL >> 2] & 0x00400000UL))     /* FOG_ENABLE */
        return 1;
    /* RE_CNTL's bits per coordinate set, in a clear without any; and with a
     * shader the output format, which vprog.c FsFormat does not send again
     * when the state is lost in the middle of a glBegin (it was so before) */
    if ((i << 2) == R_RE_CNTL && (s->val[R_PP_CNTL >> 2] & (0x3fUL * R_TEX_0_ENABLE)) == 0)
        return 1;
    if (((i << 2) == R_RE_CNTL || (i << 2) == R_SE_TCL_OUTPUT_VTX_FMT_1) && w->core.vp != NULL && w->core.vp->fs_active)
        return 1;
    /* a unit no pass of a shader has on: its coordinate kind waits for the
     * shader's end (texproj.c Kind, vprog.c FsOff) */
    if (w->core.vp != NULL && w->core.vp->fs_active && (i << 2) >= R_PP_TXFILTER_0
        && (i << 2) < R_PP_TXFILTER_0 + 6 * R_PP_TXUNIT_STRIDE
        && ((i << 2) - R_PP_TXFILTER_0) % R_PP_TXUNIT_STRIDE == R_PP_TXFORMAT_X_0 - R_PP_TXFILTER_0)
    {
        n = ((i << 2) - R_PP_TXFILTER_0) / R_PP_TXUNIT_STRIDE;
        return !(((s->val[R_PP_CNTL >> 2] / R_TEX_0_ENABLE | s->val[R200_PP_CNTL_X >> 2] / R200_PPX_TEX_0_ENABLE) >> n) & 1);
    }
    /* the constants: under a shader its own, all it sent (vprog.c FsSend); a
     * clear (no TCL) has it off */
    if ((i << 2) >= R_PP_TFACTOR_0 && (i << 2) < R_PP_TFACTOR_0 + 8 * 4)
        return !(w->core.vp != NULL && w->core.vp->fs_active && (vap & R_VAP_TCL_ENABLE))
               && !((Constants(s) >> (i - (R_PP_TFACTOR_0 >> 2))) & 1);
    switch (i << 2)
    {
        case R_SE_TCL_VECTOR_INDX_REG:
        case R_SE_TCL_VECTOR_DATA_REG:
        case R_SE_TCL_SCALAR_INDX_REG:
        case R_SE_TCL_SCALAR_DATA_REG:
        case R_SE_TCL_STATE_FLUSH:
        case R_WAIT_UNTIL:
            return 1;
    }
    return 0;
}

static float F(ULONG bits)
{
    float f;

    memcpy(&f, &bits, 4);
    return f;
}

static ULONG Bits(float f)
{
    ULONG b = 0;

    memcpy(&b, &f, 4);
    return b;
}

static void Fail(const char *what, ULONG i, ULONG got, ULONG want)
{
    tk_run++;
    tk_fail++;
    if (errors_shown++ < 12)
        printf("FAIL run %lu step %lu: %s %s 0x%lx: 0x%08lx, want 0x%08lx\n", (unsigned long) run_no,
               (unsigned long) step_no, what, i < ST_VEC ? "register" : i < ST_SCAL ? "vector dword" : "scalar",
               (unsigned long) (i < ST_VEC ? i << 2 : i < ST_SCAL ? i - ST_VEC : i - ST_SCAL),
               (unsigned long) got, (unsigned long) want);
}

/* the first difference, ST_N: none; 0 and -0 in the TCL's memory are none */
static ULONG Differ(const struct State *a, const struct State *b)
{
    ULONG i;

    for (i = 0; i < ST_N; i++)
        if (b->known[i] && (!a->known[i] || a->val[i] != b->val[i])
            && !(a->known[i] && i >= ST_VEC && ((a->val[i] | b->val[i]) & 0x7fffffffUL) == 0) && !Port(b, i))
            return i;
    return ST_N;
}

/* The constants the combiners read are GL's colours; the matrices the TCL
 * applies are GL's: the texture matrix, on a linear texgen the matrix times
 * the planes. The fixed function's alone */
static void Oracle(void)
{
    const struct State *s;
    struct Core *c;
    ULONG pp, u, i, r, q, bit, input;
    unsigned long done;
    const float *m;
    double obj[4], eye[4], tc[4], in[4], hw[4], want, got, size;

    s = &w->st;
    c = &w->core;
    if (c->vp == NULL || !c->vp->fs_active)
    {
        pp = Constants(s);
        for (u = 0; u < 6; u++)
        {
            i = (R_PP_TFACTOR_0 >> 2) + u;
            if (!((pp >> u) & 1))
                continue;
            oracle_tf++;
            if (!s->known[i] || s->val[i] != c->tf_color[u])
                Fail("a combiner's constant", i, s->val[i], c->tf_color[u]);
        }
    }
    if (c->vp != NULL && c->vp->active)
        return;
    if (!(s->val[R_SE_VAP_CNTL >> 2] & R_VAP_TCL_ENABLE))
        return;                                     /* a clear, a present */
    pp = s->val[R_SE_TCL_TEX_PROC_CTL_0 >> 2];
    for (i = 0; i < 4; i++)
    {
        obj[i] = (i == 3) ? 1.0 : (double) (1 + draws % 7 + 3 * i) / 5.0 - 1.0;
        tc[i] = (i == 3) ? 1.0 : (i == 2) ? 0.0 : (double) (1 + draws % 5 + 4 * i) / 4.0 - 1.0;
    }
    m = c->mv[c->mv_top].m;
    for (r = 0; r < 4; r++)
        eye[r] = m[r] * obj[0] + m[4 + r] * obj[1] + m[8 + r] * obj[2] + m[12 + r] * obj[3];
    for (u = 0; u < CORE_UNITS; u++)
    {
        /* a unit's coordinates from a place and a vertex's own: GL's here */
        m = c->texm[u][c->tex_top[u]].m;
        bit = (pp >> (8 + u)) & 1;
        if (!GlTexGen_Coord(&w->gen[u], obj, eye, tc, in, &done))
        {
            if (!bit)
                continue;
            i = (ULONG) GlTexGen_Mode(&w->gen[u]);
            if (i == GL_OBJECT_LINEAR || i == GL_EYE_LINEAR)
                continue;                           /* S or T cannot be done */
            /* a sphere map or its like: the texture matrix as it is */
            for (r = 0; r < 4; r++)
                for (q = 0; q < 4; q++)
                {
                    i = ST_VEC + (R_VS_MATRIX_3_TEX0 + 4 * u + r) * 4 + q;
                    if (!s->known[i] || !(fabs((double) F(s->val[i]) - m[4 * q + r]) <= 0.0))
                        Fail("a texture matrix", i, s->val[i], Bits(m[4 * q + r]));
                }
            oracle_tm++;
            continue;
        }
        /* ... and the card's: each component of its input the vertex's or the
         * place's (TEX_PROC_CTL_2, _1), through the matrix or not */
        input = (s->val[R_SE_TCL_TEX_PROC_CTL_1 >> 2] >> (4 * u)) & 15;
        for (i = 0; i < 4; i++)
        {
            hw[i] = tc[i];
            if (((pp >> u) & 1) && !((s->val[R_SE_TCL_TEX_PROC_CTL_2 >> 2] >> (4 * u + i)) & 1))
                hw[i] = (input == 8) ? obj[i] : (input == 9) ? eye[i] : 1e9;
        }
        oracle_tm++;
        made[done & 3] += (done >> 2) != 0;
        for (r = 0; r < 4; r++)
        {
            want = got = size = 0.0;
            for (q = 0; q < 4; q++)
            {
                i = ST_VEC + (R_VS_MATRIX_3_TEX0 + 4 * u + r) * 4 + q;
                want += m[4 * q + r] * in[q];
                got += (bit ? F(s->val[i]) : (r == q)) * hw[q];
                size += fabs(m[4 * q + r] * in[q]) + fabs((bit ? F(s->val[i]) : (r == q)) * hw[q]);
                if (bit && !s->known[i])
                    got = 1e9;
            }
            if (!(fabs(got - want) <= 1e-4 * (1.0 + size)))
                Fail("a texture coordinate, unit and s t r q", 16 * u + r, Bits((float) got), Bits((float) want));
        }
    }
}

/* Who divides (texproj.c): the card's matrix of a unit with a 2D texture has
 * a q row other than 0 0 0 1: the TCL's output has four coordinates and the
 * kind is PROJ; every other 2D one two and NONPROJ, a cube map three, its kind
 * and STQn_D3D. Not under a vertex program, whose
 * coordinates come as they did, nor where a point sprite's are the
 * rasteriser's. A fragment shader's kinds are its own */
static void Kinds(void)
{
    const struct State *s;
    struct Core *c;
    ULONG u, i, k, kind, comps, q, want, pp;
    BOOL shader;

    s = &w->st;
    c = &w->core;
    if (!(s->val[R_SE_VAP_CNTL >> 2] & R_VAP_TCL_ENABLE))
        return;                                     /* a clear, a present */
    shader = c->vp != NULL && c->vp->fs_active;
    pp = s->val[R_PP_CNTL >> 2];
    if (shader && !s->known[R_SE_TCL_OUTPUT_VTX_FMT_1 >> 2])
        return;                                     /* (see Port) */
    for (u = 0; u < CORE_UNITS; u++)
    {
        k = (s->val[R_SE_VTX_FMT_1 >> 2] >> (3 * u)) & 7;
        if (k == 0 || (!shader && !((pp >> (4 + u)) & 1)))
            continue;
        kind = s->val[(R_PP_TXFORMAT_X_0 + u * R_PP_TXUNIT_STRIDE) >> 2] & R_TEXCOORD_MASK;
        comps = (s->val[R_SE_TCL_OUTPUT_VTX_FMT_1 >> 2] >> (3 * u)) & 7;
        if (c->cube_on & (1UL << u))
        {
            want = R_TEXCOORD_CUBIC_ENV;
            if (!shader && (kind != want || comps != 3 || k != 3
                            || !(s->val[R_RE_CNTL >> 2] & (R_VTX_STQ0_D3D << (2 * u)))))
                Fail("a unit's three coordinates", u, kind | comps, want | 3);
            continue;
        }
        q = 0;
        i = ST_VEC + (R_VS_MATRIX_3_TEX0 + 4 * u + 3) * 4;
        if (!(c->vp != NULL && c->vp->active) && ((s->val[R_SE_TCL_TEX_PROC_CTL_0 >> 2] >> (8 + u)) & 1)
            && (F(s->val[i]) != 0.0f || F(s->val[i + 1]) != 0.0f || F(s->val[i + 2]) != 0.0f || F(s->val[i + 3]) != 1.0f))
            q = 1;
        if (shader)
        {
            if (q && comps != 4)
                Fail("a shader's q", u, comps, 4);
            divided[1] += q;
            continue;
        }
        want = q ? R200_TEXCOORD_PROJ : R200_TEXCOORD_NONPROJ;
        if (!(s->val[R_RE_CNTL >> 2] & R_PERSPECTIVE_ENABLE)
            && ((s->val[R_SE_TCL_POINT_SPRITE_CNTL >> 2] >> (R_PS_GEN_TEX_0_SHIFT + u)) & 1))
        {
            want = R200_TEXCOORD_NONPROJ;
            sprites += q;
        }
        if (kind != want || comps != (q ? 4 : 2) || (s->val[R_RE_CNTL >> 2] & (R_VTX_STQ0_D3D << (2 * u))))
            Fail("who divides", u, kind | comps, want | (q ? 4 : 2));
        divided[0] += q;
    }
}

/* The R200's hang (texfinal.c): with a unit above 0 on, a colour that was
 * sent has its stage's four registers behind it before the draw */
static void Stages(void)
{
    const struct State *s;
    struct Core *c;
    ULONG on;

    s = &w->st;
    c = &w->core;
    if (!(s->val[R_SE_VAP_CNTL >> 2] & R_VAP_TCL_ENABLE))
        return;                                     /* a clear, a present */
    on = (s->val[R_PP_CNTL >> 2] / R_TEX_0_ENABLE) & 0x3f;
    if ((on & ~1UL) && !(c->vp != NULL && c->vp->fs_active))
    {
        if (w->late & on)
            Fail("a colour without its stage behind it, units", R_PP_TFACTOR_0 >> 2, w->late & on, 0);
        if (w->came & on)
            staged[(on & ~3UL) || (c->comb_x & on)]++;
    }
    w->late = w->came = 0;
}

static void AtDraw(void)
{
    ULONG i, k;

    Stages();
    if (single)
        return;
    if (whole)
    {
        if (snaps < SNAPS)
        {
            snap[snaps] = w->st;
            snap_call[snaps++] = call;
        }
        else
            Fail("draws in one call", 0, snaps, SNAPS);
        return;
    }
    draws++;
    narrow += (w->core.tex_x | w->core.comb_x | w->core.wide_on) == 0;
    tk_run++;
    /* a call's draws in their order; one the buffer's end cut in two is the
     * same state twice */
    while (snap_at < snaps && snap_call[snap_at] < call)
        snap_at++;
    for (k = snap_at; k < snaps && snap_call[k] == call; k++)
        if (Differ(&w->st, &snap[k]) == ST_N)
        {
            snap_at = k;
            break;
        }
    if (k == snaps || snap_call[k] != call)
    {
        if (snap_at >= snaps || snap_call[snap_at] != call)
            Fail("a draw the other context has not", 0, 0, 0);
        else
        {
            i = Differ(&w->st, &snap[snap_at]);
            Fail(w->st.known[i] ? "stale" : "never sent since the state was lost", i, w->st.val[i], snap[snap_at].val[i]);
        }
    }
    Oracle();
    Kinds();
}

/* the stream since the last time through the card */
static void Run(void)
{
    ULONG n, i, h, cnt, k, reg, v, op;
    struct State *s;
    struct R2ChkError err;

    s = &w->st;
    n = (ULONG) (w->cs.ptr - w->stream);
    if (!whole && n > w->seen)
    {
        k = (ULONG) R2Chk_Run(&chk, &chk_st, w->stream + w->seen, n - w->seen, w->cs.swap, 0, &err);
        if (k != R2CE_OK)
            printf("  checker: %s at %lu\n", R2Chk_ErrorName((LONG) k), (unsigned long) err.at);
        CHECK_INT(k, R2CE_OK);
    }
    for (i = w->seen; i < n; )
    {
        h = R2Cs_Swap32(w->stream[i]);
        if (R2_PKT_TYPE(h) == 2)
        {
            i++;
            continue;
        }
        cnt = R2_PKT_COUNT(h) + 1;
        if (R2_PKT_TYPE(h) == 0)
            for (k = 0; k < cnt; k++)
            {
                reg = R2_PKT0_ONE_REG_WR(h) ? R2_PKT0_REG(h) : R2_PKT0_REG(h) + 4 * k;
                v = R2Cs_Swap32(w->stream[i + 1 + k]);
                if (reg == R_SE_TCL_VECTOR_INDX_REG)
                    w->vec_at = (v & 0xffff) * 4;
                else if (reg == R_SE_TCL_VECTOR_DATA_REG)
                {
                    if (w->vec_at < 2048)
                    {
                        s->val[ST_VEC + w->vec_at] = v;
                        s->known[ST_VEC + w->vec_at] = 1;
                        /* the second bank (r200sim.c FF_COPY) */
                        if (w->vec_at < 0x60 * 4 || (w->vec_at >= 0x80 * 4 && w->vec_at < 0xc0 * 4))
                        {
                            s->val[ST_VEC + w->vec_at + 0x400] = v;
                            s->known[ST_VEC + w->vec_at + 0x400] = 1;
                        }
                    }
                    w->vec_at++;
                }
                else if (reg == R_SE_TCL_SCALAR_INDX_REG)
                    w->scal_at = v & 0xffff;
                else if (reg == R_SE_TCL_SCALAR_DATA_REG)
                {
                    if (w->scal_at < 512)
                    {
                        s->val[ST_SCAL + w->scal_at] = v;
                        s->known[ST_SCAL + w->scal_at] = 1;
                    }
                    w->scal_at++;
                }
                s->val[reg >> 2] = v;
                s->known[reg >> 2] = 1;
                if (reg >= R_PP_TFACTOR_0 && reg < R_PP_TFACTOR_0 + 4 * CORE_UNITS)
                {
                    w->late |= 1UL << ((reg - R_PP_TFACTOR_0) / 4);
                    w->came |= 1UL << ((reg - R_PP_TFACTOR_0) / 4);
                }
                /* the last of a stage's four, sent as one packet: the unit
                 * whose colour it reads */
                if (cnt == 4 && k == 3 && reg >= R_PP_TXCBLEND_0 && reg < R_PP_TXCBLEND_0 + R_PP_TXBLEND_STRIDE * CORE_UNITS)
                    w->late &= ~(1UL << (v & 7));
            }
        else if (R2_PKT_TYPE(h) == 3)
        {
            op = R2_PKT3_OPCODE(h);
            if (op == R2_OP_3D_DRAW_IMMD_2 || op == R2_OP_3D_DRAW_VBUF_2 || op == R2_OP_3D_DRAW_INDX_2)
                AtDraw();
        }
        i += 1 + cnt;
    }
    w->seen = n;
}

/* the card's state is gone (another program, a rebase) */
static void Lose(void)
{
    ULONG i;

    for (i = 0; i < ST_N; i++)
    {
        w->st.val[i] = 0xdead0000UL | i;
        w->st.known[i] = 0;
    }
    w->late = w->came = 0;
    Core_Forget(&w->core);
}

/* cs.need (lib/card.c): the buffer goes, and now and then the card's state */
static LONG Need(struct R2Cs *s, ULONG n)
{
    if (n > (ULONG) (s->end - w->stream))
        return R2_ETOOBIG;
    Run();
    s->ptr = w->stream;
    s->immd = NULL;
    w->seen = 0;
    flushes++;
    if (!whole && lossy && Next(&rnd_card, 6) == 0)
    {
        Lose();
        lost++;
    }
    return R2_OK;
}

static LONG Peek(APTR ctx, ULONG gpu, ULONG *val)
{
    (void) ctx;
    if (gpu + 4 > VRAM_SIZE)
        return -1;
    *val = wo[0]->vram[gpu / 4];
    return 0;
}

/* --- The two contexts ----------------------------------------------------------------------- */

static void Program(ULONG n, const unsigned char *blob, ULONG size)
{
    const char *why = NULL;

    w->prog[n] = VProgL_NewProg(&w->core);
    CHECK(w->prog[n] != NULL);
    CHECK_INT(VProgL_Load(&w->core, w->prog[n], blob, size, &why), 0);
}

/* shader 0 reads a global constant and a local one, 1 none */
static void Shader(ULONG n)
{
    static const float con[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
    struct CoreFSArg a[2];
    struct CoreFShader *f;

    f = &w->fs[n];
    FShader_Init(f);
    CHECK_INT(FShader_Begin(f), 0);
    CHECK_INT(FShader_SampleMap(f, R2AFS_GL_REG_0_ATI, GL_TEXTURE0_ARB, R2AFS_GL_SWIZZLE_STR_ATI), 0);
    memset(a, 0, sizeof(a));
    a[0].index = R2AFS_GL_REG_0_ATI;
    if (n == 0)
    {
        CHECK_INT(FShader_SetConstant(f, R2AFS_GL_CON_0_ATI + 1, con), 0);
        a[1].index = R2AFS_GL_CON_0_ATI;
        CHECK_INT(FShader_ColorOp(f, R2AFS_GL_MUL_ATI, R2AFS_GL_REG_0_ATI, GL_NONE, 0, 2, a), 0);
        a[1].index = R2AFS_GL_CON_0_ATI + 1;
        CHECK_INT(FShader_ColorOp(f, R2AFS_GL_MUL_ATI, R2AFS_GL_REG_0_ATI, GL_NONE, 0, 2, a), 0);
    }
    else
        CHECK_INT(FShader_ColorOp(f, R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, GL_NONE, 0, 1, a), 0);
    CHECK_INT(FShader_End(f), 0);
}

static void Fresh(ULONG n, ULONG dwords)
{
    static const ULONG fmt[TEXTURES - 1] = { GL_RGBA, GL_RGB, GL_LUMINANCE, GL_ALPHA, GL_INTENSITY,
                                             GL_LUMINANCE_ALPHA, GL_RGBA };
    static UBYTE px[8 * 8 * 4];
    struct CoreTarget t;
    struct CoreEnv e;
    ULONG i, *vram;

    if (wo[n] == NULL)
    {
        wo[n] = (struct World *) calloc(1, sizeof(struct World));
        wo[n]->vram = (ULONG *) calloc(1, VRAM_SIZE);
    }
    w = wo[n];
    whole = n;
    if (w->core.cs != NULL)
    {
        for (i = 0; i < PROGS; i++)
            VProgL_FreeProg(&w->core, w->prog[i]);
        VProg_Free(&w->core);
        Core31_Free(&w->core);
        Core_Free(&w->core);
    }
    vram = w->vram;
    memset(w, 0, sizeof(*w));
    memset(vram, 0, VRAM_SIZE);
    for (i = 0; i < CORE_UNITS; i++)
        GlTexGen_Init(&w->gen[i]);
    w->vram = vram;
    R2Cs_InitBuffer(&w->cs, w->stream, dwords, 1);
    w->cs.need = Need;
    memset(&t, 0, sizeof(t));
    t.width = W_;
    t.height = H_;
    t.color_gpu = COLOR_GPU;
    t.color_pitch = W_;
    t.color_format = R_COLOR_FORMAT_RGB565;
    t.depth_gpu = DEPTH_GPU;
    t.depth_pitch = W_;
    memset(&e, 0, sizeof(e));
    e.alloc = HostAlloc;
    e.free = HostFree;
    e.wait_idle = HostIdle;
    CHECK_INT(Core_Init(&w->core, &w->cs, &e, &t, TEX_GPU, vram + TEX_GPU / 4, TEX_SIZE), GL_NO_ERROR);
    Core_Viewport(&w->core, 0, 0, W_, H_);
    Program(0, vp_transform, sizeof(vp_transform));
    Program(1, vpr_93, sizeof(vpr_93));
    Program(2, vpr_94, sizeof(vpr_94));
    Program(3, vp_largerows, sizeof(vp_largerows));
    /* 64 instructions: they lie on all of the fixed function's vectors, the
     * shorter ones end in front of the texture matrices (vpfinal.c) */
    Program(4, vp_long, sizeof(vp_long));
    Shader(0);
    Shader(1);
    for (i = 0; i < sizeof(px); i++)
        px[i] = (UBYTE) (i * 7);
    for (i = 1; i < TEXTURES; i++)
    {
        Core_BindTexture(&w->core, GL_TEXTURE_2D, i);
        Core_TexImage2D(&w->core, GL_TEXTURE_2D, 0, (LONG) fmt[i - 1], 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        Core_TexParameteri(&w->core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    }
    /* a cube map sends the context through the wide validate for good (tex_x):
     * in every second run there is none (Step has it off then) */
    if (run_no & 1)
        return;
    Core_BindTexture(&w->core, GL_TEXTURE_CUBE_MAP, TEXTURES);
    for (i = 0; i < 6; i++)
        Core_TexImage2D(&w->core, GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, 0, GL_RGBA, 8, 8, 0, GL_RGBA,
                        GL_UNSIGNED_BYTE, px);
    Core_TexParameteri(&w->core, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    CHECK_INT(Core_GetError(&w->core), GL_NO_ERROR);
}

/* --- Draws ------------------------------------------------------------------------------------ */

/* in front of a call that draws */
static void Before(void)
{
    call++;
    if (whole)
        Lose();
}

/* ... and behind it: the card has it, with GL's state as the draw had it */
static void After(void)
{
    Sprite_Post(&w->core);
    Core31_Post(&w->core);
    Run();
}

static ULONG Prep(ULONG mode)
{
    if (Sprite_Active(&w->core) || Core31_Active(&w->core))
    {
        Sprite_Sync(&w->core);
        (void) Core31_Prep(&w->core);
        Sprite_Points(&w->core, mode);
    }
    return VProg_Enabled(&w->core) ? VProg_Prepare(&w->core) : 0;
}

static void Draw(ULONG mode, ULONG n)
{
    ULONG i, was;

    Before();
    /* a vertex program prepares itself twice for a point sprite, and the
     * state lost between the two takes RE_CNTL's PERSPECTIVE_ENABLE back
     * (sprite.c; it was so before): not here */
    was = lossy;
    lossy = (mode == GL_POINTS) ? 0 : was;
    i = Prep(mode);
    lossy = was;
    if (i)
        return;
    Core_Begin(&w->core, mode);
    for (i = 0; i < n; i++)
        Core_Vertex3f(&w->core, (i & 1) ? 0.5f : -0.5f, (i & 2) ? 0.5f : -0.5f, 0.0f);
    Core_End(&w->core);
    After();
}

static const float pos[12] = { -1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0 };
static const float st[8] = { 0, 0, 1, 0, 1, 1, 0, 1 };
static const UWORD idx[6] = { 0, 1, 2, 0, 2, 3 };

static void Elements(ULONG lock, ULONG times)
{
    ULONG i;

    Core_VertexPointer(&w->core, 3, GL_FLOAT, 0, pos);
    Core_EnableClientState(&w->core, GL_VERTEX_ARRAY, 1);
    Core_TexCoordPointer(&w->core, 2, GL_FLOAT, 0, st);
    Core_EnableClientState(&w->core, GL_TEXTURE_COORD_ARRAY, 1);
    if (lock)
        Core_LockArrays(&w->core, 0, 4);
    for (i = 0; i < times; i++)
    {
        Before();
        if (Prep(GL_TRIANGLES))
            break;
        Core_DrawElements(&w->core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
        After();
    }
    if (lock)
        Core_UnlockArrays(&w->core);
    Core_EnableClientState(&w->core, GL_VERTEX_ARRAY, 0);
    Core_EnableClientState(&w->core, GL_TEXTURE_COORD_ARRAY, 0);
}

static void Present(void)
{
    struct CoreScreen scr;

    memset(&scr, 0, sizeof(scr));
    scr.gpu = SCREEN_GPU;
    scr.pitch = W_;
    scr.format = R_COLOR_FORMAT_RGB565;
    scr.width = W_;
    scr.height = H_;
    Before();
    VProg_Quiet(&w->core, 1);
    Core_Present(&w->core, &scr, 0, 0);
    VProg_Quiet(&w->core, 0);
    Run();
}

/* --- State -------------------------------------------------------------------------------------- */

static void EnvColour(void)
{
    static const float v[5][4] = { { 1, 1, 1, 1 }, { 0, 0, 0, 0 }, { 0.25f, 0.5f, 0.75f, 1 },
                                   { 2.0f, -1.0f, 0.1f, 0.9f }, { 0.5f, 0.5f, 0.5f, 0.5f } };
    float x[4];
    ULONG i;

    if (Rand(3))
        Core_TexEnvfv(&w->core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, v[Rand(5)]);
    else
    {
        for (i = 0; i < 4; i++)
            x[i] = (float) Rand(1000) / 999.0f;
        Core_TexEnvfv(&w->core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, x);
    }
}

static void Env(ULONG pname, ULONG v) { Core_TexEnvi(&w->core, GL_TEXTURE_ENV, pname, (LONG) v); }

static void EnvMode(void)
{
    static const ULONG mode[8] = { GL_MODULATE, GL_REPLACE, GL_DECAL, GL_BLEND, GL_BLEND, GL_ADD, GL_COMBINE,
                                   GL_COMBINE };
    static const ULONG op[8] = { GL_REPLACE, GL_MODULATE, GL_ADD, GL_ADD_SIGNED, GL_INTERPOLATE,
                                 GL_SUBTRACT, GL_DOT3_RGB, GL_DOT3_RGBA };
    static const ULONG src[7] = { GL_TEXTURE, GL_CONSTANT, GL_CONSTANT, GL_PRIMARY_COLOR,
                                  GL_PREVIOUS, GL_TEXTURE0_ARB, GL_TEXTURE1_ARB };
    static const ULONG opr[4] = { GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA };
    ULONG k;

    k = Rand(3);
    switch (Rand(7))
    {
        case 0:
        case 1:
            Env(GL_TEXTURE_ENV_MODE, mode[Rand(PLAIN ? 6 : 8)]);
            break;
        case 2: Env(GL_COMBINE_RGB, op[Rand(8)]); break;
        case 3: Env(GL_COMBINE_ALPHA, op[Rand(6)]); break;
        case 4: Env((Rand(2) ? GL_SOURCE0_RGB : GL_SOURCE0_ALPHA) + k, src[Rand(7)]); break;
        case 5:
            if (Rand(2))
                Env(GL_OPERAND0_RGB + k, opr[Rand(4)]);
            else
                Env(GL_OPERAND0_ALPHA + k, opr[2 + Rand(2)]);
            break;
        default: Env(Rand(2) ? GL_RGB_SCALE : GL_ALPHA_SCALE, 1UL << Rand(3)); break;
    }
}

static void Matrix(void)
{
    static const float some[8] = { 0.0f, -0.0f, 1.0f, 1.0f, 0.5f, -2.0f, 3.25f, 1.0e-3f };
    float m[16];
    ULONG i, k;

    Core_MatrixMode(&w->core, Rand(12) ? GL_TEXTURE : GL_MODELVIEW);
    switch (Rand(10))
    {
        case 0: Core_LoadIdentity(&w->core); break;
        case 1: Core_Translatef(&w->core, some[Rand(8)], some[Rand(8)], some[Rand(8)]); break;
        case 2: Core_Scalef(&w->core, some[2 + Rand(6)], some[2 + Rand(6)], some[2 + Rand(6)]); break;
        case 3: Core_PushMatrix(&w->core); break;
        case 4: Core_PopMatrix(&w->core); break;
        case 5: Core_Rotatef(&w->core, (float) (30 * Rand(12)), 0, 0, 1); break;
        default:
            /* the identity with a few elements changed, or as GLQuake's: two rows */
            for (i = 0; i < 16; i++)
                m[i] = (i % 5 == 0) ? 1.0f : 0.0f;
            for (k = Rand(4); k > 0; k--)
                m[Rand(16)] = some[Rand(8)];
            if (Rand(2))
                for (i = 0; i < 4; i++)
                {
                    m[4 * i] = some[Rand(8)];
                    m[4 * i + 1] = some[Rand(8)];
                }
            if (Rand(4) == 0)
                Core_MultMatrixf(&w->core, m);
            else
                Core_LoadMatrixf(&w->core, m);
            break;
    }
    Core_MatrixMode(&w->core, GL_MODELVIEW);
}

/* glEnable(GL_TEXTURE_GEN_S ..) and glTexGen for coordinate k (0 S .. 3 Q) of
 * the active unit, to the library and to the model */
static const ULONG coord[4] = { GL_S, GL_T, GL_R, GL_Q };

static void GenOn(ULONG k, ULONG on)
{
    static const ULONG cap[4] = { GL_TEXTURE_GEN_S, GL_TEXTURE_GEN_T, GL_TEXTURE_GEN_R, GL_TEXTURE_GEN_Q };
    struct GlTexGen *g;

    g = &w->gen[w->core.active_unit];
    Core_TexGenEnable(&w->core, cap[k], on);
    g->on = (g->on & ~(1UL << k)) | (on << k);
}

static void GenMode(ULONG k, ULONG mode)
{
    Core_TexGeni(&w->core, coord[k], GL_TEXTURE_GEN_MODE, mode);
    if (k != 3 || mode != GL_SPHERE_MAP)            /* (an error) */
        w->gen[w->core.active_unit].mode[k] = mode;
}

/* an eye plane under a modelview of its own, one that floats invert to the
 * last bit: a term that comes out as 0 in the model is 0 in the library */
static void GenPlane(ULONG k, ULONG eye, const float *v)
{
    static const float view[4][16] = {
        { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 },
        { 0, 2, 0, 0, -2, 0, 0, 0, 0, 0, 2, 0, 0.5f, 0.25f, -0.125f, 1 },
        { 0.5f, 0, 0, 0, 0, 0, 1, 0, 0, -1, 0, 0, 3, 0, 1, 1 },
        { 1, 0, 0, 0, 0, 4, 0, 0, 0.5f, 0, 1, 0, 0, -2, 0, 1 } };
    struct GlTexGen *g;
    struct Core *c;
    float was[16];
    double p[4], mv[16];
    ULONG i, n;

    c = &w->core;
    g = &w->gen[c->active_unit];
    for (i = 0; i < 4; i++)
        p[i] = v[i];
    if (!eye)
    {
        Core_TexGenfv(c, coord[k], GL_OBJECT_PLANE, v, 4);
        memcpy(g->plane[0][k], p, sizeof(p));
        return;
    }
    n = Rand(4);
    for (i = 0; i < 16; i++)
        mv[i] = view[n][i];
    memcpy(was, c->mv[c->mv_top].m, sizeof(was));
    Core_MatrixMode(c, GL_MODELVIEW);
    Core_LoadMatrixf(c, view[n]);
    Core_TexGenfv(c, coord[k], GL_EYE_PLANE, v, 4);
    Core_LoadMatrixf(c, was);
    GlTexGen_EyePlane(g, (int) k, p, mv);
}

static void Texgen(void)
{
    static const ULONG mode[7] = { GL_OBJECT_LINEAR, GL_OBJECT_LINEAR, GL_EYE_LINEAR, GL_OBJECT_LINEAR, GL_SPHERE_MAP,
                                   GL_REFLECTION_MAP, GL_NORMAL_MAP };
    static const float some[6] = { 0.0f, 0.0f, 1.0f, 0.5f, -1.0f, 2.0f };
    float v[4];
    ULONG i, k, m, n;

    switch (Rand(5))
    {
        case 0:
            /* one, or the four a projection has */
            k = Rand(10);
            k = (k < 4) ? k & 1 : (k < 8) ? k - 4 : 4;
            m = Rand(2);
            for (i = 0; i < 4; i++)
                if (i == k || k == 4)
                    GenOn(i, m);
            break;
        case 1:
            k = Rand(12);
            m = mode[Rand(7)];
            n = (k < 5) ? 3 : (k < 8) ? 15 : 1UL << (k - 8);        /* S and T, all, one */
            for (i = 0; i < 4; i++)
                if ((n >> i) & 1)
                    GenMode(i, m);
            break;
        default:
            k = Rand(4);
            for (i = 0; i < 4; i++)
                v[i] = (k >= 2 && i < 2 && Rand(2)) ? 0.0f : some[Rand(6)];
            GenPlane(k, Rand(3) == 0, v);
            break;
    }
}

static void LightPass(void);

static void Step(void)
{
    static const ULONG funcs[4] = { GL_LESS, GL_LEQUAL, GL_GREATER, GL_ALWAYS };
    static const UWORD split[4] = { 3, 30, 300, 3000 };
    float v[4];
    ULONG n, u, was, q;
    struct Core *c;

    c = &w->core;
    n = Rand(104);
    if (n < 16) EnvColour();
    else if (n < 28) EnvMode();
    else if (n < 40) Matrix();
    else if (n < 47) Texgen();
    else if (n < 54)
    {
        /* mostly units 0 and 1: the narrow context */
        u = Rand(12);
        Core_ActiveTexture(c, GL_TEXTURE0_ARB + ((u < 6 && !PLAIN) ? u : u & 1));
    }
    else if (n < 59)
    {
        if (Rand(5) == 0 && !(run_no & 1))
            Core_Enable(c, GL_TEXTURE_CUBE_MAP, Rand(3) == 0);
        else if (c->active_unit < 2)
            Core_Enable(c, GL_TEXTURE_2D, Rand(3) != 0);
        else
            Core_Enable(c, GL_TEXTURE_2D, Rand(3) == 0);
    }
    else if (n < 63)
    {
        if (Rand(10) == 0 && !(run_no & 1))
            Core_BindTexture(c, GL_TEXTURE_CUBE_MAP, TEXTURES);
        else
            Core_BindTexture(c, GL_TEXTURE_2D, Rand(TEXTURES));     /* 0: none */
    }
    else if (n < 66)
    {
        if (Rand(3))
            VProg_FsEnable(c, Rand(3) == 0);
        else
        {
            for (u = 0; u < 4; u++)
                v[u] = (float) Rand(4) / 3.0f;
            CHECK(VProg_State(c) != NULL);
            (void) FShader_SetGlobalConstant(&c->vp->fs_global[0][0], R2AFS_GL_CON_0_ATI + Rand(3), v);
            VProg_FsChanged(c);
        }
        if (Rand(4) == 0)
            VProg_FsBind(c, Rand(6) ? &w->fs[Rand(2)] : NULL);
    }
    else if (n < 68)
    {
        if (Rand(3) == 0)
            VProg_Bind(c, w->prog[Rand(PROGS)]);
        VProg_Enable(c, Rand(3) == 0);
    }
    else if (n < 69) Core_Enable(c, Rand(2) ? GL_LIGHTING : GL_FOG, Rand(3) == 0);
    else if (n < 70)
    {
        Core_AlphaFunc(c, funcs[Rand(4)], 0.5f);
        Core_Enable(c, Rand(2) ? GL_ALPHA_TEST : GL_BLEND, Rand(2));
    }
    else if (n < 72)
    {
        Before();
        VProg_Quiet(c, 1);
        Core_Clear(c, GL_COLOR_BUFFER_BIT | (Rand(2) ? GL_DEPTH_BUFFER_BIT : 0));
        VProg_Quiet(c, 0);
        Run();
    }
    else if (n < 73) Present();
    else if (n < 74)
    {
        /* unit 0's Q goes with the program and the shader (its S and T are
         * rgl31.c's to switch off) */
        q = w->gen[0].on & 8;
        w->gen[0].on &= ~8UL;
        u = (c->vp != NULL) ? c->vp->enabled + 2 * c->vp->fs_enabled : 0;
        was = VProg_Aside(c);
        Draw(GL_QUADS, 4);
        VProg_AsideEnd(c, was);
        w->gen[0].on |= q;
        CHECK_INT((c->vp != NULL) ? c->vp->enabled + 2 * c->vp->fs_enabled : 0, u);
    }
    else if (n < 75)
    {
        if (!whole && lossy && Next(&rnd_card, 3) == 0)
        {
            Lose();
            lost++;
        }
    }
    else if (n < 77 && !PLAIN) LightPass();
    else if (n < 82) Elements(Rand(2), 1 + Rand(3));
    else if (n < 84) Draw(GL_TRIANGLES, split[Rand(4)]);
    else if (n < 100) Draw(GL_TRIANGLE_STRIP, 4);
    else if (n < 102)
    {
        if (Rand(3))
            Core_TexEnvi(c, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, (LONG) Rand(2));
        else
            Core_Enable(c, GL_POINT_SPRITE_ARB, Rand(3) != 0);
    }
    else Draw(GL_POINTS, 4);
    (void) Core_GetError(c);            /* both make the same ones */
}

static void test_worlds(ULONG runs, ULONG steps)
{
    static const ULONG size[4] = { 10007, 12288, 16384, 65536 };
    ULONG saved, i;

    for (run_no = 1; run_no <= runs; run_no++)
    {
        Fresh(1, STREAM_DW);
        Fresh(0, size[run_no % 4]);
        R2Chk_Reset(&chk_st);
        lossy = (run_no % 3 != 0);
        rnd = run_no * 7919;
        rnd_card = run_no;
        for (step_no = 0; step_no < steps; step_no++)
        {
            saved = rnd;
            w = wo[1];
            whole = 1;
            snaps = call = 0;
            Step();
            Run();                      /* a program or shader switched off writes too */
            w->cs.ptr = w->stream;
            w->seen = 0;
            i = rnd;
            rnd = saved;
            w = wo[0];
            whole = 0;
            snap_at = call = 0;
            Step();
            Run();
            CHECK_INT(rnd, i);
        }
        CHECK_INT(wo[0]->cs.error, R2_OK);
        CHECK_INT(wo[1]->cs.error, R2_OK);
    }
    CHECK(draws > runs * steps / 6);
    CHECK(flushes > runs && lost > runs);
    CHECK(oracle_tf > draws / 40 && oracle_tm > draws / 40);
    CHECK(narrow > draws / 10 && made[0] > draws / 100 && made[1] + made[2] > draws / 100 && made[3] > draws / 100);
    CHECK(divided[0] > draws / 40 && divided[1] > draws / 200 && sprites > draws / 2000);
    CHECK(staged[0] > draws / 100 && staged[1] > draws / 100);
    printf("  %lu draws the same, %lu flushes, %lu times the state lost, %lu constants, %lu matrices\n",
           (unsigned long) draws, (unsigned long) flushes, (unsigned long) lost, (unsigned long) oracle_tf,
           (unsigned long) oracle_tm);
    printf("  R or Q generated: %lu beside the vertex's s and t, %lu beside one of them, %lu beside S and T\n",
           (unsigned long) made[0], (unsigned long) (made[1] + made[2]), (unsigned long) made[3]);
    printf("  %lu units with a q row, %lu under a shader, %lu as point sprites; %lu draws in the narrow context\n",
           (unsigned long) divided[0], (unsigned long) divided[1], (unsigned long) sprites, (unsigned long) narrow);
    printf("  new colours with a unit above 0 on: %lu draws with GL 1.1's combiner, %lu with GL_COMBINE or units 2..\n",
           (unsigned long) staged[0], (unsigned long) staged[1]);
}

/* --- GLQuake's light pass (gl_dlightpass 1) ------------------------------------------------------- */

static void PassColour(ULONG i)
{
    float v[4];

    v[0] = (float) (i % 97) / 96.0f;
    v[1] = (float) (i % 89) / 88.0f;
    v[2] = (float) (i % 83) / 82.0f;
    v[3] = 1.0f;
    Core_TexEnvfv(&w->core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, v);
}

/* S and T from the light's place and size: the rows 0 and 1 */
static void PassState(void)
{
    struct Core *c;

    c = &w->core;
    Core_ActiveTexture(c, GL_TEXTURE1_ARB);
    Core_Enable(c, GL_TEXTURE_2D, 1);
    Core_BindTexture(c, GL_TEXTURE_2D, 1);
    Env(GL_TEXTURE_ENV_MODE, GL_MODULATE);
    GenMode(0, GL_OBJECT_LINEAR);
    GenMode(1, GL_OBJECT_LINEAR);
    GenOn(0, 1);
    GenOn(1, 1);
    Core_ActiveTexture(c, GL_TEXTURE0_ARB);
    Core_Enable(c, GL_TEXTURE_2D, 1);
    Core_BindTexture(c, GL_TEXTURE_2D, 5);
    Env(GL_TEXTURE_ENV_MODE, GL_COMBINE);
    Env(GL_COMBINE_RGB, GL_MODULATE);
    Env(GL_SOURCE0_RGB, GL_TEXTURE);
    Env(GL_OPERAND0_RGB, GL_SRC_COLOR);
    Env(GL_SOURCE1_RGB, GL_CONSTANT);
    Env(GL_OPERAND1_RGB, GL_SRC_COLOR);
    Env(GL_RGB_SCALE, 4);
    Env(GL_COMBINE_ALPHA, GL_REPLACE);
    Env(GL_SOURCE0_ALPHA, GL_TEXTURE);
}

static void PassMatrix(ULONG i)
{
    float m[16];
    ULONG k;

    for (k = 0; k < 16; k++)
        m[k] = (k % 5 == 0) ? 1.0f : 0.0f;
    m[0] = 0.01f + 0.001f * (float) (i % 13);
    m[4] = 0.002f * (float) (i % 7);
    m[8] = 0.003f * (float) (i % 5);
    m[12] = 0.5f + (float) i;
    m[1] = 0.004f * (float) (i % 3);
    m[5] = 0.02f;
    m[9] = 0.001f * (float) (i % 11);
    m[13] = 0.25f + (float) i;
    Core_MatrixMode(&w->core, GL_TEXTURE);
    Core_LoadMatrixf(&w->core, m);
    Core_MatrixMode(&w->core, GL_MODELVIEW);
}

static void PassPlane(ULONG i)
{
    float v[4];

    Core_ActiveTexture(&w->core, GL_TEXTURE1_ARB);
    v[0] = 0.25f; v[1] = 0.0f; v[2] = 0.5f; v[3] = (float) i;
    GenPlane(0, 0, v);
    v[0] = 0.0f; v[1] = 0.75f; v[2] = 0.0f; v[3] = (float) (i + 1);
    GenPlane(1, 0, v);
    Core_ActiveTexture(&w->core, GL_TEXTURE0_ARB);
}

static void LightPass(void)
{
    ULONG i, n, at;

    PassState();
    n = 1 + Rand(5);
    at = Rand(1000);
    for (i = 0; i < n; i++)
    {
        if (Rand(3) == 0)
            PassPlane(at + i);
        PassMatrix(at + i);
        PassColour(at + i);
        Elements(1, 1);
    }
}

/* What a draw sends: dwords of state in front of the draw's own packets, and
 * the packets by name */
static ULONG Dump(const char *what, ULONG from, int show)
{
    ULONG i, n, h, cnt, k, reg, total;

    n = (ULONG) (w->cs.ptr - w->stream);
    total = 0;
    if (show)
        printf("  %-24s", what);
    for (i = from; i < n; i += 1 + cnt)
    {
        h = R2Cs_Swap32(w->stream[i]);
        if (R2_PKT_TYPE(h) == 2)
        {
            cnt = 0;
            continue;
        }
        cnt = R2_PKT_COUNT(h) + 1;
        if (R2_PKT_TYPE(h) != 0)
            continue;
        total += 1 + cnt;
        reg = R2_PKT0_REG(h);
        if (!show)
            continue;
        k = R2Cs_Swap32(w->stream[i + 1]);
        if (reg == R_SE_TCL_VECTOR_INDX_REG)
            printf(" vec@%02lx", (unsigned long) (k & 0xffff));
        else
            printf(" %s:%lu", R2Chk_RegName(reg) ? R2Chk_RegName(reg) : "?", (unsigned long) (1 + cnt));
    }
    if (show)
        printf("  = %lu dwords\n", (unsigned long) total);
    return total;
}

static void PassDraw(void)
{
    if (VProg_Enabled(&w->core) && VProg_Prepare(&w->core))
        return;
    Core_DrawElements(&w->core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
}

static ULONG passing(ULONG colour, ULONG matrix, ULONG plane, ULONG shader, const char *what)
{
    ULONG i, at, n, first;

    Fresh(0, STREAM_DW);
    lossy = 0;
    PassState();
    PassColour(1);
    PassMatrix(1);
    PassPlane(1);
    Core_VertexPointer(&w->core, 3, GL_FLOAT, 0, pos);
    Core_EnableClientState(&w->core, GL_VERTEX_ARRAY, 1);
    Core_TexCoordPointer(&w->core, 2, GL_FLOAT, 0, st);
    Core_EnableClientState(&w->core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_LockArrays(&w->core, 0, 4);
    if (shader)
    {
        VProg_FsBind(&w->core, &w->fs[0]);
        VProg_FsEnable(&w->core, 1);
    }
    for (i = 0; i < 4; i++)
        PassDraw();
    /* unit 1's colour, which nobody reads: once, not with each of unit 0's */
    Core_ActiveTexture(&w->core, GL_TEXTURE1_ARB);
    PassColour(50);
    Core_ActiveTexture(&w->core, GL_TEXTURE0_ARB);
    PassDraw();
    first = 0;
    for (i = 0; i < 20; i++)
    {
        if (plane)
            PassPlane(i + 2);
        if (matrix)
            PassMatrix(i + 2);
        if (colour)
            PassColour(i + 2);
        at = (ULONG) (w->cs.ptr - w->stream);
        PassDraw();
        n = Dump(what, at, i == 0);
        if (i == 0)
            first = n;
        CHECK_INT(n, first);
    }
    Core_UnlockArrays(&w->core);
    CHECK_INT(Core_GetError(&w->core), GL_NO_ERROR);
    return first;
}

static void test_lightpass(void)
{
    ULONG none, colour, matrix, plane, both;

    none = passing(0, 0, 0, 0, "nothing new");
    colour = passing(1, 0, 0, 0, "a new colour");
    matrix = passing(0, 1, 0, 0, "a new matrix");
    plane = passing(0, 0, 1, 0, "new planes");
    both = passing(1, 1, 0, 0, "colour and matrix");
    CHECK_INT(colour - none, WANT_COLOUR + WANT_STAGE);     /* (units 0 and 1 are on) */
    CHECK_INT(matrix - none, WANT_MATRIX);
    CHECK_INT(plane - none, WANT_PLANE);
    CHECK_INT(both - none, WANT_COLOUR + WANT_STAGE + WANT_MATRIX);
    /* a fragment shader runs: the registers are its constants */
    none = passing(0, 0, 0, 1, "shader, nothing new");
    CHECK_INT(passing(1, 0, 0, 1, "shader, a new colour"), none);
}

/* A q row costs when it comes and when it goes; the draws between send what
 * any send. how: 1 it comes and goes, 2 another one a draw, 3 the same by Q's
 * plane */
static ULONG projecting(ULONG how, const char *what, const char *back)
{
    static const float m[2][16] = { { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 },
                                    { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0.6f } };
    float v[16];
    ULONG i, at, n[3];

    Fresh(0, STREAM_DW);
    lossy = 0;
    Core_Enable(&w->core, GL_TEXTURE_2D, 1);
    Core_BindTexture(&w->core, GL_TEXTURE_2D, 1);
    Core_VertexPointer(&w->core, 3, GL_FLOAT, 0, pos);
    Core_EnableClientState(&w->core, GL_VERTEX_ARRAY, 1);
    Core_TexCoordPointer(&w->core, 2, GL_FLOAT, 0, st);
    Core_EnableClientState(&w->core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_LockArrays(&w->core, 0, 4);
    Core_MatrixMode(&w->core, GL_TEXTURE);
    for (i = 0; how == 3 && i < 4; i += 1 + (i == 1))       /* S, T and Q */
    {
        GenMode(i, GL_OBJECT_LINEAR);
        GenOn(i, 1);
    }
    n[1] = n[2] = 0;
    for (i = 0; i < 20; i++)
    {
        memcpy(v, m[(how == 1) ? i & 1 : (how == 2)], sizeof(v));
        if (how == 2)
            v[3] = (float) (i + 1) / 64.0f;
        if (how == 1 || how == 2 || i == 0)
            Core_LoadMatrixf(&w->core, v);
        v[0] = v[1] = 0.0f;
        v[2] = (float) (i + 1) / 64.0f;
        if (how == 3)
            GenPlane(3, 0, v);
        at = (ULONG) (w->cs.ptr - w->stream);
        PassDraw();
        n[0] = Dump((i & 1) ? what : back, at, i == 3 || (how == 1 && i == 4));
        if (i >= 5)
            CHECK_INT(n[0], n[1 + (i & 1)]);
        n[1 + (i & 1)] = n[0];
    }
    Core_UnlockArrays(&w->core);
    CHECK_INT(Core_GetError(&w->core), GL_NO_ERROR);
    return (n[1] << 16) | n[2];
}

static void test_project(void)
{
    ULONG none, n;

    none = projecting(0, "nothing new", "") & 0xffff;
    n = projecting(2, "a new q row", "a new q row");
    CHECK_INT((n & 0xffff) - none, WANT_QROW);
    n = projecting(1, "a q row comes", "a q row goes");
    CHECK_INT((n & 0xffff) - none, WANT_TEXGEN + WANT_KIND + WANT_FORMAT + WANT_OUT);
    CHECK_INT((n >> 16) - none, WANT_TEXGEN + WANT_KIND + WANT_FORMAT);
}

/* What a projection by planes costs: Q's new, and one that asks for w alone.
 * R's and Q's planes are kept from the first one set: no memory until then,
 * one block a context, given back with it. Without the memory the call is
 * GL_OUT_OF_MEMORY and changes nothing */
static void test_planes(void)
{
    static const float q[4] = { 0.0f, 0.0f, 0.25f, 1.0f };
    static const float x[4] = { 1.0f, 0.0f, 0.25f, 1.0f };
    LONG was[2];
    ULONG none, n;

    none = projecting(0, "nothing new", "") & 0xffff;
    n = projecting(3, "a new plane for Q", "a new plane for Q");
    CHECK_INT((n & 0xffff) - none, WANT_QROW + WANT_FORMAT + WANT_OUT);     /* (any plane: the format) */

    Fresh(0, STREAM_DW);
    memcpy(was, held, sizeof(was));
    Core_TexGeni(&w->core, GL_S, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
    Core_TexGenfv(&w->core, GL_T, GL_OBJECT_PLANE, q, 4);
    Core_TexGeni(&w->core, GL_R, GL_TEXTURE_GEN_MODE, GL_REFLECTION_MAP);
    Core_TexGeni(&w->core, GL_Q, GL_TEXTURE_GEN_MODE, GL_EYE_LINEAR);
    Core_TexGenEnable(&w->core, GL_TEXTURE_GEN_Q, 1);
    CHECK_INT(held[0], was[0]);
    refuse = 1;
    Core_TexGenfv(&w->core, GL_Q, GL_OBJECT_PLANE, q, 4);
    CHECK_INT(Core_GetError(&w->core), GL_OUT_OF_MEMORY);
    Core_TexGeni(&w->core, GL_Q, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
    CHECK_INT(Core_GetError(&w->core), GL_OUT_OF_MEMORY);
    refuse = 0;
    CHECK(w->core.tg_more == NULL);
    Core_TexGeni(&w->core, GL_Q, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP);
    CHECK_INT(Core_GetError(&w->core), GL_INVALID_ENUM);
    Core_TexGenfv(&w->core, GL_Q, GL_OBJECT_PLANE, q, 1);
    CHECK_INT(Core_GetError(&w->core), GL_INVALID_ENUM);
    Core_TexGenfv(&w->core, GL_Q, GL_TEXTURE_2D, q, 4);
    CHECK_INT(Core_GetError(&w->core), GL_INVALID_ENUM);
    CHECK_INT(held[0], was[0]);
    /* a Q alone that the TCL cannot make: not a register for it */
    Core_Enable(&w->core, GL_TEXTURE_2D, 1);
    Core_BindTexture(&w->core, GL_TEXTURE_2D, 1);
    Core_VertexPointer(&w->core, 3, GL_FLOAT, 0, pos);
    Core_EnableClientState(&w->core, GL_VERTEX_ARRAY, 1);
    Core_TexCoordPointer(&w->core, 2, GL_FLOAT, 0, st);
    Core_EnableClientState(&w->core, GL_TEXTURE_COORD_ARRAY, 1);
    GenOn(3, 0);
    PassDraw();
    none = w->core.hw_tg[0];
    GenPlane(3, 0, x);
    GenMode(3, GL_OBJECT_LINEAR);
    GenOn(3, 1);
    PassDraw();
    CHECK_HEX(w->core.hw_tg[0], none);
    CHECK_HEX(w->core.hw_tg[2], 0);
    CHECK_HEX(w->core.q_rows, 0);
    GenPlane(3, 0, q);
    PassDraw();
    CHECK_HEX(w->core.hw_tg[2], 0x101);
    CHECK_HEX(w->core.q_rows, 1);
    Core_TexGenfv(&w->core, GL_R, GL_EYE_PLANE, q, 4);
    Core_ActiveTexture(&w->core, GL_TEXTURE5_ARB);
    Core_TexGenfv(&w->core, GL_Q, GL_EYE_PLANE, q, 4);
    CHECK_INT(Core_GetError(&w->core), GL_NO_ERROR);
    CHECK_INT(held[0], was[0] + 1);
    Fresh(0, STREAM_DW);                    /* the context ends, the next begins */
    CHECK_INT(held[0], was[0]);
    CHECK_INT(held[1], was[1]);
}

/* GL_BLEND's constant once: the combiner runs for each new texture and finds
 * it on the card */
static void test_blend(void)
{
    ULONG i, at, h, sent;

    Fresh(0, STREAM_DW);
    lossy = 0;
    Core_ActiveTexture(&w->core, GL_TEXTURE0_ARB);
    Core_Enable(&w->core, GL_TEXTURE_2D, 1);
    Env(GL_TEXTURE_ENV_MODE, GL_BLEND);
    PassColour(7);
    Core_VertexPointer(&w->core, 3, GL_FLOAT, 0, pos);
    Core_EnableClientState(&w->core, GL_VERTEX_ARRAY, 1);
    Core_TexCoordPointer(&w->core, 2, GL_FLOAT, 0, st);
    Core_EnableClientState(&w->core, GL_TEXTURE_COORD_ARRAY, 1);
    sent = 0;
    for (i = 0; i < 12; i++)
    {
        Core_BindTexture(&w->core, GL_TEXTURE_2D, 1 + i % 5);
        at = (ULONG) (w->cs.ptr - w->stream);
        Core_DrawElements(&w->core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
        for (; at < (ULONG) (w->cs.ptr - w->stream); at += 1 + (R2_PKT_TYPE(h) == 2 ? 0 : R2_PKT_COUNT(h) + 1))
        {
            h = R2Cs_Swap32(w->stream[at]);
            if (R2_PKT_TYPE(h) == 0 && R2_PKT0_REG(h) == R_PP_TFACTOR_0)
                sent++;
        }
    }
    CHECK_INT(sent, 1);
    CHECK_INT(Core_GetError(&w->core), GL_NO_ERROR);
}

/* --- A colour's stage ------------------------------------------------------------------------------- */

/* GL_COMBINE as Doom 64 has it: unit 0 the texture and the light level, unit 1
 * the vertex colour, unit 2 a flash, its alpha the texture's */
static void DoomEnv(ULONG u)
{
    Env(GL_TEXTURE_ENV_MODE, GL_COMBINE);
    Env(GL_COMBINE_RGB, (u == 1) ? GL_MODULATE : GL_ADD);
    Env(GL_SOURCE0_RGB, (u == 0) ? GL_TEXTURE0_ARB : GL_PREVIOUS);
    Env(GL_OPERAND0_RGB, GL_SRC_COLOR);
    Env(GL_SOURCE1_RGB, (u == 1) ? GL_PRIMARY_COLOR : GL_CONSTANT);
    Env(GL_OPERAND1_RGB, GL_SRC_COLOR);
    if (u == 2)
    {
        Env(GL_COMBINE_ALPHA, GL_MODULATE);
        Env(GL_SOURCE0_ALPHA, GL_TEXTURE0_ARB);
        Env(GL_SOURCE1_ALPHA, GL_PRIMARY_COLOR);
    }
}

/* Draws under the alpha test, unblended: nothing waits for the card between
 * them. mode: the environment of the units on (bits of units). Before each one
 * unit u gets a new colour, before every third a new texture as well. stage:
 * its combiner stage, whose registers have to be the first behind the colour
 * and the ones the card has already; 8: none may come. Answers what the last
 * draw with a new colour alone sent more than one with nothing new, in dwords */
static ULONG colouring(ULONG units, ULONG mode, ULONG u, ULONG stage, const char *what)
{
    struct State was;
    ULONG i, k, at, n, h, cnt, reg, late, tf, st_at, none, alone;

    Fresh(0, STREAM_DW);
    R2Chk_Reset(&chk_st);
    lossy = 0;
    single = 1;
    for (i = 0; i < CORE_UNITS; i++)
        if ((units >> i) & 1)
        {
            Core_ActiveTexture(&w->core, GL_TEXTURE0_ARB + i);
            Core_Enable(&w->core, GL_TEXTURE_2D, 1);
            Core_BindTexture(&w->core, GL_TEXTURE_2D, (i == u) ? 1 : 1 + i);
            if (mode == GL_COMBINE)
                DoomEnv((i == u) ? 0 : i);
            else
                Env(GL_TEXTURE_ENV_MODE, mode);
        }
        else if (i < 2)
        {
            Core_ActiveTexture(&w->core, GL_TEXTURE0_ARB + i);
            Core_Enable(&w->core, GL_TEXTURE_2D, 0);
        }
    Core_AlphaFunc(&w->core, GL_GEQUAL, 0.01f);
    Core_Enable(&w->core, GL_ALPHA_TEST, 1);
    Core_ActiveTexture(&w->core, GL_TEXTURE0_ARB + u);
    PassColour(1);
    Core_VertexPointer(&w->core, 3, GL_FLOAT, 0, pos);
    Core_EnableClientState(&w->core, GL_VERTEX_ARRAY, 1);
    Core_TexCoordPointer(&w->core, 2, GL_FLOAT, 0, st);
    Core_EnableClientState(&w->core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_LockArrays(&w->core, 0, 4);
    for (i = 0; i < 3; i++)
        PassDraw();
    at = (ULONG) (w->cs.ptr - w->stream);
    PassDraw();
    none = Dump("", at, 0);
    Run();
    alone = 0;
    for (i = 0; i < 24; i++)
    {
        if (i % 3 == 0)
            Core_BindTexture(&w->core, GL_TEXTURE_2D, (i & 1) ? 1 : 7);     /* (both GL_RGBA) */
        PassColour(i + 2);
        was = w->st;
        at = (ULONG) (w->cs.ptr - w->stream);
        PassDraw();
        n = Dump(what, at, i == 1);
        if (i % 3 != 0)
            alone = n - none;
        tf = st_at = late = 0;
        for (; at < (ULONG) (w->cs.ptr - w->stream); at += 1 + cnt)
        {
            h = R2Cs_Swap32(w->stream[at]);
            cnt = (R2_PKT_TYPE(h) == 2) ? 0 : R2_PKT_COUNT(h) + 1;
            if (R2_PKT_TYPE(h) == 3 && R2_PKT3_OPCODE(h) == R2_OP_3D_DRAW_INDX_2)
                break;
            if (R2_PKT_TYPE(h) != 0)
                continue;
            late++;
            reg = R2_PKT0_REG(h);
            CHECK(reg != R_WAIT_UNTIL);
            if (reg >= R_PP_TFACTOR_0 && reg < R_PP_TFACTOR_0 + 8 * 4)
            {
                CHECK_HEX(reg, R_PP_TFACTOR_0 + 4 * u);
                CHECK_INT(cnt, 1);
                CHECK_INT(tf, 0);
                tf = late;
            }
            if (reg >= R_PP_TXCBLEND_0 && reg < R_PP_TXCBLEND_0 + 8 * R_PP_TXBLEND_STRIDE)
            {
                CHECK_HEX(reg, R_PP_TXCBLEND_0 + R_PP_TXBLEND_STRIDE * stage);
                CHECK_INT(cnt, 4);
                for (k = 0; k < cnt; k++)
                    CHECK_HEX(R2Cs_Swap32(w->stream[at + 1 + k]), was.val[(reg >> 2) + k]);
                st_at = late;
            }
        }
        CHECK(tf != 0);
        CHECK_INT(st_at, (stage == 8) ? 0 : tf + 1);
        Run();
    }
    single = 0;
    CHECK_INT(w->core.stat_unit_waits, 0);
    Core_UnlockArrays(&w->core);
    CHECK_INT(Core_GetError(&w->core), GL_NO_ERROR);
    return alone;
}

static void test_stages(void)
{
    ULONG all;

    all = WANT_COLOUR + WANT_STAGE;
    CHECK_INT(colouring(0x07, GL_COMBINE, 0, 0, "Doom 64's walls"), all);
    CHECK_INT(colouring(0x07, GL_COMBINE, 2, 2, "its unit 2"), all);
    CHECK_INT(colouring(0x03, GL_COMBINE, 1, 1, "two units"), all);
    /* the units that are on in stages 0.. */
    CHECK_INT(colouring(0x02, GL_COMBINE, 1, 0, "unit 1 alone"), all);
    CHECK_INT(colouring(0x0a, GL_COMBINE, 3, 1, "units 1 and 3"), all);
    CHECK_INT(colouring(0x0a, GL_BLEND, 3, 1, "the same, GL_BLEND"), all);
    /* GL 1.1's combiner, the narrow validate: each its own */
    CHECK_INT(colouring(0x03, GL_BLEND, 0, 0, "GL_BLEND, unit 0"), all);
    CHECK_INT(colouring(0x03, GL_BLEND, 1, 1, "GL_BLEND, unit 1"), all);
    CHECK_INT(colouring(0x02, GL_BLEND, 1, 1, "GL_BLEND, 1 alone"), all);
    CHECK_INT(colouring(0x02, GL_MODULATE, 1, 1, "GL_MODULATE, 1 alone"), all);
    /* no other unit on: the colour alone */
    CHECK_INT(colouring(0x01, GL_COMBINE, 0, 8, "unit 0 alone"), WANT_COLOUR);
    CHECK_INT(colouring(0x01, GL_BLEND, 0, 8, "GL_BLEND, 0 alone"), WANT_COLOUR);
}

/* --- The bytes of a colour ---------------------------------------------------------------------------- */

/* Core_TexEnvfv's helper up to 0.77, Core_Floor's rounding */
static ULONG Byte01(float v)
{
    double d;
    LONG n;

    if (!(v > 0.0f))
        return 0;
    if (v >= 1.0f)
        return 255;
    v = v * 255.0f + 0.5f;
    d = (double) v;
    n = (LONG) d;
    if ((double) n > d)
        n--;
    return (ULONG) n;
}

static ULONG Colour(float r, float g, float b, float a)
{
    float v[4];

    v[0] = r; v[1] = g; v[2] = b; v[3] = a;
    Core_TexEnvfv(&w->core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, v);
    return w->core.tf_color[0];
}

static void test_colours(void)
{
    static const ULONG odd[14] = { 0, 0x80000000UL, 1, 0x80000001UL, 0x00800000UL, 0x3f7fffffUL, 0x3f800000UL,
                                   0x3f800001UL, 0x7f7fffffUL, 0x7f800000UL, 0xff800000UL, 0x7fc00000UL,
                                   0x7f800001UL, 0xffffffffUL };
    ULONG i, n, bad, b, step;
    LONG k;
    float f;

    Fresh(0, STREAM_DW);
    for (i = 0; i < 14; i++)
    {
        n = Byte01(F(odd[i]));
        CHECK_HEX(Colour(F(odd[i]), 0, 0, 0), n << 16);
        CHECK_HEX(Colour(0, F(odd[i]), 0, 0), n << 8);
        CHECK_HEX(Colour(0, 0, F(odd[i]), 0), n);
        CHECK_HEX(Colour(0, 0, 0, F(odd[i])), n << 24);
    }
    bad = 0;
    step = getenv("TEXFINAL_ALL") != NULL ? 1 : 9973;       /* 1: every float from 0 to 1 */
    for (b = 0; b <= 0x3f800000UL; b += step)
        bad += Colour(F(b), 0, 0, 0) != (Byte01(F(b)) << 16);
    for (i = 0; i < 256; i++)                               /* where the byte changes */
        for (k = -2000; k <= 2000; k++)
        {
            f = F(Bits(((float) i + 0.5f) / 255.0f) + (ULONG) k);
            bad += Colour(0, 0, f, 0) != Byte01(f);
        }
    CHECK_INT(bad, 0);
    CHECK_HEX(Colour(0.25f, 0.5f, 0.75f, 1.0f), 0xff4080bfUL);
}

int main(int argc, char **argv)
{
    ULONG runs;

    runs = argc > 1 ? (ULONG) atol(argv[1]) : 60;
    snap = (struct State *) malloc(SNAPS * sizeof(struct State));
    if (snap == NULL)
        return 1;
    memset(&chk, 0, sizeof(chk));
    chk.range[0].gpu = COLOR_GPU; chk.range[0].size = W_ * H_ * 2; chk.range[0].kinds = R2K_COLOR | R2K_TEXTURE;
    chk.range[1].gpu = DEPTH_GPU; chk.range[1].size = W_ * H_ * 2; chk.range[1].kinds = R2K_DEPTH;
    chk.range[2].gpu = TEX_GPU; chk.range[2].size = TEX_SIZE;
    chk.range[2].kinds = R2K_TEXTURE | R2K_VERTEX | R2K_INDEX;
    chk.range[3].gpu = SCREEN_GPU; chk.range[3].size = W_ * H_ * 2; chk.range[3].kinds = R2K_COLOR;
    chk.nranges = 4;
    chk.fence_reg = R_SCRATCH_REG2;
    chk.peek = Peek;
    Fresh(1, STREAM_DW);
    Fresh(0, STREAM_DW);
    if (argc <= 2)
    {
        test_colours();
        test_lightpass();
        test_project();
        test_planes();
        test_blend();
        test_stages();
    }
    test_worlds(runs, 4000);
    return tk_done("test_texfinal");
}
