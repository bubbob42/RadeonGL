/*
 * test_texswap.c -- textures swapped out to fast RAM (src/core/texswap.c,
 * branch vram-experimental; docs/concept-texture-memory-2026-12.md C).
 *
 * A heap with room for about 23 textures of 128 x 128, and 40 of them drawn
 * eight a frame in rotation, each a solid colour exact in RGB565, rendered
 * in r200sim: every quad must show its texture's colour.
 *
 *   rotation   40 textures through a heap for 23: swapped out and back,
 *              every frame's pictures right (a texture drawn this frame is
 *              never swapped out: its quad would show another colour)
 *   readback   no fast RAM for the copies: the swap-out reads the card back
 *   subimage   glTexSubImage2D into a swapped-out texture shows when it is
 *              back
 *   off        RadeonGLSwap=0: no copies, the textures past the heap get
 *              GL_OUT_OF_MEMORY (0.60's way)
 *   delete     deleting every texture frees every copy
 *
 * PPMs go to build/host/swap-*.ppm.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include "core.h"
#include "r200reg.h"
#include "r200sim.h"

#define W_          320
#define H_          240
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00180000UL    /* 1.5 MB: the 512 KB stream, ~1 MB for textures, no upload cache */
#define VRAM_SIZE   0x01000000UL
#define NTEX        40
#define TS          128             /* a texture's side */
#define PER_FRAME   8

static ULONG stream[400000];
static ULONG *vram;
static struct Core core;
static struct R2Cs cs;
static struct Sim sim;
static ULONG sim_at;
static ULONG names[NTEX];
static UBYTE texels[TS * TS * 3];
static ULONG refuse_bytes;          /* HostAlloc refuses a block of this size (the copies) */
static long live_bytes;             /* allocated through the env and not freed yet */
static ULONG fitted;                /* textures on the card when the heap first ran short */

static APTR HostAlloc(APTR env, ULONG size)
{
    APTR p;

    (void) env;
    if (refuse_bytes != 0 && size == refuse_bytes)
        return NULL;
    p = calloc(1, size);
    if (p != NULL)
        live_bytes += (long) size;
    return p;
}
static void HostFree(APTR env, APTR mem, ULONG size)
{
    (void) env;
    live_bytes -= (long) size;
    free(mem);
}

/* the GPU idle: the simulator runs the commands so far (a swap-in may
 * overwrite memory a texture of an earlier frame had) */
static LONG HostIdle(APTR env)
{
    ULONG n;

    (void) env;
    n = (ULONG) (cs.ptr - stream);
    if (n > sim_at)
    {
        Sim_Run(&sim, stream + sim_at, n - sim_at);
        sim_at = n;
    }
    return 0;
}

static void Fresh(ULONG swap_off)
{
    struct CoreTarget t;
    struct CoreEnv e;

    Core_Free(&core);
    memset(&core, 0, sizeof(core));
    memset(vram, 0, VRAM_SIZE);
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, 1);
    Sim_Init(&sim, vram, 0, VRAM_SIZE, 1, 1);
    sim_at = 0;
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
    core.swap_off = swap_off;
    Core_Viewport(&core, 0, 0, W_, H_);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Ortho(&core, 0.0, (double) W_, 0.0, (double) H_, -1.0, 1.0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
}

/* texture k's colour, exact in RGB565 (R, B multiples of 8, G of 4) */
static void Colour(ULONG k, ULONG *r, ULONG *g, ULONG *b)
{
    *r = ((k * 37 + 11) & 31) << 3;
    *g = ((k * 23 + 5) & 63) << 2;
    *b = ((k * 13 + 29) & 31) << 3;
}

static UWORD C565(ULONG k)
{
    ULONG r, g, b;

    Colour(k, &r, &g, &b);
    return (UWORD) (((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static void Fill(ULONG k)
{
    ULONG i, r, g, b;

    Colour(k, &r, &g, &b);
    for (i = 0; i < TS * TS; i++)
    {
        texels[i * 3 + 0] = (UBYTE) r;
        texels[i * 3 + 1] = (UBYTE) g;
        texels[i * 3 + 2] = (UBYTE) b;
    }
}

/* every texture made and uploaded; the GL errors counted */
static ULONG MakeAll(void)
{
    ULONG k, errs;

    Core_GenTextures(&core, NTEX, names);
    errs = 0;
    for (k = 0; k < NTEX; k++)
    {
        Core_BindTexture(&core, GL_TEXTURE_2D, names[k]);
        Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        Fill(k);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, TS, TS, 0, GL_RGB, GL_UNSIGNED_BYTE, texels);
        if (Core_GetError(&core) != GL_NO_ERROR)
            errs++;
        if (core.stat_swap_out == 0)
            fitted = k + 1;
    }
    return errs;
}

static void Quad(ULONG slot, ULONG k)
{
    float x, y;

    x = 8.0f + (float) (slot % 8) * 38.0f;
    y = 8.0f + (float) (slot / 8) * 38.0f;
    Core_BindTexture(&core, GL_TEXTURE_2D, names[k]);
    Core_Begin(&core, GL_QUADS);
    Core_TexCoord2f(&core, 0.0f, 0.0f); Core_Vertex3f(&core, x, y, 0.0f);
    Core_TexCoord2f(&core, 1.0f, 0.0f); Core_Vertex3f(&core, x + 30.0f, y, 0.0f);
    Core_TexCoord2f(&core, 1.0f, 1.0f); Core_Vertex3f(&core, x + 30.0f, y + 30.0f, 0.0f);
    Core_TexCoord2f(&core, 0.0f, 1.0f); Core_Vertex3f(&core, x, y + 30.0f, 0.0f);
    Core_End(&core);
}

/* the colour at a slot's centre as RGB565, through the simulator (its
 * framebuffer's byte order is its own: test_vprog's Px reads it so too) */
static UWORD At(ULONG slot)
{
    ULONG x, y, v;

    x = 8 + (slot % 8) * 38 + 15;
    y = 8 + (slot / 8) * 38 + 15;
    v = Sim_Pixel(&sim, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, x, H_ - 1 - y);
    return (UWORD) ((((v >> 16) & 0xff) >> 3 << 11) | (((v >> 8) & 0xff) >> 2 << 5) | ((v & 0xff) >> 3));
}

/* a frame: eight quads, then the GPU idle (the simulator runs), its
 * pictures checked; the number of quads that showed the wrong colour */
static ULONG recoloured = 0xffffffffUL;    /* this texture shows recoloured_as's colour */
static ULONG recoloured_as;

static ULONG Frame(ULONG f, ULONG expect_k_offset, const char *name)
{
    ULONG j, k, bad;
    char path[64];

    Core_ClearColor(&core, 0.0f, 0.0f, 0.0f, 0.0f);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT);
    for (j = 0; j < PER_FRAME; j++)
    {
        k = (f * PER_FRAME + j) % NTEX;
        Quad(j, k);
    }
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    HostIdle(NULL);
    bad = 0;
    for (j = 0; j < PER_FRAME; j++)
    {
        k = (f * PER_FRAME + j + expect_k_offset) % NTEX;
        if (k == recoloured)
            k = recoloured_as;
        if (At(j) != C565(k))
        {
            if (bad == 0)
                printf("  %s frame %lu: quad %lu shows 0x%04x, texture %lu is 0x%04x\n", name,
                       (unsigned long) f, (unsigned long) j, At(j), (unsigned long) k, C565(k));
            bad++;
        }
    }
    snprintf(path, sizeof(path), "build/host/swap-%s-%lu.ppm", name, (unsigned long) f);
    Sim_WritePPM(&sim, path, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, W_, H_);
    Core_GpuIdle(&core);            /* the frame drawn: a new epoch */
    return bad;
}

static void TestRotation(void)
{
    ULONG f, bad;

    refuse_bytes = 0;
    Fresh(0);
    CHECK_INT(MakeAll(), 0);                    /* 40 fit, swapping as they come */
    CHECK_INT(core.swap_armed, 1);
    CHECK(core.stat_swap_out > 0);
    bad = 0;
    for (f = 0; f < 10; f++)                    /* every texture twice */
        bad += Frame(f, 0, "rot");
    CHECK_INT(bad, 0);
    CHECK(core.stat_swap_in >= NTEX / 2);
    /* copies after pressure: the textures that fitted before the heap first
     * ran short had none and were read back as they went -- each at most
     * once (the copy read back stays); every texture has one now */
    CHECK(core.stat_swap_back > 0);
    CHECK(core.stat_swap_back <= fitted);
    for (f = 0; f < NTEX; f++)
        CHECK(core.tex[names[f]]->shadow != NULL);
}

/* while every texture fits nothing is copied (Upload's 0.60 path) and
 * nothing is armed; the pictures right */
static void TestNoPressure(void)
{
    ULONG k, bad;

    refuse_bytes = 0;
    Fresh(0);
    Core_GenTextures(&core, PER_FRAME, names);
    for (k = 0; k < PER_FRAME; k++)
    {
        Core_BindTexture(&core, GL_TEXTURE_2D, names[k]);
        Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        Fill(k);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, TS, TS, 0, GL_RGB, GL_UNSIGNED_BYTE, texels);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    }
    Fill(3);                                    /* a sub-image too: no copy either */
    Core_BindTexture(&core, GL_TEXTURE_2D, names[2]);
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 0, TS, TS, GL_RGB, GL_UNSIGNED_BYTE, texels);
    CHECK_INT(core.swap_armed, 0);
    CHECK_INT(core.stat_shadow_bytes, 0);
    CHECK_INT(core.stat_swap_out, 0);
    recoloured = 2;
    recoloured_as = 3;
    bad = Frame(0, 0, "fits");
    recoloured = 0xffffffffUL;
    CHECK_INT(bad, 0);
}

static void TestReadback(void)
{
    ULONG f, bad;

    /* the textures on the card lose their copies (as if fast RAM had had
     * no room for them): swapping one out must read the card back */
    struct CoreTex *t;
    ULONG k;

    refuse_bytes = 0;
    Fresh(0);
    CHECK_INT(MakeAll(), 0);
    for (k = 0; k < NTEX; k++)
    {
        t = core.tex[names[k]];
        if (t->gpu != 0)
            Core_TexShadowFree(&core, t);
    }
    bad = 0;
    for (f = 0; f < 10; f++)
        bad += Frame(f, 0, "back");
    CHECK_INT(bad, 0);
    CHECK(core.stat_swap_back > 0);             /* read back from the card */
    refuse_bytes = 0;
}

static void TestSubImage(void)
{
    struct CoreTex *t;
    ULONG k, i, bad;

    refuse_bytes = 0;
    Fresh(0);
    CHECK_INT(MakeAll(), 0);
    /* a texture that is out now: its colour changed to texture k+1's */
    t = NULL;
    for (k = 0; k < NTEX; k++)
        if (core.tex[names[k]]->out)
        {
            t = core.tex[names[k]];
            break;
        }
    CHECK(t != NULL);
    if (t == NULL)
        return;
    /* bind it would bring it back: change it through the core's own
     * SubImage with it bound -- swapped out again afterwards, then drawn */
    Fill((k + 1) % NTEX);
    Core_BindTexture(&core, GL_TEXTURE_2D, names[k]);
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 0, TS, TS, GL_RGB, GL_UNSIGNED_BYTE, texels);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    /* the rotation twice: k goes out and comes back with its new colour */
    recoloured = k;
    recoloured_as = (k + 1) % NTEX;
    bad = 0;
    for (i = 0; i < 10; i++)
        bad += Frame(i, 0, "sub-rot");
    CHECK_INT(bad, 0);
    recoloured = 0xffffffffUL;
    CHECK(core.tex[names[k]]->out || core.tex[names[k]]->gpu != 0);
    /* now draw k alone: the changed colour */
    Core_ClearColor(&core, 0.0f, 0.0f, 0.0f, 0.0f);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT);
    Quad(0, k);
    HostIdle(NULL);
    bad = (At(0) != C565((k + 1) % NTEX));
    CHECK_INT(bad, 0);
    Core_GpuIdle(&core);
}

static void TestOff(void)
{
    ULONG errs;

    refuse_bytes = 0;
    Fresh(1);
    errs = MakeAll();
    CHECK(errs > 0);                            /* past the heap: GL_OUT_OF_MEMORY */
    CHECK_INT(core.stat_swap_out, 0);
    CHECK_INT(core.stat_shadow_bytes, 0);
}

static void TestDelete(void)
{
    refuse_bytes = 0;
    Fresh(0);
    CHECK_INT(MakeAll(), 0);
    CHECK(core.stat_shadow_bytes > 0);
    Core_DeleteTextures(&core, NTEX, names);
    CHECK_INT(core.stat_shadow_bytes, 0);
    CHECK_INT(core.heap.used, core.stream_size);  /* only the stream left */
}

/* the context goes with its textures' fast-RAM copies (2026-12-04: Core_Free
 * freed the CoreTex structs but not their copies -- ~6 MB a GLQuake run on
 * Hamiller, chip RAM gone after seven runs) */
static void TestFreeAll(void)
{
    refuse_bytes = 0;
    Fresh(0);
    CHECK_INT(MakeAll(), 0);
    CHECK(core.stat_shadow_bytes > 0);
    Core_Free(&core);
    CHECK_INT(live_bytes, 0);
    memset(&core, 0, sizeof(core));
}

int main(void)
{
    vram = (ULONG *) calloc(1, VRAM_SIZE);
    if (vram == NULL)
        return 2;
    TestNoPressure();
    TestRotation();
    TestReadback();
    TestSubImage();
    TestOff();
    TestDelete();
    TestFreeAll();
    Core_Free(&core);
    CHECK_INT(live_bytes, 0);
    free(vram);
    return tk_done("test_texswap");
}
