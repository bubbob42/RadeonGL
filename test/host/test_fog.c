/*
 * test_fog.c -- the fog's registers go out as one group (src/core/fogfinal.c,
 * 2026-12-27; the rule: fogrule.h). The simulator draws no fog: what counts
 * here is the stream; that the card shows it right GLFogSw has measured.
 *
 *   switch     glEnable and glDisable(GL_FOG) between draws, the block's own
 *              PP_CNTL ahead of the group, the values the state's
 *   color      a new colour, the fog staying on; the end, the mode, the line
 *              width bring no group
 *   clear      the clear's own PP_CNTL has the group too, though none of these
 *              was ever lost, and the draw behind it
 *   frame      behind a present, a rebase, another context's turn
 *   untouched  a program without fog: no PP_FOG_COLOR at all, PP_MISC and
 *              PP_CNTL only where they always were; a clear adds nothing
 *   others     the alpha test's PP_MISC, smooth lines' and textures' PP_CNTL
 *              bits, sprites, elements, a lock
 *   program    a vertex program, with and without a fog coordinate; a fragment
 *              shader, whose image owns bits of PP_CNTL
 *   random     all of it at random; with no_shadow, which forgets PP_CNTL ahead
 *              of a colour's group, only that nothing forgotten is sent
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
#include "r2check.h"
#include "fshader.h"
#include "fogrule.h"
#include "vp_transform.h"
#include "vpt_fogcoord.h"

#define W_          320
#define H_          240
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define SCREEN_GPU  0x00300000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00200000UL
#define VRAM_SIZE   0x01000000UL

#define FOG         FOGRULE_ENABLE
#define SPEC        (3UL << 25)         /* PP_FOG_COLOR: FOG_USE_SPEC_ALPHA */

static ULONG stream[400000];
static ULONG *vram;
static struct Core core;
static struct R2Cs cs;
static struct CoreVProg prog;
static struct FogRuleState rule;
static struct R2ChkState chk;

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; return 0; }

static void Fresh(void)
{
    struct CoreTarget t;
    struct CoreEnv e;

    VProg_Free(&core);
    Core31_Free(&core);
    Core_Free(&core);
    memset(&core, 0, sizeof(core));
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
    memset(&rule, 0, sizeof(rule));
    R2Chk_Reset(&chk);
}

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

static void Draw(ULONG mode)
{
    ULONG i;

    if (Prep(mode))
        return;
    Core_Begin(&core, mode);
    for (i = 0; i < 4; i++)
        Core_Vertex3f(&core, (i & 1) ? 0.5f : -0.5f, (i & 2) ? 0.5f : -0.5f, 0.0f);
    Core_End(&core);
    Sprite_Post(&core);
    Core31_Post(&core);
}

static void Quad(void) { Draw(GL_TRIANGLE_STRIP); }
static void Fog(ULONG on) { Core_Enable(&core, GL_FOG, on); }

static void Colour(float r, float g, float b)
{
    float v[4];

    v[0] = r; v[1] = g; v[2] = b; v[3] = 1.0f;
    Core_Fogfv(&core, GL_FOG_COLOR, v, 4);
}

static void Clear(void)
{
    VProg_Quiet(&core, 1);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    VProg_Quiet(&core, 0);
}

static void Present(void)
{
    struct CoreScreen scr;

    scr.gpu = SCREEN_GPU;
    scr.pitch = W_;
    scr.format = R_COLOR_FORMAT_RGB565;
    scr.width = W_;
    scr.height = H_;
    VProg_Quiet(&core, 1);
    Core_Present(&core, &scr, 0, 0);
    VProg_Quiet(&core, 0);
}

/* The stream so far on the rule's and the checker's card, then empty. The
 * writes to the three registers since the last call, in their order:
 * M PP_MISC, F PP_FOG_COLOR, C PP_CNTL without and E with the fog, D a draw */
static char order[4000];
static ULONG last_misc, last_color, last_cntl;

static ULONG Run(void)
{
    struct R2ChkCfg cfg;
    struct R2ChkError err;
    ULONG n, at, h, r, k, cnt, v, o, bad;
    LONG e;

    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(cs.error, R2_OK);
    n = (ULONG) (cs.ptr - stream);
    for (at = o = 0; at < n && o < sizeof(order) - 1; )
    {
        h = R2Cs_Swap32(stream[at]);
        cnt = ((h >> 16) & 0x3fffUL) + 1;
        if ((h >> 30) == 2)
        {
            at++;
            continue;
        }
        if ((h >> 30) == 3)
        {
            if (((h >> 8) & 0xff) >= 0x34 && ((h >> 8) & 0xff) <= 0x36)
                order[o++] = 'D';
            at += 1 + cnt;
            continue;
        }
        r = (h & 0x7fffUL) << 2;
        for (k = 0; k < cnt && !(h & 0x8000UL) && o < sizeof(order) - 1; k++)
        {
            v = R2Cs_Swap32(stream[at + 1 + k]);
            if (r + 4 * k == R_PP_MISC) { order[o++] = 'M'; last_misc = v; }
            if (r + 4 * k == R_PP_FOG_COLOR) { order[o++] = 'F'; last_color = v; }
            if (r + 4 * k == R_PP_CNTL) { order[o++] = (v & FOG) ? 'E' : 'C'; last_cntl = v; }
        }
        at += 1 + cnt;
    }
    order[o] = 0;
    bad = FogRule(&rule, stream, n, cs.swap);
    CHECK_INT(rule.ones, 0);
    memset(&cfg, 0, sizeof(cfg));
    cfg.range[0].gpu = COLOR_GPU; cfg.range[0].size = W_ * H_ * 2; cfg.range[0].kinds = R2K_COLOR | R2K_TEXTURE;
    cfg.range[1].gpu = DEPTH_GPU; cfg.range[1].size = W_ * H_ * 2; cfg.range[1].kinds = R2K_DEPTH;
    cfg.range[2].gpu = TEX_GPU;   cfg.range[2].size = TEX_SIZE;
    cfg.range[2].kinds = R2K_TEXTURE | R2K_VERTEX | R2K_INDEX;
    cfg.range[3].gpu = SCREEN_GPU; cfg.range[3].size = W_ * H_ * 2; cfg.range[3].kinds = R2K_COLOR;
    cfg.nranges = 4;
    e = R2Chk_Run(&cfg, &chk, stream, n, 1, 0, &err);
    if (e != R2CE_OK)
        printf("  checker %s at %lu what 0x%lx value 0x%lx\n", R2Chk_ErrorName(e), (unsigned long) err.at,
               (unsigned long) err.what, (unsigned long) err.value);
    CHECK_INT(e, R2CE_OK);
    cs.ptr = stream;
    return bad;
}

#define ORDER(want) \
    do { tk_run++; if (strcmp(order, (want)) != 0) { tk_fail++; \
        printf("FAIL %s:%d: the order is %s, want %s\n", __FILE__, __LINE__, order, (want)); } } while (0)

/* --- the tests -------------------------------------------------------------------- */

static void test_switch(void)
{
    ULONG i;

    Fresh();
    Colour(0.0f, 0.0f, 1.0f);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("MMCD");                      /* the defaults', the alpha test's; no group */
    for (i = 0; i < 3; i++)
    {
        Fog(1);
        Quad();
        Quad();
        CHECK_INT(Run(), 0);
        ORDER("EMFEDD");
        CHECK_HEX(last_misc, core.alpha_ref == 0.0f ? 7UL << R_ALPHA_TEST_SHIFT : 0);
        CHECK_HEX(last_color, SPEC | 0x0000ffUL);
        CHECK_HEX(last_cntl & FOG, FOG);
        Fog(0);
        Quad();
        Quad();
        CHECK_INT(Run(), 0);
        ORDER("CMFCDD");
        CHECK_HEX(last_color, SPEC | 0x0000ffUL);
        CHECK_HEX(last_cntl & FOG, 0);
    }
    CHECK_INT(rule.changes, 6);
    CHECK_INT(rule.groups, 6);
    Fog(1);                             /* there and back without a draw: nothing to say */
    Fog(0);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("D");
    /* the light's and the matrices' parts of the block in between */
    Core_Enable(&core, GL_LIGHTING, 1);
    Core_Enable(&core, GL_LIGHT0, 1);
    Core_Translatef(&core, 0.1f, 0.0f, 0.0f);
    Fog(1);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("EMFED");
}

static void test_color(void)
{
    float v;

    Fresh();
    Colour(1.0f, 0.0f, 0.0f);
    Fog(1);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("MMEMFED");
    Colour(0.0f, 1.0f, 0.0f);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("MFED");
    CHECK_HEX(last_color, SPEC | 0x00ff00UL);
    CHECK_INT(rule.changes, 2);
    Colour(0.0f, 1.0f, 0.0f);           /* the same again */
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("D");
    v = 7.0f;
    Core_Fogfv(&core, GL_FOG_END, &v, 1);
    Quad();
    v = (float) GL_EXP2;
    Core_Fogfv(&core, GL_FOG_MODE, &v, 1);
    Quad();
    Core_LineWidth(&core, 3.0f);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("DDD");                       /* never lost: as before */
    Colour(0.0f, 0.0f, 1.0f);           /* the colour and the switch at once */
    Fog(0);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("CMFCD");
    Colour(1.0f, 1.0f, 1.0f);           /* while it is off: nothing */
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("D");
    Fog(1);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("EMFED");
    CHECK_HEX(last_color, SPEC | 0xffffffUL);
}

static void test_clear(void)
{
    Fresh();
    Colour(1.0f, 0.0f, 0.0f);
    Fog(1);
    Quad();
    CHECK_INT(Run(), 0);
    Clear();
    CHECK_INT(Run(), 0);
    ORDER("MFCD");
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("EMFED");
    CHECK_INT(rule.changes, 3);
    Clear();                            /* two in a row: the second has nothing to switch */
    Clear();
    Quad();
    CHECK_INT(Run(), 0);
    CHECK_INT(rule.changes, 5);
    Fog(0);                             /* switched off, then the clear, which sends the state first */
    Clear();
    CHECK_INT(Run(), 0);
    ORDER("CMFCCD");
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("CD");
    Fog(1);                             /* on, then the clear ahead of the first fogged draw */
    Clear();
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("EMFEMFCDEMFED");
}

static void test_frame(void)
{
    ULONG i;

    Fresh();
    Colour(1.0f, 0.0f, 0.0f);
    Fog(1);
    for (i = 0; i < 3; i++)
    {
        Quad();
        Present();
        CHECK_INT(Run(), 0);
    }
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("MMEMFED");
    Present();
    Fog(0);                             /* off right behind the present: the card may have it on */
    Quad();
    CHECK_INT(Run(), 0);
    CHECK(strstr(order, "CMFCD") != NULL);
    CHECK_HEX(last_color, SPEC | 0xff0000UL);
    Quad();
    Present();
    Quad();
    CHECK_INT(Run(), 0);
    CHECK(strchr(order, 'F') == NULL);  /* and from here on none */
    Fog(1);
    Quad();
    cs.ptr = stream;                    /* a dropped frame */
    memset(&rule, 0, sizeof(rule));
    Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("MMEMFED");
    Core_Forget(&core);                 /* another context's turn, which left no fog */
    memset(&rule, 0, sizeof(rule));
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("MMEMFED");
    Core_Forget(&core);                 /* ... which left fog of its own */
    Fog(0);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("MMCMFCD");
    CHECK_HEX(last_color, SPEC | 0xff0000UL);
}

/* No fog: what 0.76 sends. The three registers' writes are counted here; that
 * the whole streams are 0.76's, dword for dword, was compared over all the
 * host tests on 2026-12-27 */
static void test_untouched(void)
{
    ULONG i, n;
    float v;

    Fresh();
    Clear();
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("MMCCDCD");                   /* the block's, the clear's, the draw's */
    n = 0;
    for (i = 0; i < 4; i++)
    {
        Clear();
        Quad();
        Quad();
        if (i > 0)
            CHECK_INT((ULONG) (cs.ptr - stream), n);
        n = (ULONG) (cs.ptr - stream);
        CHECK_INT(Run(), 0);
        ORDER("CDCDD");
    }
    Present();
    CHECK_INT(Run(), 0);
    Clear();
    CHECK_INT(Run(), 0);
    ORDER("MMCCD");
    Colour(1.0f, 0.0f, 0.0f);           /* glFog, never enabled */
    v = 3.0f;
    Core_Fogfv(&core, GL_FOG_END, &v, 1);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("CD");
    CHECK_INT(rule.changes, 0);
    CHECK_INT(rule.groups, 0);
}

static void Texture(ULONG on)
{
    static UBYTE t[4 * 4 * 4];

    if (on)
    {
        memset(t, 255, sizeof(t));
        Core_BindTexture(&core, GL_TEXTURE_2D, 1);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
        Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    }
    Core_Enable(&core, GL_TEXTURE_2D, on);
}

static void test_others(void)
{
    static const float pos[12] = { -1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0 };
    static const UWORD idx[6] = { 0, 1, 2, 0, 2, 3 };
    ULONG misc;

    Fresh();
    Colour(1.0f, 0.0f, 0.0f);
    Core_AlphaFunc(&core, GL_GEQUAL, 0.5f);
    Core_Enable(&core, GL_ALPHA_TEST, 1);
    Texture(1);
    Quad();
    CHECK_INT(Run(), 0);
    misc = last_misc;
    CHECK(misc != 0 && (misc & 0xff) >= 127 && (misc & 0xff) <= 128);
    Fog(1);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("EMFED");
    CHECK_HEX(last_misc, misc);         /* the alpha test's */
    CHECK_HEX(last_cntl & (R_ALPHA_TEST_ENABLE | R_TEX_0_ENABLE), R_ALPHA_TEST_ENABLE | R_TEX_0_ENABLE);
    Core_AlphaFunc(&core, GL_LESS, 0.25f);  /* both at once */
    Fog(0);
    Texture(0);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("MCMFCD");
    CHECK(last_misc != misc);
    CHECK_HEX(last_misc & 0xff, 64);
    CHECK_HEX(last_cntl & (R_ALPHA_TEST_ENABLE | R_TEX_0_ENABLE), R_ALPHA_TEST_ENABLE);
    Core_Enable(&core, GL_ALPHA_TEST, 0);

    Core_LineSmooth(&core, 1);          /* smooth lines: a bit of PP_CNTL (extras.c) */
    Core_Enable(&core, GL_BLEND, 1);
    Core_LineWidth(&core, 2.0f);
    Draw(GL_LINES);
    CHECK_INT(Run(), 0);
    CHECK_HEX(last_cntl & R_ANTI_ALIAS_LINE, R_ANTI_ALIAS_LINE);
    Fog(1);
    Draw(GL_LINES);
    CHECK_INT(Run(), 0);
    CHECK_HEX(last_cntl & (FOG | R_ANTI_ALIAS_LINE), FOG | R_ANTI_ALIAS_LINE);
    Core_LineSmooth(&core, 0);
    Draw(GL_LINES);
    CHECK_INT(Run(), 0);
    CHECK_HEX(last_cntl & (FOG | R_ANTI_ALIAS_LINE), FOG);
    Core_Enable(&core, GL_BLEND, 0);

    /* sprites, their register beside the fog's */
    Texture(1);
    Core_PointSize(&core, 8.0f);
    Core_Enable(&core, GL_POINT_SPRITE_ARB, 1);
    Core_TexEnvi(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, 1);
    Draw(GL_POINTS);
    Fog(0);
    Draw(GL_POINTS);
    Colour(0.0f, 1.0f, 0.0f);
    Fog(1);
    Draw(GL_POINTS);
    Core_Enable(&core, GL_POINT_SPRITE_ARB, 0);
    Fog(0);
    Draw(GL_POINTS);
    CHECK_INT(Run(), 0);

    /* arrays, elements, a lock */
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Fog(1);
    CHECK_INT(Prep(GL_TRIANGLES), 0);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Fog(0);
    Core_DrawArrays(&core, GL_QUADS, 0, 4);
    Core_LockArrays(&core, 0, 4);
    Fog(1);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Fog(0);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    CHECK_INT(Run(), 0);
    CHECK_INT(rule.changes, rule.groups);
}

static void Program(const unsigned char *blob, ULONG size)
{
    const char *why;

    memset(&prog, 0, sizeof(prog));
    CHECK_INT(VProg_Load(&prog, blob, size, &why), 0);
    VProg_Bind(&core, &prog);
    VProg_Enable(&core, 1);
    CHECK_INT(VProg_Active(&core), 1);
}

static void Switches(void)
{
    ULONG i;

    for (i = 0; i < 3; i++)
    {
        Fog(1);
        Quad();
        Colour((float) i * 0.25f, 0.5f, 0.0f);
        Quad();
        Clear();
        Quad();
        Fog(0);
        Quad();
        CHECK_INT(Run(), 0);
        Present();
        CHECK_INT(Run(), 0);
    }
}

static struct CoreFShader fs;

static void Shader(void)
{
    struct CoreFSArg a[1];

    FShader_Init(&fs);
    CHECK_INT(FShader_Begin(&fs), 0);
    CHECK_INT(FShader_SampleMap(&fs, R2AFS_GL_REG_0_ATI, GL_TEXTURE0_ARB, R2AFS_GL_SWIZZLE_STR_ATI), 0);
    a[0].index = R2AFS_GL_REG_0_ATI;
    a[0].rep = GL_NONE;
    a[0].mod = 0;
    CHECK_INT(FShader_ColorOp(&fs, R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, GL_NONE, 0, 1, a), 0);
    CHECK_INT(FShader_End(&fs), 0);
    CHECK(VProg_State(&core) != NULL);
    VProg_FsBind(&core, &fs);
    VProg_FsEnable(&core, 1);
}

static void test_program(void)
{
    ULONG plain;

    Fresh();
    Program(vp_transform, sizeof(vp_transform));
    Switches();
    Fresh();
    Program(vpt_fogcoord, sizeof(vpt_fogcoord));
    Switches();
    VProg_Enable(&core, 0);             /* the program goes and the fog comes */
    Fog(1);
    Quad();
    VProg_Enable(&core, 1);
    Fog(0);
    Quad();
    CHECK_INT(Run(), 0);

    Fresh();
    Texture(1);
    Quad();
    CHECK_INT(Run(), 0);
    plain = last_cntl;
    Shader();
    Quad();
    CHECK_INT(Run(), 0);
    CHECK_HEX(last_cntl, core.hw_ppcntl);
    CHECK_HEX(last_cntl & FOG, 0);
    plain = last_cntl;
    Fog(1);
    Quad();
    CHECK_INT(Run(), 0);
    CHECK_HEX(last_cntl, plain | FOG);  /* the image's bits, whatever wrote it last */
    Colour(0.0f, 0.0f, 1.0f);
    Quad();
    CHECK_INT(Run(), 0);
    CHECK_HEX(last_cntl, plain | FOG);
    Quad();
    CHECK_INT(Run(), 0);
    ORDER("D");
    Switches();
    Quad();
    CHECK_INT(Run(), 0);
    CHECK_HEX(last_cntl, plain);
    VProg_FsBind(&core, NULL);
    VProg_FsEnable(&core, 0);
    Fog(1);
    Quad();
    CHECK_INT(Run(), 0);
}

static ULONG rnd;
static ULONG Rand(ULONG n) { rnd = (rnd * 1103515245UL + 12345UL) & 0xffffffffUL; return (rnd >> 16) % n; }

static void test_random(void)
{
    ULONG run, i, bad;

    for (run = 0; run < 8; run++)
    {
        Fresh();
        core.no_shadow = run & 1;
        rnd = run + 1;
        for (i = 0; i < 3000; i++)
        {
            switch (Rand(12))
            {
                case 0: case 1: Fog(Rand(2)); break;
                case 2: Colour((float) Rand(4) / 4.0f, (float) Rand(2), 0.5f); break;
                case 3: Core_Enable(&core, GL_ALPHA_TEST, Rand(2)); break;
                case 4: Core_AlphaFunc(&core, GL_GREATER, (float) Rand(5) / 5.0f); break;
                case 5: Texture(Rand(2)); break;
                case 6: if (Rand(4) == 0) Clear(); break;
                case 7: if (Rand(12) == 0) Present(); break;
                case 8: Core_Enable(&core, GL_LIGHTING, Rand(2)); break;
                case 9: Core_LineWidth(&core, (float) (1 + Rand(3))); Draw(GL_LINES); break;
                default: Quad(); break;
            }
            if (cs.ptr > stream + 300000)
            {
                bad = Run();
                CHECK(bad == 0 || (run & 1));
            }
        }
        bad = Run();
        CHECK(bad == 0 || (run & 1));
        CHECK(rule.changes > 200);
        core.no_shadow = 0;
    }
}

int main(void)
{
    vram = (ULONG *) calloc(1, VRAM_SIZE);
    if (vram == NULL)
        return 1;
    test_switch();
    test_color();
    test_clear();
    test_frame();
    test_untouched();
    test_others();
    test_program();
    test_random();
    return tk_done("test_fog");
}
