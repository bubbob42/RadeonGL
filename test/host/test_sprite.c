/*
 * test_sprite.c -- point sprites and a vertex program's point size
 * (src/core/sprite.c, 2026-12-26), driven as lib/rgl31.c's V31_Prep and
 * V31_Post drive it: the registers it writes, and the picture r200sim makes
 * of them. What the simulator takes for granted about the chip is written
 * above its Point (from Mesa and ATI's driver): the card decides, GLSprite
 * (glsmoke/glsprite.c) asks it the same questions.
 *
 *   corners     the texture stretched over the point: s to the right, t down
 *   pixels      exactly the pixels of a square around the vertex, sizes 1..200
 *   units       two units, one replaced
 *   toggle      sprites off with GL_COORD_REPLACE_ARB still on, in one frame
 *   nocoords    a sprite without any glTexCoord; texcoord arrays overridden
 *   w           a vertex with w != 1; the triangle after it keeps perspective
 *   idle        no record, no dirty bit, no register for a redundant reset
 *   errors      wrong enums, calls inside glBegin / glEnd
 *   shared      fog, line width and point size beside the sprite register
 *   progsize    result.pointsize: four sizes in one draw, the enable off, a
 *               program without it, the fixed function, a program going
 *   twice       the program's sizes doubled for a 2 x 2 back buffer
 *   polymode    glPolygonMode(GL_POINT)'s points are sprites
 *   rebase      the buffer gone in the middle of a draw
 *   wait        RE_CNTL is written on an idle engine behind blended pixels
 *   shader      a fragment shader's sample, a cube map's RE_CNTL bits
 *   project     a texture matrix with a q row on a replaced unit and beside it
 *
 * PPMs go to build/host/sprite-*.ppm.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "sprite.h"
#include "r200reg.h"
#include "r2pvs.h"
#include "r2check.h"
#include "fshader.h"
#include "r200sim.h"
#include "vp_sprite.h"
#include "vp_transform.h"
#include "vp_vplsize.h"

#define W_          320
#define H_          240
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00200000UL
#define VRAM_SIZE   0x01000000UL

#define PS_BASE     (R_PS_SE_SEL_STATE | R_PS_MULT_CONST)
#define GEN(u)      (1UL << (R_PS_GEN_TEX_0_SHIFT + (u)))
#define RE_NORMAL   (R_PERSPECTIVE_ENABLE | R_SCISSOR_ENABLE)

static ULONG stream[200000];
static ULONG *vram;
static struct Core core;
static struct R2Cs cs;
static struct Sim sim;
static struct CoreVProg prog, prog2;
static ULONG told;

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; return 0; }
static void Told(struct Core *c) { (void) c; told++; }

static void Fresh(void)
{
    struct CoreTarget t;
    struct CoreEnv e;

    VProg_Free(&core);
    Core31_Free(&core);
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
    /* one unit a pixel, y up */
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Ortho(&core, 0.0, (double) W_, 0.0, (double) H_, -1.0, 1.0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Enable(&core, GL_DITHER, 0);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    told = 0;
}

/* lib/rgl31.c's V31_Prep and V31_Post, and the VP group's own hook */
static ULONG Prep(ULONG mode)
{
    if (Sprite_Active(&core) || Core31_Active(&core))
    {
        Sprite_Sync(&core);
        (void) Core31_Prep(&core);
        Sprite_Points(&core, mode);
    }
    return VProg_Enabled(&core) ? VProg_Prepare(&core) : 0;
}

static void Post(void)
{
    Sprite_Post(&core);
    Core31_Post(&core);
}

/* a register's last value in the stream, and how often it was written */
static ULONG writes;
static ULONG LastReg(ULONG reg)
{
    ULONG at, h, r, cnt, k, n, v;

    n = (ULONG) (cs.ptr - stream);
    v = 0xdeadbeefUL;
    writes = 0;
    for (at = 0; at < n; )
    {
        h = cs.swap ? R2Cs_Swap32(stream[at]) : stream[at];
        if ((h >> 30) == 2)
        {
            at++;
            continue;
        }
        cnt = ((h >> 16) & 0x3fffUL) + 1;
        if ((h >> 30) == 0)
        {
            r = (h & 0x7fffUL) << 2;
            for (k = 0; k < cnt; k++)
                if ((h & 0x8000UL) ? r == reg : r + 4 * k == reg)
                {
                    v = cs.swap ? R2Cs_Swap32(stream[at + 1 + k]) : stream[at + 1 + k];
                    writes++;
                }
        }
        at += 1 + cnt;
    }
    return v;
}

static void Render(const char *name)
{
    struct R2ChkCfg cfg;
    struct R2ChkState st;
    struct R2ChkError err;
    char path[128];
    ULONG n;
    LONG e;

    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(cs.error, R2_OK);
    n = (ULONG) (cs.ptr - stream);
    memset(vram + COLOR_GPU / 4, 0, W_ * H_ * 2);
    memset(vram + DEPTH_GPU / 4, 0, W_ * H_ * 2);
    Sim_Init(&sim, vram, 0, VRAM_SIZE, 1, 1);
    Sim_Run(&sim, stream, n);
    snprintf(path, sizeof(path), "build/host/sprite-%s.ppm", name);
    Sim_WritePPM(&sim, path, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, W_, H_);
    CHECK_INT(sim.unsupported, 0);
    CHECK_INT(sim.pvs_errors, 0);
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
}

/* the back buffer at GL coordinates: a letter for the colour */
static char Px(LONG x, LONG y)
{
    ULONG v;
    ULONG i;
    static const struct { ULONG rgb; char c; } name[] = {
        { 0x000000, '.' }, { 0xf80000, 'r' }, { 0x00fc00, 'g' }, { 0x0000f8, 'b' }, { 0xf8fcf8, 'w' },
        { 0xf8fc00, 'y' }, { 0x00fcf8, 'c' }, { 0xf800f8, 'm' }
    };

    if (x < 0 || y < 0 || x >= W_ || y >= H_)
        return '!';
    v = Sim_Pixel(&sim, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, (ULONG) x, (ULONG) (H_ - 1 - y)) & 0xf8fcf8UL;
    for (i = 0; i < sizeof(name) / sizeof(name[0]); i++)
        if (v == name[i].rgb)
            return name[i].c;
    return '?';
}

/* how many pixels differ from: the square [x0, x0 + n) x [y0, y0 + n), its
 * upper left, upper right, lower left and lower right quarters q[0..3], and
 * '.' for two pixels around it */
static ULONG Square(LONG x0, LONG y0, LONG n, const char *q)
{
    LONG x, y;
    ULONG bad;
    char want;

    bad = 0;
    for (y = y0 - 2; y < y0 + n + 2; y++)
        for (x = x0 - 2; x < x0 + n + 2; x++)
        {
            if (x < 0 || y < 0 || x >= W_ || y >= H_)
                continue;
            if (x < x0 || y < y0 || x >= x0 + n || y >= y0 + n)
                want = '.';
            else
                want = q[(2 * (y - y0) + 1 > n ? 0 : 2) + (2 * (x - x0) + 1 >= n ? 1 : 0)];
            if (Px(x, y) != want)
                bad++;
        }
    return bad;
}

/* An image of quarters: first row first (t = 0): r g / b w, or y c / m g */
static void Quarters(ULONG name, int second)
{
    static const UBYTE a[2][4][3] = {
        { { 255, 0, 0 }, { 0, 255, 0 }, { 0, 0, 255 }, { 255, 255, 255 } },
        { { 255, 255, 0 }, { 0, 255, 255 }, { 255, 0, 255 }, { 0, 255, 0 } }
    };
    UBYTE t[16 * 16 * 4];
    ULONG i, k;

    for (i = 0; i < 256; i++)
    {
        k = ((i >> 4) >= 8 ? 2 : 0) + ((i & 15) >= 8 ? 1 : 0);
        t[i * 4 + 0] = a[second][k][0];
        t[i * 4 + 1] = a[second][k][1];
        t[i * 4 + 2] = a[second][k][2];
        t[i * 4 + 3] = 255;
    }
    Core_BindTexture(&core, GL_TEXTURE_2D, name);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 3, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
}

static void Sprites(ULONG on, ULONG replace)
{
    Core_Enable(&core, GL_POINT_SPRITE_ARB, on);
    Core_TexEnvi(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, (LONG) replace);
}

/* a point whose own coordinates lie in the white (or green) quarter */
static void Point(float x, float y, float size)
{
    Core_PointSize(&core, size);
    if (Prep(GL_POINTS))
        return;
    Core_Begin(&core, GL_POINTS);
    Core_Color4ub(&core, 255, 255, 255, 255);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 0.75f, 0.75f);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + 1, 0.75f, 0.75f);
    Core_Vertex3f(&core, x, y, 0.0f);
    Core_End(&core);
    Post();
}

/* --- the tests ---------------------------------------------------------------- */

static void test_corners(void)
{
    Fresh();
    Quarters(1, 0);
    Point(50.0f, 100.0f, 32.0f);                    /* sprites off: as 0.76 */
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE);
    CHECK_HEX(LastReg(R_RE_CNTL), RE_NORMAL);
    CHECK_INT(told, 0);
    Core_Enable(&core, GL_POINT_SPRITE_ARB, 1);
    Point(150.0f, 100.0f, 32.0f);                   /* on, nothing replaced */
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE);
    CHECK_HEX(LastReg(R_RE_CNTL), RE_NORMAL);
    Core_TexEnvi(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, 1);
    CHECK(told > 0);
    Point(250.0f, 100.0f, 32.0f);
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE | GEN(0));
    CHECK_HEX(LastReg(R_RE_CNTL), RE_NORMAL);       /* back after the draw ... */
    CHECK_INT(writes, 3);                           /* ... the defaults', off, on */
    Render("corners");
    CHECK_INT(Square(34, 84, 32, "wwww"), 0);
    CHECK_INT(Square(134, 84, 32, "wwww"), 0);
    CHECK_INT(Square(234, 84, 32, "rgbw"), 0);      /* the image's first row on top */
    /* the check can fail: what 0.76 draws of a sprite (the first point),
     * and a sprite upside down */
    CHECK(Square(34, 84, 32, "rgbw") > 700);
    CHECK(Square(234, 84, 32, "bwrg") > 700);
}

/* GL 1.4 3.3.1: the pixels whose centres are inside the square around the
 * vertex. An even size at a whole coordinate, an odd one at a half */
static void test_pixels(void)
{
    static const LONG size[] = { 1, 2, 3, 5, 9, 32, 64, 65, 128, 200 };
    ULONG i, sp;
    float c;

    for (sp = 0; sp < 2; sp++)
        for (i = 0; i < sizeof(size) / sizeof(size[0]); i++)
        {
            Fresh();
            Quarters(1, 0);
            Sprites(sp, 1);
            c = (size[i] & 1) ? 0.5f : 0.0f;
            Point(120.0f + c, 110.0f + c, (float) size[i]);
            CHECK_HEX(LastReg(R_RE_POINTSIZE), ((ULONG) size[i] * 16) | (2047UL * 16UL << 16));
            Render("pixels");
            CHECK_INT(Square(120 - size[i] / 2, 110 - size[i] / 2, size[i], sp ? "rgbw" : "wwww"), 0);
        }
}

static void test_units(void)
{
    Fresh();
    Quarters(1, 0);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + 1);
    Quarters(2, 1);                                 /* GL_REPLACE: unit 1 alone is seen */
    Core_Enable(&core, GL_POINT_SPRITE_ARB, 1);
    Core_TexEnvi(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, 1);
    Point(50.0f, 100.0f, 32.0f);
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE | GEN(1));
    Core_TexEnvi(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, 0);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_TexEnvi(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, 1);
    Point(150.0f, 100.0f, 32.0f);                   /* unit 1's own coordinates: its last quarter */
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE | GEN(0));
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + 1);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Point(250.0f, 100.0f, 32.0f);                   /* unit 0 seen, replaced */
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE | GEN(0));
    /* a replaced unit without a texture: no bit for it, and back with it */
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Point(50.0f, 200.0f, 16.0f);
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Point(150.0f, 200.0f, 16.0f);
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE | GEN(0));
    Render("units");
    CHECK_INT(Square(34, 84, 32, "ycmg"), 0);
    CHECK_INT(Square(134, 84, 32, "gggg"), 0);
    CHECK_INT(Square(234, 84, 32, "rgbw"), 0);
    CHECK_INT(Square(42, 192, 16, "wwww"), 0);
    CHECK_INT(Square(142, 192, 16, "rgbw"), 0);
    CHECK(Square(134, 84, 32, "ycmg") > 700);       /* can fail */
}

static void test_toggle(void)
{
    ULONG i;

    Fresh();
    Quarters(1, 0);
    Sprites(1, 1);
    for (i = 0; i < 4; i++)
    {
        Core_Enable(&core, GL_POINT_SPRITE_ARB, !(i & 1));  /* GL_COORD_REPLACE_ARB stays */
        Point(40.0f + 60.0f * (float) i, 100.0f, 32.0f);
        CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), (i & 1) ? PS_BASE : PS_BASE | GEN(0));
    }
    Render("toggle");
    for (i = 0; i < 4; i++)
        CHECK_INT(Square(24 + 60 * (LONG) i, 84, 32, (i & 1) ? "wwww" : "rgbw"), 0);
    CHECK_INT(Sprite_Active(&core), 0);
}

/* no glTexCoord at all; a texcoord array of the replaced unit; elements */
static void test_nocoords(void)
{
    static const float pos[4][2] = { { 40.0f, 60.0f }, { 100.0f, 60.0f }, { 160.0f, 60.0f }, { 220.0f, 60.0f } };
    static const float st[4][2] = { { 0.75f, 0.75f }, { 0.25f, 0.25f }, { 0.75f, 0.25f }, { 0.25f, 0.75f } };
    static const UWORD idx[2] = { 3, 0 };
    ULONG i;

    Fresh();
    Quarters(1, 0);
    Sprites(1, 1);
    Core_PointSize(&core, 32.0f);
    CHECK_INT(Prep(GL_POINTS), 0);
    Core_Begin(&core, GL_POINTS);
    Core_Vertex3f(&core, 40.0f, 200.0f, 0.0f);
    Core_End(&core);
    Post();
    CHECK_HEX(LastReg(R_SE_VTX_FMT_1), 2UL);                /* the set is in the vertex, */
    CHECK_HEX(LastReg(R_SE_TCL_OUTPUT_VTX_FMT_1), 2UL);     /* the rasteriser has its input */

    Core_VertexPointer(&core, 2, GL_FLOAT, 0, pos);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    CHECK_INT(Prep(GL_POINTS), 0);
    Core_DrawArrays(&core, GL_POINTS, 1, 2);                /* no texcoord array */
    Post();
    Core_TexCoordPointer(&core, 2, GL_FLOAT, 0, st);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    CHECK_INT(Prep(GL_POINTS), 0);
    Core_DrawElements(&core, GL_POINTS, 2, GL_UNSIGNED_SHORT, idx);     /* overridden */
    Post();
    Core_Enable(&core, GL_POINT_SPRITE_ARB, 0);
    Core_Translatef(&core, 0.0f, 60.0f, 0.0f);
    CHECK_INT(Prep(GL_POINTS), 0);
    Core_DrawArrays(&core, GL_POINTS, 0, 4);                /* off: the array's */
    Post();
    Render("nocoords");
    CHECK_INT(Square(24, 184, 32, "rgbw"), 0);
    for (i = 0; i < 4; i++)
        CHECK_INT(Square((LONG) pos[i][0] - 16, 44, 32, "rgbw"), 0);
    CHECK_INT(Square(24, 104, 32, "wwww"), 0);
    CHECK_INT(Square(84, 104, 32, "rrrr"), 0);
    CHECK_INT(Square(144, 104, 32, "gggg"), 0);
    CHECK_INT(Square(204, 104, 32, "bbbb"), 0);
}

/* Fresh's pixel coordinates with every clip coordinate times w */
static void OrthoW(float w)
{
    float m[16];

    memset(m, 0, sizeof(m));
    m[0] = 2.0f / (float) W_ * w;
    m[5] = 2.0f / (float) H_ * w;
    m[10] = -w;
    m[12] = m[13] = -w;
    m[15] = w;
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadMatrixf(&core, m);
    Core_MatrixMode(&core, GL_MODELVIEW);
}

/* A slanted textured triangle in the lower part of the picture: right only
 * with the perspective on */
static void Slant(void)
{
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Frustum(&core, -1.0, 1.0, -0.75, 0.75, 1.0, 20.0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    CHECK_INT(Prep(GL_TRIANGLES), 0);
    Core_Begin(&core, GL_TRIANGLES);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 0.0f, 0.0f); Core_Vertex3f(&core, -2.0f, -1.8f, -3.0f);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 1.0f, 0.0f); Core_Vertex3f(&core, 6.0f, -5.4f, -8.0f);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 0.0f, 1.0f); Core_Vertex3f(&core, 0.0f, -1.0f, -5.0f);
    Core_End(&core);
    Post();
}

static void test_w(void)
{
    static UWORD ref[W_ * 100];
    const UWORD *fb = (const UWORD *) (vram + COLOR_GPU / 4) + W_ * (H_ - 100);
    ULONG i, d, lit, persp;

    Fresh();
    Quarters(1, 0);
    Slant();
    Render("w-ref");
    memcpy(ref, fb, sizeof(ref));
    for (persp = 0; persp < 2; persp++)
    {
        Fresh();
        Quarters(1, 0);
        Sprites(1, 1);
        Core_PointSize(&core, 32.0f);
        OrthoW(5.0f);
        CHECK_INT(Prep(GL_POINTS), 0);
        CHECK_HEX(LastReg(R_RE_CNTL), R_SCISSOR_ENABLE);
        if (persp)
            Sprite_Post(&core);                     /* the control: perspective left on */
        Core_Begin(&core, GL_POINTS);
        Core_Vertex3f(&core, 100.0f, 160.0f, 0.0f);
        Core_End(&core);
        Post();
        Slant();
        Render(persp ? "w-control" : "w");
        CHECK_HEX(LastReg(R_RE_CNTL), RE_NORMAL);
        if (persp)
            CHECK(Square(84, 144, 32, "rgbw") > 100);
        else
            CHECK_INT(Square(84, 144, 32, "rgbw"), 0);
        for (i = d = lit = 0; i < W_ * 100; i++)
        {
            d += fb[i] != ref[i];
            lit += fb[i] != 0;
        }
        CHECK_INT(d, 0);
        CHECK(lit > 2000);
    }
}

static void test_idle(void)
{
    ULONG i, d, n, u;

    Fresh();
    Quarters(1, 0);
    Point(50.0f, 100.0f, 4.0f);
    d = core.dirty;
    n = (ULONG) (cs.ptr - stream);
    for (i = 0; i < 300; i++)
    {
        for (u = 0; u < 4; u++)
        {
            Core_ActiveTexture(&core, GL_TEXTURE0_ARB + u);
            Core_TexEnvi(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, 0);
        }
        Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
        Core_Enable(&core, GL_POINT_SPRITE_ARB, 0);
        Core_Enable(&core, GL_VERTEX_PROGRAM_POINT_SIZE_ARB, 0);
    }
    CHECK(Core31_Sprite(&core, 0) == NULL);         /* no record */
    CHECK_HEX(core.dirty, d);
    CHECK_INT((ULONG) (cs.ptr - stream), n);
    CHECK_INT(told, 0);
    /* and the same once it was used */
    Sprites(1, 1);
    Point(90.0f, 100.0f, 4.0f);
    Core_Enable(&core, GL_POINT_SPRITE_ARB, 0);
    CHECK(core.dirty & D_FOG);
    Point(130.0f, 100.0f, 4.0f);
    (void) LastReg(R_SE_TCL_POINT_SPRITE_CNTL);
    u = writes;
    d = core.dirty;
    told = 0;
    for (i = 0; i < 300; i++)
    {
        Core_TexEnvi(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, 0);  /* once a change: nobody sees it */
        Core_Enable(&core, GL_POINT_SPRITE_ARB, 0);
    }
    CHECK_HEX(core.dirty, d);
    CHECK_INT(told, 0);
    Point(170.0f, 100.0f, 4.0f);
    (void) LastReg(R_SE_TCL_POINT_SPRITE_CNTL);
    CHECK_INT(writes, u);
    /* set twice the same: nothing either */
    Sprites(1, 1);
    Point(210.0f, 100.0f, 4.0f);
    d = core.dirty;
    Sprites(1, 1);
    CHECK_HEX(core.dirty, d);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void test_errors(void)
{
    static const float one[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    static const float none[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

    Fresh();
    CHECK_INT(Core_IsEnabled(&core, GL_POINT_SPRITE_ARB), 0);
    CHECK_INT(Core_IsEnabled(&core, GL_VERTEX_PROGRAM_POINT_SIZE_ARB), 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Core_TexEnvi(&core, GL_POINT_SPRITE_ARB, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_ENUM);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_COORD_REPLACE_ARB, 1);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_ENUM);
    Core_TexEnvi(&core, 0x1234, GL_COORD_REPLACE_ARB, 1);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_ENUM);
    Core_TexEnvfv(&core, GL_POINT_SPRITE_ARB, GL_TEXTURE_ENV_COLOR, one);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_ENUM);
    Core_Enable(&core, GL_COORD_REPLACE_ARB, 1);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_ENUM);
    CHECK(Core31_Sprite(&core, 0) == NULL);
    Core_TexEnvfv(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, one);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(Core31_Sprite(&core, 0)->replace, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + 5);
    Core_TexEnvfv(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, one);
    CHECK_INT(Core31_Sprite(&core, 0)->replace, 0x21);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_TexEnvfv(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, none);
    CHECK_INT(Core31_Sprite(&core, 0)->replace, 0x20);
    Core_Enable(&core, GL_POINT_SPRITE_ARB, 1);
    CHECK_INT(Core_IsEnabled(&core, GL_POINT_SPRITE_ARB), 1);
    CHECK_INT(Core_IsEnabled(&core, GL_VERTEX_PROGRAM_POINT_SIZE_ARB), 0);
    Core_Begin(&core, GL_POINTS);
    Core_Enable(&core, GL_POINT_SPRITE_ARB, 0);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_OPERATION);
    Core_TexEnvi(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, 1);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_OPERATION);
    Core_End(&core);
    CHECK_INT(Core_IsEnabled(&core, GL_POINT_SPRITE_ARB), 1);
    CHECK_INT(Core31_Sprite(&core, 0)->replace, 0x20);
    Core_Enable(&core, GL_VERTEX_PROGRAM_POINT_SIZE_ARB, 1);
    CHECK_INT(Core_IsEnabled(&core, GL_VERTEX_PROGRAM_POINT_SIZE_ARB), 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* fog.c writes the register beside the line width */
static void test_shared(void)
{
    ULONG n;

    Fresh();
    Quarters(1, 0);
    Sprites(1, 1);
    Point(50.0f, 100.0f, 16.0f);
    (void) LastReg(R_SE_TCL_POINT_SPRITE_CNTL);
    n = writes;
    Core_LineWidth(&core, 5.0f);
    Core_Enable(&core, GL_FOG, 1);
    Point(110.0f, 100.0f, 16.0f);
    CHECK_HEX(LastReg(R_SE_LINE_WIDTH), 80);
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE | GEN(0));
    CHECK_INT(writes, n);                           /* the line width alone does not repeat it */
    Core_Enable(&core, GL_FOG, 0);
    Point(170.0f, 100.0f, 8.0f);
    CHECK_HEX(LastReg(R_RE_POINTSIZE) & 0xffffUL, 128);
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE | GEN(0));
    Core_Enable(&core, GL_POINT_SPRITE_ARB, 0);
    Point(230.0f, 100.0f, 8.0f);
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE);
    CHECK_HEX(LastReg(R_SE_LINE_WIDTH), 80);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void Load(struct CoreVProg *p, const unsigned char *blob, ULONG size)
{
    const char *why;

    memset(p, 0, sizeof(*p));
    CHECK_INT(VProg_Load(p, blob, size, &why), 0);
}

/* shaders/vp/sprite.vp: a point of alpha * local[0].x pixels */
static void Program(float scale)
{
    float k[4];

    Load(&prog, vp_sprite, sizeof(vp_sprite));
    k[0] = scale;
    k[1] = k[2] = k[3] = 0.0f;
    VProg_Local(&prog, 0, k);
    VProg_Bind(&core, &prog);
    VProg_Enable(&core, 1);
    CHECK_INT(VProg_Active(&core), 1);
}

/* 4, 8, 16 and 32 pixels in one draw, in alpha */
static void Four(float y)
{
    ULONG i;

    if (Prep(GL_POINTS))
        return;
    Core_Begin(&core, GL_POINTS);
    Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 0.75f, 0.75f);
    for (i = 0; i < 4; i++)
    {
        Core_Color4ub(&core, 255, 255, 255, 4UL << i);
        Core_Vertex3f(&core, 40.0f + 60.0f * (float) i, y, 0.0f);
    }
    Core_End(&core);
    Post();
}

static ULONG FourBad(LONG y, LONG s0, LONG s1, LONG s2, LONG s3, const char *q)
{
    return Square(40 - s0 / 2, y - s0 / 2, s0, q) + Square(100 - s1 / 2, y - s1 / 2, s1, q)
         + Square(160 - s2 / 2, y - s2 / 2, s2, q) + Square(220 - s3 / 2, y - s3 / 2, s3, q);
}

static void test_progsize(void)
{
    Fresh();
    Quarters(1, 0);
    Core_PointSize(&core, 10.0f);
    Program(255.0f);
    Core_Enable(&core, GL_VERTEX_PROGRAM_POINT_SIZE_ARB, 1);
    CHECK(told > 0);
    Four(40.0f);
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), R_PS_MULT_CONST);
    CHECK(LastReg(R_SE_TCL_OUTPUT_VTX_FMT_0) & R_VTX_POINT_SIZE);
    CHECK(LastReg(R_SE_TCL_OUTPUT_VTX_COMP_SEL) & R_OUTPUT_PT_SIZE);
    Sprites(1, 1);
    Four(90.0f);                                            /* and the texture over each */
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), R_PS_MULT_CONST | GEN(0));
    Core_Enable(&core, GL_VERTEX_PROGRAM_POINT_SIZE_ARB, 0);
    Four(140.0f);                                           /* the enable off: glPointSize */
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE | GEN(0));
    CHECK(!(LastReg(R_SE_TCL_OUTPUT_VTX_FMT_0) & R_VTX_POINT_SIZE));
    Render("progsize");
    CHECK_INT(FourBad(40, 4, 8, 16, 32, "wwww"), 0);
    CHECK_INT(FourBad(90, 4, 8, 16, 32, "rgbw"), 0);
    CHECK_INT(FourBad(140, 10, 10, 10, 10, "rgbw"), 0);
    CHECK(FourBad(140, 4, 8, 16, 32, "rgbw") > 500);        /* can fail: 0.76 draws that */

    /* a program without result.pointsize, the fixed function, a program
     * that goes while the enable stays: glPointSize's */
    Fresh();
    Quarters(1, 0);
    Core_PointSize(&core, 10.0f);
    Core_Enable(&core, GL_VERTEX_PROGRAM_POINT_SIZE_ARB, 1);
    Four(40.0f);
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE);
    CHECK(!(LastReg(R_SE_TCL_OUTPUT_VTX_FMT_0) & R_VTX_POINT_SIZE));
    Load(&prog2, vp_transform, sizeof(vp_transform));
    VProg_Bind(&core, &prog2);
    VProg_Enable(&core, 1);
    Four(90.0f);
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE);
    CHECK(!(LastReg(R_SE_TCL_OUTPUT_VTX_FMT_0) & R_VTX_POINT_SIZE));
    Program(255.0f);
    Four(140.0f);
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), R_PS_MULT_CONST);
    VProg_Enable(&core, 0);
    Four(190.0f);
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE);
    CHECK(!(LastReg(R_SE_TCL_OUTPUT_VTX_FMT_0) & R_VTX_POINT_SIZE));
    CHECK(!(LastReg(R_SE_TCL_OUTPUT_VTX_COMP_SEL) & R_OUTPUT_PT_SIZE));
    Render("progsize2");
    CHECK_INT(FourBad(40, 10, 10, 10, 10, "wwww"), 0);
    CHECK_INT(FourBad(90, 10, 10, 10, 10, "wwww"), 0);
    CHECK_INT(FourBad(140, 4, 8, 16, 32, "wwww"), 0);
    CHECK_INT(FourBad(190, 10, 10, 10, 10, "wwww"), 0);

    /* triangles under a program with a size, and a clear behind it */
    Fresh();
    Quarters(1, 0);
    Program(255.0f);
    Core_Enable(&core, GL_VERTEX_PROGRAM_POINT_SIZE_ARB, 1);
    Four(40.0f);
    VProg_Quiet(&core, 1);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    VProg_Quiet(&core, 0);
    CHECK_INT(Prep(GL_TRIANGLES), 0);
    Core_Begin(&core, GL_TRIANGLES);
    Core_Color4ub(&core, 255, 255, 255, 255);
    Core_Vertex3f(&core, 10.0f, 200.0f, 0.0f);
    Core_Vertex3f(&core, 60.0f, 200.0f, 0.0f);
    Core_Vertex3f(&core, 10.0f, 230.0f, 0.0f);
    Core_End(&core);
    Post();
    Four(140.0f);
    Render("progsize3");
    CHECK_INT(FourBad(140, 4, 8, 16, 32, "wwww"), 0);
    CHECK_INT(Px(20, 205), 'w');
    CHECK_INT(Px(40, 40), '.');
}

static void test_twice(void)
{
    ULONG n, i, uploads;

    Fresh();
    Quarters(1, 0);
    Core_PointSize(&core, 20.0f);
    Program(255.0f);
    n = prog.ninstr;
    Core_Enable(&core, GL_VERTEX_PROGRAM_POINT_SIZE_ARB, 1);
    Core31_Sprite(&core, 0)->twice = 1;             /* lib/rgl31.c's SpriteTell */
    Four(50.0f);
    CHECK_INT(prog.ninstr, n + 1);
    CHECK_INT(prog.ntemps, 1);
    uploads = core.vp->stat_uploads;
    Four(130.0f);
    CHECK_INT(prog.ninstr, n + 1);                  /* once */
    CHECK_INT(core.vp->stat_uploads, uploads);
    Render("twice");
    CHECK_INT(FourBad(50, 8, 16, 32, 64, "wwww"), 0);
    CHECK_INT(FourBad(130, 8, 16, 32, 64, "wwww"), 0);
    /* loaded again: treated again */
    {
        const char *why;

        CHECK_INT(VProg_Load(&prog, vp_sprite, sizeof(vp_sprite), &why), 0);
        CHECK_INT(prog.ninstr, n);
        VProg_Update(&core, core.vp, 1);
    }
    Four(200.0f);
    CHECK_INT(prog.ninstr, n + 1);
    Render("twice2");
    CHECK_INT(FourBad(200, 8, 16, 32, 64, "wwww"), 0);
    /* no instruction to spare: the program's own sizes */
    Fresh();
    Quarters(1, 0);
    Program(255.0f);
    for (i = prog.ninstr; i < VP_MAX_INST; i++)
        memcpy(&prog.instr[i * 4], &prog.instr[(prog.ninstr - 1) * 4], 16);
    prog.ninstr = VP_MAX_INST;
    Core_Enable(&core, GL_VERTEX_PROGRAM_POINT_SIZE_ARB, 1);
    Core31_Sprite(&core, 0)->twice = 1;
    Four(50.0f);
    CHECK_INT(prog.ninstr, VP_MAX_INST);
    Render("twice3");
    CHECK_INT(FourBad(50, 4, 8, 16, 32, "wwww"), 0);
    /* a large program (vplarge.c, 2026-12-27): 127 instructions leave room
     * for the one, loaded with one more they do not */
    for (i = 0; i < 2; i++)
    {
        const char *why;

        Fresh();
        Quarters(1, 0);
        Program(255.0f);
        CHECK_INT(VProgL_Load(&core, &prog, vp_vplsize, sizeof(vp_vplsize), &why), 0);
        CHECK_INT(prog.ninstr, 127);
        CHECK(prog.lg != NULL && prog.lg->instr != prog.instr);
        if (i == 1)
        {
            memcpy(&prog.lg->instr[127 * 4], &prog.lg->instr[126 * 4], 16);
            prog.ninstr = 128;
        }
        VProg_Bind(&core, &prog);
        Core_Enable(&core, GL_VERTEX_PROGRAM_POINT_SIZE_ARB, 1);
        Core31_Sprite(&core, 0)->twice = 1;
        Four(50.0f);
        CHECK_INT(prog.ninstr, 128);
        Render(i == 0 ? "twice-large" : "twice-large2");
        CHECK_INT(i == 0 ? FourBad(50, 8, 16, 32, 64, "wwww") : FourBad(50, 4, 8, 16, 32, "wwww"), 0);
        CHECK_INT(VProgL_Load(&core, &prog, vp_sprite, sizeof(vp_sprite), &why), 0);   /* its memory */
    }
}

static void test_polymode(void)
{
    ULONG cull;

    for (cull = 0; cull < 2; cull++)
    {
        Fresh();
        Quarters(1, 0);
        Sprites(1, 1);
        Core_PointSize(&core, 16.0f);
        Core_PolygonModeX(&core, cull ? GL_FRONT : GL_FRONT_AND_BACK, GL_POINT);
        if (cull)
            Core_Enable(&core, GL_CULL_FACE, 1);
        CHECK_INT(Prep(GL_TRIANGLES), 0);
        CHECK_HEX(LastReg(R_RE_CNTL), R_SCISSOR_ENABLE);
        Core_BeginX(&core, GL_TRIANGLES);
        Core_Vertex3f(&core, 40.0f, 40.0f, 0.0f);
        Core_Vertex3f(&core, 140.0f, 40.0f, 0.0f);
        Core_Vertex3f(&core, 90.0f, 140.0f, 0.0f);
        Core_EndX(&core);
        Post();
        CHECK_HEX(LastReg(R_RE_CNTL), RE_NORMAL);
        Render("polymode");
        CHECK_INT(Square(32, 32, 16, "rgbw"), 0);
        CHECK_INT(Square(132, 32, 16, "rgbw"), 0);
        CHECK_INT(Square(82, 132, 16, "rgbw"), 0);
    }
    /* front points, back filled: the perspective stays */
    Fresh();
    Sprites(1, 1);
    Quarters(1, 0);
    Core_PolygonModeX(&core, GL_FRONT, GL_POINT);
    CHECK_INT(Prep(GL_TRIANGLES), 0);
    CHECK_HEX(LastReg(R_RE_CNTL), RE_NORMAL);
    Post();
}

/* the command buffer full in the middle of glBegin .. glEnd: the owner gives
 * a new one and Core_Rebase asks for the whole state again */
static ULONG needs;
static LONG Need(struct R2Cs *b, ULONG ndw)
{
    (void) ndw;
    needs++;
    b->ptr = stream;
    b->end = stream + sizeof(stream) / 4;
    Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
    return R2_OK;
}

static void test_rebase(void)
{
    ULONG i, k;

    Fresh();
    Quarters(1, 0);
    Sprites(1, 1);
    Core_PointSize(&core, 8.0f);
    OrthoW(3.0f);
    cs.need = Need;
    needs = 0;
    CHECK_INT(Prep(GL_POINTS), 0);
    CHECK_HEX(LastReg(R_RE_CNTL), R_SCISSOR_ENABLE);
    Core_Begin(&core, GL_POINTS);
    for (i = 0; i < 2000 && needs == 0; i++)
    {
        if (i == 0)
            cs.end = cs.ptr + 8 * (CORE_IMMD_VERTS + 4);    /* room for this packet, not for the next */
        k = i % 100;
        Core_Vertex3f(&core, 20.0f + 12.0f * (float) (k % 20), 20.0f + 12.0f * (float) (k / 20), 0.0f);
    }
    for (k = 0; k < 100; k++)
        Core_Vertex3f(&core, 20.0f + 12.0f * (float) (k % 20), 20.0f + 12.0f * (float) (k / 20), 0.0f);
    CHECK(needs > 0);
    Core_End(&core);
    CHECK_HEX(LastReg(R_RE_CNTL), R_SCISSOR_ENABLE);    /* the new buffer's defaults overruled */
    CHECK_HEX(LastReg(R_SE_TCL_POINT_SPRITE_CNTL), PS_BASE | GEN(0));
    Post();
    CHECK_HEX(LastReg(R_RE_CNTL), RE_NORMAL);
    Render("rebase");
    CHECK_INT(Square(28, 16, 8, "rgbw"), 0);
    CHECK_INT(Square(100, 40, 8, "rgbw"), 0);
}

/* the dwords before the n-th write of RE_CNTL, counted from the end */
static ULONG WaitBefore(ULONG n)
{
    ULONG at, h, cnt, prev, end, k;
    ULONG was[16], m;

    end = (ULONG) (cs.ptr - stream);
    prev = m = 0;
    for (k = 0; k < 16; k++)
        was[k] = 0;
    for (at = 0; at < end; )
    {
        h = cs.swap ? R2Cs_Swap32(stream[at]) : stream[at];
        cnt = ((h >> 30) == 2) ? 0 : ((h >> 16) & 0x3fffUL) + 1;
        if ((h >> 30) == 0 && ((h & 0x7fffUL) << 2) == R_RE_CNTL)
            was[m++ & 15] = prev;
        prev = ((h >> 30) == 0 && ((h & 0x7fffUL) << 2) == R_WAIT_UNTIL) ? 1UL : 0UL;
        at += 1 + cnt;
    }
    return was[(m - 1 - n) & 15];
}

static void test_wait(void)
{
    Fresh();
    Quarters(1, 0);
    Sprites(1, 1);
    Point(50.0f, 100.0f, 8.0f);
    CHECK_INT(WaitBefore(1), 0);                    /* opaque: no wait */
    CHECK_INT(WaitBefore(0), 0);
    Core_BlendFunc(&core, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    Core_Enable(&core, GL_BLEND, 1);
    Point(90.0f, 100.0f, 8.0f);
    CHECK_INT(WaitBefore(1), 1);
    CHECK_INT(WaitBefore(0), 1);
    Core_Enable(&core, GL_BLEND, 0);
    Core_Enable(&core, GL_ALPHA_TEST, 1);
    Point(130.0f, 100.0f, 8.0f);
    CHECK_INT(WaitBefore(1), 1);
    CHECK_INT(WaitBefore(0), 1);
    Render("wait");
}

static void test_shader(void)
{
    static struct CoreFShader fs;
    UBYTE face[4 * 4 * 4];
    ULONG f;

    /* a fragment shader that samples unit 0 with its own coordinates */
    Fresh();
    Quarters(1, 0);
    FShader_Init(&fs);
    CHECK_INT(FShader_Begin(&fs), 0);
    CHECK_INT(FShader_SampleMap(&fs, R2AFS_GL_REG_0_ATI, GL_TEXTURE0_ARB, R2AFS_GL_SWIZZLE_STR_ATI), 0);
    {
        struct CoreFSArg a[1];

        a[0].index = R2AFS_GL_REG_0_ATI;
        a[0].rep = GL_NONE;
        a[0].mod = 0;
        CHECK_INT(FShader_ColorOp(&fs, R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, GL_NONE, 0, 1, a), 0);
    }
    CHECK_INT(FShader_End(&fs), 0);
    CHECK(VProg_State(&core) != NULL);
    VProg_FsBind(&core, &fs);
    VProg_FsEnable(&core, 1);
    Sprites(1, 1);
    Point(50.0f, 100.0f, 32.0f);
    CHECK_INT(LastReg(R_RE_CNTL) & R_PERSPECTIVE_ENABLE, R_PERSPECTIVE_ENABLE);
    Core_Enable(&core, GL_POINT_SPRITE_ARB, 0);
    Point(110.0f, 100.0f, 32.0f);
    Render("shader");
    CHECK_INT(Square(34, 84, 32, "rgbw"), 0);
    CHECK_INT(Square(94, 84, 32, "wwww"), 0);
    VProg_FsBind(&core, NULL);
    VProg_FsEnable(&core, 0);

    /* a cube map on unit 1: its STQ bit stays in both of RE_CNTL's values */
    Fresh();
    Quarters(1, 0);
    memset(face, 255, sizeof(face));
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + 1);
    Core_BindTexture(&core, GL_TEXTURE_CUBE_MAP, 7);
    for (f = 0; f < 6; f++)
        Core_TexImage2D(&core, GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, 3, 4, 4, 0, GL_RGBA,
                        GL_UNSIGNED_BYTE, face);
    Core_TexParameteri(&core, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_TEXTURE_CUBE_MAP, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Sprites(1, 1);
    CHECK_INT(Prep(GL_POINTS), 0);
    CHECK_HEX(LastReg(R_RE_CNTL), R_SCISSOR_ENABLE | (R_VTX_STQ0_D3D << 2));
    Core_Begin(&core, GL_POINTS);
    Core_Vertex3f(&core, 50.0f, 100.0f, 0.0f);
    Core_End(&core);
    Post();
    CHECK_HEX(LastReg(R_RE_CNTL), RE_NORMAL | (R_VTX_STQ0_D3D << 2));
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* (0.75, 0.75) over q' = 3: the first quarter; the matrix with a q row does
 * not touch the coordinates the rasteriser makes, and no q is asked for */
static void test_project(void)
{
    float m[16];
    ULONG i, u, kind;

    memset(m, 0, sizeof(m));
    m[0] = m[5] = m[10] = 1.0f;
    m[15] = 3.0f;
    for (u = 0; u < 2; u++)
    {
        Fresh();
        Quarters(1, 0);
        if (u)
        {
            Core_ActiveTexture(&core, GL_TEXTURE0_ARB + 1);
            Quarters(2, 1);                         /* unit 1 alone is seen */
        }
        Core_MatrixMode(&core, GL_TEXTURE);
        Core_LoadMatrixf(&core, m);
        Core_MatrixMode(&core, GL_MODELVIEW);
        kind = R_PP_TXFORMAT_X_0 + u * R_PP_TXUNIT_STRIDE;
        for (i = 0; i < 5; i++)
        {
            /* own coordinates, a sprite, a sprite, own ones, the other unit's a sprite */
            Core_ActiveTexture(&core, GL_TEXTURE0_ARB + u);
            Sprites(i == 1 || i == 2 || i == 4, i != 4);
            Core_ActiveTexture(&core, GL_TEXTURE0_ARB + (1 - u));
            Core_TexEnvi(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, i == 4);
            CHECK_INT(Prep(GL_POINTS), 0);
            if (i == 0)
                CHECK_INT(Core_Validate(&core), GL_NO_ERROR);
            CHECK_HEX(LastReg(kind) & R200_TEXCOORD_MASK, (i == 1 || i == 2) ? R200_TEXCOORD_NONPROJ : R200_TEXCOORD_PROJ);
            Point(30.0f + 60.0f * (float) i, 100.0f, 32.0f);
            CHECK_HEX(LastReg(kind) & R200_TEXCOORD_MASK, R200_TEXCOORD_PROJ);
            CHECK_HEX((LastReg(R_SE_TCL_OUTPUT_VTX_FMT_1) >> (3 * u)) & 7, 4);
        }
        Render("project");
        for (i = 0; i < 5; i++)
            CHECK_INT(Square(14 + 60 * (LONG) i, 84, 32, (i == 1 || i == 2) ? (u ? "ycmg" : "rgbw") : (u ? "yyyy" : "rrrr")), 0);
        /* the matrix changes while the draw's coordinates are the rasteriser's */
        Core_ActiveTexture(&core, GL_TEXTURE0_ARB + u);
        Sprites(1, 1);
        CHECK_INT(Prep(GL_POINTS), 0);
        Core_MatrixMode(&core, GL_TEXTURE);
        Core_LoadIdentity(&core);
        Core_MatrixMode(&core, GL_MODELVIEW);
        Point(30.0f, 200.0f, 32.0f);
        CHECK_HEX(LastReg(kind) & R200_TEXCOORD_MASK, R200_TEXCOORD_NONPROJ);
        CHECK_HEX((LastReg(R_SE_TCL_OUTPUT_VTX_FMT_1) >> (3 * u)) & 7, 2);
        Sprites(0, 1);
        Point(90.0f, 200.0f, 32.0f);
        CHECK_INT(core.q_aside, 0);
        Render("project");
        CHECK_INT(Square(14, 184, 32, u ? "ycmg" : "rgbw"), 0);
        CHECK_INT(Square(74, 184, 32, u ? "gggg" : "wwww"), 0);
        /* a glEnd without its Post, then a draw that is no point */
        Sprites(1, 1);
        Core_MatrixMode(&core, GL_TEXTURE);
        Core_LoadMatrixf(&core, m);
        Core_MatrixMode(&core, GL_MODELVIEW);
        CHECK_INT(Prep(GL_POINTS), 0);
        CHECK_HEX(LastReg(kind) & R200_TEXCOORD_MASK, R200_TEXCOORD_NONPROJ);
        CHECK_INT(Prep(GL_TRIANGLES), 0);
        CHECK_HEX(LastReg(kind) & R200_TEXCOORD_MASK, R200_TEXCOORD_PROJ);
    }
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

int main(void)
{
    vram = (ULONG *) malloc(VRAM_SIZE);
    if (vram == NULL)
        return 1;
    sprite_tell = Told;
    test_corners();
    test_pixels();
    test_units();
    test_toggle();
    test_nocoords();
    test_w();
    test_idle();
    test_errors();
    test_shared();
    test_progsize();
    test_twice();
    test_polymode();
    test_rebase();
    test_wait();
    test_shader();
    test_project();
    return tk_done("test_sprite");
}
