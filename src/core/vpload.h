/*
 * vpload.h -- loading an RVP blob (src/r200/r2pvs.h) into a program object:
 * the checks and VProg_Load, written once and compiled twice (2026-12-27, as
 * hwvalid.h):
 *
 *   vprog.c     VPLOAD_LARGE 0: a small program, up to 64 instructions and
 *               96 parameters, in the object's own arrays -- the code 0.76 ran
 *   vplarge.c   VPLOAD_LARGE 1: more of either, code and tables where its
 *               struct CoreVProgL says
 *
 * Not a header: those two alone include it.
 */

#if VPLOAD_LARGE
#define VPLOAD_HEAD     static LONG LoadLarge(struct CoreVProg *p, const struct CoreVProgL *lg, \
                                              const UBYTE *b, ULONG len, const char **why)
#define P_INSTR         (lg->instr)
#define P_BIND          (lg->bind)
#define P_KONST         (lg->konst)
#define P_MAX_INST      VPL_MAX_INST
#define P_MAX_PARAM     VPL_MAX_PARAM
#define P_WHY_INST      "more instructions than the R200 has (128)"
#define P_WHY_PARAM     "more parameters than the R200 has (192)"
#define P_ADD           (lg->row0)
#else
#define VPLOAD_HEAD     LONG VProg_Load(struct CoreVProg *p, const UBYTE *b, ULONG len, const char **why)
#define P_INSTR         (p->instr)
#define P_BIND          (p->bind)
#define P_KONST         (p->konst)
#define P_MAX_INST      VP_MAX_INST
#define P_MAX_PARAM     VP_MAX_PARAM
#define P_WHY_INST      "more instructions than v1 takes (64)"
#define P_WHY_PARAM     "more parameters than v1 takes (96)"
#define P_ADD           (VProg_Bank0 ? 0 : BANK_PARAM)
#endif

/* --- helpers -------------------------------------------------------------- */

static float BitsF(ULONG u)
{
    union { float f; ULONG u; } x;

    x.u = u;
    return x.f;
}

/* --- loading an RVP blob --------------------------------------------------- */

/* A source dword of class PARAM: its index moved up by add (bank 1) */
static ULONG MoveParam(ULONG src, ULONG add)
{
    ULONG idx;

    if ((src & R2PVS_IN_CLASS_MASK & ~R2PVS_IN_REL) != R2PVS_IN_CLASS_PARAM)
        return src;
    idx = (src & R2PVS_IN_INDEX_MASK) >> R2PVS_IN_INDEX_SHIFT;
    return (src & ~R2PVS_IN_INDEX_MASK) | (((idx + add) << R2PVS_IN_INDEX_SHIFT) & R2PVS_IN_INDEX_MASK);
}

/* How many sources an opcode reads, 0 for one v1 never emits (r200sim.c's
 * PvsOperands) */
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
        case R2PVS_OP_EX2: case R2PVS_OP_LG2: case R2PVS_OP_ARL:
            return 1;
    }
    return 0;
}

/* One source an operation reads: TMP 0..11, a fetched input the header
 * names, a parameter of the program's own, every selector X..ONE (audit
 * vcore-7, test-5, vpc-4). A relative parameter (2026-12-23): after an ARL
 * (arl), its base one of the program's own; where A0.x leads from there is
 * the vertices' affair, as in ARB_vertex_program: another vector of the
 * chip's memory is read, nothing written */
static ULONG SrcOk(ULONG src, ULONG inputs, ULONG nparams, ULONG arl)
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
        case R2PVS_IN_CLASS_PARAM | R2PVS_IN_REL:
            return (arl != 0 && idx < nparams) ? 1 : 0;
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
    ULONG i, k, w, op, n, cls, idx, out, pos_at, arl;

    pos_at = 0xffffffffUL;
    arl = 0;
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
        if ((op == R2PVS_OP_ARL) != (cls == R2PVS_OUT_CLASS_ADDR))
            return "ARL without the address register";
        if (op == R2PVS_OP_ARL)
        {
            if (idx != 0 || (w & R2PVS_OUT_WRITE_ALL) != R2PVS_OUT_WRITE_X)
                return "an address register the R200 does not have";
        }
        else if (cls == R2PVS_OUT_CLASS_TMP)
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
            if (!SrcOk(RVP_GET32(b, off + i * 4 + 1 + k), inputs, nparams, arl))
                return "a source register out of range";
        if (op == R2PVS_OP_ARL)
            arl = 1;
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
    ULONG i, k, n, w, src, t, idx, cls, out, addr;

    for (k = 0; k < R2PVS_MAX_TEMPS; k++)
        taint[k] = 0;
    for (k = 0; k < 6; k++)
        p->tex_reach[k] = 0;
    addr = 0;                       /* what A0.x was made of */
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
            else if (src & R2PVS_IN_REL)
                t |= addr;
        }
        cls = w & R2PVS_OUT_CLASS_MASK;
        idx = (w & R2PVS_OUT_INDEX_MASK) >> R2PVS_OUT_INDEX_SHIFT;
        if (cls == R2PVS_OUT_CLASS_TMP)
        {
            if (idx < R2PVS_MAX_TEMPS)
                taint[idx] = ((w & R2PVS_OUT_WRITE_ALL) == R2PVS_OUT_WRITE_ALL) ? t : (taint[idx] | t);
            continue;
        }
        if (cls == R2PVS_OUT_CLASS_ADDR)
        {
            addr = t;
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
VPLOAD_HEAD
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
    if (ninstr == 0 || ninstr > P_MAX_INST)
    {
        *why = P_WHY_INST;
        return -1;
    }
    if (nparams > P_MAX_PARAM || nbind > P_MAX_PARAM || nconst > P_MAX_PARAM)
    {
        *why = P_WHY_PARAM;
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
            || ((kind == RVP_BIND_LOCAL || kind == RVP_BIND_ENV) && a >= P_MAX_PARAM)
            || (kind == RVP_BIND_MATRIX && (a > RVP_MTX_TEXTURE0 + 5 || (row & 0xf) > 3)))
        {
            *why = "a parameter binding out of range";
            return -1;
        }
    }
    /* all of it good: into the object */
    add = P_ADD;
    for (i = 0; i < ninstr; i++)
    {
        P_INSTR[i * 4 + 0] = RVP_GET32(b, off + i * 4);
        for (k = 1; k < 4; k++)
            P_INSTR[i * 4 + k] = MoveParam(RVP_GET32(b, off + i * 4 + k), add);
    }
    /* the constants behind the rest: they go out with the program alone
     * (vpparam.c) */
    a = 0;
    for (k = 0; k < 2; k++)
    {
        for (i = 0; i < nbind; i++)
            if ((RVP_LO(RVP_GET32(b, boff + i * 2)) == RVP_BIND_CONST) == (k != 0))
            {
                P_BIND[a * 2] = RVP_GET32(b, boff + i * 2);
                P_BIND[a * 2 + 1] = RVP_GET32(b, boff + i * 2 + 1);
                a++;
            }
        if (k == 0)
            p->nlive = a;
    }
    off = boff + nbind * 2;
    for (i = 0; i < nconst; i++)
        for (k = 0; k < 4; k++)
            P_KONST[i][k] = BitsF(RVP_GET32(b, off + i * 4 + k));
    p->naddr = 0;
    for (i = 0; i < ninstr; i++)
        if ((P_INSTR[i * 4] & 0xffUL) == R2PVS_OP_ARL)
            p->naddr = 1;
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
        if (RVP_LO(P_BIND[i * 2]) == RVP_BIND_MATRIX
            && RVP_HI(P_BIND[i * 2 + 1]) >= RVP_MTX_TEXTURE0)
            p->texm_mask |= 1UL << (RVP_HI(P_BIND[i * 2 + 1]) - RVP_MTX_TEXTURE0);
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

#undef VPLOAD_HEAD
#undef P_INSTR
#undef P_BIND
#undef P_KONST
#undef P_MAX_INST
#undef P_MAX_PARAM
#undef P_WHY_INST
#undef P_WHY_PARAM
#undef P_ADD
