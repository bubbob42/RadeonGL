/*
 * test_vprog.c -- the core's own vertex-program and fragment-shader path
 * (src/core/vprog.c), driven as lib/rgltable.c's hooks drive it: an RVP
 * blob through VProg_Load, VProg_Bind/Enable, VProg_Prepare before each
 * draw, the core's stream rendered in r200sim and run through the checker.
 * test_pvs and test_afs load programs with the simulator's own loaders;
 * this is the path the library ships (docs/audit-2026-12-03-r200shaders.md,
 * test-2), and each of the audit's fixes has its check here:
 *
 *   frames      a program's frame = the fixed-function frame, both banks
 *   switch      two programs in one frame: the second one's code (vcore-2)
 *   texmatrix   state.matrix.texture follows the texture matrix (vcore-3)
 *   refused     a refused load leaves the object as it was (lib-5)
 *   blob        wrapped lengths and bad instruction words refused (vpc-2)
 *   inbegin     nothing emitted inside glBegin/glEnd (vcore-1)
 *   clearvap    the program bit back after a clear (vcore-5)
 *   invalid     enabled but not valid: GL_INVALID_OPERATION, no draw (lib-7)
 *   texinput    a texcoord input without its unit: refused (vpc-6)
 *   bank0off    bank 0's fixed function back after the program (vcore-10)
 *   stq         STR swizzles get r, RE_CNTL STQn_D3D (test-1, fcore-4)
 *   fsbind      unbinding the shader calls the state hook (fcore-3)
 *   cube        a cube unit's sample reads cube coordinates (fcore-5)
 *
 * PPMs go to build/host/vp-*.ppm.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include "core.h"
#include "r200reg.h"
#include "r2pvs.h"
#include "r2check.h"
#include "fshader.h"
#include "r200sim.h"
#include "vp_palette.h"
#include "vp_long.h"            /* build/host: GLBench's long.vp (tools/vpcompile.py) */

/* --- assembling (test_pvs.c's macros) ------------------------------------------ */

#define SRC(i, x, y, z, w, cls, neg) \
    ((ULONG) R2PVS_MAKE_SRC(i, R2PVS_SEL_##x, R2PVS_SEL_##y, R2PVS_SEL_##z, R2PVS_SEL_##w, \
                            R2PVS_IN_CLASS_##cls, neg))
#define T(i)        SRC(i, X, Y, Z, W, TMP, 0)
#define V(i)        SRC(i, X, Y, Z, W, ATTR, 0)
#define C(i)        SRC(i, X, Y, Z, W, PARAM, 0)
#define ZERO(s)     ((ULONG) R2PVS_ZERO(s))
#define UNUSED(s)   ((ULONG) R2PVS_UNUSED(s))
#define DST(cls, idx, mask) ((ULONG) R2PVS_MAKE_OP(0, R2PVS_OUT_CLASS_##cls, idx, mask))
#define WX          R2PVS_OUT_WRITE_X
#define WY          R2PVS_OUT_WRITE_Y
#define WZ          R2PVS_OUT_WRITE_Z
#define WW          R2PVS_OUT_WRITE_W
#define WALL        R2PVS_OUT_WRITE_ALL

static ULONG pg[R2PVS_MAX_INST * 4];
static ULONG npg;

static void Put(ULONG w0, ULONG s0, ULONG s1, ULONG s2)
{
    pg[npg * 4 + 0] = w0;
    pg[npg * 4 + 1] = s0;
    pg[npg * 4 + 2] = s1;
    pg[npg * 4 + 3] = s2;
    npg++;
}

static void I2(ULONG op, ULONG dst, ULONG s0, ULONG s1)
{
    Put(dst | op, s0, s1, UNUSED(s1));
}

static void Mov(ULONG dst, ULONG s0)
{
    Put(dst | R2PVS_OP_ADD, s0, ZERO(s0), UNUSED(ZERO(s0)));
}

static unsigned char blob[16384];

static void Put32(ULONG at, ULONG v)
{
    blob[4 * at + 0] = (unsigned char) (v >> 24);
    blob[4 * at + 1] = (unsigned char) (v >> 16);
    blob[4 * at + 2] = (unsigned char) (v >> 8);
    blob[4 * at + 3] = (unsigned char) v;
}

#define BIND(param, kind, a, b) (((ULONG) (param) << 16) | (kind)), (((ULONG) (a) << 16) | (b))

/* pg as an RVP blob; returns its size */
static ULONG MakeBlob(ULONG inputs, ULONG outputs, ULONG nparams, ULONG pos_end,
                      const ULONG *bind, ULONG nbind, const float *consts, ULONG nconst)
{
    ULONG i, at, f;

    memset(blob, 0, sizeof(blob));
    Put32(0, RVP_MAGIC);
    Put32(1, ((ULONG) RVP_VERSION << 16) | RVP_HDR_SIZE);
    Put32(2, (npg << 16) | nparams);
    Put32(3, (pos_end << 16) | nbind);
    Put32(4, nconst << 16);
    Put32(5, inputs);
    Put32(6, outputs);
    Put32(7, 0);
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
    return 4 * at;
}

/* the MVP's rows from parameters 0..3 into the position */
static void PosMvp(void)
{
    I2(R2PVS_OP_DOT, DST(POS, 0, WX), C(0), V(R2PVS_IN_POS));
    I2(R2PVS_OP_DOT, DST(POS, 0, WY), C(1), V(R2PVS_IN_POS));
    I2(R2PVS_OP_DOT, DST(POS, 0, WZ), C(2), V(R2PVS_IN_POS));
    I2(R2PVS_OP_DOT, DST(POS, 0, WW), C(3), V(R2PVS_IN_POS));
}

static const ULONG bind_mvp[] = {
    BIND(0, RVP_BIND_MATRIX, RVP_MTX_MVP, 0),
    BIND(1, RVP_BIND_MATRIX, RVP_MTX_MVP, 1),
    BIND(2, RVP_BIND_MATRIX, RVP_MTX_MVP, 2),
    BIND(3, RVP_BIND_MATRIX, RVP_MTX_MVP, 3),
    BIND(4, RVP_BIND_CONST, 0, 0)
};

#define IN_PCT  (RVP_IN_POS | RVP_IN_COLOR0 | RVP_IN_TEX0)
#define OUT_PCT (RVP_OUT_POS | RVP_OUT_COLOR0 | RVP_OUT_TEX0)

/* A: the fixed function's transform, colour and coordinates passed on */
static ULONG ProgA(void)
{
    npg = 0;
    PosMvp();
    Mov(DST(COLOR, 0, WALL), V(R2PVS_IN_COLOR0));
    Mov(DST(TEXC, 0, WALL), V(R2PVS_IN_TEX0));
    return MakeBlob(IN_PCT, OUT_PCT, 4, 3, bind_mvp, 4, NULL, 0);
}

/* B: the same, colour 0 a constant (pure green) */
static ULONG ProgB(void)
{
    static const float green[4] = { 0.0f, 1.0f, 0.0f, 1.0f };

    npg = 0;
    PosMvp();
    Mov(DST(COLOR, 0, WALL), C(4));
    Mov(DST(TEXC, 0, WALL), V(R2PVS_IN_TEX0));
    return MakeBlob(IN_PCT, OUT_PCT, 5, 3, bind_mvp, 5, green, 1);
}

/* Tm: coordinates through texture matrix 0 (parameters 4..7) */
static ULONG ProgTm(void)
{
    static const ULONG bind[] = {
        BIND(0, RVP_BIND_MATRIX, RVP_MTX_MVP, 0),
        BIND(1, RVP_BIND_MATRIX, RVP_MTX_MVP, 1),
        BIND(2, RVP_BIND_MATRIX, RVP_MTX_MVP, 2),
        BIND(3, RVP_BIND_MATRIX, RVP_MTX_MVP, 3),
        BIND(4, RVP_BIND_MATRIX, RVP_MTX_TEXTURE0, 0),
        BIND(5, RVP_BIND_MATRIX, RVP_MTX_TEXTURE0, 1),
        BIND(6, RVP_BIND_MATRIX, RVP_MTX_TEXTURE0, 2),
        BIND(7, RVP_BIND_MATRIX, RVP_MTX_TEXTURE0, 3)
    };

    npg = 0;
    PosMvp();
    Mov(DST(COLOR, 0, WALL), V(R2PVS_IN_COLOR0));
    I2(R2PVS_OP_DOT, DST(TEXC, 0, WX), C(4), V(R2PVS_IN_TEX0));
    I2(R2PVS_OP_DOT, DST(TEXC, 0, WY), C(5), V(R2PVS_IN_TEX0));
    I2(R2PVS_OP_DOT, DST(TEXC, 0, WZ), C(6), V(R2PVS_IN_TEX0));
    I2(R2PVS_OP_DOT, DST(TEXC, 0, WW), C(7), V(R2PVS_IN_TEX0));
    return MakeBlob(IN_PCT, OUT_PCT, 8, 3, bind, 8, NULL, 0);
}

/* --- the core and the sim (test_pvs.c's) ---------------------------------------- */

#define W_          320
#define H_          240
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00200000UL
#define VRAM_SIZE   0x01000000UL

static ULONG stream[200000];
static ULONG *vram;
static struct Core core;
static struct R2Cs cs;
static struct Sim sim;
static UWORD ref[W_ * H_];
static struct CoreVProg prog_a, prog_b;

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; return 0; }

/* glClear as the library does it (lib/rgltable.c Rgltab_GLClear) */
static void Clear(ULONG mask)
{
    VProg_Quiet(&core, 1);
    Core_Clear(&core, mask);
    VProg_Quiet(&core, 0);
}

static void Fresh(void)
{
    struct CoreTarget t;
    struct CoreEnv e;

    VProg_Free(&core);
    Core_Free(&core);
    memset(&core, 0, sizeof(core));
    memset(vram, 0, VRAM_SIZE);
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, 1);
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

static void Render(ULONG n, const char *name)
{
    char path[128];

    memset(vram + COLOR_GPU / 4, 0, W_ * H_ * 2);
    memset(vram + DEPTH_GPU / 4, 0, W_ * H_ * 2);
    Sim_Init(&sim, vram, 0, VRAM_SIZE, 1, 1);
    Sim_Run(&sim, stream, n);
    snprintf(path, sizeof(path), "build/host/vp-%s.ppm", name);
    Sim_WritePPM(&sim, path, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, W_, H_);
    CHECK_INT(sim.unsupported, 0);
    if (sim.pvs_errors != 0)
        printf("  %s: %lu program faults, the first %s at %lu\n", name,
               (unsigned long) sim.pvs_errors, Sim_PvsFaultName(sim.pvs_first),
               (unsigned long) sim.pvs_first_at);
    CHECK_INT(sim.pvs_errors, 0);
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

static ULONG Lit(const UWORD *fb)
{
    ULONG i, n = 0;

    for (i = 0; i < W_ * H_; i++)
        if (fb[i] != fb[0])
            n++;
    return n;
}

/* the back buffer at GL coordinates, as 8-bit R, G, B */
static void Px(LONG x, LONG y, ULONG *r, ULONG *g, ULONG *b)
{
    ULONG v;

    v = Sim_Pixel(&sim, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, (ULONG) x, (ULONG) (H_ - 1 - y));
    *r = (v >> 16) & 0xff;
    *g = (v >> 8) & 0xff;
    *b = v & 0xff;
}

/* The checker over the whole stream (src/r200/r2check.c): what the library
 * sends with RadeonGLCheck on */
/* SE_VAP_CNTL written while a program's draw may still run: every such write
 * needs SE_TCL_STATE_FLUSH behind that draw (as the DRM does it). MEASURED
 * 2026-12-24 (GLBench shader.vp.held.program, Hamiller): a glClear right
 * after a draw of a 64-instruction program stopped the CP without it. */
static ULONG Unflushed(ULONG n)
{
    ULONG at, h, reg, cnt, k, v, prog, drawn, bad;

    prog = drawn = bad = 0;
    for (at = 0; at < n; )
    {
        h = cs.swap ? R2Cs_Swap32(stream[at]) : stream[at];
        if ((h >> 30) == 0)
        {
            reg = (h & 0x7fffUL) << 2;
            cnt = ((h >> 16) & 0x3fffUL) + 1;
            for (k = 0; k < cnt && (h & 0x8000UL) == 0; k++)
            {
                v = cs.swap ? R2Cs_Swap32(stream[at + 1 + k]) : stream[at + 1 + k];
                if (reg + 4 * k == R_SE_TCL_STATE_FLUSH)
                    drawn = 0;
                else if (reg + 4 * k == R_SE_VAP_CNTL)
                {
                    bad += prog && drawn;
                    prog = (v & R2PVS_VAP_PROG_VTX_SHADER_ENABLE) != 0;
                    drawn = 0;
                }
            }
            at += 1 + cnt;
        }
        else if ((h >> 30) == 3)
        {
            if (prog)
                drawn = 1;          /* a draw (or its arrays) */
            at += 2 + ((h >> 16) & 0x3fffUL);
        }
        else
            at++;
    }
    return bad;
}

static void Checked(ULONG n, const char *name)
{
    struct R2ChkCfg cfg;
    struct R2ChkState st;
    struct R2ChkError err;
    LONG e;

    memset(&cfg, 0, sizeof(cfg));
    cfg.range[0].gpu = COLOR_GPU; cfg.range[0].size = W_ * H_ * 2; cfg.range[0].kinds = R2K_COLOR;
    cfg.range[1].gpu = DEPTH_GPU; cfg.range[1].size = W_ * H_ * 2; cfg.range[1].kinds = R2K_DEPTH;
    cfg.range[2].gpu = TEX_GPU;   cfg.range[2].size = TEX_SIZE;    cfg.range[2].kinds = R2K_TEXTURE;
    cfg.nranges = 3;
    R2Chk_Reset(&st);
    e = R2Chk_Run(&cfg, &st, stream, n, 1, 0, &err);
    if (e != R2CE_OK)
        printf("  %s: checker %s at %lu what 0x%lx value 0x%lx\n", name, R2Chk_ErrorName(e),
               (unsigned long) err.at, (unsigned long) err.what, (unsigned long) err.value);
    CHECK_INT(e, R2CE_OK);
    CHECK_INT(Unflushed(n), 0);
}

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

/* The scene's state: perspective, a rotation, the checker texture */
static void SceneState(void)
{
    Core_ClearColor(&core, 0.1f, 0.1f, 0.1f, 0.0f);
    Clear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Frustum(&core, -1.0, 1.0, -0.75, 0.75, 1.0, 20.0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Rotatef(&core, 30.0f, 0.0f, 1.0f, 0.0f);
    Checker();
}

/* What the hooks do before a draw (lib/rgltable.c); 1: refused */
static ULONG Hook(int vp)
{
    return vp ? VProg_Prepare(&core) : 0;
}

/* One textured, coloured triangle at x offset dx */
static void Tri(int vp, float dx)
{
    if (Hook(vp))
        return;
    Core_Begin(&core, GL_TRIANGLES);
    Core_Color4ub(&core, 255, 80, 40, 255);  Core_TexCoord2f(&core, 0.0f, 0.0f); Core_Vertex3f(&core, dx - 1.5f, -1.0f, -3.0f);
    Core_Color4ub(&core, 40, 255, 80, 255);  Core_TexCoord2f(&core, 3.0f, 0.0f); Core_Vertex3f(&core, dx + 1.5f, -1.2f, -5.0f);
    Core_Color4ub(&core, 80, 40, 255, 255);  Core_TexCoord2f(&core, 1.5f, 2.0f); Core_Vertex3f(&core, dx + 0.0f, 1.3f, -4.0f);
    Core_End(&core);
}

/* The program loaded into p, bound and enabled */
static void Use(struct CoreVProg *p, ULONG size)
{
    const char *why;

    CHECK_INT(VProg_Load(p, blob, size, &why), 0);
    if (why != NULL)
        printf("  load: %s\n", why);
    VProg_Bind(&core, p);
    VProg_Enable(&core, 1);
    CHECK_INT(VProg_Active(&core), 1);
}

/* --- the tests ---------------------------------------------------------------- */

/* A program's frame is the fixed-function frame, pixel for pixel, in the
 * shipped placement and in Mesa's (RadeonGLVProgBank0=1); the stream passes
 * the checker (audit test-2) */
static void test_frames(void)
{
    ULONG n, bank, size;
    char name[32];

    for (bank = 0; bank < 2; bank++)
    {
        VProg_Bank0 = bank;
        Fresh();
        SceneState();
        Tri(0, 0.0f);
        n = Streamed();
        Render(n, bank ? "ff-b0" : "ff");
        CHECK_INT(sim.pvs_vertices, 0);
        CHECK(Lit(Fb()) > 3000);
        memcpy(ref, Fb(), sizeof(ref));

        Fresh();
        SceneState();
        memset(&prog_a, 0, sizeof(prog_a));
        size = ProgA();
        Use(&prog_a, size);
        Tri(1, 0.0f);
        n = Streamed();
        snprintf(name, sizeof(name), bank ? "prog-b0" : "prog");
        Render(n, name);
        CHECK_INT(sim.pvs_vertices, 3);
        CHECK_INT(Diff(), 0);
        Checked(n, name);
        CHECK_INT(core.vp->stat_uploads, 1);
    }
    VProg_Bank0 = 0;
}

/* Two programs loaded once each (serial 1 both), one draw each in one frame:
 * the second draw runs B's code (audit vcore-2: it ran A's) */
static void test_switch(void)
{
    ULONG n, size, r, g, b, x, y, found;

    Fresh();
    SceneState();
    memset(&prog_a, 0, sizeof(prog_a));
    memset(&prog_b, 0, sizeof(prog_b));
    size = ProgB();
    CHECK_INT(VProg_Load(&prog_b, blob, size, (const char **) &n), 0);
    size = ProgA();
    Use(&prog_a, size);
    CHECK_INT(prog_a.serial, prog_b.serial);
    Tri(1, 1.0f);                                   /* left after the scene's turn */
    VProg_Bind(&core, &prog_b);
    Tri(1, 3.4f);                                   /* right */
    n = Streamed();
    Render(n, "switch");
    CHECK_INT(core.vp->stat_uploads, 2);
    CHECK_INT(sim.pvs_vertices, 6);
    /* the right triangle is green times the checker, no red in it; the
     * left one has A's vertex colours */
    found = 0;
    for (y = 0; y < H_; y++)
        for (x = W_ / 2 + 10; x < W_; x++)
        {
            Px((LONG) x, (LONG) y, &r, &g, &b);
            if (g > 100 && r < 20 && b < 20)
                found++;
            if (g > 100)
                CHECK(r < 20);
        }
    CHECK(found > 100);
    found = 0;
    for (y = 0; y < H_; y++)
        for (x = 0; x < W_ / 2 - 10; x++)
        {
            Px((LONG) x, (LONG) y, &r, &g, &b);
            if (r > 100)
                found++;
        }
    CHECK(found > 100);
    Checked(n, "switch");
}

/* GLBench's shader.vp.toggle (2026-12-05): the program on and off between
 * grids of immediate strips -- a grid is 10 GL_TRIANGLE_STRIPs of 22 vertices.
 * On the card with the TCL state flush in, every grid drawn after a disable
 * showed only its first 5 strips. Here: on, a grid, off, a grid, on, a grid,
 * off, a grid, each in its own quarter of the frame; every grid must cover
 * its quarter (rows and columns), and the stream must pass the checker.
 * PASSES here (the simulator draws every strip): the card's missing strips
 * are timing the simulator does not model (docs/TODO.md, 2026-12-05). */
static void Grid(int vp, float x0, float y0, float w, float h)
{
    int k, j;

    for (k = 0; k < 10; k++)
    {
        float ya = y0 + h * (float) k / 10.0f;
        float yb = y0 + h * (float) (k + 1) / 10.0f;

        if (Hook(vp))
            return;
        Core_Begin(&core, GL_TRIANGLE_STRIP);
        for (j = 0; j < 11; j++)
        {
            float x = x0 + w * (float) j / 10.0f;

            Core_Vertex3f(&core, x, ya, 0.0f);
            Core_Vertex3f(&core, x, yb, 0.0f);
        }
        Core_End(&core);
    }
}

/* lit pixels in the GL rectangle [x0, x1) x [y0, y1) */
static ULONG LitIn(ULONG x0, ULONG y0, ULONG x1, ULONG y1)
{
    ULONG r, g, b, x, y, n = 0;

    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++)
        {
            Px((LONG) x, (LONG) y, &r, &g, &b);
            if (g > 60)
                n++;
        }
    return n;
}

static void test_toggle(void)
{
    ULONG n, size, q, lit, want;
    static const float qx[4] = { -0.9f, 0.1f, -0.9f, 0.1f };
    static const float qy[4] = { 0.1f, 0.1f, -0.9f, -0.9f };

    Fresh();
    Core_ClearColor(&core, 0.0f, 0.0f, 0.0f, 0.0f);
    Clear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Color4f(&core, 0.25f, 0.5f, 0.75f, 1.0f);
    memset(&prog_a, 0, sizeof(prog_a));
    size = ProgA();
    Use(&prog_a, size);                 /* on */
    for (q = 0; q < 4; q++)
    {
        VProg_Enable(&core, (q & 1) ? 0UL : 1UL);       /* on, off, on, off */
        Grid(1, qx[q], qy[q], 0.8f, 0.8f);
    }
    VProg_Enable(&core, 0);
    n = Streamed();
    {
        /* the stream for a look (decoded 2026-12-05: the flush, the fixed
         * function's SE_VAP_CNTL, its matrices again, then all strips) */
        FILE *f = fopen("build/host/vp-toggle.bin", "wb");

        if (f != NULL)
        {
            fwrite(stream, 4, n, f);
            fclose(f);
        }
    }
    Render(n, "toggle");
    Checked(n, "toggle");
    /* each grid: 0.8 x 0.8 of the frame's half: 0.4 W_ x 0.4 H_ pixels */
    want = (ULONG) (0.4f * W_) * (ULONG) (0.4f * H_);
    for (q = 0; q < 4; q++)
    {
        ULONG x0 = (ULONG) ((qx[q] + 1.0f) * 0.5f * W_) + 2;
        ULONG y0 = (ULONG) ((qy[q] + 1.0f) * 0.5f * H_) + 2;
        ULONG x1 = x0 + (ULONG) (0.4f * W_) - 4;
        ULONG y1 = y0 + (ULONG) (0.4f * H_) - 4;

        lit = LitIn(x0, y0, x1, y1);
        if (lit < (x1 - x0) * (y1 - y0))
            printf("  toggle: grid %lu (program %s) lit %lu of %lu\n", (unsigned long) q,
                   (q & 1) ? "off" : "on", (unsigned long) lit, (unsigned long) ((x1 - x0) * (y1 - y0)));
        CHECK_INT(lit, (x1 - x0) * (y1 - y0));
    }
    (void) want;
}

/* The same as GLBench draws it: a 64 x 64 frame in glOrtho, 64 grids of 10
 * strips of 22 vertices (0.6-pixel strips), glVertex2f's way in
 * (Core_VertexBits), long.vp (64 instructions) on where column + row is
 * even, the VP hooks' VProg_Prepare only while it is enabled (rgltable.c
 * Vp_GLBegin). Every cell must be full. */
static ULONG FBits(float f)
{
    union { float f; ULONG u; } v;

    v.f = f;
    return v.u;
}

static void GridQuad64(int vp, float x0, float y0, float x1, float y1)
{
    int i, j;

    for (j = 0; j < 10; j++)
    {
        float ya = y0 + (y1 - y0) * (float) j / 10.0f;
        float yb = y0 + (y1 - y0) * (float) (j + 1) / 10.0f;

        if (vp && VProg_Prepare(&core))
            return;
        Core_Begin(&core, GL_TRIANGLE_STRIP);
        for (i = 0; i <= 10; i++)
        {
            float x = x0 + (x1 - x0) * (float) i / 10.0f;

            Core_VertexBits(&core, FBits(x), FBits(yb), 0);
            Core_VertexBits(&core, FBits(x), FBits(ya), 0);
        }
        Core_End(&core);
    }
}

static void test_toggle64(void)
{
    ULONG n, k, on, x, y, lit_on, lit_off, r, g, b;
    const char *why;

    Fresh();
    Core_Viewport(&core, 0, 0, 64, 64);
    Core_ClearColor(&core, 0.0f, 0.0f, 0.0f, 0.0f);
    Clear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Ortho(&core, 0.0, 64.0, 0.0, 64.0, -1.0, 1.0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Color4f(&core, 0.25f, 0.5f, 0.75f, 1.0f);
    memset(&prog_a, 0, sizeof(prog_a));
    CHECK_INT(VProg_Load(&prog_a, vp_long, sizeof(vp_long), &why), 0);
    VProg_Bind(&core, &prog_a);
    for (k = 0; k < 64; k++)
    {
        on = (((k % 8) + (k / 8)) & 1) == 0;
        VProg_Enable(&core, on);
        GridQuad64((int) on, 1.0f + (float) (k % 8) * 8.0f, 1.0f + (float) (k / 8) * 8.0f,
                   7.0f + (float) (k % 8) * 8.0f, 7.0f + (float) (k / 8) * 8.0f);
    }
    VProg_Enable(&core, 0);
    n = Streamed();
    Render(n, "toggle64");
    Checked(n, "toggle64");
    lit_on = lit_off = 0;
    for (k = 0; k < 64; k++)
    {
        on = (((k % 8) + (k / 8)) & 1) == 0;
        for (y = 1 + (k / 8) * 8; y < 7 + (k / 8) * 8; y++)
            for (x = 1 + (k % 8) * 8; x < 7 + (k % 8) * 8; x++)
            {
                Px((LONG) x, (LONG) y, &r, &g, &b);
                if (g > 60)
                {
                    if (on)
                        lit_on++;
                    else
                        lit_off++;
                }
            }
    }
    printf("  toggle64: program-on pixels %lu of 1152, program-off %lu of 1152\n",
           (unsigned long) lit_on, (unsigned long) lit_off);
    CHECK_INT(lit_on, 1152);
    CHECK_INT(lit_off, 1152);
}

/* shaders/vp/palette.vp: 28 parts of one draw, each vertex naming its part,
 * each part moved to a cell of its own; then one part moved off, which sends
 * its row alone */
static void PartAt(ULONG p, float x, float y)
{
    float v[4] = { 1.0f, 0.0f, 0.0f, 0.0f };

    v[3] = x;
    VProg_Local(&prog_a, 3 * p, v);
    v[0] = 0.0f; v[1] = 1.0f; v[3] = y;
    VProg_Local(&prog_a, 3 * p + 1, v);
    v[1] = 0.0f; v[2] = 1.0f; v[3] = 0.0f;
    VProg_Local(&prog_a, 3 * p + 2, v);
}

static void Parts(void)
{
    static const float q[4][2] = { { 0.0f, 0.0f }, { 6.0f, 0.0f }, { 6.0f, 6.0f }, { 0.0f, 6.0f } };
    ULONG p, k;

    CHECK_INT(VProg_Prepare(&core), 0);
    Core_Begin(&core, GL_QUADS);
    for (p = 0; p < 28; p++)
        for (k = 0; k < 4; k++)
        {
            Core_Color4ub(&core, 255, 80 + 6 * p, 40, 3 * p);
            Core_Vertex3f(&core, q[k][0], q[k][1], 0.0f);
        }
    Core_End(&core);
}

static void test_palette(void)
{
    ULONG n, p, x, y, r, g, b, good, stray, pass, vec;
    const char *why;

    for (pass = 0; pass < 2; pass++)
    {
        Fresh();
        Core_Viewport(&core, 0, 0, 64, 64);
        Core_ClearColor(&core, 0.0f, 0.0f, 0.0f, 0.0f);
        Clear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        Core_MatrixMode(&core, GL_PROJECTION);
        Core_LoadIdentity(&core);
        Core_Ortho(&core, 0.0, 64.0, 0.0, 64.0, -1.0, 1.0);
        Core_MatrixMode(&core, GL_MODELVIEW);
        Core_LoadIdentity(&core);
        memset(&prog_a, 0, sizeof(prog_a));
        CHECK_INT(VProg_Load(&prog_a, vp_palette, sizeof(vp_palette), &why), 0);
        CHECK_INT(prog_a.naddr, 1);
        VProg_Bind(&core, &prog_a);
        VProg_Enable(&core, 1);
        for (p = 0; p < 28; p++)
            PartAt(p, 1.0f + (float) (p % 8) * 8.0f, 1.0f + (float) (p / 8) * 8.0f);
        Parts();
        if (pass == 1)
        {
            vec = core.vp->stat_param_vecs;
            PartAt(5, 1.0f + 7.0f * 8.0f, 1.0f + 7.0f * 8.0f);     /* to the last cell */
            Core_ClearDepth(&core, 1.0);
            Clear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            Parts();
            CHECK_INT(core.vp->stat_param_vecs, vec + 89);          /* a clear: all */
            PartAt(5, 1.0f + 6.0f * 8.0f, 1.0f + 7.0f * 8.0f);     /* and beside it */
            Parts();
            CHECK_INT(core.vp->stat_param_vecs, vec + 90);          /* one row */
        }
        n = Streamed();
        Render(n, pass ? "palette-moved" : "palette");
        Checked(n, "palette");
        good = stray = 0;
        for (y = 0; y < 64; y++)
            for (x = 0; x < 64; x++)
            {
                Px((LONG) x, (LONG) y, &r, &g, &b);
                p = (y / 8) * 8 + x / 8;
                if (pass == 1 && (p == 62 || p == 63))
                    p = 5;
                else if (pass == 1 && p == 5)
                    p = 28;
                if (p < 28 && (x & 7) - 1 < 6 && (y & 7) - 1 < 6)
                    good += (r > 240 && g + 10 > 80 + 6 * p && g < 80 + 6 * p + 10);
                else
                    stray += (r | g | b) != 0;
            }
        CHECK_INT(good, (pass ? 29 : 28) * 36);
        CHECK_INT(stray, 0);
    }
    VProg_Free(&core);
}

/* For a look (2026-12-05): the stream up to an off grid's first strip, in
 * two histories -- the program never enabled, and on (one grid) then off --
 * written to build/host/vp-state-{never,after}.bin; a script diffs the
 * registers they leave. */
static void StateDump(int after)
{
    const char *why;
    ULONG n;
    FILE *f;

    Fresh();
    Core_Viewport(&core, 0, 0, 64, 64);
    Core_ClearColor(&core, 0.0f, 0.0f, 0.0f, 0.0f);
    Clear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Ortho(&core, 0.0, 64.0, 0.0, 64.0, -1.0, 1.0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Color4f(&core, 0.25f, 0.5f, 0.75f, 1.0f);
    memset(&prog_a, 0, sizeof(prog_a));
    CHECK_INT(VProg_Load(&prog_a, vp_long, sizeof(vp_long), &why), 0);
    VProg_Bind(&core, &prog_a);
    if (after)
    {
        VProg_Enable(&core, 1);
        GridQuad64(1, 1.0f, 1.0f, 7.0f, 7.0f);
        VProg_Enable(&core, 0);
    }
    GridQuad64(0, 9.0f, 1.0f, 15.0f, 7.0f);
    n = Streamed();
    f = fopen(after ? "build/host/vp-state-after.bin" : "build/host/vp-state-never.bin", "wb");
    if (f != NULL)
    {
        fwrite(stream, 4, n, f);
        fclose(f);
    }
}

static void test_statedump(void)
{
    StateDump(0);
    StateDump(1);
}

/* A texture-matrix change between two draws reaches state.matrix.texture
 * (audit vcore-3: the texture matrices had no version, nothing was sent) */
static void test_texmatrix(void)
{
    ULONG n, size, before;
    UWORD first[W_ * H_];

    Fresh();
    SceneState();
    memset(&prog_a, 0, sizeof(prog_a));
    size = ProgTm();
    Use(&prog_a, size);
    CHECK_INT(prog_a.texm_mask, 1);
    Tri(1, 0.0f);
    n = Streamed();
    Render(n, "texm-0");
    memcpy(first, Fb(), sizeof(first));
    before = core.vp->stat_param_uploads;

    Core_MatrixMode(&core, GL_TEXTURE);
    Core_Translatef(&core, 0.5f, 0.25f, 0.0f);
    Core_MatrixMode(&core, GL_MODELVIEW);
    CHECK_INT(VProg_Prepare(&core), 0);
    CHECK_INT(core.vp->stat_param_uploads, before + 1);
    /* the same draw again from a fresh frame with the matrix: other texels */
    Fresh();
    SceneState();
    Core_MatrixMode(&core, GL_TEXTURE);
    Core_Translatef(&core, 0.5f, 0.25f, 0.0f);
    Core_MatrixMode(&core, GL_MODELVIEW);
    memset(&prog_a, 0, sizeof(prog_a));
    size = ProgTm();
    Use(&prog_a, size);
    Tri(1, 0.0f);
    n = Streamed();
    Render(n, "texm-1");
    memcpy(ref, first, sizeof(ref));
    CHECK(Diff() > 100);
    /* a push and pop brings the old one back: stale again */
    before = core.vp->stat_param_uploads;
    Core_MatrixMode(&core, GL_TEXTURE);
    Core_PushMatrix(&core);
    Core_LoadIdentity(&core);
    Core_MatrixMode(&core, GL_MODELVIEW);
    CHECK_INT(VProg_Prepare(&core), 0);
    CHECK_INT(core.vp->stat_param_uploads, before + 1);
    Core_MatrixMode(&core, GL_TEXTURE);
    Core_PopMatrix(&core);
    Core_MatrixMode(&core, GL_MODELVIEW);
    CHECK_INT(VProg_Prepare(&core), 0);
    CHECK_INT(core.vp->stat_param_uploads, before + 2);
    CHECK_INT(VProg_Prepare(&core), 0);
    CHECK_INT(core.vp->stat_param_uploads, before + 2);    /* unchanged: nothing */
}

/* A refused load leaves the loaded program exactly as it was (audit lib-5,
 * vcore-6, vpc-3: the instructions and the first bindings were overwritten) */
static void test_refused(void)
{
    static const ULONG badbind[] = {
        BIND(0, RVP_BIND_MATRIX, RVP_MTX_MVP, 0),
        BIND(1, RVP_BIND_MATRIX, RVP_MTX_MVP, 1),
        BIND(2, RVP_BIND_MATRIX, RVP_MTX_MVP, 2),
        BIND(3, 7, 0, 0)                            /* a kind v1 does not know */
    };
    struct CoreVProg copy;
    const char *why;
    ULONG size;

    memset(&prog_a, 0, sizeof(prog_a));
    size = ProgA();
    CHECK_INT(VProg_Load(&prog_a, blob, size, &why), 0);
    memcpy(&copy, &prog_a, sizeof(copy));
    npg = 0;
    PosMvp();
    Mov(DST(COLOR, 0, WALL), V(R2PVS_IN_TEX0));     /* other code */
    Mov(DST(TEXC, 0, WALL), V(R2PVS_IN_COLOR0));
    size = MakeBlob(IN_PCT, OUT_PCT, 4, 3, badbind, 4, NULL, 0);
    CHECK_INT(VProg_Load(&prog_a, blob, size, &why), -1);
    CHECK(why != NULL && strstr(why, "binding") != NULL);
    CHECK_INT(memcmp(&copy, &prog_a, sizeof(copy)), 0);
}

static LONG LoadWhy(const char *want)
{
    struct CoreVProg p;
    const char *why;
    LONG r;
    ULONG size;

    memset(&p, 0, sizeof(p));
    size = 4 * (RVP_HDR_SIZE / 4 + npg * 4 + 4 * 2);
    r = VProg_Load(&p, blob, size + 64, &why);
    if (r != 0 && want != NULL && (why == NULL || strstr(why, want) == NULL))
    {
        printf("  refused for \"%s\", not \"%s\"\n", why ? why : "(none)", want);
        CHECK(0);
    }
    if (r != 0)
        CHECK_INT(p.loaded, 0);
    return r;
}

/* The blob is not trusted (audit vpc-2, vcore-7, test-5, vpc-4) */
static void test_blob(void)
{
    struct CoreVProg p;
    const char *why;
    ULONG size;

    /* the text length wraps the old check's sum: refused, nothing read */
    npg = 0;
    PosMvp();
    size = MakeBlob(RVP_IN_POS, RVP_OUT_POS, 4, 3, bind_mvp, 4, NULL, 0);
    Put32(7, 0xffffffffUL - 4 * (RVP_HDR_SIZE / 4 + 4 * 4 + 4 * 2) + 1);
    memset(&p, 0, sizeof(p));
    CHECK_INT(VProg_Load(&p, blob, size, &why), -1);
    CHECK(why != NULL && strstr(why, "shorter") != NULL);
    /* a good one loads */
    size = MakeBlob(RVP_IN_POS, RVP_OUT_POS, 4, 3, bind_mvp, 4, NULL, 0);
    CHECK_INT(LoadWhy(NULL), 0);
    /* a relative-address source (Mesa's bit 4) */
    npg = 0;
    PosMvp();
    pg[0 * 4 + 1] |= R2PVS_IN_REL;
    MakeBlob(RVP_IN_POS, RVP_OUT_POS, 4, 3, bind_mvp, 4, NULL, 0);
    CHECK_INT(LoadWhy("source"), -1);               /* before any ARL */
    /* a parameter past the program's */
    npg = 0;
    PosMvp();
    pg[3 * 4 + 1] = C(9);
    MakeBlob(RVP_IN_POS, RVP_OUT_POS, 4, 3, bind_mvp, 4, NULL, 0);
    CHECK_INT(LoadWhy("source"), -1);
    /* an opcode v1 never emits */
    npg = 0;
    PosMvp();
    pg[1 * 4 + 0] = (pg[1 * 4 + 0] & ~0xffUL) | 11;
    MakeBlob(RVP_IN_POS, RVP_OUT_POS, 4, 3, bind_mvp, 4, NULL, 0);
    CHECK_INT(LoadWhy("instruction"), -1);
    /* ARL, then a relative source: taken; its base past the program's
     * parameters, an attribute read relatively, ARL into a temporary, A0
     * written by another opcode, A0.y: refused */
    {
        static const struct { ULONG op, dst, rel; const char *why; } arl[6] = {
            { R2PVS_OP_ARL, DST(ADDR, 0, WX), C(3) | R2PVS_IN_REL, NULL },
            { R2PVS_OP_ARL, DST(ADDR, 0, WX), C(4) | R2PVS_IN_REL, "source" },
            { R2PVS_OP_ARL, DST(ADDR, 0, WX), V(R2PVS_IN_POS) | R2PVS_IN_REL, "source" },
            { R2PVS_OP_ARL, DST(TMP, 0, WX), C(3), "address" },
            { R2PVS_OP_FRC, DST(ADDR, 0, WX), C(3), "address" },
            { R2PVS_OP_ARL, DST(ADDR, 0, WY), C(3), "address" }
        };
        ULONG k;

        for (k = 0; k < 6; k++)
        {
            npg = 0;
            Put(arl[k].dst | arl[k].op, C(0), UNUSED(C(0)), UNUSED(C(0)));
            PosMvp();
            pg[4 * 4 + 1] = arl[k].rel;
            MakeBlob(RVP_IN_POS, RVP_OUT_POS, 4, 4, bind_mvp, 4, NULL, 0);
            CHECK_INT(LoadWhy(arl[k].why), arl[k].why ? -1 : 0);
        }
    }
    /* an output the header does not name */
    npg = 0;
    PosMvp();
    Mov(DST(COLOR, 0, WALL), V(R2PVS_IN_POS));
    MakeBlob(RVP_IN_POS, RVP_OUT_POS, 4, 3, bind_mvp, 4, NULL, 0);
    CHECK_INT(LoadWhy("header"), -1);
    /* an input the header does not name */
    npg = 0;
    PosMvp();
    Mov(DST(COLOR, 0, WALL), V(R2PVS_IN_NORMAL));
    MakeBlob(RVP_IN_POS, RVP_OUT_POS | RVP_OUT_COLOR0, 4, 3, bind_mvp, 4, NULL, 0);
    CHECK_INT(LoadWhy("source"), -1);
    /* a temporary past the twelve */
    npg = 0;
    PosMvp();
    Mov(DST(TMP, 12, WALL), V(R2PVS_IN_POS));
    MakeBlob(RVP_IN_POS, RVP_OUT_POS, 4, 3, bind_mvp, 4, NULL, 0);
    CHECK_INT(LoadWhy("temporary"), -1);
    /* the position written after pos_end */
    npg = 0;
    PosMvp();
    MakeBlob(RVP_IN_POS, RVP_OUT_POS, 4, 2, bind_mvp, 4, NULL, 0);
    CHECK_INT(LoadWhy("position"), -1);
}

/* Inside glBegin/glEnd nothing goes out (audit vcore-1: a glMaterial then
 * glCallList wrote the light upload over the open packet) */
static void test_inbegin(void)
{
    static const float red[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
    ULONG *at, size;

    Fresh();
    SceneState();
    Core_Enable(&core, GL_LIGHTING, 1);
    memset(&prog_a, 0, sizeof(prog_a));
    size = ProgA();
    Use(&prog_a, size);
    CHECK_INT(VProg_Prepare(&core), 0);
    Core_Begin(&core, GL_TRIANGLES);
    Core_Color4ub(&core, 255, 80, 40, 255);  Core_TexCoord2f(&core, 0.0f, 0.0f); Core_Vertex3f(&core, -1.5f, -1.0f, -3.0f);
    Core_Materialfv(&core, GL_FRONT, GL_DIFFUSE, red, 4);     /* legal here: D_LIGHT */
    at = cs.ptr;
    CHECK_INT(VProg_Prepare(&core), 0);
    VProg_Quiet(&core, 1);
    VProg_Quiet(&core, 0);
    CHECK(cs.ptr == at);
    Core_Color4ub(&core, 40, 255, 80, 255);  Core_TexCoord2f(&core, 3.0f, 0.0f); Core_Vertex3f(&core, 1.5f, -1.2f, -5.0f);
    Core_Color4ub(&core, 80, 40, 255, 255);  Core_TexCoord2f(&core, 1.5f, 2.0f); Core_Vertex3f(&core, 0.0f, 1.3f, -4.0f);
    Core_End(&core);
    Render(Streamed(), "inbegin");
    CHECK_INT(sim.pvs_vertices, 3);
}

/* After a clear an unhooked draw takes the core's D_VAP; the next hooked
 * draw still has the program bit (audit vcore-5: the rest of the frame ran
 * the fixed function) */
static void test_clearvap(void)
{
    ULONG n, size;

    Fresh();
    SceneState();
    memset(&prog_a, 0, sizeof(prog_a));
    size = ProgA();
    Use(&prog_a, size);
    Tri(1, 0.0f);
    VProg_Quiet(&core, 1);                          /* lib/rgltable.c's glClear */
    Clear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    VProg_Quiet(&core, 0);
    Core_Validate(&core);                           /* a draw that skipped the hooks */
    Tri(1, 0.0f);
    Tri(1, 0.5f);
    n = Streamed();
    Render(n, "clearvap");
    CHECK_INT(sim.pvs_vertices, 9);                 /* every hooked draw through the program */
    Checked(n, "clearvap");
}

/* Enabled but not valid: the draw is refused with GL_INVALID_OPERATION
 * (audit lib-7, vcore-8: it drew the fixed function silently) */
static void test_invalid(void)
{
    struct CoreVProg p;
    ULONG *at;

    Fresh();
    SceneState();
    memset(&p, 0, sizeof(p));
    VProg_Bind(&core, &p);                          /* never loaded */
    VProg_Enable(&core, 1);
    CHECK_INT(VProg_Active(&core), 0);
    CHECK_INT(VProg_Enabled(&core), 1);
    at = cs.ptr;
    CHECK_INT(VProg_Prepare(&core), 1);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    CHECK(cs.ptr == at);
    VProg_Enable(&core, 0);
    CHECK_INT(VProg_Prepare(&core), 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* A program carrying texcoord[1] into an output that is used while unit 1
 * has no texture: refused (audit vpc-6: it read an attribute register no
 * vertex filled). Passed on to its own unit's coordinates only, or through
 * a temporary written over before use: drawn (GLBench's light1/keyblend
 * pass texcoord[0] through and draw untextured) */
static ULONG TexProg(int how)
{
    struct CoreVProg p;
    const char *why;
    ULONG size, r;

    Fresh();
    SceneState();                                   /* unit 0 textured, unit 1 not */
    npg = 0;
    PosMvp();
    if (how == 0)
        Mov(DST(TEXC, 0, WALL), V(R2PVS_IN_TEX0 + 1));     /* into unit 0's: used */
    else if (how == 1)
        Mov(DST(TEXC, 1, WALL), V(R2PVS_IN_TEX0 + 1));     /* into its own: harmless */
    else if (how == 2)
    {
        Mov(DST(TMP, 0, WALL), V(R2PVS_IN_TEX0 + 1));      /* via a temporary ... */
        Mov(DST(COLOR, 0, WX), T(0));                       /* ... into the colour: used */
    }
    else if (how == 4)
    {
        Put(DST(ADDR, 0, WX) | R2PVS_OP_ARL, V(R2PVS_IN_TEX0 + 1), UNUSED(V(R2PVS_IN_TEX0 + 1)),
            UNUSED(V(R2PVS_IN_TEX0 + 1)));
        Mov(DST(COLOR, 0, WALL), C(0) | R2PVS_IN_REL);      /* through A0: used */
    }
    else
    {
        Mov(DST(TMP, 0, WALL), V(R2PVS_IN_TEX0 + 1));
        Mov(DST(TMP, 0, WALL), V(R2PVS_IN_POS));            /* written over */
        Mov(DST(COLOR, 0, WALL), T(0));
    }
    size = MakeBlob(RVP_IN_POS | (RVP_IN_TEX0 << 1),
                    RVP_OUT_POS | ((how == 0) ? RVP_OUT_TEX0 : (how == 1) ? RVP_OUT_TEX0 << 1 : RVP_OUT_COLOR0),
                    4, 3, bind_mvp, 4, NULL, 0);
    memset(&p, 0, sizeof(p));
    CHECK_INT(VProg_Load(&p, blob, size, &why), 0);
    VProg_Bind(&core, &p);
    VProg_Enable(&core, 1);
    r = VProg_Prepare(&core);
    if (r)
        CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    else
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    VProg_Free(&core);
    return r;
}

static void test_texinput(void)
{
    CHECK_INT(TexProg(0), 1);
    CHECK_INT(TexProg(1), 0);
    CHECK_INT(TexProg(2), 1);
    CHECK_INT(TexProg(3), 0);
    CHECK_INT(TexProg(4), 1);
}

/* RadeonGLVProgBank0=1: a fixed-function draw after the program, in the
 * same frame, is the fixed-function frame (audit vcore-10, test-3: the
 * program's code was its MVP) */
static void test_bank0off(void)
{
    ULONG n, size;

    VProg_Bank0 = 1;
    Fresh();
    SceneState();
    Tri(0, 0.0f);
    n = Streamed();
    Render(n, "b0off-ff");
    memcpy(ref, Fb(), sizeof(ref));

    Fresh();
    SceneState();
    memset(&prog_b, 0, sizeof(prog_b));
    size = ProgB();
    Use(&prog_b, size);
    Tri(1, 0.0f);                                   /* green, over bank 0 */
    VProg_Enable(&core, 0);
    CHECK(core.dirty & D_INIT);
    VProg_Quiet(&core, 1);
    Clear( GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    VProg_Quiet(&core, 0);
    Tri(0, 0.0f);                                   /* the fixed function again */
    n = Streamed();
    Render(n, "b0off");
    CHECK_INT(Diff(), 0);
    VProg_Bank0 = 0;
}

/* A program enabled again after fixed-function drawing sends its code and
 * controls again, as at its first use (GLBench on the card, 2026-12-03: the
 * CP stopped at the first draw after re-enabling a program with
 * temporaries when only the program bit and parameters went out) */
static void test_reenable(void)
{
    ULONG size, up;

    Fresh();
    SceneState();
    memset(&prog_a, 0, sizeof(prog_a));
    size = ProgA();
    Use(&prog_a, size);
    Tri(1, 0.0f);
    up = core.vp->stat_uploads;
    VProg_Enable(&core, 0);
    Tri(0, 0.0f);                                   /* the fixed function in between */
    VProg_Enable(&core, 1);
    Tri(1, 0.0f);
    CHECK_INT(core.vp->stat_uploads, up + 1);       /* the code again */
    Tri(1, 0.0f);
    CHECK_INT(core.vp->stat_uploads, up + 1);       /* once */
    Render(Streamed(), "reenable");
    CHECK_INT(sim.pvs_vertices, 9);
    Checked((ULONG) (cs.ptr - stream), "reenable");
    VProg_Free(&core);
}

/* Vector-memory writes into [lo, hi) between two stream positions */
static ULONG VecWrites(const ULONG *a, const ULONG *b, ULONG lo, ULONG hi)
{
    ULONG h, reg, n, k, v, count;

    count = 0;
    while (a < b)
    {
        h = cs.swap ? R2Cs_Swap32(*a) : *a;
        if ((h >> 30) == 0)
        {
            reg = (h & 0x7fffUL) << 2;
            n = ((h >> 16) & 0x3fffUL) + 1;
            for (k = 0; k < n && (h & 0x8000UL) == 0; k++)
                if (reg + 4 * k == R_SE_TCL_VECTOR_INDX_REG)
                {
                    v = cs.swap ? R2Cs_Swap32(a[1 + k]) : a[1 + k];
                    if ((v & 0xffffUL) >= lo && (v & 0xffffUL) < hi)
                        count++;
                }
            a += 1 + n;
        }
        else if ((h >> 30) == 3)
            a += 2 + ((h >> 16) & 0x3fffUL);
        else
            a++;
    }
    return count;
}

/* A matrix change between two draws of a running program sends the
 * program's parameters, but not the core's own MVP into bank 0 (0x080-
 * 0x0a3): written there with the program bit on, it stopped the CP on the
 * card under a program with temporaries (GLBench's Aquarium, 2026-12-03).
 * Switched off, the fixed function gets its matrices again. */
static void test_holdfixed(void)
{
    ULONG size;
    ULONG *mark;

    Fresh();
    SceneState();
    memset(&prog_a, 0, sizeof(prog_a));
    size = ProgA();
    Use(&prog_a, size);
    Tri(1, 0.0f);
    mark = cs.ptr;
    Core_PushMatrix(&core);
    Core_Translatef(&core, 0.3f, 0.0f, 0.0f);
    Tri(1, 0.0f);
    Core_PopMatrix(&core);
    Tri(1, 0.0f);
    CHECK_INT(VecWrites(mark, cs.ptr, 0x080, 0x0a4), 0);
    CHECK(VecWrites(mark, cs.ptr, 0x100, 0x160) >= 2);    /* its parameters, twice */
    mark = cs.ptr;
    VProg_Enable(&core, 0);
    Tri(0, 0.0f);
    CHECK(VecWrites(mark, cs.ptr, R_VS_MATRIX_2_MVP, R_VS_MATRIX_2_MVP + 4) >= 1);
    Render(Streamed(), "holdfixed");
    CHECK_INT(sim.pvs_vertices, 9);
    Checked((ULONG) (cs.ptr - stream), "holdfixed");
    VProg_Free(&core);
}

/* Parameters at 0..: the MVP, a constant, two locals, a constant, a local
 * and an env: the colour is their sum, so each of them shows */
static ULONG ProgPar(void)
{
    static const ULONG bind[] = {
        BIND(0, RVP_BIND_MATRIX, RVP_MTX_MVP, 0),
        BIND(1, RVP_BIND_MATRIX, RVP_MTX_MVP, 1),
        BIND(2, RVP_BIND_MATRIX, RVP_MTX_MVP, 2),
        BIND(3, RVP_BIND_MATRIX, RVP_MTX_MVP, 3),
        BIND(4, RVP_BIND_CONST, 0, 0),
        BIND(5, RVP_BIND_LOCAL, 0, 0),
        BIND(6, RVP_BIND_LOCAL, 1, 0),
        BIND(7, RVP_BIND_CONST, 1, 0),
        BIND(8, RVP_BIND_LOCAL, 2, 0),
        BIND(9, RVP_BIND_ENV, 3, 0)
    };
    static const float k[8] = { 0.1f, 0.0f, 0.0f, 1.0f, 0.0f, 0.1f, 0.0f, 0.0f };
    ULONG i;

    npg = 0;
    PosMvp();
    Mov(DST(TMP, 0, WALL), C(4));
    for (i = 5; i < 10; i++)
        I2(R2PVS_OP_ADD, DST(TMP, 0, WALL), T(0), C(i));
    Mov(DST(COLOR, 0, WALL), T(0));
    Mov(DST(TEXC, 0, WALL), V(R2PVS_IN_TEX0));
    return MakeBlob(IN_PCT, OUT_PCT, 10, 3, bind, 10, k, 2);
}

static void ParSet(ULONG step)
{
    float v[4];

    v[0] = v[1] = v[2] = v[3] = 0.0f;
    v[0] = 0.1f * (float) (step % 5);
    VProg_Local(&prog_a, 0, v);
    v[0] = 0.0f;
    v[1] = 0.1f * (float) (step % 3);
    VProg_Local(&prog_a, 1, v);
    v[1] = 0.0f;
    v[2] = 0.3f;
    VProg_Local(&prog_a, 2, v);                     /* always the same */
    v[2] = 0.1f * (float) (step % 2);
    VProg_Env(&core, 3, v);
}

/* Only what changed goes out (vpparam.c), and the pictures are those of a
 * library that sends everything before every draw */
static void test_params(void)
{
    static const float start = 3.0f;
    ULONG size, vec, up, step, pass;
    ULONG *mark;

    for (pass = 0; pass < 2; pass++)
    {
        Fresh();
        SceneState();
        memset(&prog_a, 0, sizeof(prog_a));
        size = ProgPar();
        Use(&prog_a, size);
        for (step = 0; step < 12; step++)
        {
            ParSet(step);
            if (step == 7)
                Clear( GL_DEPTH_BUFFER_BIT);
            if (step % 4 == 3)
                Core_Translatef(&core, 0.2f, 0.1f, 0.0f);
            if (pass == 0)
                core.vp->p_serial = 0;              /* everything */
            Tri(1, 0.3f * (float) step - 1.5f);
        }
        Render(Streamed(), pass ? "params-changed" : "params-all");
        Checked((ULONG) (cs.ptr - stream), "params");
        if (pass == 0)
        {
            CHECK_INT(core.vp->stat_param_vecs, 12 * 10);
            memcpy(ref, Fb(), sizeof(ref));
            CHECK(Lit(Fb()) > 3000);
        }
        else
            CHECK_INT(Diff(), 0);
    }
    /* the amounts */
    vec = core.vp->stat_param_vecs;
    up = core.vp->stat_param_uploads;
    CHECK(vec < 80);
    mark = cs.ptr;
    ParSet(11);                                     /* the values it has */
    Tri(1, 0.0f);
    CHECK_INT(core.vp->stat_param_vecs, vec);       /* set again: nothing */
    CHECK_INT(VecWrites(mark, cs.ptr, 0x100, 0x160), 0);
    Core_Translatef(&core, 0.0f, 0.1f, 0.0f);
    Tri(1, 0.0f);
    CHECK(core.vp->stat_param_vecs <= vec + 4);     /* the matrix's rows at most */
    CHECK(core.vp->stat_param_vecs > vec);
    CHECK_INT(core.vp->stat_param_uploads, up + 1);
    vec = core.vp->stat_param_vecs;
    Clear( GL_DEPTH_BUFFER_BIT);
    Tri(1, 0.0f);
    CHECK_INT(core.vp->stat_param_vecs, vec + 10);  /* the bit was off: all */
    Core_Fogfv(&core, GL_FOG_START, &start, 1);
    Tri(1, 0.0f);
    CHECK_INT(core.vp->stat_param_vecs, vec + 20);  /* the fog vector went out: all */
    vec = core.vp->stat_param_vecs;
    {
        float v[4] = { 0.4f, 0.0f, 0.0f, 0.0f };

        mark = cs.ptr;
        VProg_Local(&prog_a, 0, v);                 /* parameter 5 */
        VProg_Env(&core, 3, v);                     /* 9: a run of its own */
        Tri(1, 0.0f);
        CHECK_INT(core.vp->stat_param_vecs, vec + 2);
        CHECK_INT(VecWrites(mark, cs.ptr, 0x105, 0x106), 1);
        CHECK_INT(VecWrites(mark, cs.ptr, 0x109, 0x10a), 1);
        v[0] = 0.0f;
        mark = cs.ptr;
        VProg_Local(&prog_a, 0, v);                 /* 5 and 8, two between: two runs */
        VProg_Local(&prog_a, 2, v);
        VProg_Env(&core, 3, v);                     /* 9 with 8 */
        Tri(1, 0.0f);
        CHECK_INT(VecWrites(mark, cs.ptr, 0x100, 0x160), 2);
        CHECK_INT(core.vp->stat_param_vecs, vec + 5);
    }
    Checked((ULONG) (cs.ptr - stream), "params2");
    VProg_Free(&core);
}

/* state.matrix.modelview.inverse and .invtrans, for an affine matrix (the
 * short way), one with a perspective row (the long way) and a singular one
 * (the identity): the rows sent, times the matrix, are the identity */
static void test_inverse(void)
{
    static const float mats[3][16] = {
        { 1.5f, 0.2f, -0.3f, 0.0f, -0.4f, 0.8f, 0.6f, 0.0f, 0.5f, -0.1f, 2.0f, 0.0f, 3.0f, -4.0f, 5.0f, 1.0f },
        { 1.5f, 0.2f, -0.3f, 0.1f, -0.4f, 0.8f, 0.6f, 0.2f, 0.5f, -0.1f, 2.0f, -0.3f, 3.0f, -4.0f, 5.0f, 2.0f },
        { 1.0f, 2.0f, 3.0f, 0.0f, 2.0f, 4.0f, 6.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f }
    };
    ULONG bind[2 * 12];
    ULONG i, j, k, size, bits;
    float row[4], sum, want, f;

    for (i = 0; i < 4; i++)
    {
        bind[2 * i] = (i << 16) | RVP_BIND_MATRIX;
        bind[2 * i + 1] = ((ULONG) RVP_MTX_MVP << 16) | i;
        bind[2 * (4 + i)] = ((4 + i) << 16) | RVP_BIND_MATRIX;
        bind[2 * (4 + i) + 1] = ((ULONG) RVP_MTX_MODELVIEW << 16) | i | RVP_MTXF_INVERSE;
        bind[2 * (8 + i)] = ((8 + i) << 16) | RVP_BIND_MATRIX;
        bind[2 * (8 + i) + 1] = ((ULONG) RVP_MTX_MODELVIEW << 16) | i | RVP_MTXF_INVERSE | RVP_MTXF_TRANSPOSE;
    }
    Fresh();
    SceneState();
    memset(&prog_a, 0, sizeof(prog_a));
    npg = 0;
    PosMvp();
    size = MakeBlob(RVP_IN_POS, RVP_OUT_POS, 12, 3, bind, 12, NULL, 0);
    Use(&prog_a, size);
    for (k = 0; k < 3; k++)
    {
        Core_LoadMatrixf(&core, mats[k]);
        CHECK_INT(VProg_Prepare(&core), 0);
        for (i = 0; i < 4; i++)
        {
            memcpy(row, &core.vp->pbuf[4 * (4 + i)], 16);
            for (j = 0; j < 4; j++)
            {
                sum = (k == 2) ? row[j] : row[0] * mats[k][4 * j] + row[1] * mats[k][4 * j + 1]
                    + row[2] * mats[k][4 * j + 2] + row[3] * mats[k][4 * j + 3];
                want = (i == j) ? 1.0f : 0.0f;
                CHECK(sum - want < 1e-4f && want - sum < 1e-4f);
                bits = core.vp->pbuf[4 * (8 + j) + i];
                memcpy(&f, &bits, 4);
                CHECK(f == row[j]);
            }
        }
    }
    VProg_Free(&core);
}

/* A program switched off with no matrix change in between: the fixed
 * function's next draw sends its MVP again all the same, once (the
 * card spoils what the fixed function keeps in vector memory while a
 * program runs: GLBench shader.vp.toggle, 2026-12-05, vprog.c
 * ForgetFixedVectors), and the draw after that does not. */
static void test_forgetvec(void)
{
    ULONG size;
    ULONG *mark;

    Fresh();
    SceneState();
    Tri(0, 0.0f);                       /* the fixed function: MVP sent */
    memset(&prog_a, 0, sizeof(prog_a));
    size = ProgA();
    Use(&prog_a, size);
    Tri(1, 0.0f);
    mark = cs.ptr;
    VProg_Enable(&core, 0);
    Tri(0, 0.0f);
    CHECK_INT(VecWrites(mark, cs.ptr, R_VS_MATRIX_2_MVP, R_VS_MATRIX_2_MVP + 4), 1);
    mark = cs.ptr;
    Tri(0, 0.0f);
    CHECK_INT(VecWrites(mark, cs.ptr, 0x000, 0x0c0), 0);
    Render(Streamed(), "forgetvec");
    Checked((ULONG) (cs.ptr - stream), "forgetvec");
    VProg_Free(&core);
}

/* --- fragment shaders ----------------------------------------------------------- */

static struct CoreFShader fs;

static void Arg(struct CoreFSArg *a, ULONG index, ULONG rep, ULONG mod)
{
    a->index = index;
    a->rep = rep;
    a->mod = mod;
}

/* REG_0 = the coordinates of set 0 as s, t, r; colour = REG_0 */
static void PassShader(void)
{
    struct CoreFSArg a[1];

    FShader_Init(&fs);
    CHECK_INT(FShader_Begin(&fs), 0);
    CHECK_INT(FShader_PassTexCoord(&fs, R2AFS_GL_REG_0_ATI, GL_TEXTURE0_ARB, R2AFS_GL_SWIZZLE_STR_ATI), 0);
    Arg(&a[0], R2AFS_GL_REG_0_ATI, GL_NONE, 0);
    CHECK_INT(FShader_ColorOp(&fs, R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, GL_NONE, 0, 1, a), 0);
    CHECK_INT(FShader_End(&fs), 0);
}

/* PassTexCoord with STR: the third value is r (0 for glTexCoord2f), not q
 * (1): blue stays dark (audit test-1, fcore-4: RE_CNTL's STQn_D3D was never
 * sent); TCL hands four coordinates out for the set */
static void test_stq(void)
{
    ULONG n, r, g, b, x, y, seen;

    Fresh();
    SceneState();
    PassShader();
    VProg_FsBind(&core, &fs);
    VProg_FsEnable(&core, 1);
    CHECK_INT(VProg_Active(&core), 1);
    Tri(1, 0.0f);
    n = Streamed();
    Render(n, "stq");
    CHECK(sim.reg[R_RE_CNTL >> 2] & R_VTX_STQ0_D3D);
    CHECK_INT(sim.reg[R_SE_TCL_OUTPUT_VTX_FMT_1 >> 2] & 7, 4);
    seen = 0;
    for (y = 40; y < 200; y++)
        for (x = 40; x < 280; x++)
        {
            Px((LONG) x, (LONG) y, &r, &g, &b);
            if (r > 40 || g > 40)
            {
                seen++;
                CHECK(b < 8);
            }
        }
    CHECK(seen > 1000);
    Checked(n, "stq");
    /* off: the core's own RE_CNTL and format come back */
    VProg_FsEnable(&core, 0);
    Tri(0, 0.0f);
    n = Streamed();
    Render(n, "stq-off");
    CHECK_INT(sim.reg[R_RE_CNTL >> 2] & (0x3fUL * R_VTX_STQ0_D3D), 0);
    CHECK_INT(sim.reg[R_SE_TCL_OUTPUT_VTX_FMT_1 >> 2] & 7, 2);
}

static ULONG hook_calls;

static void CountHook(struct Core *c)
{
    (void) c;
    hook_calls++;
}

/* Binding no shader while one runs calls the state hook, so the task's
 * table can drop the VP group (audit fcore-3) */
static void test_fsbind(void)
{
    Fresh();
    SceneState();
    PassShader();
    Core_SetStateHook(CountHook);
    VProg_FsBind(&core, &fs);
    VProg_FsEnable(&core, 1);
    CHECK_INT(core.vp->fs_active, 1);
    hook_calls = 0;
    VProg_FsBind(&core, NULL);
    CHECK_INT(core.vp->fs_active, 0);
    CHECK(hook_calls >= 1);
    /* still enabled with nothing bound: refused at the draw */
    CHECK_INT(VProg_Prepare(&core), 1);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    hook_calls = 0;
    VProg_FsEnable(&core, 0);
    CHECK(hook_calls >= 1);
    CHECK_INT(VProg_Enabled(&core), 0);
    Core_SetStateHook(NULL);
}

/* A sample from a cube unit reads cube coordinates (audit fcore-5) */
static void test_cube(void)
{
    struct CoreFSArg a[1];
    struct R2AfsImage img;

    FShader_Init(&fs);
    CHECK_INT(FShader_Begin(&fs), 0);
    CHECK_INT(FShader_SampleMap(&fs, R2AFS_GL_REG_0_ATI, GL_TEXTURE0_ARB, R2AFS_GL_SWIZZLE_STR_ATI), 0);
    Arg(&a[0], R2AFS_GL_REG_0_ATI, GL_NONE, 0);
    CHECK_INT(FShader_ColorOp(&fs, R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, GL_NONE, 0, 1, a), 0);
    CHECK_INT(FShader_End(&fs), 0);
    CHECK_INT(FShader_Compile(&fs, NULL, 0x01, 0x00, &img), 0);
    CHECK_INT(img.txformat_x[0] & R200_TEXCOORD_MASK, R200_TEXCOORD_NONPROJ);
    CHECK_INT(FShader_Compile(&fs, NULL, 0x01, 0x01, &img), 0);
    CHECK_INT(img.txformat_x[0] & R200_TEXCOORD_MASK, R200_TEXCOORD_CUBIC_ENV);
    CHECK_INT(FShader_Compile(&fs, NULL, 0x00, 0x01, &img), 0);    /* not bound: not a cube */
    CHECK_INT(img.txformat_x[0] & R200_TEXCOORD_MASK, R200_TEXCOORD_NONPROJ);
}

int main(void)
{
    vram = (ULONG *) calloc(1, VRAM_SIZE);
    memset(&core, 0, sizeof(core));
    test_frames();
    test_switch();
    test_toggle();
    test_toggle64();
    test_statedump();
    test_texmatrix();
    test_refused();
    test_blob();
    test_inbegin();
    test_clearvap();
    test_invalid();
    test_texinput();
    test_bank0off();
    test_reenable();
    test_holdfixed();
    test_forgetvec();
    test_params();
    test_inverse();
    test_palette();
    test_stq();
    test_fsbind();
    test_cube();
    VProg_Free(&core);
    Core_Free(&core);
    free(vram);
    return tk_done("test_vprog");
}
