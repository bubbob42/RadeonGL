/*
 * test_vplarge.c -- large vertex programs (src/core/vplarge.c, 2026-12-27):
 * up to 128 instructions and 192 parameters, driven as lib/rglprog.c and
 * rgltable.c's hooks drive the core, in the reference rasteriser. Its vector
 * memory has the card's two banks of each kind and their copying write
 * (r200sim.c), so a half sent in the wrong order, or not again after the
 * fixed function wrote there, shows in the picture.
 *
 * Two worlds get the same GL calls: A, the one under test, draws with
 * programs of both sizes and with the fixed function; B, the reference, with
 * the fixed function alone. After every draw of A's:
 *   a program's: each parameter row in the vector memory is what the
 *       simulator's own loader (Sim_LoadRvp) makes of the program and GL's
 *       state, and the quad has the colour the simulator's own run of the
 *       program gives, where it puts it;
 *   the fixed function's: the vectors it reads -- matrices, and with their
 *       features on lights, materials, the light model, the fog, the clip
 *       planes -- are B's, in both banks, and so is the quad.
 * Every frame, glReadPixels and present compares the whole picture; every
 * buffer runs through the checker, the whole stream through vaprule.h.
 *
 *   each      every program alone: what a switch and a frame cost
 *   rows      changed rows below and above 96: which go out again
 *   fog       rows 88 to 95 with a glFog between a program's draws
 *   fogrow    a program with 93, 94, 96 rows and more between two draws of
 *             the fixed function, the fog on all the time: its vector goes
 *             out again behind a program that wrote row 93, no other
 *   fogswitch GL_FOG and its colour between the draws, a clear, a present, the
 *             program changed at once; single vertices, and draws with a lock
 *             of their own (autolock.c). The rule is fogrule.h's, in every
 *             test here; the simulator draws no fog
 *   reserve   the present in a full buffer
 *   memory    the memory of a load, refused at each step; what grows
 *   refused   what does not load, and leaves the object as it was
 *   sizes     one object: large, small, large
 *   turns     1000 random switches, buffers of several sizes
 *
 * build/host/vplarge-*.ppm.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "testkit.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "r200reg.h"
#include "r2pvs.h"
#include "r2check.h"
#include "r2emit.h"
#include "r2pm4.h"
#include "r200sim.h"
#include "vaprule.h"
#include "fogrule.h"
#include "vp_long.h"            /* build/host: tools/vpcompile.py */
#include "vp_palette.h"
#include "vp_transform.h"
#include "vp_vplcode.h"
#include "vp_largerows.h"
#include "vp_vplboth.h"
#include "vp_vplmax.h"
#include "vp_vplhigh.h"
#include "vpr_93.h"
#include "vpr_94.h"
#include "vpr_96.h"
#include "vpr_high.h"
#include "vpr_code.h"

#define W_          128
#define H_          96
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define SCREEN_GPU  0x00300000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00200000UL
#define VRAM_SIZE   0x00600000UL
#define RESERVE     2048        /* of a buffer, for the present (lib/card.h CARD_RESERVE) */
#define A           0
#define B           1

struct World
{
    struct Core core;
    struct R2Cs cs;
    struct Sim sim;
    ULONG *vram;
    ULONG stream[70000];
    ULONG done;                 /* dwords the simulator has run */
};

static struct World w[2];
static struct R2ChkState chk;
static struct FogRuleState fog;         /* A's, over all its buffers */
static ULONG *hist, nhist, maxhist;     /* A's stream since the last forget (VapRule) */
static ULONG bufsize, submits, forgets, big;
static ULONG flush_at, room_used;       /* where the last flush cut; the most a prepare took */

/* --- memory that can fail -------------------------------------------------------- */

static LONG alloc_left = -1;            /* allocations until one fails; -1: none does */
static ULONG bytes_out, allocs;

static APTR HostAlloc(APTR env, ULONG size)
{
    (void) env;
    allocs++;
    if (alloc_left == 0)
        return NULL;
    if (alloc_left > 0)
        alloc_left--;
    bytes_out += size;
    return calloc(1, size);
}

static void HostFree(APTR env, APTR mem, ULONG size)
{
    (void) env;
    bytes_out -= size;
    free(mem);
}

static void Catch(ULONG i);

/* the stream in video RAM is written again: the draws from it have run */
static LONG HostIdle(APTR env)
{
    (void) env;
    Catch(A);
    Catch(B);
    return 0;
}

/* --- the programs ------------------------------------------------------------------ */

#define FF          0
#define NPROG       8
#define FIRST_LARGE 4
#define NALL        13      /* those behind NPROG: test_fogrow alone */

struct Prog
{
    const char *name;
    const unsigned char *blob;
    ULONG size;
    ULONG rel;                  /* rows the colour's alpha names (relative addressing) */
    struct CoreVProg *p;
    float local[VPL_MAX_PARAM][4];
};

static struct Prog prog[NALL + 1] = {
    { "fixed", NULL, 0, 0, NULL, {{0.0f}} },
    { "long", vp_long, sizeof(vp_long), 0, NULL, {{0.0f}} },
    { "palette", vp_palette, sizeof(vp_palette), 84, NULL, {{0.0f}} },
    { "transform", vp_transform, sizeof(vp_transform), 0, NULL, {{0.0f}} },
    { "code", vp_vplcode, sizeof(vp_vplcode), 0, NULL, {{0.0f}} },
    { "rows", vp_largerows, sizeof(vp_largerows), 187, NULL, {{0.0f}} },
    { "both", vp_vplboth, sizeof(vp_vplboth), 0, NULL, {{0.0f}} },
    { "max", vp_vplmax, sizeof(vp_vplmax), 187, NULL, {{0.0f}} },
    { "high", vp_vplhigh, sizeof(vp_vplhigh), 0, NULL, {{0.0f}} },
    { "own96", vpr_high, sizeof(vpr_high), 91, NULL, {{0.0f}} },
    { "code96", vpr_code, sizeof(vpr_code), 91, NULL, {{0.0f}} },
    { "small93", vpr_93, sizeof(vpr_93), 88, NULL, {{0.0f}} },
    { "small94", vpr_94, sizeof(vpr_94), 89, NULL, {{0.0f}} },
    { "small96", vpr_96, sizeof(vpr_96), 91, NULL, {{0.0f}} }
};
#define PALETTE 2
#define CODE    4
#define ROWS    5
#define BOTH_   6
#define MAX_    7
#define HIGH    8
#define OWN96   9       /* its rows are program.local[96..186] */
#define SMALL93 11

static float env[VPL_MAX_PARAM][4];
static ULONG bound;                     /* the program A has bound, 0: none */
static ULONG enabled;

/* --- random numbers ----------------------------------------------------------------- */

static ULONG seed = 1;

static ULONG Rnd(ULONG n)
{
    seed = (seed * 1103515245UL + 12345UL) & 0xffffffffUL;
    return ((seed >> 12) & 0xfffffUL) % n;
}

static float RndF(void)                 /* 0 .. 1 in 256 steps */
{
    return (float) Rnd(257) / 256.0f;
}

/* --- the card's side ---------------------------------------------------------------- */

static LONG Submit(struct R2Cs *cs, ULONG ndw);

/* what is in the buffer, run in the simulator */
static void Catch(ULONG i)
{
    ULONG n;

    n = (ULONG) (w[i].cs.ptr - w[i].stream);
    if (n > w[i].done)
        Sim_Run(&w[i].sim, w[i].stream + w[i].done, n - w[i].done);
    w[i].done = n;
}

static void History(void)
{
    ULONG bad;

    bad = VapRule(hist, nhist, w[A].cs.swap, 0);
    if (bad != 0)
        printf("  SE_VAP_CNTL behind a program's draw without the flush: %lu\n", (unsigned long) bad);
    CHECK_INT(bad, 0);
    nhist = 0;
}

/* The buffer goes to the card: the simulator, the checker */
static void Send(void)
{
    struct R2ChkCfg cfg;
    struct R2ChkError err;
    ULONG n;
    LONG e;

    Catch(A);
    n = (ULONG) (w[A].cs.ptr - w[A].stream);
    if (n == 0)
        return;
    if (nhist + n > maxhist)
    {
        maxhist = nhist + n + 1000000;
        hist = (ULONG *) realloc(hist, maxhist * sizeof(ULONG));
    }
    memcpy(hist + nhist, w[A].stream, n * sizeof(ULONG));
    nhist += n;
    CHECK_INT(FogRule(&fog, w[A].stream, n, w[A].cs.swap), 0);
    memset(&cfg, 0, sizeof(cfg));
    cfg.range[0].gpu = COLOR_GPU;  cfg.range[0].size = W_ * H_ * 4;
    cfg.range[0].kinds = R2K_COLOR | R2K_TEXTURE;           /* the present reads it */
    cfg.range[1].gpu = DEPTH_GPU;  cfg.range[1].size = W_ * H_ * 2; cfg.range[1].kinds = R2K_DEPTH;
    cfg.range[2].gpu = TEX_GPU;    cfg.range[2].size = TEX_SIZE;
    cfg.range[2].kinds = R2K_TEXTURE | R2K_VERTEX | R2K_INDEX;
    cfg.range[3].gpu = SCREEN_GPU; cfg.range[3].size = W_ * H_ * 4; cfg.range[3].kinds = R2K_COLOR;
    cfg.nranges = 4;
    e = R2Chk_Run(&cfg, &chk, w[A].stream, n, 1, 0, &err);
    if (e != R2CE_OK && tk_fail < 20)
        printf("  checker %s at %lu what 0x%lx value 0x%lx\n", R2Chk_ErrorName(e),
               (unsigned long) err.at, (unsigned long) err.what, (unsigned long) err.value);
    CHECK_INT(e, R2CE_OK);
    w[A].cs.ptr = w[A].stream;
    w[A].cs.immd = NULL;
    w[A].done = 0;
    submits++;
}

/* Someone else had the card, or it was reset (lib/card.c: Core_Forget, or a
 * dropped buffer's Core_Rebase): nothing is where it was */
static void Forget(ULONG rebase)
{
    ULONG i;
    float f;

    History();
    for (i = 0; i < 0x200 * 4; i++)
    {
        f = 1.0e6f + (float) i;
        w[A].sim.vec[i] = f;
        memcpy(&w[A].sim.vecraw[i], &f, 4);
    }
    w[A].sim.reg[R2PVS_VAP_PVS_CNTL_1 / 4] = 0x12345678UL;
    w[A].sim.reg[R2PVS_VAP_PVS_CNTL_2 / 4] = 0x12345678UL;
    w[A].sim.reg[R_SE_VAP_CNTL / 4] ^= R2PVS_VAP_PROG_VTX_SHADER_ENABLE;
    if (rebase)
        Core_Rebase(&w[A].core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
    else
        Core_Forget(&w[A].core);
    R2Chk_Reset(&chk);
    forgets++;
}

static ULONG in_flush;
static ULONG forget_in;                 /* 1 of so many flushes loses the card's state; 0: none */

/* cs.need (lib/card.c Need): A's buffer goes, half a buffer at most is asked */
static LONG Submit(struct R2Cs *cs, ULONG ndw)
{
    if (cs == &w[A].cs)
    {
        if (in_flush)
            return R2_EFULL;
        CHECK(ndw <= bufsize / 2);
        if (ndw > big)
            big = ndw;
        flush_at = (ULONG) (w[A].cs.ptr - w[A].stream);
        Send();
        if (forget_in != 0 && Rnd(forget_in) == 0)
            Forget(Rnd(2));
        return R2_OK;
    }
    Catch(B);
    cs->ptr = w[B].stream;
    cs->immd = NULL;
    w[B].done = 0;
    return R2_OK;
}

static void Fresh(ULONG dwords)
{
    struct CoreTarget t;
    struct CoreEnv e;
    struct Core *c;
    ULONG i;

    for (i = 1; i <= NALL; i++)
    {
        VProgL_FreeProg(&w[A].core, prog[i].p);
        prog[i].p = NULL;
        memset(prog[i].local, 0, sizeof(prog[i].local));
    }
    memset(env, 0, sizeof(env));
    bound = enabled = 0;
    bufsize = dwords;
    for (i = 0; i < 2; i++)
    {
        c = &w[i].core;
        if (c->cs != NULL)
        {
            VProg_Free(c);
            Core31_Free(c);
            Core_Free(c);
        }
        memset(c, 0, sizeof(*c));
        if (w[i].vram == NULL)
            w[i].vram = (ULONG *) malloc(VRAM_SIZE);
        memset(w[i].vram, 0, VRAM_SIZE);
        R2Cs_InitBuffer(&w[i].cs, w[i].stream, i == A ? dwords - RESERVE : 65536UL, 1);
        w[i].cs.need = Submit;
        w[i].done = 0;
        memset(&t, 0, sizeof(t));
        t.width = W_;
        t.height = H_;
        t.color_gpu = COLOR_GPU;
        t.color_pitch = W_;
        t.color_format = R_COLOR_FORMAT_ARGB8888;
        t.depth_gpu = DEPTH_GPU;
        t.depth_pitch = W_;
        e.alloc = HostAlloc;
        e.alloc_raw = NULL;
        e.free = HostFree;
        e.wait_idle = HostIdle;
        e.env = NULL;
        CHECK_INT(Core_Init(c, &w[i].cs, &e, &t, TEX_GPU, w[i].vram + TEX_GPU / 4, TEX_SIZE), GL_NO_ERROR);
        Core_Viewport(c, 0, 0, W_, H_);
        Core_Enable(c, GL_DITHER, 0);
        Sim_Init(&w[i].sim, w[i].vram, 0, VRAM_SIZE, 1, 1);
    }
    R2Chk_Reset(&chk);
    memset(&fog, 0, sizeof(fog));
    nhist = 0;
}

/* --- the GL state both worlds have --------------------------------------------------- */

static float tx, ty, scale;             /* the modelview's move, the projection's extent */
static ULONG lit, nlights, fogged, clipped, texmat;

static void Matrices(void)
{
    struct Core *c;
    ULONG i;

    for (i = 0; i < 2; i++)
    {
        c = &w[i].core;
        Core_MatrixMode(c, GL_PROJECTION);
        Core_LoadIdentity(c);
        Core_Ortho(c, 0.0, W_ * scale, 0.0, H_ * scale, -1.0, 1.0);
        Core_MatrixMode(c, GL_MODELVIEW);
        Core_LoadIdentity(c);
        Core_Translatef(c, tx, ty, 0.0f);
    }
}

static void Lights(void)
{
    struct Core *c;
    ULONG i, l;
    float v[4];

    for (l = 0; l < nlights; l++)
    {
        for (i = 0; i < 4; i++)
            v[i] = RndF();
        for (i = 0; i < 2; i++)
        {
            c = &w[i].core;
            Core_Enable(c, GL_LIGHT0 + l, 1);
            Core_Lightfv(c, GL_LIGHT0 + l, GL_DIFFUSE, v, 4);
            Core_Lightfv(c, GL_LIGHT0 + l, GL_AMBIENT, v, 4);
            Core_Lightfv(c, GL_LIGHT0 + l, GL_POSITION, v, 4);
        }
    }
    for (l = nlights; l < 8; l++)
        for (i = 0; i < 2; i++)
            Core_Enable(&w[i].core, GL_LIGHT0 + l, 0);
}

static void Material(void)
{
    float v[4];
    ULONG i;

    for (i = 0; i < 4; i++)
        v[i] = RndF();
    for (i = 0; i < 2; i++)
    {
        Core_Materialfv(&w[i].core, GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, v, 4);
        Core_LightModelfv(&w[i].core, GL_LIGHT_MODEL_AMBIENT, v, 4);
    }
}

static void FogColour(void)
{
    float v[4];
    ULONG i;

    for (i = 0; i < 4; i++)
        v[i] = RndF();
    for (i = 0; i < 2; i++)
        Core_Fogfv(&w[i].core, GL_FOG_COLOR, v, 4);
}

static void Fog(void)
{
    float s, e, m;
    ULONG i;

    m = (float) GL_LINEAR;
    s = RndF() * 8.0f;
    e = 9.0f + RndF() * 50.0f;
    for (i = 0; i < 2; i++)
    {
        Core_Fogfv(&w[i].core, GL_FOG_MODE, &m, 1);
        Core_Fogfv(&w[i].core, GL_FOG_START, &s, 1);
        Core_Fogfv(&w[i].core, GL_FOG_END, &e, 1);
    }
}

static void Plane(void)
{
    double eq[4];
    ULONG i;

    eq[0] = (double) RndF();
    eq[1] = (double) RndF();
    eq[2] = 0.0;
    eq[3] = 1000.0;                     /* cuts nothing */
    for (i = 0; i < 2; i++)
        Core31_ClipPlane(&w[i].core, GL_CLIP_PLANE0 + Rnd(1), eq);
}

static void Both(ULONG cap, ULONG on)
{
    ULONG i;

    for (i = 0; i < 2; i++)
        Core_Enable(&w[i].core, cap, on);
}

static void PlaneOn(ULONG on)
{
    ULONG i;

    clipped = on;
    for (i = 0; i < 2; i++)
        CHECK_INT(Core31_Enable(&w[i].core, GL_CLIP_PLANE0, on), 1);
}

/* the state a scene starts with */
static void State(void)
{
    static UBYTE texel[4 * 4 * 4];
    ULONG i;

    tx = ty = 0.0f;
    scale = 1.0f;
    lit = nlights = fogged = clipped = texmat = 0;
    memset(texel, 255, sizeof(texel));
    for (i = 0; i < 2; i++)
    {
        Core_ClearColor(&w[i].core, 0.0f, 0.0f, 0.0f, 0.0f);
        Core_BindTexture(&w[i].core, GL_TEXTURE_2D, 1);
        Core_TexImage2D(&w[i].core, GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    }
    Matrices();
}

/* --- the programs' side --------------------------------------------------------------- */

static void Load(ULONG n)
{
    const char *why = NULL;

    if (prog[n].p == NULL)
        prog[n].p = VProgL_NewProg(&w[A].core);
    CHECK(prog[n].p != NULL);
    CHECK_INT(VProgL_Load(&w[A].core, prog[n].p, prog[n].blob, prog[n].size, &why), 0);
    CHECK_INT(prog[n].p->lg != NULL, n >= FIRST_LARGE && n < SMALL93);
    if (bound == n)
        VProg_Bind(&w[A].core, prog[n].p);          /* as lib/rglprog.c ProgramString */
}

static void Use(ULONG n)
{
    if (n == FF)
    {
        if (enabled)
            VProg_Enable(&w[A].core, 0);
        enabled = 0;
        return;
    }
    if (prog[n].p == NULL)
        Load(n);
    if (bound != n)
        VProg_Bind(&w[A].core, prog[n].p);
    bound = n;
    if (!enabled)
        VProg_Enable(&w[A].core, 1);
    enabled = 1;
}

static void Local(ULONG n, ULONG row, float x, float y, float z, float u)
{
    float v[4];

    v[0] = x; v[1] = y; v[2] = z; v[3] = u;
    if (bound != n)
        VProg_Bind(&w[A].core, prog[n].p);          /* glBindProgramARB, as a program has to */
    bound = n;
    CHECK_INT(VProgL_Local(&w[A].core, row, v), 0);
    memcpy(prog[n].local[row], v, sizeof(v));
}

static void EnvRow(ULONG row, float x, float y, float z, float u)
{
    float v[4];

    v[0] = x; v[1] = y; v[2] = z; v[3] = u;
    CHECK_INT(VProgL_Env(&w[A].core, row, v), 0);
    memcpy(env[row], v, sizeof(v));
}

/* a row of program n's own kind */
static void SetRow(ULONG n, ULONG row)
{
    if (n == PALETTE)
    {
        /* a part's matrix: moved by nothing or two pixels */
        Local(n, row, row % 3 == 0 ? 1.0f : 0.0f, row % 3 == 1 ? 1.0f : 0.0f, row % 3 == 2 ? 1.0f : 0.0f,
              row % 3 == 2 ? 0.0f : 2.0f * (float) Rnd(2));
    }
    else if (n == ROWS || n > NPROG)
        Local(n, n == OWN96 ? 96 + row : row, 2.0f * (float) Rnd(2), 2.0f * (float) Rnd(2), RndF() * 0.5f, RndF() * 0.5f);
    else if (n == MAX_)
        Local(n, row, 2.0f * (float) Rnd(2), 2.0f * (float) Rnd(2), RndF() / 128.0f, RndF() / 128.0f);
    else
        Local(n, row, RndF() / 128.0f, RndF() / 128.0f, RndF() / 128.0f, 0.0f);
}

static ULONG RowsOf(ULONG n)
{
    return n > NPROG ? prog[n].rel : n == PALETTE ? 84 : (n == ROWS || n == MAX_) ? 187 : n == BOTH_ ? 122 : n == HIGH ? 192 : 0;
}

static void SetRows(ULONG n)
{
    ULONG i;

    if (n == FF)
        return;
    if (prog[n].p == NULL)
        Load(n);
    for (i = 0; i < RowsOf(n); i++)
        SetRow(n, i);
}

/* --- what the picture has to be --------------------------------------------------------- */

static ULONG want[H_][W_];              /* 0xRRGGBB, y up */
static struct Sim scratch;
static ULONG draws[NPROG + 1], quads, ff_vecs[5], rows_checked;

static ULONG Pixel(ULONG i, ULONG x, ULONG y)
{
    return Sim_Pixel(&w[i].sim, COLOR_GPU, W_, R_COLOR_FORMAT_ARGB8888, x, H_ - 1 - y);
}

static ULONG Far(ULONG a, ULONG b)
{
    LONG d, k, m;

    m = 0;
    for (k = 0; k < 24; k += 8)
    {
        d = (LONG) ((a >> k) & 255) - (LONG) ((b >> k) & 255);
        if (d < 0)
            d = -d;
        if (d > m)
            m = d;
    }
    return m > 1;
}

/* the whole back buffer; from: another buffer's (the screen's) */
static ULONG Wrong(ULONG gpu)
{
    ULONG x, y, bad;

    bad = 0;
    for (y = 0; y < H_; y++)
        for (x = 0; x < W_; x++)
            bad += Far(Sim_Pixel(&w[A].sim, gpu, W_, R_COLOR_FORMAT_ARGB8888, x, H_ - 1 - y), want[y][x]);
    return bad;
}

static void Mtx(float *o, const float *a, const float *b)       /* o = a * b, column-major */
{
    ULONG i, j;

    for (i = 0; i < 4; i++)
        for (j = 0; j < 4; j++)
            o[j * 4 + i] = a[i] * b[j * 4] + a[4 + i] * b[j * 4 + 1] + a[8 + i] * b[j * 4 + 2]
                         + a[12 + i] * b[j * 4 + 3];
}

static ULONG VecAt(ULONG row)
{
    return row < 96 ? row : 0x100 + row - 96;
}

/* After a program's draw: its rows in the vector memory, against what the
 * simulator's own loader makes of the blob and GL's state; then the program
 * run on the quad's corners says where the quad is and its colour */
static void ProgramSays(ULONG n, const float (*pos)[4], const float *col)
{
    static ULONG ins[128 * 4];
    static float par[192 * 4];
    struct SimRvpState gl;
    struct SimPvsResult res;
    struct Core *c;
    float in[64], mvp[16], x[4], y[4], x0, x1, y0, y1;
    ULONG i, k, cnt, np, first, bad, px, py, rgb;
    float f, g;

    c = &w[A].core;
    memset(&gl, 0, sizeof(gl));
    gl.local = &prog[n].local[0][0];
    gl.env = &env[0][0];
    gl.high = 1;
    gl.mtx[RVP_MTX_MODELVIEW] = c->mv[c->mv_top].m;
    gl.mtx[RVP_MTX_PROJECTION] = c->proj[c->proj_top].m;
    Mtx(mvp, c->proj[c->proj_top].m, c->mv[c->mv_top].m);
    gl.mtx[RVP_MTX_MVP] = mvp;
    Sim_Init(&scratch, NULL, 0, 0, 1, 1);
    CHECK_INT(Sim_LoadRvp(&scratch, prog[n].blob, prog[n].size, &gl), 0);
    np = (scratch.reg[R2PVS_VAP_PVS_CNTL_2 / 4] >> R2PVS_CNTL_2_PARAM_COUNT_SHIFT) & 0xff;
    cnt = (w[A].sim.reg[R2PVS_VAP_PVS_CNTL_2 / 4] >> R2PVS_CNTL_2_PARAM_COUNT_SHIFT) & 0xff;
    CHECK(cnt >= np && cnt <= 192);
    first = cnt - np;                   /* the bank the core chose */
    CHECK(first == 0 || first == 96);
    bad = 0;
    for (i = 0; i < np && cnt <= 192; i++)
        for (k = 0; k < 4; k++)
        {
            f = scratch.vec[VecAt(i) * 4 + k];
            g = w[A].sim.vec[VecAt(first + i) * 4 + k];
            par[i * 4 + k] = f;
            if (!(fabsf(f - g) <= 1.0e-5f * (1.0f + fabsf(f))))
            {
                if (bad == 0 && tk_fail < 20)
                    printf("  %s: row %lu.%lu is %g, want %g\n", prog[n].name, (unsigned long) i,
                           (unsigned long) k, (double) g, (double) f);
                bad++;
            }
        }
    CHECK_INT(bad, 0);
    rows_checked += np;
    for (i = 0; i < 128; i++)
        for (k = 0; k < 4; k++)
            ins[i * 4 + k] = scratch.vecraw[((i < 64 ? 0x080 : 0x180 - 64) + i) * 4 + k];
    cnt = ((scratch.reg[R2PVS_VAP_PVS_CNTL_1 / 4] >> R2PVS_CNTL_1_PROGRAM_END_SHIFT) & 0x7f) + 1;
    rgb = 0;
    for (i = 0; i < 4; i++)
    {
        memset(in, 0, sizeof(in));
        for (k = 0; k < 16; k++)
            in[k * 4 + 3] = 1.0f;
        memcpy(in + R2PVS_IN_POS * 4, pos[i], 16);
        memcpy(in + R2PVS_IN_COLOR0 * 4, col, 16);
        CHECK_INT(Sim_PvsRunCntl(ins, cnt, par, np, scratch.reg[R2PVS_VAP_PVS_CNTL_1 / 4],
                                 scratch.reg[R2PVS_VAP_PVS_CNTL_2 / 4], in, &res), 0);
        x[i] = (res.out[SIM_PVS_OUT_POS][0] + 1.0f) * 0.5f * W_;
        y[i] = (res.out[SIM_PVS_OUT_POS][1] + 1.0f) * 0.5f * H_;
        rgb = 0;
        for (k = 0; k < 3; k++)
        {
            f = res.out[SIM_PVS_OUT_COLOR0][k];
            f = f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f;
            rgb = (rgb << 8) | (ULONG) (f * 255.0f + 0.5f);
        }
    }
    x0 = floorf(x[0] + 0.5f);
    y0 = floorf(y[0] + 0.5f);
    x1 = floorf(x[2] + 0.5f);
    y1 = floorf(y[2] + 0.5f);
    CHECK(x0 >= 0.0f && x1 <= W_ && y0 >= 0.0f && y1 <= H_ && x1 > x0 && y1 > y0);
    CHECK(fabsf(x[0] - x0) < 0.01f && fabsf(y[2] - y1) < 0.01f);
    bad = 0;
    for (py = (ULONG) y0; py < (ULONG) y1 && py < H_; py++)
        for (px = (ULONG) x0; px < (ULONG) x1 && px < W_; px++)
        {
            want[py][px] = rgb;
            bad += Far(Pixel(A, px, py), rgb);
        }
    if (bad != 0 && tk_fail < 20)
        printf("  %s: %lu pixels at %g,%g are %06lx, want %06lx\n", prog[n].name, (unsigned long) bad,
               (double) x0, (double) y0, (unsigned long) Pixel(A, (ULONG) x0, (ULONG) y0), (unsigned long) rgb);
    CHECK_INT(bad, 0);
}

/* n vectors from at on, and their copies in the second bank (the clip planes
 * have none), are the reference's */
static void Vectors(ULONG at, ULONG n, ULONG kind)
{
    ULONG i, bank;

    for (bank = 0; bank < (at == 0x60 ? 1UL : 0x200UL); bank += 0x100)
        for (i = at * 4; i < (at + n) * 4; i++)
            if (w[A].sim.vecraw[bank * 4 + i] != w[B].sim.vecraw[bank * 4 + i])
            {
                if (tk_fail < 20)
                    printf("  the fixed function's vector 0x%03lx is not its own\n",
                           (unsigned long) (bank + i / 4));
                CHECK(0);
                return;
            }
    CHECK(1);
    ff_vecs[kind] += n;
}

static void FixedSays(ULONG x, ULONG y, ULONG wd, ULONG ht, ULONG lost)
{
    ULONG px, py, l, k, bad;

    Vectors(R_VS_MATRIX_2_MVP, 4, 0);
    if (lit)
    {
        Vectors(R_VS_MATRIX_0_MV, 8, 1);        /* the modelview and its inverse */
        for (k = 0x28; k < 0x58; k += 8)
            for (l = 0; l < nlights; l++)
                Vectors(k + l, 1, 1);
        Vectors(0x5c, 1, 1);
        Vectors(0x5e, 1, 1);
        Vectors(0xb0, 8, 1);                    /* the materials */
    }
    if (fogged)
        Vectors(0x5d, 1, 2);
    if (clipped && !lost)       /* (they go out ahead of the draw alone: core31.c) */
        Vectors(0x60, 1, 3);
    if (texmat)
        Vectors(R_VS_MATRIX_3_TEX0, 4, 4);
    bad = 0;
    for (py = y; py < y + ht; py++)
        for (px = x; px < x + wd; px++)
        {
            want[py][px] = Pixel(B, px, py);
            bad += Far(Pixel(A, px, py), want[py][px]);
        }
    CHECK_INT(bad, 0);
    CHECK(Pixel(B, x + wd / 2, y + ht / 2) != 0);
}

/* --- drawing ------------------------------------------------------------------------------ */

/* how 0: glBegin; 1, 2: glDrawArrays, glDrawElements, vertex by vertex; 3, 4:
 * as the library calls them (lib/rgl31.c AutoDraw), which lock from 2 quads
 * on, and from 3, where no normal is read (autolock.c) */
#define HOWS 5
static ULONG own_locks;

static void Quads(struct Core *c, ULONG how, const float (*pos)[4], const UBYTE *col, ULONG times)
{
    struct CoreAuto a;
    static float vtx[3000 * 6][3];
    static UBYTE rgba[3000 * 6][4];
    static UWORD idx[3000 * 6];
    static const ULONG order[6] = { 0, 1, 2, 0, 2, 3 };
    ULONG i, k, own;

    if (how == 0)
    {
        Core_Begin(c, GL_QUADS);
        Core_Color4ub(c, col[0], col[1], col[2], col[3]);
        Core_Normal3f(c, 0.0f, 0.0f, 1.0f);
        for (i = 0; i < times; i++)
            for (k = 0; k < 4; k++)
                Core_Vertex3f(c, pos[k][0], pos[k][1], 0.0f);
        Core_End(c);
        return;
    }
    for (i = 0; i < times * 6; i++)
    {
        vtx[i][0] = pos[order[i % 6]][0];
        vtx[i][1] = pos[order[i % 6]][1];
        vtx[i][2] = 0.0f;
        memcpy(rgba[i], col, 4);
        idx[i] = (UWORD) i;
    }
    Core_Normal3f(c, 0.0f, 0.0f, 1.0f);
    Core_VertexPointer(c, 3, GL_FLOAT, 0, vtx);
    Core_ColorPointer(c, 4, GL_UNSIGNED_BYTE, 0, rgba);
    Core_EnableClientState(c, GL_VERTEX_ARRAY, 1);
    Core_EnableClientState(c, GL_COLOR_ARRAY, 1);
    if (how == 1)
        Core_DrawArrays(c, GL_TRIANGLES, 0, (LONG) (times * 6));
    else if (how == 2)
        Core_DrawElements(c, GL_TRIANGLES, (LONG) (times * 6), GL_UNSIGNED_SHORT, idx);
    else
    {
        k = c->stat_lock_draws;
        own = 0;
        if (how == 3)
            Core_DrawArraysX(c, GL_TRIANGLES, 0, (LONG) (times * 6));
        else
        {
            own = Core_AutoElements(c, &a, GL_TRIANGLES, (LONG) (times * 6), GL_UNSIGNED_SHORT, idx);
            Core_DrawElementsX(c, GL_TRIANGLES, (LONG) (times * 6), GL_UNSIGNED_SHORT, idx);
            if (own)
                Core_AutoDone(c, &a);
        }
        CHECK((c->stat_lock_draws != k) == (times >= (how == 3 ? 2UL : 3UL) && !c->vnorm));
        CHECK_INT(c->lock_count, 0);
        own_locks += c->stat_lock_draws != k;
    }
    Core_EnableClientState(c, GL_VERTEX_ARRAY, 0);
    Core_EnableClientState(c, GL_COLOR_ARRAY, 0);
}

/* A quad of 8 x 8 pixels in cell cx, cy (12 x 12 each) with program n or the
 * fixed function, drawn times over: a long one meets the buffer's end */
static void Draw(ULONG n, ULONG cx, ULONG cy, ULONG how, ULONG times, ULONG alpha)
{
    float pos[4][4], col[4];
    UBYTE rgba[4];
    struct Core *c;
    ULONG k, x, y, lost;

    c = &w[A].core;
    lost = forgets;
    Use(n);
    x = cx * 12 + 1;
    y = cy * 12 + 1;
    for (k = 0; k < 4; k++)
    {
        pos[k][0] = (float) (x + ((k == 1 || k == 2) ? 8 : 0)) * scale - tx;
        pos[k][1] = (float) (y + (k >= 2 ? 8 : 0)) * scale - ty;
        pos[k][2] = 0.0f;
        pos[k][3] = 1.0f;
    }
    rgba[0] = (UBYTE) Rnd(120);
    rgba[1] = (UBYTE) Rnd(120);
    rgba[2] = (UBYTE) (40 + Rnd(200));
    rgba[3] = (UBYTE) alpha;
    for (k = 0; k < 4; k++)
        col[k] = (float) rgba[k] / 255.0f;
    if (Core31_Active(c))
        CHECK_INT(Core31_Prep(c), R2_OK);
    if (VProg_Enabled(c))
    {
        k = (ULONG) (w[A].cs.ptr - w[A].stream);
        x = submits;
        flush_at = k;
        CHECK_INT(VProg_Prepare(c), 0);
        /* one flush at most, ahead of everything it sends (audit vcore-11) */
        CHECK(submits - x <= 1);
        CHECK_INT(flush_at, k);
        k = (ULONG) (w[A].cs.ptr - w[A].stream) - (submits != x ? 0UL : k);
        if (k > room_used)
            room_used = k;
        CHECK(k <= c->vp->room);
        x = cx * 12 + 1;
    }
    Quads(c, how, (const float (*)[4]) pos, rgba, times);
    if (Core31_Active(c))
        Core31_Post(c);
    draws[n]++;
    quads += times;
    CHECK_INT(Core_GetError(c), GL_NO_ERROR);
    CHECK_INT(w[A].cs.error, R2_OK);
    Catch(A);
    if (n != FF)
    {
        ProgramSays(n, (const float (*)[4]) pos, col);
        return;
    }
    c = &w[B].core;
    if (Core31_Active(c))
        CHECK_INT(Core31_Prep(c), R2_OK);
    Quads(c, how, (const float (*)[4]) pos, rgba, 1);
    if (Core31_Active(c))
        Core31_Post(c);
    CHECK_INT(Core_GetError(c), GL_NO_ERROR);
    Catch(B);
    FixedSays(x, y, 8, 8, forgets != lost);
}

static void Clear(void)
{
    VProg_Quiet(&w[A].core, 1);         /* as the library's hooks (rgltable.c, rgl31.c) */
    Core_Clear(&w[A].core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    VProg_Quiet(&w[A].core, 0);
    Core_Clear(&w[B].core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    memset(want, 0, sizeof(want));
}

/* the end of a frame: the buffer goes with the present in it */
static void Frame(ULONG clear)
{
    struct CoreScreen scr;
    ULONG sends, full;

    Catch(A);
    CHECK_INT(Wrong(COLOR_GPU), 0);
    scr.gpu = SCREEN_GPU;
    scr.pitch = W_;
    scr.format = R_COLOR_FORMAT_ARGB8888;
    scr.width = W_;
    scr.height = H_;
    VProg_Quiet(&w[A].core, 1);
    w[A].cs.end = w[A].stream + bufsize;    /* the reserve (lib/card.c Card_Flush) */
    in_flush = 1;
    full = (ULONG) (w[A].cs.end - w[A].cs.ptr) < RESERVE + 100;
    sends = (w[A].core.vp != NULL) ? w[A].core.vp->stat_uploads : 0;
    Core_Present(&w[A].core, &scr, 0, 0);
    if (bound >= FIRST_LARGE && full)       /* a large program waits for its draw */
        CHECK_INT(w[A].core.vp->stat_uploads, sends);
    in_flush = 0;
    CHECK_INT(w[A].cs.error, R2_OK);
    Send();
    w[A].cs.end = w[A].stream + bufsize - RESERVE;
    VProg_Quiet(&w[A].core, 0);
    Core_Present(&w[B].core, &scr, 0, 0);
    Catch(B);
    CHECK_INT(Wrong(SCREEN_GPU), 0);
    if (clear)
        Clear();
}

/* glReadPixels: the buffer goes, the card is waited for */
static void ReadBack(void)
{
    Send();
    Core_GpuIdle(&w[A].core);
    CHECK_INT(Wrong(COLOR_GPU), 0);
}

static void Finish(const char *name)
{
    char path[128];

    Send();
    History();
    CHECK_INT(Wrong(COLOR_GPU), 0);
    CHECK_INT(w[A].sim.unsupported, 0);
    CHECK_INT(w[B].sim.unsupported, 0);
    if (w[A].sim.pvs_errors != 0)
        printf("  %s: %lu program faults, the first %s at %lu\n", name,
               (unsigned long) w[A].sim.pvs_errors, Sim_PvsFaultName(w[A].sim.pvs_first),
               (unsigned long) w[A].sim.pvs_first_at);
    CHECK_INT(w[A].sim.pvs_errors, 0);
    snprintf(path, sizeof(path), "build/host/vplarge-%s.ppm", name);
    Sim_WritePPM(&w[A].sim, path, COLOR_GPU, W_, R_COLOR_FORMAT_ARGB8888, W_, H_);
}

/* --- the tests ------------------------------------------------------------------------------ */

static ULONG At(void)
{
    return (ULONG) (w[A].cs.ptr - w[A].stream);
}

/* Every program alone: the colours, what a draw, a switch and a frame cost */
static void test_each(void)
{
    ULONG n, at, first, again, other, frame, fixed, small, sends, vecs, i;

    printf("  dwords: %-10s %6s %6s %6s %6s\n", "program", "first", "again", "switch", "frame");
    small = 0;
    fixed = 0;
    for (n = 0; n <= NPROG; n++)
    {
        Fresh(65536);
        State();
        Clear();
        SetRows(n);
        for (i = 0; i < 192; i++)
            EnvRow(i, RndF() / 64.0f, RndF() / 64.0f, 0.0f, 0.0f);
        i = (n == 3) ? 1 : 3;           /* the one before */
        Draw(i, 0, 0, 0, 1, 0);
        at = At();
        Draw(n, 1, 0, 0, 1, prog[n].rel ? 3 : 0);
        first = At() - at;
        at = At();
        sends = w[A].core.vp->stat_uploads;
        vecs = w[A].core.vp->stat_param_vecs;
        Draw(n, 2, 0, 0, 1, prog[n].rel ? 81 : 0);
        again = At() - at;              /* nothing but the draw */
        CHECK_INT(w[A].core.vp->stat_uploads, sends);
        CHECK_INT(w[A].core.vp->stat_param_vecs, vecs);
        Draw((n == 3) ? 1 : 3, 0, 1, 0, 1, 0);
        at = At();
        Draw(n, 1, 1, 0, 1, prog[n].rel ? 6 : 0);
        other = At() - at - again;
        /* a frame: present, clear, the first draw behind it */
        Frame(1);
        sends = w[A].core.vp->stat_uploads;
        vecs = w[A].core.vp->stat_param_vecs;
        Draw(n, 3, 0, 0, 1, prog[n].rel ? 9 : 0);
        if (n >= FIRST_LARGE)
        {
            /* once: neither the present's nor the clear's state block sent it */
            CHECK_INT(w[A].core.vp->stat_uploads, sends + 1);
            CHECK_INT(w[A].core.vp->stat_param_vecs, vecs + prog[n].p->nparams);
        }
        /* and what it adds to a frame of two draws */
        sends = w[A].core.vp->stat_uploads;
        vecs = w[A].core.vp->stat_param_vecs;
        at = nhist + At();
        for (i = 0; i < 3; i++)
        {
            Frame(1);
            Draw(n, i, 2, 0, 1, prog[n].rel ? 9 * i : 0);
            Draw(n, i, 3, 0, 1, prog[n].rel ? 9 * i : 0);
        }
        frame = (nhist + At() - at) / 3;
        sends = w[A].core.vp->stat_uploads - sends;
        vecs = w[A].core.vp->stat_param_vecs - vecs;
        if (n == FF)
            fixed = frame;
        printf("          %-10s %6lu %6lu %6lu %6lu   (code %lu times, %lu rows in 3 frames)\n", prog[n].name,
               (unsigned long) first, (unsigned long) again, (unsigned long) other,
               (unsigned long) (frame - fixed), (unsigned long) sends, (unsigned long) vecs);
        if (n >= FIRST_LARGE)
            CHECK_INT(sends, 3);
        else
            small = other > small ? other : small;
        CHECK(other <= VPL_SEND_MAX);
        Finish(prog[n].name);
    }
    CHECK(small <= VP_SEND_MAX);
}

/* A row's change sends that row; below 96 of a program with rows above, the
 * row 96 further on goes again, because the first write landed there too */
static void test_rows(void)
{
    ULONG vecs, r;
    static const ULONG low[] = { 0, 40, 63, 64, 90, 86, 88, 91 };

    Fresh(65536);
    State();
    Clear();
    SetRows(ROWS);
    Draw(ROWS, 0, 0, 0, 1, 0);
#define VECS(want_) \
    do { vecs = w[A].core.vp->stat_param_vecs; \
         Draw(ROWS, 1, 1, 0, 1, r); \
         CHECK_INT(w[A].core.vp->stat_param_vecs - vecs, want_); } while (0)
    for (r = 0; r < 8; r++)
    {
        Local(ROWS, low[r], 0.0f, 2.0f, 0.25f + (float) r / 64.0f, 0.5f);
        VECS(2);                                    /* it and its echo */
    }
    for (r = 96; r < 187; r += 9)
    {
        Local(ROWS, r, 2.0f, 0.0f, 0.125f + (float) r / 256.0f, 0.5f);
        VECS(1);
    }
    r = 95;
    Local(ROWS, 95, 2.0f, 0.0f, 0.1f, 0.2f);
    Local(ROWS, 96, 2.0f, 0.0f, 0.3f, 0.4f);        /* two runs: a bank each */
    VECS(3);                                        /* 95, 96, 191 */
    Local(ROWS, 10, 0.0f, 0.0f, 0.1f, 0.2f);
    Local(ROWS, 12, 0.0f, 0.0f, 0.3f, 0.4f);        /* the gap of one goes along: 10..12 */
    VECS(6);
    VECS(0);                                        /* the same value again: nothing */
    Local(ROWS, 12, 0.0f, 0.0f, 0.3f, 0.4f);
    VECS(0);
    tx = 3.0f;                                      /* the matrix: rows 188..191 */
    Matrices();
    VECS(1);                                        /* its first row alone differs */
    scale = 2.0f;
    Matrices();
    VECS(2);                                        /* its first two */
    /* 126 rows: the echo stops at the last one */
    SetRows(BOTH_);
    Draw(BOTH_, 3, 3, 0, 1, 0);
    vecs = w[A].core.vp->stat_param_vecs;
    Local(BOTH_, 0, 0.1f, 0.0f, 0.0f, 0.0f);        /* row 4, and row 100 */
    Local(BOTH_, 60, 0.0f, 0.1f, 0.0f, 0.0f);       /* row 64; 160 does not exist */
    Draw(BOTH_, 4, 3, 0, 1, 0);
    CHECK_INT(w[A].core.vp->stat_param_vecs - vecs, 3);
    Finish("rows");
}

/* Rows 88..95 and 184..191 with fog on: a glFog while the program runs
 * writes the fixed function's fog vector, 0x05d, over row 93 (and 189) */
static void test_fog(void)
{
    ULONG r, k, vecs;

    Fresh(65536);
    State();
    Clear();
    SetRows(MAX_);
    fogged = 1;
    Both(GL_FOG, 1);
    for (k = 0; k < 5; k++)
    {
        Draw(FF, k, 0, 0, 1, 255);
        Fog();
        for (r = 88; r < 96; r++)
            Draw(MAX_, r - 88, 1 + k, 0, 1, r);
        vecs = w[A].core.vp->stat_param_vecs;
        Draw(MAX_, 8, 1 + k, 0, 1, 93);
        CHECK_INT(w[A].core.vp->stat_param_vecs, vecs);
        Fog();                                      /* it runs on */
        if (k & 1)                                  /* sent ahead of the draw's own prepare */
            CHECK_INT(Core_Validate(&w[A].core), R2_OK);
        Draw(MAX_, 9, 1 + k, 0, 1, 93);
        CHECK_INT(w[A].core.vp->stat_param_vecs, vecs + 192);
        Draw(FF, k, 6, 0, 1, 255);                  /* the vector is the fog's again */
    }
    Finish("fog");
}

/* how often the fog's vector was written from dword at of A's buffer on */
static ULONG FogVectors(ULONG at)
{
    ULONG h, n, hits;

    n = At();
    for (hits = 0; at < n; )
    {
        h = R2Cs_Swap32(w[A].stream[at]);
        hits += h == R2_PKT0(R_SE_TCL_VECTOR_INDX_REG, 0)
                && (R2Cs_Swap32(w[A].stream[at + 1]) & 0xffffUL) == 0x5d;
        at += (h >> 30) == 2 ? 1 : 2 + ((h >> 16) & 0x3fffUL);
    }
    return hits;
}

/* The fixed function's fog around a program, nothing said about the fog in
 * between: row 93 of a program in the second bank is 0x15d, where the fixed
 * function reads its vector (r200sim.c FF_COPY), and row 93 of one from row 0
 * on lands there too. Until 2026-12-27 a small program's was left there, and
 * the fogged draws behind it had its parameter for the fog to the frame's end */
static void test_fogrow(void)
{
    ULONG n, way, at, wrote;

    for (n = 1; n <= NALL; n++)
        for (way = 0; way < 5; way++)
        {
            Fresh(65536);
            State();
            Clear();
            SetRows(n);
            fogged = 1;
            Both(GL_FOG, 1);
            Fog();
            Draw(FF, 0, way, 0, 1, 255);
            Draw(n, 1, way, 0, 1, prog[n].rel ? 6 : 0);
            wrote = prog[n].p->nparams > 93;
            CHECK_INT(wrote, n != SMALL93 && RowsOf(n) >= 89 && n != HIGH);
            if (way == 1)                           /* a program with few rows, then it goes */
                Draw(3, 2, way, 0, 1, 0);
            else if (way == 2)                      /* rows of its own again, not all of them */
            {
                if (RowsOf(n) != 0)
                    SetRow(n, 3);
                Draw(n, 2, way, 0, 1, prog[n].rel ? 3 : 0);
            }
            else if (way == 3)                      /* no program bound */
            {
                VProg_Bind(&w[A].core, NULL);
                bound = 0;
            }
            else if (way == 4)                      /* its first draw without the fog */
            {
                fogged = 0;
                Both(GL_FOG, 0);
                at = At();
                Draw(FF, 3, way, 0, 1, 255);
                CHECK_INT(FogVectors(at), 0);
                fogged = 1;
                Both(GL_FOG, 1);
                wrote = 1;                          /* (forgotten with everything else, it goes out here) */
            }
            at = At();
            Draw(FF, 4, way, 0, 1, 255);
            CHECK_INT(FogVectors(at), wrote);
            at = At();
            Draw(FF, 5, way, 0, 1, 255);
            CHECK_INT(FogVectors(at), 0);           /* once */
            Draw(n, 6, way, 0, 1, prog[n].rel ? 9 : 0);
            Draw(FF, 7, way, 0, 1, 255);
            Finish("fogrow");
        }
}

/* the draws of n and m with the fog going on, off and into other colours
 * between them; changes: the draws, clears and presents that had another fog
 * than the one before them */
static void FogTurns(ULONG n, ULONG m, ULONG how)
{
    ULONG cell, alpha, vecs;

#define FDRAW(p, changes_) \
    do { alpha = prog[p].rel ? 6 : 0; Draw(p, cell % 10, cell / 10, how, how >= 3 ? 4 : 1, alpha); cell++; \
         Send(); CHECK_INT(fog.changes, changes_); } while (0)
#define FOG_(on) do { fogged = on; Both(GL_FOG, on); } while (0)
    cell = 0;
    Fresh(65536);
    State();
    Clear();
    SetRows(n);
    SetRows(m);
    FDRAW(n, 0);
    FOG_(1);                                        /* the vector for the first time, over row 93 */
    FDRAW(n, 1);
    FDRAW(n, 1);
    FogColour();
    FDRAW(n, 2);
    Fog();                                          /* its end: no switch */
    FDRAW(n, 2);
    FOG_(0);
    FDRAW(n, 3);
    FOG_(1);
    FDRAW(n, 4);
    Clear();
    cell = 0;
    FDRAW(n, 6);                                    /* off for the clear, on again */
    Frame(0);
    FDRAW(n, 8);
    Frame(1);
    cell = 0;
    FDRAW(n, 10);                                   /* the clear found it off */
    FOG_(0);
    FDRAW(m, 11);                                   /* the other program and the switch at once */
    FOG_(1);
    FDRAW(n, 12);
    FDRAW(m, 12);
    FogColour();
    Fog();
    FDRAW(n, 13);
    FOG_(0);
    Clear();                                        /* off, and the clear brings it to the card */
    cell = 0;
    FDRAW(m, 14);
    vecs = (w[A].core.vp != NULL) ? w[A].core.vp->stat_param_vecs : 0;
    FDRAW(m, 14);
    if (w[A].core.vp != NULL)
        CHECK_INT(w[A].core.vp->stat_param_vecs, vecs);
    /* the presents' two are behind a wait; the clear behind one of them sends
     * the state first, with the fog, and then its own */
    CHECK_INT(fog.groups, 14 - 2 + 2);
#undef FDRAW
#undef FOG_
    Finish("fogswitch");
}

static void test_fogswitch(void)
{
    ULONG n, m;

    own_locks = 0;
    for (n = 0; n <= NPROG; n++)
        for (m = 0; m <= NPROG; m++)
        {
            FogTurns(n, m, 0);
            FogTurns(n, m, 3);
            FogTurns(n, m, 4);
        }
    CHECK_INT(own_locks, 2 * (NPROG + 1) * (NPROG + 1) * 16);
}

static void Pad(ULONG left)
{
    while (w[A].cs.ptr + left + 2 <= w[A].cs.end)
        R2E_Reg(&w[A].cs, R_SE_TCL_STATE_FLUSH, 0);
}

/* lights, fog, a plane, a texture and its matrix: the longest state */
static void Everything(void)
{
    ULONG i;

    lit = fogged = texmat = 1;
    nlights = 8;
    Both(GL_LIGHTING, 1);
    Lights();
    Material();
    Both(GL_FOG, 1);
    Fog();
    PlaneOn(1);
    Plane();
    Both(GL_TEXTURE_2D, 1);
    for (i = 0; i < 2; i++)
    {
        Core_MatrixMode(&w[i].core, GL_TEXTURE);
        Core_Translatef(&w[i].core, 0.5f, 0.25f, 0.0f);
        Core_MatrixMode(&w[i].core, GL_MODELVIEW);
    }
}

/* The present with nothing left but the reserve, right behind a program's
 * draw: whatever its state block wakes has to fit. And a draw with every
 * possible rest of the buffer: it flushes first or not at all */
static void test_reserve(void)
{
    ULONG n, k, lost;

    for (n = 1; n <= NPROG; n++)
        for (lost = 0; lost < 3; lost++)
        {
            Fresh(16384);
            State();
            if (lost == 2)
            {
                Everything();
                w[A].core.sync = w[B].core.sync = 1;        /* the present in bands */
            }
            Clear();
            SetRows(n);
            for (k = 0; k < 3; k++)
            {
                Draw(n, k, 0, 0, 1, 0);
                if (lost)
                {
                    Send();                 /* P96 had the card since */
                    Forget(1);
                }
                Pad(16);
                Frame(k & 1);
                CHECK_INT(w[A].cs.error, R2_OK);
            }
            Draw(n, 4, 0, 0, 1, 0);
            for (k = 0; k < 9000; k += (n == MAX_ || n == PALETTE) ? 61 : 367)
            {
                Send();
                Forget(k & 1);
                Pad(k);
                if (k & 2)
                    Draw(FF, 6, 1, 0, 1, 255);
                Draw(n, k % 10, 2 + k % 5, 0, 1, 0);
            }
            Finish("reserve");
        }
}

/* No memory, at every allocation of a load in turn: GL_OUT_OF_MEMORY and all
 * as it was. And what a context without a large program needs. */
static void test_memory(void)
{
    const char *why;
    struct CoreVProg was, *p;
    ULONG before, n, step, e, state;
    float v[4];

    Fresh(65536);
    State();
    Clear();
    before = bytes_out;
    CHECK(VProg_State(&w[A].core) != NULL);
    Load(1);
    state = bytes_out - before;
    CHECK_INT(state, sizeof(struct CoreVPState) + sizeof(struct CoreVProg));
    /* nothing of the large ones' in a context without one */
    CHECK(w[A].core.vp->lg == NULL && w[A].core.vp->env2 == NULL && prog[1].p->lg == NULL
          && prog[1].p->local2 == NULL);
    for (n = FIRST_LARGE; n <= NPROG; n++)
        for (step = 0; step < 4; step++)
        {
            Fresh(65536);
            State();
            Clear();
            Load(1);
            Draw(1, 0, 0, 0, 1, 0);
            p = prog[1].p;
            was = *p;
            before = bytes_out;
            alloc_left = (LONG) step;
            why = NULL;
            e = VProgL_Load(&w[A].core, p, prog[n].blob, prog[n].size, &why);
            alloc_left = -1;
            if (step >= 2)
            {
                CHECK_INT(e, 0);                    /* the context's state and the object's: two */
                CHECK(p->lg != NULL);
                continue;
            }
            CHECK_INT(e, GL_OUT_OF_MEMORY);
            CHECK(why != NULL && strstr(why, "memory") != NULL);
            CHECK_INT(memcmp(&was, p, sizeof(was)), 0);
            CHECK_INT(bytes_out, before);
            Draw(1, 1, 0, 0, 1, 0);                 /* and runs on */
            Finish("memory");
        }
    /* the rows from 96 on: their memory with the first one set */
    Fresh(65536);
    State();
    Clear();
    Load(1);
    VProg_Bind(&w[A].core, prog[1].p);
    bound = 1;
    v[0] = v[1] = v[2] = v[3] = 1.0f;
    alloc_left = 0;
    before = bytes_out;
    CHECK_INT(VProgL_Env(&w[A].core, 96, v), GL_OUT_OF_MEMORY);
    CHECK_INT(VProgL_Local(&w[A].core, 191, v), GL_OUT_OF_MEMORY);
    CHECK_INT(VProgL_Env(&w[A].core, 95, v), 0);
    CHECK_INT(VProgL_Local(&w[A].core, 95, v), 0);
    alloc_left = -1;
    CHECK_INT(bytes_out, before);
    CHECK_INT(VProgL_Env(&w[A].core, 96, v), 0);
    CHECK_INT(VProgL_Local(&w[A].core, 191, v), 0);
    CHECK_INT(bytes_out, before + 2 * 96 * 16);
    CHECK_INT(VProgL_Env(&w[A].core, 192, v), GL_INVALID_VALUE);
    CHECK_INT(VProgL_Local(&w[A].core, 192, v), GL_INVALID_VALUE);
    CHECK_INT(VProgL_Env(&w[A].core, 1, NULL), GL_INVALID_VALUE);
    CHECK_INT(VProgL_Env(&w[A].core, 0xffffffffUL, v), GL_INVALID_VALUE);
    Finish("memory2");
    /* all of it goes with its owner */
    Fresh(65536);
    for (n = 0; n < 2; n++)
    {
        VProg_Free(&w[n].core);
        Core31_Free(&w[n].core);
        Core_Free(&w[n].core);
        w[n].core.cs = NULL;
    }
    CHECK_INT(bytes_out, 0);
}

static void Put32(unsigned char *b, ULONG at, ULONG v)
{
    b[4 * at + 0] = (unsigned char) (v >> 24);
    b[4 * at + 1] = (unsigned char) (v >> 16);
    b[4 * at + 2] = (unsigned char) (v >> 8);
    b[4 * at + 3] = (unsigned char) v;
}

#define HDR (RVP_HDR_SIZE / 4)

/* What does not load, over a large program that runs: GL_INVALID_OPERATION,
 * a reason, and the program draws on as it was */
static void test_refused(void)
{
    static unsigned char blob[16384];
    static const struct { ULONG at, val; const char *word; } bad[] = {
        { 0, 0x41414141UL, "" },                        /* no RVP */
        { 2, (129UL << 16) | 192, "128" },              /* instructions */
        { 2, (128UL << 16) | 193, "192" },              /* parameters */
        { 2, (0UL << 16) | 192, "" },
        { 3, (128UL << 16) | 192, "" },                 /* POS_END past the end */
        { 3, (7UL << 16) | 193, "" },                   /* bindings */
        { 4, 193UL << 16, "" },                         /* constants */
        { 1, (2UL << 16) | RVP_HDR_SIZE, "" },          /* another version */
        { HDR, 0xffffffffUL, "" },                        /* an instruction word */
        { HDR + 128 * 4 + 1, 192UL << 16, "" },           /* program.local[192] */
        { HDR + 128 * 4, (192UL << 16) | RVP_BIND_LOCAL, "" } /* row 192 */
    };
    const char *why;
    struct CoreVProg was;
    struct CoreVProgL lgwas;
    ULONG i, e, before, len;

    Fresh(65536);
    State();
    Clear();
    SetRows(MAX_);
    Draw(MAX_, 0, 0, 0, 1, 5);
    was = *prog[MAX_].p;
    lgwas = *prog[MAX_].p->lg;
    before = bytes_out;
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
    {
        memset(blob, 0, sizeof(blob));
        memcpy(blob, vp_vplmax, sizeof(vp_vplmax));
        Put32(blob, bad[i].at, bad[i].val);
        /* long enough for what it says: the refusal is the limit's */
        len = (i == 1 || i == 2 || i == 5 || i == 6) ? sizeof(blob) : sizeof(vp_vplmax);
        why = NULL;
        e = VProgL_Load(&w[A].core, prog[MAX_].p, blob, len, &why);
        if (e != GL_INVALID_OPERATION)
            printf("  case %lu\n", (unsigned long) i);
        CHECK_INT(e, GL_INVALID_OPERATION);
        CHECK(why != NULL && why[0] != 0 && strstr(why, "memory") == NULL);
        CHECK(why != NULL && strstr(why, bad[i].word) != NULL);
        CHECK_INT(memcmp(&was, prog[MAX_].p, sizeof(was)), 0);
        CHECK_INT(memcmp(&lgwas, prog[MAX_].p->lg, sizeof(lgwas)), 0);
        CHECK_INT(bytes_out, before);
    }
    for (len = 0; len < sizeof(vp_vplmax); len += (len < 40 ? 1 : 97))
    {
        why = NULL;
        CHECK_INT(VProgL_Load(&w[A].core, prog[MAX_].p, vp_vplmax, len, &why), GL_INVALID_OPERATION);
        CHECK(why != NULL && why[0] != 0);
    }
    CHECK_INT(VProgL_Load(&w[A].core, prog[MAX_].p, NULL, 1000, &why), GL_INVALID_OPERATION);
    CHECK_INT(memcmp(&was, prog[MAX_].p, sizeof(was)), 0);
    CHECK_INT(bytes_out, before);
    Draw(MAX_, 1, 0, 0, 1, 6);
    Draw(MAX_, 2, 0, 0, 1, 180);
    Finish("refused");
    /* the context's first large program is a bad one: nothing stays */
    Fresh(65536);
    State();
    Use(1);
    before = bytes_out;
    Put32(blob, HDR + 128 * 4, (192UL << 16) | RVP_BIND_LOCAL);
    CHECK_INT(VProgL_Load(&w[A].core, prog[1].p, blob, sizeof(vp_vplmax), &why), GL_INVALID_OPERATION);
    CHECK_INT(bytes_out, before);
    CHECK(w[A].core.vp->lg == NULL);
}

/* One object that is large, small, another large one: its locals stay, the
 * large one's memory does not */
static void test_sizes(void)
{
    static const ULONG order[] = { MAX_, 1, ROWS, HIGH, PALETTE, CODE, 3, BOTH_, MAX_, HIGH, 1 };
    static float shared[VPL_MAX_PARAM][4];
    struct CoreVProg *p;
    const char *why;
    ULONG i, n, before, rest;

    Fresh(65536);
    State();
    Clear();
    p = VProgL_NewProg(&w[A].core);
    CHECK(p != NULL && VProg_State(&w[A].core) != NULL);
    before = bytes_out;
    rest = 0;
    for (i = 0; i < sizeof(order) / sizeof(order[0]); i++)
    {
        n = order[i];
        prog[n].p = p;
        CHECK_INT(VProgL_Load(&w[A].core, p, prog[n].blob, prog[n].size, &why), 0);
        CHECK_INT(p->lg != NULL, n >= FIRST_LARGE);
        VProg_Bind(&w[A].core, p);
        bound = n;
        memcpy(prog[n].local, shared, sizeof(shared));
        if (n != PALETTE)                   /* (matrices: not from any row) */
            Draw(n, i % 10, i / 10, 0, 1, prog[n].rel ? 60 + 12 * i : 0);
        SetRows(n);
        Draw(FF, i % 10, 2 + i / 10, 0, 1, 255);
        Draw(n, i % 10, 4 + i / 10, 1, 2, prog[n].rel ? 3 * i : 0);
        memcpy(shared, prog[n].local, sizeof(shared));
        prog[n].p = NULL;
        if (i == 0)
            Frame(0);
        if (i == 1)
            rest = bytes_out;               /* the context's part, the locals from 96 on */
    }
    CHECK(rest > before && rest < before + 5000);
    CHECK_INT(bytes_out, rest);
    Finish("sizes");
    Use(FF);
    VProg_Bind(&w[A].core, NULL);
    VProgL_FreeProg(&w[A].core, p);
}

/* 1000 switches in random order, everything else a program may do between
 * them */
static void Turns(ULONG start, ULONG dwords, ULONG forget, ULONG switches, const char *name)
{
    ULONG n, last, done, k, r, frames, clears, reads, i;

    Fresh(dwords);
    State();
    seed = start;
    forget_in = forget;
    submits = forgets = big = 0;
    Clear();
    for (n = 1; n <= NPROG; n++)
        SetRows(n);
    for (i = 0; i < 192; i++)
        EnvRow(i, RndF() / 64.0f, RndF() / 64.0f, 0.0f, 0.0f);
    last = 0;
    frames = clears = reads = 0;
    for (done = 0; done < switches; )
    {
        n = Rnd(4) ? Rnd(NPROG + 1) : last;
        if (Rnd(8) == 0)
            n = FF;
        r = Rnd(100);
        k = prog[n].rel ? Rnd(prog[n].rel / (n == PALETTE ? 3 : 1)) * (n == PALETTE ? 3 : 1)
            : 1 + Rnd(255);
        Draw(n, Rnd(10), Rnd(7), Rnd(HOWS), r < 85 ? 1 : r < 95 ? 1 + Rnd(60) : 200 + Rnd(600), k);
        done += n != last;
        last = n;
        while (Rnd(100) < 62)
        {
            r = Rnd(100);
            if (r < 30)
            {
                /* rows of some program, bound for it */
                n = 1 + Rnd(NPROG);
                if (RowsOf(n) != 0)
                    for (k = 1 + Rnd(6); k > 0; k--)
                        SetRow(n, Rnd(RowsOf(n)));
            }
            else if (r < 36)
                EnvRow(Rnd(192), RndF() / 64.0f, RndF() / 64.0f, 0.0f, 0.0f);
            else if (r < 46)
            {
                tx = (float) Rnd(20) * 2.0f;
                ty = (float) Rnd(20) * 2.0f;
                scale = (float) (1 + Rnd(2));
                Matrices();
            }
            else if (r < 56)
            {
                Frame(Rnd(5) != 0);
                frames++;
            }
            else if (r < 62)
            {
                Clear();
                clears++;
            }
            else if (r < 65)
            {
                ReadBack();
                reads++;
            }
            else if (r < 68)
                Send();                             /* glFlush */
            else if (r < 71)
            {
                Send();                             /* P96 had the card */
                Forget(Rnd(2));
            }
            else if (r < 76)
            {
                lit = Rnd(2);
                nlights = lit ? 1 + Rnd(8) : nlights;
                Both(GL_LIGHTING, lit);
                Lights();
            }
            else if (r < 80)
                Material();
            else if (r < 84)
            {
                fogged = Rnd(2);
                Both(GL_FOG, fogged);
            }
            else if (r < 89)
            {
                Fog();
                if (Rnd(2))
                    FogColour();
            }
            else if (r < 92)
                PlaneOn(Rnd(2));
            else if (r < 94)
                Plane();
            else if (r < 98)
            {
                texmat = Rnd(2);
                Both(GL_TEXTURE_2D, texmat);
                for (i = 0; i < 2; i++)
                {
                    Core_MatrixMode(&w[i].core, GL_TEXTURE);
                    Core_LoadIdentity(&w[i].core);
                    if (texmat)
                        Core_Translatef(&w[i].core, (float) (r - 90) / 16.0f, 0.25f, 0.0f);
                    Core_MatrixMode(&w[i].core, GL_MODELVIEW);
                }
            }
            else
            {
                Load(1 + Rnd(NPROG));               /* loaded again */
            }
        }
    }
    forget_in = 0;
    Finish(name);
    printf("  %-10s %lu switches, %lu quads; %lu frames, %lu clears, %lu reads, %lu buffers of %lu, "
           "%lu times forgotten, %lu dwords asked at most\n", name, (unsigned long) done, (unsigned long) quads,
           (unsigned long) frames, (unsigned long) clears, (unsigned long) reads, (unsigned long) submits,
           (unsigned long) dwords, (unsigned long) forgets, (unsigned long) big);
}

static void test_turns(ULONG seeds)
{
    static const ULONG size[4] = { 65536, 16384, 24576, 14336 };
    char name[32];
    ULONG i, changes;

    own_locks = changes = 0;
    for (i = 0; i < seeds; i++)
    {
        snprintf(name, sizeof(name), "turns%lu", (unsigned long) i);
        Turns(1000 + 77 * i, size[i & 3], (i & 1) ? 3 : 0, i == 0 ? 1000 : 300, name);
        changes += fog.changes;
    }
    printf("  %lu draws with a lock of their own, %lu with another fog than the one before\n",
           (unsigned long) own_locks, (unsigned long) changes);
    CHECK(own_locks > 20 && changes > 50);
    printf("  a prepare took %lu dwords at most\n  draws:", (unsigned long) room_used);
    for (i = 0; i <= NPROG; i++)
    {
        printf(" %s %lu", prog[i].name, (unsigned long) draws[i]);
        CHECK(draws[i] > 20);
    }
    printf("\n  %lu rows compared; the fixed function's vectors: %lu matrices, %lu lights, %lu fog, "
           "%lu planes, %lu texture\n", (unsigned long) rows_checked, (unsigned long) ff_vecs[0],
           (unsigned long) ff_vecs[1], (unsigned long) ff_vecs[2], (unsigned long) ff_vecs[3],
           (unsigned long) ff_vecs[4]);
    for (i = 0; i < 5; i++)
        CHECK(ff_vecs[i] > 20);
}

int main(int argc, char **argv)
{
    ULONG seeds;

    setvbuf(stdout, NULL, _IOLBF, 0);
    seeds = argc > 1 ? (ULONG) atoi(argv[1]) : 4;
    test_each();
    test_rows();
    test_fog();
    test_fogrow();
    test_fogswitch();
    test_reserve();
    test_memory();
    test_refused();
    test_sizes();
    test_turns(seeds);
    return tk_done("test_vplarge");
}
