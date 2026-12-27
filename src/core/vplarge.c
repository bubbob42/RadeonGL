/*
 * vplarge.c -- large vertex programs: up to 128 instructions and 192
 * parameters (2026-12-27; docs/concept-large-vp-sprites-yuv-2026-12.md)
 *
 * A small program (up to 64 instructions and 96 parameters) runs as in
 * 0.76, by vprog.c and vpparam.c, in the second bank of each kind. Which
 * of the two a program is gets decided once, at its load; vprog.c's Send
 * meets a large one where everything is lost (its generation never
 * matches) and leaves it to VProgL_Send.
 *
 * THE BANKS, MEASURED ON THE CARD (Hamiller):
 *   code       0x080 (instructions 0..63) and 0x180 (64..127): two stores,
 *              and a write to 0x080 lands in 0x180 as well (GLCode,
 *              2026-12-27). So the first half, THEN the second.
 *   parameters 0x000 (rows 0..95) and 0x100 (96..191): likewise (GLBank,
 *              2026-12-24). So the first bank first, and a row that
 *              changes there takes row + 96 along again.
 * Code and parameters choose apart: code over 64 instructions starts at 0,
 * else at 64; parameters over 96 rows start at row 0, else at 96.
 *
 * WHO ELSE USES THE FIRST BANKS: the fixed function -- its matrices and
 * materials 0x080.., lights 0x028.., the light model 0x05c and 0x05e, the
 * fog 0x05d. It writes them in the state block after a present, a rebase or
 * a clear that comes first in a frame (D_INIT), which marks the program
 * lost (vprog.c VProg_Rare); while a program runs only the fog's vector
 * follows a glFog (VProgL_Send looks). When the program goes, everything
 * the fixed function had there goes out again (vpfinal.c). The user clip
 * planes (0x060..) lie between the banks.
 *
 * Linked behind everything (Makefile CORE_V31): nothing GLQuake runs moves.
 */

#include <exec/types.h>
#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "r2emit.h"
#include "r2pvs.h"

#include "vpmatrix.h"               /* Inverse4, Put4, MatrixOf, MatrixRow */
#define VPLOAD_LARGE 1
#include "vpload.h"                 /* LoadLarge */

/* the card's limits, as the compiler has them: a negative array size if not */
typedef char VProgL_LimitsMatch[(VPL_MAX_INST == R2PVS_MAX_INST && VPL_MAX_PARAM == R2PVS_MAX_PARAM
                                 && VPL_MAX_INST == 2 * VP_MAX_INST
                                 && VPL_MAX_PARAM == 2 * VP_MAX_PARAM) ? 1 : -1];

struct CoreVPStateL                 /* per context, from its first large program on */
{
    ULONG gen;                      /* rebase_gen when a draw last asked for the program */
    ULONG fog[2];                   /* the fog's shadow when the parameters went out */
    ULONG pbuf[VPL_MAX_PARAM * 4];  /* the parameters as sent */
};

/* sent_gen of a large program that is all there: never the generation
 * itself, so vprog.c Send comes here at every draw, nor its complement,
 * which says that everything is lost */
#define VPL_GEN(g) ((g) ^ 0x55555555UL)

/* --- memory ------------------------------------------------------------------- */

/* The state of a context's first program (VProg_State) */
struct CoreVPState *VProgL_NewState(struct Core *c)
{
    c->vp = (struct CoreVPState *) c->env.alloc(c->env.env, sizeof(struct CoreVPState));
    if (c->vp != NULL)              /* zeroed (env.alloc clears) */
        c->vp->room = VP_ROOM;
    return c->vp;
}

void VProgL_FreeState(struct Core *c)
{
    struct CoreVPState *s;

    s = c->vp;
    c->vp = NULL;
    if (s == NULL)
        return;
    if (s->lg != NULL)
        c->env.free(c->env.env, s->lg, sizeof(struct CoreVPStateL));
    if (s->env2 != NULL)
        c->env.free(c->env.env, s->env2, VP_MAX_PARAM * sizeof(*s->env2));
    c->env.free(c->env.env, s, sizeof(struct CoreVPState));
}

static void FreeLarge(struct Core *c, struct CoreVProg *p)
{
    if (p->lg != NULL)
        c->env.free(c->env.env, p->lg, p->lg->size);
    p->lg = NULL;
}

/* A program object, nothing loaded (lib/rglprog.c: one per name) */
struct CoreVProg *VProgL_NewProg(struct Core *c)
{
    return (struct CoreVProg *) c->env.alloc(c->env.env, sizeof(struct CoreVProg));
}

void VProgL_FreeProg(struct Core *c, struct CoreVProg *p)
{
    if (p == NULL)
        return;
    FreeLarge(c, p);
    if (p->local2 != NULL)
        c->env.free(c->env.env, p->local2, VP_MAX_PARAM * sizeof(*p->local2));
    c->env.free(c->env.env, p, sizeof(struct CoreVProg));
}

/* program.env[96..191] and program.local[96..191]: their memory with the
 * first of them set (all 0 until then) */
static ULONG SetHigh(struct Core *c, float (**high)[4], ULONG *ver, ULONG i, const float *v)
{
    if (*high == NULL)
        *high = (float (*)[4]) c->env.alloc(c->env.env, VP_MAX_PARAM * sizeof(**high));
    if (*high == NULL)
        return GL_OUT_OF_MEMORY;
    if (Put4((ULONG *) (void *) (*high)[i - VP_MAX_PARAM], (const ULONG *) (const void *) v))
        (*ver)++;
    return 0;
}

ULONG VProgL_Env(struct Core *c, ULONG i, const float *v)
{
    struct CoreVPState *s;

    if (v == NULL || i >= VPL_MAX_PARAM)
        return GL_INVALID_VALUE;
    s = VProg_State(c);
    if (s == NULL)
        return GL_OUT_OF_MEMORY;
    if (i >= VP_MAX_PARAM)
        return SetHigh(c, &s->env2, &s->env_ver, i, v);
    VProg_Env(c, i, v);
    return 0;
}

ULONG VProgL_Local(struct Core *c, ULONG i, const float *v)
{
    struct CoreVProg *p;

    if (v == NULL || i >= VPL_MAX_PARAM)
        return GL_INVALID_VALUE;
    p = (c->vp != NULL) ? c->vp->prog : NULL;
    if (p == NULL)
        return GL_INVALID_OPERATION;        /* none bound */
    if (i >= VP_MAX_PARAM)
        return SetHigh(c, &p->local2, &p->local_ver, i, v);
    VProg_Local(p, i, v);
    return 0;
}

/* --- loading ------------------------------------------------------------------ */

#define LARGE_CODE   1
#define LARGE_TABLES 2

/* What of a blob does not fit a small program. Only what is needed to
 * choose: the two loaders check the blob. */
static ULONG Large(const UBYTE *b, ULONG len)
{
    ULONG ninstr, nbind, big, i, off, w;

    if (b == NULL || len < RVP_HDR_SIZE || RVP_GET32(b, 0) != RVP_MAGIC)
        return 0;
    ninstr = RVP_HI(RVP_GET32(b, 2));
    nbind = RVP_LO(RVP_GET32(b, 3));
    big = 0;
    if (ninstr > VP_MAX_INST)
        big |= LARGE_CODE;
    if (RVP_LO(RVP_GET32(b, 2)) > VP_MAX_PARAM || nbind > VP_MAX_PARAM
        || RVP_HI(RVP_GET32(b, 4)) > VP_MAX_PARAM)
        big |= LARGE_TABLES;
    /* program.local[96..191], program.env[96..191] in a program with few rows */
    off = RVP_HDR_SIZE / 4 + ninstr * 4;
    for (i = 0; i < nbind && off + i * 2 + 2 <= len / 4; i++)
    {
        w = RVP_LO(RVP_GET32(b, off + i * 2));
        if ((w == RVP_BIND_LOCAL || w == RVP_BIND_ENV)
            && RVP_HI(RVP_GET32(b, off + i * 2 + 1)) >= VP_MAX_PARAM)
            big |= LARGE_TABLES;
    }
    return big;
}

/* A program of either size into p. Refused, or no memory: *why says it, p is
 * as it was. The caller binds it again (its inputs, its outputs and the room
 * it needs may be others). */
ULONG VProgL_Load(struct Core *c, struct CoreVProg *p, const UBYTE *b, ULONG len, const char **why)
{
    struct CoreVPState *s;
    struct CoreVProgL *lg;
    ULONG big, size, made, e;
    UBYTE *m;

    big = Large(b, len);
    if (big == 0)
    {
        if (VProg_Load(p, b, len, why) != 0)
            return GL_INVALID_OPERATION;
        FreeLarge(c, p);            /* it was a large one */
        return 0;
    }
    *why = "no memory for a large program";
    s = VProg_State(c);
    if (s == NULL)
        return GL_OUT_OF_MEMORY;
    made = 0;
    if (s->lg == NULL)
    {
        s->lg = (struct CoreVPStateL *) c->env.alloc(c->env.env, sizeof(struct CoreVPStateL));
        if (s->lg == NULL)
            return GL_OUT_OF_MEMORY;
        s->lg->gen = ~c->rebase_gen;
        made = 1;
    }
    size = sizeof(struct CoreVProgL);
    if (big & LARGE_CODE)
        size += VPL_MAX_INST * 4 * sizeof(ULONG);
    if (big & LARGE_TABLES)
        size += VPL_MAX_PARAM * (2 * sizeof(ULONG) + 4 * sizeof(float));
    lg = (struct CoreVProgL *) c->env.alloc(c->env.env, size);
    e = GL_OUT_OF_MEMORY;
    if (lg != NULL)
    {
        lg->size = size;
        lg->instr = p->instr;
        lg->bind = p->bind;
        lg->konst = p->konst;
        lg->inst0 = lg->row0 = 0;
        if (!(big & LARGE_CODE) && !VProg_Bank0)
            lg->inst0 = VP_MAX_INST;
        if (RVP_LO(RVP_GET32(b, 2)) <= VP_MAX_PARAM && !VProg_Bank0)
            lg->row0 = VP_MAX_PARAM;
        m = (UBYTE *) (lg + 1);
        if (big & LARGE_CODE)
        {
            lg->instr = (ULONG *) (void *) m;
            m += VPL_MAX_INST * 4 * sizeof(ULONG);
        }
        if (big & LARGE_TABLES)
        {
            lg->bind = (ULONG *) (void *) m;
            m += VPL_MAX_PARAM * 2 * sizeof(ULONG);
            lg->konst = (float (*)[4]) (void *) m;
        }
        if (LoadLarge(p, lg, b, len, why) == 0)
        {
            FreeLarge(c, p);        /* the one before */
            p->lg = lg;
            return 0;
        }
        c->env.free(c->env.env, lg, size);
        e = GL_INVALID_OPERATION;
    }
    if (made)
    {
        c->env.free(c->env.env, s->lg, sizeof(struct CoreVPStateL));
        s->lg = NULL;
    }
    return e;
}

/* --- the parameters ------------------------------------------------------------- */

static ULONG Stale(struct Core *c, struct CoreVPState *s, const struct CoreVProg *p)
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

/* The changed rows of lo..hi-1, a bank whose first row is at base, in runs
 * that bridge a gap of one (vpparam.c). echo: the write lands 96 rows
 * further on as well, so those rows count as changed from here on. */
static void Runs(struct Core *c, struct CoreVPState *s, ULONG *changed, const ULONG *v,
                 ULONG lo, ULONG hi, ULONG base, ULONG echo)
{
    ULONG i, k, j, first;

    k = 0;                          /* the run: first .. k - 1, none while k is 0 */
    first = 0;
    for (i = lo; i <= hi; i++)
    {
        if (i < hi && !(changed[i >> 5] & (1UL << (i & 31))))
            continue;
        if (k != 0 && (i == hi || i > k + 1))
        {
            R2E_Vectors(c->cs, base + first - lo, (k - first) * 4, v + first * 4);
            s->stat_param_vecs += k - first;
            if (echo)
                for (j = first + VP_MAX_PARAM; j < k + VP_MAX_PARAM; j++)
                    changed[j >> 5] |= 1UL << (j & 31);
            k = 0;
        }
        if (k == 0)
            first = i;
        k = i + 1;
    }
}

/* vpparam.c's VProg_SendParams for tables of any size: what is new in the
 * matrices, locals and environment, as four floats a row, then out */
static void SendParams(struct Core *c, struct CoreVPState *s, const struct CoreVProg *p,
                       const struct CoreVProgL *lg)
{
    static const ULONG zero[4] = { 0, 0, 0, 0 };
    ULONG changed[(VPL_MAX_PARAM + 31) / 32];
    float inv[16];
    float f[4];
    const float *m;
    const ULONG *src;
    ULONG *v;
    ULONG i, k, n, kind, a, b, w, prm, key, mkey, full, mv, proj, local, env, rows;

    if (p->nparams == 0 || !Stale(c, s, p))
        return;
    v = s->lg->pbuf;
    full = (s->p_serial != p->serial) ? 1UL : 0UL;
    mv = (s->p_mv != c->mv[c->mv_top].ver) ? 1UL : 0UL;
    proj = (s->p_proj != c->proj[c->proj_top].ver) ? 1UL : 0UL;
    local = (s->p_local != p->local_ver) ? 1UL : 0UL;
    env = (s->p_env != s->env_ver) ? 1UL : 0UL;
    rows = p->nparams;
    if (full)
        for (i = 0; i < rows * 4; i++)
            v[i] = 0;
    for (i = 0; i < (VPL_MAX_PARAM + 31) / 32; i++)
        changed[i] = 0;
    m = NULL;
    mkey = 0xffffffffUL;
    n = full ? p->nbind : p->nlive;         /* the constants with the program alone */
    for (i = 0; i < n; i++)
    {
        w = lg->bind[i * 2];
        prm = RVP_HI(w);
        kind = RVP_LO(w);
        a = RVP_HI(lg->bind[i * 2 + 1]);
        b = RVP_LO(lg->bind[i * 2 + 1]);
        if (kind == RVP_BIND_MATRIX)
        {
            if (!full && ((a == RVP_MTX_MODELVIEW && !mv) || (a == RVP_MTX_PROJECTION && !proj)
                          || (a == RVP_MTX_MVP && !mv && !proj)))
                continue;
            key = (a << 16) | (b & RVP_MTXF_INVERSE);
            if (key != mkey)
            {
                m = MatrixOf(c, a);
                if (b & RVP_MTXF_INVERSE)
                {
                    Inverse4(inv, m);
                    m = inv;
                }
                mkey = key;
            }
            MatrixRow(m, b, f);
            src = (const ULONG *) (const void *) f;
        }
        else if (kind == RVP_BIND_LOCAL)
        {
            if (!full && !local)
                continue;
            src = (a < VP_MAX_PARAM) ? (const ULONG *) (const void *) p->local[a]
                : (p->local2 != NULL) ? (const ULONG *) (const void *) p->local2[a - VP_MAX_PARAM] : zero;
        }
        else if (kind == RVP_BIND_ENV)
        {
            if (!full && !env)
                continue;
            src = (a < VP_MAX_PARAM) ? (const ULONG *) (const void *) s->env[a]
                : (s->env2 != NULL) ? (const ULONG *) (const void *) s->env2[a - VP_MAX_PARAM] : zero;
        }
        else
            src = (const ULONG *) (const void *) lg->konst[a];
        if (Put4(v + prm * 4, src))
            changed[prm >> 5] |= 1UL << (prm & 31);
    }
    k = s->stat_param_vecs;
    if (lg->row0 != 0)
    {
        if (full)
        {
            R2E_Vectors(c->cs, R2PVS_PARAM1, rows * 4, v);
            s->stat_param_vecs += rows;
        }
        else
            Runs(c, s, changed, v, 0, rows, R2PVS_PARAM1, 0);
    }
    else
    {
        n = (rows > VP_MAX_PARAM) ? VP_MAX_PARAM : rows;
        if (full)
        {
            /* the first bank first: its write lands in the second as well */
            R2E_Vectors(c->cs, R2PVS_PARAM0, n * 4, v);
            if (rows > n)
                R2E_Vectors(c->cs, R2PVS_PARAM1, (rows - n) * 4, v + n * 4);
            s->stat_param_vecs += rows;
        }
        else
        {
            Runs(c, s, changed, v, 0, n, R2PVS_PARAM0, 1);
            if (rows > n)
                Runs(c, s, changed, v, n, rows, R2PVS_PARAM1, 0);
        }
    }
    if (s->stat_param_vecs != k)
        s->stat_param_uploads++;
    s->p_serial = p->serial;
    s->p_local = p->local_ver;
    s->p_env = s->env_ver;
    s->p_mv = c->mv[c->mv_top].ver;
    s->p_proj = c->proj[c->proj_top].ver;
    for (i = 0; i < CORE_UNITS && i < 6; i++)
        if (p->texm_mask & (1UL << i))
            for (k = 0; k < 16; k++)
                s->p_texm[i][k] = ((const ULONG *) (const void *) c->texm[i][c->tex_top[i]].m)[k];
}

/* --- sending it ------------------------------------------------------------------ */

static void SendCode(struct Core *c, struct CoreVPState *s, const struct CoreVProg *p,
                     const struct CoreVProgL *lg)
{
    ULONG n;

    n = p->ninstr;
    if (lg->inst0 != 0)
        R2E_Vectors(c->cs, R2PVS_PROG1, n * 4, lg->instr);
    else
    {
        /* the first half, then the second: 0x080's write lands in 0x180 */
        if (n > VP_MAX_INST)
            n = VP_MAX_INST;
        R2E_Vectors(c->cs, R2PVS_PROG0, n * 4, lg->instr);
        if (p->ninstr > n)
            R2E_Vectors(c->cs, R2PVS_PROG1, (p->ninstr - n) * 4, lg->instr + n * 4);
    }
    R2E_Reg(c->cs, R2PVS_VAP_PVS_CNTL_1, (lg->inst0 << R2PVS_CNTL_1_PROGRAM_START_SHIFT)
            | ((lg->inst0 + p->ninstr - 1) << R2PVS_CNTL_1_PROGRAM_END_SHIFT)
            | ((lg->inst0 + p->pos_end) << R2PVS_CNTL_1_POS_END_SHIFT));
    R2E_Reg(c->cs, R2PVS_VAP_PVS_CNTL_2, (0UL << R2PVS_CNTL_2_PARAM_OFFSET_SHIFT)
            | ((lg->row0 + p->nparams) << R2PVS_CNTL_2_PARAM_COUNT_SHIFT));
    s->sent_serial = p->serial;
    s->stat_uploads++;
}

/* vprog.c Send for a large program: the program bit, code, parameters, in
 * its order, 1,308 dwords at most.
 *
 * From inside a state block whose defaults were due (VProg_Rare in a
 * D_INIT block: a frame's start, a clear, the present) it sends nothing and
 * stays lost: the draw's own VProg_Prepare calls it again behind the block.
 * Only a rebase in the middle of a draw has no such call -- the generation
 * is another one than at the last draw then, and it goes out here, unless
 * the present in this flush would not fit behind it. */
LONG VProgL_Send(struct Core *c, struct CoreVPState *s)
{
    const struct CoreVProg *p;
    const struct CoreVProgL *lg;
    struct CoreVPStateL *ls;
    ULONG gen, round, block;

    p = s->prog;
    lg = p->lg;
    ls = s->lg;
    block = c->dirty & D_INIT;
    if (block && (c->rebase_gen == ls->gen
                  || (ULONG) (c->cs->end - c->cs->ptr) < VPL_SEND_MAX + CORE_PRESENT_DW))
    {
        s->sent_gen = ~c->rebase_gen;
        return c->cs->error;
    }
    for (round = 0; round < 2; round++)
    {
        gen = c->rebase_gen;
        if (s->sent_gen != VPL_GEN(gen) || VProg_Bank0)
        {
            s->sent_serial = 0;
            s->sent_vap = 0;
            s->p_serial = 0;
        }
        if (!s->sent_vap)
        {
            /* flushed first, as in vprog.c Send (2026-12-05) */
            R2E_Reg(c->cs, R_SE_TCL_STATE_FLUSH, 0);
            R2E_VapCntl(c->cs, R_VAP_TCL_ENABLE | R2PVS_VAP_PROG_VTX_SHADER_ENABLE
                        | (9UL << R_VAP_VF_MAX_VTX_NUM_SHIFT));
            s->sent_vap = 1;
            s->p_serial = 0;
        }
        if (s->sent_serial != p->serial)
            SendCode(c, s, p, lg);
        /* a glFog since: its vector 0x05d is row 93, and 189 */
        if (ls->fog[0] != c->hw_fog[1] || ls->fog[1] != c->hw_fog[2])
            s->p_serial = 0;
        if (lg->bind != p->bind)
            SendParams(c, s, p, lg);
        else
            VProg_SendParams(c, s, p);      /* 96 rows at most, in the second bank */
        ls->fog[0] = c->hw_fog[1];
        ls->fog[1] = c->hw_fog[2];
        if (p->nparams > VP_FOG_ROW)
            s->b0_used |= D_FOG;            /* on the fog's vector or its copy (vpfinal.c) */
        if (c->rebase_gen == gen)
        {
            s->sent_gen = VPL_GEN(gen);
            break;
        }
        s->sent_gen = ~gen;                 /* lost again: the next round sends all */
    }
    if (!block)
        ls->gen = c->rebase_gen;
    return c->cs->error;
}

/* 2026-12-27, VP_FOG_ROW (88 bytes shorter), and rgl31.c 64 longer, then 12
 * more (locks_table): autolock.o and fogfinal.o, linked behind, keep their places */
const unsigned char VpLarge_Pad[12] = { 0x52 };
