/*
 * r200sim.h -- a reference rasteriser for the R200 packets RadeonGL emits
 * (concept 10.3). Host only.
 *
 * It reads a command stream the way the CP would (register writes, TCL
 * vector memory, the immediate / array / indexed draws) and draws into a
 * memory image of VRAM: hardware TCL (the MVP matrix in vector memory),
 * the viewport, culling, the scissor box, Z16, textures in the formats the
 * core stores, the two-stage combiner, alpha test, blending, the plane
 * mask. What it cannot show is where the real chip reads a register
 * differently from Mesa and Linux, which is what it is built from.
 *
 * The pixel pipeline (2026-12-03, src/r200/r2afs.h): the combiner's full
 * instruction set in slots 0..15, ATI_fragment_shader's two passes, pass-
 * through coordinates and dependent texture reads (Sim_Shade, Sim_LoadAfs
 * below).
 *
 * Simplifications, on purpose: nearest-texel sampling at level 0 (or the
 * level the triangle's size suggests), no mip filtering between levels,
 * no lines wider than one pixel, lines without the diamond rule
 * at their ends, no guard band. Points as r200sim.c's Point describes them.
 * Pixels are
 * centred (VTX_PIX_CENTER_OGL), the fill rule is top-left.
 *
 * Vertex programs (2026-12-03, src/r200/r2pvs.h): with SE_VAP_CNTL's
 * PROG_VTX_SHADER_ENABLE and TCL_ENABLE set, every vertex runs the program
 * in vector memory (VAP_PVS_CNTL_1/2) instead of the fixed-function
 * transform; its outputs feed the same clipping, viewport and rasteriser.
 * The model and what it assumes: r200sim.c, "The programmable vertex
 * stream".
 */

#ifndef R200SIM_H
#define R200SIM_H

#include <exec/types.h>

struct Sim
{
    ULONG reg[0x8000 / 4];      /* the register file, as written */
    float vec[0x200 * 4];       /* TCL vector memory */
    ULONG vecraw[0x200 * 4];    /* the same memory as the dwords written: a
                                 * vertex program's instructions live here,
                                 * and its parameters are read from here */
    ULONG vec_addr;
    float scal[0x200];
    ULONG scal_addr;
    /* VRAM: one block of GPU addresses mapped to host memory */
    ULONG vram_gpu;
    ULONG vram_size;
    ULONG *vram;                /* dwords as the 68k stored them */
    ULONG tex_swap;             /* stored dwords are byte-reversed (as the core writes) */
    ULONG bilinear;             /* 1: NPOT textures with a LINEAR filter are sampled
                                 * bilinearly (2026-11-30, supersampling's present);
                                 * 0, the default: every texture nearest, as before */
    ULONG swap;                 /* the stream's byte order */
    ULONG aos_n;
    ULONG aos_comps[12], aos_stride[12], aos_gpu[12];
    ULONG pend_cntl, pend_nidx;
    /* statistics */
    ULONG tris, pixels, culled, unsupported;
    ULONG points;                   /* point primitives drawn (r200view) */
    ULONG lines;                    /* line segments drawn */
    ULONG pvs_vertices;             /* vertices a vertex program ran on */
    ULONG pvs_errors;               /* program faults (SIM_PVS_E_*) on all of them */
    ULONG pvs_first;                /* the first fault, 0: none */
    ULONG pvs_first_at;             /* the instruction it happened in */
};

void Sim_Init(struct Sim *s, ULONG *vram, ULONG vram_gpu, ULONG vram_size,
              ULONG swap, ULONG tex_swap);

/* Run n stream dwords. */
void Sim_Run(struct Sim *s, const ULONG *dw, ULONG n);

/* A pixel of a colour buffer in VRAM as 0xRRGGBB (565 or 8888). */
ULONG Sim_Pixel(const struct Sim *s, ULONG gpu, ULONG pitch_px, ULONG format,
                ULONG x, ULONG y);

/* Write a colour buffer as a binary PPM. Returns 0 or -1. */
int Sim_WritePPM(const struct Sim *s, const char *path, ULONG gpu, ULONG pitch_px,
                 ULONG format, ULONG w, ULONG h);

/* Render a frame dump (lib/rgl.c WriteDump, RadeonGLDump=N) to a PPM.
 * Returns 0, or -1 with a message on stderr. */
int Sim_RenderDump(const char *dump, const char *ppm, struct Sim *s);

/* --- Vertex programs (src/r200/r2pvs.h) ------------------------------------ */

/* A program's output registers, as a run leaves them */
#define SIM_PVS_OUT_POS     0
#define SIM_PVS_OUT_COLOR0  1       /* COLOR1 = 2 */
#define SIM_PVS_OUT_TEX0    3       /* .. TEX5 = 8 */
#define SIM_PVS_OUT_FOG     9
#define SIM_PVS_OUT_PSIZE   10
#define SIM_PVS_NOUT        11

/* Program faults: what the card would do is unknown or garbage. Counted,
 * the run goes on (the value read is 0, the write is dropped). */
#define SIM_PVS_E_OPCODE    1       /* an opcode, or bits in dword 0, the sim does not know */
#define SIM_PVS_E_SRC       2       /* a source class, index or selector out of range */
#define SIM_PVS_E_DST       3       /* a destination class or index out of range; ARL and ADDR apart */
#define SIM_PVS_E_UNSET     4       /* a temporary component read before this vertex wrote it */
#define SIM_PVS_E_PARAM     5       /* a parameter at or past PARAM_COUNT, or outside the memory */
#define SIM_PVS_E_PORTS     6       /* two parameters or two attributes in one instruction, or
                                     * MAD (not MAD_2) on three different temporaries */
#define SIM_PVS_E_POS_END   7       /* the position written after POS_END (dropped) */
#define SIM_PVS_E_NO_POS    8       /* the position not written in all four components */
#define SIM_PVS_E_OUTPUT    9       /* an output COMP_SEL selects, never written */
#define SIM_PVS_E_RANGE     10      /* PROGRAM_START / PROGRAM_END outside 0..127 or reversed */
#define SIM_PVS_E_RELADDR   11      /* relative addressing on a non-parameter, or before ARL */
#define SIM_PVS_E_INPUT     12      /* an input register v1 does not define (4, 5, 12-14, > 15) */

struct SimPvsResult
{
    float out[SIM_PVS_NOUT][4];     /* the outputs; never written: (0, 0, 0, 1) */
    ULONG written[SIM_PVS_NOUT];    /* components written, bit 0 x .. bit 3 w */
    float tmp[12][4];               /* the temporaries at the end */
    LONG  a0[4];                    /* the address register */
    ULONG errors;                   /* faults */
    ULONG first;                    /* the first one (SIM_PVS_E_*), 0: none */
    ULONG first_at;                 /* the instruction it happened in */
};

/* Run a vertex program on one vertex, outside any stream. instr: ninstr
 * (1..128) instructions of four dwords; params: nparams (0..192) vectors
 * of four floats; in: the 16 input registers (R2PVS_IN_*), four floats
 * each. Both go into a vector memory image laid out as on the card
 * (PVS_PROG0/1, PVS_PARAM0/1), so the banks are exercised. Returns the
 * number of faults (res->errors). */
ULONG Sim_PvsRun(const ULONG *instr, ULONG ninstr, const float *params, ULONG nparams,
                 const float *in, struct SimPvsResult *res);

/* The same with VAP_PVS_CNTL_1 and _2 as given (Sim_PvsRun: start 0,
 * POS_END and PROGRAM_END ninstr - 1, offset 0, count nparams). */
ULONG Sim_PvsRunCntl(const ULONG *instr, ULONG ninstr, const float *params, ULONG nparams,
                     ULONG cntl1, ULONG cntl2, const float *in, struct SimPvsResult *res);

/* A fault's name (SIM_PVS_E_*) */
const char *Sim_PvsFaultName(ULONG code);

/* The GL state a compiled program's bindings read (Sim_LoadRvp):
 * program.local[96] and program.env[96] (four floats each), the matrices
 * by RVP_MTX_* (modelview, projection, mvp, texture 0..5), 16 floats
 * column-major as GL keeps them. NULL reads as zeros / the identity.
 * high: local and env have 192 entries (a large program). */
struct SimRvpState
{
    const float *local;
    const float *env;
    const float *mtx[9];
    ULONG high;
};

#define SIM_RVP_E_SIZE      (-1)    /* shorter than its header says, or not dword-sized */
#define SIM_RVP_E_MAGIC     (-2)    /* not an RVP blob of version 1 */
#define SIM_RVP_E_COUNTS    (-3)    /* ninstr, nparams or POS_END out of range */
#define SIM_RVP_E_BIND      (-4)    /* a binding out of range */

/* Load an RVP blob (r2pvs.h, big-endian) into the simulated card the way
 * RadeonGL would send it, through Sim_Run: the instructions into
 * PVS_PROG0/1, the parameter vectors its bindings fill into PVS_PARAM0/1
 * (parameters below nparams no binding names: 0), VAP_PVS_CNTL_1/2,
 * SE_TCL_OUTPUT_VTX_COMP_SEL from its outputs, SE_VAP_CNTL with TCL_ENABLE
 * and PROG_VTX_SHADER_ENABLE. gl may be NULL. Returns 0, or SIM_RVP_E_*
 * with nothing sent. */
LONG Sim_LoadRvp(struct Sim *s, const void *blob, ULONG size, const struct SimRvpState *gl);

/* --- The pixel pipeline (src/r200/r2afs.h) -----------------------------------
 *
 * Every fragment runs the texture units and combiner slots PP_CNTL and
 * PP_CNTL_X enable, as ATI_fragment_shader drives them: one pass (units
 * TEX_n, slots 0..7) or, with MULTI_PASS_ENABLE, two (units PPX_TEX_n and
 * slots 8..15, then units TEX_n -- dependent reads among them -- and slots
 * 0..7). RadeonGL's fixed-function GL_COMBINE use is the one-pass case.
 * The model and what it assumes: r200sim.c, "The pixel pipeline". */

struct SimFragIn
{
    float col[4];               /* the primary colour (DIFFUSE) */
    float spec[4];              /* the secondary colour (SPECULAR) */
    float st[6][3];             /* the six interpolated coordinate sets: s, t, r */
};

struct SimFragOut
{
    float out[4];               /* the fragment's colour: R0 after the last pass */
    float reg[6][4];            /* R0..R5 after the last pass */
    float pass1[6][4];          /* R0..R5 after the first pass (MULTI_PASS only; else zeros) */
};

/* One fragment through the pixel pipeline with the simulated card's
 * registers and textures, without rasterising: what Frag would colour it
 * before the alpha test, blending and the colour buffer's rounding. */
void Sim_Shade(struct Sim *s, const struct SimFragIn *in, struct SimFragOut *res);

struct R2AfsImage;

#define SIM_AFS_E_PASSES    (-1)    /* passes not 1 or 2, or more than 8 instructions in a pass */
#define SIM_AFS_E_BITS      (-2)    /* a field holds bits outside what the image owns */
#define SIM_AFS_E_ENABLES   (-3)    /* PP_CNTL's MULTI_PASS / TEX_BLEND or PP_CNTL_X's PFS_INST
                                     * do not match passes and ninst (Mesa's layout) */

/* Load a compiled shader's register image into the simulated card the way
 * the core sends it, through Sim_Run: PP_TFACTOR_0..7; the instructions
 * (one pass: slots 0..; two: pass 0 to slots 8.., pass 1 to slots 0..);
 * per unit TXFORMAT (its ST_ROUTE and LOOKUP_DISABLE bits replaced, the
 * rest kept), TXFORMAT_X (TEXCOORD kind replaced) and TXMULTI_CTL;
 * PP_CNTL_X (PFS_INST, PPX_TEX, PPX_OUTPUT_REG replaced); RE_CNTL's
 * STQn_D3D bits; PP_CNTL (MULTI_PASS, TEX_BLEND_n and TEX_n replaced).
 * Returns 0, or SIM_AFS_E_* with nothing sent. */
LONG Sim_LoadAfs(struct Sim *s, const struct R2AfsImage *img);

#endif
