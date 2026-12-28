/*
 * test_tex13.c -- GL 1.3 phase 1 (src/core/tex13.c, 2026-11-12): texture
 * units 2..5, cube maps, the combiner, the GL 1.2 formats and types,
 * sampling, separate specular. Two kinds of check: the packets (registers,
 * vertex layout, the packet checker, texels in video RAM) and pictures
 * through the reference rasteriser (r200sim), build/host/t13-*.ppm.
 *
 * And the other way round: a GLQuake-like two-unit frame never wakes
 * tex13.c (no routing field set, the same registers as before).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "r2pm4.h"
#include "r2check.h"
#include "r200sim.h"
#include "core31.h"
#include "texlost.h"

#define W_          320
#define H_          240
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00200000UL
#define VRAM_SIZE   0x01000000UL
#define FENCE_REG   R_SCRATCH_REG2

static ULONG stream[200000];
static ULONG *vram;
static struct Core core;
static struct R2Cs cs;
static struct Sim sim;

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; return 0; }

static void Fresh(void)
{
    struct CoreTarget t;
    struct CoreEnv e;

    Core_Free(&core);
    memset(&core, 0, sizeof(core));     /* Core_Init's promise (core.h) */
    memset(&e, 0, sizeof(e));           /* alloc_raw and the rest: none */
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
    e.free = HostFree;
    e.wait_idle = HostIdle;
    e.env = NULL;
    CHECK_INT(Core_Init(&core, &cs, &e, &t, TEX_GPU, vram + TEX_GPU / 4, TEX_SIZE), GL_NO_ERROR);
    Core_Viewport(&core, 0, 0, W_, H_);
}

static ULONG V(ULONG i)
{
    return cs.swap ? R2Cs_Swap32(stream[i]) : stream[i];
}

static float F(ULONG bits)
{
    float f;

    memcpy(&f, &bits, 4);
    return f;
}

static ULONG LastReg(ULONG reg)
{
    ULONG i;
    ULONG n;
    ULONG h;
    ULONG k;
    ULONG val;

    val = 0xdeadbeefUL;
    n = (ULONG) (cs.ptr - stream);
    for (i = 0; i < n; i += (R2_PKT_TYPE(h) == 2) ? 1 : 2 + R2_PKT_COUNT(h))
    {
        h = V(i);
        if (R2_PKT_TYPE(h) != 0)
            continue;
        for (k = 0; k <= R2_PKT_COUNT(h); k++)
            if ((R2_PKT0_ONE_REG_WR(h) ? R2_PKT0_REG(h) : R2_PKT0_REG(h) + 4 * k) == reg)
                val = V(i + 1 + k);
    }
    return val;
}

/* The last immediate draw: its first vertex dword and vertex count */
static ULONG LastImmd(ULONG *nverts)
{
    ULONG n;
    ULONG i;
    ULONG h;
    ULONG len;
    ULONG at;

    n = (ULONG) (cs.ptr - stream);
    at = 0;
    *nverts = 0;
    for (i = 0; i < n; i += len)
    {
        h = V(i);
        len = (R2_PKT_TYPE(h) == 2) ? 1 : (R2_PKT_TYPE(h) == 1) ? 3 : R2_PKT_COUNT(h) + 2;
        if (R2_PKT_TYPE(h) == 3 && R2_PKT3_OPCODE(h) == R2_OP_3D_DRAW_IMMD_2)
        {
            at = i + 2;
            *nverts = V(i + 1) >> 16;
        }
    }
    return at;
}

static LONG Peek(APTR ctx, ULONG gpu, ULONG *val)
{
    (void) ctx;
    if (gpu + 4 > VRAM_SIZE)
        return -1;
    *val = vram[gpu / 4];
    return 0;
}

static LONG Checked(void)
{
    struct R2ChkCfg cfg;
    struct R2ChkState st;
    struct R2ChkError err;
    LONG e;

    memset(&cfg, 0, sizeof(cfg));
    cfg.range[0].gpu = COLOR_GPU; cfg.range[0].size = W_ * H_ * 2; cfg.range[0].kinds = R2K_COLOR;
    cfg.range[1].gpu = DEPTH_GPU; cfg.range[1].size = W_ * H_ * 2; cfg.range[1].kinds = R2K_DEPTH;
    cfg.range[2].gpu = TEX_GPU; cfg.range[2].size = TEX_SIZE;
    cfg.range[2].kinds = R2K_TEXTURE | R2K_VERTEX | R2K_INDEX;
    cfg.nranges = 3;
    cfg.fence_reg = FENCE_REG;
    cfg.peek = Peek;
    R2Chk_Reset(&st);
    e = R2Chk_Run(&cfg, &st, stream, (ULONG) (cs.ptr - stream), cs.swap, 0, &err);
    if (e != R2CE_OK)
        printf("  checker: %s at %lu what 0x%lx value 0x%lx\n", R2Chk_ErrorName(e),
               (unsigned long) err.at, (unsigned long) err.what, (unsigned long) err.value);
    return e;
}

/* A texel of level l, face f in video RAM, as the GPU reads it */
static ULONG Texel(const struct CoreTex *t, ULONG f, ULONG l, ULONG x, ULONG y)
{
    ULONG byte;
    ULONG g;

    byte = t->gpu + f * t->face_bytes + t->lofs[l] + y * t->pitch[l] + x * t->cpp;
    g = R2Cs_Swap32(vram[byte / 4]);        /* tex_swap: stored reversed */
    g >>= (byte & 3) * 8;
    return t->cpp == 1 ? (g & 0xff) : t->cpp == 4 ? g : (g & 0xffff);
}

static void Ortho(void)
{
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Ortho(&core, 0, W_, 0, H_, -10, 10);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
}

static void Render(const char *name)
{
    char path[128];

    Sim_Init(&sim, vram, 0, VRAM_SIZE, cs.swap, 1);
    Sim_Run(&sim, stream, (ULONG) (cs.ptr - stream));
    snprintf(path, sizeof(path), "build/host/t13-%s.ppm", name);
    Sim_WritePPM(&sim, path, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, W_, H_);
    CHECK_INT(sim.unsupported, 0);
}

static ULONG Px(LONG x, LONG y)
{
    return Sim_Pixel(&sim, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, (ULONG) x, (ULONG) (H_ - 1 - y));
}

/* each channel within tol of r, g, b */
static int Near3(ULONG px, LONG r, LONG g, LONG b, LONG tol)
{
    LONG pr = (LONG) ((px >> 16) & 255), pg = (LONG) ((px >> 8) & 255), pb = (LONG) (px & 255);

    if (pr - r > tol || r - pr > tol || pg - g > tol || g - pg > tol || pb - b > tol || b - pb > tol)
    {
        printf("  pixel 0x%06lx, want about %ld %ld %ld\n", (unsigned long) px, (long) r, (long) g, (long) b);
        return 0;
    }
    return 1;
}
#define CHECK_PX(x, y, r, g, b) CHECK(Near3(Px(x, y), r, g, b, 10))

/* A 1 x 1 texture of one colour (RGBA8) bound and enabled on unit u */
static void Solid(ULONG u, ULONG name, UBYTE r, UBYTE g, UBYTE b, UBYTE a)
{
    UBYTE px[4];

    px[0] = r; px[1] = g; px[2] = b; px[3] = a;
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + u);
    Core_BindTexture(&core, GL_TEXTURE_2D, name);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
}

/* An axis-aligned quad, every unit's coordinates (s, t) at the corners */
static void Quad(float x, float y, float d, ULONG units)
{
    static const float cs_[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    ULONG k;
    ULONG u;

    Core_Begin(&core, GL_QUADS);
    for (k = 0; k < 4; k++)
    {
        for (u = 0; u < CORE_UNITS; u++)
            if (units & (1UL << u))
                Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + u, cs_[k][0], cs_[k][1]);
        Core_Vertex3f(&core, x + d * cs_[k][0], y + d * cs_[k][1], 0.0f);
    }
    Core_End(&core);
}

/* --- Units 2..5 ------------------------------------------------------------------- */

static void test_units6(void)
{
    ULONG at;
    ULONG nv;
    ULONG u;
    ULONG fmt1;
    LONG n;

    Fresh();
    Ortho();
    for (u = 0; u < 6; u++)
        Solid(u, 10 + u, 255, 255, 255, 255);
    CHECK_INT(core.wide_on, 1);
    CHECK_INT(core.x_route, 1);         /* the active unit is 5 */
    Core_Begin(&core, GL_TRIANGLES);
    for (u = 0; u < 6; u++)
        Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + u, 0.125f * (float) u, 1.0f + (float) u);
    Core_Color4ub(&core, 1, 2, 3, 4);
    Core_Vertex3f(&core, 1, 2, 3);
    Core_Vertex3f(&core, 4, 5, 6);
    Core_Vertex3f(&core, 7, 8, 9);
    Core_End(&core);
    CHECK_INT(core.vtx_dw, 4 + 12);
    fmt1 = 0;
    for (u = 0; u < 6; u++)
        fmt1 |= 2UL << (3 * u);
    CHECK_HEX(LastReg(R_SE_VTX_FMT_1), fmt1);
    CHECK_HEX(LastReg(R_SE_TCL_OUTPUT_VTX_FMT_1), fmt1);
    CHECK_HEX(LastReg(R_PP_CNTL) & (0x3fUL * R_TEX_0_ENABLE), 0x3fUL * R_TEX_0_ENABLE);
    CHECK_HEX(LastReg(R_PP_CNTL) & (0x7fUL * R_TEX_BLEND_0_ENABLE), 0x3fUL * R_TEX_BLEND_0_ENABLE);
    at = LastImmd(&nv);
    CHECK_INT(nv, 3);
    if (at != 0)
    {
        CHECK(F(V(at + 1 * 16 + 1)) == 5.0f);         /* the second vertex's y */
        CHECK_HEX(V(at + 3), 0x04030201UL);           /* the colour */
        for (u = 0; u < 6; u++)
        {
            CHECK(F(V(at + 4 + 2 * u)) == 0.125f * (float) u);
            CHECK(F(V(at + 5 + 2 * u)) == 1.0f + (float) u);
        }
    }
    /* every unit's texture registers, stage 5's blend */
    for (u = 0; u < 6; u++)
        CHECK(LastReg(R_PP_TXOFFSET_0 + u * R_PP_TXOFFSET_STRIDE) == core.tex[10 + u]->gpu);
    CHECK(LastReg(R_PP_TXCBLEND_0 + 5 * R_PP_TXBLEND_STRIDE) != 0xdeadbeefUL);
    CHECK_INT(Checked(), R2CE_OK);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Core_GetIntegerv(&core, GL_MAX_TEXTURE_UNITS_ARB, &n);
    CHECK_INT(n, 6);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + 6);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    /* units 2..5 off again, unit 0 active: the narrow way once more */
    for (u = 2; u < 6; u++)
    {
        Core_ActiveTexture(&core, GL_TEXTURE0_ARB + u);
        Core_Enable(&core, GL_TEXTURE_2D, 0);
    }
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(core.wide_on, 0);
    CHECK_INT(core.x_route, 0);
    CHECK_INT(core.vslow, 0);
    /* the 2D bindings tex13.c kept are texture.c's again */
    CHECK_INT(core.bound[0], 10);
    CHECK_INT(core.bound[1], 11);
}

/* Units 2..5 from client arrays (glDrawArrays, glDrawElements) */
static void test_units6_arrays(void)
{
    static float pos[3 * 3] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };
    static float tc[6][3 * 2];
    static const UWORD idx[3] = { 2, 1, 0 };
    ULONG at;
    ULONG nv;
    ULONG u;
    ULONG i;

    Fresh();
    for (u = 0; u < 6; u++)
    {
        Solid(u, 20 + u, 255, 255, 255, 255);
        for (i = 0; i < 6; i++)
            tc[u][i] = (float) (10 * u + i);
        Core_ClientActiveTexture(&core, GL_TEXTURE0_ARB + u);
        Core_TexCoordPointer(&core, 2, GL_FLOAT, 0, tc[u]);
        Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    }
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_DrawArrays(&core, GL_TRIANGLES, 0, 3);
    at = LastImmd(&nv);
    CHECK_INT(nv, 3);
    if (at != 0)
    {
        CHECK(F(V(at + 16 * 2 + 0)) == 7.0f);
        CHECK(F(V(at + 16 * 2 + 4 + 2 * 4)) == 44.0f);     /* vertex 2, unit 4's s */
        CHECK(F(V(at + 16 * 1 + 4 + 2 * 5 + 1)) == 53.0f); /* vertex 1, unit 5's t */
    }
    Core_DrawElements(&core, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    at = LastImmd(&nv);
    CHECK_INT(nv, 3);
    if (at != 0)
        CHECK(F(V(at + 4 + 2 * 3)) == 34.0f);              /* vertex 0 is element 2: unit 3's s */
    CHECK_INT(Checked(), R2CE_OK);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}


static void CubeFaces(ULONG name, ULONG size);

/* Wide draws on locked arrays (2026-11-30, tex13.c Tex13_DrawLocked): each
 * locked vertex packed once into the stream in the wide layout, the card
 * walks the indices -- no immediate packet; the faces of a cube map drawn
 * that way as by glBegin */
static void test_wide_locked(void)
{
    static float pos[3 * 3] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 };
    static float tc[6][3 * 2];
    static const UWORD idx[3] = { 2, 1, 0 };
    static const float dir[6][3] = { { 1, 0.2f, 0.1f }, { -1, 0.2f, 0.1f }, { 0.2f, 1, 0.1f },
                                     { 0.2f, -1, 0.1f }, { 0.1f, 0.2f, 1 }, { 0.1f, 0.2f, -1 } };
    static const LONG want[6][3] = { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 },
                                     { 255, 255, 0 }, { 0, 255, 255 }, { 255, 0, 255 } };
    static float qpos[24 * 3];
    static float qtc[24 * 3];
    static UWORD qix[24];
    ULONG nv;
    ULONG u;
    ULONG i;
    ULONG f;
    ULONG k;
    const ULONG *v;

    /* A. six units, glDrawElements and glDrawArrays inside the lock */
    Fresh();
    for (u = 0; u < 6; u++)
    {
        Solid(u, 20 + u, 255, 255, 255, 255);
        for (i = 0; i < 6; i++)
            tc[u][i] = (float) (10 * u + i);
        Core_ClientActiveTexture(&core, GL_TEXTURE0_ARB + u);
        Core_TexCoordPointer(&core, 2, GL_FLOAT, 0, tc[u]);
        Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    }
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_LockArrays(&core, 0, 3);
    Core_DrawElements(&core, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_draws, 1);            /* the card's way */
    CHECK_INT(core.stat_lock_uploads, 1);
    (void) LastImmd(&nv);
    CHECK_INT(nv, 0);                               /* no vertex by vertex */
    v = core.stream_cpu;                            /* the lock packed from the stream's start */
    CHECK(F(R2Cs_Swap32(v[16 * 2 + 0])) == 7.0f);   /* vertex 2's x (16 dwords a vertex) */
    CHECK(F(R2Cs_Swap32(v[16 * 2 + 4 + 2 * 4])) == 44.0f);     /* vertex 2, unit 4's s */
    CHECK(F(R2Cs_Swap32(v[16 * 1 + 4 + 2 * 5 + 1])) == 53.0f); /* vertex 1, unit 5's t */
    Core_DrawArrays(&core, GL_TRIANGLES, 0, 3);
    CHECK_INT(core.stat_lock_draws, 2);
    (void) LastImmd(&nv);
    CHECK_INT(nv, 0);
    Core_UnlockArrays(&core);
    Core_DrawElements(&core, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_draws, 2);             /* outside a lock: as before */
    (void) LastImmd(&nv);
    CHECK_INT(nv, 3);
    CHECK_INT(Checked(), R2CE_OK);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* B. a cube map's six faces from locked arrays (s t r), as test_cube_draw by glBegin */
    Fresh();
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    CubeFaces(1, 4);
    Core_Enable(&core, GL_TEXTURE_CUBE_MAP, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    for (f = 0; f < 6; f++)
        for (k = 0; k < 4; k++)
        {
            i = f * 4 + k;
            qpos[i * 3 + 0] = 10.0f + 50.0f * (float) f + ((k == 1 || k == 2) ? 40.0f : 0.0f);
            qpos[i * 3 + 1] = 10.0f + ((k >= 2) ? 40.0f : 0.0f);
            qpos[i * 3 + 2] = 0.0f;
            qtc[i * 3 + 0] = dir[f][0];
            qtc[i * 3 + 1] = dir[f][1];
            qtc[i * 3 + 2] = dir[f][2];
            qix[i] = (UWORD) i;
        }
    Core_ClientActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_TexCoordPointer(&core, 3, GL_FLOAT, 0, qtc);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, qpos);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_LockArrays(&core, 0, 24);
    Core_DrawElements(&core, GL_QUADS, 24, GL_UNSIGNED_SHORT, qix);
    Core_UnlockArrays(&core);
    CHECK_INT(core.stat_lock_draws, 1);
    Render("wide-locked-cube");
    for (f = 0; f < 6; f++)
        CHECK_PX(30 + 50 * (LONG) f, 30, want[f][0], want[f][1], want[f][2]);
    CHECK_INT(Checked(), R2CE_OK);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* GLQuake's frame: two units, the classic modes -- tex13.c stays asleep */
static void test_narrow_untouched(void)
{
    ULONG pp;

    Fresh();
    Ortho();
    Solid(0, 1, 255, 255, 255, 255);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    Solid(1, 2, 128, 128, 128, 255);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Quad(0, 0, 10, 3);
    CHECK_INT(core.wide_on, 0);
    CHECK_INT(core.x_route, 0);
    CHECK_INT(core.comb_x, 0);
    CHECK_INT(core.tex_x, 0);
    CHECK_INT(core.vslow, 0);
    CHECK_INT(core.vtx_dw, 8);
    pp = LastReg(R_PP_CNTL);
    CHECK_HEX(pp & (0x7fUL * R_TEX_BLEND_0_ENABLE), 3UL * R_TEX_BLEND_0_ENABLE);
    /* 0.11's registers for REPLACE + MODULATE (hwstate.c EmitCombiner) */
    CHECK_HEX(LastReg(R_PP_TXCBLEND_0), (R_TXC_ARG_R0_COLOR << R_TXC_ARG_C_SHIFT) | R_TXC_OP_MADD);
    CHECK_HEX(LastReg(R_PP_TXCBLEND_0 + R_PP_TXBLEND_STRIDE),
              (R_TXC_ARG_R1_COLOR << R_TXC_ARG_A_SHIFT) | (R_TXC_ARG_R0_COLOR << R_TXC_ARG_B_SHIFT)
              | R_TXC_OP_MADD);
    CHECK_HEX(LastReg(R_PP_TXCBLEND2_0 + R_PP_TXBLEND_STRIDE),
              R_TXC_CLAMP_0_1 | R_TXC_OUTPUT_REG_R0 | (1UL << R_TXC_TFACTOR_SEL_SHIFT));
    CHECK_INT(Checked(), R2CE_OK);
}

/* --- The combiner ---------------------------------------------------------------- */

static void test_combine_regs(void)
{
    ULONG cb;
    ULONG cb2;
    ULONG ab2;

    Fresh();
    Solid(0, 1, 200, 100, 50, 255);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_INTERPOLATE);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_OPERAND2_RGB, GL_SRC_ALPHA);
    CHECK_INT(core.comb_x, 1);
    Quad(0, 0, 10, 1);
    /* LERP: A = arg1 (previous: the diffuse colour in stage 0), B = arg0
     * (the texture, R0), C = arg2 (the constant's alpha) */
    cb = LastReg(R_PP_TXCBLEND_0);
    CHECK_HEX(cb, (R_TXC_ARG_DIFFUSE_COLOR << R_TXC_ARG_A_SHIFT) | (R_TXC_ARG_R0_COLOR << R_TXC_ARG_B_SHIFT)
              | ((R_TXC_ARG_TFACTOR_COLOR + 1) << R_TXC_ARG_C_SHIFT) | R_TXC_OP_LERP);
    CHECK(LastReg(R_PP_TFACTOR_0) != 0xdeadbeefUL);
    /* DOT3_RGBA, RGB_SCALE 4: both arguments biased and doubled, alpha the dot */
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_DOT3_RGBA);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_RGB_SCALE, 4);
    Quad(0, 0, 10, 1);
    cb = LastReg(R_PP_TXCBLEND_0);
    CHECK_HEX(cb & R_TXC_OP_MASK, R_TXC_OP_DOT3);
    CHECK_HEX(cb & (R_TXC_BIAS_ARG_A | R_TXC_BIAS_ARG_B | R_TXC_SCALE_ARG_A | R_TXC_SCALE_ARG_B),
              R_TXC_BIAS_ARG_A | R_TXC_BIAS_ARG_B | R_TXC_SCALE_ARG_A | R_TXC_SCALE_ARG_B);
    cb2 = LastReg(R_PP_TXCBLEND2_0);
    ab2 = LastReg(R_PP_TXABLEND2_0);
    CHECK_HEX((cb2 >> R_TXC_SCALE_SHIFT) & 7, 2);
    CHECK(ab2 & R_TXA_DOT_ALPHA);
    CHECK_HEX((ab2 >> R_TXC_SCALE_SHIFT) & 7, 2);
    /* EXT's dot3: no scale */
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_DOT3_RGB_EXT);
    Quad(0, 0, 10, 1);
    CHECK_HEX((LastReg(R_PP_TXCBLEND2_0) >> R_TXC_SCALE_SHIFT) & 7, 0);
    /* errors */
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_DOT3_RGB);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_RGB_SCALE, 3);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_TEXTURE0_ARB + 6);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_OPERAND0_ALPHA, GL_SRC_COLOR);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    /* back to a classic mode: the narrow combiner again */
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    CHECK_INT(core.comb_x, 0);
    CHECK_INT(Checked(), R2CE_OK);
}

/* --- The two ways to give the units stages ------------------------------------------ */

#define CARD_N      0x1400              /* registers up to 0x4fff */
static ULONG card[CARD_N], card_at;     /* what the stream left in them, up to card_at */

static void Card(void)
{
    ULONG i, h, n, k, reg;

    n = (ULONG) (cs.ptr - stream);
    for (i = card_at; i < n; i += 1 + (R2_PKT_TYPE(h) == 2 ? 0 : R2_PKT_COUNT(h) + 1))
    {
        h = V(i);
        if (R2_PKT_TYPE(h) != 0)
            continue;
        for (k = 0; k <= R2_PKT_COUNT(h); k++)
        {
            reg = (R2_PKT0_REG(h) + (R2_PKT0_ONE_REG_WR(h) ? 0 : 4 * k)) >> 2;
            if (reg < CARD_N)
                card[reg] = V(i + 1 + k);
        }
    }
    card_at = n;
}

/* whether a combiner stage that is on reads PP_TFACTOR_n */
static int Constant(ULONG n)
{
    ULONG k, j, sh, arg, sel;

    for (k = 0; k < CORE_UNITS; k++)
        if (card[R_PP_CNTL >> 2] & (R_TEX_BLEND_0_ENABLE << k))
            for (j = 0; j < 2; j++)
                for (sh = 0; sh < 15; sh += 5)
                {
                    arg = (card[(R_PP_TXCBLEND_0 + k * R_PP_TXBLEND_STRIDE + 8 * j) >> 2] >> sh) & 31;
                    sel = card[(R_PP_TXCBLEND2_0 + k * R_PP_TXBLEND_STRIDE + 8 * j) >> 2];
                    if ((arg == 8 || arg == 9) && ((sel >> R_TXC_TFACTOR_SEL_SHIFT) & 7) == n)
                        return 1;
                }
    return 0;
}

/* a register that takes part in the picture as it is now: PP_CNTL, the stages
 * that are on, the constants they read, the registers of the units that are,
 * vertex formats, depth, stencil and what else the wide validate writes its
 * own way */
static int Matters(ULONG reg)
{
    ULONG u;

    if (reg >= R_PP_TFACTOR_0 && reg < R_PP_TFACTOR_0 + CORE_UNITS * R_PP_TFACTOR_STRIDE)
        return Constant((reg - R_PP_TFACTOR_0) / R_PP_TFACTOR_STRIDE);

    for (u = 0; u < CORE_UNITS; u++)
        if (reg >= R_PP_TXCBLEND_0 + u * R_PP_TXBLEND_STRIDE && reg < R_PP_TXCBLEND_0 + (u + 1) * R_PP_TXBLEND_STRIDE)
            return (card[R_PP_CNTL >> 2] & (R_TEX_BLEND_0_ENABLE << u)) != 0;
    for (u = 0; u < CORE_UNITS; u++)
        if ((reg >= R_PP_TXFILTER_0 + u * R_PP_TXUNIT_STRIDE && reg < R_PP_TXFILTER_0 + (u + 1) * R_PP_TXUNIT_STRIDE)
            || reg == R_PP_TXOFFSET_0 + u * R_PP_TXOFFSET_STRIDE)
            return (card[R_PP_CNTL >> 2] & (R_TEX_0_ENABLE << u)) != 0;
    switch (reg)
    {
        case R_PP_CNTL: case R_SE_VTX_FMT_0: case R_SE_VTX_FMT_1: case R_SE_TCL_OUTPUT_VTX_FMT_1:
        case R_RB3D_CNTL: case R_RB3D_ZSTENCILCNTL: case R_RB3D_STENCILREFMASK: case R_RB3D_DEPTHOFFSET:
        case R_SE_ZBIAS_FACTOR: case R_SE_ZBIAS_FACTOR + 4: case R_SE_CNTL:
            return 1;
        case R_RE_CNTL:
            return (card[R_PP_CNTL >> 2] & (0x3fUL * R_TEX_0_ENABLE)) != 0;
    }
    return 0;
}

static ULONG pack_rnd;
static ULONG Rnd(ULONG n) { pack_rnd = (pack_rnd * 1103515245UL + 12345UL) & 0xffffffffUL; return (pack_rnd >> 16) % n; }

static void Colour(ULONG u, float r, float g, float b)
{
    float v[4];

    v[0] = r; v[1] = g; v[2] = b; v[3] = 1.0f;
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + u);
    Core_TexEnvfv(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, v);
}

static void Combine(ULONG u)            /* the unit's constant colour alone */
{
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + u);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_REPLACE);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_CONSTANT);
}

/* GL_BLEND's constant and GL_COMBINE's are one register: a colour that was
 * GL_COMBINE's before GL_BLEND had another; and one from before the card's
 * state was lost, for a unit that comes on after it */
static void test_env_colours(void)
{
    ULONG u, i;

    for (u = 0; u < 2; u++)
    {
        Fresh();
        Ortho();
        Core_Color4ub(&core, 255, 255, 255, 255);
        Solid(u, 1 + u, 255, 255, 255, 255);
        Combine(u);
        Colour(u, 0, 1, 0);
        Quad(0, 0, 40, 1UL << u);
        Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_BLEND);
        Colour(u, 1, 0, 0);
        Quad(40, 0, 40, 1UL << u);
        Combine(u);
        Colour(u, 0, 1, 0);
        Quad(80, 0, 40, 1UL << u);
        Render("colours");
        CHECK_PX(20, 20, 0, 255, 0);
        CHECK_PX(60, 20, 255, 0, 0);
        CHECK_PX(100, 20, 0, 255, 0);
    }
    Fresh();
    Ortho();
    card_at = 0;
    for (u = 0; u < 2; u++)
    {
        Solid(u, 1 + u, 255, 255, 255, 255);
        Combine(u);
        Colour(u, 0, u ? 1.0f : 0.0f, u ? 0.0f : 1.0f);
    }
    Quad(0, 0, 40, 3);
    Card();
    for (i = 0; i < CARD_N; i++)
        card[i] = 0xdeadbeefUL;                 /* another program's */
    Core_Forget(&core);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Quad(40, 0, 40, 2);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Quad(80, 0, 40, 3);
    Card();
    CHECK_HEX(card[R_PP_TFACTOR_0 >> 2], 0xff0000ffUL);
    CHECK_HEX(card[(R_PP_TFACTOR_0 + R_PP_TFACTOR_STRIDE) >> 2], 0xff00ff00UL);
    CHECK_INT(Checked(), R2CE_OK);
}

/* A mode or a target that goes over from tex13.c's combiner to the GL 1.1 one
 * or back, units on and off, the wide validate for other reasons (a cube map,
 * a LOD bias, V30's arrays, a 24-bit depth buffer), the units' colours, the
 * card's state lost: what the card has at a draw is what it has when everything is sent again */
static void test_env_packing(void)
{
    static const ULONG mode[8] = { GL_MODULATE, GL_REPLACE, GL_BLEND, GL_ADD, GL_DECAL, GL_COMBINE, GL_COMBINE, GL_COMBINE };
    static ULONG was[CARD_N];
    ULONG i, u, k, r, alone, on, wrong;
    float f;

    /* unit 1 alone: its texture in the picture, from GL_COMBINE to each mode */
    for (k = 0; k < 5; k++)
    {
        Fresh();
        Ortho();
        Core_Color4ub(&core, 255, 255, 255, 255);
        Solid(1, 2, 0, 0, 255, 255);
        Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
        Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_REPLACE);
        Quad(0, 0, 40, 2);
        Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (LONG) mode[k]);
        Quad(40, 0, 40, 2);
        Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
        Quad(80, 0, 40, 2);
        Render("packing");
        CHECK_PX(20, 20, 0, 0, 255);
        if (mode[k] == GL_ADD)
            CHECK_PX(60, 20, 255, 255, 255);
        else if (mode[k] == GL_BLEND)           /* the constant is 0: Cf (1 - Ct) */
            CHECK_PX(60, 20, 255, 255, 0);
        else
            CHECK_PX(60, 20, 0, 0, 255);
        CHECK_PX(100, 20, 0, 0, 255);
    }
    /* a classic mode for another sends PP_CNTL no more than before */
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Quad(0, 0, 40, 2);
    CHECK_INT(core.comb_x, 0);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    CHECK_HEX(core.dirty & (D_COMBINE | D_PPCNTL), D_COMBINE);

    alone = wrong = 0;
    for (i = 0; i < 6000; i++)
    {
        if (i % 500 == 0)
        {
            pack_rnd = 7 * i + 1;
            Fresh();
            Ortho();
            card_at = 0;
            memset(card, 0, sizeof(card));
            CubeFaces(30, 4);
            for (u = 0; u < CORE_UNITS; u++)
            {
                Solid(u, 10 + u, 255, 255, 255, 255);
                Core_Enable(&core, GL_TEXTURE_2D, u < 2);
                Core_BindTexture(&core, GL_TEXTURE_CUBE_MAP, 30);
            }
        }
        for (k = 1 + Rnd(3); k > 0; k--)
        {
            u = Rnd(Rnd(4) ? 2 : CORE_UNITS);
            Core_ActiveTexture(&core, GL_TEXTURE0_ARB + u);
            switch (Rnd(13))
            {
                case 10: case 11:
                    Colour(u, 0, (float) Rnd(2), 1);
                    break;
                case 12:
                    Combine(u);
                    break;
                case 0: case 1: case 2: case 3:
                    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (LONG) mode[Rnd(8)]);
                    break;
                case 4: case 5: case 6:
                    Core_Enable(&core, GL_TEXTURE_2D, u == 1 ? Rnd(4) != 0 : Rnd(3) == 0);
                    break;
                case 7:
                    Core_Enable(&core, GL_TEXTURE_CUBE_MAP, Rnd(5) == 0);
                    break;
                case 8:
                    Core_Enable(&core, MGL_ARRAY_TRANSFORMATIONS, Rnd(3) != 0);
                    break;
                default:
                    f = (float) Rnd(3) * 0.5f;
                    if (Rnd(8) == 0)
                        Core_TexEnvfv(&core, GL_TEXTURE_FILTER_CONTROL_EXT, GL_TEXTURE_LOD_BIAS_EXT, &f);
                    else if (Rnd(20) == 0)
                        CHECK_INT(Core31_Z24(&core), GL_NO_ERROR);
                    else
                        Core_BindTexture(&core, GL_TEXTURE_2D, 10 + Rnd(7));    /* 16: no image */
                    break;
            }
        }
        if (Rnd(9) == 0)
        {
            Card();
            for (r = 0; r < CARD_N; r++)
                card[r] = 0xdeadbeefUL;         /* another program had the card */
            Core_Forget(&core);
        }
        on = Core_UnitsOn(&core);
        Quad(0, 0, 10, on);
        Card();
        memcpy(was, card, sizeof(was));
        if (Rnd(3))
            continue;                           /* let changes pile up */
        Core_Forget(&core);
        Quad(0, 0, 10, on);
        Card();
        if (on == 2)
            alone++;
        for (r = 0; r < CARD_N; r++)
            if (was[r] != card[r] && Matters(r << 2))
            {
                if (wrong++ < 5)
                    printf("  step %lu, units 0x%lx, comb_x 0x%lx: register 0x%lx was 0x%08lx, want 0x%08lx\n",
                           (unsigned long) i, (unsigned long) on, (unsigned long) core.comb_x, (unsigned long) (r << 2),
                           (unsigned long) was[r], (unsigned long) card[r]);
                break;
            }
    }
    CHECK_INT(wrong, 0);
    CHECK(alone > 100);                         /* unit 1 alone, compared */
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(Checked(), R2CE_OK);
}

/* The crossbar: a later stage reads unit 0's texel, so stage 0 must not
 * write its result into R0 (Mesa r200UpdateAllTexEnv's registers) */
static void test_crossbar_regs(void)
{
    Fresh();
    Solid(0, 1, 255, 0, 0, 255);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Solid(1, 2, 0, 0, 255, 255);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_ADD);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_TEXTURE0_ARB);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_SOURCE1_RGB, GL_TEXTURE1_ARB);
    Quad(0, 0, 10, 3);
    /* stage 1 writes R0, reads R0 and R1; stage 0 writes R2 */
    CHECK_HEX((LastReg(R_PP_TXCBLEND2_0 + R_PP_TXBLEND_STRIDE) >> R_TXC_OUTPUT_REG_SHIFT) & 7, 1);
    CHECK_HEX((LastReg(R_PP_TXCBLEND2_0) >> R_TXC_OUTPUT_REG_SHIFT) & 7, 3);
    CHECK_HEX(LastReg(R_PP_TXCBLEND_0 + R_PP_TXBLEND_STRIDE) & 0x3ffUL,
              R_TXC_ARG_R0_COLOR | (R_TXC_ARG_ZERO << R_TXC_ARG_B_SHIFT));
    CHECK_INT(Checked(), R2CE_OK);
}

/* --- Cube maps --------------------------------------------------------------------- */

static void CubeFaces(ULONG name, ULONG size)
{
    static const UBYTE col[6][4] = { { 255, 0, 0, 255 }, { 0, 255, 0, 255 }, { 0, 0, 255, 255 },
                                     { 255, 255, 0, 255 }, { 0, 255, 255, 255 }, { 255, 0, 255, 255 } };
    UBYTE px[16 * 16 * 4];
    ULONG f;
    ULONG i;

    Core_BindTexture(&core, GL_TEXTURE_CUBE_MAP, name);
    for (f = 0; f < 6; f++)
    {
        for (i = 0; i < size * size; i++)
            memcpy(px + 4 * i, col[f], 4);
        Core_TexImage2D(&core, GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA8, (LONG) size, (LONG) size, 0,
                        GL_RGBA, GL_UNSIGNED_BYTE, px);
    }
    Core_TexParameteri(&core, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

static void test_cube_regs(void)
{
    struct CoreTex *t;
    ULONG f;
    ULONG at;
    ULONG nv;
    LONG n;

    Fresh();
    Ortho();
    CubeFaces(30, 4);
    t = core.tex[30];
    CHECK(t != NULL && t->cube && t->levels == 1);
    if (t == NULL)
        return;
    CHECK_HEX(Texel(t, 3, 0, 1, 1), 0xffffff00UL);  /* face -Y yellow, ARGB8888 */
    Core_Enable(&core, GL_TEXTURE_CUBE_MAP, 1);
    CHECK_INT(core.wide_on, 1);
    CHECK_INT(core.bound[0], 30);
    Core_Begin(&core, GL_TRIANGLES);
    Core_TexCoord4f(&core, 0.25f, 0.5f, -1.0f, 1.0f);
    Core_Vertex3f(&core, 0, 0, 0);
    Core_Vertex3f(&core, 10, 0, 0);
    Core_Vertex3f(&core, 0, 10, 0);
    Core_End(&core);
    CHECK_INT(core.vtx_dw, 7);
    CHECK_HEX(LastReg(R_SE_VTX_FMT_1), 3);
    at = LastImmd(&nv);
    if (at != 0)
        CHECK(F(V(at + 6)) == -1.0f);               /* r */
    CHECK(LastReg(R_PP_TXFORMAT_0) & R_TXFORMAT_CUBIC_MAP_ENABLE);
    CHECK_HEX((LastReg(R_PP_TXFORMAT_0) >> R_TXFORMAT_F5_WIDTH_SHIFT) & 0xff, 0x22);
    CHECK_HEX(LastReg(R_PP_TXFORMAT_X_0) & (7UL << 16), R_TEXCOORD_CUBIC_ENV);
    CHECK_HEX(LastReg(R_PP_CUBIC_FACES_0), 0x22222222UL);
    for (f = 1; f < 6; f++)
        CHECK_HEX(LastReg(R_PP_CUBIC_OFFSET_F1_0 + 4 * (f - 1)), t->gpu + f * t->face_bytes);
    CHECK_INT(Checked(), R2CE_OK);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Core_GetIntegervX(&core, GL_TEXTURE_BINDING_CUBE_MAP, &n);
    CHECK_INT(n, 30);
    /* errors: a face not square, a cube name as 2D, a 2D name as a cube */
    Core_TexImage2D(&core, GL_TEXTURE_CUBE_MAP_POSITIVE_X, 0, GL_RGBA, 4, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    Core_BindTexture(&core, GL_TEXTURE_2D, 30);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    Solid(1, 31, 1, 2, 3, 4);
    Core_BindTexture(&core, GL_TEXTURE_CUBE_MAP, 31);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    /* the cube off: unit 0's 2D binding (0) back, two coordinates */
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_Enable(&core, GL_TEXTURE_CUBE_MAP, 0);
    CHECK_INT(core.bound[0], 0);
    CHECK_INT(core.wide_on, 0);
}

/* minigl 31 M6: a 3D texture -- slices stacked as w x (h * d), TXFORMAT's
 * height h's, TXFORMAT_X VOLUME with the depth, three coordinates, STQ_D3D,
 * a slice replaced by glTexSubImage3D, and GL_TEXTURE_3D under a cube map */
static void test_vol_regs(void)
{
    static UBYTE px[4 * 4 * 4 * 4];
    static const float vol_q[16] = { 1, 0, 0, 0.5f, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1.5f };
    UBYTE white[4 * 4 * 4];
    struct CoreTex *t;
    ULONG i;
    ULONG at;
    ULONG nv;
    ULONG x;
    LONG n;

    Fresh();
    Ortho();
    for (i = 0; i < 4 * 4 * 4; i++)
    {
        px[4 * i] = (UBYTE) (i / 16 * 60);          /* red: the slice */
        px[4 * i + 1] = (UBYTE) i;
        px[4 * i + 2] = 0;
        px[4 * i + 3] = 255;
    }
    Core_BindTexture(&core, GL_TEXTURE_3D, 50);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Core_TexParameteri(&core, GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    Core_TexParameteri(&core, GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    Core_TexParameteri(&core, GL_TEXTURE_3D, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    Core31_TexImage3D(&core, GL_TEXTURE_3D, 0, GL_RGBA8, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    t = core.tex[50];
    CHECK(t != NULL && t->vol && t->w == 4 && t->h == 16 && t->vol_ld == 2 && t->levels == 1);
    if (t == NULL)
        return;
    CHECK_HEX(Texel(t, 0, 0, 1, 9), 0xff782500UL);      /* slice 2 (red 120), row 1, texel 37: ARGB */
    Core_Enable(&core, GL_TEXTURE_3D, 1);
    CHECK_INT(core.wide_on, 1);
    CHECK_INT(core.bound[0], 50);
    Core_Begin(&core, GL_TRIANGLES);
    Core_TexCoord4f(&core, 0.25f, 0.5f, 0.625f, 1.0f);
    Core_Vertex3f(&core, 0, 0, 0);
    Core_Vertex3f(&core, 10, 0, 0);
    Core_Vertex3f(&core, 0, 10, 0);
    Core_End(&core);
    CHECK_INT(core.vtx_dw, 7);
    CHECK_HEX(LastReg(R_SE_VTX_FMT_1), 3);
    at = LastImmd(&nv);
    if (at != 0)
        CHECK(F(V(at + 6)) == 0.625f);              /* r */
    x = LastReg(R_PP_TXFORMAT_0);
    CHECK_HEX((x >> 8) & 0xff, 0x22);               /* log2 w, log2 h: 4 x 4, not 4 x 16 */
    CHECK(!(x & R_TXFORMAT_CUBIC_MAP_ENABLE));
    x = LastReg(R_PP_TXFORMAT_X_0);
    CHECK_HEX(x & R_TEXCOORD_MASK, R_TEXCOORD_VOLUME);
    CHECK_HEX(x & R_DEPTH_LOG2_MASK, 2);
    CHECK_HEX(x & R_VOLUME_FILTER_MASK, R_VOLUME_FILTER_LINEAR);
    CHECK_HEX((x & R_CLAMP_Q_MASK) >> R_CLAMP_Q_SHIFT, R_CLAMP_LAST);
    CHECK(LastReg(R_RE_CNTL) & R_VTX_STQ0_D3D);
    CHECK_INT(Checked(), R2CE_OK);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Core_GetIntegervX(&core, GL_TEXTURE_BINDING_3D, &n);
    CHECK_INT(n, 50);
    Core_GetIntegervX(&core, GL_MAX_3D_TEXTURE_SIZE, &n);
    CHECK_INT(n, CORE31_MAX_3D);
    /* a texture matrix with a q row: the 3D texture's registers as they were
     * (no kind divides three coordinates), four out of the TCL for the 2D
     * texture on the unit beside it, and for this unit's behind it */
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 52);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_MatrixMode(&core, GL_TEXTURE);
    Core_LoadMatrixf(&core, vol_q);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_LoadMatrixf(&core, vol_q);
    Core_MatrixMode(&core, GL_MODELVIEW);
    for (i = 0; i < 2; i++)
    {
        Core_Enable(&core, GL_TEXTURE_3D, i == 0);
        Core_BindTexture(&core, GL_TEXTURE_2D, 52);
        Core_Enable(&core, GL_TEXTURE_2D, 1);
        Core_Begin(&core, GL_TRIANGLES);
        Core_Vertex3f(&core, 0, 0, 0);
        Core_Vertex3f(&core, 10, 0, 0);
        Core_Vertex3f(&core, 0, 10, 0);
        Core_End(&core);
        x = LastReg(R_PP_TXFORMAT_X_0) & R_TEXCOORD_MASK;
        CHECK_HEX(x, (i == 0) ? R_TEXCOORD_VOLUME : R200_TEXCOORD_PROJ);
        CHECK_HEX(LastReg(R_PP_TXFORMAT_X_0 + R_PP_TXUNIT_STRIDE) & R_TEXCOORD_MASK, R200_TEXCOORD_PROJ);
        CHECK_HEX(LastReg(R_SE_TCL_OUTPUT_VTX_FMT_1), (4UL << 3) | ((i == 0) ? 3 : 4));
        CHECK_HEX(LastReg(R_RE_CNTL) & (R_VTX_STQ0_D3D * 5), (i == 0) ? R_VTX_STQ0_D3D : 0);
    }
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + 1);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 0);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_Enable(&core, GL_TEXTURE_3D, 1);
    CHECK_INT(Checked(), R2CE_OK);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    /* slice 3, rows 1..2 white (sub-slice: one 2D call per slice) */
    memset(white, 255, sizeof(white));
    Core31_TexSubImage3D(&core, GL_TEXTURE_3D, 0, 0, 1, 3, 4, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, white);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_HEX(Texel(t, 0, 0, 2, 13), 0xffffffffUL);
    CHECK_HEX(Texel(t, 0, 0, 2, 15), 0xffb43e00UL);     /* row 3 of slice 3 kept: texel 62 */
    CHECK_HEX(Texel(t, 0, 0, 2, 12) & 0x00ff0000UL, 0x00b40000UL);     /* row 0 of slice 3 kept */
    /* whole slices 1..2: one call */
    Core31_TexSubImage3D(&core, GL_TEXTURE_3D, 0, 0, 0, 1, 4, 4, 2, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_HEX(Texel(t, 0, 0, 0, 4), Texel(t, 0, 0, 0, 0));      /* slice 1 = the first of px: slice 0 */
    /* the refusals */
    Core31_TexSubImage3D(&core, GL_TEXTURE_3D, 0, 0, 0, 3, 4, 4, 2, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);          /* past the last slice */
    Core31_TexImage3D(&core, GL_TEXTURE_3D, 0, GL_RGBA8, 4, 4, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);          /* depth 3 */
    Core_TexImage2D(&core, GL_TEXTURE_3D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core_BindTexture(&core, GL_TEXTURE_2D, 50);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);      /* a 3D name as 2D */
    Core_BindTexture(&core, GL_TEXTURE_3D, 0);
    Core31_TexImage3D(&core, GL_TEXTURE_3D, 0, GL_RGBA8, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);      /* name 0 */
    Core_BindTexture(&core, GL_TEXTURE_3D, 50);
    /* a cube map over it on the same unit, then off: the 3D texture again */
    CubeFaces(51, 4);
    Core_Enable(&core, GL_TEXTURE_CUBE_MAP, 1);
    CHECK_INT(core.bound[0], 51);
    Core_Enable(&core, GL_TEXTURE_CUBE_MAP, 0);
    CHECK_INT(core.bound[0], 50);
    /* 3D off: the 2D binding (0), two coordinates */
    Core_Enable(&core, GL_TEXTURE_3D, 0);
    CHECK_INT(core.bound[0], 0);
    CHECK_INT(core.wide_on, 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* Reflection maps: S, T and R generated from the eye reflection vector */
static void test_texgen_reflect(void)
{
    Fresh();
    CubeFaces(40, 2);
    Core_Enable(&core, GL_TEXTURE_CUBE_MAP, 1);
    Core_TexGeni(&core, GL_S, GL_TEXTURE_GEN_MODE, GL_REFLECTION_MAP);
    Core_TexGeni(&core, GL_T, GL_TEXTURE_GEN_MODE, GL_REFLECTION_MAP);
    Core_TexGeni(&core, GL_R, GL_TEXTURE_GEN_MODE, GL_REFLECTION_MAP);
    Core_Enable(&core, GL_TEXTURE_GEN_S, 1);
    Core_Enable(&core, GL_TEXTURE_GEN_T, 1);
    Core_Enable(&core, GL_TEXTURE_GEN_R, 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(core.vnorm, 1);
    CHECK_INT(core.vslow, 1);
    Core_Begin(&core, GL_TRIANGLES);
    Core_Normal3f(&core, 0, 0, 1);
    Core_Vertex3f(&core, 0, 0, 0);
    Core_Vertex3f(&core, 1, 0, 0);
    Core_Vertex3f(&core, 0, 1, 0);
    Core_End(&core);
    CHECK_INT(core.vtx_dw, 4 + 3 + 3);              /* a normal, s t r */
    CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_1) & 0xf, 0xb);     /* EYE_REFLECT */
    CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_2) & 0xf, 0x8);     /* Q passed, S T R made */
    CHECK(LastReg(R_SE_TCL_OUTPUT_VTX_COMP_SEL) & R_OUTPUT_TEX_0);
    CHECK_INT(Checked(), R2CE_OK);
    CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_0) & 0x101, 0x001);  /* made, no matrix */
    /* lit: the vector as the TCL makes it, no matrix either (0.22 negated
     * it through the matrix; MEASURED on the card: the lit cube upside
     * down, GLLight 2026-11-29) */
    Core_Enable(&core, GL_LIGHTING, 1);
    Core_Begin(&core, GL_TRIANGLES);
    Core_Normal3f(&core, 0, 0, 1);
    Core_Vertex3f(&core, 0, 0, 0);
    Core_Vertex3f(&core, 1, 0, 0);
    Core_Vertex3f(&core, 0, 1, 0);
    Core_End(&core);
    CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_1) & 0xf, 0xb);
    CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_0) & 0x101, 0x001);
    CHECK_INT(Checked(), R2CE_OK);
}

/* --- Formats ---------------------------------------------------------------------- */

static void test_formats(void)
{
    static const UBYTE bgra[2 * 4] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80 };
    static const UBYTE rgba[2 * 4] = { 0xf8, 0x00, 0x00, 0xff, 0x00, 0xf8, 0x00, 0x00 };
    static const UBYTE bgr3[3 * 3 + 3] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 0, 0 };
    ULONG argb[2];
    UWORD w16[2];
    struct CoreTex *t;

    Fresh();
    /* GL_BGRA bytes: B G R A */
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_BGRA, GL_UNSIGNED_BYTE, bgra);
    t = core.tex[1];
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK(t->x13);
    CHECK_HEX(Texel(t, 0, 0, 0, 0), 0x40302010UL);
    CHECK_HEX(Texel(t, 0, 0, 1, 0), 0x80706050UL);
    /* the Amiga's ARGB32: GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, native words */
    argb[0] = 0x11223344UL;
    argb[1] = 0x55667788UL;
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, argb);
    CHECK_HEX(Texel(t, 0, 0, 0, 0), 0x11223344UL);
    CHECK_HEX(Texel(t, 0, 0, 1, 0), 0x55667788UL);
    /* into 16-bit storage: ARGB4444 */
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 2, 1, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, argb);
    CHECK_HEX(Texel(t, 0, 0, 0, 0), 0x1234UL);
    /* GL_RGB5_A1: ARGB1555 */
    Core_BindTexture(&core, GL_TEXTURE_2D, 2);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB5_A1, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    t = core.tex[2];
    CHECK_HEX(t->hwfmt, R_TXFORMAT_ARGB1555 | R_TXFORMAT_ALPHA_IN_MAP);
    CHECK_HEX(Texel(t, 0, 0, 0, 0), 0xfc00UL);      /* opaque red */
    CHECK_HEX(Texel(t, 0, 0, 1, 0), 0x03e0UL);      /* transparent green */
    /* a later plain sub-image into the 1555 texture: tex13.c writes it */
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 1, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    CHECK_HEX(Texel(t, 0, 0, 1, 0), 0xfc00UL);
    /* GL_UNSIGNED_SHORT_5_6_5 (native) into RGB565: the same word */
    w16[0] = 0xf81fU;
    w16[1] = 0x07e0U;
    Core_BindTexture(&core, GL_TEXTURE_2D, 3);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 2, 1, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, w16);
    t = core.tex[3];
    CHECK_HEX(Texel(t, 0, 0, 0, 0), 0xf81fUL);
    CHECK_HEX(Texel(t, 0, 0, 1, 0), 0x07e0UL);
    /* _REV: red in the low bits */
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 2, 1, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5_REV, w16);
    CHECK_HEX(Texel(t, 0, 0, 0, 0), 0xf81fUL);      /* f81f is symmetric: r 31, b 31 */
    w16[0] = 0x001fU;                               /* _REV: r = 31 */
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 2, 1, 0, GL_RGB, GL_UNSIGNED_SHORT_5_6_5_REV, w16);
    CHECK_HEX(Texel(t, 0, 0, 0, 0), 0xf800UL);
    /* 4_4_4_4_REV for RGBA: r in the low nibble */
    w16[0] = 0x4321U;
    Core_BindTexture(&core, GL_TEXTURE_2D, 4);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4_REV, w16);
    CHECK_HEX(Texel(core.tex[4], 0, 0, 0, 0), 0x4123UL);    /* A R G B */
    /* GL_BGR bytes, GL_UNPACK_ALIGNMENT 1, a 3 x 1 image */
    Core_PixelStore(&core, GL_UNPACK_ALIGNMENT, 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 5);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB8, 3, 1, 0, GL_BGR, GL_UNSIGNED_BYTE, bgr3);
    CHECK_HEX(Texel(core.tex[5], 0, 0, 2, 0), 0xff090807UL);
    Core_PixelStore(&core, GL_UNPACK_ALIGNMENT, 4);
    /* a sub-image in GL_BGRA into texture.c's own RGBA texture */
    Core_BindTexture(&core, GL_TEXTURE_2D, 6);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    CHECK(!core.tex[6]->x13);
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_BGRA, GL_UNSIGNED_BYTE, bgra);
    CHECK_HEX(Texel(core.tex[6], 0, 0, 0, 0), 0x40302010UL);
    CHECK(!core.tex[6]->x13);
    /* refused: a type with too few components, a float BGRA */
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_SHORT_5_6_5, w16);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_BGRA, GL_FLOAT, w16);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
}

/* --- Sampling ------------------------------------------------------------------------ */

static void test_sampling_regs(void)
{
    UBYTE px[8 * 8 * 4];
    ULONG f;
    ULONG fx;
    ULONG b;
    float bias;
    LONG lvl;

    Fresh();
    memset(px, 0x80, sizeof(px));
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    for (lvl = 0; lvl < 4; lvl++)
        Core_TexImage2D(&core, GL_TEXTURE_2D, lvl, GL_RGBA, 8 >> lvl, 8 >> lvl, 0, GL_RGBA,
                        GL_UNSIGNED_BYTE, px);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_MIRRORED_REPEAT);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_BORDER);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 8);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 1);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 2);
    bias = 1.5f;
    Core_TexEnvfv(&core, GL_TEXTURE_FILTER_CONTROL_EXT, GL_TEXTURE_LOD_BIAS_EXT, &bias);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(core.tex_x, 1);
    Quad(0, 0, 10, 1);
    f = LastReg(R_PP_TXFILTER_0);
    fx = LastReg(R_PP_TXFORMAT_X_0);
    CHECK_HEX((f >> R_CLAMP_S_SHIFT) & 7, R_CLAMP_MIRROR);
    CHECK_HEX((f >> R_CLAMP_T_SHIFT) & 7, R_CLAMP_GL);     /* border clamp: CLAMP_GL, D3D border mode */
    CHECK_HEX(f & R_BORDER_MODE_D3D, R_BORDER_MODE_D3D);
    CHECK_HEX((f & R_MAX_ANISO_MASK) >> R_MAX_ANISO_SHIFT, 3);
    CHECK_HEX(f & R_MIN_FILTER_MASK, R_MIN_FILTER_ANISO_NEAREST_MIP_LINEAR);
    CHECK_HEX((f & R_MAX_MIP_LEVEL_MASK) >> R_MAX_MIP_LEVEL_SHIFT, 2);
    CHECK_HEX((fx & R_MIN_MIP_LEVEL_MASK) >> R_MIN_MIP_LEVEL_SHIFT, 1);
    b = (ULONG) ((LONG) (1.5f * (float) R_LOD_BIAS_FIXED_ONE) + (LONG) R_LOD_BIAS_CORRECTION) & R_LOD_BIAS_MASK;
    CHECK_HEX(fx & R_LOD_BIAS_MASK, b);
    CHECK_HEX(LastReg(R_PP_BORDER_COLOR_0), 0);     /* GL's (0, 0, 0, 0) */
    CHECK_INT(Checked(), R2CE_OK);
    /* a plain value through texture.c's fast way drops the mirror again */
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    Quad(0, 0, 10, 1);
    CHECK_HEX((LastReg(R_PP_TXFILTER_0) >> R_CLAMP_S_SHIFT) & 7, R_CLAMP_WRAP);
    /* errors */
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 0);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, -1);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_LINEAR);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
}

/* 2026-11-25: anisotropy alone stays in the fast route (no tex_x: GLQuake
 * paid 3.3 % for ValidateOnce_W at 2x and 8x alike) -- the min field's
 * anisotropic bit and the ratio ORed into the plain filter; 1 turns both
 * off again */
static void test_aniso_fast(void)
{
    static UBYTE px[8 * 8 * 4];
    ULONG f;
    LONG lvl;

    Fresh();
    memset(px, 0x80, sizeof(px));
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    for (lvl = 0; lvl < 4; lvl++)
        Core_TexImage2D(&core, GL_TEXTURE_2D, lvl, GL_RGBA, 8 >> lvl, 8 >> lvl, 0, GL_RGBA,
                        GL_UNSIGNED_BYTE, px);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 8);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(core.tex_x, 0);                       /* the narrow route */
    CHECK_INT(core.tex[1]->xparm, 0);
    Quad(0, 0, 10, 1);
    f = LastReg(R_PP_TXFILTER_0);
    CHECK_HEX((f & R_MAX_ANISO_MASK) >> R_MAX_ANISO_SHIFT, 3);
    CHECK_HEX(f & R_MIN_FILTER_MASK, R_MIN_FILTER_LINEAR_MIP_NEAREST | R_MIN_FILTER_ANISO_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 16);
    Quad(0, 0, 10, 1);
    CHECK_HEX((LastReg(R_PP_TXFILTER_0) & R_MAX_ANISO_MASK) >> R_MAX_ANISO_SHIFT, 4);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 1);
    Quad(0, 0, 10, 1);
    f = LastReg(R_PP_TXFILTER_0);
    CHECK_HEX(f & R_MAX_ANISO_MASK, 0);
    CHECK_HEX(f & R_MIN_FILTER_MASK, R_MIN_FILTER_LINEAR_MIP_NEAREST);
    CHECK_INT(core.tex_x, 0);
    CHECK_INT(Checked(), R2CE_OK);
}

/* --- Separate specular, rescale, queries ---------------------------------------------- */

/* 2026-11-21: every minification filter's R200 mode, plain (no
 * anisotropy): trilinear (GL_LINEAR_MIPMAP_LINEAR) is LINEAR_MIP_LINEAR,
 * a mip filter reaches the top of the uploaded chain, a filter without
 * mipmaps and a texture of one level stay at level 0. (With anisotropy,
 * test_sampling_regs: trilinear becomes ANISO_NEAREST_MIP_LINEAR.) */
static void test_min_filters(void)
{
    static const ULONG gl[6] = { GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_NEAREST,
                                 GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR_MIPMAP_NEAREST,
                                 GL_LINEAR_MIPMAP_LINEAR };
    static const ULONG hw[6] = { 0, R_MIN_FILTER_LINEAR, R_MIN_FILTER_NEAREST_MIP_NEAREST,
                                 R_MIN_FILTER_NEAREST_MIP_LINEAR, R_MIN_FILTER_LINEAR_MIP_NEAREST,
                                 R_MIN_FILTER_LINEAR_MIP_LINEAR };
    static const ULONG top[6] = { 0, 0, 3, 3, 3, 3 };
    UBYTE px[8 * 8 * 4];
    ULONG i;
    ULONG lvl;
    ULONG f;

    /* the field's bits as the card does them (GLFilt on the A4000D,
     * 2026-11-21): 1 linear within a level, 2 mipmapped, 4 linear between
     * levels, 8 anisotropic -- the values pinned, not only the names */
    CHECK_HEX(R_MIN_FILTER_LINEAR, 1UL << 1);
    CHECK_HEX(R_MIN_FILTER_NEAREST_MIP_NEAREST, 2UL << 1);
    CHECK_HEX(R_MIN_FILTER_LINEAR_MIP_NEAREST, 3UL << 1);
    CHECK_HEX(R_MIN_FILTER_NEAREST_MIP_LINEAR, 6UL << 1);
    CHECK_HEX(R_MIN_FILTER_LINEAR_MIP_LINEAR, 7UL << 1);
    CHECK_HEX(R_MIN_FILTER_ANISO_NEAREST_MIP_NEAREST, 10UL << 1);
    CHECK_HEX(R_MIN_FILTER_ANISO_NEAREST_MIP_LINEAR, 14UL << 1);
    memset(px, 0x80, sizeof(px));
    for (i = 0; i < 6; i++)
    {
        Fresh();
        Core_BindTexture(&core, GL_TEXTURE_2D, 1);
        for (lvl = 0; lvl < 4; lvl++)
            Core_TexImage2D(&core, GL_TEXTURE_2D, lvl, GL_RGBA, 8 >> lvl, 8 >> lvl, 0, GL_RGBA,
                            GL_UNSIGNED_BYTE, px);
        Core_Enable(&core, GL_TEXTURE_2D, 1);
        Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (LONG) gl[i]);
        Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        Quad(0, 0, 10, 1);
        f = LastReg(R_PP_TXFILTER_0);
        CHECK_HEX(f & R_MIN_FILTER_MASK, hw[i]);
        CHECK_HEX(f & R_MAX_ANISO_MASK, 0);
        CHECK_HEX(f & R_MAG_FILTER_LINEAR, R_MAG_FILTER_LINEAR);
        CHECK_INT((f & R_MAX_MIP_LEVEL_MASK) >> R_MAX_MIP_LEVEL_SHIFT, top[i]);
    }
    /* trilinear on a texture of one level: the mode stays, level 0 only */
    Fresh();
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    Quad(0, 0, 10, 1);
    f = LastReg(R_PP_TXFILTER_0);
    CHECK_HEX(f & R_MIN_FILTER_MASK, R_MIN_FILTER_LINEAR_MIP_LINEAR);
    CHECK_INT((f & R_MAX_MIP_LEVEL_MASK) >> R_MAX_MIP_LEVEL_SHIFT, 0);
}

/* 2026-11-21: GLCompat's trilinear block replayed (glsmoke/glcompat.c
 * FilterCases): a texture of seven RGB levels made first, the filters set
 * after it, GL_REPLACE -- which minification mode reaches the register for
 * each draw. On the card the first draw (LINEAR_MIPMAP_NEAREST) came out
 * blended between levels like a MIP_LINEAR mode. */
static void test_filter_after_upload(void)
{
    static UBYTE lv[64 * 64 * 3];
    ULONG l, sz, f;

    Fresh();
    memset(lv, 0x40, sizeof(lv));
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    for (l = 0, sz = 64; sz >= 1; l++, sz >>= 1)
        Core_TexImage2D(&core, GL_TEXTURE_2D, (LONG) l, GL_RGB, (LONG) sz, (LONG) sz, 0, GL_RGB,
                        GL_UNSIGNED_BYTE, lv);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);
    Quad(0, 0, 10, 1);
    f = LastReg(R_PP_TXFILTER_0);
    printf("  replay: after LINEAR_MIPMAP_NEAREST: TXFILTER 0x%08lx (min 0x%lx, top %lu)\n",
           (unsigned long) f, (unsigned long) (f & R_MIN_FILTER_MASK),
           (unsigned long) ((f & R_MAX_MIP_LEVEL_MASK) >> R_MAX_MIP_LEVEL_SHIFT));
    CHECK_HEX(f & R_MIN_FILTER_MASK, R_MIN_FILTER_LINEAR_MIP_NEAREST);
    CHECK_INT((f & R_MAX_MIP_LEVEL_MASK) >> R_MAX_MIP_LEVEL_SHIFT, 6);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    Quad(0, 0, 10, 1);
    f = LastReg(R_PP_TXFILTER_0);
    CHECK_HEX(f & R_MIN_FILTER_MASK, R_MIN_FILTER_LINEAR_MIP_LINEAR);
}

static void test_light_and_queries(void)
{
    float v[4];
    float one;

    Fresh();
    one = (float) GL_SEPARATE_SPECULAR_COLOR;
    Core_LightModelfv(&core, GL_LIGHT_MODEL_COLOR_CONTROL, &one, 1);
    Core_Enable(&core, GL_LIGHTING, 1);
    Core_Enable(&core, GL_RESCALE_NORMAL, 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Core_Begin(&core, GL_TRIANGLES);
    Core_Vertex3f(&core, 0, 0, 0);
    Core_Vertex3f(&core, 1, 0, 0);
    Core_Vertex3f(&core, 0, 1, 0);
    Core_End(&core);
    CHECK(!(LastReg(R_SE_TCL_LIGHT_MODEL_CTL_0) & (1UL << 6)));    /* not combined */
    CHECK(LastReg(R_SE_TCL_LIGHT_MODEL_CTL_0) & (1UL << 3));       /* normalized */
    CHECK(LastReg(R_SE_TCL_OUTPUT_VTX_COMP_SEL) & R_OUTPUT_COLOR_1);
    CHECK(LastReg(R_PP_CNTL) & 0x00200000UL);                      /* SPECULAR_ENABLE */
    CHECK_INT(Checked(), R2CE_OK);
    Core_GetFloatvX(&core, GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, v);
    CHECK(v[0] == 16.0f);
    Core_GetFloatvX(&core, GL_LIGHT_MODEL_COLOR_CONTROL, v);
    CHECK(v[0] == (float) GL_SEPARATE_SPECULAR_COLOR);
    CHECK_INT(Core_IsEnabled(&core, GL_RESCALE_NORMAL), 1);
    one = 7.0f;
    Core_LightModelfv(&core, GL_LIGHT_MODEL_COLOR_CONTROL, &one, 1);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
}

/* --- Pictures ------------------------------------------------------------------------ */

/* Six units, each multiplying by a colour of its own */
static void pic_six_units(void)
{
    Fresh();
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    Solid(0, 1, 255, 255, 255, 255);
    Solid(1, 2, 128, 255, 255, 255);
    Solid(2, 3, 255, 128, 255, 255);
    Solid(3, 4, 255, 255, 128, 255);
    Solid(4, 5, 255, 255, 255, 255);
    Solid(5, 6, 255, 255, 255, 255);
    Quad(10, 10, 40, 0x3f);
    /* unit 5 REPLACE with red: only it shows */
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + 5);
    Solid(5, 7, 255, 0, 0, 255);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    Quad(60, 10, 40, 0x3f);
    /* unit 4 off: a hole in the middle (stages compacted) */
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Solid(5, 8, 255, 255, 255, 255);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + 1);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Quad(110, 10, 40, 0x3d);
    Render("units6");
    CHECK_PX(30, 30, 128, 128, 128);
    CHECK_PX(80, 30, 255, 0, 0);
    CHECK_PX(130, 30, 255, 128, 128);
    CHECK_INT(Checked(), R2CE_OK);
}

/* The combine modes on one unit: texture (0.75, 0.25, 0.5), colour 0.5 */
static void CombQuad(float x, ULONG mode, ULONG s0, ULONG s1, ULONG s2)
{
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_COMBINE_RGB, mode);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_SOURCE0_RGB, s0);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_SOURCE1_RGB, s1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_SOURCE2_RGB, s2);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_OPERAND2_RGB, GL_SRC_COLOR);    /* GL's default: SRC_ALPHA */
    Quad(x, 10, 30, 1);
}

static void pic_combine(void)
{
    static const float cc[4] = { 0.25f, 0.25f, 0.25f, 1.0f };

    Fresh();
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    Solid(0, 1, 191, 64, 128, 255);
    Core_TexEnvfv(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, cc);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    Core_Color4ub(&core, 128, 128, 128, 255);
    CombQuad(0, GL_ADD, GL_TEXTURE, GL_PREVIOUS, GL_CONSTANT);
    CombQuad(40, GL_ADD_SIGNED, GL_TEXTURE, GL_PREVIOUS, GL_CONSTANT);
    CombQuad(80, GL_SUBTRACT, GL_TEXTURE, GL_PREVIOUS, GL_CONSTANT);
    CombQuad(120, GL_INTERPOLATE, GL_TEXTURE, GL_PREVIOUS, GL_CONSTANT);
    CombQuad(160, GL_MODULATE_ADD_ATI, GL_TEXTURE, GL_PREVIOUS, GL_CONSTANT);  /* t c + p */
    CombQuad(200, GL_MODULATE_SUBTRACT_ATI, GL_TEXTURE, GL_CONSTANT, GL_PREVIOUS);   /* t p - c */
    /* DOT3: texture and colour (1, 0.5, 0.5): 4 (0.25 * 0.5) = 0.5 */
    Core_Color4ub(&core, 255, 128, 128, 255);
    CombQuad(240, GL_DOT3_RGB, GL_TEXTURE, GL_PREVIOUS, GL_CONSTANT);
    /* RGB_SCALE 2 on MODULATE: 2 t p */
    Core_Color4ub(&core, 128, 128, 128, 255);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_RGB_SCALE, 2);
    CombQuad(280, GL_MODULATE, GL_TEXTURE, GL_PREVIOUS, GL_CONSTANT);
    Render("combine");
    CHECK_PX(15, 25, 255, 192, 255);
    CHECK_PX(55, 25, 191, 64, 128);
    CHECK_PX(95, 25, 63, 0, 0);
    CHECK_PX(135, 25, 144, 112, 128);
    CHECK_PX(175, 25, 176, 144, 160);
    CHECK_PX(215, 25, 32, 0, 0);
    CHECK_PX(255, 25, 128, 128, 128);
    CHECK_PX(295, 25, 191, 64, 128);
    CHECK_INT(Checked(), R2CE_OK);
}

/* The crossbar: unit 1 adds unit 0's raw texel (red) to its own (blue),
 * while unit 0's own stage made a darker red of it */
static void pic_crossbar(void)
{
    Fresh();
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    Core_Color4ub(&core, 128, 128, 128, 255);
    Solid(0, 1, 255, 0, 0, 255);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Solid(1, 2, 0, 0, 255, 255);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_ADD);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_TEXTURE0_ARB);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_SOURCE1_RGB, GL_TEXTURE1_ARB);
    Quad(10, 10, 40, 3);
    /* and PREVIOUS: the dark red unit 0 made, plus blue */
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_PREVIOUS);
    Quad(60, 10, 40, 3);
    Render("crossbar");
    CHECK_PX(30, 30, 255, 0, 255);
    CHECK_PX(80, 30, 128, 0, 255);
}

/* A cube map's six faces, looked up along each axis */
static void pic_cube(void)
{
    static const float dir[6][3] = { { 1, 0.2f, 0.1f }, { -1, 0.1f, 0.2f }, { 0.2f, 1, 0.1f },
                                     { 0.1f, -1, 0.2f }, { 0.2f, 0.1f, 1 }, { 0.1f, 0.2f, -1 } };
    static const LONG want[6][3] = { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 },
                                     { 255, 255, 0 }, { 0, 255, 255 }, { 255, 0, 255 } };
    ULONG f;
    ULONG k;

    Fresh();
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    CubeFaces(1, 4);
    Core_Enable(&core, GL_TEXTURE_CUBE_MAP, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    for (f = 0; f < 6; f++)
    {
        Core_Begin(&core, GL_QUADS);
        for (k = 0; k < 4; k++)
        {
            Core_TexCoord4f(&core, dir[f][0], dir[f][1], dir[f][2], 1.0f);
            Core_Vertex3f(&core, 10.0f + 50.0f * (float) f + ((k == 1 || k == 2) ? 40.0f : 0.0f),
                          10.0f + ((k >= 2) ? 40.0f : 0.0f), 0.0f);
        }
        Core_End(&core);
    }
    Render("cube");
    for (f = 0; f < 6; f++)
        CHECK_PX(30 + 50 * (LONG) f, 30, want[f][0], want[f][1], want[f][2]);
    CHECK_INT(Checked(), R2CE_OK);
}

/* Mirrored repeat and border clamp on a black | white texture */
static void pic_wrap(void)
{
    static const UBYTE bw[2 * 4] = { 0, 0, 0, 255, 255, 255, 255, 255 };

    Fresh();
    Core_ClearColor(&core, 0.0f, 0.0f, 1.0f, 1.0f);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, bw);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_MIRRORED_REPEAT);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    /* s 0..2 over 80 pixels: black, white, white, black */
    Core_Begin(&core, GL_QUADS);
    Core_TexCoord2f(&core, 0, 0); Core_Vertex3f(&core, 0, 0, 0);
    Core_TexCoord2f(&core, 2, 0); Core_Vertex3f(&core, 80, 0, 0);
    Core_TexCoord2f(&core, 2, 1); Core_Vertex3f(&core, 80, 20, 0);
    Core_TexCoord2f(&core, 0, 1); Core_Vertex3f(&core, 0, 20, 0);
    Core_End(&core);
    /* border clamp: s -1..2 over 120 pixels, outside [0, 1] the border (black, alpha 0) */
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    Core_Begin(&core, GL_QUADS);
    Core_TexCoord2f(&core, -1, 0); Core_Vertex3f(&core, 0, 40, 0);
    Core_TexCoord2f(&core, 2, 0); Core_Vertex3f(&core, 120, 40, 0);
    Core_TexCoord2f(&core, 2, 1); Core_Vertex3f(&core, 120, 60, 0);
    Core_TexCoord2f(&core, -1, 1); Core_Vertex3f(&core, 0, 60, 0);
    Core_End(&core);
    Render("wrap");
    CHECK_PX(10, 10, 0, 0, 0);
    CHECK_PX(30, 10, 255, 255, 255);
    CHECK_PX(50, 10, 255, 255, 255);
    CHECK_PX(70, 10, 0, 0, 0);
    CHECK_PX(20, 50, 0, 0, 0);          /* border */
    CHECK_PX(70, 50, 255, 255, 255);    /* the white texel */
    CHECK_PX(100, 50, 0, 0, 0);         /* border */
    CHECK_INT(Checked(), R2CE_OK);
}

/* ARGB32 and ARGB1555 sampled; 1555's one-bit alpha through the alpha test */
static void pic_formats(void)
{
    static const UBYTE a1[2 * 4] = { 0, 255, 0, 255, 255, 0, 0, 0 };
    ULONG argb[2];

    Fresh();
    Core_ClearColor(&core, 0.0f, 0.0f, 1.0f, 1.0f);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    argb[0] = 0xffff0000UL;             /* red, then green */
    argb[1] = 0xff00ff00UL;
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, argb);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    Quad(0, 0, 40, 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 2);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB5_A1, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, a1);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_ALPHA_TEST, 1);
    Core_AlphaFunc(&core, GL_GREATER, 0.5f);
    Quad(60, 0, 40, 1);
    Render("formats");
    CHECK_PX(10, 20, 255, 0, 0);
    CHECK_PX(30, 20, 0, 255, 0);
    CHECK_PX(70, 20, 0, 255, 0);        /* opaque green */
    CHECK_PX(90, 20, 0, 0, 255);        /* alpha 0: not drawn, the clear colour */
    CHECK_INT(Checked(), R2CE_OK);
}

/* --- ARGB1555 uploads without the per-texel way (2026-11-25) ------------------------- */

/* every texel of textures a and b (w x h, level 0) alike */
static int SameTexels(const struct CoreTex *a, const struct CoreTex *b, ULONG w, ULONG h)
{
    ULONG x, y;

    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++)
            if (Texel(a, 0, 0, x, y) != Texel(b, 0, 0, x, y))
                return 0;
    return 1;
}

static void test_argb1555_paths(void)
{
    static UBYTE zero[16 * 4 * 4];
    static UBYTE rgba[7 * 3 * 4];       /* 7 x 3, rows of 28 bytes */
    static UBYTE odd[1 + 7 * 3 * 4];    /* the same, one byte off its alignment */
    static ULONG packed[7 * 3];         /* GL_UNSIGNED_INT_8_8_8_8: R in the top byte */
    static UWORD words[8 * 3];          /* 1_5_5_5_REV, rows of 8 (alignment 4) */
    static UWORD swapped[8 * 3];
    ULONG i, x, y, r, g, b, a, seed, v;
    struct CoreTex *ta, *tb, *tc, *td, *te;

    seed = 12345;
    for (i = 0; i < sizeof(rgba); i++)
    {
        seed = seed * 1103515245UL + 12345UL;
        rgba[i] = (UBYTE) (seed >> 16);
    }
    rgba[3] = 127;                      /* both sides of the alpha cut */
    rgba[7] = 128;
    for (i = 0; i < sizeof(rgba); i++)
        odd[1 + i] = rgba[i];
    for (y = 0; y < 3; y++)
        for (x = 0; x < 7; x++)
        {
            i = (y * 7 + x) * 4;
            r = rgba[i]; g = rgba[i + 1]; b = rgba[i + 2]; a = rgba[i + 3];
            packed[y * 7 + x] = (r << 24) | (g << 16) | (b << 8) | a;
            v = ((a >= 128) ? 0x8000UL : 0) | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3);
            words[y * 8 + x] = (UWORD) v;
            swapped[y * 8 + x] = (UWORD) (((v & 0xff) << 8) | (v >> 8));
        }

    Fresh();
    for (i = 1; i <= 5; i++)
    {
        Core_BindTexture(&core, GL_TEXTURE_2D, i);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB5_A1, 16, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, zero);
    }
    ta = core.tex[1]; tb = core.tex[2]; tc = core.tex[3]; td = core.tex[4]; te = core.tex[5];
    CHECK_HEX(ta->hwfmt, R_TXFORMAT_ARGB1555 | R_TXFORMAT_ALPHA_IN_MAP);
    /* 1: RGBA bytes, the direct way, at x 1 (a partial first dword), 7 wide
     * (a partial last one) */
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 1, 1, 7, 3, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    /* 2: the same colours through the generic way (a packed 32-bit type) */
    Core_BindTexture(&core, GL_TEXTURE_2D, 2);
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 1, 1, 7, 3, GL_RGBA, GL_UNSIGNED_INT_8_8_8_8, packed);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK(SameTexels(ta, tb, 16, 4));
    CHECK_HEX(Texel(ta, 0, 0, 1, 1), words[0]);
    CHECK_HEX(Texel(ta, 0, 0, 2, 1), words[1] | 0x8000UL);      /* alpha 128: set */
    CHECK_HEX(Texel(ta, 0, 0, 0, 1), 0);                        /* beside it: kept */
    CHECK_HEX(Texel(ta, 0, 0, 8, 1), 0);
    /* 3: native 1555 words, copied as they are */
    Core_BindTexture(&core, GL_TEXTURE_2D, 3);
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 1, 1, 7, 3, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, words);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK(SameTexels(ta, tc, 16, 4));
    /* 4: the RGBA bytes off their alignment (GL_UNPACK_ALIGNMENT 1) */
    Core_PixelStore(&core, GL_UNPACK_ALIGNMENT, 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 4);
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 1, 1, 7, 3, GL_RGBA, GL_UNSIGNED_BYTE, odd + 1);
    Core_PixelStore(&core, GL_UNPACK_ALIGNMENT, 4);
    CHECK(SameTexels(ta, td, 16, 4));
    /* 5: byte-swapped words with GL_UNPACK_SWAP_BYTES: the generic way */
    Core_PixelStore(&core, GL_UNPACK_SWAP_BYTES, 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 5);
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 1, 1, 7, 3, GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, swapped);
    Core_PixelStore(&core, GL_UNPACK_SWAP_BYTES, 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK(SameTexels(ta, te, 16, 4));
    /* an even start, an even width: whole dwords only */
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 2, 0, 6, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    Core_BindTexture(&core, GL_TEXTURE_2D, 2);
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 2, 0, 6, 1, GL_RGBA, GL_UNSIGNED_INT_8_8_8_8, packed);
    CHECK(SameTexels(ta, tb, 16, 4));
}

/* --- a lost texture heap (texlost.c, 2026-12-24) ---------------------------- */

enum { HEAP_OK, HEAP_GONE, HEAP_REPLACED, HEAP_TAKEN };
static int heap_is;                 /* what the next upload finds (Card_VramBegin) */
static ULONG lost_n, back_n;

static ULONG *LostBegin(APTR env)
{
    (void) env;
    if (heap_is == HEAP_GONE)
    {
        lost_n += Core_TexGone(&core);
        Core_Error(&core, GL_OUT_OF_MEMORY);
        return NULL;
    }
    if (heap_is == HEAP_REPLACED || heap_is == HEAP_TAKEN)
    {
        lost_n += Core_TexLose(&core);
        Core_Error(&core, GL_OUT_OF_MEMORY);
        if (heap_is == HEAP_TAKEN)
            return NULL;            /* the new one gone before it could be locked */
        heap_is = HEAP_OK;
    }
    return vram + TEX_GPU / 4;
}
static void LostEnd(APTR env) { (void) env; }

static ULONG texels[64 * 64];

/* as the hooks of lib/rgl31.c go around the core's calls */
static void Img(ULONG target, LONG level, LONG w, const void *pixels)
{
    struct CoreTexLoad s;

    Core_TexLoadBegin(&core, &s);
    Core_TexImage2D(&core, target, level, GL_RGBA, w, w, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    back_n += Core_TexLoadEnd(&core, &s, target, 1UL << level, 0);
}
static void Sub(ULONG target, LONG level, LONG x, LONG y, LONG w, LONG h)
{
    struct CoreTexLoad s;

    Core_TexLoadBegin(&core, &s);
    Core_TexSubImage2D(&core, target, level, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    back_n += Core_TexLoadEnd(&core, &s, target,
                              Core_TexWhole(&core, target, level, x, y, 0, w, h, 1) ? 1UL << level : 0UL, 0);
}
/* glAreTexturesResident's array is the program's, of longwords (MiniGL's
 * GLboolean): the answers for n names, each one whole, nothing beside them */
#define UNTOUCHED 0x55aa55aaUL
static ULONG ResN(LONG n, const ULONG *names, const char *want)
{
    ULONG r[12];
    ULONG all;
    LONG i;

    for (i = 0; i < 12; i++)
        r[i] = UNTOUCHED;
    all = Core_TexResident(&core, n, names, r + 2);
    CHECK_INT(all, strchr(want, '0') == NULL);
    for (i = 0; i < 12; i++)        /* GL 1.1: left alone when all are */
        CHECK_HEX(r[i], (all || i < 2 || i >= 2 + n) ? UNTOUCHED : (ULONG) (want[i - 2] - '0'));
    return all;
}
static ULONG Res(ULONG name)
{
    ULONG r[3];
    ULONG all;

    r[0] = r[1] = r[2] = UNTOUCHED;
    all = Core_TexResident(&core, 1, &name, r + 1);
    CHECK_HEX(r[0], UNTOUCHED);
    CHECK_HEX(r[1], all ? UNTOUCHED : 0UL);
    CHECK_HEX(r[2], UNTOUCHED);
    return all;
}
static void Bind(ULONG name) { Core_BindTexture(&core, GL_TEXTURE_2D, name); }

static void test_lost(void)
{
    ULONG n[8];
    ULONG two[2];
    struct CoreTexLoad s;
    ULONG i;

    Fresh();
    Core_SetVram(&core, LostBegin, LostEnd, NULL);
    heap_is = HEAP_OK;
    lost_n = back_n = 0;
    Core_GenTextures(&core, 8, n);
    Bind(n[0]); Img(GL_TEXTURE_2D, 0, 16, texels);                      /* one level */
    Bind(n[1]); for (i = 0; i < 5; i++) Img(GL_TEXTURE_2D, i, 16 >> i, texels);
    Bind(n[2]); Img(GL_TEXTURE_2D, 0, 16, texels);
    Core_BindTexture(&core, GL_TEXTURE_CUBE_MAP, n[3]);
    for (i = 0; i < 6; i++) Img(GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, 0, 16, texels);
    Core_BindTexture(&core, GL_TEXTURE_3D, n[4]);
    Core31_TexImage3D(&core, GL_TEXTURE_3D, 0, GL_RGBA, 8, 8, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    /* nothing lost: every one resident, no mark, nothing counted */
    for (i = 0; i < 6; i++) CHECK_INT(Res(n[i]), 1);
    CHECK_INT(back_n, 0);

    /* gone: every texture with texels; n[5] and n[6] have none */
    lost_n += Core_TexLose(&core);
    CHECK_INT(lost_n, 5);
    for (i = 0; i < 5; i++) CHECK_INT(Res(n[i]), 0);
    CHECK_INT(Res(n[5]), 1);
    ResN(0, n, "");
    ResN(1, n, "0");
    ResN(1, n + 5, "1");
    ResN(2, n, "00");
    ResN(2, n + 4, "01");
    two[0] = n[5]; two[1] = n[0];
    ResN(2, two, "10");
    ResN(2, n + 5, "11");
    ResN(6, n, "000001");
    ResN(8, n, "00000111");
    CHECK_INT(Core_TexResident(&core, 6, n, NULL), 0);

    /* a new one, and an image again: resident. An older error that waits for
     * glGetError neither stops that nor goes away */
    Bind(n[5]); Img(GL_TEXTURE_2D, 0, 16, texels);
    CHECK_INT(Res(n[5]), 1); CHECK_INT(back_n, 0);
    Core_Error(&core, GL_INVALID_ENUM);
    Bind(n[0]); Img(GL_TEXTURE_2D, 0, 16, texels);
    CHECK_INT(Res(n[0]), 1); CHECK_INT(back_n, 1);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    CHECK_INT(Res(n[1]), 0);

    /* a refused image changes nothing */
    Bind(n[2]); Img(GL_TEXTURE_2D, 0, 4096, texels);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE); CHECK_INT(Res(n[2]), 0);
    /* a part of the level does not count, two halves do not, the whole does */
    Sub(GL_TEXTURE_2D, 0, 0, 0, 16, 8); CHECK_INT(Res(n[2]), 0);
    Sub(GL_TEXTURE_2D, 0, 0, 8, 16, 8); CHECK_INT(Res(n[2]), 0);
    Sub(GL_TEXTURE_2D, 0, 0, 0, 16, 16); CHECK_INT(Res(n[2]), 1);
    CHECK_INT(back_n, 2);

    /* level by level: after the last one */
    Bind(n[1]);
    for (i = 0; i < 5; i++)
    {
        CHECK_INT(Res(n[1]), 0);
        Img(GL_TEXTURE_2D, i, 16 >> i, texels);
    }
    CHECK_INT(Res(n[1]), 1); CHECK_INT(back_n, 3);

    /* a cube map: after the sixth face, whatever the order */
    for (i = 0; i < 6; i++)
    {
        CHECK_INT(Res(n[3]), 0);
        Img(GL_TEXTURE_CUBE_MAP_POSITIVE_X + 5 - i, 0, 16, texels);
    }
    CHECK_INT(Res(n[3]), 1);

    /* 3D: some slices, all of them */
    CHECK_INT(Core_TexWhole(&core, GL_TEXTURE_3D, 0, 0, 0, 0, 8, 8, 3), 0);
    CHECK_INT(Core_TexWhole(&core, GL_TEXTURE_3D, 0, 0, 0, 0, 8, 8, 4), 1);
    Core_TexLoadBegin(&core, &s);
    Core31_TexImage3D(&core, GL_TEXTURE_3D, 0, GL_RGBA, 8, 8, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    back_n += Core_TexLoadEnd(&core, &s, GL_TEXTURE_3D, 1, 0);
    CHECK_INT(Res(n[4]), 1); CHECK_INT(back_n, 5);
    ResN(8, n, "11111111");

    /* level 0 of another size: the old levels are not missed. No pixels: an
     * atlas about to be filled in parts */
    (void) Core_TexLose(&core);
    Bind(n[1]); Img(GL_TEXTURE_2D, 0, 8, NULL);
    CHECK_INT(Res(n[1]), 1);

    /* gluBuild2DMipmaps, glGenerateMipmapEXT */
    Bind(n[0]);
    Core_TexLoadBegin(&core, &s);
    CHECK_INT(Core_Build2DMipmaps(&core, GL_TEXTURE_2D, GL_RGBA, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, texels), 0);
    (void) Core_TexLoadEnd(&core, &s, GL_TEXTURE_2D, 0xffffffffUL, 1);
    CHECK_INT(Res(n[0]), 1);
    (void) Core_TexLose(&core);
    Core_TexLoadBegin(&core, &s); (void) Core_TexMipsEnd(&core, &s);
    CHECK_INT(Res(n[0]), 0);                    /* made from a lost level */
    Img(GL_TEXTURE_2D, 0, 16, texels);
    CHECK_INT(Res(n[0]), 0);
    Core_TexLoadBegin(&core, &s); (void) Core_TexMipsEnd(&core, &s);
    CHECK_INT(Res(n[0]), 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* the upload itself finds the loss, another heap at once: this one is
     * good, the others are not */
    for (i = 0; i < 6; i++) { Bind(n[i == 3 || i == 4 ? 0 : i]); Img(GL_TEXTURE_2D, 0, 32, texels); }
    heap_is = HEAP_REPLACED;
    Bind(n[2]); Img(GL_TEXTURE_2D, 0, 32, texels);
    CHECK_INT(Core_GetError(&core), GL_OUT_OF_MEMORY);
    CHECK_INT(Res(n[2]), 1); CHECK_INT(Res(n[0]), 0); CHECK_INT(Res(n[1]), 0); CHECK_INT(Res(n[5]), 0);
    /* ... on the way of gluBuild2DMipmaps: a part may be in the old one */
    heap_is = HEAP_REPLACED;
    Bind(n[0]);
    Core_TexLoadBegin(&core, &s);
    (void) Core_Build2DMipmaps(&core, GL_TEXTURE_2D, GL_RGBA, 32, 32, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    CHECK_INT(Core_TexLoadEnd(&core, &s, GL_TEXTURE_2D, 0xffffffffUL, 1), 0);
    CHECK_INT(Res(n[0]), 0);
    (void) Core_GetError(&core);

    /* no other heap: GL_OUT_OF_MEMORY, not resident, new ones neither; then
     * there is one, and all of that is lost; loaded again it is good */
    heap_is = HEAP_GONE;
    Bind(n[2]); Img(GL_TEXTURE_2D, 0, 32, texels);
    CHECK_INT(Core_GetError(&core), GL_OUT_OF_MEMORY); CHECK_INT(Res(n[2]), 0);
    Bind(n[6]); Img(GL_TEXTURE_2D, 0, 32, texels);
    CHECK_INT(Core_GetError(&core), GL_OUT_OF_MEMORY); CHECK_INT(Res(n[6]), 0);
    CHECK_INT(Res(n[7]), 1);                    /* never had any */
    heap_is = HEAP_REPLACED;
    Bind(n[2]); Img(GL_TEXTURE_2D, 0, 32, texels);
    CHECK_INT(Res(n[2]), 1); CHECK_INT(Res(n[6]), 0);
    (void) Core_GetError(&core);
    Bind(n[6]); Img(GL_TEXTURE_2D, 0, 32, texels);
    CHECK_INT(Res(n[6]), 1); CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* another heap, but the upload did not get it either */
    heap_is = HEAP_TAKEN;
    Img(GL_TEXTURE_2D, 0, 32, texels);
    CHECK_INT(Res(n[6]), 0); CHECK_INT(Core_GetError(&core), GL_OUT_OF_MEMORY);
    heap_is = HEAP_OK;

    /* no room in the heap for the new image: still lost */
    Core_TexLose(&core);
    for (i = 0; i < 64; i++)
    {
        Core_BindTexture(&core, GL_TEXTURE_2D, 100 + i);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    }
    CHECK_INT(Core_GetError(&core), GL_OUT_OF_MEMORY);
    Bind(n[2]); Img(GL_TEXTURE_2D, 0, 512, NULL);
    CHECK_INT(Core_GetError(&core), GL_OUT_OF_MEMORY); CHECK_INT(Res(n[2]), 0);

    /* ... and the loss found by a flush on the way */
    Core_TexLoadBegin(&core, &s);
    (void) Core_TexLose(&core);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 512, 512, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    (void) Core_TexLoadEnd(&core, &s, GL_TEXTURE_2D, 1, 0);
    CHECK_INT(Res(n[2]), 0);
    (void) Core_GetError(&core);

    /* deleted and made anew: a texture like any other */
    Core_DeleteTextures(&core, 1, &n[2]);
    Core_GenTextures(&core, 1, &n[2]);
    CHECK_INT(Res(n[2]), 1);
    Fresh();
}

int main(void)
{
    vram = (ULONG *) calloc(1, VRAM_SIZE);
    memset(&core, 0, sizeof(core));
    test_units6();
    test_units6_arrays();
    test_vol_regs();
    test_wide_locked();
    test_narrow_untouched();
    test_combine_regs();
    test_env_colours();
    test_env_packing();
    test_crossbar_regs();
    test_cube_regs();
    test_texgen_reflect();
    test_formats();
    test_sampling_regs();
    test_min_filters();
    test_filter_after_upload();
    test_light_and_queries();
    test_argb1555_paths();
    test_aniso_fast();
    test_lost();
    pic_six_units();
    pic_combine();
    pic_crossbar();
    pic_cube();
    pic_wrap();
    pic_formats();
    Core_Free(&core);
    free(vram);
    return tk_done("test_tex13");
}
