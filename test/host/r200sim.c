/*
 * r200sim.c -- see r200sim.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "r200sim.h"
#include "r2pm4.h"
#include "r200reg.h"
#include "r2pvs.h"
#include "r2afs.h"

/* SE_TCL_OUTPUT_VTX_COMP_SEL bits r200reg.h does not name (Mesa r200_reg.h) */
#define SIM_OUTPUT_DISCRETE_FOG (1UL << 24)
#define SIM_OUTPUT_PT_SIZE      (1UL << 25)

#define REG(s, r)  ((s)->reg[(r) >> 2])

static ULONG Swap32(ULONG v)
{
    return (v >> 24) | ((v >> 8) & 0xff00UL) | ((v << 8) & 0xff0000UL) | (v << 24);
}

static float FBits(ULONG b)
{
    float f;

    memcpy(&f, &b, 4);
    return f;
}

/* The TCL's vector memory has two banks of each kind, and a write to the
 * first lands in the second as well, one to the second stays there. MEASURED
 * on the card (Hamiller): parameters 0x000-0x05f -> 0x100 (GLBank,
 * 2026-12-24), instructions 0x080-0x0bf -> 0x180 (GLCode, 2026-12-27). The
 * fixed function reads the second copy (GLBenchToggleProg, 2026-12-05: a
 * program of 12 instructions at 0x180 alone spoilt its MVP at 0x088). */
#define FF_COPY 0x100

static int Copies(ULONG vec)
{
    return vec < 0x060 || (vec >= 0x080 && vec < 0x0c0);
}

void Sim_Init(struct Sim *s, ULONG *vram, ULONG vram_gpu, ULONG vram_size,
              ULONG swap, ULONG tex_swap)
{
    memset(s, 0, sizeof(*s));
    s->vram = vram;
    s->vram_gpu = vram_gpu;
    s->vram_size = vram_size;
    s->swap = swap;
    s->tex_swap = tex_swap;
}

/* --- VRAM as the GPU sees it: little-endian bytes ----------------------------- */

static ULONG *Dw(const struct Sim *s, ULONG a)
{
    if (a < s->vram_gpu || a - s->vram_gpu + 4 > s->vram_size)
        return NULL;
    return s->vram + (a - s->vram_gpu) / 4;
}

static ULONG Rd32(const struct Sim *s, ULONG a)
{
    ULONG *p = Dw(s, a & ~3UL);

    if (p == NULL)
        return 0;
    return s->tex_swap ? Swap32(*p) : *p;
}

/* Vertex and index data: in the stream's byte order (the core packs them
 * as it writes the ring), which need not be the texels'. */
static ULONG RdStream(const struct Sim *s, ULONG a)
{
    ULONG *p = Dw(s, a & ~3UL);

    if (p == NULL)
        return 0;
    return s->swap ? Swap32(*p) : *p;
}

static void Wr32(struct Sim *s, ULONG a, ULONG g)
{
    ULONG *p = Dw(s, a & ~3UL);

    if (p != NULL)
        *p = s->tex_swap ? Swap32(g) : g;
}

static ULONG Rd(const struct Sim *s, ULONG a, ULONG bytes)
{
    ULONG g = Rd32(s, a);
    ULONG sh = (a & 3) * 8;

    if (bytes == 4)
        return g;
    return (g >> sh) & (bytes == 2 ? 0xffffUL : 0xffUL);
}

static void Wr(struct Sim *s, ULONG a, ULONG bytes, ULONG v)
{
    ULONG g;
    ULONG sh;
    ULONG m;

    if (bytes == 4)
    {
        Wr32(s, a, v);
        return;
    }
    g = Rd32(s, a);
    sh = (a & 3) * 8;
    m = (bytes == 2 ? 0xffffUL : 0xffUL) << sh;
    Wr32(s, a, (g & ~m) | ((v << sh) & m));
}

/* --- Vertices --------------------------------------------------------------------- */

struct V
{
    float x, y, z, w;           /* clip (TCL) or window (no TCL) */
    float col[4];
    float st[6][4];             /* s, t, r, q */
    float col1[4];              /* colour 1: carried, not added (no colour sum) */
    float fog;                  /* the fog coordinate: carried, not applied */
    float psize;                /* a program's point size: carried, not applied */
    int ok;
};

/* One colour of the vertex format (code c: R_VTX_PK_RGBA, FP_RGB, FP_RGBA)
 * from d into col; FP_RGB keeps col's alpha. Returns the dwords it took. */
static ULONG Colour(ULONG c, const ULONG *d, float *col)
{
    if (c == R_VTX_PK_RGBA)
    {
        /* a << 24 | b << 16 | g << 8 | r, VF_COLOR_ORDER_RGBA */
        col[0] = (float) (d[0] & 0xff) / 255.0f;
        col[1] = (float) ((d[0] >> 8) & 0xff) / 255.0f;
        col[2] = (float) ((d[0] >> 16) & 0xff) / 255.0f;
        col[3] = (float) ((d[0] >> 24) & 0xff) / 255.0f;
        return 1;
    }
    if (c == R_VTX_FP_RGB || c == R_VTX_FP_RGBA)
    {
        col[0] = FBits(d[0]);
        col[1] = FBits(d[1]);
        col[2] = FBits(d[2]);
        if (c == R_VTX_FP_RGB)
            return 3;
        col[3] = FBits(d[3]);
        return 4;
    }
    return 0;
}

/* Unpack one vertex of the current format from dwords d (logical values),
 * in the R200's order: position, normal, fog, colours 0 and 1, texture
 * coordinates 0..5. in != NULL (a vertex program runs): also its 16 input
 * registers, R2PVS_IN_* -- GL's current-attribute defaults where the
 * vertex has no such attribute (Mesa _mesa_init_current: normal (0,0,1,1),
 * colour 0 (1,1,1,1), the rest (0,0,0,1)), and a present attribute's
 * missing components filled from (0,0,0,1) (normal w 1, fog (f,0,0,1),
 * colour FP_RGB alpha 1, texture coordinates (s,t,0,1)). */
static void Unpack(struct Sim *s, const ULONG *d, struct V *v, float *in)
{
    ULONG f0 = REG(s, R_SE_VTX_FMT_0);
    ULONG f1 = REG(s, R_SE_VTX_FMT_1);
    ULONG k = 0;
    ULONG bad;
    ULONG u;
    ULONG n;
    ULONG j;

    memset(v, 0, sizeof(*v));
    v->col[0] = v->col[1] = v->col[2] = v->col[3] = 1.0f;
    v->col1[3] = 1.0f;
    for (u = 0; u < 6; u++)
        v->st[u][3] = 1.0f;
    v->x = FBits(d[k++]);
    v->y = FBits(d[k++]);
    v->z = (f0 & R_VTX_Z0) ? FBits(d[k++]) : 0.0f;
    v->w = (f0 & R_VTX_W0) ? FBits(d[k++]) : 1.0f;
    bad = R_VTX_PV_MATRIX_SEL | (7UL << R_VTX_WEIGHT_COUNT_SHIFT) | R_VTX_POINT_SIZE
        | R_VTX_SHININESS_0 | R_VTX_SHININESS_1 | R_VTX_XY1 | R_VTX_Z1 | R_VTX_W1 | R_VTX_N1
        | (15UL << (R_VTX_COLOR_0_SHIFT + 4));          /* colours 2 and 3 */
    if (in == NULL)
        bad |= R_VTX_DISCRETE_FOG;      /* the fixed-function fog is not modelled */
    if (f0 & bad)
        s->unsupported++;
    if (in != NULL)
    {
        for (j = 0; j < 16; j++)
        {
            in[j * 4 + 0] = in[j * 4 + 1] = in[j * 4 + 2] = 0.0f;
            in[j * 4 + 3] = 1.0f;
        }
        in[R2PVS_IN_NORMAL * 4 + 2] = 1.0f;
        in[R2PVS_IN_POS * 4 + 0] = v->x;
        in[R2PVS_IN_POS * 4 + 1] = v->y;
        in[R2PVS_IN_POS * 4 + 2] = v->z;
        in[R2PVS_IN_POS * 4 + 3] = v->w;
    }
    if (f0 & R_VTX_N0)
    {
        if (in != NULL)
            for (j = 0; j < 3; j++)
                in[R2PVS_IN_NORMAL * 4 + j] = FBits(d[k + j]);
        k += 3;
    }
    if (f0 & R_VTX_DISCRETE_FOG)
    {
        v->fog = FBits(d[k++]);
        if (in != NULL)
            in[R2PVS_IN_FOG * 4] = v->fog;
    }
    k += Colour((f0 >> R_VTX_COLOR_0_SHIFT) & 3, d + k, v->col);
    k += Colour((f0 >> (R_VTX_COLOR_0_SHIFT + 2)) & 3, d + k, v->col1);
    if (in != NULL)
    {
        memcpy(in + R2PVS_IN_COLOR0 * 4, v->col, 4 * sizeof(float));
        memcpy(in + R2PVS_IN_COLOR1 * 4, v->col1, 4 * sizeof(float));
    }
    for (u = 0; u < 6; u++)
    {
        n = (f1 >> (3 * u)) & 7;
        if (n > 4)
            n = 0;
        if (n >= 1) v->st[u][0] = FBits(d[k]);
        if (n >= 2) v->st[u][1] = FBits(d[k + 1]);
        if (n >= 3) v->st[u][2] = FBits(d[k + 2]);
        if (n >= 4) v->st[u][3] = FBits(d[k + 3]);
        if (in != NULL)
            for (j = 0; j < n; j++)
                in[(R2PVS_IN_TEX0 + u) * 4 + j] = FBits(d[k + j]);
        k += n;
    }
    v->ok = 1;
}

/* Clip space -> window space (or window space as given without TCL). */
static void ToWindow(struct Sim *s, struct V *v)
{
    ULONG vte = REG(s, R_SE_VTE_CNTL);
    float iw;

    if (REG(s, R_SE_VAP_CNTL) & R_VAP_TCL_ENABLE)
    {
        iw = 1.0f / v->w;
        v->x *= iw;
        v->y *= iw;
        v->z *= iw;
        v->w = iw;              /* keep 1/w for perspective-correct texturing */
    }
    else
        v->w = 1.0f;
    if (vte & R_VPORT_X_SCALE_ENA)  v->x *= FBits(REG(s, R_SE_VPORT_XSCALE));
    if (vte & R_VPORT_X_OFFSET_ENA) v->x += FBits(REG(s, R_SE_VPORT_XOFFSET));
    if (vte & R_VPORT_Y_SCALE_ENA)  v->y *= FBits(REG(s, R_SE_VPORT_YSCALE));
    if (vte & R_VPORT_Y_OFFSET_ENA) v->y += FBits(REG(s, R_SE_VPORT_YOFFSET));
    if (vte & R_VPORT_Z_SCALE_ENA)  v->z *= FBits(REG(s, R_SE_VPORT_ZSCALE));
    if (vte & R_VPORT_Z_OFFSET_ENA) v->z += FBits(REG(s, R_SE_VPORT_ZOFFSET));
}

/* The TCL's texture coordinate generation, the linear inputs (2026-11-29;
 * Mesa r200_texstate.c r200_validate_texgen, r200_need_dis_texgen). Per
 * unit with TEX_PROC_CTL_0 bit u: the input vector from TEX_PROC_CTL_1's
 * nibble -- a coordinate set, 8 the object position, 9 the eye position
 * (MATRIX_0_MV) -- but each component whose TEX_PROC_CTL_2 bit is set
 * from the vertex's own coordinates (the set TEX_PROC_CTL_3 names; r 0,
 * q 1 where it has none); then through the unit's matrix when
 * TEX_PROC_CTL_0 bit 8 + u (MATRIX_3_TEX0 + 4 u, four rows). Nothing is
 * divided here: what leaves the TCL is TexOut's, who divides is Unit's.
 * The sphere, normal and reflection inputs are not modelled (TclOutputs
 * counts them). */
static void TexGen(struct Sim *s, struct V *v)
{
    ULONG ctl0 = REG(s, R_SE_TCL_TEX_PROC_CTL_0);
    ULONG ctl1 = REG(s, R_SE_TCL_TEX_PROC_CTL_1);
    ULONG ctl2 = REG(s, R_SE_TCL_TEX_PROC_CTL_2);
    ULONG ctl3 = REG(s, R_SE_TCL_TEX_PROC_CTL_3);
    float src[6][4], gin[4], in[4], out[4];
    const float *m;
    ULONG u, k, input, set, sel;

    for (u = 0; u < 6; u++)
    {
        src[u][0] = v->st[u][0];
        src[u][1] = v->st[u][1];
        src[u][2] = v->st[u][2];
        src[u][3] = v->st[u][3];
    }
    for (u = 0; u < 6; u++)
    {
        if (!(ctl0 & (1UL << u)))
            continue;
        input = (ctl1 >> (4 * u)) & 0xf;
        set = (ctl3 >> (4 * u)) & 0xf;
        if (set > 5)
            set = u;
        if (input == 8)
        {
            gin[0] = v->x; gin[1] = v->y; gin[2] = v->z; gin[3] = v->w;
        }
        else if (input == 9)
        {
            m = &s->vec[(FF_COPY + R_VS_MATRIX_0_MV) * 4];
            for (k = 0; k < 4; k++)
                gin[k] = m[k * 4 + 0] * v->x + m[k * 4 + 1] * v->y + m[k * 4 + 2] * v->z + m[k * 4 + 3] * v->w;
        }
        else if (input <= 5)
        {
            for (k = 0; k < 4; k++)
                gin[k] = src[input][k];
        }
        else
            continue;
        sel = (ctl2 >> (4 * u)) & 0xf;
        for (k = 0; k < 4; k++)
            in[k] = (sel & (1UL << k)) ? src[set][k] : gin[k];
        if (ctl0 & (0x100UL << u))
        {
            m = &s->vec[(FF_COPY + R_VS_MATRIX_3_TEX0 + 4 * u) * 4];
            for (k = 0; k < 4; k++)
                out[k] = m[k * 4 + 0] * in[0] + m[k * 4 + 1] * in[1] + m[k * 4 + 2] * in[2] + m[k * 4 + 3] * in[3];
        }
        else
            for (k = 0; k < 4; k++)
                out[k] = in[k];
        for (k = 0; k < 4; k++)
            v->st[u][k] = out[k];
    }
}

/* What of a vertex's coordinates leaves the TCL (2026-12-28): the components
 * SE_TCL_OUTPUT_VTX_FMT_1 gives the set, three bits a set. With two of them
 * the third the rasteriser gets is 1 for q and 0 for r, with three q is 1.
 * MEASURED on the card (GLBench state.envmat.q on Hamiller, 0.77): a matrix
 * with q' = 0.6 or 1 + t behind two components showed s' and t' undivided. Up to
 * then this file divided in the TCL, whatever the format said, and showed
 * what the card does not. Mesa gives every set four (r200_texstate.c). A
 * set with none: Mesa's r200_tcl.c says the chip hangs when it is sampled
 * (Point counts that for sprites); zeros here. */
static void TexOut(struct Sim *s, struct V *v)
{
    ULONG fmt = REG(s, R_SE_TCL_OUTPUT_VTX_FMT_1);
    ULONG u, k, n;

    for (u = 0; u < 6; u++)
    {
        n = (fmt >> (3 * u)) & 7;
        for (k = n; k < 4; k++)
            v->st[u][k] = (k == 3) ? 1.0f : 0.0f;
    }
}

static void Transform(struct Sim *s, struct V *v)
{
    float x = v->x, y = v->y, z = v->z, w = v->w;
    const float *m = &s->vec[(FF_COPY + R_VS_MATRIX_2_MVP) * 4];   /* four rows */

    if (!(REG(s, R_SE_VAP_CNTL) & R_VAP_TCL_ENABLE))
        return;
    TexGen(s, v);
    v->x = m[0] * x + m[1] * y + m[2] * z + m[3] * w;
    v->y = m[4] * x + m[5] * y + m[6] * z + m[7] * w;
    v->z = m[8] * x + m[9] * y + m[10] * z + m[11] * w;
    v->w = m[12] * x + m[13] * y + m[14] * z + m[15] * w;
}

/* --- The programmable vertex stream (PVS) ---------------------------------------
 *
 * The encoding is src/r200/r2pvs.h's (Mesa r200_vertprog.c/h); what each
 * operation computes is Mesa's translation read backwards, the R300's PVS
 * (whose opcodes the R200 shares: Mesa) and, for the "DX" math ops, the
 * Direct3D 8 vs.1.1 definitions they are named after. Single precision as
 * the rest of the sim, no fused multiply-add (-ffp-contract=off).
 *
 * Memory: the TCL vector memory as written (Sim.vecraw). Instruction i at
 * PVS_PROG0 + i (i < 64) or PVS_PROG1 + i - 64; the run goes from
 * VAP_PVS_CNTL_1's PROGRAM_START to PROGRAM_END inclusive (10-bit fields
 * read; both must lie in 0..127, START <= END). Parameter p, as the program
 * names it (plus A0.x when relative): ASSUMED p < VAP_PVS_CNTL_2's
 * PARAM_COUNT, and the vector read is parameter PARAM_OFFSET + p, at
 * PVS_PARAM0 + e (e < 96) or PVS_PARAM1 + e - 96 (16-bit fields read).
 * Mesa always sends offset 0, count = the parameters used, so offset and
 * count are not read from Mesa: a reasonable reading of the names.
 *
 * Inputs: 16 registers, R2PVS_IN_* (Unpack fills them); 4, 5 and 12..14
 * (generic attributes, not in v1) are a fault. Temporaries: 12, unwritten
 * at the start of each vertex; reading a component not yet written is a
 * fault (the card would show the previous vertex's). Outputs start as
 * (0, 0, 0, 1).
 *
 * Sources (dwords 1..3): class bits 0..3, bit 4 relative addressing (Mesa
 * t_src: RelAddr << 4; R2PVS_UNUSED(prev) keeps bits 4.. of the previous
 * source and sets class 9 in bits 0..3), index bits 5..12, selectors,
 * negates. Only the operands an operation reads (1, 2 or 3, by opcode)
 * are decoded: a slot of class NONE there is "not read" -- its index,
 * selectors and relative bit are never looked at, it takes no read port.
 * NONE in an operand the operation needs is a fault (SIM_PVS_E_SRC).
 * Read ports (Mesa: CMP_SRCS, MAD_2): an instruction reading two
 * different parameter vectors, or two different attributes, or a MAD
 * reading three different temporaries is a fault (Mesa moves one source
 * to a temporary first; MAD_2 is the two-clock MAD for the last case). The
 * value is computed as meant even then.
 *
 * Operations (s0..s2 after selectors and negates; "scalar" = s0.x, the
 * component Mesa's t_src_scalar replicates, result in all four):
 *   DOT    s0.x*s1.x + s0.y*s1.y + s0.z*s1.z + s0.w*s1.w, summed left to
 *          right as the fixed-function Transform does (DP3 = a source W
 *          selecting ZERO: Mesa); all four components
 *   MUL ADD MAD MAD_2   per component, MAD = (s0*s1 rounded) + s2
 *   DST    (1, s0.y*s1.y, s0.z, s1.w)
 *   FRC    s0 - floor(s0)
 *   MAX    s0 >= s1 ? s0 : s1;  MIN  s0 < s1 ? s0 : s1
 *   SGE    s0 >= s1 ? 1 : 0;    SLT  s0 < s1 ? 1 : 0
 *   ARL    floor(s0) per component, into the address register (class
 *          ADDR, index 0); a relative source adds A0.x
 *   EXP    D3D expp: (2^floor(x), x - floor(x), 2^x, 1)
 *   LOG    D3D logp on |x|: (exponent, mantissa in [1, 2), log2|x|, 1);
 *          x = 0: (-inf, 1, -inf, 1)
 *   EXP_E  e^x (Mesa's fog: EXP_E of -density * z)
 *   LIT    D3D lit on s0 as given (Mesa feeds the R200's LIT a plain
 *          source, unlike the R300's three permuted ones): (1, x > 0 ? x
 *          : 0, x > 0 && y > 0 ? y^w : 0, 1), w clamped to +-127.9961
 *   POW    |s0.x| ^ s0.z (Mesa: "first scalar in slot x, 2nd in slot z")
 *   RCP    1 / x; x = +-0: +inf (D3D rcp)
 *   RSQ    1 / sqrt(|x|); x = +-0: +inf (D3D rsq)
 *   EX2    2^x;  LG2  log2|x| (-inf at 0)
 * EXP, LOG, EXP_E, POW, EX2, LG2, RSQ are libm's results rounded once to
 * single precision; the card's are approximations (D3D allows the partial
 * precision z of EXP/LOG, about 10 bits) -- tests on the card compare
 * those with a tolerance.
 *
 * Destinations: TMP 0..11, ADDR 0 (ARL only, and ARL only there), POS 0,
 * COLOR 0..1, TEXC 0..5, FOGC 0, POINTSIZE 0; masked per component. POS_END
 * is the index of the last instruction writing the position (Mesa's
 * pos_end): the position is taken as it stands after it, so a later write
 * is a fault and dropped (a POS_END past the last write is legal). A
 * program must write all four components of the position.
 *
 * Into the pipeline (PvsVertex): the position as clip coordinates for the
 * existing clipping, culling and viewport; colours 0/1, texture
 * coordinates 0..5, fog and point size from the program where
 * SE_TCL_OUTPUT_VTX_COMP_SEL selects them, else the vertex's own values
 * pass through -- the fixed-function model (TclOutputs), ASSUMED to hold
 * with a program too. Colours are clamped to [0, 1] (GL's rule; the
 * interpolators are fixed point). A texture coordinate goes on whole, q
 * included, as far as the output format lets it (TexOut). An output
 * COMP_SEL selects that the program never wrote is a fault.
 */

#define PVS_ADDR_REL    0x10UL          /* a source's relative-address bit (Mesa) */

struct Pvs
{
    const ULONG *mem;                   /* the vector memory as dwords */
    ULONG poff;                         /* VAP_PVS_CNTL_2 */
    ULONG pcount;
    ULONG pos_end;                      /* VAP_PVS_CNTL_1 */
    const float *in;                    /* 16 x 4 */
    struct SimPvsResult *r;
    ULONG tmp_set[R2PVS_MAX_TEMPS];     /* components written this vertex */
    ULONG a0_set;
    ULONG at;                           /* the instruction running */
};

static const char *const PvsFaults[] = {
    "none", "opcode", "source", "destination", "unwritten temporary", "parameter",
    "read ports", "position after POS_END", "position incomplete", "output not written",
    "program range", "relative address", "input register"
};

static void PvsFault(struct Pvs *x, ULONG code)
{
    if (x->r->errors == 0)
    {
        x->r->first = code;
        x->r->first_at = x->at;
    }
    x->r->errors++;
}

/* The sources an operation reads; 0: an unknown one */
static int PvsOperands(ULONG op)
{
    switch (op)
    {
        case R2PVS_OP_DOT: case R2PVS_OP_MUL: case R2PVS_OP_ADD: case R2PVS_OP_DST:
        case R2PVS_OP_MAX: case R2PVS_OP_MIN: case R2PVS_OP_SGE: case R2PVS_OP_SLT:
            return 2;
        case R2PVS_OP_MAD: case R2PVS_OP_MAD_2:
            return 3;
        case R2PVS_OP_FRC: case R2PVS_OP_ARL: case R2PVS_OP_EXP: case R2PVS_OP_LOG:
        case R2PVS_OP_EXP_E: case R2PVS_OP_LIT: case R2PVS_OP_POW: case R2PVS_OP_RCP:
        case R2PVS_OP_RSQ: case R2PVS_OP_EX2: case R2PVS_OP_LG2:
            return 1;
    }
    return 0;
}

/* The input registers v1 programs may read (r2pvs.h R2PVS_IN_*) */
static int PvsInputDefined(ULONG idx)
{
    return idx <= R2PVS_IN_COLOR1 || (idx >= R2PVS_IN_TEX0 && idx <= R2PVS_IN_TEX0 + 5)
        || idx == R2PVS_IN_FOG;
}

static void PvsParam(struct Pvs *x, LONG p, float *reg)
{
    ULONG e;
    ULONG a;
    ULONG c;

    if (p < 0 || (ULONG) p >= x->pcount || x->poff + (ULONG) p >= R2PVS_MAX_PARAM)
    {
        PvsFault(x, SIM_PVS_E_PARAM);
        return;
    }
    e = x->poff + (ULONG) p;
    a = (e < R2PVS_BANK_PARAM) ? R2PVS_PARAM0 + e : R2PVS_PARAM1 + e - R2PVS_BANK_PARAM;
    for (c = 0; c < 4; c++)
        reg[c] = FBits(x->mem[a * 4 + c]);
}

/* One source (dword sw) after its selectors and negates into v */
static void PvsSrc(struct Pvs *x, ULONG sw, float *v)
{
    ULONG cls = sw & 15;
    ULONG idx = (sw & R2PVS_IN_INDEX_MASK) >> R2PVS_IN_INDEX_SHIFT;
    ULONG need = 0;
    ULONG c;
    ULONG sel;
    float reg[4];
    LONG p;

    reg[0] = reg[1] = reg[2] = reg[3] = 0.0f;
    for (c = 0; c < 4; c++)
    {
        sel = (sw >> (R2PVS_IN_X_SHIFT + 3 * c)) & R2PVS_SEL_MASK;
        if (sel <= R2PVS_SEL_W)
            need |= 1UL << sel;
        else if (sel > R2PVS_SEL_ONE)
            PvsFault(x, SIM_PVS_E_SRC);
    }
    if (sw & 0xe0000000UL)
        PvsFault(x, SIM_PVS_E_SRC);
    if ((sw & PVS_ADDR_REL) && cls != R2PVS_IN_CLASS_PARAM)
        PvsFault(x, SIM_PVS_E_RELADDR);
    switch (cls)
    {
        case R2PVS_IN_CLASS_TMP:
            if (idx >= R2PVS_MAX_TEMPS)
            {
                PvsFault(x, SIM_PVS_E_SRC);
                break;
            }
            if (need & ~x->tmp_set[idx])
                PvsFault(x, SIM_PVS_E_UNSET);
            memcpy(reg, x->r->tmp[idx], sizeof(reg));
            break;
        case R2PVS_IN_CLASS_ATTR:
            if (idx > 15 || !PvsInputDefined(idx))
            {
                PvsFault(x, SIM_PVS_E_INPUT);
                break;
            }
            memcpy(reg, x->in + idx * 4, sizeof(reg));
            break;
        case R2PVS_IN_CLASS_PARAM:
            p = (LONG) idx;
            if (sw & PVS_ADDR_REL)
            {
                if (!(x->a0_set & 1))
                    PvsFault(x, SIM_PVS_E_RELADDR);
                p += x->r->a0[0];
            }
            PvsParam(x, p, reg);
            break;
        default:
            PvsFault(x, SIM_PVS_E_SRC);         /* class NONE (or unknown) as an operand */
            break;
    }
    for (c = 0; c < 4; c++)
    {
        sel = (sw >> (R2PVS_IN_X_SHIFT + 3 * c)) & R2PVS_SEL_MASK;
        if (sel <= R2PVS_SEL_W)
            v[c] = reg[sel];
        else
            v[c] = (sel == R2PVS_SEL_ONE) ? 1.0f : 0.0f;
        if (sw & (R2PVS_IN_NEG_X << c))
            v[c] = -v[c];
    }
}

/* The read-port rules over the n sources an operation reads */
static void PvsPorts(struct Pvs *x, ULONG op, const ULONG *src, int n)
{
    const ULONG key = R2PVS_IN_INDEX_MASK | PVS_ADDR_REL;
    int i;
    int j;
    ULONG ci;

    for (i = 0; i < n; i++)
        for (j = i + 1; j < n; j++)
        {
            ci = src[i] & 15;
            if (ci != (src[j] & 15) || (ci != R2PVS_IN_CLASS_PARAM && ci != R2PVS_IN_CLASS_ATTR))
                continue;
            if ((src[i] & key) != (src[j] & key))
                PvsFault(x, SIM_PVS_E_PORTS);
        }
    if (op == R2PVS_OP_MAD && n == 3
        && (src[0] & 15) == R2PVS_IN_CLASS_TMP && (src[1] & 15) == R2PVS_IN_CLASS_TMP
        && (src[2] & 15) == R2PVS_IN_CLASS_TMP
        && (src[0] & key) != (src[1] & key) && (src[0] & key) != (src[2] & key)
        && (src[1] & key) != (src[2] & key))
        PvsFault(x, SIM_PVS_E_PORTS);
}

static void PvsWrite(struct Pvs *x, ULONG w0, ULONG op, const float *res)
{
    ULONG cls = w0 & R2PVS_OUT_CLASS_MASK;
    ULONG idx = (w0 & R2PVS_OUT_INDEX_MASK) >> R2PVS_OUT_INDEX_SHIFT;
    ULONG mask = (w0 >> 20) & 15;
    float *d = NULL;
    ULONG *set = NULL;
    ULONG c;
    ULONG slot = SIM_PVS_NOUT;

    if ((op == R2PVS_OP_ARL) != (cls == R2PVS_OUT_CLASS_ADDR))
    {
        PvsFault(x, SIM_PVS_E_DST);
        return;
    }
    switch (cls)
    {
        case R2PVS_OUT_CLASS_TMP:
            if (idx < R2PVS_MAX_TEMPS)
            {
                d = x->r->tmp[idx];
                set = &x->tmp_set[idx];
            }
            break;
        case R2PVS_OUT_CLASS_ADDR:
            if (idx != 0)
                break;
            for (c = 0; c < 4; c++)
                if (mask & (1UL << c))
                {
                    if (!(res[c] >= -32768.0f && res[c] <= 32767.0f))
                    {
                        PvsFault(x, SIM_PVS_E_DST);
                        x->r->a0[c] = 0;
                    }
                    else
                        x->r->a0[c] = (LONG) res[c];
                }
            x->a0_set |= mask;
            return;
        case R2PVS_OUT_CLASS_POS:
            if (idx == 0)
                slot = SIM_PVS_OUT_POS;
            if (idx == 0 && x->at > x->pos_end)
            {
                PvsFault(x, SIM_PVS_E_POS_END);
                return;
            }
            break;
        case R2PVS_OUT_CLASS_COLOR:
            if (idx < 2)
                slot = SIM_PVS_OUT_COLOR0 + idx;
            break;
        case R2PVS_OUT_CLASS_TEXC:
            if (idx < 6)
                slot = SIM_PVS_OUT_TEX0 + idx;
            break;
        case R2PVS_OUT_CLASS_FOGC:
            if (idx == 0)
                slot = SIM_PVS_OUT_FOG;
            break;
        case R2PVS_OUT_CLASS_POINTSIZE:
            if (idx == 0)
                slot = SIM_PVS_OUT_PSIZE;
            break;
    }
    if (slot < SIM_PVS_NOUT)
    {
        d = x->r->out[slot];
        set = &x->r->written[slot];
    }
    if (d == NULL)
    {
        PvsFault(x, SIM_PVS_E_DST);
        return;
    }
    for (c = 0; c < 4; c++)
        if (mask & (1UL << c))
            d[c] = res[c];
    *set |= mask;
}

/* x^y and the logarithms, in double, rounded once */
static float Exp2F(float v) { return (float) exp2((double) v); }
static float Log2F(float v) { return (float) log2((double) v); }

/* One vertex through the program in mem (the vector memory as dwords). */
static void PvsExec(const ULONG *mem, ULONG cntl1, ULONG cntl2, const float *in,
                    struct SimPvsResult *r)
{
    struct Pvs x;
    ULONG start = (cntl1 >> R2PVS_CNTL_1_PROGRAM_START_SHIFT) & 0x3ffUL;
    ULONG end = (cntl1 >> R2PVS_CNTL_1_PROGRAM_END_SHIFT) & 0x3ffUL;
    ULONG i, a, op, c, w[4];
    float s[3][4], res[4], t, v;
    int n, k, e;

    memset(r, 0, sizeof(*r));
    for (c = 0; c < SIM_PVS_NOUT; c++)
        r->out[c][3] = 1.0f;
    memset(&x, 0, sizeof(x));
    x.mem = mem;
    x.poff = (cntl2 >> R2PVS_CNTL_2_PARAM_OFFSET_SHIFT) & 0xffffUL;
    x.pcount = (cntl2 >> R2PVS_CNTL_2_PARAM_COUNT_SHIFT) & 0xffffUL;
    x.pos_end = (cntl1 >> R2PVS_CNTL_1_POS_END_SHIFT) & 0x3ffUL;
    x.in = in;
    x.r = r;
    x.at = start;
    if (start > end || end >= R2PVS_MAX_INST)
    {
        PvsFault(&x, SIM_PVS_E_RANGE);
        end = 0;
        start = 1;                      /* run nothing */
    }
    for (i = start; i <= end; i++)
    {
        x.at = i;
        a = (i < R2PVS_BANK_INST) ? R2PVS_PROG0 + i : R2PVS_PROG1 + i - R2PVS_BANK_INST;
        for (c = 0; c < 4; c++)
            w[c] = mem[a * 4 + c];
        op = w[0] & 0xffUL;
        n = PvsOperands(op);
        if (n == 0 || (w[0] & 0xff0c0000UL))
        {
            PvsFault(&x, SIM_PVS_E_OPCODE);
            continue;
        }
        PvsPorts(&x, op, w + 1, n);
        for (k = 0; k < n; k++)
            PvsSrc(&x, w[1 + k], s[k]);
        switch (op)
        {
            case R2PVS_OP_DOT:
                t = s[0][0] * s[1][0] + s[0][1] * s[1][1] + s[0][2] * s[1][2] + s[0][3] * s[1][3];
                res[0] = res[1] = res[2] = res[3] = t;
                break;
            case R2PVS_OP_MUL:
                for (c = 0; c < 4; c++) res[c] = s[0][c] * s[1][c];
                break;
            case R2PVS_OP_ADD:
                for (c = 0; c < 4; c++) res[c] = s[0][c] + s[1][c];
                break;
            case R2PVS_OP_MAD:
            case R2PVS_OP_MAD_2:
                for (c = 0; c < 4; c++)
                {
                    t = s[0][c] * s[1][c];
                    res[c] = t + s[2][c];
                }
                break;
            case R2PVS_OP_DST:
                res[0] = 1.0f;
                res[1] = s[0][1] * s[1][1];
                res[2] = s[0][2];
                res[3] = s[1][3];
                break;
            case R2PVS_OP_FRC:
                for (c = 0; c < 4; c++) res[c] = s[0][c] - (float) floor((double) s[0][c]);
                break;
            case R2PVS_OP_MAX:
                for (c = 0; c < 4; c++) res[c] = (s[0][c] >= s[1][c]) ? s[0][c] : s[1][c];
                break;
            case R2PVS_OP_MIN:
                for (c = 0; c < 4; c++) res[c] = (s[0][c] < s[1][c]) ? s[0][c] : s[1][c];
                break;
            case R2PVS_OP_SGE:
                for (c = 0; c < 4; c++) res[c] = (s[0][c] >= s[1][c]) ? 1.0f : 0.0f;
                break;
            case R2PVS_OP_SLT:
                for (c = 0; c < 4; c++) res[c] = (s[0][c] < s[1][c]) ? 1.0f : 0.0f;
                break;
            case R2PVS_OP_ARL:
                for (c = 0; c < 4; c++) res[c] = (float) floor((double) s[0][c]);
                break;
            case R2PVS_OP_EXP:
                t = (float) floor((double) s[0][0]);
                res[0] = Exp2F(t);
                res[1] = s[0][0] - t;
                res[2] = Exp2F(s[0][0]);
                res[3] = 1.0f;
                break;
            case R2PVS_OP_LOG:
                v = (float) fabs((double) s[0][0]);
                if (v == 0.0f)
                {
                    res[0] = res[2] = (float) -HUGE_VAL;
                    res[1] = 1.0f;
                }
                else
                {
                    t = (float) frexp((double) v, &e);  /* v = t * 2^e, t in [0.5, 1) */
                    res[0] = (float) (e - 1);
                    res[1] = t * 2.0f;
                    res[2] = Log2F(v);
                }
                res[3] = 1.0f;
                break;
            case R2PVS_OP_EXP_E:
                res[0] = res[1] = res[2] = res[3] = (float) exp((double) s[0][0]);
                break;
            case R2PVS_OP_LIT:
                t = s[0][3];
                if (t < -127.9961f) t = -127.9961f;
                if (t > 127.9961f) t = 127.9961f;
                res[0] = res[3] = 1.0f;
                res[1] = res[2] = 0.0f;
                if (s[0][0] > 0.0f)
                {
                    res[1] = s[0][0];
                    if (s[0][1] > 0.0f)
                        res[2] = (float) pow((double) s[0][1], (double) t);
                }
                break;
            case R2PVS_OP_POW:
                res[0] = res[1] = res[2] = res[3]
                    = (float) pow(fabs((double) s[0][0]), (double) s[0][2]);
                break;
            case R2PVS_OP_RCP:
                res[0] = res[1] = res[2] = res[3]
                    = (s[0][0] == 0.0f) ? (float) HUGE_VAL : 1.0f / s[0][0];
                break;
            case R2PVS_OP_RSQ:
                v = (float) fabs((double) s[0][0]);
                res[0] = res[1] = res[2] = res[3]
                    = (v == 0.0f) ? (float) HUGE_VAL : (float) (1.0 / sqrt((double) v));
                break;
            case R2PVS_OP_EX2:
                res[0] = res[1] = res[2] = res[3] = Exp2F(s[0][0]);
                break;
            default:    /* R2PVS_OP_LG2 */
                v = (float) fabs((double) s[0][0]);
                res[0] = res[1] = res[2] = res[3] = (v == 0.0f) ? (float) -HUGE_VAL : Log2F(v);
                break;
        }
        PvsWrite(&x, w[0], op, res);
    }
    if (r->written[SIM_PVS_OUT_POS] != 15)
        PvsFault(&x, SIM_PVS_E_NO_POS);
}

/* A vertex program is bound: SE_VAP_CNTL's program bit, with the TCL on */
static int PvsBound(const struct Sim *s)
{
    ULONG vap = REG(s, R_SE_VAP_CNTL);

    return (vap & R_VAP_TCL_ENABLE) && (vap & R2PVS_VAP_PROG_VTX_SHADER_ENABLE);
}

static float Clamp01(float c)
{
    return c < 0.0f ? 0.0f : (c > 1.0f ? 1.0f : c);
}

/* One unpacked vertex (in: its input registers) through the bound
 * program, its outputs into v (see above). */
static void PvsVertex(struct Sim *s, const float *in, struct V *v)
{
    struct SimPvsResult r;
    ULONG sel = REG(s, R_SE_TCL_OUTPUT_VTX_COMP_SEL);
    ULONG u, c;
    const float *t;
    int miss;

    PvsExec(s->vecraw, REG(s, R2PVS_VAP_PVS_CNTL_1), REG(s, R2PVS_VAP_PVS_CNTL_2), in, &r);
    miss = ((sel & R_OUTPUT_COLOR_0) && r.written[SIM_PVS_OUT_COLOR0] == 0)
        || ((sel & R_OUTPUT_COLOR_1) && r.written[SIM_PVS_OUT_COLOR0 + 1] == 0)
        || ((sel & SIM_OUTPUT_DISCRETE_FOG) && r.written[SIM_PVS_OUT_FOG] == 0)
        || ((sel & SIM_OUTPUT_PT_SIZE) && r.written[SIM_PVS_OUT_PSIZE] == 0);
    for (u = 0; u < 6; u++)
        if ((sel & (R_OUTPUT_TEX_0 << u))
            && (r.written[SIM_PVS_OUT_TEX0 + u] == 0
                || (((REG(s, R_SE_TCL_OUTPUT_VTX_FMT_1) >> (3 * u)) & 7) > 3    /* a q nobody wrote */
                    && !(r.written[SIM_PVS_OUT_TEX0 + u] & 8))))
            miss = 1;
    if (miss)
    {
        if (r.errors == 0)
        {
            r.first = SIM_PVS_E_OUTPUT;
            r.first_at = (REG(s, R2PVS_VAP_PVS_CNTL_1) >> R2PVS_CNTL_1_PROGRAM_END_SHIFT) & 0x3ffUL;
        }
        r.errors++;
    }
    s->pvs_vertices++;
    if (r.errors != 0)
    {
        if (s->pvs_errors == 0)
        {
            s->pvs_first = r.first;
            s->pvs_first_at = r.first_at;
        }
        s->pvs_errors += r.errors;
    }
    v->x = r.out[SIM_PVS_OUT_POS][0];
    v->y = r.out[SIM_PVS_OUT_POS][1];
    v->z = r.out[SIM_PVS_OUT_POS][2];
    v->w = r.out[SIM_PVS_OUT_POS][3];
    if (sel & R_OUTPUT_COLOR_0)
        for (c = 0; c < 4; c++)
            v->col[c] = Clamp01(r.out[SIM_PVS_OUT_COLOR0][c]);
    if (sel & R_OUTPUT_COLOR_1)
        for (c = 0; c < 4; c++)
            v->col1[c] = Clamp01(r.out[SIM_PVS_OUT_COLOR0 + 1][c]);
    for (u = 0; u < 6; u++)
    {
        if (!(sel & (R_OUTPUT_TEX_0 << u)))
            continue;
        t = r.out[SIM_PVS_OUT_TEX0 + u];
        for (c = 0; c < 4; c++)
            v->st[u][c] = t[c];
    }
    if (sel & SIM_OUTPUT_DISCRETE_FOG)
        v->fog = r.out[SIM_PVS_OUT_FOG][0];
    if (sel & SIM_OUTPUT_PT_SIZE)
        v->psize = r.out[SIM_PVS_OUT_PSIZE][0];
}

/* One vertex of the current format from dwords d: unpacked, then through
 * the bound vertex program or the fixed-function transform. */
static void Vertex(struct Sim *s, const ULONG *d, struct V *v)
{
    float in[16 * 4];

    if (PvsBound(s))
    {
        Unpack(s, d, v, in);
        PvsVertex(s, in, v);
    }
    else
    {
        Unpack(s, d, v, NULL);
        Transform(s, v);
    }
    if (REG(s, R_SE_VAP_CNTL) & R_VAP_TCL_ENABLE)
        TexOut(s, v);
}

/* --- Pixels ------------------------------------------------------------------------- */

static int Cmp(ULONG func, ULONG a, ULONG b)
{
    switch (func)       /* R200 order */
    {
        case 0: return 0;
        case 1: return a < b;
        case 2: return a <= b;
        case 3: return a == b;
        case 4: return a >= b;
        case 5: return a > b;
        case 6: return a != b;
    }
    return 1;
}

/* One coordinate to a texel index along an axis of n texels for a clamp
 * mode (TXFILTER's field): -1 = the border colour */
static LONG Wrap(float c, ULONG n, ULONG mode, int npot, int d3d)
{
    LONG i;
    LONG m;

    i = (LONG) (c * (float) n + (c < 0 ? -1.0f : 0.0f));
    if (npot)
        mode = 2;
    /* the D3D border mode: CLAMP_GL and CLAMP_BORDER read the border on
     * both sides (Mesa's GL_CLAMP_TO_BORDER). In the OGL mode CLAMP_BORDER
     * read it left only, the last texel right (MEASURED on the card,
     * GLSmoke13 T5, 2026-11-14) */
    if (d3d && (mode == 4 || mode == 6))
        return (i < 0 || i >= (LONG) n) ? -1 : i;
    if (mode == 4 && i >= (LONG) n)
        return (LONG) n - 1;
    switch (mode)
    {
        case 0:                         /* wrap */
            return i & ((LONG) n - 1);
        case 1:                         /* mirror */
            m = i & (2 * (LONG) n - 1);
            return (m < (LONG) n) ? m : 2 * (LONG) n - 1 - m;
        case 4:                         /* clamp to the border */
            if (i < 0 || i >= (LONG) n)
                return -1;
            return i;
    }
    return i < 0 ? 0 : (i >= (LONG) n ? (LONG) n - 1 : i);  /* clamp last, clamp GL */
}

/* a texel t of format fmt (TXFORMAT) as RGBA floats */
static void Decode(ULONG fmt, ULONG t, float *out)
{
    switch (fmt & R_TXFORMAT_FORMAT_MASK)
    {
        case 4:     /* RGB565 */
            out[0] = (float) ((t >> 11) & 31) / 31.0f;
            out[1] = (float) ((t >> 5) & 63) / 63.0f;
            out[2] = (float) (t & 31) / 31.0f;
            out[3] = 1.0f;
            break;
        case 5:     /* ARGB4444 */
            out[3] = (float) ((t >> 12) & 15) / 15.0f;
            out[0] = (float) ((t >> 8) & 15) / 15.0f;
            out[1] = (float) ((t >> 4) & 15) / 15.0f;
            out[2] = (float) (t & 15) / 15.0f;
            break;
        case 3:     /* ARGB1555 */
            out[3] = (t & 0x8000) ? 1.0f : 0.0f;
            out[0] = (float) ((t >> 10) & 31) / 31.0f;
            out[1] = (float) ((t >> 5) & 31) / 31.0f;
            out[2] = (float) (t & 31) / 31.0f;
            break;
        case 6:     /* ARGB8888 */
            out[3] = (fmt & R_TXFORMAT_ALPHA_IN_MAP) ? (float) ((t >> 24) & 255) / 255.0f : 1.0f;
            out[0] = (float) ((t >> 16) & 255) / 255.0f;
            out[1] = (float) ((t >> 8) & 255) / 255.0f;
            out[2] = (float) (t & 255) / 255.0f;
            break;
        case 1:     /* AI88 */
            out[0] = out[1] = out[2] = (float) (t & 255) / 255.0f;
            out[3] = (float) ((t >> 8) & 255) / 255.0f;
            break;
        default:    /* I8 */
            out[0] = out[1] = out[2] = (float) t / 255.0f;
            out[3] = (fmt & R_TXFORMAT_ALPHA_IN_MAP) ? out[0] : 1.0f;
            break;
    }
}

/* Unit u's texel at (sc, tc, rc); cube_kind: the coordinate kind the
 * unit's setup names is CUBIC_ENV (TXFORMAT_X's, or a first pass's
 * TXMULTI_CTL's) -- a cube map either way when TXFORMAT says so. */
static void Texel(struct Sim *s, ULONG u, float sc, float tc, float rc, int cube_kind, float *out)
{
    ULONG base = R_PP_TXFILTER_0 + u * R_PP_TXUNIT_STRIDE;
    ULONG filt = REG(s, base);
    ULONG fmt = REG(s, base + 4);
    ULONG fmtx = REG(s, base + 8);
    ULONG gpu = REG(s, R_PP_TXOFFSET_0 + u * R_PP_TXOFFSET_STRIDE) & R_TXO_OFFSET_MASK;
    ULONG w, h, pitch, cpp, t, l, lv, face, bc;
    LONG xi, yi;
    float ax, ay, az, ma, fs, ft;

    switch (fmt & R_TXFORMAT_FORMAT_MASK)
    {
        case 0: cpp = 1; break;
        case 1: case 3: case 4: case 5: cpp = 2; break;
        case 6: cpp = 4; break;
        default: cpp = 0; break;
    }
    if (cpp == 0)
    {
        s->unsupported++;
        out[0] = out[1] = out[2] = out[3] = 1.0f;
        return;
    }
    if ((fmt & (1UL << 30)) || cube_kind)
    {
        /* a cube map (GL 1.3 table 3.19): the major axis picks the face,
         * faces 1..5 at PP_CUBIC_OFFSET_Fn */
        ax = sc < 0 ? -sc : sc;
        ay = tc < 0 ? -tc : tc;
        az = rc < 0 ? -rc : rc;
        if (ax >= ay && ax >= az)
        {
            face = sc >= 0 ? 0 : 1;
            ma = ax;
            fs = sc >= 0 ? -rc : rc;
            ft = -tc;
        }
        else if (ay >= az)
        {
            face = tc >= 0 ? 2 : 3;
            ma = ay;
            fs = sc;
            ft = tc >= 0 ? rc : -rc;
        }
        else
        {
            face = rc >= 0 ? 4 : 5;
            ma = az;
            fs = rc >= 0 ? sc : -sc;
            ft = -tc;
        }
        if (ma == 0.0f)
            ma = 1.0f;
        sc = (fs / ma + 1.0f) * 0.5f;
        tc = (ft / ma + 1.0f) * 0.5f;
        if (face != 0)
            gpu = REG(s, R_PP_CUBIC_OFFSET_F1_0 + u * R_PP_TXOFFSET_STRIDE + 4 * (face - 1))
                & R_TXO_OFFSET_MASK;
    }
    if (fmt & R_TXFORMAT_NON_POWER2)
    {
        w = (REG(s, base + 0xc) & 0x7ff) + 1;
        h = ((REG(s, base + 0xc) >> 16) & 0x7ff) + 1;
        pitch = REG(s, base + 0x10) + 32;
    }
    else
    {
        w = 1UL << ((fmt >> R_TXFORMAT_WIDTH_SHIFT) & 15);
        h = 1UL << ((fmt >> R_TXFORMAT_HEIGHT_SHIFT) & 15);
        pitch = (w * cpp + 31) & ~31UL;
        /* the sim samples level 0, or TXFORMAT_X's lowest allowed level */
        lv = (fmtx & R_MIN_MIP_LEVEL_MASK) >> R_MIN_MIP_LEVEL_SHIFT;
        for (l = 0; l < lv; l++)
        {
            gpu += pitch * h;
            if (w > 1) w >>= 1;
            if (h > 1) h >>= 1;
            pitch = (w * cpp + 31) & ~31UL;
        }
    }
    xi = Wrap(sc, w, (filt >> R_CLAMP_S_SHIFT) & 7, (fmt & R_TXFORMAT_NON_POWER2) != 0,
              (filt & R_BORDER_MODE_D3D) != 0);
    yi = Wrap(tc, h, (filt >> R_CLAMP_T_SHIFT) & 7, (fmt & R_TXFORMAT_NON_POWER2) != 0,
              (filt & R_BORDER_MODE_D3D) != 0);
    if (xi < 0 || yi < 0)
    {
        bc = REG(s, R_PP_BORDER_COLOR_0 + u * R_PP_TXUNIT_STRIDE);     /* A R G B */
        out[3] = (float) ((bc >> 24) & 255) / 255.0f;
        out[0] = (float) ((bc >> 16) & 255) / 255.0f;
        out[1] = (float) ((bc >> 8) & 255) / 255.0f;
        out[2] = (float) (bc & 255) / 255.0f;
        return;
    }
    if (s->bilinear && (fmt & R_TXFORMAT_NON_POWER2) && (filt & (R_MIN_FILTER_LINEAR | R_MAG_FILTER_LINEAR)))
    {
        /* bilinear, clamped to the last texel (an NPOT texture is) */
        float fx, fy, wx, wy, q[4][4];
        LONG x0, y0, x1, y1;
        int k;

        fx = sc * (float) w - 0.5f;
        fy = tc * (float) h - 0.5f;
        x0 = (LONG) (fx < 0 ? fx - 1.0f : fx);
        y0 = (LONG) (fy < 0 ? fy - 1.0f : fy);
        wx = fx - (float) x0;
        wy = fy - (float) y0;
        x1 = x0 + 1;
        y1 = y0 + 1;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > (LONG) w - 1) x1 = (LONG) w - 1;
        if (y1 > (LONG) h - 1) y1 = (LONG) h - 1;
        if (x0 > (LONG) w - 1) x0 = (LONG) w - 1;
        if (y0 > (LONG) h - 1) y0 = (LONG) h - 1;
        Decode(fmt, Rd(s, gpu + (ULONG) y0 * pitch + (ULONG) x0 * cpp, cpp), q[0]);
        Decode(fmt, Rd(s, gpu + (ULONG) y0 * pitch + (ULONG) x1 * cpp, cpp), q[1]);
        Decode(fmt, Rd(s, gpu + (ULONG) y1 * pitch + (ULONG) x0 * cpp, cpp), q[2]);
        Decode(fmt, Rd(s, gpu + (ULONG) y1 * pitch + (ULONG) x1 * cpp, cpp), q[3]);
        for (k = 0; k < 4; k++)
            out[k] = (q[0][k] * (1.0f - wx) + q[1][k] * wx) * (1.0f - wy)
                   + (q[2][k] * (1.0f - wx) + q[3][k] * wx) * wy;
        return;
    }
    t = Rd(s, gpu + (ULONG) yi * pitch + (ULONG) xi * cpp, cpp);
    Decode(fmt, t, out);
}

/* --- The pixel pipeline -----------------------------------------------------------
 *
 * The encoding is src/r200/r2afs.h's (Mesa r200_reg.h); what the fields
 * mean is Mesa's r200_fragshader.c read backwards (how ATI_fragment_shader
 * sets them) and the ATI_fragment_shader specification (what each
 * operation computes). RadeonGL's fixed-function GL_COMBINE use (tex13.c,
 * hwvalid.h, compat.c) is the one-pass case of the same model.
 *
 * Precision: single-precision floats throughout, as the combiner model
 * always was -- no rounding between instructions or passes, no fused
 * multiply-add (-ffp-contract=off). Inputs arrive as fractions of their
 * formats rounded to float (a texel byte b as b / 255.0f, PP_TFACTOR the
 * same, the interpolated colours as the rasteriser computes them); the
 * colour buffer rounds at the end (Frag: x * 255 + 0.5, or 31 / 63 for
 * 565). The card computes in fixed point of a precision nobody documents
 * (CLAMP_8_8 names the range, [-8, 8]); its results can differ from these
 * in the last bit of a byte -- card tests compare with a tolerance of one.
 *
 * Passes. Without PP_CNTL's MULTI_PASS_ENABLE one pass: R0..R5 start at
 * zero; each unit n with PP_CNTL's TEX_n_ENABLE writes Rn (below), then
 * the combiner slots 0..7 run in order, slot k (k < 7) enabled by
 * TEX_BLEND_k_ENABLE (bit 12 + k), slot 7 by TEX_BLEND_7_ENABLE (bit 11:
 * Mesa's "0xff << (TEX_BLEND_0_ENABLE_SHIFT - 1)" for eight instructions).
 * With MULTI_PASS_ENABLE two: the first pass's units are PP_CNTL_X's
 * PPX_TEX_n (coordinate set, kind and lookup from PP_TXMULTI_CTL_n's PASS1
 * fields), its slots 8..15 (PPX_PFS_INST_k enables slot 8 + k); then R0..R5
 * are kept as Sim_Shade's pass1 and the second pass starts from zeros
 * again: ATI_fragment_shader leaves every register the second pass's
 * setup does not write undefined ("to preserve the contents of a register
 * from the first pass to the second, there must be a PassTexCoordATI
 * instruction in the setup for the second pass that assigns that register
 * to itself"), and the sim makes undefined zero, so that a shader relying
 * on it shows. The second pass's units are PP_CNTL's TEX_n, its slots
 * 0..7 as in one pass. The fragment's colour is R0 at the end.
 *
 * A unit's coordinates: an interpolated set (ST_ROUTE: TXFORMAT's, or a
 * first pass's PASS1_ST_ROUTE) as (s, t, third) -- the third r when
 * RE_CNTL's STQn_D3D bit for that set is on, else q, which the sim always
 * takes as 1 (it keeps no fourth coordinate; as before) -- or, in the
 * second pass with PP_TXMULTI_CTL_n's PASS2_COORDS_REG = 2 + k, first-pass
 * register Rk's red, green and blue (the dependent read; ATI_fragment_
 * shader passes only "the first 3 components"). PP_CNTL_X's
 * PPX_OUTPUT_REG_k must be on for that: Mesa sets it exactly then; without
 * it the sim reads zeros and counts the draw unsupported. The coordinate
 * kind (TEXCOORD_*, TXFORMAT_X's or PASS1_TEXCOORD) then makes three
 * values c:
 *   NONPROJ    (s, t, third) -- passed on: (s, t, 0), the third lost (Mesa:
 *              "When passing coords, need R200_TEXCOORD_VOLUME, otherwise
 *              loose a coord")
 *   VOLUME     (s, t, third) (STR and STQ pass-through)
 *   PROJ       (s / third, t / third, 1 / third) (the _DR / _DQ swizzles,
 *              the spec's table 3.20); third = 0: (0, 0, 0), the sim's
 *              choice
 *   ZERO       (0, 0, 0)
 *   CUBIC_ENV  (s, t, third) into the cube map lookup
 *   DEPTH, 1D, 1D_PROJ: not modelled (unsupported; as NONPROJ)
 * and the unit samples its texture at c (VOLUME sampling -- a 3D texture
 * -- is not modelled: unsupported, sampled as 2D), or, with LOOKUP_DISABLE
 * (TXFORMAT's, or PASS1_TXFORMAT_LOOKUP_DISABLE), writes c itself as red,
 * green, blue, clamped to the registers' [-8, 8] (NaN: 0), alpha 0 (the
 * spec: undefined).
 *
 * A combiner slot k: PP_TXCBLEND_k / CBLEND2_k (the colour half) and
 * PP_TXABLEND_k / ABLEND2_k (the alpha half), both read from the registers
 * as they stand before the slot, written after it (the spec: "the result
 * of the color instruction cannot affect the source arguments of the
 * alpha instruction").
 *   Sources (5-bit codes; a colour argument's odd code is that source's
 *   alpha in red, green and blue, an alpha argument's odd code its blue):
 *   0 zero, 4/5 the primary colour, 6/7 the secondary colour, 8/9
 *   PP_TFACTOR_n with n the half's TFACTOR_SEL, 26/27 PP_TFACTOR_m with m
 *   its TFACTOR1_SEL (Mesa: the second distinct constant of an
 *   instruction), 10 + 2k / 11 + 2k register Rk. 1, the CURRENT codes 2/3
 *   ("guess" in Mesa), 22..25 and 28..31: unsupported, read as zero.
 *   Replication (the half's REPL_ARG_x): colour 1 red, 2 green, 3 blue of
 *   an even (colour) source into all three; alpha (Mesa sets it only with
 *   the odd source) 1 red, 2 green, else blue. REPL on a colour argument's
 *   alpha source or an alpha argument's alpha source changes nothing.
 *   Modifiers (COMP, BIAS, SCALE, NEG of each argument): 1 - x, x - 0.5,
 *   2x, -x, in that order (the spec's "COMP, BIAS, SCALE, then NEGATE";
 *   Mesa's GL_ONE = zero complemented).
 *   Colour operations, per channel unless said:
 *     MADD (0)        A * B + C
 *     CND0 (2)        C >= 0 ? A : B       (Mesa: GL_CND0 args 1, 2, 3 = A, B, C)
 *     LERP (3)        A * (1 - C) + B * C  (Mesa: GL_LERP's a1 = C, a3 = A)
 *     DOT3 (4)        A.r B.r + A.g B.g + A.b B.b, plus C per channel (Mesa
 *                     leaves C zero; as the fixed-function model had it)
 *     DOT4 (5)        DOT3 + A.a B.a, where A.a and B.a are the ALPHA half's
 *                     arguments A and B (Mesa: "the hardware apparently does
 *                     R1*R2 + G1*G2 + B1*B2 + A3*A4"), plus C per channel
 *     CONDITIONAL (6) C > 0.5 ? A : B      (Mesa: GL_CND)
 *     DOT2_ADD (7)    A.r B.r + A.g B.g + C.b into all three
 *     1: unsupported, as MADD.
 *   Alpha operations: MADD, CND0, LERP, CONDITIONAL as above on the alpha
 *   arguments; the other codes unsupported, as MADD. ABLEND2's DOT_ALPHA
 *   with a dot colour operation (DOT3, DOT4, DOT2_ADD): the alpha result
 *   is the colour result -- after the COLOUR half's scale and clamp: the
 *   spec's "the result of the color instruction will simply be placed in
 *   the alpha <dst>", Mesa's "dstmod is ignored". DOT_ALPHA with another
 *   colour operation: unsupported, the alpha half's own operation.
 *   Then each half: SCALE 1x 2x 4x 8x (0..3), 1/2 1/4 1/8 (5..7; 4
 *   unsupported, 1x); CLAMP 0..1 (1), -8..8 (2, "CLAMP_8_8"), none (0,
 *   WRAP: not modelled as a wrap -- neither Mesa nor RadeonGL uses it; 3
 *   unsupported). OUTPUT_REG 1..6 writes R0..R5 (0 nothing, 7
 *   unsupported); the colour half writes the channels its OUTPUT_MASK does
 *   not inhibit (bit 22 red, 21 green, 20 blue: Mesa's MASK_* values).
 *   OUTPUT_ROTATE and bits r2afs.h does not name: unsupported (counted
 *   once per slot and fragment).
 */

/* CBLEND / ABLEND bits r2afs.h does not name; CBLEND2, ABLEND2 the same */
#define SLOT_BLEND_UNKNOWN   0x80008000UL
#define SLOT_CBLEND2_UNKNOWN 0x0088c888UL
#define SLOT_ABLEND2_UNKNOWN 0x03e8c888UL

/* PP_TFACTOR_n as floats (A R G B bytes) */
static void Tfactor(const struct Sim *s, ULONG n, float *tf)
{
    ULONG v = REG(s, R_PP_TFACTOR_0 + R_PP_TFACTOR_STRIDE * (n & 7));

    tf[3] = (float) ((v >> 24) & 255) / 255.0f;
    tf[0] = (float) ((v >> 16) & 255) / 255.0f;
    tf[1] = (float) ((v >> 8) & 255) / 255.0f;
    tf[2] = (float) (v & 255) / 255.0f;
}

/* The inputs a combiner half reads besides R0..R5 */
struct PixSrc
{
    const float *diff;          /* the primary colour */
    const float *spec;          /* the secondary colour */
    float tf[4];                /* PP_TFACTOR[TFACTOR_SEL] */
    float tf1[4];               /* PP_TFACTOR[TFACTOR1_SEL] */
};

/* The four components of the source an argument code names */
static const float *Source(struct Sim *s, ULONG code, const struct PixSrc *ps, float r[6][4])
{
    static const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    ULONG k = code >> 1;

    if (code == 0)
        return zero;
    if (k == 2)
        return ps->diff;
    if (k == 3)
        return ps->spec;
    if (k == 4)
        return ps->tf;
    if (k >= 5 && k <= 10)
        return r[k - 5];
    if (k == 13)
        return ps->tf1;
    s->unsupported++;
    return zero;
}

/* An argument's modifiers (which = 0 A, 1 B, 2 C): complement, bias,
 * scale by 2, negate, in that order (TXC/TXA bits 16 + 4 which ..) */
static float Mod(float v, ULONG bits, int which)
{
    ULONG m = bits >> (16 + 4 * which);

    if (m & 1) v = 1.0f - v;
    if (m & 2) v = v - 0.5f;
    if (m & 4) v = v * 2.0f;
    if (m & 8) v = -v;
    return v;
}

/* Colour argument `which` of the slot's colour half: three channels */
static void ArgRgb(struct Sim *s, ULONG cb, ULONG cb2, int which, const struct PixSrc *ps,
                   float r[6][4], float *v)
{
    ULONG code = (cb >> (5 * which)) & 31;
    ULONG repl = (cb2 >> (R200_TXC_REPL_ARG_A_SHIFT + 2 * which)) & 3;
    const float *src = Source(s, code, ps, r);
    int ch;

    for (ch = 0; ch < 3; ch++)
    {
        if (code & 1)
            v[ch] = src[3];
        else
            v[ch] = src[repl != R200_TXC_REPL_NORMAL ? (int) repl - 1 : ch];
        v[ch] = Mod(v[ch], cb, which);
    }
}

/* Alpha argument `which` of the slot's alpha half */
static float ArgAlpha(struct Sim *s, ULONG ab, ULONG ab2, int which, const struct PixSrc *ps,
                      float r[6][4])
{
    ULONG code = (ab >> (5 * which)) & 31;
    ULONG repl = (ab2 >> (R200_TXA_REPL_ARG_A_SHIFT + 2 * which)) & 3;
    const float *src = Source(s, code, ps, r);
    float v;

    if (code & 1)
        v = src[repl == R200_TXA_REPL_RED ? 0 : (repl == R200_TXA_REPL_GREEN ? 1 : 2)];
    else
        v = src[3];
    return Mod(v, ab, which);
}

/* A half's destination scale and clamp (CBLEND2 / ABLEND2) */
static float Scale(float v, ULONG bits2)
{
    switch ((bits2 >> 8) & 7)
    {
        case 1: v *= 2.0f; break;
        case 2: v *= 4.0f; break;
        case 3: v *= 8.0f; break;
        case 5: v *= 0.5f; break;
        case 6: v *= 0.25f; break;
        case 7: v *= 0.125f; break;
    }
    if (((bits2 >> 12) & 3) == 1)
        v = v < 0 ? 0 : (v > 1 ? 1 : v);
    else if (((bits2 >> 12) & 3) == 2)
        v = v < -8 ? -8 : (v > 8 ? 8 : v);
    return v;
}

/* The per-channel operations (colour and alpha share their codes) */
static float Op(ULONG op, float a, float b, float c)
{
    switch (op)
    {
        case 2: return c >= 0.0f ? a : b;               /* CND0 */
        case 3: return a * (1.0f - c) + b * c;          /* LERP */
        case 6: return c > 0.5f ? a : b;                /* CONDITIONAL (GL_CND) */
    }
    return a * b + c;                                   /* MADD */
}

static int DotOp(ULONG op)
{
    return op == 4 || op == 5 || op == 7;               /* DOT3, DOT4, DOT2_ADD */
}

/* Combiner slot k (0..15) on the registers r */
static void Slot(struct Sim *s, ULONG k, const float *diff, const float *spec, float r[6][4])
{
    ULONG base = R_PP_TXCBLEND_0 + k * R_PP_TXBLEND_STRIDE;
    ULONG cb = REG(s, base);
    ULONG cb2 = REG(s, base + 4);
    ULONG ab = REG(s, base + 8);
    ULONG ab2 = REG(s, base + 12);
    ULONG cop = (cb >> 28) & 7;
    ULONG aop = (ab >> 28) & 7;
    ULONG reg, mask;
    struct PixSrc cs, as;
    float a[3], b[3], c[3], res[3], aa, ba, ca, ra, dot;
    int ch;

    if ((cb & SLOT_BLEND_UNKNOWN) || (ab & SLOT_BLEND_UNKNOWN)
        || (cb2 & SLOT_CBLEND2_UNKNOWN) || (ab2 & SLOT_ABLEND2_UNKNOWN)
        || (cb2 & (3UL << 24))                                  /* OUTPUT_ROTATE */
        || cop == 1 || (aop != 0 && aop != 2 && aop != 3 && aop != 6)
        || ((cb2 >> 8) & 7) == 4 || ((ab2 >> 8) & 7) == 4
        || ((cb2 >> 12) & 3) == 3 || ((ab2 >> 12) & 3) == 3
        || ((cb2 >> 16) & 7) == 7 || ((ab2 >> 16) & 7) == 7
        || ((ab2 & R200_TXA_DOT_ALPHA) && !DotOp(cop)))
        s->unsupported++;
    cs.diff = as.diff = diff;
    cs.spec = as.spec = spec;
    Tfactor(s, cb2 & 7, cs.tf);
    Tfactor(s, (cb2 >> 4) & 7, cs.tf1);
    Tfactor(s, ab2 & 7, as.tf);
    Tfactor(s, (ab2 >> 4) & 7, as.tf1);
    ArgRgb(s, cb, cb2, 0, &cs, r, a);
    ArgRgb(s, cb, cb2, 1, &cs, r, b);
    ArgRgb(s, cb, cb2, 2, &cs, r, c);
    aa = ArgAlpha(s, ab, ab2, 0, &as, r);
    ba = ArgAlpha(s, ab, ab2, 1, &as, r);
    ca = ArgAlpha(s, ab, ab2, 2, &as, r);
    switch (cop)
    {
        case 4:                                         /* DOT3 */
            dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
            for (ch = 0; ch < 3; ch++)
                res[ch] = Scale(dot + c[ch], cb2);
            break;
        case 5:                                         /* DOT4 */
            dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + aa * ba;
            for (ch = 0; ch < 3; ch++)
                res[ch] = Scale(dot + c[ch], cb2);
            break;
        case 7:                                         /* DOT2_ADD */
            dot = a[0] * b[0] + a[1] * b[1] + c[2];
            for (ch = 0; ch < 3; ch++)
                res[ch] = Scale(dot, cb2);
            break;
        default:
            for (ch = 0; ch < 3; ch++)
                res[ch] = Scale(Op(cop, a[ch], b[ch], c[ch]), cb2);
            break;
    }
    if ((ab2 & R200_TXA_DOT_ALPHA) && DotOp(cop))
        ra = res[0];
    else
        ra = Scale(Op(aop, aa, ba, ca), ab2);
    reg = (cb2 >> 16) & 7;
    mask = (cb2 >> 20) & 7;
    if (reg >= 1 && reg <= 6)
        for (ch = 0; ch < 3; ch++)
            if (!(mask & (4UL >> ch)))
                r[reg - 1][ch] = res[ch];
    reg = (ab2 >> 16) & 7;
    if (reg >= 1 && reg <= 6)
        r[reg - 1][3] = ra;
}

/* An interpolated coordinate set as (s, t, third): the third r with
 * RE_CNTL's STQn_D3D for the set, else q (Mesa set_re_cntl_d3d) */
static void Interp(struct Sim *s, ULONG set, float st[6][4], float *src)
{
    if (set > 5)
    {
        s->unsupported++;
        set = 0;
    }
    src[0] = st[set][0];
    src[1] = st[set][1];
    src[2] = (REG(s, R_RE_CNTL) & (R_VTX_STQ0_D3D << (2 * set))) ? st[set][2] : st[set][3];
}

/* A value for a register: [-8, 8], NaN 0 */
static float Clamp88(float v)
{
    if (!(v == v))
        return 0.0f;
    return v < -8.0f ? -8.0f : (v > 8.0f ? 8.0f : v);
}

/* Texture unit u's setup into reg: coordinates src = (s, t, third) of
 * kind (TEXCOORD_* >> 16), sampled, or -- lookup 0 -- passed on. PROJ alone
 * divides by the third (Mesa: 2D, 1D and rectangle textures), NONPROJ does
 * not look at it, CUBIC_ENV and VOLUME take three as they are */
static void Unit(struct Sim *s, ULONG u, ULONG kind, int lookup, const float *src, float *reg)
{
    float c[3];
    float q;
    int ch;

    switch (kind)
    {
        case 3:                                         /* PROJ */
            q = src[2];
            if (q == 0.0f)
                c[0] = c[1] = c[2] = 0.0f;
            else
            {
                c[0] = src[0] / q;
                c[1] = src[1] / q;
                c[2] = 1.0f / q;
            }
            break;
        case 7:                                         /* ZERO */
            c[0] = c[1] = c[2] = 0.0f;
            break;
        case 0:                                         /* NONPROJ */
            c[0] = src[0];
            c[1] = src[1];
            c[2] = lookup ? src[2] : 0.0f;
            break;
        default:                                        /* CUBIC_ENV, VOLUME; the rest */
            if (kind != 1 && kind != 2)
                s->unsupported++;
            c[0] = src[0];
            c[1] = src[1];
            c[2] = src[2];
            break;
    }
    if (!lookup)
    {
        for (ch = 0; ch < 3; ch++)
            reg[ch] = Clamp88(c[ch]);
        reg[3] = 0.0f;
        return;
    }
    if (kind == 2)
        s->unsupported++;                               /* a volume texture */
    Texel(s, u, c[0], c[1], c[2], kind == 1, reg);
}

/* Whether combiner slot k (0..7) runs: TEX_BLEND_k_ENABLE, slot 7 bit 11 */
static int SlotOn(ULONG pp, ULONG k)
{
    return (pp & (k == 7 ? R200_TEX_BLEND_7_ENABLE : (R200_TEX_BLEND_0_ENABLE << k))) != 0;
}

/* One fragment's texture units and combiner slots, one pass or two:
 * the registers into r (R0 the colour), the first pass's into p1 */
static void Shade(struct Sim *s, const float *diff, const float *spec, float st[6][4],
                  float r[6][4], float p1[6][4])
{
    ULONG pp = REG(s, R_PP_CNTL);
    ULONG ppx = REG(s, R_PP_CNTL_X);
    ULONG u, k, at, fmt, multi, kind, creg;
    float src[3];

    memset(r, 0, 6 * 4 * sizeof(float));
    memset(p1, 0, 6 * 4 * sizeof(float));
    if (pp & R200_MULTI_PASS_ENABLE)
    {
        for (u = 0; u < 6; u++)
            if (ppx & (R200_PPX_TEX_0_ENABLE << u))
            {
                multi = REG(s, R_PP_TXMULTI_CTL_0 + u * R_PP_TXUNIT_STRIDE);
                Interp(s, (multi & R200_PASS1_ST_ROUTE_MASK) >> R200_PASS1_ST_ROUTE_SHIFT, st, src);
                Unit(s, u, (multi & R200_PASS1_TEXCOORD_MASK) >> 1,
                     !(multi & R200_PASS1_TXFORMAT_LOOKUP_DISABLE), src, r[u]);
            }
        for (k = 0; k < 8; k++)
            if (ppx & (R200_PPX_PFS_INST0_ENABLE << k))
                Slot(s, 8 + k, diff, spec, r);
        memcpy(p1, r, 6 * 4 * sizeof(float));
        memset(r, 0, 6 * 4 * sizeof(float));        /* undefined: zeros */
    }
    else if (ppx & (R200_PPX_TEX_ENABLE_MASK | R200_PPX_OUTPUT_REG_MASK | R200_PPX_PFS_INST_ENABLE_MASK))
        s->unsupported++;                           /* a first pass without MULTI_PASS */
    for (u = 0; u < 6; u++)
    {
        if (!(pp & (R_TEX_0_ENABLE << u)))
            continue;
        at = u * R_PP_TXUNIT_STRIDE;
        fmt = REG(s, R_PP_TXFORMAT_0 + at);
        kind = (REG(s, R_PP_TXFORMAT_X_0 + at) & R200_TEXCOORD_MASK) >> 16;
        creg = (REG(s, R_PP_TXMULTI_CTL_0 + at) & R200_PASS2_COORDS_REG_MASK) >> R200_PASS2_COORDS_REG_SHIFT;
        if (creg >= 2 && (pp & R200_MULTI_PASS_ENABLE))
        {
            /* a dependent read: first-pass register Rk's red, green, blue */
            if (ppx & (R200_PPX_OUTPUT_REG_0 << (creg - 2)))
                memcpy(src, p1[creg - 2], sizeof(src));
            else
            {
                s->unsupported++;
                src[0] = src[1] = src[2] = 0.0f;
            }
        }
        else
        {
            if (creg != 0)
                s->unsupported++;
            Interp(s, (fmt >> R_TXFORMAT_ST_ROUTE_SHIFT) & 7, st, src);
        }
        Unit(s, u, kind, !(fmt & R200_TXFORMAT_LOOKUP_DISABLE), src, r[u]);
    }
    for (k = 0; k < 8; k++)
        if (SlotOn(pp, k))
            Slot(s, k, diff, spec, r);
}

static float Factor(ULONG f, const float *src, const float *dst, int ch)
{
    switch (f)
    {
        case 32: return 0.0f;
        case 33: return 1.0f;
        case 34: return src[ch];
        case 35: return 1.0f - src[ch];
        case 36: return dst[ch];
        case 37: return 1.0f - dst[ch];
        case 38: return src[3];
        case 39: return 1.0f - src[3];
        case 40: return dst[3];
        case 41: return 1.0f - dst[3];
    }
    return 1.0f;
}

static void Frag(struct Sim *s, LONG x, LONG y, float z, const float *col, const float *spec,
                 float st[6][4])
{
    ULONG rb = REG(s, R_RB3D_CNTL);
    ULONG zs = REG(s, R_RB3D_ZSTENCILCNTL);
    ULONG pp = REG(s, R_PP_CNTL);
    ULONG fmt = (rb >> R_COLOR_FORMAT_SHIFT) & 15;
    ULONG cgpu = REG(s, R_RB3D_COLOROFFSET);
    ULONG cpitch = REG(s, R_RB3D_COLORPITCH) & R_COLORPITCH_MASK;
    ULONG cpp = (fmt == 6) ? 4 : 2;
    ULONG za, zv, zold, d, out, mask;
    float r[6][4], p1[6][4];
    float frag[4], dst[4], res[4];
    int ch;

    /* the depth test may reject here, before texturing (its outcome does
     * not depend on the colour), but the depth is written only after the
     * alpha test, as in GL: a fragment the alpha test rejects writes no
     * depth (2026-11-28: until then written here -- holes behind the
     * cut-outs in DevilutionX's dumps that the card does not draw) */
    za = 0;
    zv = 0;
    if (rb & R_Z_ENABLE)
    {
        za = REG(s, R_RB3D_DEPTHOFFSET) + ((ULONG) y * (REG(s, R_RB3D_DEPTHPITCH) & R_DEPTHPITCH_MASK)
                                           + (ULONG) x) * 2;
        zv = (ULONG) (z <= 0 ? 0 : (z >= 1 ? 65535 : z * 65535.0f + 0.5f));
        zold = Rd(s, za, 2);
        if (!Cmp((zs >> R_Z_TEST_SHIFT) & 7, zv, zold))
            return;
    }
    /* without RE_CNTL's STQn_D3D the third value is q: the sampler gets
     * no r (the card read every cube face as +Z) -- Interp */
    Shade(s, col, spec, st, r, p1);
    memcpy(frag, r[0], sizeof(frag));
    if (pp & R_ALPHA_TEST_ENABLE)
    {
        ULONG misc = REG(s, R_PP_MISC);
        ULONG a = (ULONG) (frag[3] * 255.0f + 0.5f);
        if (!Cmp((misc >> R_ALPHA_TEST_SHIFT) & 7, a, misc & 255))
            return;
    }
    if ((rb & R_Z_ENABLE) && (zs & R_Z_WRITE_ENABLE))
        Wr(s, za, 2, zv);
    d = Rd(s, cgpu + ((ULONG) y * cpitch + (ULONG) x) * cpp, cpp);
    if (fmt == 6)
    {
        dst[0] = (float) ((d >> 16) & 255) / 255.0f;
        dst[1] = (float) ((d >> 8) & 255) / 255.0f;
        dst[2] = (float) (d & 255) / 255.0f;
        dst[3] = (float) ((d >> 24) & 255) / 255.0f;
    }
    else
    {
        dst[0] = (float) ((d >> 11) & 31) / 31.0f;
        dst[1] = (float) ((d >> 5) & 63) / 63.0f;
        dst[2] = (float) (d & 31) / 31.0f;
        dst[3] = 1.0f;
    }
    memcpy(res, frag, sizeof(res));
    if (rb & R_ALPHA_BLEND_ENABLE)
    {
        ULONG bl = REG(s, R_RB3D_BLENDCNTL);
        ULONG sf = (bl >> R_SRC_BLEND_SHIFT) & 63, df = (bl >> R_DST_BLEND_SHIFT) & 63;
        for (ch = 0; ch < 4; ch++)
        {
            res[ch] = frag[ch] * Factor(sf, frag, dst, ch) + dst[ch] * Factor(df, frag, dst, ch);
            res[ch] = res[ch] > 1 ? 1 : (res[ch] < 0 ? 0 : res[ch]);
        }
    }
    if (fmt == 6)
        out = ((ULONG) (res[3] * 255 + 0.5f) << 24) | ((ULONG) (res[0] * 255 + 0.5f) << 16)
            | ((ULONG) (res[1] * 255 + 0.5f) << 8) | (ULONG) (res[2] * 255 + 0.5f);
    else
        out = ((ULONG) (res[0] * 31 + 0.5f) << 11) | ((ULONG) (res[1] * 63 + 0.5f) << 5)
            | (ULONG) (res[2] * 31 + 0.5f);
    mask = (rb & R_PLANE_MASK_ENABLE) ? REG(s, R_RB3D_PLANEMASK) : 0xffffffffUL;
    if (fmt != 6)
        mask &= 0xffff;
    out = (out & mask) | (d & ~mask);
    Wr(s, cgpu + ((ULONG) y * cpitch + (ULONG) x) * cpp, cpp, out);
    s->pixels++;
}

static float Edge(const struct V *a, const struct V *b, float x, float y)
{
    return (b->x - a->x) * (y - a->y) - (b->y - a->y) * (x - a->x);
}

/* A window-space triangle. */
/* The top-left fill rule in window coordinates (y down): a pixel centre
 * exactly on an edge belongs to the triangle only when the edge is a left
 * edge (the inside lies to its right) or a top edge (horizontal, the
 * inside below). Decided from the gradient of the edge's normalised
 * weight, so the winding does not matter. MEASURED on the A4000D (Tri,
 * 2026-11-02): centres on a right edge are not drawn. */
static int TopLeft(const struct V *a, const struct V *b, float area)
{
    float gx = -(b->y - a->y) / area;   /* d(weight)/dx: > 0 = inside to the right */
    float gy = (b->x - a->x) / area;    /* d(weight)/dy: > 0 = inside below */

    return gx > 0 || (gx == 0 && gy > 0);
}

static void Raster(struct Sim *s, const struct V *v0, const struct V *v1, const struct V *v2,
                   const struct V *provoke)
{
    ULONG tl = REG(s, R_RE_TOP_LEFT), br = REG(s, R_RE_WIDTH_HEIGHT);
    LONG sx0 = (LONG) (tl & 0xffff), sy0 = (LONG) (tl >> 16);
    LONG sx1 = (LONG) (br & 0xffff), sy1 = (LONG) (br >> 16);
    float area, minx, maxx, miny, maxy, px, py, w0, w1, w2, iw, z;
    float col[4], spec[4], st[6][4];
    LONG x, y, x0, x1, y0, y1;
    int ch, u;
    int flat = ((REG(s, R_SE_CNTL) >> 8) & 3) == 1;
    int sflat = ((REG(s, R_SE_CNTL) >> 12) & 3) == 1;       /* SPECULAR_SHADE_FLAT */
    int persp = (REG(s, R_RE_CNTL) & R_PERSPECTIVE_ENABLE) != 0;
    float q0 = persp ? v0->w : 1.0f, q1 = persp ? v1->w : 1.0f, q2 = persp ? v2->w : 1.0f;

    area = Edge(v0, v1, v2->x, v2->y);
    if (area == 0)
        return;
    minx = v0->x < v1->x ? v0->x : v1->x; if (v2->x < minx) minx = v2->x;
    maxx = v0->x > v1->x ? v0->x : v1->x; if (v2->x > maxx) maxx = v2->x;
    miny = v0->y < v1->y ? v0->y : v1->y; if (v2->y < miny) miny = v2->y;
    maxy = v0->y > v1->y ? v0->y : v1->y; if (v2->y > maxy) maxy = v2->y;
    x0 = (LONG) minx; if (x0 < sx0) x0 = sx0;
    y0 = (LONG) miny; if (y0 < sy0) y0 = sy0;
    x1 = (LONG) maxx + 1; if (x1 > sx1) x1 = sx1;
    y1 = (LONG) maxy + 1; if (y1 > sy1) y1 = sy1;
    s->tris++;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++)
        {
            px = (float) x + 0.5f;
            py = (float) y + 0.5f;
            w0 = Edge(v1, v2, px, py) / area;
            w1 = Edge(v2, v0, px, py) / area;
            w2 = Edge(v0, v1, px, py) / area;
            if (w0 < 0 || w1 < 0 || w2 < 0)
                continue;
            if ((w0 == 0 && !TopLeft(v1, v2, area)) || (w1 == 0 && !TopLeft(v2, v0, area))
                || (w2 == 0 && !TopLeft(v0, v1, area)))
                continue;               /* exactly on a right or bottom edge */
            z = w0 * v0->z + w1 * v1->z + w2 * v2->z;
            iw = w0 * q0 + w1 * q1 + w2 * q2;       /* affine without PERSPECTIVE_ENABLE */
            for (ch = 0; ch < 4; ch++)
                col[ch] = flat ? provoke->col[ch]
                               : w0 * v0->col[ch] + w1 * v1->col[ch] + w2 * v2->col[ch];
            for (ch = 0; ch < 4; ch++)
                spec[ch] = sflat ? provoke->col1[ch]
                                 : w0 * v0->col1[ch] + w1 * v1->col1[ch] + w2 * v2->col1[ch];
            for (u = 0; u < 6; u++)
            {
                st[u][0] = (w0 * v0->st[u][0] * q0 + w1 * v1->st[u][0] * q1 + w2 * v2->st[u][0] * q2) / iw;
                st[u][1] = (w0 * v0->st[u][1] * q0 + w1 * v1->st[u][1] * q1 + w2 * v2->st[u][1] * q2) / iw;
                st[u][2] = (w0 * v0->st[u][2] * q0 + w1 * v1->st[u][2] * q1 + w2 * v2->st[u][2] * q2) / iw;
                st[u][3] = (w0 * v0->st[u][3] * q0 + w1 * v1->st[u][3] * q1 + w2 * v2->st[u][3] * q2) / iw;
            }
            Frag(s, x, y, z, col, spec, st);
        }
}

/* The setup engine's culling, by SE_CNTL (2026-12-27): on the window's
 * coordinates, whose rows run down in memory, so a triangle that is
 * counterclockwise to the eye has a negative area here. The TCL has culled
 * by its own bit before, ahead of the viewport: a triangle passes both. */
static int SetupCulls(struct Sim *s, const struct V *w, int n)
{
    ULONG se = REG(s, R_SE_CNTL);
    float area = 0.0f;
    int i, front;

    for (i = 1; i + 1 < n; i++)
        area += (w[i].x - w[0].x) * (w[i + 1].y - w[0].y) - (w[i].y - w[0].y) * (w[i + 1].x - w[0].x);
    front = ((area < 0) == ((se & R_FFACE_CULL_CCW) != 0));
    return (se & (front ? R_FFACE_SOLID : R_BFACE_SOLID)) == 0;
}

/* Clip against the near plane (z >= -w) in clip space, then cull (the TCL,
 * then the setup engine), then draw. */
static void Lerp(struct V *o, const struct V *a, const struct V *b, float t)
{
    int ch, u;

    o->x = a->x + (b->x - a->x) * t;
    o->y = a->y + (b->y - a->y) * t;
    o->z = a->z + (b->z - a->z) * t;
    o->w = a->w + (b->w - a->w) * t;
    for (ch = 0; ch < 4; ch++)
        o->col[ch] = a->col[ch] + (b->col[ch] - a->col[ch]) * t;
    for (u = 0; u < 6; u++)
    {
        o->st[u][0] = a->st[u][0] + (b->st[u][0] - a->st[u][0]) * t;
        o->st[u][1] = a->st[u][1] + (b->st[u][1] - a->st[u][1]) * t;
        o->st[u][2] = a->st[u][2] + (b->st[u][2] - a->st[u][2]) * t;
        o->st[u][3] = a->st[u][3] + (b->st[u][3] - a->st[u][3]) * t;
    }
    for (ch = 0; ch < 4; ch++)
        o->col1[ch] = a->col1[ch] + (b->col1[ch] - a->col1[ch]) * t;
    o->fog = a->fog + (b->fog - a->fog) * t;
    o->psize = a->psize + (b->psize - a->psize) * t;
    o->ok = 1;
}

static void Tri(struct Sim *s, struct V a, struct V b, struct V c)
{
    struct V in[3], out[6], w[6];
    int n = 0, i, j;
    float da, db, area;
    ULONG ucp = REG(s, R_SE_TCL_UCP_VERT_BLEND_CTL);
    int tcl = (REG(s, R_SE_VAP_CNTL) & R_VAP_TCL_ENABLE) != 0;
    int front;
    struct V prov;

    prov = c;
    in[0] = a; in[1] = b; in[2] = c;
    if (tcl)
    {
        for (i = 0; i < 3; i++)
        {
            j = (i + 1) % 3;
            da = in[i].z + in[i].w;
            db = in[j].z + in[j].w;
            if (da >= 0)
                out[n++] = in[i];
            if ((da >= 0) != (db >= 0))
                Lerp(&out[n++], &in[i], &in[j], da / (da - db));
        }
        if (n < 3)
            return;
        /* TCL culling in clip space, y up: GL's own sense (UCP_VERT_BLEND_CTL) */
        area = (out[1].x / out[1].w - out[0].x / out[0].w) * (out[2].y / out[2].w - out[0].y / out[0].w)
             - (out[1].y / out[1].w - out[0].y / out[0].w) * (out[2].x / out[2].w - out[0].x / out[0].w);
        front = ((area > 0) == ((ucp & R_CULL_FRONT_IS_CCW) != 0));
        if ((front && (ucp & R_CULL_FRONT)) || (!front && (ucp & R_CULL_BACK)))
        {
            s->culled++;
            return;
        }
    }
    else
    {
        out[0] = a; out[1] = b; out[2] = c;
        n = 3;
    }
    for (i = 0; i < n; i++)
    {
        w[i] = out[i];
        ToWindow(s, &w[i]);
    }
    ToWindow(s, &prov);
    if (SetupCulls(s, w, n))
    {
        s->culled++;
        return;
    }
    for (i = 1; i + 1 < n; i++)
        Raster(s, &w[0], &w[i], &w[i + 1], &prov);
}

/* --- Draws ------------------------------------------------------------------------- */

/* A point: a square around the vertex, with the vertex's colour and
 * texture coordinates throughout. As the R200 (2026-11-29, GLBench
 * geom.bigpoints on the card; Mesa r200_state.c): PRIM_POINTS one pixel
 * whatever RE_POINTSIZE says; POINT_SPRITES RE_POINTSIZE / 16 pixels when
 * SE_TCL_POINT_SPRITE_CNTL takes the size from it (PS_SE_SEL_STATE) --
 * without, the TCL would compute one from vectors this does not model:
 * one pixel too, so that a test sees the register missing.
 * 2026-12-26, from Mesa and ATI's driver, NOT measured on the card:
 *   - without PS_SE_SEL_STATE, while a program runs whose size COMP_SEL
 *     (OUTPUT_PT_SIZE) and the output format (VTX_POINT_SIZE) carry on, the
 *     vertex's own size -- with PS_MULT_CONST (ATI) or ATTENCONST with
 *     LIN_ATT_ZERO (Mesa); one pixel with anything else;
 *   - no point is larger than RE_POINTSIZE's upper half;
 *   - PS_GEN_TEX_n: set n is (0, 0) at the point's upper left corner,
 *     (1, 1) at its lower right one. PERSPECTIVE_ENABLE multiplies it by w.
 *     Its q is 1; whether the card keeps the vertex's is not known, so a
 *     unit that divides (PROJ) with a vertex's q of its own is unsupported;
 *   - a unit that samples a set the output format does not have: the chip
 *     locks up (Mesa r200_tcl.c): unsupported. */
static void Point(struct Sim *s, struct V p, int sprite)
{
    ULONG tl = REG(s, R_RE_TOP_LEFT), br = REG(s, R_RE_WIDTH_HEIGHT);
    ULONG ps = REG(s, R_SE_TCL_POINT_SPRITE_CNTL);
    ULONG out0 = REG(s, R_SE_TCL_OUTPUT_VTX_FMT_0), out1 = REG(s, R_SE_TCL_OUTPUT_VTX_FMT_1);
    ULONG sel = REG(s, R_SE_TCL_OUTPUT_VTX_COMP_SEL);
    float size = (float) (REG(s, R_RE_POINTSIZE) & 0xffff) / 16.0f;
    float maxsize = (float) (REG(s, R_RE_POINTSIZE) >> R_MAXPOINTSIZE_SHIFT) / 16.0f;
    float half, wx, wy, q;
    float st[6][4];
    LONG x, y, x0, y0, x1, y1;
    ULONG u;
    int tcl = (REG(s, R_SE_VAP_CNTL) & R_VAP_TCL_ENABLE) != 0;
    int own;

    own = tcl && PvsBound(s) && (sel & R_OUTPUT_PT_SIZE) && (out0 & R_VTX_POINT_SIZE)
        && ((ps & 0xff) == R_PS_MULT_CONST || (ps & 0xff) == (2UL | 8UL));
    if (tcl && (out0 & R_VTX_POINT_SIZE) && !(PvsBound(s) && (sel & R_OUTPUT_PT_SIZE)))
        s->unsupported++;           /* a size in the output that nothing writes */
    if (sprite && tcl)
        for (u = 0; u < 6; u++)
            if ((REG(s, R_PP_CNTL) & (R_TEX_0_ENABLE << u)) && ((out1 >> (3 * u)) & 7) == 0)
                s->unsupported++;
    if (sprite)
        for (u = 0; u < 6; u++)
            if ((ps & (1UL << (R_PS_GEN_TEX_0_SHIFT + u))) && (REG(s, R_PP_CNTL) & (R_TEX_0_ENABLE << u))
                && (REG(s, R_PP_TXFORMAT_X_0 + u * R_PP_TXUNIT_STRIDE) & R200_TEXCOORD_MASK) == R200_TEXCOORD_PROJ
                && p.st[u][3] != 1.0f)
                s->unsupported++;
    if (!sprite)
        size = 1.0f;
    else if (!(ps & R_PS_SE_SEL_STATE))
        size = own ? p.psize : 1.0f;
    if (sprite && size > maxsize)
        size = maxsize;

    s->points++;

    if (REG(s, R_SE_VAP_CNTL) & R_VAP_TCL_ENABLE)
    {
        if (p.w <= 0 || p.z < -p.w)
            return;
    }
    ToWindow(s, &p);
    if (size < 1.0f)
        size = 1.0f;
    half = size * 0.5f;
    /* the pixels whose centres are in [centre - half, centre + half) */
    x0 = (LONG) ceil((double) (p.x - half - 0.5f));
    y0 = (LONG) ceil((double) (p.y - half - 0.5f));
    x1 = (LONG) ceil((double) (p.x + half - 0.5f)) - 1;
    y1 = (LONG) ceil((double) (p.y + half - 0.5f)) - 1;
    q = (tcl && (REG(s, R_RE_CNTL) & R_PERSPECTIVE_ENABLE)) ? 1.0f / p.w : 1.0f;
    memcpy(st, p.st, sizeof(st));
    if (x0 < (LONG) (tl & 0xffff)) x0 = (LONG) (tl & 0xffff);
    if (y0 < (LONG) (tl >> 16)) y0 = (LONG) (tl >> 16);
    if (x1 > (LONG) (br & 0xffff)) x1 = (LONG) (br & 0xffff);
    if (y1 > (LONG) (br >> 16)) y1 = (LONG) (br >> 16);
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++)
        {
            wx = ((float) x + 0.5f - (p.x - half)) / size * q;
            wy = ((float) y + 0.5f - (p.y - half)) / size * q;
            for (u = 0; u < 6; u++)
                if (sprite && (ps & (1UL << (R_PS_GEN_TEX_0_SHIFT + u))))
                {
                    st[u][0] = wx;
                    st[u][1] = wy;
                    st[u][2] = 0.0f;
                    st[u][3] = 1.0f;
                }
            Frag(s, x, y, p.z, p.col, p.col1, st);
        }
}

/* A line one pixel wide (2026-11-11, for glPolygonMode's edges): one
 * fragment per step along the longer axis, at the pixel the step's centre
 * falls in, colour and coordinates interpolated. Not the chip's diamond
 * rule at the ends: tests look at pixels away from the endpoints. A line
 * with an end behind the eye is not drawn (no clipping). */
static void Line(struct Sim *s, struct V a, struct V b)
{
    ULONG tl = REG(s, R_RE_TOP_LEFT), br = REG(s, R_RE_WIDTH_HEIGHT);
    struct V m;
    float dx, dy, len, t;
    LONG i, n, x, y;

    s->lines++;
    if (REG(s, R_SE_VAP_CNTL) & R_VAP_TCL_ENABLE)
    {
        if (a.w <= 0 || b.w <= 0 || a.z < -a.w || b.z < -b.w)
            return;
    }
    ToWindow(s, &a);
    ToWindow(s, &b);
    dx = b.x - a.x;
    dy = b.y - a.y;
    len = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
    n = (LONG) (len + 0.5f);
    if (n < 1)
        n = 1;
    for (i = 0; i < n; i++)
    {
        t = ((float) i + 0.5f) / (float) n;
        Lerp(&m, &a, &b, t);
        x = (LONG) m.x;
        y = (LONG) m.y;
        if (m.x < 0 || m.y < 0)
            continue;
        if (x < (LONG) (tl & 0xffff) || y < (LONG) (tl >> 16)
            || x > (LONG) (br & 0xffff) || y > (LONG) (br >> 16))
            continue;
        Frag(s, x, y, m.z, m.col, m.col1, m.st);
    }
}

/* SE_TCL_OUTPUT_VTX_COMP_SEL picks the outputs TCL COMPUTES: the lit colour
 * (OUTPUT_COLOR_0) and transformed texture coordinates (OUTPUT_TEX_n). The
 * sim passes the vertex's colour and coordinates through, which is what the
 * R200 does only when those bits are clear (Mesa r200UpdateSpecular,
 * update_texturematrix). MEASURED on the A4000D (Tri, 2026-11-02): with
 * OUTPUT_COLOR_0 set and lighting off, the colours came out of uninitialised
 * material state. So a request for a computed output is not modelled. */
static void TclOutputs(struct Sim *s)
{
    ULONG compsel;
    ULONG ctl1;
    ULONG input;
    ULONG u;

    if (!(REG(s, R_SE_VAP_CNTL) & R_VAP_TCL_ENABLE))
        return;
    compsel = REG(s, R_SE_TCL_OUTPUT_VTX_COMP_SEL);
    if ((compsel & R_OUTPUT_COLOR_0) && !(REG(s, R_SE_TCL_LIGHT_MODEL_CTL_0) & R_LIGHTING_ENABLE))
        s->unsupported++;
    /* computed texture coordinates: the linear inputs only (TexGen) */
    ctl1 = REG(s, R_SE_TCL_TEX_PROC_CTL_1);
    for (u = 0; u < 6; u++)
    {
        if (!(compsel & (R_OUTPUT_TEX_0 << u)))
            continue;
        input = (ctl1 >> (4 * u)) & 0xf;
        if (input > 5 && input != 8 && input != 9)
            s->unsupported++;
    }
}

static void DrawPrim(struct Sim *s, ULONG prim, struct V *v, ULONG n)
{
    ULONG i;
    struct V d;

    if (!PvsBound(s))
        TclOutputs(s);          /* a program's outputs: PvsVertex */
    switch (prim)
    {
        case R_VF_PRIM_TRIANGLES:
            for (i = 0; i + 2 < n; i += 3) Tri(s, v[i], v[i + 1], v[i + 2]);
            break;
        case R_VF_PRIM_TRIANGLE_STRIP:
            for (i = 0; i + 2 < n; i++)
            {
                if (i & 1) Tri(s, v[i + 1], v[i], v[i + 2]);
                else Tri(s, v[i], v[i + 1], v[i + 2]);
            }
            break;
        case R_VF_PRIM_TRIANGLE_FAN:
        case R_VF_PRIM_POLYGON:
            for (i = 1; i + 1 < n; i++) Tri(s, v[0], v[i], v[i + 1]);
            break;
        case R_VF_PRIM_QUADS:
            for (i = 0; i + 3 < n; i += 4)
            {
                Tri(s, v[i], v[i + 1], v[i + 2]);
                Tri(s, v[i], v[i + 2], v[i + 3]);
            }
            break;
        case R_VF_PRIM_QUAD_STRIP:
            for (i = 0; i + 3 < n; i += 2)
            {
                Tri(s, v[i], v[i + 1], v[i + 3]);
                Tri(s, v[i], v[i + 3], v[i + 2]);
            }
            break;
        case R_VF_PRIM_RECT_LIST:
            for (i = 0; i + 2 < n; i += 3)
            {
                /* the fourth corner: v0 + v2 - v1 */
                Lerp(&d, &v[i + 1], &v[i + 1], 0);
                d.x = v[i].x + v[i + 2].x - v[i + 1].x;
                d.y = v[i].y + v[i + 2].y - v[i + 1].y;
                d.z = v[i].z;
                d.st[0][0] = v[i].st[0][0] + v[i + 2].st[0][0] - v[i + 1].st[0][0];
                d.st[0][1] = v[i].st[0][1] + v[i + 2].st[0][1] - v[i + 1].st[0][1];
                memcpy(d.col, v[i].col, sizeof(d.col));
                Tri(s, v[i], v[i + 1], v[i + 2]);
                Tri(s, v[i], v[i + 2], d);
            }
            break;
        case R_VF_PRIM_POINTS:
        case R_VF_PRIM_POINT_SPRITES:
            for (i = 0; i < n; i++)
                Point(s, v[i], prim == R_VF_PRIM_POINT_SPRITES);
            break;
        case R_VF_PRIM_LINES:
            for (i = 0; i + 1 < n; i += 2)
                Line(s, v[i], v[i + 1]);
            break;
        case R_VF_PRIM_LINE_STRIP:
            for (i = 0; i + 1 < n; i++)
                Line(s, v[i], v[i + 1]);
            break;
        default:
            s->unsupported++;
            break;
    }
}

static void Immd(struct Sim *s, const ULONG *p, ULONG count)
{
    ULONG cntl = p[0];
    ULONG n = cntl >> 16;
    ULONG vd;
    ULONG i;
    static struct V v[0x4000];

    if (n == 0)
        return;
    vd = (count - 1) / n;
    for (i = 0; i < n && i < 0x4000; i++)
        Vertex(s, p + 1 + i * vd, &v[i]);
    DrawPrim(s, cntl & R_VF_PRIM_MASK, v, n);
}

static void ArrayVertex(struct Sim *s, ULONG idx, struct V *v)
{
    ULONG d[64];
    ULONG k = 0;
    ULONG a, c;

    for (a = 0; a < s->aos_n; a++)
        for (c = 0; c < s->aos_comps[a] && k < 64; c++)
            d[k++] = RdStream(s, s->aos_gpu[a] + 4 * (s->aos_stride[a] * idx + c));
    while (k < 64)
        d[k++] = 0;
    Vertex(s, d, v);
}

static void Arrays(struct Sim *s, ULONG cntl, ULONG n, ULONG idx_gpu)
{
    static struct V v[0x10000];
    ULONG i;
    ULONG k;

    for (i = 0; i < n && i < 0x10000; i++)
    {
        k = i;
        if (idx_gpu != 0)
            k = (RdStream(s, idx_gpu + 2 * i) >> (((idx_gpu + 2 * i) & 2) * 8)) & 0xffffUL;
                                                /* first index in the low half */
        ArrayVertex(s, k, &v[i]);
    }
    DrawPrim(s, cntl & R_VF_PRIM_MASK, v, n);
}

void Sim_Run(struct Sim *s, const ULONG *dwraw, ULONG n)
{
    static ULONG buf[0x4002];
    ULONG i = 0, h, cnt, k, reg, val, op;

    while (i < n)
    {
        h = s->swap ? Swap32(dwraw[i]) : dwraw[i];
        if (R2_PKT_TYPE(h) == 2)
        {
            i++;
            continue;
        }
        cnt = R2_PKT_COUNT(h) + 1;
        if (i + 1 + cnt > n || cnt > 0x4001)
            return;
        for (k = 0; k < cnt; k++)
            buf[k] = s->swap ? Swap32(dwraw[i + 1 + k]) : dwraw[i + 1 + k];
        if (R2_PKT_TYPE(h) == 0)
        {
            for (k = 0; k < cnt; k++)
            {
                reg = R2_PKT0_ONE_REG_WR(h) ? R2_PKT0_REG(h) : R2_PKT0_REG(h) + 4 * k;
                val = buf[k];
                if (reg == R_SE_TCL_VECTOR_INDX_REG)
                    s->vec_addr = (val & 0xffff) * 4;
                else if (reg == R_SE_TCL_VECTOR_DATA_REG)
                {
                    if (s->vec_addr < 0x200 * 4)
                    {
                        s->vec[s->vec_addr] = FBits(val);
                        s->vecraw[s->vec_addr] = val;
                        if (Copies(s->vec_addr / 4))
                        {
                            s->vec[s->vec_addr + FF_COPY * 4] = FBits(val);
                            s->vecraw[s->vec_addr + FF_COPY * 4] = val;
                        }
                    }
                    s->vec_addr++;
                }
                else if (reg == R_SE_TCL_SCALAR_INDX_REG)
                    s->scal_addr = val & 0xffff;
                else if (reg == R_SE_TCL_SCALAR_DATA_REG)
                {
                    if (s->scal_addr < 0x200)
                        s->scal[s->scal_addr] = FBits(val);
                    s->scal_addr++;
                }
                if (reg < 0x8000)
                    REG(s, reg) = val;
            }
        }
        else if (R2_PKT_TYPE(h) == 3)
        {
            op = R2_PKT3_OPCODE(h);
            if (op == R2_OP_3D_DRAW_IMMD_2)
                Immd(s, buf, cnt);
            else if (op == R2_OP_3D_LOAD_VBPNTR)
            {
                ULONG nr = buf[0], kk = 1, a;
                s->aos_n = nr > 12 ? 12 : nr;
                for (a = 0; a < s->aos_n; a += 2)
                {
                    s->aos_comps[a] = buf[kk] & 0xff;
                    s->aos_stride[a] = (buf[kk] >> 8) & 0x7f;
                    s->aos_gpu[a] = buf[kk + 1];
                    if (a + 1 < s->aos_n)
                    {
                        s->aos_comps[a + 1] = (buf[kk] >> 16) & 0xff;
                        s->aos_stride[a + 1] = (buf[kk] >> 24) & 0x7f;
                        s->aos_gpu[a + 1] = buf[kk + 2];
                        kk += 3;
                    }
                    else
                        kk += 2;
                }
            }
            else if (op == R2_OP_3D_DRAW_VBUF_2)
                Arrays(s, buf[0], buf[0] >> 16, 0);
            else if (op == R2_OP_3D_DRAW_INDX_2)
            {
                s->pend_cntl = buf[0];
                s->pend_nidx = buf[0] >> 16;
            }
            else if (op == R2_OP_INDX_BUFFER)
                Arrays(s, s->pend_cntl, s->pend_nidx, buf[1]);
        }
        i += 1 + cnt;
    }
}

ULONG Sim_Pixel(const struct Sim *s, ULONG gpu, ULONG pitch_px, ULONG format,
                ULONG x, ULONG y)
{
    ULONG d;

    if (format == R_COLOR_FORMAT_ARGB8888)
        return Rd(s, gpu + (y * pitch_px + x) * 4, 4) & 0xffffffUL;
    d = Rd(s, gpu + (y * pitch_px + x) * 2, 2);
    return ((((d >> 11) & 31) * 255 / 31) << 16) | ((((d >> 5) & 63) * 255 / 63) << 8)
         | ((d & 31) * 255 / 31);
}

int Sim_WritePPM(const struct Sim *s, const char *path, ULONG gpu, ULONG pitch_px,
                 ULONG format, ULONG w, ULONG h)
{
    FILE *f;
    ULONG x, y, p;

    f = fopen(path, "wb");
    if (f == NULL)
        return -1;
    fprintf(f, "P6\n%lu %lu\n255\n", (unsigned long) w, (unsigned long) h);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
        {
            p = Sim_Pixel(s, gpu, pitch_px, format, x, y);
            fputc((int) ((p >> 16) & 255), f);
            fputc((int) ((p >> 8) & 255), f);
            fputc((int) (p & 255), f);
        }
    fclose(f);
    return 0;
}

static ULONG BE(const unsigned char *p)
{
    return ((ULONG) p[0] << 24) | ((ULONG) p[1] << 16) | ((ULONG) p[2] << 8) | p[3];
}

int Sim_RenderDump(const char *dump, const char *ppm, struct Sim *s)
{
    FILE *f;
    long len;
    unsigned char *b;
    ULONG h[15];
    ULONG i;
    ULONG vsize;
    ULONG *vram;
    ULONG *stream;
    ULONG end;

    f = fopen(dump, "rb");
    if (f == NULL)
    {
        fprintf(stderr, "r200view: cannot open %s\n", dump);
        return -1;
    }
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = (unsigned char *) malloc((size_t) len);
    if (b == NULL || fread(b, 1, (size_t) len, f) != (size_t) len || len < 60)
    {
        fclose(f);
        free(b);
        fprintf(stderr, "r200view: cannot read %s\n", dump);
        return -1;
    }
    fclose(f);
    for (i = 0; i < 15; i++)
        h[i] = BE(b + 4 * i);
    if (h[0] != 0x5232444dUL || h[1] != 1
        || (unsigned long) len < 60 + 4UL * h[13] + h[12])
    {
        free(b);
        fprintf(stderr, "r200view: %s is no frame dump (version 1)\n", dump);
        return -1;
    }
    /* VRAM from GPU address 0 up to the highest buffer */
    end = h[11] + h[12];
    if (h[6] + h[7] * h[5] * 4 > end) end = h[6] + h[7] * h[5] * 4;
    if (h[9] + h[10] * h[5] * 2 > end) end = h[9] + h[10] * h[5] * 2;
    vsize = (end + 0xfffUL) & ~0xfffUL;
    vram = (ULONG *) calloc(1, vsize);
    stream = (ULONG *) malloc(4 * (size_t) h[13] + 4);
    if (vram == NULL || stream == NULL)
    {
        free(b);
        free(vram);
        free(stream);
        fprintf(stderr, "r200view: out of memory\n");
        return -1;
    }
    for (i = 0; i < h[13]; i++)
        stream[i] = BE(b + 60 + 4 * i);
    for (i = 0; i < h[12] / 4; i++)
        vram[(h[11] / 4) + i] = BE(b + 60 + 4 * h[13] + 4 * i);
    Sim_Init(s, vram, 0, vsize, h[2], h[3]);
    Sim_Run(s, stream, h[13]);
    i = (ULONG) Sim_WritePPM(s, ppm, h[6], h[7], h[8], h[4], h[5]);
    free(stream);
    free(vram);
    free(b);
    s->vram = NULL;
    return (int) (LONG) i;
}

/* --- Vertex programs outside a stream, and compiled ones into it ------------------ */

ULONG Sim_PvsRunCntl(const ULONG *instr, ULONG ninstr, const float *params, ULONG nparams,
                     ULONG cntl1, ULONG cntl2, const float *in, struct SimPvsResult *res)
{
    ULONG mem[R_VS_MAX * 4];
    ULONG i, a, c;

    memset(mem, 0, sizeof(mem));
    if (ninstr > R2PVS_MAX_INST)
        ninstr = R2PVS_MAX_INST;
    if (nparams > R2PVS_MAX_PARAM)
        nparams = R2PVS_MAX_PARAM;
    for (i = 0; i < ninstr; i++)
    {
        a = (i < R2PVS_BANK_INST) ? R2PVS_PROG0 + i : R2PVS_PROG1 + i - R2PVS_BANK_INST;
        for (c = 0; c < 4; c++)
            mem[a * 4 + c] = instr[i * 4 + c];
    }
    for (i = 0; i < nparams; i++)
    {
        a = (i < R2PVS_BANK_PARAM) ? R2PVS_PARAM0 + i : R2PVS_PARAM1 + i - R2PVS_BANK_PARAM;
        memcpy(&mem[a * 4], params + i * 4, 4 * sizeof(float));
    }
    PvsExec(mem, cntl1, cntl2, in, res);
    return res->errors;
}

ULONG Sim_PvsRun(const ULONG *instr, ULONG ninstr, const float *params, ULONG nparams,
                 const float *in, struct SimPvsResult *res)
{
    ULONG last = (ninstr > 0) ? ninstr - 1 : 0;

    return Sim_PvsRunCntl(instr, ninstr, params, nparams,
                          (0UL << R2PVS_CNTL_1_PROGRAM_START_SHIFT)
                          | (last << R2PVS_CNTL_1_POS_END_SHIFT)
                          | (last << R2PVS_CNTL_1_PROGRAM_END_SHIFT),
                          (0UL << R2PVS_CNTL_2_PARAM_OFFSET_SHIFT)
                          | (nparams << R2PVS_CNTL_2_PARAM_COUNT_SHIFT),
                          in, res);
}

const char *Sim_PvsFaultName(ULONG code)
{
    if (code < sizeof(PvsFaults) / sizeof(PvsFaults[0]))
        return PvsFaults[code];
    return "?";
}

/* The packets Sim_LoadRvp sends, in the stream's byte order */
struct Emit
{
    ULONG *p;
    ULONG n;
    ULONG swap;
};

static void EmPut(struct Emit *e, ULONG v)
{
    e->p[e->n++] = e->swap ? Swap32(v) : v;
}

static void EmReg(struct Emit *e, ULONG reg, ULONG val)
{
    EmPut(e, R2_PKT0(reg, 0));
    EmPut(e, val);
}

/* n vectors from vector address addr on, the way R2E_Vectors sends them */
static void EmVectors(struct Emit *e, ULONG addr, ULONG n, const ULONG *vals)
{
    ULONG i;

    if (n == 0)
        return;
    EmReg(e, R_SE_TCL_STATE_FLUSH, 0);
    EmReg(e, R_SE_TCL_VECTOR_INDX_REG, addr | (1UL << R_VEC_INDX_OCTWORD_STRIDE_SHIFT));
    EmPut(e, R2_PKT0_ONE(R_SE_TCL_VECTOR_DATA_REG, 4 * n - 1));
    for (i = 0; i < 4 * n; i++)
        EmPut(e, vals[i]);
}

/* m (column-major) inverted into out by Gauss-Jordan in double; a
 * singular matrix gives zeros */
static void Invert4(const float *m, float *out)
{
    double a[4][8];
    double f;
    int r, c, k, p;

    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
        {
            a[r][c] = (double) m[c * 4 + r];
            a[r][c + 4] = (r == c) ? 1.0 : 0.0;
        }
    for (c = 0; c < 4; c++)
    {
        p = c;
        for (r = c + 1; r < 4; r++)
            if (fabs(a[r][c]) > fabs(a[p][c]))
                p = r;
        if (a[p][c] == 0.0)
        {
            memset(out, 0, 16 * sizeof(float));
            return;
        }
        for (k = 0; k < 8; k++)
        {
            f = a[c][k];
            a[c][k] = a[p][k];
            a[p][k] = f;
        }
        f = a[c][c];
        for (k = 0; k < 8; k++)
            a[c][k] /= f;
        for (r = 0; r < 4; r++)
        {
            if (r == c || a[r][c] == 0.0)
                continue;
            f = a[r][c];
            for (k = 0; k < 8; k++)
                a[r][k] -= f * a[c][k];
        }
    }
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            out[c * 4 + r] = (float) a[r][c + 4];
}

/* Row `row` of GL matrix `which` (RVP_MTX_*), inverted and/or transposed */
static void MatrixRow(const struct SimRvpState *gl, ULONG which, ULONG row, ULONG flags, float *out)
{
    float m[16];
    float inv[16];
    const float *src = NULL;
    ULONG c;

    if (gl != NULL && which < 9)
        src = gl->mtx[which];
    for (c = 0; c < 16; c++)
        m[c] = (src != NULL) ? src[c] : ((c % 5 == 0) ? 1.0f : 0.0f);
    if (flags & RVP_MTXF_INVERSE)
    {
        Invert4(m, inv);
        memcpy(m, inv, sizeof(m));
    }
    for (c = 0; c < 4; c++)
        out[c] = (flags & RVP_MTXF_TRANSPOSE) ? m[row * 4 + c] : m[c * 4 + row];
}

LONG Sim_LoadRvp(struct Sim *s, const void *blob, ULONG size, const struct SimRvpState *gl)
{
    static ULONG st[2048];
    ULONG ins[R2PVS_MAX_INST * 4];
    ULONG par[R2PVS_MAX_PARAM * 4];
    float vec[4];
    struct Emit e;
    ULONG ninstr, nparams, pos_end, nbind, nconst, text_len, outputs;
    ULONG boff, coff, need, i, k, d0, d1, param, kind, a, b, sel;

    if (size < RVP_HDR_SIZE)
        return SIM_RVP_E_SIZE;
    if (RVP_GET32(blob, 0) != RVP_MAGIC
        || RVP_GET32(blob, 1) != (((unsigned long) RVP_VERSION << 16) | RVP_HDR_SIZE))
        return SIM_RVP_E_MAGIC;
    ninstr = RVP_HI(RVP_GET32(blob, 2));
    nparams = RVP_LO(RVP_GET32(blob, 2));
    pos_end = RVP_HI(RVP_GET32(blob, 3));
    nbind = RVP_LO(RVP_GET32(blob, 3));
    nconst = RVP_HI(RVP_GET32(blob, 4));
    outputs = RVP_GET32(blob, 6);
    text_len = RVP_GET32(blob, 7);
    if (ninstr < 1 || ninstr > R2PVS_MAX_INST || nparams > R2PVS_MAX_PARAM || pos_end >= ninstr)
        return SIM_RVP_E_COUNTS;
    if (text_len > size)
        return SIM_RVP_E_SIZE;
    boff = RVP_HDR_SIZE / 4 + 4 * ninstr;           /* in dwords */
    coff = boff + 2 * nbind;
    need = 4 * (coff + 4 * nconst) + ((text_len + 3) & ~3UL);
    if (size < need)
        return SIM_RVP_E_SIZE;
    for (i = 0; i < 4 * ninstr; i++)
        ins[i] = RVP_GET32(blob, RVP_HDR_SIZE / 4 + i);
    memset(par, 0, sizeof(par));
    for (i = 0; i < nbind; i++)
    {
        d0 = RVP_GET32(blob, boff + 2 * i);
        d1 = RVP_GET32(blob, boff + 2 * i + 1);
        param = RVP_HI(d0);
        kind = RVP_LO(d0);
        a = RVP_HI(d1);
        b = RVP_LO(d1);
        if (param >= nparams)
            return SIM_RVP_E_BIND;
        vec[0] = vec[1] = vec[2] = vec[3] = 0.0f;
        switch (kind)
        {
            case RVP_BIND_CONST:
                if (a >= nconst || b != 0)
                    return SIM_RVP_E_BIND;
                for (k = 0; k < 4; k++)
                    par[param * 4 + k] = RVP_GET32(blob, coff + 4 * a + k);
                continue;
            case RVP_BIND_LOCAL:
            case RVP_BIND_ENV:
                if (a >= ((gl != NULL && gl->high) ? 192UL : 96UL) || b != 0)
                    return SIM_RVP_E_BIND;
                if (kind == RVP_BIND_LOCAL && gl != NULL && gl->local != NULL)
                    memcpy(vec, gl->local + 4 * a, sizeof(vec));
                if (kind == RVP_BIND_ENV && gl != NULL && gl->env != NULL)
                    memcpy(vec, gl->env + 4 * a, sizeof(vec));
                break;
            case RVP_BIND_MATRIX:
                if (a > RVP_MTX_TEXTURE0 + 5 || (b & ~0x3fUL) != 0 || (b & 0xfUL) > 3)
                    return SIM_RVP_E_BIND;
                MatrixRow(gl, a, b & 0xfUL, b & (RVP_MTXF_INVERSE | RVP_MTXF_TRANSPOSE), vec);
                break;
            default:
                return SIM_RVP_E_BIND;
        }
        memcpy(&par[param * 4], vec, sizeof(vec));
    }
    e.p = st;
    e.n = 0;
    e.swap = s->swap;
    EmVectors(&e, R2PVS_PROG0, ninstr < R2PVS_BANK_INST ? ninstr : R2PVS_BANK_INST, ins);
    if (ninstr > R2PVS_BANK_INST)
        EmVectors(&e, R2PVS_PROG1, ninstr - R2PVS_BANK_INST, ins + 4 * R2PVS_BANK_INST);
    EmVectors(&e, R2PVS_PARAM0, nparams < R2PVS_BANK_PARAM ? nparams : R2PVS_BANK_PARAM, par);
    if (nparams > R2PVS_BANK_PARAM)
        EmVectors(&e, R2PVS_PARAM1, nparams - R2PVS_BANK_PARAM, par + 4 * R2PVS_BANK_PARAM);
    EmReg(&e, R2PVS_VAP_PVS_CNTL_1, (0UL << R2PVS_CNTL_1_PROGRAM_START_SHIFT)
          | (pos_end << R2PVS_CNTL_1_POS_END_SHIFT)
          | ((ninstr - 1) << R2PVS_CNTL_1_PROGRAM_END_SHIFT));
    EmReg(&e, R2PVS_VAP_PVS_CNTL_2, (0UL << R2PVS_CNTL_2_PARAM_OFFSET_SHIFT)
          | (nparams << R2PVS_CNTL_2_PARAM_COUNT_SHIFT));
    /* what the program writes, selected as Mesa's r200_run_tcl_render does */
    sel = R_OUTPUT_XYZW;
    if (outputs & RVP_OUT_COLOR0) sel |= R_OUTPUT_COLOR_0;
    if (outputs & RVP_OUT_COLOR1) sel |= R_OUTPUT_COLOR_1;
    if (outputs & RVP_OUT_FOGC) sel |= SIM_OUTPUT_DISCRETE_FOG;
    if (outputs & RVP_OUT_PSIZE) sel |= SIM_OUTPUT_PT_SIZE;
    for (i = 0; i < 6; i++)
        if (outputs & (RVP_OUT_TEX0 << i))
            sel |= R_OUTPUT_TEX_0 << i;
    EmReg(&e, R_SE_TCL_OUTPUT_VTX_COMP_SEL, sel);
    EmReg(&e, R2PVS_SE_VAP_CNTL, REG(s, R_SE_VAP_CNTL) | R_VAP_TCL_ENABLE
          | R2PVS_VAP_PROG_VTX_SHADER_ENABLE);
    Sim_Run(s, st, e.n);
    return 0;
}

/* --- The pixel pipeline outside a stream, and compiled shaders into it --------- */

void Sim_Shade(struct Sim *s, const struct SimFragIn *in, struct SimFragOut *res)
{
    float st[6][4];
    int u;

    for (u = 0; u < 6; u++)
    {
        memcpy(st[u], in->st[u], sizeof(in->st[u]));
        st[u][3] = 1.0f;
    }
    Shade(s, in->col, in->spec, st, res->reg, res->pass1);
    memcpy(res->out, res->reg[0], sizeof(res->out));
}

/* Mesa's TEX_BLEND enables for n instructions in slots 0.. (r200UpdateFSRouting) */
static ULONG AfsBlendEnables(ULONG n)
{
    if (n == 8)
        return 0xffUL << (R200_TEX_BLEND_0_ENABLE_SHIFT - 1);
    return (0xffUL >> (8 - n)) << R200_TEX_BLEND_0_ENABLE_SHIFT;
}

LONG Sim_LoadAfs(struct Sim *s, const struct R2AfsImage *img)
{
    static ULONG st[512];
    /* the image's fields are unsigned long (64 bits on the host): masks too,
     * so that a stray high bit is refused rather than cut off */
    const unsigned long own_pp = R200_MULTI_PASS_ENABLE | R200_TEX_BLEND_ENABLE_MASK
                               | R200_TEX_ENABLE_MASK;
    const unsigned long own_ppx = R200_PPX_TEX_ENABLE_MASK | R200_PPX_OUTPUT_REG_MASK
                                | R200_PPX_PFS_INST_ENABLE_MASK;
    const unsigned long own_multi = R200_PASS1_TXFORMAT_LOOKUP_DISABLE | R200_PASS1_TEXCOORD_MASK
                                  | R200_PASS1_ST_ROUTE_MASK | R200_PASS2_COORDS_REG_MASK;
    const unsigned long own_fmt = R200_TXFORMAT_ST_ROUTE_MASK | R200_TXFORMAT_LOOKUP_DISABLE;
    struct Emit e;
    ULONG p, i, k, u, at, slot, d3d, d3dmask, pfs;

    if (img->passes < 1 || img->passes > R2AFS_PASSES)
        return SIM_AFS_E_PASSES;
    for (p = 0; p < img->passes; p++)
        if (img->ninst[p] > R2AFS_INST)
            return SIM_AFS_E_PASSES;
    if ((img->pp_cntl & ~own_pp) || (img->pp_cntl_x & ~own_ppx) || (img->stq_d3d & ~0x3fUL))
        return SIM_AFS_E_BITS;
    for (u = 0; u < R2AFS_UNITS; u++)
        if ((img->txformat[u] & ~own_fmt) || (img->txformat_x[u] & ~R200_TEXCOORD_MASK)
            || (img->txmulti[u] & ~own_multi))
            return SIM_AFS_E_BITS;
    pfs = (img->passes == 2) ? (0xffUL >> (8 - img->ninst[0])) << R200_PPX_FPS_INST0_ENABLE_SHIFT : 0;
    if (((img->pp_cntl & R200_MULTI_PASS_ENABLE) != 0) != (img->passes == 2)
        || (img->pp_cntl & R200_TEX_BLEND_ENABLE_MASK) != AfsBlendEnables(img->ninst[img->passes - 1])
        || (img->pp_cntl_x & R200_PPX_PFS_INST_ENABLE_MASK) != pfs
        || (img->passes == 1 && img->pp_cntl_x != 0))
        return SIM_AFS_E_ENABLES;
    e.p = st;
    e.n = 0;
    e.swap = s->swap;
    for (k = 0; k < R2AFS_CONSTS; k++)
        EmReg(&e, R200_PP_TFACTOR_0 + 4 * k, img->tfactor[k]);
    for (p = 0; p < img->passes; p++)
        for (i = 0; i < img->ninst[p]; i++)
        {
            slot = (img->passes == 2 && p == 0) ? 8 + i : i;
            EmPut(&e, R2_PKT0(R200_PP_TXCBLEND_0 + R_PP_TXBLEND_STRIDE * slot, 3));
            for (k = 0; k < 4; k++)
                EmPut(&e, img->blend[p][i][k]);
        }
    for (u = 0; u < R2AFS_UNITS; u++)
    {
        at = u * R_PP_TXUNIT_STRIDE;
        EmReg(&e, R_PP_TXFORMAT_0 + at, (REG(s, R_PP_TXFORMAT_0 + at) & ~own_fmt) | img->txformat[u]);
        EmReg(&e, R_PP_TXFORMAT_X_0 + at,
              (REG(s, R_PP_TXFORMAT_X_0 + at) & ~R200_TEXCOORD_MASK) | img->txformat_x[u]);
        EmReg(&e, R_PP_TXMULTI_CTL_0 + at, img->txmulti[u]);
    }
    EmReg(&e, R_PP_CNTL_X, (REG(s, R_PP_CNTL_X) & ~own_ppx) | img->pp_cntl_x);
    d3d = 0;
    d3dmask = 0;
    for (u = 0; u < 6; u++)
    {
        d3dmask |= R_VTX_STQ0_D3D << (2 * u);
        if (img->stq_d3d & (1UL << u))
            d3d |= R_VTX_STQ0_D3D << (2 * u);
    }
    EmReg(&e, R_RE_CNTL, (REG(s, R_RE_CNTL) & ~d3dmask) | d3d);
    EmReg(&e, R_PP_CNTL, (REG(s, R_PP_CNTL) & ~own_pp) | img->pp_cntl);
    Sim_Run(s, st, e.n);
    return 0;
}
