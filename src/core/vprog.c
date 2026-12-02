/*
 * vprog.c -- R200 vertex programs (dx81shaders, 2026-12-03;
 * docs/concept-shaders-2026-11.md). A program compiled on the host
 * (tools/vpcompile.py: an RVP blob, src/r200/r2pvs.h) runs in the TCL's
 * programmable vertex stream (PVS) in place of the fixed-function
 * transform and lighting.
 *
 * WHERE IT LIVES ON THE CARD: instructions 64..127 (vector memory
 * 0x180..) and parameters 96..191 (0x100..), the second banks -- which the
 * fixed-function path never writes (lights 0x028-0x05f, matrices
 * 0x080-0x0a3, materials 0x0b0-0x0b7, fog 0x05d). So nothing the core
 * already emits can overwrite a bound program. VProg_Load moves the
 * program's parameter indices up by 96; VAP_PVS_CNTL_1 starts it at 64.
 * v1: at most 64 instructions and 96 parameters. RadeonGLVProgBank0=1
 * (VProg_Bank0) puts it where Mesa does (instructions 0.., parameters
 * 0..) and sends it again before every draw -- the comparison for the
 * first card probe.
 *
 * WHAT THE CORE'S OWN EMISSION CHANGES, AND HOW IT IS PUT BACK:
 *   SE_VAP_CNTL -- every clear and present writes it without the program
 *     bit (D_VAP), D_INIT too. VProg_Prepare, called before each draw
 *     while a program runs (the library's draw hooks, lib/rgltable.c's VP
 *     group), sends it again after Core_Validate. A rebase in the middle
 *     of a primitive sets D_ALL, which reaches Hw_Rare (light.c): it ends
 *     with VProg_Rare.
 *   SE_TCL_OUTPUT_VTX_COMP_SEL -- Core_Extras ends with VProg_Extras: the
 *     program's outputs instead of the fixed function's. The output
 *     vertex FORMAT stays as the core sets it from the pixel side (a
 *     rasteriser input missing from it locks the chip, Mesa r200_tcl.c).
 *   the vertex fetch -- a program that reads the normal sets vnorm
 *     (VProg_Extras): the emitters carry it, as with lighting on.
 *
 * A context that never binds a program never gets c->vp: nothing here
 * runs for it except one NULL test in Core_Extras and Hw_Rare, both out
 * of GLQuake's way. Linked last (Makefile CORE_LAST).
 */

#include <exec/types.h>
#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "r2emit.h"
#include "r2pvs.h"

ULONG VProg_Bank0 = 0;              /* RadeonGLVProgBank0=1: Mesa's placement */

#define BANK_INST   64              /* where v1 programs start (bank 1) */
#define BANK_PARAM  96

/* --- helpers -------------------------------------------------------------- */

static ULONG FBits(float f)
{
    union { float f; ULONG u; } x;

    x.f = f;
    return x.u;
}

static float BitsF(ULONG u)
{
    union { float f; ULONG u; } x;

    x.u = u;
    return x.f;
}

/* The inverse of a column-major 4 x 4 matrix (cofactors); a singular one
 * gives the identity */
static void Inverse4(float *out, const float *m)
{
    float inv[16];
    float det;
    ULONG i;

    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15]
           + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15]
           - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15]
           + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14]
            - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15]
           - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15]
           + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15]
           - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14]
            + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15]
           + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15]
           - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15]
            + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14]
            - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11]
           - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11]
           + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11]
            - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10]
            + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (det == 0.0f)
    {
        for (i = 0; i < 16; i++)
            out[i] = (i % 5 == 0) ? 1.0f : 0.0f;
        return;
    }
    det = 1.0f / det;
    for (i = 0; i < 16; i++)
        out[i] = inv[i] * det;
}

/* --- loading an RVP blob --------------------------------------------------- */

/* A source dword of class PARAM: its index moved up by add (bank 1) */
static ULONG MoveParam(ULONG src, ULONG add)
{
    ULONG idx;

    if ((src & R2PVS_IN_CLASS_MASK) != R2PVS_IN_CLASS_PARAM)
        return src;
    idx = (src & R2PVS_IN_INDEX_MASK) >> R2PVS_IN_INDEX_SHIFT;
    return (src & ~R2PVS_IN_INDEX_MASK) | (((idx + add) << R2PVS_IN_INDEX_SHIFT) & R2PVS_IN_INDEX_MASK);
}

LONG VProg_Load(struct CoreVProg *p, const UBYTE *b, ULONG len, const char **why)
{
    ULONG w, ninstr, nparams, pos_end, nbind, nconst, inputs, outputs, text;
    ULONG need, i, k, kind, a, row, add;
    ULONG off;

    *why = NULL;
    if (b == NULL || len < RVP_HDR_SIZE || RVP_GET32(b, 0) != RVP_MAGIC)
    {
        *why = "not an RVP blob (tools/vpcompile.py)";
        return -1;
    }
    w = RVP_GET32(b, 1);
    if (RVP_HI(w) != RVP_VERSION || RVP_LO(w) != RVP_HDR_SIZE)
    {
        *why = "RVP version not supported";
        return -1;
    }
    ninstr = RVP_HI(RVP_GET32(b, 2));
    nparams = RVP_LO(RVP_GET32(b, 2));
    pos_end = RVP_HI(RVP_GET32(b, 3));
    nbind = RVP_LO(RVP_GET32(b, 3));
    nconst = RVP_HI(RVP_GET32(b, 4));
    inputs = RVP_GET32(b, 5);
    outputs = RVP_GET32(b, 6);
    text = RVP_GET32(b, 7);
    if (ninstr == 0 || ninstr > VP_MAX_INST)
    {
        *why = "more instructions than v1 takes (64)";
        return -1;
    }
    if (nparams > VP_MAX_PARAM || nbind > VP_MAX_PARAM || nconst > VP_MAX_PARAM)
    {
        *why = "more parameters than v1 takes (96)";
        return -1;
    }
    if (pos_end >= ninstr)
    {
        *why = "position end past the program";
        return -1;
    }
    if (!(outputs & RVP_OUT_POS) || !(inputs & RVP_IN_POS))
    {
        *why = "the program must read and write the position";
        return -1;
    }
    /* v1: the inputs the core's vertices carry (r2pvs.h) */
    if (inputs & ~(RVP_IN_POS | RVP_IN_NORMAL | RVP_IN_COLOR0 | (0x3fUL * RVP_IN_TEX0)))
    {
        *why = "the program reads an input v1 does not fetch";
        return -1;
    }
    need = RVP_HDR_SIZE / 4 + ninstr * 4 + nbind * 2 + nconst * 4;
    if (len < need * 4 + text)
    {
        *why = "the blob is shorter than its header says";
        return -1;
    }
    add = VProg_Bank0 ? 0 : BANK_PARAM;
    off = RVP_HDR_SIZE / 4;
    for (i = 0; i < ninstr; i++)
    {
        p->instr[i * 4 + 0] = RVP_GET32(b, off + i * 4);
        for (k = 1; k < 4; k++)
            p->instr[i * 4 + k] = MoveParam(RVP_GET32(b, off + i * 4 + k), add);
    }
    off += ninstr * 4;
    for (i = 0; i < nbind; i++)
    {
        w = RVP_GET32(b, off + i * 2);
        kind = RVP_LO(w);
        a = RVP_HI(RVP_GET32(b, off + i * 2 + 1));
        row = RVP_LO(RVP_GET32(b, off + i * 2 + 1));
        if (RVP_HI(w) >= nparams || kind < RVP_BIND_CONST || kind > RVP_BIND_MATRIX
            || (kind == RVP_BIND_CONST && a >= nconst)
            || ((kind == RVP_BIND_LOCAL || kind == RVP_BIND_ENV) && a >= VP_MAX_PARAM)
            || (kind == RVP_BIND_MATRIX && (a > RVP_MTX_TEXTURE0 + 5 || (row & 0xf) > 3)))
        {
            *why = "a parameter binding out of range";
            return -1;
        }
        p->bind[i * 2] = w;
        p->bind[i * 2 + 1] = RVP_GET32(b, off + i * 2 + 1);
    }
    off += nbind * 2;
    for (i = 0; i < nconst; i++)
        for (k = 0; k < 4; k++)
            p->konst[i][k] = BitsF(RVP_GET32(b, off + i * 4 + k));
    p->ninstr = ninstr;
    p->nparams = nparams;
    p->pos_end = pos_end;
    p->nbind = nbind;
    p->nconst = nconst;
    p->inputs = inputs;
    p->outputs = outputs;
    p->serial++;
    if (p->serial == 0)
        p->serial = 1;
    p->loaded = 1;
    return 0;
}

/* --- the context's state ---------------------------------------------------- */

struct CoreVPState *VProg_State(struct Core *c)
{
    if (c->vp == NULL)
        c->vp = (struct CoreVPState *) c->env.alloc(c->env.env, sizeof(struct CoreVPState));
    return c->vp;                   /* zeroed (env.alloc clears) */
}

void VProg_Free(struct Core *c)
{
    if (c->vp != NULL)
        c->env.free(c->env.env, c->vp, sizeof(struct CoreVPState));
    c->vp = NULL;
}

/* active follows enabled, the bound program and whether it was loaded;
 * when it changes the vertex format, COMP_SEL and SE_VAP_CNTL follow */
static void Update(struct Core *c, struct CoreVPState *s, ULONG force)
{
    ULONG on;

    on = (s->enabled && s->prog != NULL && s->prog->loaded) ? 1UL : 0UL;
    if (on == s->active && !force)
        return;
    s->active = on;
    s->sent_vap = 0;
    Core_UpdateVnorm(c);            /* vnorm from the state, then Core_Extras: VProg_Extras */
    c->dirty |= D_VTXFMT;
    if (!on)
        c->dirty |= D_VAP;          /* SE_VAP_CNTL without the program bit (ValidateOnce) */
    if (core_state_hook != NULL)
        core_state_hook(c);         /* the task's table: the VP group (lib/rgltable.c) */
}

void VProg_Bind(struct Core *c, struct CoreVProg *p)
{
    struct CoreVPState *s;

    s = VProg_State(c);
    if (s == NULL)
        return;
    s->prog = p;
    s->p_serial = 0;                /* the parameters again */
    Update(c, s, 1);                /* another program: other inputs and outputs */
}

void VProg_Enable(struct Core *c, ULONG on)
{
    struct CoreVPState *s;

    s = VProg_State(c);
    if (s == NULL)
        return;
    s->enabled = on ? 1UL : 0UL;
    Update(c, s, 0);
}

void VProg_Env(struct Core *c, ULONG i, const float *v)
{
    struct CoreVPState *s;

    s = VProg_State(c);
    if (s == NULL || i >= VP_MAX_PARAM)
        return;
    s->env[i][0] = v[0];
    s->env[i][1] = v[1];
    s->env[i][2] = v[2];
    s->env[i][3] = v[3];
    s->env_ver++;
}

void VProg_Local(struct CoreVProg *p, ULONG i, const float *v)
{
    if (i >= VP_MAX_PARAM)
        return;
    p->local[i][0] = v[0];
    p->local[i][1] = v[1];
    p->local[i][2] = v[2];
    p->local[i][3] = v[3];
    p->local_ver++;
}

ULONG VProg_Active(struct Core *c)
{
    return (c->vp != NULL && c->vp->active) ? 1UL : 0UL;
}

/* --- sending it -------------------------------------------------------------- */

static const float *MatrixOf(struct Core *c, ULONG which)
{
    float *mvp;

    mvp = c->vp->mvp;               /* per context: two tasks may draw at once */
    if (which == RVP_MTX_MODELVIEW)
        return c->mv[c->mv_top].m;
    if (which == RVP_MTX_PROJECTION)
        return c->proj[c->proj_top].m;
    if (which == RVP_MTX_MVP)
    {
        Mat_Mul(mvp, c->proj[c->proj_top].m, c->mv[c->mv_top].m);
        return mvp;
    }
    which -= RVP_MTX_TEXTURE0;
    if (which >= CORE_UNITS)
        which = 0;
    return c->texm[which][c->tex_top[which]].m;
}

/* One row of a bound matrix (GL keeps them column-major: m[col * 4 + row]) */
static void MatrixRow(struct Core *c, ULONG which, ULONG rowflags, float *out)
{
    float inv[16];
    const float *m;
    ULONG row, k;

    m = MatrixOf(c, which);
    row = rowflags & 3;
    if (rowflags & RVP_MTXF_INVERSE)
    {
        Inverse4(inv, m);
        m = inv;
    }
    if (rowflags & RVP_MTXF_TRANSPOSE)
        for (k = 0; k < 4; k++)
            out[k] = m[row * 4 + k];        /* row r of the transpose = column r */
    else
        for (k = 0; k < 4; k++)
            out[k] = m[k * 4 + row];
}

/* The parameters' sources changed since they were sent? */
static ULONG ParamsStale(struct Core *c, struct CoreVPState *s, const struct CoreVProg *p)
{
    ULONG u;

    if (s->p_serial != p->serial || s->p_local != p->local_ver || s->p_env != s->env_ver
        || s->p_mv != c->mv[c->mv_top].ver || s->p_proj != c->proj[c->proj_top].ver)
        return 1;
    for (u = 0; u < CORE_UNITS && u < 6; u++)
        if (s->p_tex[u] != c->texm[u][c->tex_top[u]].ver)
            return 1;
    return 0;
}

static void SendParams(struct Core *c, struct CoreVPState *s, const struct CoreVProg *p)
{
    ULONG *v;
    float f[4];
    ULONG i, k, kind, a, b, w, prm;

    if (p->nparams == 0)
        return;
    v = s->pbuf;                    /* not on the caller's stack: 1.5 KB */
    for (i = 0; i < p->nparams * 4; i++)
        v[i] = 0;
    for (i = 0; i < p->nbind; i++)
    {
        w = p->bind[i * 2];
        prm = RVP_HI(w);
        kind = RVP_LO(w);
        a = RVP_HI(p->bind[i * 2 + 1]);
        b = RVP_LO(p->bind[i * 2 + 1]);
        f[0] = f[1] = f[2] = f[3] = 0.0f;
        if (kind == RVP_BIND_CONST)
            for (k = 0; k < 4; k++)
                f[k] = p->konst[a][k];
        else if (kind == RVP_BIND_LOCAL)
            for (k = 0; k < 4; k++)
                f[k] = p->local[a][k];
        else if (kind == RVP_BIND_ENV)
            for (k = 0; k < 4; k++)
                f[k] = s->env[a][k];
        else if (kind == RVP_BIND_MATRIX)
            MatrixRow(c, a, b, f);
        for (k = 0; k < 4; k++)
            v[prm * 4 + k] = FBits(f[k]);
    }
    R2E_Vectors(c->cs, VProg_Bank0 ? R2PVS_PARAM0 : R2PVS_PARAM1, p->nparams * 4, v);
    s->p_serial = p->serial;
    s->p_local = p->local_ver;
    s->p_env = s->env_ver;
    s->p_mv = c->mv[c->mv_top].ver;
    s->p_proj = c->proj[c->proj_top].ver;
    for (i = 0; i < CORE_UNITS && i < 6; i++)
        s->p_tex[i] = c->texm[i][c->tex_top[i]].ver;
    s->stat_param_uploads++;
}

static void SendCode(struct Core *c, struct CoreVPState *s, const struct CoreVProg *p)
{
    ULONG start;

    start = VProg_Bank0 ? 0 : BANK_INST;
    R2E_Vectors(c->cs, VProg_Bank0 ? R2PVS_PROG0 : R2PVS_PROG1, p->ninstr * 4, p->instr);
    R2E_Reg(c->cs, R2PVS_VAP_PVS_CNTL_1, (start << R2PVS_CNTL_1_PROGRAM_START_SHIFT)
            | ((start + p->ninstr - 1) << R2PVS_CNTL_1_PROGRAM_END_SHIFT)
            | ((start + p->pos_end) << R2PVS_CNTL_1_POS_END_SHIFT));
    R2E_Reg(c->cs, R2PVS_VAP_PVS_CNTL_2, (0UL << R2PVS_CNTL_2_PARAM_OFFSET_SHIFT)
            | (((VProg_Bank0 ? 0 : BANK_PARAM) + p->nparams) << R2PVS_CNTL_2_PARAM_COUNT_SHIFT));
    s->sent_serial = p->serial;
    s->stat_uploads++;
}

/* Everything the card lacks of the bound program, in Mesa's order (its
 * SE_VAP_CNTL state goes out before the program): the program bit, then
 * code and its controls, then parameters. The checker holds the core to it
 * (r2check.c: an instruction upload counts only while the program bit is
 * on). A flush inside (a rebase) took what went before with the old
 * frame: once more into the new one. */
static LONG Send(struct Core *c, struct CoreVPState *s)
{
    const struct CoreVProg *p;
    ULONG gen;
    ULONG round;

    p = s->prog;
    for (round = 0; round < 2; round++)
    {
        gen = c->rebase_gen;
        if (s->sent_gen != gen || VProg_Bank0)
        {
            s->sent_serial = 0;
            s->sent_vap = 0;
            s->p_serial = 0;
        }
        if (!s->sent_vap)
        {
            R2E_VapCntl(c->cs, R_VAP_TCL_ENABLE | R2PVS_VAP_PROG_VTX_SHADER_ENABLE
                        | (9UL << R_VAP_VF_MAX_VTX_NUM_SHIFT));
            s->sent_vap = 1;
        }
        if (s->sent_serial != p->serial)
            SendCode(c, s, p);
        if (ParamsStale(c, s, p))
            SendParams(c, s, p);
        if (c->rebase_gen == gen)
        {
            s->sent_gen = gen;
            break;
        }
        s->sent_gen = ~gen;         /* lost again: the next round sends all */
    }
    return c->cs->error;
}

/* Before a draw while a program runs (lib/rgltable.c's VP hooks): the
 * core's state first -- it may write SE_VAP_CNTL without the program bit --
 * then what the program needs */
LONG VProg_Prepare(struct Core *c)
{
    struct CoreVPState *s;

    s = c->vp;
    if (s == NULL || !s->active)
        return R2_OK;
    if (c->dirty & (D_VAP | D_INIT))
        s->sent_vap = 0;
    Core_Validate(c);
    return Send(c, s);
}

/* From Hw_Rare (light.c), at the end of the core's state block: after a
 * rebase (D_ALL) or D_INIT the block has just written SE_VAP_CNTL without
 * the program bit, and a frame may have gone with the program in it */
ULONG VProg_Rare(struct Core *c, ULONG d)
{
    struct CoreVPState *s;

    s = c->vp;
    if (s == NULL || !s->active)
        return d;
    if (d & (D_VAP | D_INIT))
        s->sent_vap = 0;
    if ((d & D_ALL) == D_ALL)
        s->sent_gen = ~c->rebase_gen;   /* everything again */
    Send(c, s);
    return d;
}

/* The end of Core_Extras: while a program runs, COMP_SEL names its
 * outputs, and a program that reads the normal gets it in the vertices */
void VProg_Extras(struct Core *c)
{
    const struct CoreVProg *p;
    ULONG o, sel, u;

    if (c->vp == NULL || !c->vp->active)
        return;
    p = c->vp->prog;
    o = p->outputs;
    sel = 0;
    if (o & RVP_OUT_COLOR0)
        sel |= R_OUTPUT_COLOR_0;
    if (o & RVP_OUT_COLOR1)
        sel |= R_OUTPUT_COLOR_1;
    if (o & RVP_OUT_FOGC)
        sel |= 1UL << 24;           /* R200_OUTPUT_DISCRETE_FOG */
    if (o & RVP_OUT_PSIZE)
        sel |= 1UL << 25;           /* R200_OUTPUT_PT_SIZE */
    for (u = 0; u < 6; u++)
        if (o & (RVP_OUT_TEX0 << u))
            sel |= R_OUTPUT_TEX_0 << u;
    c->x_compsel = sel;
    if ((p->inputs & RVP_IN_NORMAL) && !c->vnorm)
    {
        c->vnorm = 1;
        c->vslow = 1;
        c->x_vdw = 3;
        c->x_fmt0 = R_VTX_N0;
    }
}
