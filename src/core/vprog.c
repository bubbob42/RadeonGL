/*
 * vprog.c -- R200 vertex programs (r200shaders, 2026-12-03;
 * docs/concept-shaders-2026-11.md). A program compiled on the host
 * (tools/vpcompile.py: an RVP blob, src/r200/r2pvs.h) runs in the TCL's
 * programmable vertex stream (PVS) in place of the fixed-function
 * transform and lighting.
 *
 * WHERE IT LIVES ON THE CARD: instructions 64..127 (vector memory
 * 0x180..) and parameters 96..191 (0x100..), the second banks. VProg_Load
 * moves the program's parameter indices up by 96; VAP_PVS_CNTL_1 starts it
 * at 64. MEASURED 2026-12-05 (GLBench GLBenchToggleProg, Hamiller): the
 * instruction "banks" are ONE store -- instruction i at 0x180 + i is the
 * fixed function's vector 0x080 + i (matrices 0x080-0x0a3, materials
 * 0x0b0-0x0b7): an 8-instruction program left the fixed function's MVP
 * (0x088) alone, a 12-instruction one spoilt it. So a program and the
 * fixed function overwrite each other: every activation sends the code
 * (Update), and a disable forgets the fixed function's vectors
 * (ForgetFixedVectors). Whether the parameter bank 0x100 aliases 0x000
 * (lights from 0x028) is untested.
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
#include "fshader.h"                /* ATI_fragment_shader: FShader_Compile */

ULONG VProg_Bank0 = 0;              /* RadeonGLVProgBank0=1: Mesa's placement */

/* the core's limits are the RVP contract's (r2pvs.h; the compiler holds
 * programs to it, audit vpc-5): a negative array size if they part */
typedef char VProg_LimitsMatch[(VP_MAX_INST == RVP_V1_MAX_INST && VP_MAX_PARAM == RVP_V1_MAX_PARAM) ? 1 : -1];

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

/* How many sources an opcode reads, 0 for one v1 never emits (r200sim.c's
 * PvsOperands; ARL is refused: no relative addressing in v1) */
static ULONG Operands(ULONG op)
{
    switch (op)
    {
        case R2PVS_OP_DOT: case R2PVS_OP_MUL: case R2PVS_OP_ADD: case R2PVS_OP_DST:
        case R2PVS_OP_MAX: case R2PVS_OP_MIN: case R2PVS_OP_SGE: case R2PVS_OP_SLT:
            return 2;
        case R2PVS_OP_MAD: case R2PVS_OP_MAD_2:
            return 3;
        case R2PVS_OP_FRC: case R2PVS_OP_EXP: case R2PVS_OP_LOG: case R2PVS_OP_EXP_E:
        case R2PVS_OP_LIT: case R2PVS_OP_POW: case R2PVS_OP_RCP: case R2PVS_OP_RSQ:
        case R2PVS_OP_EX2: case R2PVS_OP_LG2:
            return 1;
    }
    return 0;
}

/* One source an operation reads: TMP 0..11, a fetched input the header
 * names, a parameter of the program's own, no relative address (bit 4),
 * every selector X..ONE (audit vcore-7, test-5, vpc-4) */
static ULONG SrcOk(ULONG src, ULONG inputs, ULONG nparams)
{
    ULONG idx, k, sel;

    if (src & 0xe0000000UL)
        return 0;
    for (k = 0; k < 4; k++)
    {
        sel = (src >> (R2PVS_IN_X_SHIFT + 3 * k)) & R2PVS_SEL_MASK;
        if (sel > R2PVS_SEL_ONE)
            return 0;
    }
    idx = (src & R2PVS_IN_INDEX_MASK) >> R2PVS_IN_INDEX_SHIFT;
    switch (src & R2PVS_IN_CLASS_MASK)
    {
        case R2PVS_IN_CLASS_TMP:
            return idx < R2PVS_MAX_TEMPS;
        case R2PVS_IN_CLASS_PARAM:
            return idx < nparams;
        case R2PVS_IN_CLASS_ATTR:
            if (idx == R2PVS_IN_POS)
                return (inputs & RVP_IN_POS) != 0;
            if (idx == R2PVS_IN_NORMAL)
                return (inputs & RVP_IN_NORMAL) != 0;
            if (idx == R2PVS_IN_COLOR0)
                return (inputs & RVP_IN_COLOR0) != 0;
            if (idx >= R2PVS_IN_TEX0 && idx < R2PVS_IN_TEX0 + 6)
                return (inputs & (RVP_IN_TEX0 << (idx - R2PVS_IN_TEX0))) != 0;
            return 0;
    }
    return 0;
}

/* The instructions: opcodes, destinations against the header's outputs,
 * sources, and the position written by pos_end and not after it */
static const char *CheckCode(const UBYTE *b, ULONG off, ULONG ninstr, ULONG pos_end,
                             ULONG inputs, ULONG outputs, ULONG nparams)
{
    ULONG i, k, w, op, n, cls, idx, out, pos_at;

    pos_at = 0xffffffffUL;
    for (i = 0; i < ninstr; i++)
    {
        w = RVP_GET32(b, off + i * 4);
        op = w & 0xffUL;
        n = Operands(op);
        if (n == 0 || (w & 0xff0c0000UL))
            return "an instruction v1 does not take";
        cls = w & R2PVS_OUT_CLASS_MASK;
        idx = (w & R2PVS_OUT_INDEX_MASK) >> R2PVS_OUT_INDEX_SHIFT;
        out = 0;
        if (cls == R2PVS_OUT_CLASS_TMP)
        {
            if (idx >= R2PVS_MAX_TEMPS)
                return "a temporary past the twelve";
        }
        else if (cls == R2PVS_OUT_CLASS_POS && idx == 0)
        {
            out = RVP_OUT_POS;
            if (i > pos_end)
                return "the position written after its end";
            pos_at = i;
        }
        else if (cls == R2PVS_OUT_CLASS_COLOR && idx < 2)
            out = idx ? RVP_OUT_COLOR1 : RVP_OUT_COLOR0;
        else if (cls == R2PVS_OUT_CLASS_TEXC && idx < 6)
            out = RVP_OUT_TEX0 << idx;
        else if (cls == R2PVS_OUT_CLASS_FOGC && idx == 0)
            out = RVP_OUT_FOGC;
        else if (cls == R2PVS_OUT_CLASS_POINTSIZE && idx == 0)
            out = RVP_OUT_PSIZE;
        else
            return "an output v1 does not write";
        if (out != 0 && !(outputs & out))
            return "an output the header does not name";
        for (k = 0; k < n; k++)
            if (!SrcOk(RVP_GET32(b, off + i * 4 + 1 + k), inputs, nparams))
                return "a source register out of range";
    }
    if (pos_at == 0xffffffffUL)
        return "the program must read and write the position";
    return NULL;
}

/* Which outputs each texture-coordinate input can reach (p->tex_reach[n]:
 * RVP_OUT_* bits), through the temporaries in program order -- a full
 * write replaces a temporary's sources, a partial one adds to them. A
 * draw refuses a program only when the coordinates of a unit without a
 * texture (which the vertices do not carry) reach an output that is used:
 * passing them on to that unit's own coordinates is harmless (audit vpc-6;
 * a refusal of every such read refused GLBench's light1/keyblend) */
static void Reach(struct CoreVProg *p, const UBYTE *b, ULONG off, ULONG ninstr)
{
    ULONG taint[R2PVS_MAX_TEMPS];
    ULONG i, k, n, w, src, t, idx, cls, out;

    for (k = 0; k < R2PVS_MAX_TEMPS; k++)
        taint[k] = 0;
    for (k = 0; k < 6; k++)
        p->tex_reach[k] = 0;
    for (i = 0; i < ninstr; i++)
    {
        w = RVP_GET32(b, off + i * 4);
        n = Operands(w & 0xffUL);
        t = 0;
        for (k = 0; k < n; k++)
        {
            src = RVP_GET32(b, off + i * 4 + 1 + k);
            idx = (src & R2PVS_IN_INDEX_MASK) >> R2PVS_IN_INDEX_SHIFT;
            if ((src & R2PVS_IN_CLASS_MASK) == R2PVS_IN_CLASS_ATTR
                && idx >= R2PVS_IN_TEX0 && idx < R2PVS_IN_TEX0 + 6)
                t |= 1UL << (idx - R2PVS_IN_TEX0);
            else if ((src & R2PVS_IN_CLASS_MASK) == R2PVS_IN_CLASS_TMP && idx < R2PVS_MAX_TEMPS)
                t |= taint[idx];
        }
        cls = w & R2PVS_OUT_CLASS_MASK;
        idx = (w & R2PVS_OUT_INDEX_MASK) >> R2PVS_OUT_INDEX_SHIFT;
        if (cls == R2PVS_OUT_CLASS_TMP)
        {
            if (idx < R2PVS_MAX_TEMPS)
                taint[idx] = ((w & R2PVS_OUT_WRITE_ALL) == R2PVS_OUT_WRITE_ALL) ? t : (taint[idx] | t);
            continue;
        }
        out = (cls == R2PVS_OUT_CLASS_POS) ? RVP_OUT_POS
            : (cls == R2PVS_OUT_CLASS_COLOR) ? (idx ? RVP_OUT_COLOR1 : RVP_OUT_COLOR0)
            : (cls == R2PVS_OUT_CLASS_TEXC) ? (RVP_OUT_TEX0 << idx)
            : (cls == R2PVS_OUT_CLASS_FOGC) ? RVP_OUT_FOGC : RVP_OUT_PSIZE;
        for (k = 0; k < 6; k++)
            if (t & (1UL << k))
                p->tex_reach[k] |= out;
    }
}

/* The whole blob is checked before anything goes into p: a refused load
 * leaves the program object as it was, as ARB_vertex_program says (audit
 * lib-5, vcore-6, vpc-3). */
LONG VProg_Load(struct CoreVProg *p, const UBYTE *b, ULONG len, const char **why)
{
    ULONG w, ninstr, nparams, pos_end, nbind, nconst, inputs, outputs, text;
    ULONG need, i, k, kind, a, row, add;
    ULONG off, boff;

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
    if (outputs & ~(RVP_OUT_POS | RVP_OUT_COLOR0 | RVP_OUT_COLOR1 | RVP_OUT_FOGC | RVP_OUT_PSIZE
                    | (0x3fUL * RVP_OUT_TEX0)))
    {
        *why = "the program writes an output v1 does not take";
        return -1;
    }
    /* sizes in dwords; the text's length compared without a sum that can
     * wrap (audit vpc-2, vcore-7) */
    need = RVP_HDR_SIZE / 4 + ninstr * 4 + nbind * 2 + nconst * 4;
    if (len / 4 < need || text > len - need * 4)
    {
        *why = "the blob is shorter than its header says";
        return -1;
    }
    off = RVP_HDR_SIZE / 4;
    *why = CheckCode(b, off, ninstr, pos_end, inputs, outputs, nparams);
    if (*why != NULL)
        return -1;
    boff = off + ninstr * 4;
    for (i = 0; i < nbind; i++)
    {
        w = RVP_GET32(b, boff + i * 2);
        kind = RVP_LO(w);
        a = RVP_HI(RVP_GET32(b, boff + i * 2 + 1));
        row = RVP_LO(RVP_GET32(b, boff + i * 2 + 1));
        if (RVP_HI(w) >= nparams || kind < RVP_BIND_CONST || kind > RVP_BIND_MATRIX
            || (kind == RVP_BIND_CONST && a >= nconst)
            || ((kind == RVP_BIND_LOCAL || kind == RVP_BIND_ENV) && a >= VP_MAX_PARAM)
            || (kind == RVP_BIND_MATRIX && (a > RVP_MTX_TEXTURE0 + 5 || (row & 0xf) > 3)))
        {
            *why = "a parameter binding out of range";
            return -1;
        }
    }
    /* all of it good: into the object */
    add = VProg_Bank0 ? 0 : BANK_PARAM;
    for (i = 0; i < ninstr; i++)
    {
        p->instr[i * 4 + 0] = RVP_GET32(b, off + i * 4);
        for (k = 1; k < 4; k++)
            p->instr[i * 4 + k] = MoveParam(RVP_GET32(b, off + i * 4 + k), add);
    }
    for (i = 0; i < nbind; i++)
    {
        p->bind[i * 2] = RVP_GET32(b, boff + i * 2);
        p->bind[i * 2 + 1] = RVP_GET32(b, boff + i * 2 + 1);
    }
    off = boff + nbind * 2;
    for (i = 0; i < nconst; i++)
        for (k = 0; k < 4; k++)
            p->konst[i][k] = BitsF(RVP_GET32(b, off + i * 4 + k));
    /* the temporaries it uses (GL_PROGRAM_TEMPORARIES_ARB) */
    p->ntemps = 0;
    for (i = 0; i < ninstr * 4; i++)
    {
        w = RVP_GET32(b, RVP_HDR_SIZE / 4 + i);
        if ((i & 3) == 0)
            k = ((w & R2PVS_OUT_CLASS_MASK) == R2PVS_OUT_CLASS_TMP)
              ? ((w & R2PVS_OUT_INDEX_MASK) >> R2PVS_OUT_INDEX_SHIFT) + 1 : 0;
        else
            k = ((w & R2PVS_IN_CLASS_MASK) == R2PVS_IN_CLASS_TMP)
              ? ((w & R2PVS_IN_INDEX_MASK) >> R2PVS_IN_INDEX_SHIFT) + 1 : 0;
        if (k > p->ntemps && k <= R2PVS_MAX_TEMPS)
            p->ntemps = k;
    }
    Reach(p, b, RVP_HDR_SIZE / 4, ninstr);
    p->texm_mask = 0;
    for (i = 0; i < nbind; i++)
        if (RVP_LO(p->bind[i * 2]) == RVP_BIND_MATRIX
            && RVP_HI(p->bind[i * 2 + 1]) >= RVP_MTX_TEXTURE0)
            p->texm_mask |= 1UL << (RVP_HI(p->bind[i * 2 + 1]) - RVP_MTX_TEXTURE0);
    p->ninstr = ninstr;
    p->nparams = nparams;
    p->pos_end = pos_end;
    p->nbind = nbind;
    p->nconst = nconst;
    p->inputs = inputs;
    p->outputs = outputs;
    p->length = len;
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

/* The task's dispatch table follows the state (lib/rgltable.c's Sync): the
 * VP group while a program or a shader is ENABLED -- it runs, or its draws
 * are refused with GL_INVALID_OPERATION (audit lib-7, vcore-8). Sync
 * compares, so a call without a change costs a test. */
static void Hook(struct Core *c)
{
    if (core_state_hook != NULL)
        core_state_hook(c);         /* the task's table: the VP group (lib/rgltable.c) */
}

/* What the fixed function keeps in the TCL's vector memory, forgotten when
 * a program goes off: the next draw sends it again although the shadows
 * say it is there. MEASURED 2026-12-05 (GLBench shader.vp.toggle,
 * Hamiller; RadeonGL docs/TODO.md): after long.vp (64 instructions,
 * temporaries) ran, every fixed-function grid drew 5 of its 10 strips:
 * the program's code (0x180 + i) IS the fixed function's vector
 * 0x080 + i (see the top of this file), so its upload overwrote the MVP
 * and the rest. Forgetting the matrix versions alone fixed it (the light
 * controls, vertex-format units, texture and combiner registers did not);
 * the lights, materials, texture matrices and fog parameters live in the
 * same memory and are forgotten with them. Registers are not: their
 * shadows stay. */
static void ForgetFixedVectors(struct Core *c)
{
    ULONG u;

    c->hw_mv_ver = 0xffffffffUL;    /* MVP (hwvalid.h) */
    c->hw_proj_ver = 0xffffffffUL;
    c->hw_mvl_ver = 0xffffffffUL;   /* MV and its inverse transpose (Light_Matrices) */
    c->light_dirty = LD_ALL;        /* lights, materials, the light model (Light_Emit) */
    c->hw_fog[1] = 0xffffffffUL;    /* VS_FOG_PARAM (Fog_Emit) */
    c->hw_fog[2] = 0xffffffffUL;
    for (u = 0; u < CORE_UNITS; u++)
        c->hw_tm[u][0] = -12345.0f; /* the texture matrices (texgen.c; one element differs: all go) */
}

/* active follows enabled, the bound program and whether it was loaded;
 * when it changes the vertex format, COMP_SEL and SE_VAP_CNTL follow */
static void Update(struct Core *c, struct CoreVPState *s, ULONG force)
{
    ULONG on;

    on = (s->enabled && s->prog != NULL && s->prog->loaded) ? 1UL : 0UL;
    if (on != s->active || force)
    {
        /* Every activation sends it all, as its first use does: SE_VAP_CNTL
         * with the program bit, the code with its TCL state flush and
         * VAP_PVS_CNTL_1/2, the parameters. MEASURED 2026-12-03 (GLBench,
         * Hamiller): a program with temporaries enabled AGAIN after fixed-
         * function drawing, with only the program bit and parameters sent
         * (the code was still in bank 1), stopped the CP at its first draw;
         * its first use never did (transform.vp, no temporaries, survived
         * both). VProg_Rare does not run while the program is off. */
        if (on)
            s->sent_gen = ~c->rebase_gen;
        s->active = on;
        s->sent_vap = 0;
        Core_UpdateVnorm(c);        /* vnorm from the state, then Core_Extras: VProg_Extras */
        c->dirty |= D_VTXFMT;
        if (!on)
        {
            /* the TCL state flushed now, ahead of the fixed function's
             * SE_VAP_CNTL the next draw's ValidateOnce writes (see Send):
             * the draws in between are none, only state */
            R2E_Reg(c->cs, R_SE_TCL_STATE_FLUSH, 0);
            ForgetFixedVectors(c);  /* the program's run spoilt them (see there) */
            c->dirty |= D_VAP;      /* SE_VAP_CNTL without the program bit (ValidateOnce) */
            c->dirty |= D_MATRIX | D_LIGHT | D_TEXGEN;  /* held while it ran (HoldFixed) */
            if (s->b0_used)
            {
                /* RadeonGLVProgBank0=1: the program sat on the fixed
                 * function's matrices and lights (r2pvs.h): all of the
                 * TCL's state again, as at a present (audit vcore-10) */
                c->dirty |= D_INIT;
                s->b0_used = 0;
            }
        }
    }
    Hook(c);
}

void VProg_Bind(struct Core *c, struct CoreVProg *p)
{
    struct CoreVPState *s;

    s = VProg_State(c);
    if (s == NULL)
        return;
    if (p != s->prog)
        s->sent_serial = 0;         /* serials count per object: another one's code (audit vcore-2) */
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
    return (c->vp != NULL && (c->vp->active || c->vp->fs_active)) ? 1UL : 0UL;
}

ULONG VProg_Enabled(struct Core *c)
{
    return (c->vp != NULL && (c->vp->enabled || c->vp->fs_enabled)) ? 1UL : 0UL;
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

/* The parameters' sources changed since they were sent? The texture
 * matrices carry no version (matrix.c sets D_TEXGEN alone: GLQuake's hot
 * code stays as it is), so a program that binds one keeps a copy of it and
 * compares (audit vcore-3) */
static ULONG ParamsStale(struct Core *c, struct CoreVPState *s, const struct CoreVProg *p)
{
    const ULONG *m;
    ULONG u, k;

    if (s->p_serial != p->serial || s->p_local != p->local_ver || s->p_env != s->env_ver
        || s->p_mv != c->mv[c->mv_top].ver || s->p_proj != c->proj[c->proj_top].ver)
        return 1;
    for (u = 0; u < CORE_UNITS && u < 6; u++)
        if (p->texm_mask & (1UL << u))
        {
            m = (const ULONG *) (const void *) c->texm[u][c->tex_top[u]].m;
            for (k = 0; k < 16; k++)
                if (m[k] != s->p_texm[u][k])
                    return 1;
        }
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
        if (p->texm_mask & (1UL << i))
            for (k = 0; k < 16; k++)
                s->p_texm[i][k] = ((const ULONG *) (const void *) c->texm[i][c->tex_top[i]].m)[k];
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
            /* 2026-12-05: the TCL state flushed before SE_VAP_CNTL turns the
             * program on (and in Update before the fixed function's comes
             * back) -- as the DRM does before every VAP_CNTL access; Mesa's
             * r200_state.c names it as the fix for Doom 3's vertex-program
             * lock-ups. Without it GLQuake's water under a program hung the
             * R200 4-13 times a demo2 run (RBBM_STATUS 0x80116100); with it,
             * as the probe RadeonGLTclFlush=1: none. Here, in vprog.o behind
             * the hot code, and not in r2emit.h's R2E_VapCntl, which moved
             * the hot code and cost GLQuake 0.54 % (ab_tclflush.sh). */
            R2E_Reg(c->cs, R_SE_TCL_STATE_FLUSH, 0);
            R2E_VapCntl(c->cs, R_VAP_TCL_ENABLE | R2PVS_VAP_PROG_VTX_SHADER_ENABLE
                        | (9UL << R_VAP_VF_MAX_VTX_NUM_SHIFT));
            s->sent_vap = 1;
        }
        if (s->sent_serial != p->serial)
            SendCode(c, s, p);
        if (ParamsStale(c, s, p))
            SendParams(c, s, p);
        if (VProg_Bank0)
            s->b0_used = 1;         /* on the fixed function's memory (Update) */
        if (c->rebase_gen == gen)
        {
            s->sent_gen = gen;
            break;
        }
        s->sent_gen = ~gen;         /* lost again: the next round sends all */
    }
    return c->cs->error;
}

/* Before a draw while a program runs (lib/rgltable.c's VP hooks, the
 * display-list replay, GLU's quadrics): the core's state first -- it may
 * write SE_VAP_CNTL without the program bit -- then what the program needs */
static void FsPrepare(struct Core *c, struct CoreVPState *s, ULONG d);
static ULONG FsRefresh(struct Core *c, struct CoreVPState *s);
static void FsFormat(struct Core *c, struct CoreVPState *s, ULONG units);

/* The program and the shader at most: VAP, code and its controls,
 * parameters, the image, RE_CNTL, the output format and the waits */
#define VP_SEND_MAX 1024

/* While a program runs the core does not send its own TCL matrices, lights
 * and texgen matrices: they live in vector memory bank 0 (r2pvs.h), and
 * written there between two draws, with SE_VAP_CNTL's program bit on, they
 * stop the CP under a program with temporaries (MEASURED 2026-12-03,
 * GLBench's Aquarium on Hamiller: a glPushMatrix/glMultMatrixf between the
 * objects' draws stopped it, program.local changes between them did not;
 * at a present, a clear's end or a rebase the core writes them with the
 * program bit off, which is safe). The dirty bits come back when the
 * program goes (Update): the versions still differ, so they are sent. */
static void HoldFixed(struct Core *c, struct CoreVPState *s)
{
    if (s->active)
        c->dirty &= ~(D_MATRIX | D_LIGHT | D_TEXGEN);
}

/* An immediate draw's dwords at most (vertex.c Core_Begin's reserve) */
static ULONG DrawDw(struct Core *c, ULONG units)
{
    ULONG dw;

    dw = 4 + c->x_vdw + ((units & 1) ? 2UL : 0UL) + ((units & 2) ? 2UL : 0UL);
    if (c->wide_on)
        dw = Tex13_Dw(c, units);
    return 2 + dw * (CORE_IMMD_VERTS + 1);
}

static ULONG TexMissing(const struct CoreVProg *p, ULONG units)
{
    ULONG missing, live, k;

    missing = (p->inputs / RVP_IN_TEX0) & 0x3fUL & ~units;
    if (missing == 0)
        return 0;
    live = RVP_OUT_POS | RVP_OUT_COLOR0 | RVP_OUT_COLOR1 | RVP_OUT_FOGC | RVP_OUT_PSIZE
         | ((units & 0x3fUL) * RVP_OUT_TEX0);
    for (k = 0; k < 6; k++)
        if ((missing & (1UL << k)) && (p->tex_reach[k] & live))
            return 1;
    return 0;
}

ULONG VProg_Prepare(struct Core *c)
{
    struct CoreVPState *s;
    ULONG d, units;

    s = c->vp;
    /* inside glBegin/glEnd nothing goes out: R2E_ImmdOpen keeps cs->ptr at
     * the open packet's header, and every write would land on the vertices
     * (audit vcore-1); what is pending goes at the next draw */
    if (s == NULL || IN_BEGIN(c))
        return 0;
    /* enabled but not valid: GL_INVALID_OPERATION, nothing drawn (audit
     * lib-7, vcore-8; Mesa's _mesa_valid_to_render) */
    if ((s->enabled && !s->active) || (s->fs_enabled && !s->fs_active))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return 1;
    }
    if (!(s->active || s->fs_active))
        return 0;
    HoldFixed(c, s);
    units = Core_UnitsOn(c);
    /* v1 fetches a unit's coordinates only while the unit has a texture:
     * a program that carries another unit's into an output that is used
     * would draw with a register no vertex fills (audit vpc-6; Reach;
     * lib/r2s/README.md) */
    if (s->active && TexMissing(s->prog, units))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return 1;
    }
    /* room for all of it and the draw: the draw's own reserve
     * (CORE_ROOM) must not flush between this state and its vertices
     * (audit vcore-11) -- the hot path's CORE_STATE_MAX stays as it is */
    (void) R2_ROOM(c->cs, 2 * CORE_STATE_MAX + VP_SEND_MAX + DrawDw(c, units));
    if (s->fs_active)
        c->dirty |= FsRefresh(c, s);
    d = c->dirty;
    if (d & (D_VAP | D_INIT))
        s->sent_vap = 0;
    /* the R200 hang (hwvalid.h, compat.c): the core's block below may switch
     * a unit or routing the shader uses, which Compat_HangWait cannot see
     * (it counts the core's units): wait for blended pixels first (audit
     * fcore-2) */
    if (s->fs_active && (d & ~D_VTXFMT) && ((c->enables & EN_BLEND) || c->blend_since))
    {
        R2E_Reg(c->cs, R_WAIT_UNTIL, R_WAIT_3D_IDLE);
        c->blend_since = 0;
    }
    s->rare_emit = c->stat_state_emits - 1;     /* no block yet */
    Core_Validate(c);
    if (s->active)
        Send(c, s);
    /* the vertex format here, before the shader's RE_CNTL and output
     * format: the draw's own Hw_VertexFormat then finds nothing to do */
    if (units != c->hw_units || (c->dirty & D_VTXFMT))
        s->out1_lost = 1;           /* the core's output format goes out again */
    Hw_VertexFormat(c, units);
    if (s->fs_active)
    {
        /* VProg_Rare sent the whole image at the end of this very block:
         * nothing left of d (audit fcore-8) */
        if (s->rare_emit != c->stat_state_emits || s->fs_sent_serial != s->fs_serial
            || s->fs_sent_gen != c->rebase_gen)
            FsPrepare(c, s, d);
        FsFormat(c, s, units);
    }
    return 0;
}

/* From Hw_Rare (light.c), at the end of the core's state block: after a
 * rebase (D_ALL) or D_INIT the block has just written SE_VAP_CNTL without
 * the program bit, and a frame may have gone with the program in it */
ULONG VProg_Rare(struct Core *c, ULONG d)
{
    struct CoreVPState *s;

    s = c->vp;
    if (s == NULL || !(s->active || s->fs_active))
        return d;
    if (s->active)
    {
        if (d & (D_VAP | D_INIT))
            s->sent_vap = 0;
        if ((d & D_ALL) == D_ALL)
            s->sent_gen = ~c->rebase_gen;   /* everything again */
        Send(c, s);
    }
    if (s->fs_active && !s->fs_quiet)
    {
        FsPrepare(c, s, d | D_INIT);    /* the block just wrote the pixel side: all again */
        s->rare_emit = c->stat_state_emits;
    }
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

/* --- ATI_fragment_shader: sending a compiled shader -------------------------------
 * The image (r2afs.h) owns, while it runs: the combiner slots 0..15, PP_CNTL's
 * texture, blend and multi-pass bits, PP_CNTL_X, each unit's routing bits in
 * PP_TXFORMAT (ST_ROUTE, LOOKUP_DISABLE), its coordinate kind in PP_TXFORMAT_X,
 * PP_TXMULTI_CTL and the constants PP_TFACTOR_0..7. The core's own state block
 * keeps writing the rest of those registers (filters, sizes, offsets of the
 * units the program enabled) and, when its dirty bits say so, its own values
 * of the shader's ones too: VProg_Prepare sends the image again after
 * Core_Validate whenever the block touched the pixel side. What the image
 * writes goes into the core's shadows, so the block sends its own values only
 * when its own state changes; disabling forgets them, and the block sends the
 * fixed function's pixel side again at the next draw.
 * v1: 2D textures; a unit the shader samples must be enabled (glEnable
 * GL_TEXTURE_2D) and bound, as the core sends its texture registers only then.
 */

#define D_TEXALL (0x3fUL * D_TEX0)
#define FS_OWNED_PPCNTL (R200_TEX_ENABLE_MASK | R200_TEX_BLEND_ENABLE_MASK | R200_MULTI_PASS_ENABLE)

/* what FsSend writes again: all of it, or the parts the core's block wrote */
#define FS_ALL      0x80000000UL

static void FsCompile(struct Core *c, struct CoreVPState *s)
{
    ULONG units, cube;

    units = Core_UnitsOn(c);
    cube = units & c->cube_on;
    if (s->fs_cmp_ver == s->fs_src_ver && s->fs_mask == units && s->fs_cube == cube
        && s->fs_serial != 0)
        return;
    FShader_Compile(s->fs_src, &s->fs_global[0][0], units, cube, &s->fs_img);
    s->fs_cmp_ver = s->fs_src_ver;
    s->fs_mask = units;
    s->fs_cube = cube;
    s->fs_serial++;
    if (s->fs_serial == 0)
        s->fs_serial = 1;
}

/* The image, or of it what the core's block overwrote (what: FS_ALL, else
 * D_TEXn / D_COMBINE / D_PPCNTL bits): a texture bind sends its unit's three
 * registers again, not the whole image with a wait (audit fcore-8). */
static void FsSend(struct Core *c, struct CoreVPState *s, ULONG what)
{
    const struct R2AfsImage *im;
    ULONG v[4];
    ULONG tf[R2AFS_CONSTS];
    ULONG u, k, slot, pass, base, fx, ppc;

    im = &s->fs_img;
    /* the pixel pipe's routing must not change under pixels in flight (the
     * R200 hang, hwvalid.h): a whole image (passes, routing) always waits
     * for the 3D engine, as it did when measured; a part only while
     * blended pixels may be in flight, the core's own rule */
    if ((what & FS_ALL) || (c->enables & EN_BLEND) || c->blend_since)
    {
        R2E_Reg(c->cs, R_WAIT_UNTIL, R_WAIT_3D_IDLECLEAN);
        c->blend_since = 0;
    }
    for (u = 0; u < R2AFS_UNITS && u < CORE_UNITS; u++)
    {
        if (im->txformat[u] == 0 && im->txformat_x[u] == 0 && im->txmulti[u] == 0
            && !(im->samples & (1UL << u)))
            continue;
        if (!(what & (FS_ALL | (D_TEX0 << u))))
            continue;
        base = c->hw_tex[u][1];
        fx = c->hw_tex[u][2];
        if (base == 0xffffffffUL)
            base = 0;               /* forgotten: no texture of the core's here */
        if (fx == 0xffffffffUL)
            fx = R_LOD_BIAS_CORRECTION;
        v[0] = (base & ~(ULONG) (R200_TXFORMAT_ST_ROUTE_MASK | R200_TXFORMAT_LOOKUP_DISABLE)) | (ULONG) im->txformat[u];
        v[1] = (fx & ~(ULONG) R200_TEXCOORD_MASK) | (ULONG) im->txformat_x[u];
        R2E_Regs(c->cs, R_PP_TXFORMAT_0 + u * R_PP_TXUNIT_STRIDE, 2, v);
        R2E_Reg(c->cs, R200_PP_TXMULTI_CTL_0 + u * R_PP_TXUNIT_STRIDE, im->txmulti[u]);
        c->hw_tex[u][1] = v[0];
        c->hw_tex[u][2] = v[1];
        c->hw_tex[u][5] = im->txmulti[u];
    }
    if (what & (FS_ALL | D_COMBINE))
    {
        /* the arithmetic: the last pass in slots 0.., a first pass in 8..;
         * the core's combiners write slots below CORE_UNITS and TFACTOR */
        for (pass = 0; pass < im->passes && pass < R2AFS_PASSES; pass++)
            for (k = 0; k < im->ninst[pass] && k < R2AFS_INST; k++)
            {
                /* fshader.c: one pass in blend[0] (slots 0..), two passes:
                 * blend[0] the first (slots 8..), blend[1] the last (slots 0..) */
                slot = (pass == im->passes - 1) ? k : 8 + k;
                if (!(what & FS_ALL) && slot >= CORE_UNITS)
                    continue;
                for (u = 0; u < 4; u++)
                    v[u] = (ULONG) im->blend[pass][k][u];   /* r2afs.h: unsigned long */
                R2E_Regs(c->cs, R_PP_TXCBLEND_0 + slot * R_PP_TXBLEND_STRIDE, 4, v);
                if (slot < CORE_UNITS)
                    for (u = 0; u < 4; u++)
                        c->hw_comb[slot][u] = v[u];
            }
        for (u = 0; u < R2AFS_CONSTS; u++)
            tf[u] = (ULONG) im->tfactor[u];
        R2E_Regs(c->cs, R200_PP_TFACTOR_0, R2AFS_CONSTS, tf);
        for (u = 0; u < CORE_UNITS && u < R2AFS_CONSTS; u++)
            c->hw_tfs[u] = tf[u];
    }
    if (what & FS_ALL)
        R2E_Reg(c->cs, R200_PP_CNTL_X, im->pp_cntl_x);
    if (what & (FS_ALL | D_PPCNTL))
    {
        ppc = c->hw_ppcntl;
        if (ppc == 0xffffffffUL)
            ppc = 0;
        ppc = (ppc & ~FS_OWNED_PPCNTL) | im->pp_cntl;
        R2E_Reg(c->cs, R_PP_CNTL, ppc);
        c->hw_ppcntl = ppc;
    }
    if (what & FS_ALL)
    {
        s->fs_sent_serial = s->fs_serial;
        s->fs_sent_gen = c->rebase_gen;
    }
}

/* Before Core_Validate: the shader compiled for the units that have a
 * texture now, and those of its units whose texture registers the core has
 * forgotten (every clear and present calls Hw_Forget, but marks only PP_CNTL
 * and the combiners dirty: the card keeps the texture registers, the shadows
 * read 0xffffffff) sent again by the core's block -- FsSend merges its
 * routing bits into those values. MEASURED 2026-12-03 in a null-card dump
 * (GLFProg S1): without this the first draw after a clear sent TXFORMAT 0. */
static ULONG FsRefresh(struct Core *c, struct CoreVPState *s)
{
    const struct R2AfsImage *im;
    ULONG units, u, d;

    FsCompile(c, s);
    im = &s->fs_img;
    units = Core_UnitsOn(c);
    d = 0;
    for (u = 0; u < R2AFS_UNITS && u < CORE_UNITS; u++)
        if ((units & (1UL << u))
            && (im->txformat[u] != 0 || im->txformat_x[u] != 0 || im->txmulti[u] != 0
                || (im->samples & (1UL << u)) || (im->pp_cntl & (R_TEX_0_ENABLE << u)))
            && (c->hw_tex[u][1] == 0xffffffffUL || c->hw_tex[u][2] == 0xffffffffUL))
            d |= D_TEX0 << u;
    return d;
}

/* After Core_Validate (d: the dirty bits before it): all of it for a new
 * image or after a rebase or D_INIT, else what the state block touched */
static void FsPrepare(struct Core *c, struct CoreVPState *s, ULONG d)
{
    FsCompile(c, s);
    if (s->fs_sent_serial != s->fs_serial || s->fs_sent_gen != c->rebase_gen || (d & D_INIT))
        FsSend(c, s, FS_ALL);
    else if (d & (D_PPCNTL | D_COMBINE | D_TEXALL))
        FsSend(c, s, d & (D_PPCNTL | D_COMBINE | D_TEXALL));
}

/* After the vertex format (VProg_Prepare): RE_CNTL's STQn_D3D for the
 * coordinate sets the image reads with an STR-type swizzle, merged with the
 * cube units' (Tex13_ReCntl's), and four coordinates out of TCL for those
 * sets -- TCL fills r = 0, q = 1 for a set the vertices carry two of, a
 * vertex program writes its own r (audit test-1, fcore-4; Mesa always sends
 * four, the RadeonGLTc4 probe measured it). Hw_VertexFormat's own RE_CNTL
 * (Tex13_ReCntl) and output format come first, so these stay for the draw. */
static void FsFormat(struct Core *c, struct CoreVPState *s, ULONG units)
{
    ULONG d3d, fmt1, out1, u, k;

    d3d = 0;
    for (u = 0; u < CORE_UNITS; u++)
        if (((units & c->cube_on) | s->fs_img.stq_d3d) & (1UL << u))
            d3d |= R_VTX_STQ0_D3D << (2 * u);
    if (d3d != c->hw_stq_d3d)
    {
        R2E_Reg(c->cs, R_RE_CNTL, R_PERSPECTIVE_ENABLE | R_SCISSOR_ENABLE | d3d);
        c->hw_stq_d3d = d3d;
    }
    fmt1 = ((units & 1) ? 2UL : 0UL) | ((units & 2) ? 2UL << 3 : 0UL);
    if (c->wide_on)
        fmt1 = Tex13_Fmt1(c, units);
    out1 = fmt1;
    for (u = 0; u < CORE_UNITS; u++)
    {
        k = (fmt1 >> (3 * u)) & 7;
        if (k != 0 && (s->fs_img.stq_d3d & (1UL << u)))
            out1 = (out1 & ~(7UL << (3 * u))) | (4UL << (3 * u));
    }
    if (out1 == fmt1 && s->out1_sent == 0)
        return;                     /* the core's own format stands */
    if (out1 == s->out1_sent && !s->out1_lost)
        return;
    R2E_Reg(c->cs, R_SE_TCL_OUTPUT_VTX_FMT_1, out1);
    s->out1_sent = (out1 == fmt1) ? 0 : out1;
    s->out1_lost = 0;
}

/* Off: PP_CNTL_X back to 0 (the core never writes it), the core's pixel-side
 * shadows forgotten -- its block sends the fixed function's values again,
 * Hw_VertexFormat its format and RE_CNTL */
static void FsOff(struct Core *c, struct CoreVPState *s)
{
    ULONG u, k;

    R2E_Reg(c->cs, R_WAIT_UNTIL, R_WAIT_3D_IDLECLEAN);
    R2E_Reg(c->cs, R200_PP_CNTL_X, 0);
    c->hw_ppcntl = 0xffffffffUL;
    for (u = 0; u < CORE_UNITS; u++)
    {
        c->hw_tex[u][1] = 0xffffffffUL;
        c->hw_tex[u][2] = 0xffffffffUL;
        c->hw_tex[u][5] = 0xffffffffUL;
        c->hw_tfs[u] = 0xffffffffUL;
        for (k = 0; k < 4; k++)
            c->hw_comb[u][k] = 0xffffffffUL;
    }
    if (s->out1_sent != 0 || c->hw_stq_d3d != 0)
    {
        c->hw_stq_d3d = 0xffffffffUL;   /* Tex13_ReCntl writes the cube units' alone */
        s->out1_sent = 0;
    }
    c->dirty |= D_PPCNTL | D_COMBINE | D_TEXALL | D_VTXFMT;
}

static void FsUpdate(struct Core *c, struct CoreVPState *s)
{
    ULONG on;

    /* a shader counts once it was ended (fshader.c: valid, not compiling) */
    on = (s->fs_enabled && s->fs_src != NULL && s->fs_src->valid && !s->fs_src->compiling) ? 1UL : 0UL;
    if (on != s->fs_active)
    {
        s->fs_active = on;
        s->fs_sent_serial = 0;
        if (!on)
            FsOff(c, s);
    }
    Hook(c);                        /* fs_enabled may have changed too (lib-7) */
}

void VProg_FsBind(struct Core *c, const struct CoreFShader *f)
{
    struct CoreVPState *s;

    s = VProg_State(c);
    if (s == NULL)
        return;
    if (f != s->fs_src && s->fs_active)
    {
        FsOff(c, s);                /* the old one's registers forgotten */
        s->fs_active = 0;
    }
    s->fs_src = f;
    s->fs_src_ver++;
    s->fs_sent_serial = 0;
    FsUpdate(c, s);                 /* ... and the hook, whatever came of it (audit fcore-3) */
}

void VProg_FsEnable(struct Core *c, ULONG on)
{
    struct CoreVPState *s;

    s = VProg_State(c);
    if (s == NULL)
        return;
    s->fs_enabled = on ? 1UL : 0UL;
    FsUpdate(c, s);
}

/* Around the core's own drawing -- a clear, the present -- which sets a
 * one-pass PP_CNTL of its own: a shader's first pass (PP_CNTL_X) must not be
 * on then (a first pass without MULTI_PASS; Mesa never sends it, its clears
 * run with the shader's routing off). On: PP_CNTL_X 0, and VProg_Rare does
 * not send the shader inside the clear's state block. Off: the next draw
 * sends it all again, and SE_VAP_CNTL with the program bit -- the clear
 * wrote it without (audit vcore-5: a draw that took the core's D_VAP first
 * left the bit off for the rest of the frame). MEASURED 2026-12-03 in
 * null-card dumps (r200sim: a first pass at every clear pixel). Inside
 * glBegin/glEnd the clear is refused: nothing here either (audit lib-3). */
void VProg_Quiet(struct Core *c, ULONG on)
{
    struct CoreVPState *s;

    s = c->vp;
    if (s == NULL || IN_BEGIN(c))
        return;
    if (on)
    {
        HoldFixed(c, s);            /* the clear validates with the program bit still on */
        if (s->fs_active)
        {
            R2E_Reg(c->cs, R_WAIT_UNTIL, R_WAIT_3D_IDLECLEAN);
            R2E_Reg(c->cs, R200_PP_CNTL_X, 0);
            s->fs_quiet = 1;
        }
        return;
    }
    s->sent_vap = 0;
    s->out1_lost = 1;               /* the clear's own format came in between */
    if (s->fs_quiet)
    {
        s->fs_quiet = 0;
        s->fs_sent_serial = 0;
    }
}

/* The bound shader was redefined (End), or a global constant changed:
 * compile again before the next draw; a shader just ended may now count */
void VProg_FsChanged(struct Core *c)
{
    if (c->vp == NULL)
        return;
    c->vp->fs_src_ver++;
    FsUpdate(c, c->vp);
}
