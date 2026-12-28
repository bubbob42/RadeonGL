/*
 * test_sim.c -- frames you can look at: GL through the core, the packets
 * through the reference rasteriser (r200sim), the pixels checked. PPMs of
 * every scene go to build/host/sim-*.ppm (tools/ppm2png.py converts).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include "core.h"
#include "r200reg.h"
#include "r200sim.h"
#include "r2check.h"
#include "triscene.h"
#include "texscene.h"

#define W_          320
#define H_          240
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00200000UL
#define SCREEN_GPU  0x00800000UL
#define VRAM_SIZE   0x01000000UL

static ULONG stream[200000];
static ULONG *vram;
static struct Core core;
static struct R2Cs cs;
static struct Sim sim;
static ULONG stream_swap = 1;   /* the stream's byte order (textures: always swapped) */

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; return 0; }

static void Fresh(void)
{
    struct CoreTarget t;
    struct CoreEnv e;

    Core_Free(&core);
    memset(&core, 0, sizeof(core));     /* Core_Init's promise (core.h) */
    memset(vram, 0, VRAM_SIZE);
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, stream_swap);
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

static ULONG render_bilinear;       /* sim.bilinear for the next Render (Sim_Init clears it) */

static void Render(const char *name)
{
    char path[128];

    Sim_Init(&sim, vram, 0, VRAM_SIZE, stream_swap, 1);
    sim.bilinear = render_bilinear;
    Sim_Run(&sim, stream, (ULONG) (cs.ptr - stream));
    snprintf(path, sizeof(path), "build/host/sim-%s.ppm", name);
    Sim_WritePPM(&sim, path, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, W_, H_);
    CHECK_INT(sim.unsupported, 0);
}

/* the back buffer at GL coordinates (lower-left origin) */
static ULONG Px(LONG x, LONG y)
{
    return Sim_Pixel(&sim, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, (ULONG) x, (ULONG) (H_ - 1 - y));
}

static void Ortho(void)
{
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Ortho(&core, 0, W_, 0, H_, -10, 10);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
}

static void test_clear_and_triangle(void)
{
    Fresh();
    Core_ClearColor(&core, 0.0f, 0.0f, 1.0f, 1.0f);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    Core_Begin(&core, GL_TRIANGLES);
    Core_Color4ub(&core, 255, 0, 0, 255);
    Core_Vertex3f(&core, 60.0f, 40.0f, 0.0f);
    Core_Vertex3f(&core, 260.0f, 40.0f, 0.0f);
    Core_Vertex3f(&core, 160.0f, 200.0f, 0.0f);
    Core_End(&core);
    Render("triangle");
    CHECK_HEX(Px(160, 100), 0xff0000UL);       /* inside, red */
    CHECK_HEX(Px(10, 10), 0x0000ffUL);         /* the clear colour */
    CHECK_HEX(Px(160, 230), 0x0000ffUL);       /* above the apex */
    /* GL's y points up: the apex is near the TOP of the image */
    CHECK_HEX(Sim_Pixel(&sim, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, 160, H_ - 1 - 190), 0xff0000UL);
}

static void test_depth_and_cull(void)
{
    Fresh();
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    Core_Enable(&core, GL_DEPTH_TEST, 1);
    /* near green first, far red after: green must stay (z: ortho maps
     * -10..10 to 1..0, bigger z is nearer) */
    Core_Begin(&core, GL_QUADS);
    Core_Color4ub(&core, 0, 255, 0, 255);
    Core_Vertex3f(&core, 50, 50, 5); Core_Vertex3f(&core, 150, 50, 5);
    Core_Vertex3f(&core, 150, 150, 5); Core_Vertex3f(&core, 50, 150, 5);
    Core_Color4ub(&core, 255, 0, 0, 255);
    Core_Vertex3f(&core, 100, 100, -5); Core_Vertex3f(&core, 200, 100, -5);
    Core_Vertex3f(&core, 200, 200, -5); Core_Vertex3f(&core, 100, 200, -5);
    Core_End(&core);
    /* a clockwise (back-facing) triangle with culling on: not drawn */
    Core_Enable(&core, GL_CULL_FACE, 1);
    Core_Begin(&core, GL_TRIANGLES);
    Core_Color4ub(&core, 255, 255, 0, 255);
    Core_Vertex3f(&core, 220, 20, 9); Core_Vertex3f(&core, 300, 100, 9); Core_Vertex3f(&core, 300, 20, 9);
    Core_End(&core);
    /* a point of size 5 at (40, 200): a 5 x 5 square */
    Core_Enable(&core, GL_CULL_FACE, 0);
    Core_PointSize(&core, 5.0f);
    Core_Begin(&core, GL_POINTS);
    Core_Color4ub(&core, 255, 0, 255, 255);
    Core_Vertex3f(&core, 40.5f, 200.5f, 9);
    Core_End(&core);
    Render("depth");
    CHECK_HEX(Px(40, 200), 0xff00ffUL);
    CHECK_HEX(Px(42, 202), 0xff00ffUL);
    CHECK_HEX(Px(44, 200), 0x000000UL);
    CHECK_HEX(Px(120, 120), 0x00ff00UL);       /* overlap: the near one */
    CHECK_HEX(Px(180, 180), 0xff0000UL);       /* only the far one */
    CHECK_HEX(Px(290, 40), 0x000000UL);        /* culled */
    CHECK_INT(sim.culled, 1);
}

/* Linear texgen with z and w terms (2026-11-29, GLBench's wheel: T from
 * the object's z came out 0.5 everywhere on the card). The R200 picks each
 * INPUT component from the vertex's coordinates or the position before the
 * planes (texgen.c); r200sim models that (TexGen). A 2 x 2 texture -- red,
 * green / blue, white -- on a quad whose object z rises with y: s from x,
 * t from z with a constant term, so each quarter shows its own texel. */
static void TexgenQuad(ULONG mode, ULONG plane)
{
    static const UBYTE tex[2 * 2 * 4] = {
        255, 0, 0, 255,    0, 255, 0, 255,          /* t 0: red, green */
        0, 0, 255, 255,    255, 255, 255, 255 };    /* t 1: blue, white */
    static const float sp[4] = { 1.0f / 80.0f, 0.0f, 0.0f, -20.0f / 80.0f };
    static const float tp[4] = { 0.0f, 0.0f, 0.1f, 0.5f };

    Fresh();
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 3, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    Core_TexGeni(&core, GL_S, GL_TEXTURE_GEN_MODE, mode);
    Core_TexGeni(&core, GL_T, GL_TEXTURE_GEN_MODE, mode);
    Core_TexGenfv(&core, GL_S, plane, sp, 4);       /* the identity modelview: eye = object */
    Core_TexGenfv(&core, GL_T, plane, tp, 4);
    Core_Enable(&core, GL_TEXTURE_GEN_S, 1);
    Core_Enable(&core, GL_TEXTURE_GEN_T, 1);
    Core_Begin(&core, GL_QUADS);
    Core_Vertex3f(&core, 20, 20, -5); Core_Vertex3f(&core, 100, 20, -5);
    Core_Vertex3f(&core, 100, 100, 5); Core_Vertex3f(&core, 20, 100, 5);
    Core_End(&core);
}

static void test_texgen_linear(void)
{
    TexgenQuad(GL_OBJECT_LINEAR, GL_OBJECT_PLANE);
    Render("texgen-object");
    CHECK_HEX(Px(40, 40), 0xff0000UL);         /* s 0.25, t 0.25 */
    CHECK_HEX(Px(80, 40), 0x00ff00UL);
    CHECK_HEX(Px(40, 80), 0x0000ffUL);         /* t from z: 0.75 */
    CHECK_HEX(Px(80, 80), 0xffffffUL);
    TexgenQuad(GL_EYE_LINEAR, GL_EYE_PLANE);
    Render("texgen-eye");
    CHECK_HEX(Px(40, 40), 0xff0000UL);
    CHECK_HEX(Px(80, 40), 0x00ff00UL);
    CHECK_HEX(Px(40, 80), 0x0000ffUL);
    CHECK_HEX(Px(80, 80), 0xffffffUL);
}

/* Who divides by a computed q (2026-12-28; r200sim.c TexOut, Interp, Unit):
 * the unit, by the third coordinate, with the PROJ kind alone, and the third
 * is what the output format and RE_CNTL let through. A texture matrix makes
 * r' 0.5 and q' 0.25 of s = t = 0.14 on 8 x 8 texels: 1 undivided, 2 over r',
 * 4 over q', 0 when the third is an r the TCL did not give. The registers
 * are set here, not the library's */
static void test_who_divides(void)
{
    static const struct { ULONG comps, proj, d3d, texel; } c[10] = {
        { 2, 0, 0, 1 }, { 2, 1, 0, 1 }, { 2, 1, 1, 0 },
        { 3, 0, 1, 1 }, { 3, 1, 0, 1 }, { 3, 1, 1, 2 },
        { 4, 0, 0, 1 }, { 4, 0, 1, 1 }, { 4, 1, 0, 4 }, { 4, 1, 1, 2 }
    };
    static UBYTE tex[8 * 8 * 4];
    static float m[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0.5f, 0.25f };
    ULONG i, at, px;

    for (i = 0; i < 64; i++)
    {
        tex[4 * i] = (UBYTE) ((i & 7) * 32 + 16);
        tex[4 * i + 1] = (UBYTE) ((i >> 3) * 32 + 16);
        tex[4 * i + 2] = 0;
        tex[4 * i + 3] = 255;
    }
    Fresh();
    Ortho();
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 3, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    Core_TexCoord2f(&core, 0.14f, 0.14f);
    Core_MatrixMode(&core, GL_TEXTURE);
    Core_LoadMatrixf(&core, m);
    Core_MatrixMode(&core, GL_MODELVIEW);
    at = 0;
    for (i = 0; i < 2; i++)
    {
        at = (ULONG) (cs.ptr - stream);         /* the second: the draw's packets alone */
        Core_Begin(&core, GL_QUADS);
        Core_Vertex3f(&core, 20, 20, 0); Core_Vertex3f(&core, 60, 20, 0);
        Core_Vertex3f(&core, 60, 60, 0); Core_Vertex3f(&core, 20, 60, 0);
        Core_End(&core);
    }
    Sim_Init(&sim, vram, 0, VRAM_SIZE, stream_swap, 1);
    Sim_Run(&sim, stream, at);
    for (i = 0; i < 10; i++)
    {
        sim.reg[R_SE_TCL_OUTPUT_VTX_FMT_1 >> 2] = c[i].comps;
        sim.reg[R_PP_TXFORMAT_X_0 >> 2] = c[i].proj ? 3UL << 16 : 0;
        sim.reg[R_RE_CNTL >> 2] = R_PERSPECTIVE_ENABLE | R_SCISSOR_ENABLE | (c[i].d3d ? R_VTX_STQ0_D3D : 0);
        Sim_Run(&sim, stream + at, (ULONG) (cs.ptr - stream) - at);
        px = Px(40, 40);
        CHECK_INT((px >> 21) & 7, c[i].texel);
        CHECK_INT((px >> 13) & 7, c[i].texel);
    }
    CHECK_INT(sim.unsupported, 0);
}

static void test_textures(void)
{
    UBYTE chk[8 * 8 * 4];
    UBYTE lm[8 * 8];
    ULONG i;

    Fresh();
    for (i = 0; i < 64; i++)
    {
        /* a checkerboard: white / green */
        ULONG on = ((i % 8) / 4 + (i / 8) / 4) & 1;
        chk[i * 4 + 0] = on ? 255 : 0;
        chk[i * 4 + 1] = 255;
        chk[i * 4 + 2] = on ? 255 : 0;
        chk[i * 4 + 3] = 255;
        lm[i] = 128;                            /* half brightness */
    }
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 3, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, chk);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    /* left: the texture alone, one texel = 10 pixels */
    Core_Begin(&core, GL_QUADS);
    Core_TexCoord2f(&core, 0, 0); Core_Vertex3f(&core, 0, 0, 0);
    Core_TexCoord2f(&core, 1, 0); Core_Vertex3f(&core, 80, 0, 0);
    Core_TexCoord2f(&core, 1, 1); Core_Vertex3f(&core, 80, 80, 0);
    Core_TexCoord2f(&core, 0, 1); Core_Vertex3f(&core, 0, 80, 0);
    Core_End(&core);
    /* right: texture x lightmap (unit 1, MODULATE), GLQuake's world */
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 2);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_LUMINANCE, 8, 8, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, lm);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Core_Begin(&core, GL_QUADS);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 0, 0); Core_MultiTexCoord2f(&core, GL_TEXTURE1_ARB, 0, 0);
    Core_Vertex3f(&core, 160, 0, 0);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 1, 0); Core_MultiTexCoord2f(&core, GL_TEXTURE1_ARB, 1, 0);
    Core_Vertex3f(&core, 240, 0, 0);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 1, 1); Core_MultiTexCoord2f(&core, GL_TEXTURE1_ARB, 1, 1);
    Core_Vertex3f(&core, 240, 80, 0);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 0, 1); Core_MultiTexCoord2f(&core, GL_TEXTURE1_ARB, 0, 1);
    Core_Vertex3f(&core, 160, 80, 0);
    Core_End(&core);
    Render("textures");
    /* texel (0,0) green, texel (4,0) white: GL t = 0 is the first row */
    CHECK_HEX(Px(5, 5), 0x00ff00UL);
    CHECK_HEX(Px(45, 5), 0xffffffUL);
    CHECK_HEX(Px(45, 45), 0x00ff00UL);
    /* modulated by 128/255: white -> grey, green -> dark green (565 precision) */
    CHECK_HEX(Px(205, 5) & 0xf8fcf8UL, 0x808080UL & 0xf8fcf8UL);
    CHECK_HEX(Px(165, 5) & 0xf8fcf8UL, 0x008000UL & 0xf8fcf8UL);
}

/* 2026-11-28 (Diablo: holes in DevilutionX's static chunks in r200view):
 * GL runs the alpha test before the depth test, so a fragment the alpha
 * test rejects writes no depth. A near quad whose left half has alpha 0,
 * drawn first, then a far opaque quad behind it: the far one shows through
 * the left half. Until this date r200sim wrote Z before the alpha test and
 * left the clear colour there. */
static void test_alpha_depth(void)
{
    UBYTE tex[8 * 8 * 4];
    ULONG i;

    Fresh();
    for (i = 0; i < 64; i++)
    {
        ULONG solid = (i % 8) >= 4;             /* the right half */
        tex[i * 4 + 0] = solid ? 255 : 0;
        tex[i * 4 + 1] = 0;
        tex[i * 4 + 2] = 0;
        tex[i * 4 + 3] = solid ? 255 : 0;
    }
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    Core_Enable(&core, GL_DEPTH_TEST, 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_AlphaFunc(&core, GL_GREATER, 0.5f);
    Core_Enable(&core, GL_ALPHA_TEST, 1);
    /* near (z 5), 80 x 80: left half alpha 0, right half red */
    Core_Begin(&core, GL_QUADS);
    Core_TexCoord2f(&core, 0, 0); Core_Vertex3f(&core, 40, 40, 5);
    Core_TexCoord2f(&core, 1, 0); Core_Vertex3f(&core, 120, 40, 5);
    Core_TexCoord2f(&core, 1, 1); Core_Vertex3f(&core, 120, 120, 5);
    Core_TexCoord2f(&core, 0, 1); Core_Vertex3f(&core, 40, 120, 5);
    Core_End(&core);
    /* far (z -5), opaque green, over the same square, drawn after */
    Core_Enable(&core, GL_ALPHA_TEST, 0);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_Begin(&core, GL_QUADS);
    Core_Color4ub(&core, 0, 255, 0, 255);
    Core_Vertex3f(&core, 40, 40, -5); Core_Vertex3f(&core, 120, 40, -5);
    Core_Vertex3f(&core, 120, 120, -5); Core_Vertex3f(&core, 40, 120, -5);
    Core_End(&core);
    Render("alphadepth");
    CHECK_HEX(Px(60, 80), 0x00ff00UL);         /* rejected half: the far quad */
    CHECK_HEX(Px(100, 80), 0xff0000UL);        /* solid half: the near quad wins */
    CHECK_HEX(Px(20, 20), 0x000000UL);         /* outside: the clear colour */
}

static void test_present(void)
{
    struct CoreScreen scr;
    ULONG x, y, bad;

    test_clear_and_triangle();
    scr.gpu = SCREEN_GPU;
    scr.pitch = 640;
    scr.format = R_COLOR_FORMAT_ARGB8888;
    scr.width = 640;
    scr.height = 480;
    Core_Present(&core, &scr, 160, 120);
    Render("present-src");
    Sim_WritePPM(&sim, "build/host/sim-present.ppm", SCREEN_GPU, 640, R_COLOR_FORMAT_ARGB8888, 640, 480);
    bad = 0;
    for (y = 0; y < H_; y += 7)
        for (x = 0; x < W_; x += 7)
            if (Sim_Pixel(&sim, SCREEN_GPU, 640, R_COLOR_FORMAT_ARGB8888, 160 + x, 120 + y)
                != Sim_Pixel(&sim, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, x, y))
                bad++;
    CHECK_INT(bad, 0);
    CHECK_HEX(Sim_Pixel(&sim, SCREEN_GPU, 640, R_COLOR_FORMAT_ARGB8888, 10, 10), 0);   /* outside: untouched */
}

/* The present, every pixel (2026-11-12): a back buffer whose every row and
 * column differ from their neighbours, a screen of a colour no 565 pixel
 * expands to; the copy must show every source pixel at its place, once,
 * and leave the screen around it alone. sync: in bands. */
static ULONG PokePx(ULONG gpu, ULONG pitch_px, ULONG cpp, ULONG x, ULONG y, ULONG v)
{
    ULONG a = gpu + (y * pitch_px + x) * cpp;
    ULONG g = R2Cs_Swap32(vram[a / 4]);                 /* textures: stored byte-reversed */
    ULONG sh = (a & 3) * 8;

    if (cpp == 4)
        g = v;
    else
        g = (g & ~(0xffffUL << sh)) | (v << sh);
    vram[a / 4] = R2Cs_Swap32(g);
    return v;
}

/* a 565 pixel as the sim's texel path writes it to an 8888 target: rounded
 * (Sim_Pixel truncates: it reads 565 targets, not texels) */
static ULONG Texel565(ULONG d)
{
    float r = (float) ((d >> 11) & 31) / 31.0f;
    float g = (float) ((d >> 5) & 63) / 63.0f;
    float b = (float) (d & 31) / 31.0f;

    return ((ULONG) (r * 255 + 0.5f) << 16) | ((ULONG) (g * 255 + 0.5f) << 8) | (ULONG) (b * 255 + 0.5f);
}

static ULONG Pattern(ULONG x, ULONG y)
{
    return ((y & 31) << 11) | ((x & 63) << 5) | ((y >> 5) & 31);
}

static ULONG PresentEveryPixel(ULONG sync, LONG px, LONG py, ULONG sw, ULONG sh, ULONG w, ULONG h,
                               const char *name)
{
    struct CoreScreen scr;
    ULONG x, y, bad, in;

    Fresh();
    for (y = 0; y < H_; y++)
        for (x = 0; x < W_; x++)
            PokePx(COLOR_GPU, W_, 2, x, y, Pattern(x, y));
    for (y = 0; y < sh; y++)
        for (x = 0; x < sw; x++)
            PokePx(SCREEN_GPU, sw, 4, x, y, 0x00010203UL);
    scr.gpu = SCREEN_GPU;
    scr.pitch = sw;
    scr.format = R_COLOR_FORMAT_ARGB8888;
    scr.width = sw;
    scr.height = sh;
    core.sync = sync;
    Core_Present(&core, &scr, px, py);
    core.sync = 0;
    Render(name);
    Sim_WritePPM(&sim, "build/host/sim-present-every.ppm", SCREEN_GPU, sw, R_COLOR_FORMAT_ARGB8888, sw, sh);
    bad = 0;
    for (y = 0; y < sh; y++)
        for (x = 0; x < sw; x++)
        {
            in = x >= (ULONG) px && x < (ULONG) px + w && y >= (ULONG) py && y < (ULONG) py + h;
            if (Sim_Pixel(&sim, SCREEN_GPU, sw, R_COLOR_FORMAT_ARGB8888, x, y)
                != (in ? Texel565(Pattern(x - (ULONG) px, y - (ULONG) py)) : 0x010203UL))
                bad++;
        }
    return bad;
}

static void test_present_bands(void)
{
    /* one rectangle; bands; bands clipped to 160 x 180 (a width of 32 x 5:
     * pixel centres fall on the bands' diagonals) */
    CHECK_INT(PresentEveryPixel(0, 160, 120, 640, 480, W_, H_, "present-one"), 0);
    CHECK_INT(PresentEveryPixel(1, 160, 120, 640, 480, W_, H_, "present-bands"), 0);
    CHECK_INT(PresentEveryPixel(1, 480, 300, 640, 480, 160, 180, "present-bands-clip"), 0);
    CHECK_INT(PresentEveryPixel(1, 0, 0, 320, 240, W_, H_, "present-bands-full"), 0);
}

/* Supersampling's present (2026-11-30, src/core/ssaa.c): the W_ x H_ back
 * buffer into a screen half as wide and tall (2x2) or half as tall (1x2),
 * bilinear -- each screen pixel the mean of its samples. The sim filters
 * bilinearly for this test alone (sim.bilinear). */
static ULONG Chan(ULONG p, int ch)
{
    if (ch == 0) return (p >> 11) & 31;
    if (ch == 1) return (p >> 5) & 63;
    return p & 31;
}

static ULONG SsPresentEveryPixel(ULONG sync, ULONG rx, ULONG ry, const char *name)
{
    struct CoreScreen scr;
    ULONG x, y, bad, sw, sh, got, want, a, b, e, d;
    int ch;
    float sum, mx;

    Fresh();
    sw = W_ / rx;
    sh = H_ / ry;
    for (y = 0; y < H_; y++)
        for (x = 0; x < W_; x++)
            PokePx(COLOR_GPU, W_, 2, x, y, Pattern(x, y));
    for (y = 0; y < sh; y++)
        for (x = 0; x < sw; x++)
            PokePx(SCREEN_GPU, sw, 4, x, y, 0x00010203UL);
    scr.gpu = SCREEN_GPU;
    scr.pitch = sw;
    scr.format = R_COLOR_FORMAT_ARGB8888;
    scr.width = sw;
    scr.height = sh;
    core.sync = sync;
    Core_Present(&core, &scr, 0, 0);
    core.sync = 0;
    render_bilinear = 1;
    Render(name);
    render_bilinear = 0;
    Sim_WritePPM(&sim, "build/host/sim-ss-present.ppm", SCREEN_GPU, sw, R_COLOR_FORMAT_ARGB8888, sw, sh);
    bad = 0;
    for (y = 0; y < sh; y++)
        for (x = 0; x < sw; x++)
        {
            got = Sim_Pixel(&sim, SCREEN_GPU, sw, R_COLOR_FORMAT_ARGB8888, x, y);
            for (ch = 0; ch < 3; ch++)
            {
                mx = (ch == 1) ? 63.0f : 31.0f;
                sum = 0.0f;
                for (b = 0; b < ry; b++)
                    for (a = 0; a < rx; a++)
                        sum += (float) Chan(Pattern(x * rx + a, y * ry + b), ch) / mx;
                want = (ULONG) (sum / (float) (rx * ry) * 255.0f + 0.5f);
                e = (got >> (16 - 8 * ch)) & 255;
                d = (e > want) ? e - want : want - e;
                if (d > 1)
                {
                    if (bad < 3)
                        printf("  %s (%lu,%lu) ch %d: got %lu want %lu\n", name, (unsigned long) x,
                               (unsigned long) y, ch, (unsigned long) e, (unsigned long) want);
                    bad++;
                }
            }
        }
    return bad;
}

static void test_ss_present(void)
{
    CHECK_INT(SsPresentEveryPixel(0, 2, 2, "ss-present-2x2"), 0);
    CHECK_INT(SsPresentEveryPixel(1, 2, 2, "ss-present-2x2-bands"), 0);
    CHECK_INT(SsPresentEveryPixel(0, 1, 2, "ss-present-1x2"), 0);
    CHECK_INT(SsPresentEveryPixel(1, 1, 2, "ss-present-1x2-bands"), 0);
}

static void PutBE(FILE *f, ULONG v)
{
    fputc((int) (v >> 24), f);
    fputc((int) ((v >> 16) & 255), f);
    fputc((int) ((v >> 8) & 255), f);
    fputc((int) (v & 255), f);
}

/* The dump the library writes (lib/rgl.c WriteDump), from a host scene,
 * through the viewer's loader: the same picture must come out. */
static void test_dump(void)
{
    FILE *f;
    ULONG i;
    ULONG n;
    ULONG top;
    static struct Sim view;
    unsigned char hdr[32];
    unsigned char px[3];
    long off;

    test_clear_and_triangle();
    n = (ULONG) (cs.ptr - stream);
    top = Heap_Top(&core);
    f = fopen("build/host/sim-test.r2d", "wb");
    CHECK(f != NULL);
    if (f == NULL)
        return;
    PutBE(f, 0x5232444dUL); PutBE(f, 1); PutBE(f, cs.swap); PutBE(f, core.tex_swap);
    PutBE(f, W_); PutBE(f, H_); PutBE(f, COLOR_GPU); PutBE(f, W_); PutBE(f, R_COLOR_FORMAT_RGB565);
    PutBE(f, DEPTH_GPU); PutBE(f, W_); PutBE(f, TEX_GPU); PutBE(f, top); PutBE(f, n); PutBE(f, 1);
    for (i = 0; i < n; i++)
        PutBE(f, stream[i]);
    for (i = 0; i < top / 4; i++)
        PutBE(f, vram[TEX_GPU / 4 + i]);
    fclose(f);
    CHECK_INT(Sim_RenderDump("build/host/sim-test.r2d", "build/host/sim-dump.ppm", &view), 0);
    CHECK_INT(view.unsupported, 0);
    /* the pixel at GL (160, 100): row H - 1 - 100 */
    f = fopen("build/host/sim-dump.ppm", "rb");
    CHECK(f != NULL);
    if (f == NULL)
        return;
    CHECK(fread(hdr, 1, 15, f) == 15);      /* "P6\n320 240\n255\n" */
    off = 15 + 3L * ((H_ - 1 - 100) * W_ + 160);
    fseek(f, off, SEEK_SET);
    CHECK(fread(px, 1, 3, f) == 3);
    fclose(f);
    CHECK_INT(px[0], 255);
    CHECK_INT(px[1], 0);
    CHECK_INT(px[2], 0);
}

/* A GLQuake alias model, shaped: a 9 x 9 grid of vertices in arrays,
 * per-vertex colours (MGL_UBYTE_ARGB), a modulated texture, depth on,
 * drawn by glDrawElements in two halves. locked: under glLockArraysEXT
 * (from the stream in VRAM) or not (the immediate way). */
#define GRID 9
static void AliasScene(ULONG locked)
{
    static float pos[GRID * GRID * 3];
    static float st[GRID * GRID * 2];
    static UBYTE col[GRID * GRID * 4];
    static UWORD idx[(GRID - 1) * (GRID - 1) * 6];
    UBYTE tex[8 * 8 * 4];
    ULONG x, y, i, n;

    Fresh();
    for (y = 0; y < GRID; y++)
        for (x = 0; x < GRID; x++)
        {
            i = y * GRID + x;
            pos[i * 3 + 0] = 40.0f + (float) x * 25.0f + (float) ((x * y) % 3);
            pos[i * 3 + 1] = 20.0f + (float) y * 25.0f;
            pos[i * 3 + 2] = (float) ((x + y) % 4) - 2.0f;
            st[i * 2 + 0] = (float) x / (GRID - 1);
            st[i * 2 + 1] = (float) y / (GRID - 1);
            col[i * 4 + 0] = 255;                       /* A */
            col[i * 4 + 1] = (UBYTE) (64 + x * 20);     /* R */
            col[i * 4 + 2] = (UBYTE) (64 + y * 20);     /* G */
            col[i * 4 + 3] = (UBYTE) (255 - x * 10);    /* B */
        }
    n = 0;
    for (y = 0; y + 1 < GRID; y++)
        for (x = 0; x + 1 < GRID; x++)
        {
            i = y * GRID + x;
            idx[n++] = (UWORD) i;
            idx[n++] = (UWORD) (i + 1);
            idx[n++] = (UWORD) (i + GRID);
            idx[n++] = (UWORD) (i + 1);
            idx[n++] = (UWORD) (i + GRID + 1);
            idx[n++] = (UWORD) (i + GRID);
        }
    for (i = 0; i < 64; i++)
    {
        tex[i * 4 + 0] = (UBYTE) ((i & 1) ? 255 : 128);
        tex[i * 4 + 1] = (UBYTE) ((i & 8) ? 255 : 160);
        tex[i * 4 + 2] = 200;
        tex[i * 4 + 3] = 255;
    }
    Core_ClearColor(&core, 0.0f, 0.0f, 0.25f, 0.0f);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    Core_Enable(&core, GL_DEPTH_TEST, 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
    Core_TexCoordPointer(&core, 2, GL_FLOAT, 0, st);
    Core_ColorPointer(&core, 4, MGL_UBYTE_ARGB, 0, col);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
    if (locked)
        Core_LockArrays(&core, 0, GRID * GRID);
    Core_DrawElements(&core, GL_TRIANGLES, (LONG) (n / 2), GL_UNSIGNED_SHORT, idx);
    Core_DrawElements(&core, GL_TRIANGLES, (LONG) (n - n / 2), GL_UNSIGNED_SHORT, idx + n / 2);
    if (locked)
        Core_UnlockArrays(&core);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(core.stat_lock_draws, locked ? 2 : 0);
    CHECK_INT(core.stat_lock_uploads, locked ? 1 : 0);
}

/* Locked arrays drawn from VRAM put the same pixels on screen as the
 * immediate way, in both stream byte orders. */
static void test_locked_pixels(void)
{
    static UWORD ref[W_ * H_];
    const UWORD *fb;
    ULONG diff;
    ULONG lit;
    ULONG i;

    fb = (const UWORD *) (vram + COLOR_GPU / 4);
    for (stream_swap = 0; stream_swap < 2; stream_swap++)
    {
        AliasScene(0);
        Render(stream_swap ? "alias-immediate" : "alias-immediate-noswap");
        memcpy(ref, fb, sizeof(ref));
        lit = 0;
        for (i = 0; i < W_ * H_; i++)
            if (ref[i] != ref[0])
                lit++;
        CHECK(lit > 30000);             /* the model covers about 200 x 200 pixels */
        AliasScene(1);
        Render(stream_swap ? "alias-locked" : "alias-locked-noswap");
        diff = 0;
        for (i = 0; i < W_ * H_; i++)
            if (fb[i] != ref[i])
                diff++;
        CHECK_INT(diff, 0);
    }
    stream_swap = 1;
}

/* The Tri probe's scene (src/probe/triscene.c) on a 256 x 256 ARGB8888
 * target: what the R200 must draw on the A4000D. Its stream must also pass
 * the checker with the probe's memory ranges, and the probe's check pixels
 * must hold here. build/host/sim-tri.ppm is the expected picture. */
static void test_tri_scene(void)
{
    struct CoreTarget t;
    struct CoreEnv e;
    struct R2ChkCfg cfg;
    struct R2ChkError err;
    static struct R2ChkState st;
    ULONG i;
    ULONG px;
    ULONG bad;
    LONG ce;

    Core_Free(&core);
    memset(&core, 0, sizeof(core));     /* Core_Init's promise (core.h) */
    memset(vram, 0, VRAM_SIZE);
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, 1);
    t.width = TRI_W;
    t.height = TRI_H;
    t.color_gpu = COLOR_GPU;
    t.color_pitch = TRI_W;
    t.color_format = R_COLOR_FORMAT_ARGB8888;
    t.depth_gpu = DEPTH_GPU;
    t.depth_pitch = TRI_W;
    e.alloc = HostAlloc;
    e.alloc_raw = NULL;
    e.free = HostFree;
    e.wait_idle = HostIdle;
    e.env = NULL;
    /* the probe's heap is 64 KB: no room for the stream block, as there */
    CHECK_INT(Core_Init(&core, &cs, &e, &t, TEX_GPU, vram + TEX_GPU / 4, 0x10000), GL_NO_ERROR);
    CHECK_INT(core.stream_size, 0);
    TriScene_Draw(&core);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(cs.error, R2_OK);
    CHECK((ULONG) (cs.ptr - stream) < 3000);     /* the probe's ring has room for it */

    memset(&cfg, 0, sizeof(cfg));
    cfg.range[0].gpu = COLOR_GPU; cfg.range[0].size = TRI_W * TRI_H * 4; cfg.range[0].kinds = R2K_COLOR;
    cfg.range[1].gpu = DEPTH_GPU; cfg.range[1].size = TRI_W * TRI_H * 2; cfg.range[1].kinds = R2K_DEPTH;
    cfg.range[2].gpu = TEX_GPU;   cfg.range[2].size = 0x10000;
    cfg.range[2].kinds = R2K_TEXTURE | R2K_VERTEX | R2K_INDEX;
    cfg.nranges = 3;
    cfg.fence_reg = R_SCRATCH_REG2;
    R2Chk_Reset(&st);
    ce = R2Chk_Run(&cfg, &st, stream, (ULONG) (cs.ptr - stream), 1, 0, &err);
    if (ce != R2CE_OK)
        printf("  tri checker: %s at %lu what 0x%lx value 0x%lx\n", R2Chk_ErrorName(ce),
               (unsigned long) err.at, (unsigned long) err.what, (unsigned long) err.value);
    CHECK_INT(ce, R2CE_OK);
    CHECK_INT(st.draws, 2);                     /* the clear rectangle, the triangles */

    Sim_Init(&sim, vram, 0, VRAM_SIZE, 1, 1);
    Sim_Run(&sim, stream, (ULONG) (cs.ptr - stream));
    CHECK_INT(sim.unsupported, 0);
    Sim_WritePPM(&sim, "build/host/sim-tri.ppm", COLOR_GPU, TRI_W, R_COLOR_FORMAT_ARGB8888,
                 TRI_W, TRI_H);
    bad = 0;
    for (i = 0; i < TRI_NPIXELS; i++)
    {
        px = Sim_Pixel(&sim, COLOR_GPU, TRI_W, R_COLOR_FORMAT_ARGB8888,
                       TriScene_Pixels[i].x, TriScene_Pixels[i].y);
        if (TriScene_Pixels[i].exact ? (px != TriScene_Pixels[i].rgb) : (px == TriScene_Pixels[i].rgb))
        {
            printf("  tri pixel (%lu, %lu) %s: 0x%06lx\n", (unsigned long) TriScene_Pixels[i].x,
                   (unsigned long) TriScene_Pixels[i].y, TriScene_Pixels[i].what, (unsigned long) px);
            bad++;
        }
    }
    CHECK_INT(bad, 0);
}

/* The Tri probe's textured scene (src/probe/texscene.c): the 20 check
 * pixels hold, the stream passes the checker with the probe's ranges.
 * build/host/sim-tex.ppm is the expected picture. */
static void test_tex_scene(void)
{
    struct CoreTarget t;
    struct CoreEnv e;
    struct R2ChkCfg cfg;
    struct R2ChkError err;
    static struct R2ChkState st;
    struct TriPixel pix[TEX_NPIXELS];
    ULONG i;
    ULONG px;
    ULONG bad;
    LONG ce;

    Core_Free(&core);
    memset(&core, 0, sizeof(core));     /* Core_Init's promise (core.h) */
    memset(vram, 0, VRAM_SIZE);
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, 1);
    t.width = TRI_W;
    t.height = TRI_H;
    t.color_gpu = COLOR_GPU;
    t.color_pitch = TRI_W;
    t.color_format = R_COLOR_FORMAT_ARGB8888;
    t.depth_gpu = DEPTH_GPU;
    t.depth_pitch = TRI_W;
    e.alloc = HostAlloc;
    e.alloc_raw = NULL;
    e.free = HostFree;
    e.wait_idle = HostIdle;
    e.env = NULL;
    CHECK_INT(Core_Init(&core, &cs, &e, &t, TEX_GPU, vram + TEX_GPU / 4, 0x10000), GL_NO_ERROR);
    TexScene_Draw(&core);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(cs.error, R2_OK);
    CHECK((ULONG) (cs.ptr - stream) < 3000);

    memset(&cfg, 0, sizeof(cfg));
    cfg.range[0].gpu = COLOR_GPU; cfg.range[0].size = TRI_W * TRI_H * 4; cfg.range[0].kinds = R2K_COLOR;
    cfg.range[1].gpu = DEPTH_GPU; cfg.range[1].size = TRI_W * TRI_H * 2; cfg.range[1].kinds = R2K_DEPTH;
    cfg.range[2].gpu = TEX_GPU;   cfg.range[2].size = 0x10000;
    cfg.range[2].kinds = R2K_TEXTURE | R2K_VERTEX | R2K_INDEX;
    cfg.nranges = 3;
    cfg.fence_reg = R_SCRATCH_REG2;
    R2Chk_Reset(&st);
    ce = R2Chk_Run(&cfg, &st, stream, (ULONG) (cs.ptr - stream), 1, 0, &err);
    if (ce != R2CE_OK)
        printf("  tex checker: %s at %lu what 0x%lx value 0x%lx\n", R2Chk_ErrorName(ce),
               (unsigned long) err.at, (unsigned long) err.what, (unsigned long) err.value);
    CHECK_INT(ce, R2CE_OK);
    CHECK_INT(st.draws, 5);                     /* the clear, four quads */

    Sim_Init(&sim, vram, 0, VRAM_SIZE, 1, 1);
    Sim_Run(&sim, stream, (ULONG) (cs.ptr - stream));
    CHECK_INT(sim.unsupported, 0);
    Sim_WritePPM(&sim, "build/host/sim-tex.ppm", COLOR_GPU, TRI_W, R_COLOR_FORMAT_ARGB8888,
                 TRI_W, TRI_H);
    TexScene_Pixels(pix);
    bad = 0;
    for (i = 0; i < TEX_NPIXELS; i++)
    {
        px = Sim_Pixel(&sim, COLOR_GPU, TRI_W, R_COLOR_FORMAT_ARGB8888, pix[i].x, pix[i].y);
        if (pix[i].exact ? (px != pix[i].rgb) : (px == pix[i].rgb))
        {
            printf("  tex pixel (%lu, %lu) %s: 0x%06lx, want 0x%06lx\n", (unsigned long) pix[i].x,
                   (unsigned long) pix[i].y, pix[i].what, (unsigned long) px,
                   (unsigned long) pix[i].rgb);
            bad++;
        }
    }
    CHECK_INT(bad, 0);
}

/* glPolygonMode (polymode.c, 2026-11-11): GLTron's Recognizer outline came
 * out as solid quads on 0.11. Squares at half-pixel corners, so that each
 * edge runs through one row or column of pixel centres. */
static ULONG Near(LONG x, LONG y, ULONG rgb)
{
    LONG dx;
    LONG dy;

    for (dy = -1; dy <= 1; dy++)
        for (dx = -1; dx <= 1; dx++)
            if (Px(x + dx, y + dy) == rgb)
                return 1;
    return 0;
}

static void Square(float x, float y, float d, ULONG ccw)
{
    Core_Vertex3f(&core, x, y, 0.0f);
    if (ccw)
    {
        Core_Vertex3f(&core, x + d, y, 0.0f);
        Core_Vertex3f(&core, x + d, y + d, 0.0f);
        Core_Vertex3f(&core, x, y + d, 0.0f);
    }
    else
    {
        Core_Vertex3f(&core, x, y + d, 0.0f);
        Core_Vertex3f(&core, x + d, y + d, 0.0f);
        Core_Vertex3f(&core, x + d, y, 0.0f);
    }
}

static void test_polygon_mode(void)
{
    static float va[8 * 3];
    static const UWORD qidx[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    ULONG i;
    float a;

    /* GL_LINE: the outline, nothing inside, no diagonal */
    Fresh();
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_Color4ub(&core, 255, 0, 0, 255);
    Core_BeginX(&core, GL_QUADS);
    Square(40.5f, 40.5f, 80.0f, 1);
    Core_EndX(&core);
    /* culled before the mode (GLTron culls back faces): a clockwise square
     * leaves no edge, a counter-clockwise one does */
    Core_Enable(&core, GL_CULL_FACE, 1);
    Core_Color4ub(&core, 0, 255, 0, 255);
    Core_BeginX(&core, GL_QUADS);
    Square(160.5f, 40.5f, 60.0f, 0);
    Square(160.5f, 140.5f, 60.0f, 1);
    Core_EndX(&core);
    Core_Enable(&core, GL_CULL_FACE, 0);
    Render("polymode-line");
    CHECK_HEX(Px(80, 40), 0xff0000UL);         /* bottom edge */
    CHECK_HEX(Px(80, 120), 0xff0000UL);        /* top */
    CHECK_HEX(Px(40, 80), 0xff0000UL);         /* left */
    CHECK_HEX(Px(120, 80), 0xff0000UL);        /* right */
    CHECK_HEX(Px(80, 80), 0x000000UL);         /* inside: not filled */
    CHECK_HEX(Px(60, 60), 0x000000UL);         /* the diagonal a triangulated */
    CHECK_HEX(Px(100, 100), 0x000000UL);       /* quad would show */
    CHECK_HEX(Px(190, 40), 0x000000UL);        /* the culled square's edges */
    CHECK_HEX(Px(160, 70), 0x000000UL);
    CHECK_HEX(Px(190, 140), 0x00ff00UL);       /* the front one's */
    CHECK_HEX(Px(220, 170), 0x00ff00UL);
    CHECK_HEX(Px(190, 170), 0x000000UL);
    CHECK(sim.lines >= 8);

    /* GLTron's way: glDrawElements(GL_QUADS) in a lock under the static
     * hints, culling on; then the same quads filled once more */
    Fresh();
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    for (i = 0; i < 2; i++)
    {
        /* quad 0 at x 40.5 counter-clockwise, quad 1 at x 160.5 clockwise */
        a = 40.5f + 120.0f * (float) i;
        va[i * 12 + 0] = a;         va[i * 12 + 1] = 40.5f;
        va[i * 12 + 3] = i ? a : a + 80.0f;        va[i * 12 + 4] = i ? 120.5f : 40.5f;
        va[i * 12 + 6] = a + 80.0f; va[i * 12 + 7] = 120.5f;
        va[i * 12 + 9] = i ? a + 80.0f : a;        va[i * 12 + 10] = i ? 40.5f : 120.5f;
        va[i * 12 + 2] = va[i * 12 + 5] = va[i * 12 + 8] = va[i * 12 + 11] = 0.0f;
    }
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, va);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_NICEST);
    Core_Enable(&core, GL_CULL_FACE, 1);
    Core_Color4ub(&core, 0, 0, 255, 255);
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_LockArrays(&core, 0, 8);
    Core_DrawElementsX(&core, GL_QUADS, 8, GL_UNSIGNED_SHORT, qidx);
    Core_UnlockArrays(&core);
    Render("polymode-elements");
    CHECK_HEX(Px(80, 40), 0x0000ffUL);
    CHECK_HEX(Px(120, 80), 0x0000ffUL);
    CHECK_HEX(Px(80, 80), 0x000000UL);
    CHECK_HEX(Px(60, 60), 0x000000UL);
    CHECK_HEX(Px(200, 40), 0x000000UL);        /* clockwise: culled */
    CHECK_HEX(Px(200, 80), 0x000000UL);
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_FILL);
    Core_LockArrays(&core, 0, 8);
    Core_DrawElementsX(&core, GL_QUADS, 8, GL_UNSIGNED_SHORT, qidx);
    Core_UnlockArrays(&core);
    Render("polymode-elements-fill");
    CHECK_HEX(Px(80, 80), 0x0000ffUL);         /* filled again */
    CHECK_HEX(Px(200, 80), 0x000000UL);        /* still culled (by the R200) */
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 0);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_FASTEST);
    Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_FASTEST);
    Core_Enable(&core, GL_CULL_FACE, 0);

    /* GL_POINT: the corners only; front GL_LINE + back GL_FILL */
    Fresh();
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_POINT);
    Core_PointSize(&core, 3.0f);
    Core_Color4ub(&core, 255, 255, 0, 255);
    Core_BeginX(&core, GL_TRIANGLES);
    Core_Vertex3f(&core, 40.5f, 40.5f, 0); Core_Vertex3f(&core, 120.5f, 40.5f, 0);
    Core_Vertex3f(&core, 80.5f, 120.5f, 0);
    Core_EndX(&core);
    Core_PolygonModeX(&core, GL_FRONT, GL_LINE);
    Core_PolygonModeX(&core, GL_BACK, GL_FILL);
    Core_Color4ub(&core, 0, 255, 255, 255);
    Core_BeginX(&core, GL_QUADS);
    Square(160.5f, 40.5f, 60.0f, 1);           /* front: outline */
    Square(160.5f, 140.5f, 60.0f, 0);          /* back: filled */
    Core_EndX(&core);
    Render("polymode-point");
    CHECK_HEX(Px(40, 40), 0xffff00UL);         /* a corner */
    CHECK_HEX(Px(120, 40), 0xffff00UL);
    CHECK_HEX(Px(80, 40), 0x000000UL);         /* an edge's middle */
    CHECK_HEX(Px(80, 70), 0x000000UL);         /* inside */
    CHECK_HEX(Px(190, 40), 0x00ffffUL);
    CHECK_HEX(Px(190, 70), 0x000000UL);
    CHECK_HEX(Px(190, 170), 0x00ffffUL);       /* the back square, filled */
    CHECK(sim.points >= 3);

    /* a GL_POLYGON of 400 vertices (vertex.c splits it): a ring, closed,
     * empty inside, no chord where it was split */
    Fresh();
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Ortho();
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_Color4ub(&core, 255, 255, 255, 255);
    Core_BeginX(&core, GL_POLYGON);
    for (i = 0; i < 400; i++)
    {
        a = 360.0f * (float) i / 400.0f;
        Core_Vertex3f(&core, 160.0f + 100.0f * Core_Cos(a), 120.0f + 100.0f * Core_Sin(a), 0.0f);
    }
    Core_EndX(&core);
    Render("polymode-ring");
    CHECK(core.stat_splits >= 1);
    CHECK_HEX(Px(160, 120), 0x000000UL);       /* the centre */
    CHECK(Near(160, 220, 0xffffffUL));         /* the ring at 90 degrees */
    CHECK(Near(260, 120, 0xffffffUL));         /* at 0: the closing edge */
    CHECK(Near(60, 120, 0xffffffUL));          /* at 180 */
    /* the chord from vertex 0 to 255, where a split polygon would close */
    CHECK_HEX(Px(177, 82), 0x000000UL);
    CHECK_HEX(Px(210, 101), 0x000000UL);
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_FILL);
}

int main(void)
{
    vram = (ULONG *) calloc(1, VRAM_SIZE);
    memset(&core, 0, sizeof(core));
    test_clear_and_triangle();
    test_depth_and_cull();
    test_textures();
    test_alpha_depth();
    test_present();
    test_present_bands();
    test_ss_present();
    test_locked_pixels();
    test_tri_scene();
    test_tex_scene();
    test_dump();
    test_polygon_mode();
    test_texgen_linear();
    test_who_divides();
    Core_Free(&core);
    free(vram);
    return tk_done("test_sim");
}
