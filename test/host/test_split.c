/*
 * test_split.c -- big locked draws in pieces (src/core/arraysplit.c,
 * docs/concept-locked-split-2026-12.md).
 *
 * A grid of vertices across the viewport, drawn in every mode from one
 * lock: once with the whole stream (the range fits: DrawLocked draws it
 * whole -- the reference), once with the stream shrunk so it does not
 * (Core_DrawElementsSplit / Core_DrawArraysSplit draw it in pieces). Both
 * rendered in r200sim: the same pixels, smooth and flat; the pieces were
 * locked draws; the stream passes the checker.
 *
 *   modes      every mode by index list, smooth and GL_FLAT
 *   arrays     glDrawArrays' runs: lists, strips (even starts), fans
 *   wide       a fan wider than a piece: vertex by vertex, still right
 *   cache      the static hint: a second frame's pieces all cache hits
 *   big        70,000 vertices (past 16-bit indices): 32-bit pieces
 *   min        Core_SplitMin: the smallest lock that may not fit
 *
 * PPMs go to build/host/split-*.ppm.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include "core.h"
#include "r200reg.h"
#include "r2check.h"
#include "r200sim.h"

#define W_          320
#define H_          240
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00800000UL    /* room for the stream and a 4 MB upload cache */
#define VRAM_SIZE   0x01000000UL

#define GX 80                       /* the grid: GX x GY vertices */
#define GY 75
#define NV (GX * GY)

static ULONG stream[400000];
static ULONG *vram;
static struct Core core;
static struct R2Cs cs;
static struct Sim sim;
static UWORD ref[W_ * H_];
static float pos[NV * 3];
static float col[NV * 4];
static UWORD idx[200000];
static ULONG full_stream;

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
/* The stream wraps (array.c StreamWrap): on the card the GPU has drawn
 * everything so far before the stream is written again -- here the
 * simulator runs the commands so far, or a later piece's vertices would
 * overwrite an earlier one's before it is drawn */
static ULONG sim_at;                /* dwords of the command buffer the simulator ran */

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

static void Fresh(void)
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
    full_stream = core.stream_size;
    Core_Viewport(&core, 0, 0, W_, H_);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Ortho(&core, 0.0, (double) W_, 0.0, (double) H_, -1.0, 1.0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_ClearColor(&core, 0.0f, 0.0f, 0.0f, 0.0f);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
    Core_ColorPointer(&core, 4, GL_FLOAT, 0, col);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
}

/* the grid, a few pixels a cell, and colours that differ vertex to vertex */
static void Grid(void)
{
    ULONG i, x, y, h;

    for (i = 0; i < NV; i++)
    {
        x = i % GX;
        y = i / GX;
        pos[i * 3 + 0] = 4.0f + (float) x * 3.9f;
        pos[i * 3 + 1] = 4.0f + (float) y * 3.1f;
        pos[i * 3 + 2] = 0.0f;
        h = i * 2654435761UL;
        col[i * 4 + 0] = (float) ((h >> 8) & 255) / 255.0f;
        col[i * 4 + 1] = (float) ((h >> 16) & 255) / 255.0f;
        col[i * 4 + 2] = (float) ((h >> 24) & 255) / 255.0f;
        col[i * 4 + 3] = 1.0f;
    }
}

static ULONG Streamed(void)
{
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(cs.error, R2_OK);
    return (ULONG) (cs.ptr - stream);
}

static void Render(ULONG n, const char *name)
{
    char path[128];

    if (n > sim_at)
        Sim_Run(&sim, stream + sim_at, n - sim_at);
    sim_at = n;
    snprintf(path, sizeof(path), "build/host/split-%s.ppm", name);
    Sim_WritePPM(&sim, path, COLOR_GPU, W_, R_COLOR_FORMAT_RGB565, W_, H_);
    CHECK_INT(sim.unsupported, 0);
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
    cfg.range[2].gpu = TEX_GPU;   cfg.range[2].size = TEX_SIZE;    cfg.range[2].kinds = R2K_TEXTURE | R2K_VERTEX | R2K_INDEX;   /* textures, the stream (lib/rgl.c) */
    cfg.nranges = 3;
    R2Chk_Reset(&st);
    e = R2Chk_Run(&cfg, &st, stream, n, 1, 0, &err);
    if (e != R2CE_OK)
        printf("  %s: checker %s at %lu what 0x%lx value 0x%lx\n", name, R2Chk_ErrorName(e),
               (unsigned long) err.at, (unsigned long) err.what, (unsigned long) err.value);
    CHECK_INT(e, R2CE_OK);
}

static const UWORD *Fb(void)
{
    return (const UWORD *) (vram + COLOR_GPU / 4);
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

static ULONG Lit(void)
{
    const UWORD *fb = Fb();
    ULONG i, n = 0;

    for (i = 0; i < W_ * H_; i++)
        if (fb[i] != 0)
            n++;
    return n;
}

/* --- index lists over the grid ---------------------------------------------- */

static ULONG V(ULONG x, ULONG y) { return y * GX + x; }

static ULONG List(ULONG mode)
{
    ULONG n, x, y, yy, odd;

    n = 0;
    switch (mode)
    {
    case GL_POINTS:
        for (y = 0; y < GY; y++)
            for (x = 0; x < GX; x++)
                idx[n++] = (UWORD) V(x, y);
        break;
    case GL_LINES:
        for (y = 0; y < GY; y++)
            for (x = 0; x + 1 < GX; x += 2)
            {
                idx[n++] = (UWORD) V(x, y);
                idx[n++] = (UWORD) V(x + 1, y);
            }
        break;
    case GL_LINE_STRIP:
    case GL_LINE_LOOP:              /* a serpentine through the rows */
        for (y = 0; y < GY; y += 2)
        {
            for (x = 0; x < GX; x++)
                idx[n++] = (UWORD) V(x, y);
            if (y + 1 < GY)
                for (x = GX; x-- > 0; )
                    idx[n++] = (UWORD) V(x, y + 1);
        }
        break;
    case GL_TRIANGLES:
        for (y = 0; y + 1 < GY; y++)
            for (x = 0; x + 1 < GX; x++)
            {
                idx[n++] = (UWORD) V(x, y);
                idx[n++] = (UWORD) V(x + 1, y);
                idx[n++] = (UWORD) V(x + 1, y + 1);
                idx[n++] = (UWORD) V(x, y);
                idx[n++] = (UWORD) V(x + 1, y + 1);
                idx[n++] = (UWORD) V(x, y + 1);
            }
        break;
    case GL_TRIANGLE_STRIP:
        /* row pairs from the top down, joined by degenerate triangles
         * (last, last, first); every other row starts on an odd triangle,
         * its pairs swapped so it still faces front. Going down, a piece's
         * window widens at its lower row, whose vertices sit at odd places:
         * the pieces' natural ends are odd, and only the even-start rule
         * keeps their winding (mutation-checked: grain 1 culls whole pieces) */
        for (yy = 0; yy + 1 < GY; yy++)
        {
            y = GY - 2 - yy;
            if (yy != 0)
            {
                idx[n] = idx[n - 1];
                n++;
                idx[n] = idx[n - 1];
                n++;
                odd = (n + 1) & 1;  /* the row starts after this index */
                idx[n++] = (UWORD) (odd ? V(0, y) : V(0, y + 1));
            }
            odd = n & 1;
            for (x = 0; x < GX; x++)
            {
                idx[n++] = (UWORD) (odd ? V(x, y) : V(x, y + 1));
                idx[n++] = (UWORD) (odd ? V(x, y + 1) : V(x, y));
            }
        }
        break;
    case GL_QUADS:
        for (y = 0; y + 1 < GY; y++)
            for (x = 0; x + 1 < GX; x++)
            {
                idx[n++] = (UWORD) V(x, y);
                idx[n++] = (UWORD) V(x + 1, y);
                idx[n++] = (UWORD) V(x + 1, y + 1);
                idx[n++] = (UWORD) V(x, y + 1);
            }
        break;
    case GL_QUAD_STRIP:             /* the rows as one long strip, folded */
        for (y = 0; y + 1 < GY; y += 2)
            for (x = 0; x < GX; x++)
            {
                idx[n++] = (UWORD) V(((y / 2) & 1) ? GX - 1 - x : x, y);
                idx[n++] = (UWORD) V(((y / 2) & 1) ? GX - 1 - x : x, y + 1);
            }
        break;
    case GL_TRIANGLE_FAN:           /* around the grid's middle, one row as the rim */
    case GL_POLYGON:
        idx[n++] = (UWORD) V(GX / 2, GY - 1);
        for (x = 0; x < GX; x++)
            idx[n++] = (UWORD) V(x, 10);
        break;
    }
    return n;
}

static const char *Name(ULONG mode)
{
    static const char *names[] = { "points", "lines", "loop", "lstrip", "tris", "tstrip",
                                   "fan", "quads", "qstrip", "polygon" };
    return names[mode];
}

/* Draw `mode` from the whole grid's lock with the stream at `bytes`:
 * split = 1 through arraysplit.c, the stream shrunk */
static ULONG Draw(ULONG mode, ULONG n, ULONG flat, ULONG bytes, struct CoreSplit *sp)
{
    Fresh();
    Core_ShadeModel(&core, flat ? GL_FLAT : GL_SMOOTH);
    Core_Enable(&core, GL_CULL_FACE, 1);    /* a piece's winding must hold */
    Core_CullFace(&core, GL_BACK);
    core.stream_size = bytes;
    Core_LockArrays(&core, 0, NV);
    Core_DrawElementsSplit(&core, sp, mode, (LONG) n, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    core.stream_size = full_stream;
    return Streamed();
}

/* a stream too small for the whole lock, roomy enough for pieces of a few
 * rows */
#define SMALL_STREAM (96UL * 1024)

static void TestModes(void)
{
    static const ULONG modes[] = { GL_POINTS, GL_LINES, GL_LINE_STRIP, GL_LINE_LOOP,
                                   GL_TRIANGLES, GL_TRIANGLE_STRIP, GL_QUADS, GL_QUAD_STRIP };
    struct CoreSplit sp;
    ULONG m, n, s, flat, locks;
    char name[48];

    for (flat = 0; flat < 2; flat++)
        for (m = 0; m < sizeof(modes) / sizeof(modes[0]); m++)
        {
            n = List(modes[m]);
            /* the reference: the whole stream, the range fits */
            memset(&sp, 0, sizeof(sp));
            s = Draw(modes[m], n, flat, full_stream, &sp);
            CHECK_INT(sp.draws, modes[m] == GL_LINE_LOOP ? 1 : 0);
            snprintf(name, sizeof(name), "%s%s-ref", Name(modes[m]), flat ? "-flat" : "");
            Render(s, name);
            memcpy(ref, Fb(), sizeof(ref));
            CHECK(Lit() > 1000);
            /* in pieces */
            memset(&sp, 0, sizeof(sp));
            s = Draw(modes[m], n, flat, SMALL_STREAM, &sp);
            locks = core.stat_lock_draws;
            snprintf(name, sizeof(name), "%s%s-split", Name(modes[m]), flat ? "-flat" : "");
            Render(s, name);
            Checked(s, name);
            if (Diff() != 0)
                printf("  %s: %lu pixels differ (%lu pieces, %lu slow)\n", name,
                       (unsigned long) Diff(), (unsigned long) sp.pieces, (unsigned long) sp.slow);
            CHECK_INT(Diff(), 0);
            CHECK_INT(sp.draws, 1);
            CHECK(sp.pieces >= 2);
            /* a loop's closing line spans the whole grid: vertex by vertex */
            CHECK_INT(sp.slow, modes[m] == GL_LINE_LOOP ? 1 : 0);
            CHECK_INT(locks, sp.pieces);    /* every piece a locked draw */
            Core_SplitFree(&core, &sp);
        }
}

/* A fan or polygon whose every triangle reaches back to vertex 0: a piece
 * can only hold what lies near it; the rest goes vertex by vertex -- the
 * same picture either way */
static void TestWide(void)
{
    static const ULONG modes[] = { GL_TRIANGLE_FAN, GL_POLYGON };
    struct CoreSplit sp;
    ULONG m, n, s, flat;
    char name[48];

    for (flat = 0; flat < 2; flat++)
        for (m = 0; m < 2; m++)
        {
            n = List(modes[m]);
            memset(&sp, 0, sizeof(sp));
            s = Draw(modes[m], n, flat, full_stream, &sp);
            CHECK_INT(sp.draws, 0);
            snprintf(name, sizeof(name), "%s%s-ref", Name(modes[m]), flat ? "-flat" : "");
            Render(s, name);
            memcpy(ref, Fb(), sizeof(ref));
            CHECK(Lit() > 1000);
            memset(&sp, 0, sizeof(sp));
            s = Draw(modes[m], n, flat, 2048, &sp);     /* windows of 16 vertices */
            snprintf(name, sizeof(name), "%s%s-split", Name(modes[m]), flat ? "-flat" : "");
            Render(s, name);
            Checked(s, name);
            if (Diff() != 0)
                printf("  %s: %lu pixels differ (%lu pieces, %lu slow)\n", name,
                       (unsigned long) Diff(), (unsigned long) sp.pieces, (unsigned long) sp.slow);
            CHECK_INT(Diff(), 0);
            CHECK_INT(sp.draws, 1);
            CHECK(sp.slow > 0);
            Core_SplitFree(&core, &sp);
        }
}

/* glDrawArrays inside the lock: runs of whole primitives, over arrays
 * laid out from the index lists (vertex k = the list's k-th index) */
static float epos[40000 * 3];
static float ecol[40000 * 4];

static void TestArrays(void)
{
    static const ULONG modes[] = { GL_POINTS, GL_LINE_STRIP, GL_TRIANGLES, GL_TRIANGLE_STRIP,
                                   GL_QUADS, GL_QUAD_STRIP };
    struct CoreSplit sp;
    ULONG m, s, i, n, k;
    char name[48];

    for (m = 0; m < sizeof(modes) / sizeof(modes[0]); m++)
    {
        n = List(modes[m]);
        for (k = 0; k < n; k++)
        {
            memcpy(&epos[k * 3], &pos[idx[k] * 3], 3 * sizeof(float));
            memcpy(&ecol[k * 4], &col[idx[k] * 4], 4 * sizeof(float));
        }
        for (i = 0; i < 2; i++)
        {
            memset(&sp, 0, sizeof(sp));
            Fresh();
            Core_VertexPointer(&core, 3, GL_FLOAT, 0, epos);
            Core_ColorPointer(&core, 4, GL_FLOAT, 0, ecol);
            if (i == 0)
                Core_DrawArrays(&core, modes[m], 0, (LONG) n);  /* the reference: vertex by vertex */
            else
            {
                /* the whole run's need, less a quarter: it does not fit */
                core.stream_size = (n * 16 + n * 2) * 3 / 4;
                Core_LockArrays(&core, 0, (LONG) n);
                Core_DrawArraysSplit(&core, &sp, modes[m], 0, (LONG) n);
                Core_UnlockArrays(&core);
                core.stream_size = full_stream;
            }
            s = Streamed();
            snprintf(name, sizeof(name), "arrays-%s-%s", Name(modes[m]), i ? "split" : "ref");
            Render(s, name);
            if (i == 0)
            {
                memcpy(ref, Fb(), sizeof(ref));
                CHECK(Lit() > 500);
                CHECK_INT(sp.draws, 0);
            }
            else
            {
                Checked(s, name);
                if (Diff() != 0)
                    printf("  %s: %lu pixels differ (%lu pieces)\n", name,
                           (unsigned long) Diff(), (unsigned long) sp.pieces);
                CHECK_INT(Diff(), 0);
                CHECK_INT(sp.draws, 1);
                CHECK(sp.pieces >= 2);
                CHECK_INT(sp.slow, 0);
            }
            Core_SplitFree(&core, &sp);
        }
    }
}

/* Under GL_RGL_STATIC_ARRAYS_HINT a piece is the same block every frame:
 * the second frame's pieces are all upload-cache hits */
static void TestCache(void)
{
    struct CoreSplit sp;
    ULONG n, f, hits, misses;

    n = List(GL_TRIANGLES);
    memset(&sp, 0, sizeof(sp));
    Fresh();
    if (!core.ucache_on)
    {
        printf("  cache: no upload cache in this heap -- skipped\n");
        return;
    }
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    hits = misses = 0;
    for (f = 0; f < 2; f++)
    {
        hits = core.stat_uc_hits;
        misses = core.stat_uc_misses;
        core.stream_size = SMALL_STREAM;
        Core_LockArrays(&core, 0, NV);
        Core_DrawElementsSplit(&core, &sp, GL_TRIANGLES, (LONG) n, GL_UNSIGNED_SHORT, idx);
        Core_UnlockArrays(&core);
        core.stream_size = full_stream;
        Core_GpuIdle(&core);        /* the frame drawn: a new epoch */
    }
    CHECK(sp.pieces >= 4);
    CHECK_INT(core.stat_uc_misses - misses, 0);        /* the second frame */
    CHECK(core.stat_uc_hits - hits >= sp.pieces / 2);
    Core_SplitFree(&core, &sp);
}

/* 70,000 vertices: past 16-bit indices, the pieces go as 32-bit lists */
static void TestBig(void)
{
    static float bpos[70000 * 3];
    static float bcol[70000 * 4];
    struct CoreSplit sp;
    ULONG i, s;

    for (i = 0; i < 70000; i++)
    {
        bpos[i * 3 + 0] = 2.0f + (float) (i % 316);
        bpos[i * 3 + 1] = 2.0f + (float) ((i / 316) % 236);
        bpos[i * 3 + 2] = 0.0f;
        bcol[i * 4 + 0] = (float) (i & 255) / 255.0f;
        bcol[i * 4 + 1] = 1.0f;
        bcol[i * 4 + 2] = (float) ((i >> 8) & 255) / 255.0f;
        bcol[i * 4 + 3] = 1.0f;
    }
    /* the reference: vertex by vertex (the lock off) */
    Fresh();
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, bpos);
    Core_ColorPointer(&core, 4, GL_FLOAT, 0, bcol);
    Core_DrawArrays(&core, GL_POINTS, 0, 70000);
    s = Streamed();
    Render(s, "big-ref");
    memcpy(ref, Fb(), sizeof(ref));
    /* in pieces */
    memset(&sp, 0, sizeof(sp));
    Fresh();
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, bpos);
    Core_ColorPointer(&core, 4, GL_FLOAT, 0, bcol);
    Core_LockArrays(&core, 0, 70000);
    Core_DrawArraysSplit(&core, &sp, GL_POINTS, 0, 70000);
    Core_UnlockArrays(&core);
    s = Streamed();
    Render(s, "big-split");
    Checked(s, "big-split");
    CHECK_INT(Diff(), 0);
    CHECK_INT(sp.draws, 1);
    CHECK(sp.pieces >= 9);
    CHECK_INT(sp.slow, 0);
    CHECK_INT(core.stat_lock_draws, sp.pieces);
    Core_SplitFree(&core, &sp);
}

static void TestMin(void)
{
    Fresh();
    CHECK_INT(Core_SplitMin(&core), (full_stream - 131072UL) / (CORE_SPLIT_VD_MAX * 4));
    core.stream_size = 0;
    CHECK_HEX(Core_SplitMin(&core), 0xffffffffUL);
    core.stream_size = full_stream;
}

int main(void)
{
    vram = (ULONG *) calloc(1, VRAM_SIZE);
    if (vram == NULL)
        return 2;
    Grid();
    TestMin();
    TestModes();
    TestWide();
    TestArrays();
    TestCache();
    TestBig();
    Core_Free(&core);
    free(vram);
    return tk_done("test_split");
}
