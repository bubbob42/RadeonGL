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
 * at 64. The banks are two stores, and a write to the first one of a kind
 * lands in the second as well, at the same place (MEASURED on Hamiller:
 * parameters 2026-12-24, GLBank; instructions 2026-12-27, GLCode). The
 * fixed function writes its vectors -- matrices 0x080-0x0a3, materials
 * 0x0b0-0x0b7, lights from 0x028 -- to the first one and reads the MVP
 * (0x088) at least from the second: an 8-instruction program left it alone,
 * a 12-instruction one spoilt it (2026-12-05, GLBenchToggleProg). So a
 * program and the fixed function overwrite each other: every activation
 * sends the code (Update), and a disable forgets the fixed function's
 * vectors (ForgetFixedVectors).
 * Here: at most 64 instructions and 96 parameters. More of either takes
 * both banks and goes through vplarge.c (2026-12-27; Send). RadeonGLVProgBank0=1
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

/* loading an RVP blob: VProg_Load, vplarge.c's twin of it */
#define VPLOAD_LARGE 0
#include "vpload.h"

/* --- the context's state ---------------------------------------------------- */

struct CoreVPState *VProg_State(struct Core *c)
{
    return (c->vp != NULL) ? c->vp : VProgL_NewState(c);     /* (vplarge.c) */
}

void VProg_Free(struct Core *c)
{
    VProgL_FreeState(c);            /* (vplarge.c) */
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

/* Fillers: DrawDw to the file's end sit at 0.73's addresses. The parameters'
 * code went to vpparam.c (2026-12-23) and all behind it slid 3 KB: GLBench's
 * shader.fs.* lost 1 - 2.5 %, with not an instruction of theirs changed (the
 * 68060's caches). A function of n bytes, never called. */
#ifdef __GNUC__
#define VPROG_FILL(name, n) \
    static void __attribute__((used, noinline)) name(void) { __asm__ volatile (".skip " #n); }
#else
#define VPROG_FILL(name, n)
#endif

/* Update (a program on or off: SE_VAP_CNTL, the TCL state flush, the fixed
 * function's vectors forgotten) lives in vpfinal.c as VProg_Update, linked
 * behind everything: tcl-flush's growth (144 bytes) moved every object
 * behind vprog.o, and the 0.61 candidate ran GLQuake +0.3 % against 0.60
 * (2026-12-06). vprog.o keeps 0.60's size with VProg_LayoutPad below. */

/* 2026-12-27: what a program's switch calls sits where 0.76 had it (its
 * neighbours went to vplarge.c); VProg_Active is behind Send, in its old
 * cache sets */
VPROG_FILL(VProg_Fill0, 62)

void VProg_Bind(struct Core *c, struct CoreVProg *p)
{
    struct CoreVPState *s;

    s = VProg_State(c);
    if (s == NULL)
        return;
    if (p != s->prog)
        s->sent_serial = 0;         /* serials count per object: another one's code (audit vcore-2) */
    s->prog = p;
    s->room = (p != NULL && p->lg != NULL) ? VPL_ROOM : VP_ROOM;
    s->p_serial = 0;                /* the parameters again */
    VProg_Update(c, s, 1);                /* another program: other inputs and outputs */
}

void VProg_Enable(struct Core *c, ULONG on)
{
    struct CoreVPState *s;

    s = VProg_State(c);
    if (s == NULL)
        return;
    s->enabled = on ? 1UL : 0UL;
    VProg_Update(c, s, 0);
}

VPROG_FILL(VProg_Fill4, 20)

ULONG VProg_Enabled(struct Core *c)
{
    return (c->vp != NULL && (c->vp->enabled || c->vp->fs_enabled)) ? 1UL : 0UL;
}

/* The parameters are gathered and sent by vpparam.c (2026-12-23) */

/* (2026-12-27: Send sits where 0.76 had it, its first branch for a large
 * program (vplarge.c) taken from the filler behind it) */

/* --- sending it -------------------------------------------------------------- */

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
            /* a large program: never the generation, always here (2026-12-27) */
            if (p->lg != NULL)
                return VProgL_Send(c, s);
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
            s->p_serial = 0;        /* the bit was off: all parameters again (vpparam.c) */
        }
        if (s->sent_serial != p->serial)
            SendCode(c, s, p);
        VProg_SendParams(c, s, p);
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

VPROG_FILL(VProg_Fill1, 1602)

ULONG VProg_Active(struct Core *c)
{
    return (c->vp != NULL && (c->vp->active || c->vp->fs_active)) ? 1UL : 0UL;
}

VPROG_FILL(VProg_Fill5, 1304)

/* An immediate draw's dwords at most (vertex.c Core_Begin's reserve) */
static ULONG DrawDw(struct Core *c, ULONG units)
{
    ULONG dw;

    dw = 4 + c->x_vdw + ((units & 1) ? 2UL : 0UL) + ((units & 2) ? 2UL : 0UL);
    if (c->wide_on)
        dw = Coord4_ProgDw(c, units);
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
    /* minigl 31 M4: a Z24S8 context's registers ahead of the validate --
     * from inside it they stopped the R200 (core31.c Core31_Validate24) */
    if (c->comb_x & COMB_X_Z24)
        Core31_ProgPre(c);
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
     * (audit vcore-11) -- the hot path's CORE_STATE_MAX stays as it is.
     * s->room: VP_ROOM, or VPL_ROOM for a large program (VProg_Bind) */
    (void) R2_ROOM(c->cs, s->room + DrawDw(c, units));
    if (s->fs_active)
        c->dirty |= FsRefresh(c, s);
    d = c->dirty;
    if (d & (D_VAP | D_INIT))
        s->sent_vap = 0;
    if (d & D_FOG)
        s->p_serial = 0;        /* the fog vector 0x05d: vpparam.c */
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

/* (94 until FsFormat asked texproj.c for the output format, 2026-12-28) */
VPROG_FILL(VProg_Fill2, 142)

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
        c->fmt_more |= d3d;
    }
    fmt1 = Proj_Fmt1(c, units);         /* four already for a unit whose matrix has a q row */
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
 * Hw_VertexFormat its format and RE_CNTL. hw_tfs stays: it says which of the
 * shader's constants the card has in PP_TFACTOR_n, and the combiner sends the
 * environment colours that differ (texfinal.c) */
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
        for (k = 0; k < 4; k++)
            c->hw_comb[u][k] = 0xffffffffUL;
    }
    if (s->out1_sent != 0 || c->hw_stq_d3d != 0)
    {
        c->hw_stq_d3d = 0xffffffffUL;   /* Tex13_ReCntl writes the cube units' alone */
        c->fmt_more = 1;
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

VPROG_FILL(VProg_Fill3, 44)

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
        if (core_gone_hook != NULL)
            core_gone_hook(c);      /* ahead of the first command, as Core_Clear */
        /* the clear and the present turn the program off in SE_VAP_CNTL
         * while its last draw may still run: flushed first, as in Send and
         * VProg_Update. MEASURED 2026-12-24 (GLBench shader.vp.held.program,
         * Hamiller): a clear right after a draw of a 64-instruction program
         * stopped the CP in 17 runs of 17 without it, in none with it. */
        if (s->active)
            R2E_Reg(c->cs, R_SE_TCL_STATE_FLUSH, 0);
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

/* vprog.o at 10,896 bytes, 0.73's size (see VProg_Update above; the
 * parameters went to vpparam.c 2026-12-23; 216 until VProg_Quiet's flush,
 * 2026-12-24, +24; 192 until FsOff left hw_tfs alone, 2026-12-28, -8, and
 * 200 until it set fmt_more, +8; 192 until VProg_Quiet asked core_gone_hook,
 * 2026-12-31, +16): nothing reads it */
const char VProg_LayoutPad[176] = "layout pad (vprog.c)";
