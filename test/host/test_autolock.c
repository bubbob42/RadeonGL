/*
 * test_autolock.c -- glDrawArrays and glDrawElements without a lock take one
 * for themselves (src/core/autolock.c, 2026-12-27).
 *
 * Each draw is made twice from the same calls: with the switch off, vertex
 * by vertex as up to 0.76, and with it on. The command stream is read
 * packet by packet beside the simulator: every primitive with its vertices
 * dword for dword (immediate packets, or the vertices the indices fetch
 * from the stream at the time the card would), the whole register file and
 * vector memory it is drawn under, the pixels at the end, and struct Core
 * after it. Where the old way cuts a long strip or fan, the pieces are put
 * together again by comparing primitives, not packets.
 *
 *   modes     every mode, counts around the minimum and around the old
 *             way's cut at 256 vertices, first 0 and later
 *   layouts   positions, colours, 0 to 2 texture units, strides; what the
 *             locked way packs no faster stays the old way, dword for dword
 *   states    flat, culled, lit, fog, lines, points, sprites, stipple, clip
 *             planes, programs, shaders, framebuffer objects, polygon modes
 *   limits    the stream's size, 65535 and 65536 vertices, far first
 *   errors    what raised an error or drew nothing still does
 *   changing  bytes that change between two equal draws, static hints on
 *   lock      the program's own locks before, around and after
 *   dropped   the frame lost at every place in the draw
 *   memory    no memory for the indices, the video RAM out of reach
 *   switch    the minimum, asked once a context, 0 for never
 *   fog       GL_FOG and its colour switched between the draws, a clear among
 *             them, the frame lost behind a switch: the fog's three registers
 *             as a group each time (fogrule.h, src/core/fogfinal.c)
 *
 * and for glDrawElements, which the library's hook asks for (rgl31.c):
 *
 *   ixmodes   every mode and index type, lists in and out of order
 *   ixlayouts, ixstates: as above
 *   ixrange   sparse lists around the limit, index 0xffff, 32-bit indices
 *             past 65535, the stream's size
 *   ixerrors  as above, and a program that is not valid
 *   ixchange  other indices at the same address, static hints on
 *   ixlock    the program's own locks
 *   ixdropped, ixmemory, ixswitch, ixfog: as above
 */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "sprite.h"
#include "fshader.h"
#include "r200reg.h"
#include "r2check.h"
#include "r2pm4.h"
#include "r200sim.h"
#include "fogrule.h"
#include "vp_sprite.h"
#include "vp_transform.h"

#define W_          320
#define H_          240
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00800000UL    /* the stream, the upload cache, textures */
#define VRAM_SIZE   0x01000000UL
#define CMD_DW      1600000UL
#define NEVER       0xffffffffUL
#define ARENA       (24UL << 20)

static ULONG cmd[CMD_DW];
static ULONG *vram;
static struct Core core;
static struct R2Cs cs;
static struct Sim sim;
static struct CoreVProg prog;
static struct CoreFShader fs;
static const char *what = "";

/* the same addresses in both runs, so struct Core can be compared */
static UBYTE *arena;
static ULONG arena_at, fail_size;

static APTR HostAlloc(APTR env, ULONG size)
{
    APTR p;

    (void) env;
    if (fail_size != 0 && size == fail_size)
        return NULL;
    if (arena_at + size + 16 > ARENA)
        abort();
    p = arena + arena_at;
    memset(p, 0, size);
    arena_at += (size + 15) & ~15UL;
    return p;
}

static void HostFree(APTR env, APTR mem, ULONG size)
{
    (void) env;
    memset(mem, 0xee, size);        /* nobody may read it again */
}

/* --- what was drawn ------------------------------------------------------------- */

struct Rec
{
    ULONG *d;
    ULONG n, cap;
    ULONG prims, packets, indexed;
};
static struct Rec rec[2], *out;
static ULONG ran;                   /* dwords of the command buffer seen so far */
static ULONG aos_dw, aos_stride, aos_gpu;
static ULONG paint = 1;             /* 0: registers and vertices only, no pixels (time) */
static ULONG stippled;              /* the checker does not know the stipple's registers */

static ULONG Le(ULONG v) { return R2Cs_Swap32(v); }

static ULONG Hash(void)
{
    const ULONG *p;
    ULONG h, i;

    h = 2166136261UL;
    /* but for SE_VF_MAX_VTX_INDX, which goes out with indices only */
    sim.reg[R_SE_VF_MAX_VTX_INDX / 4] = 0;
    p = sim.reg;
    for (i = 0; i < sizeof(sim.reg) / 4; i++)
        h = (h ^ p[i]) * 16777619UL + (h >> 27);
    p = sim.vecraw;
    for (i = 0; i < sizeof(sim.vecraw) / 4; i++)
        h = (h ^ p[i]) * 16777619UL + (h >> 27);
    return h & 0xffffffffUL;
}

static void Prim(ULONG hw, ULONG h, ULONG vd, ULONG nv, const ULONG *a, const ULONG *b, const ULONG *c,
                 const ULONG *d)
{
    const ULONG *v[4];
    ULONG i, k;

    v[0] = a; v[1] = b; v[2] = c; v[3] = d;
    /* the old way's odd cuts of a triangle strip repeat a vertex */
    if (nv == 3 && (memcmp(a, b, vd * sizeof(ULONG)) == 0 || memcmp(b, c, vd * sizeof(ULONG)) == 0
                    || memcmp(a, c, vd * sizeof(ULONG)) == 0))
        return;
    if (out->n + 3 + nv * vd > out->cap)
    {
        out->cap = (out->cap + 3 + nv * vd) * 2;
        out->d = (ULONG *) realloc(out->d, out->cap * sizeof(ULONG));
        if (out->d == NULL)
            abort();
    }
    out->d[out->n++] = hw | (nv << 8);
    out->d[out->n++] = h;
    out->d[out->n++] = vd;
    for (i = 0; i < nv; i++)
        for (k = 0; k < vd; k++)
            out->d[out->n++] = v[i][k];
    out->prims++;
}

/* n vertices of vd dwords: the primitives, the last vertex GL's */
static void Took(ULONG hw, const ULONG *v, ULONG n, ULONG vd)
{
    ULONG i, h;

#define VX(i) (v + (i) * vd)
    h = Hash();
    out->packets++;
    switch (hw)
    {
    case R_VF_PRIM_POINTS:
    case R_VF_PRIM_POINT_SPRITES:
        for (i = 0; i < n; i++)
            Prim(hw, h, vd, 1, VX(i), NULL, NULL, NULL);
        break;
    case R_VF_PRIM_LINES:
        for (i = 0; i + 1 < n; i += 2)
            Prim(hw, h, vd, 2, VX(i), VX(i + 1), NULL, NULL);
        break;
    case R_VF_PRIM_LINE_STRIP:
        for (i = 0; i + 1 < n; i++)
            Prim(hw, h, vd, 2, VX(i), VX(i + 1), NULL, NULL);
        break;
    case R_VF_PRIM_RECT_LIST:       /* glClear */
    case R_VF_PRIM_TRIANGLES:
        for (i = 0; i + 2 < n; i += 3)
            Prim(hw, h, vd, 3, VX(i), VX(i + 1), VX(i + 2), NULL);
        break;
    case R_VF_PRIM_TRIANGLE_STRIP:
        for (i = 0; i + 2 < n; i++)
            Prim(hw, h, vd, 3, VX(i + (i & 1)), VX(i + 1 - (i & 1)), VX(i + 2), NULL);
        break;
    case R_VF_PRIM_TRIANGLE_FAN:
    case R_VF_PRIM_POLYGON:
        for (i = 1; i + 1 < n; i++)
            Prim(hw, h, vd, 3, VX(0), VX(i), VX(i + 1), NULL);
        break;
    case R_VF_PRIM_QUADS:
        for (i = 0; i + 3 < n; i += 4)
            Prim(hw, h, vd, 4, VX(i), VX(i + 1), VX(i + 2), VX(i + 3));
        break;
    case R_VF_PRIM_QUAD_STRIP:
        for (i = 0; i + 3 < n; i += 2)
            Prim(hw, h, vd, 4, VX(i), VX(i + 1), VX(i + 3), VX(i + 2));
        break;
    default:
        CHECK(!"a primitive the test does not know");
        break;
    }
#undef VX
}

/* the packets the core wrote since the last time: the card has run them */
static void Catch(void)
{
    static ULONG v[0x10000 * 12];
    ULONG at, end, h, cnt, op, i, k, n, x, g, draw;

    end = (ULONG) (cs.ptr - cmd);
    for (at = ran; at < end; at += 1 + cnt)
    {
        draw = 1;
        h = Le(cmd[at]);
        if (R2_PKT_TYPE(h) == 2)
        {
            cnt = 0;
            continue;
        }
        cnt = R2_PKT_COUNT(h) + 1;
        if (R2_PKT_TYPE(h) == 3)
        {
            op = R2_PKT3_OPCODE(h);
            if (!paint && (op == R2_OP_3D_DRAW_IMMD_2 || op == R2_OP_INDX_BUFFER))
                draw = 0;
            if (op == R2_OP_3D_DRAW_IMMD_2)
            {
                x = Le(cmd[at + 1]);
                n = x >> 16;
                for (i = 0; i < cnt - 1; i++)
                    v[i] = Le(cmd[at + 2 + i]);
                if (n != 0)
                    Took(x & R_VF_PRIM_MASK, v, n, (cnt - 1) / n);
            }
            else if (op == R2_OP_3D_LOAD_VBPNTR)
            {
                CHECK_INT(Le(cmd[at + 1]), 1);
                aos_dw = Le(cmd[at + 2]) & 0xff;
                aos_stride = (Le(cmd[at + 2]) >> 8) & 0x7f;
                aos_gpu = Le(cmd[at + 3]);
            }
            else if (op == R2_OP_INDX_BUFFER)
            {
                x = Le(cmd[at - 1]);                    /* 3D_DRAW_INDX_2's VF_CNTL */
                n = x >> 16;
                g = Le(cmd[at + 2]);
                for (i = 0; i < n; i++)
                {
                    k = Le(vram[(g + i * 2) / 4]);
                    k = (i & 1) ? k >> 16 : k & 0xffff;
                    for (h = 0; h < aos_dw; h++)
                        v[i * aos_dw + h] = Le(vram[aos_gpu / 4 + k * aos_stride + h]);
                }
                out->indexed++;
                Took(x & R_VF_PRIM_MASK, v, n, aos_dw);
            }
        }
        if (draw)
            Sim_Run(&sim, cmd + at, 1 + cnt);
    }
    ran = end;
}

static LONG HostIdle(APTR env)
{
    (void) env;
    Catch();
    return 0;
}

/* --- a context ------------------------------------------------------------------- */

static void Fresh(void)
{
    struct CoreTarget t;
    struct CoreEnv e;

    VProg_Free(&core);
    Core31_Free(&core);
    Core_Free(&core);
    memset(&core, 0, sizeof(core));
    arena_at = 0;
    fail_size = 0;
    stippled = 0;
    memset(vram + COLOR_GPU / 4, 0, W_ * H_ * 2 + 0x8000);
    memset(vram + DEPTH_GPU / 4, 0, W_ * H_ * 2 + 0x8000);
    R2Cs_InitBuffer(&cs, cmd, CMD_DW, 1);
    Sim_Init(&sim, vram, 0, VRAM_SIZE, 1, 1);
    ran = 0;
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
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Ortho(&core, 0.0, (double) W_, 0.0, (double) H_, -1.0, 1.0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Enable(&core, GL_DITHER, 0);
}

static void Texture(ULONG unit, ULONG name)
{
    static UBYTE t[16 * 16 * 4];
    ULONG i;

    for (i = 0; i < 256; i++)
    {
        t[i * 4 + 0] = (UBYTE) (i * 16 + name * 40);
        t[i * 4 + 1] = (UBYTE) (i & 0xf0);
        t[i * 4 + 2] = (UBYTE) (255 - i);
        t[i * 4 + 3] = (UBYTE) (128 + i / 2);
    }
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + unit);
    Core_BindTexture(&core, GL_TEXTURE_2D, name);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, t);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
}

/* --- the arrays ------------------------------------------------------------------- */

#define NV 70100UL

struct Layout
{
    const char *name;
    LONG vsize; ULONG vtype; LONG vstride;
    LONG csize; ULONG ctype; LONG cstride;      /* ctype 0: no colour array */
    ULONG units;                                /* texture units on */
    ULONG tarrays;                              /* ... with an array */
    LONG tsize; ULONG ttype; LONG tstride;
    ULONG normals;                              /* a normal array, lighting off */
    ULONG fast;                                 /* takes a lock */
};

static const struct Layout layouts[] = {
    { "xyz",          3, GL_FLOAT, 0,  0, 0, 0,                   0, 0, 2, GL_FLOAT, 0,  0, 1 },
    { "xyz ub4 st",   3, GL_FLOAT, 0,  4, GL_UNSIGNED_BYTE, 0,    1, 1, 2, GL_FLOAT, 0,  0, 1 },
    { "xy st",        2, GL_FLOAT, 0,  0, 0, 0,                   1, 1, 2, GL_FLOAT, 0,  0, 1 },
    { "xyz argb st",  3, GL_FLOAT, 0,  4, MGL_UBYTE_ARGB, 0,      1, 1, 2, GL_FLOAT, 0,  0, 1 },
    { "xyz st st",    3, GL_FLOAT, 0,  0, 0, 0,                   3, 3, 2, GL_FLOAT, 0,  0, 1 },
    { "strides",      3, GL_FLOAT, 20, 4, MGL_UBYTE_BGRA, 8,      3, 3, 2, GL_FLOAT, 12, 0, 1 },
    { "ub3",          3, GL_FLOAT, 16, 3, GL_UNSIGNED_BYTE, 4,    0, 0, 2, GL_FLOAT, 0,  0, 1 },
    { "strq",         3, GL_FLOAT, 0,  4, GL_UNSIGNED_BYTE, 0,    1, 1, 4, GL_FLOAT, 0,  0, 0 },    /* (a q: wide) */
    { "unit 1 only",  3, GL_FLOAT, 0,  4, GL_UNSIGNED_BYTE, 0,    2, 2, 2, GL_FLOAT, 0,  0, 1 },
    { "no st array",  3, GL_FLOAT, 0,  4, GL_UNSIGNED_BYTE, 0,    3, 1, 2, GL_FLOAT, 0,  0, 1 },
    { "st unused",    3, GL_FLOAT, 0,  4, GL_UNSIGNED_BYTE, 0,    0, 3, 2, GL_FLOAT, 0,  0, 1 },
    { "short unused", 3, GL_FLOAT, 0,  4, GL_UNSIGNED_BYTE, 0,    0, 1, 2, GL_SHORT, 0,  0, 1 },
    { "normals",      3, GL_FLOAT, 0,  4, GL_UNSIGNED_BYTE, 0,    1, 1, 2, GL_FLOAT, 0,  1, 1 },
    { "float col",    3, GL_FLOAT, 0,  4, GL_FLOAT, 0,            1, 1, 2, GL_FLOAT, 0,  0, 0 },
    { "float col 3",  3, GL_FLOAT, 0,  3, GL_FLOAT, 0,            0, 0, 2, GL_FLOAT, 0,  0, 0 },
    { "xyzw",         4, GL_FLOAT, 0,  4, GL_UNSIGNED_BYTE, 0,    1, 1, 2, GL_FLOAT, 0,  0, 0 },
    { "short xyz",    3, GL_SHORT, 8,  4, GL_UNSIGNED_BYTE, 0,    0, 0, 2, GL_FLOAT, 0,  0, 0 },
    { "double xyz",   3, GL_DOUBLE, 0, 0, 0, 0,                   0, 0, 2, GL_FLOAT, 0,  0, 0 },
    { "short st",     3, GL_FLOAT, 0,  0, 0, 0,                   1, 1, 2, GL_SHORT, 0,  0, 0 },
    { "one st",       3, GL_FLOAT, 0,  0, 0, 0,                   1, 1, 1, GL_FLOAT, 0,  0, 0 },
    { "wide",         3, GL_FLOAT, 0,  4, GL_UNSIGNED_BYTE, 0,    7, 7, 2, GL_FLOAT, 0,  0, 0 }
};
#define LAYOUTS (sizeof(layouts) / sizeof(layouts[0]))

static UBYTE *varr, *carr, *tarr[3], *narr;
static ULONG salt;                  /* other numbers behind the same pointers */

static ULONG Bytes(ULONG type)
{
    return (type == GL_DOUBLE) ? 8 : (type == GL_FLOAT) ? 4 : (type == GL_SHORT) ? 2 : 1;
}

static void Put(UBYTE *p, ULONG type, ULONG k, double f)
{
    if (type == GL_FLOAT)
        ((float *) (void *) p)[k] = (float) f;
    else if (type == GL_DOUBLE)
        ((double *) (void *) p)[k] = f;
    else if (type == GL_SHORT)
        ((WORD *) (void *) p)[k] = (WORD) f;
    else
        p[k] = (UBYTE) f;
}

static ULONG Stride(LONG stride, LONG size, ULONG type)
{
    return stride ? (ULONG) stride : (ULONG) size * Bytes(type);
}

/* vertices [lo, hi): small shapes walking over the picture, all different */
static void Fill(const struct Layout *l, ULONG lo, ULONG hi)
{
    ULONG i, h, u, k;
    double x, y;
    UBYTE *p;

    for (i = lo; i < hi; i++)
    {
        h = ((i + salt * 977) * 2654435761UL) & 0xffffffffUL;
        x = (double) ((i / 3 * 7 + salt) % 280) + (double) ((h >> 5) % 37) + (double) (i % 64) / 64.0;
        y = (double) ((i / 40 * 3) % 200) + (double) ((h >> 13) % 31) + (double) (i / 64 % 64) / 64.0;
        p = varr + i * Stride(l->vstride, l->vsize, l->vtype);
        Put(p, l->vtype, 0, x);
        Put(p, l->vtype, 1, y);
        if (l->vsize > 2)
            Put(p, l->vtype, 2, (l->vtype == GL_SHORT) ? 0.0 : (double) ((h >> 3) % 100) / 128.0 - 0.4);
        if (l->vsize > 3)
            Put(p, l->vtype, 3, 1.0);
        if (l->ctype != 0)
        {
            p = carr + i * Stride(l->cstride, l->csize, l->ctype);
            for (k = 0; k < (ULONG) l->csize; k++)
                Put(p, l->ctype, k, (l->ctype == GL_FLOAT) ? (double) ((h >> (k * 6)) & 63) / 63.0
                                                          : (double) ((h >> (k * 7 + 1)) & 255));
        }
        for (u = 0; u < 3; u++)
            if (l->tarrays & (1UL << u))
            {
                p = tarr[u] + i * Stride(l->tstride, l->tsize, l->ttype);
                for (k = 0; k < (ULONG) l->tsize; k++)
                    Put(p, l->ttype, k, (l->ttype == GL_SHORT) ? (double) ((h >> (k + u)) & 3)
                        : (k == 3) ? 1.0 : (double) ((h >> (k * 5 + u)) & 1023) / 256.0);
            }
        for (k = 0; k < 3; k++)
            ((float *) (void *) narr)[i * 3 + k] = (float) ((h >> (k * 4)) & 15) / 16.0f - 0.5f;
    }
}

static void Arrays(const struct Layout *l)
{
    ULONG u;

    for (u = 0; u < 3; u++)
        if (l->units & (1UL << u))
            Texture(u, u + 1);
    Core_VertexPointer(&core, l->vsize, l->vtype, l->vstride, varr);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    if (l->ctype != 0)
    {
        Core_ColorPointer(&core, l->csize, l->ctype, l->cstride, carr);
        Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
    }
    for (u = 0; u < 3; u++)
        if (l->tarrays & (1UL << u))
        {
            Core_ClientActiveTexture(&core, GL_TEXTURE0_ARB + u);
            Core_TexCoordPointer(&core, l->tsize, l->ttype, l->tstride, tarr[u]);
            Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
        }
    Core_ClientActiveTexture(&core, GL_TEXTURE0_ARB);
    if (l->normals)
    {
        Core_NormalPointer(&core, GL_FLOAT, 0, narr);
        Core_EnableClientState(&core, GL_NORMAL_ARRAY, 1);
    }
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* --- one draw as the library makes it (rgltable.c: V31_Prep, the program, the
 * hook, V31_Post) ---------------------------------------------------------------- */

/* not NULL: Both's draw is a glDrawElements of this list */
static const void *ix_list;
static ULONG ix_type;

/* rgl31.c's Hook_GLDrawElements, then Rgltab_DrawElementsNoEbo */
static ULONG DrawIx(ULONG mode, LONG count, ULONG type, const void *idx)
{
    struct CoreAuto a;
    ULONG on;

    on = Core_AutoElements(&core, &a, mode, count, type, idx);
    if (Sprite_Active(&core) || Core31_Active(&core))
    {
        Sprite_Sync(&core);
        (void) Core31_Prep(&core);
        Sprite_Points(&core, mode);
    }
    if (!(VProg_Enabled(&core) && VProg_Prepare(&core)))
        Core_DrawElementsX(&core, mode, count, type, idx);
    Sprite_Post(&core);
    Core31_Post(&core);
    if (on)
        Core_AutoDone(&core, &a);
    return on;
}

static void Draw(ULONG mode, LONG first, LONG count)
{
    if (Sprite_Active(&core) || Core31_Active(&core))
    {
        Sprite_Sync(&core);
        (void) Core31_Prep(&core);
        Sprite_Points(&core, mode);
    }
    if (VProg_Enabled(&core) && VProg_Prepare(&core))
        return;
    Core_DrawArraysX(&core, mode, first, count);
    Sprite_Post(&core);
    Core31_Post(&core);
}

/* --- both ways --------------------------------------------------------------------- */

struct After { struct Core c; UWORD fb[W_ * H_]; UWORD z[W_ * H_]; ULONG cmd_n; };
static struct After after[2];
static ULONG *old_cmd;

/* What GLBench measured for glDrawElements (autolock.c), us: 17 and 11 an
 * index unlocked, 120 (and 18 for the lock's bad days) and 4 a vertex of the
 * range with a lock of its own */
#define IX_FIXED 121
#define IX_LEAST 18             /* the first strip worth it; fewer are not read */
static ULONG Worth(ULONG n, ULONG range) { return n >= IX_LEAST && 138 + 4 * range < 17 + 11 * n; }
static ULONG Widest(ULONG n)
{
    ULONG w;

    for (w = 0; Worth(n, w + 1); w++)
        ;
    return w;
}

/* min 1: a lock wherever it can be */
static void Begin(ULONG way, ULONG min)
{
    Fresh();
    core_auto_min = way ? min : NEVER;
    core_autoix_fixed = !way ? NEVER : (min == 1) ? 1 : IX_FIXED;
    core_autoix_least = !way ? NEVER : (min == 1) ? 4 : IX_LEAST;
    out = &rec[way];
    out->n = out->prims = out->packets = out->indexed = 0;
}

static void Checked(void)
{
    struct R2ChkCfg cfg;
    struct R2ChkState st;
    struct R2ChkError err;
    LONG e;

    memset(&cfg, 0, sizeof(cfg));
    cfg.range[0].gpu = COLOR_GPU; cfg.range[0].size = W_ * H_ * 2 + 0x8000; cfg.range[0].kinds = R2K_COLOR;
    cfg.range[1].gpu = DEPTH_GPU; cfg.range[1].size = W_ * H_ * 2 + 0x8000; cfg.range[1].kinds = R2K_DEPTH;
    cfg.range[2].gpu = TEX_GPU;   cfg.range[2].size = TEX_SIZE;
    cfg.range[2].kinds = R2K_TEXTURE | R2K_VERTEX | R2K_INDEX | R2K_COLOR | R2K_DEPTH;
    cfg.nranges = 3;
    R2Chk_Reset(&st);
    e = R2Chk_Run(&cfg, &st, cmd, (ULONG) (cs.ptr - cmd), 1, 0, &err);
    if (stippled && e == R2CE_REG && err.what == 0x1cc8UL)
        return;                     /* (core31.c R31_RE_STIPPLE_ADDR) */
    if (e != R2CE_OK)
        printf("  %s: checker %s at %lu what 0x%lx value 0x%lx\n", what, R2Chk_ErrorName(e),
               (unsigned long) err.at, (unsigned long) err.what, (unsigned long) err.value);
    CHECK_INT(e, R2CE_OK);
}

static void End(ULONG way)
{
    CHECK_INT(cs.error, R2_OK);
    Catch();
    Checked();
    memcpy(&after[way].c, &core, sizeof(core));
    memcpy(after[way].fb, vram + COLOR_GPU / 4, sizeof(after[way].fb));
    memcpy(after[way].z, vram + DEPTH_GPU / 4, sizeof(after[way].z));
    after[way].cmd_n = (ULONG) (cs.ptr - cmd);
    if (way == 0)
        memcpy(old_cmd, cmd, after[way].cmd_n * sizeof(ULONG));
}

/* the fields one way of drawing alone uses: the open packet's, the lock's
 * and the stream's (glLockArrays clears lk_valid), counters */
static ULONG May(ULONG at)
{
#define F(f) (at >= offsetof(struct Core, f) && at < offsetof(struct Core, f) + sizeof(core.f))
    return F(hwprim) || F(units_on) || F(vfast) || F(vtx_dw) || F(vbase) || F(vptr) || F(vlimit)
        || F(vlimit_lit) || F(nverts) || F(first) || F(lit_first) || F(split_parity)
        || F(stream_pos) || F(stream_gen) || F(lk_valid) || F(lk_gpu) || F(lk_units) || F(lk_color) || F(lk_st)
        || F(da_ix) || F(da_ix_n) || F(blend_since)
        || F(stat_prims) || F(stat_verts) || F(stat_splits) || F(stat_state_emits) || F(stat_idle_waits)
        || F(stat_lock_uploads) || F(stat_lock_draws) || F(stat_stream_wraps) || F(stat_unit_waits)
        || F(stat_stream_bytes) || F(stat_dyn_v) || F(epoch) || F(stat_vram_lost)
        || F(ug_sent);          /* stat_stream_bytes at the last miss */
#undef F
}

/* quiet: 1, only count. The number of things that differ */
static ULONG Differ(ULONG quiet)
{
    ULONG bad, i;

    bad = 0;
    if (rec[0].prims != rec[1].prims || rec[0].n != rec[1].n
        || memcmp(rec[0].d, rec[1].d, rec[0].n * sizeof(ULONG)) != 0)
    {
        for (i = 0; i < rec[0].n && i < rec[1].n && rec[0].d[i] == rec[1].d[i]; i++)
            ;
        if (!quiet)
            printf("  %s: %lu primitives, %lu before; dword %lu of %lu is 0x%lx, was 0x%lx\n", what,
                   (unsigned long) rec[1].prims, (unsigned long) rec[0].prims, (unsigned long) i,
                   (unsigned long) rec[0].n, (unsigned long) (i < rec[1].n ? rec[1].d[i] : 0),
                   (unsigned long) (i < rec[0].n ? rec[0].d[i] : 0));
        bad++;
    }
    if (memcmp(after[0].fb, after[1].fb, sizeof(after[0].fb)) != 0
        || memcmp(after[0].z, after[1].z, sizeof(after[0].z)) != 0)
    {
        if (!quiet)
            printf("  %s: another picture\n", what);
        bad++;
    }
    for (i = 0; i < sizeof(core); i += 4)
        if (memcmp((UBYTE *) &after[0].c + i, (UBYTE *) &after[1].c + i, 4) != 0 && !May(i))
        {
            if (!quiet)
                printf("  %s: struct Core differs at %lu\n", what, (unsigned long) i);
            bad++;
            break;
        }
    return bad;
}

/* the same dwords: the old way was taken, nothing before or after it */
static ULONG SameStream(void)
{
    return after[0].cmd_n == after[1].cmd_n
        && memcmp(old_cmd, cmd, after[0].cmd_n * sizeof(ULONG)) == 0;
}

typedef void (*Fn)(const struct Layout *l);

/* taken: 1 a lock, 0 the old way, 2 either */
static void Both(const struct Layout *l, Fn state, ULONG mode, LONG first, LONG count, ULONG taken, ULONG min)
{
    ULONG way;
    float cur[2][8];
    static char text[160];

    memset(cur, 0, sizeof(cur));

    snprintf(text, sizeof(text), "%s, %s mode %lu, first %ld, count %ld, min %lu", l->name,
             ix_list == NULL ? "" : ix_type == GL_UNSIGNED_SHORT ? "words," : ix_type == GL_UNSIGNED_BYTE ? "bytes,"
             : "longs,", (unsigned long) mode, (long) first, (long) count, (unsigned long) min);
    what = text;
    paint = count <= 64 || (count <= 301 && mode < GL_TRIANGLE_FAN);
    for (way = 0; way < 2; way++)
    {
        Begin(way, min);
        Core_Color4ub(&core, 200, 150, 100, 250);
        Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, 0.25f, 0.75f);
        Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + 1, 0.5f, 0.125f);
        Arrays(l);
        if (state != NULL)
            state(l);
        if (ix_list != NULL)
            (void) DrawIx(mode, count, ix_type, ix_list);
        else
            Draw(mode, first, count);
        Core_GetFloatv(&core, GL_CURRENT_COLOR, cur[way]);
        Core_GetFloatv(&core, GL_CURRENT_TEXTURE_COORDS, cur[way] + 4);
        /* a program going on without glColor and glTexCoord */
        Draw(GL_TRIANGLES, 3, 3);
        Core_EnableClientState(&core, GL_VERTEX_ARRAY, 0);
        Core_EnableClientState(&core, GL_COLOR_ARRAY, 0);
        if (!VProg_Enabled(&core) && !Core31_Active(&core) && !Sprite_Active(&core))
        {
            Core_Begin(&core, GL_TRIANGLES);
            Core_Vertex3f(&core, 1.0f, 1.0f, 0.0f);
            Core_Vertex3f(&core, 9.0f, 1.0f, 0.0f);
            Core_Vertex3f(&core, 1.0f, 9.0f, 0.0f);
            Core_End(&core);
        }
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        End(way);
    }
    CHECK_INT(Differ(0), 0);
    CHECK_INT(memcmp(cur[0], cur[1], sizeof(cur[0])), 0);
    if (taken == 0)
        CHECK(SameStream());
    if (taken == 1)
        CHECK(core.stat_lock_draws > 0);
    if (taken == 0)
        CHECK_INT(core.stat_lock_draws, 0);
    CHECK_INT(rec[0].indexed, 0);
    paint = 1;
}

/* --- the tests ----------------------------------------------------------------------- */

#define MIN 12                      /* autolock.c's AUTOLOCK_MIN */

static void test_modes(void)
{
    static const LONG counts[] = { 1, 3, 11, 12, 13, 14, 15, 16, 18, 33, 64, 254, 255, 256, 257, 258, 259, 260, 511,
                                   515, 1000 };
    static const ULONG lay[] = { 1, 2, 5 };
    ULONG mode, i, k;
    LONG first;

    salt = 0;
    for (k = 0; k < sizeof(lay) / sizeof(lay[0]); k++)
    {
        Fill(&layouts[lay[k]], 0, 1100);
        for (mode = 0; mode <= GL_POLYGON; mode++)
            for (i = 0; i < sizeof(counts) / sizeof(counts[0]); i++)
                for (first = 0; first <= 77; first += 77)
                    Both(&layouts[lay[k]], NULL, mode, first, counts[i],
                         counts[i] >= MIN && mode != GL_LINE_LOOP, MIN);
        /* and down to a single vertex: the incomplete ones draw nothing */
        for (mode = 0; mode <= GL_POLYGON; mode++)
            for (i = 1; i <= 9; i++)
                Both(&layouts[lay[k]], NULL, mode, 0, (LONG) i, 2, 1);
    }
}

static void test_layouts(void)
{
    ULONG i, mode;

    for (i = 0; i < LAYOUTS; i++)
    {
        salt = i;
        Fill(&layouts[i], 0, 1100);
        for (mode = 0; mode <= GL_POLYGON; mode++)
        {
            Both(&layouts[i], NULL, mode, 5, 24, layouts[i].fast && mode != GL_LINE_LOOP, MIN);
            Both(&layouts[i], NULL, mode, 0, 301, layouts[i].fast && mode != GL_LINE_LOOP, MIN);
        }
    }
}

static void List(ULONG type, ULONG kind, ULONG first, ULONG range, ULONG count);

/* states: what each does before the draws */
static void SFlat(const struct Layout *l) { (void) l; Core_ShadeModel(&core, GL_FLAT); }
static void SCull(const struct Layout *l)
{
    (void) l;
    Core_Enable(&core, GL_CULL_FACE, 1);
    Core_CullFace(&core, GL_BACK);
    Core_FrontFace(&core, GL_CW);
}
static void SDepth(const struct Layout *l)
{
    (void) l;
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Core_Enable(&core, GL_DEPTH_TEST, 1);
    Core_Enable(&core, GL_BLEND, 1);
    Core_BlendFunc(&core, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    Core_Enable(&core, GL_SCISSOR_TEST, 1);
    Core_Scissor(&core, 20, 30, 250, 170);
}
static void SFog(const struct Layout *l)
{
    static const float col[4] = { 0.2f, 0.4f, 0.6f, 1.0f };

    (void) l;
    Core_Fogfv(&core, GL_FOG_COLOR, col, 4);
    Core_Enable(&core, GL_FOG, 1);
}
static void STexGen(const struct Layout *l)
{
    (void) l;
    Core_TexGeni(&core, GL_S, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
    Core_TexGeni(&core, GL_T, GL_TEXTURE_GEN_MODE, GL_EYE_LINEAR);
    Core_Enable(&core, GL_TEXTURE_GEN_S, 1);
    Core_Enable(&core, GL_TEXTURE_GEN_T, 1);
}
static void STexMatrix(const struct Layout *l)
{
    (void) l;
    Core_MatrixMode(&core, GL_TEXTURE);
    Core_Scalef(&core, 0.5f, 2.0f, 1.0f);
    Core_MatrixMode(&core, GL_MODELVIEW);
}
static void SLight(const struct Layout *l)
{
    (void) l;
    Core_Enable(&core, GL_LIGHTING, 1);
    Core_Enable(&core, GL_LIGHT0, 1);
    Core_NormalPointer(&core, GL_FLOAT, 0, narr);
    Core_EnableClientState(&core, GL_NORMAL_ARRAY, 1);
}
static void SLightOne(const struct Layout *l)
{
    (void) l;
    Core_Enable(&core, GL_LIGHTING, 1);
    Core_Enable(&core, GL_LIGHT0, 1);
    Core_Normal3f(&core, 0.6f, 0.0f, 0.8f);
}
static void SSphere(const struct Layout *l)
{
    (void) l;
    Core_TexGeni(&core, GL_S, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP);
    Core_TexGeni(&core, GL_T, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP);
    Core_Enable(&core, GL_TEXTURE_GEN_S, 1);
    Core_Enable(&core, GL_TEXTURE_GEN_T, 1);
}
static void SSizes(const struct Layout *l)
{
    (void) l;
    Core_LineWidth(&core, 3.0f);
    Core_PointSize(&core, 7.0f);
}
static void SSprite(const struct Layout *l)
{
    SSizes(l);
    Core_Enable(&core, GL_POINT_SPRITE_ARB, 1);
    Core_TexEnvi(&core, GL_POINT_SPRITE_ARB, GL_COORD_REPLACE_ARB, 1);
}
static void SX31(const struct Layout *l)
{
    static const double eq[4] = { 1.0, 0.5, 0.0, -120.0 };
    UBYTE mask[128];
    ULONG i;

    (void) l;
    for (i = 0; i < 128; i++)
        mask[i] = (UBYTE) ((i & 4) ? 0xf0 : 0x3c);
    Core31_PolygonStipple(&core, mask);
    stippled = 1;
    Core_Enable(&core, GL_POLYGON_STIPPLE, 1);
    Core31_LogicOp(&core, GL_XOR);
    Core_Enable(&core, GL_COLOR_LOGIC_OP, 1);
    Core31_ClipPlane(&core, GL_CLIP_PLANE0, eq);
    Core_Enable(&core, GL_CLIP_PLANE0, 1);
}
static void SProg(const struct Layout *l)
{
    (void) l;
    VProg_Bind(&core, &prog);
    VProg_Enable(&core, 1);
}
static void SShader(const struct Layout *l)
{
    (void) l;
    VProg_FsBind(&core, &fs);
    VProg_FsEnable(&core, 1);
}
static void SBoth(const struct Layout *l) { SProg(l); SShader(l); SDepth(l); }
static void SStencil(const struct Layout *l)
{
    (void) l;
    CHECK_INT(Core31_Z24(&core), GL_NO_ERROR);
    Core_Enable(&core, GL_DEPTH_TEST, 1);
}
static void SFbo(const struct Layout *l)
{
    (void) l;
    Core_BindTexture(&core, GL_TEXTURE_2D, 40);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    CHECK_INT(Core31_FboOn(&core, 40, 0, 0xffffffffUL, 0), GL_NO_ERROR);
}
static void SFboProg(const struct Layout *l) { SFbo(l); SProg(l); }
static void SLines(const struct Layout *l)
{
    static UBYTE flag[1200];
    ULONG i;

    (void) l;
    for (i = 0; i < sizeof(flag); i++)
        flag[i] = (UBYTE) (i % 3 != 0);
    Core_EdgeFlagPointer(&core, 0, flag);
    Core_EnableClientState(&core, GL_EDGE_FLAG_ARRAY, 1);
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
}
static void SPoints(const struct Layout *l) { (void) l; Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_POINT); }
static void SEdges(const struct Layout *l) { SLines(l); Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_FILL); }
static void SEmpty(const struct Layout *l)
{
    (void) l;
    Core_Enable(&core, GL_SCISSOR_TEST, 1);
    Core_Scissor(&core, 20, 30, 0, 0);
}
static void SLittle(const struct Layout *l) { (void) l; Core_Enable(&core, MGL_ARRAY_TRANSFORMATIONS, 0); }
static void SNoStream(const struct Layout *l) { (void) l; core.stream_size = 0; }

static void States(ULONG elements)
{
    /* taken: as Both; 3: but for the modes a polygon mode draws */
    static const struct { const char *name; Fn fn; ULONG taken; } st[] = {
        { "flat", SFlat, 1 }, { "cull", SCull, 1 }, { "depth", SDepth, 1 }, { "fog", SFog, 1 },
        { "texgen", STexGen, 1 }, { "texmatrix", STexMatrix, 1 }, { "light", SLight, 0 },
        { "light, one normal", SLightOne, 0 }, { "sphere", SSphere, 0 }, { "sizes", SSizes, 1 },
        { "sprite", SSprite, 1 }, { "x31", SX31, 1 }, { "program", SProg, 1 }, { "shader", SShader, 1 },
        { "both", SBoth, 1 }, { "z24", SStencil, 1 }, { "fbo", SFbo, 1 }, { "fbo program", SFboProg, 1 },
        { "edges", SEdges, 1 }, { "as lines", SLines, 3 }, { "as points", SPoints, 3 },
        { "empty box", SEmpty, 0 }, { "little endian", SLittle, 0 }, { "no stream", SNoStream, 0 }
    };
    struct Layout l;
    ULONG i, mode, t;

    l = layouts[1];
    salt = 3;
    Fill(&l, 0, 1100);
    for (i = 0; i < sizeof(st) / sizeof(st[0]); i++)
        for (mode = 0; mode <= GL_POLYGON; mode++)
        {
            l.name = st[i].name;
            t = (mode == GL_LINE_LOOP) ? 0 : st[i].taken;
            if (t == 3)
                t = elements ? 0 : (mode < GL_TRIANGLES) ? 1 : 2;
            if (elements)
                List(GL_UNSIGNED_SHORT, 2, 2, 35, 40);
            Both(&l, st[i].fn, mode, 2, 40, t, MIN);
            if (elements)
                List(GL_UNSIGNED_INT, 2, 100, 500, 600);
            Both(&l, st[i].fn, mode, 0, 600, t, MIN);
        }
    ix_list = NULL;
}

static void test_states(void) { States(0); }
static void test_ixstates(void) { States(1); }

/* the stream at its size: SetStream before the draw */
static ULONG set_stream;
static void SStream(const struct Layout *l) { (void) l; core.stream_size = set_stream; }

static void test_limits(void)
{
    const struct Layout *l;
    ULONG mode, n, need, fan;

    l = &layouts[1];                                    /* 6 dwords a vertex */
    salt = 5;
    Fill(l, 0, NV);
    /* exactly the stream, one block less */
    for (mode = 0; mode <= GL_POLYGON; mode++)
    {
        n = 1200;
        need = ((n * 24 + 31) & ~31UL) + ((n * 2 + 31) & ~31UL);
        fan = (mode == GL_TRIANGLE_FAN || mode == GL_POLYGON || mode == GL_LINE_LOOP);
        set_stream = need;
        Both(l, SStream, mode, 0, (LONG) n, mode != GL_LINE_LOOP, MIN);
        CHECK(mode == GL_LINE_LOOP || rec[1].indexed == 1 || core.stat_lock_draws <= 2);
        set_stream = need - 32;
        Both(l, SStream, mode, 0, (LONG) n, fan ? 0 : 1, MIN);
        if (!fan)
            CHECK(core.stat_lock_draws >= 2);           /* in pieces */
        set_stream = need / 5;
        Both(l, SStream, mode, 31, (LONG) n, fan ? 0 : 1, MIN);
        /* the whole stream: 512 KB hold 20,000 of them */
        Both(l, NULL, mode, 0, 20000, mode != GL_LINE_LOOP, MIN);
        Both(l, NULL, mode, 0, 21000, fan ? 0 : 1, MIN);
    }
    /* 16-bit indices: the last vertex 65535, 65536, further */
    for (mode = 0; mode <= GL_POLYGON; mode++)
    {
        fan = (mode == GL_TRIANGLE_FAN || mode == GL_POLYGON || mode == GL_LINE_LOOP);
        Both(l, NULL, mode, 65536 - 100, 100, mode != GL_LINE_LOOP, MIN);
        Both(l, NULL, mode, 65536 - 99, 100, 0, MIN);
        Both(l, NULL, mode, 69000, 100, 0, MIN);
        Both(l, NULL, mode, 36, 65500, fan ? 0 : 1, MIN);
    }
    for (n = 65534; n <= 65537; n++)
    {
        Both(l, NULL, GL_TRIANGLES, 0, (LONG) n, 1, MIN);
        Both(l, NULL, GL_TRIANGLE_STRIP, 0, (LONG) n, 1, MIN);
    }
    Both(l, NULL, GL_QUADS, 0, 70000, 1, MIN);
    Both(l, NULL, GL_TRIANGLE_STRIP, 1, 70001, 1, MIN);
    Both(l, NULL, GL_TRIANGLE_FAN, 0, 70000, 0, MIN);
}

/* errors, and draws that draw nothing: as before, in every field */
static void test_errors(void)
{
    static const struct { ULONG mode; LONG first, count; ULONG err; } e[] = {
        { GL_TRIANGLES, 0, -1, GL_INVALID_VALUE }, { GL_TRIANGLES, 0, -70000, GL_INVALID_VALUE },
        { GL_TRIANGLES, -1, 30, GL_INVALID_VALUE }, { GL_POLYGON + 1, 0, 30, GL_INVALID_ENUM },
        { 0x1234, 0, 30, GL_INVALID_ENUM }, { GL_TRIANGLES, 0, 0, GL_NO_ERROR },
        { GL_TRIANGLES, 5, 0, GL_NO_ERROR }
    };
    ULONG i, way, err[2];

    salt = 0;
    Fill(&layouts[1], 0, 100);
    for (i = 0; i < sizeof(e) / sizeof(e[0]); i++)
    {
        what = "errors";
        for (way = 0; way < 2; way++)
        {
            Begin(way, MIN);
            Arrays(&layouts[1]);
            Core_DrawArraysRun(&core, e[i].mode, e[i].first, e[i].count);
            err[way] = Core_GetError(&core);
            CHECK_HEX(err[way], e[i].err);
            End(way);
        }
        CHECK_INT(Differ(0), 0);
        CHECK(SameStream());
        CHECK_INT(rec[1].prims, 0);
    }
    /* inside glBegin, and without a vertex array */
    for (i = 0; i < 2; i++)
    {
        what = i ? "no vertex array" : "inside glBegin";
        for (way = 0; way < 2; way++)
        {
            Begin(way, MIN);
            Arrays(&layouts[1]);
            if (i)
                Core_EnableClientState(&core, GL_VERTEX_ARRAY, 0);
            Core_Begin(&core, GL_TRIANGLES);
            Core_Vertex3f(&core, 1.0f, 1.0f, 0.0f);
            Core_Vertex3f(&core, 9.0f, 1.0f, 0.0f);
            if (i)
                Core_End(&core);
            Core_DrawArraysRun(&core, GL_TRIANGLES, 0, 30);
            CHECK_HEX(Core_GetError(&core), i ? GL_NO_ERROR : GL_INVALID_OPERATION);
            if (i)
                Core_Begin(&core, GL_TRIANGLES);
            Core_Vertex3f(&core, 1.0f, 9.0f, 0.0f);
            Core_End(&core);
            End(way);
        }
        CHECK_INT(Differ(0), 0);
        CHECK(SameStream());
    }
}

/* Two equal draws with other bytes behind the same pointers, the hints on
 * that promise a program's own locks the opposite; then the program's locked
 * draw of the first bytes again, which the hints may keep */
static void Hints(ULONG on)
{
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, on ? GL_NICEST : GL_DONT_CARE);
    Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, on ? GL_NICEST : GL_DONT_CARE);
    Core_Hint(&core, GL_RGL_ARRAYS_TAG_HINT, on ? 7 : 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void test_changing(void)
{
    static const ULONG lay[] = { 3, 4, 2 };             /* the two VertexKey knows, and another */
    static UWORD ix[60];
    ULONG k, way, i, r, a, u;

    for (i = 0; i < 60; i++)
        ix[i] = (UWORD) (59 - i);
    for (k = 0; k < 3; k++)
    {
        what = layouts[lay[k]].name;
        for (way = 0; way < 2; way++)
        {
            Begin(way, MIN);
            Arrays(&layouts[lay[k]]);
            Hints(1);
            a = core.static_arrays;
            u = core.static_indices;
            CHECK(a != 0 && u != 0);
            for (r = 0; r < 6; r++)
            {
                /* the program's locked draw, its bytes always the same */
                salt = 0;
                Fill(&layouts[lay[k]], 0, 60);
                Core_LockArrays(&core, 0, 60);
                Core_DrawElements(&core, GL_TRIANGLES, 60, GL_UNSIGNED_SHORT, ix);
                Core_UnlockArrays(&core);
                /* unlocked, other bytes each time, the same call */
                salt = 1 + r / 2 * 2 + (r & 1) * 40;
                Fill(&layouts[lay[k]], 0, 60);
                Core_DrawArraysRun(&core, GL_TRIANGLES, 0, 60);
                CHECK_INT(core.static_arrays, a);
                CHECK_INT(core.static_indices, u);
                CHECK_INT(core.static_tag, 7);
                CHECK_INT(core.dynamic_arrays, 0);
                CHECK_INT(core.no_ucache, 0);
                CHECK(way == 0 || core.lk_valid == 0);
                if (r == 3)
                {
                    Catch();                            /* a frame: the card is done */
                    Core_GpuIdle(&core);
                }
            }
            CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
            End(way);
        }
        CHECK_INT(Differ(0), 0);
        CHECK_INT(rec[1].indexed, 12);
        CHECK_INT(rec[0].indexed, 6);
        /* the program's kept blocks are kept as before, nothing of ours */
        CHECK_INT(after[1].c.stat_uc_hits, after[0].c.stat_uc_hits);
        CHECK_INT(after[1].c.uq_n, after[0].c.uq_n);
        CHECK(after[1].c.uq_n > 0);
    }
}

/* The program's own locks: no byte of ours in them, none of theirs in ours,
 * the same errors */
static void test_lock(void)
{
    const struct Layout *l;
    ULONG way, i, no;
    static UWORD ix[40];

    l = &layouts[2];                                    /* never in the upload cache by its bytes */
    what = "locks";
    for (i = 0; i < 40; i++)
        ix[i] = (UWORD) ((i ^ 1) + 3);
    for (no = 0; no < 2; no++)
    {
        for (way = 0; way < 2; way++)
        {
            Begin(way, MIN);
            core.no_ucache = no;
            Arrays(l);
            for (i = 0; i < 3; i++)
            {
                salt = i;
                Fill(l, 0, 200);
                Core_DrawArraysRun(&core, GL_TRIANGLES, 0, 60);
                CHECK_INT(core.lock_count, 0);
                CHECK_INT(core.lock_first, i ? 3 : 0);  /* the last lock's, as before */
                CHECK(way == 0 || core.lk_valid == 0);
                CHECK_INT(core.no_ucache, no);
                Core_UnlockArrays(&core);               /* none held: as before */
                CHECK_HEX(Core_GetError(&core), GL_INVALID_OPERATION);
                salt = i + 10;
                Fill(l, 0, 200);
                Core_LockArrays(&core, 3, 100);
                CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
                Core_DrawElements(&core, GL_TRIANGLES, 39, GL_UNSIGNED_SHORT, ix);
                Core_DrawArraysRun(&core, GL_TRIANGLES, 3, 60);     /* inside the lock */
                CHECK_INT(core.lock_count, 100);
                Core_DrawArraysRun(&core, GL_TRIANGLES, 30, 90);    /* reaching out of it */
                CHECK_INT(core.lock_count, 100);
                Core_LockArrays(&core, 0, 50);          /* a second lock */
                CHECK(Core_GetError(&core) != GL_NO_ERROR);
                Core_UnlockArrays(&core);
                CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
                salt = i + 20;
                Fill(l, 0, 200);
                Core_DrawArraysRun(&core, GL_TRIANGLES, 0, 60);
            }
            End(way);
        }
        CHECK_INT(Differ(0), 0);
        CHECK_INT(rec[1].indexed, rec[0].indexed + 6);
    }
}

/* The frame dropped, or its state forgotten, at every place in the draw: what
 * is in the buffer afterwards is the whole draw, for the target at its new
 * place, and the next draws stand on it */
static ULONG need_how, needs;

static LONG Need(struct R2Cs *s, ULONG ndw)
{
    (void) ndw;
    needs++;
    s->ptr = cmd;
    s->end = cmd + CMD_DW;
    s->immd = NULL;
    ran = 0;
    out->n = out->prims = out->packets = out->indexed = 0;
    if (need_how == 0)
        Core_Rebase(&core, TEX_GPU, COLOR_GPU + 0x4000, DEPTH_GPU + 0x4000);
    else
        Core_Forget(&core);
    return R2_OK;
}

static void test_dropped(void)
{
    const struct Layout *l;
    ULONG left, hit, big, k, want;
    static ULONG verts[2][60 * 6];

    l = &layouts[1];
    salt = 9;
    Fill(l, 0, 30000);
    paint = 0;
    for (big = 0; big < 2; big++)
    {
        k = big ? 24000 : 60;
        want = k / 3;
        hit = 0;
        for (need_how = 0; need_how < 2; need_how++)
            for (left = 0; left < 9000; left += (left < 600) ? 7 : 211)
            {
                what = "dropped";
                Begin(1, MIN);
                Arrays(l);
                Core_DrawArraysRun(&core, GL_TRIANGLES, 0, 60);
                Catch();
                out->n = out->prims = out->packets = out->indexed = 0;
                cs.need = Need;
                needs = 0;
                cs.end = cs.ptr + left;
                Core_DrawArraysRun(&core, GL_TRIANGLES, 0, (LONG) k);
                cs.need = NULL;
                cs.end = cmd + CMD_DW;
                hit += needs != 0;
                CHECK(needs <= 1);
                CHECK_INT(core.lock_count, 0);
                CHECK_INT(core.lk_valid, 0);
                Catch();
                if (!big)
                {
                    CHECK_INT(out->prims, want);        /* whole */
                    CHECK_INT(out->indexed, 1);
                }
                else
                    CHECK(out->prims <= want && out->prims > 0);
                /* the next one, on the same state */
                out->n = out->prims = 0;
                Core_DrawArraysRun(&core, GL_TRIANGLES, 0, 60);
                Catch();
                CHECK_INT(out->prims, 20);
                verts[0][0] = out->d[3];
                verts[1][0] = R2_FBITS(((float *) (void *) varr)[0]);
                CHECK_HEX(verts[0][0], verts[1][0]);
                CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
                CHECK_INT(cs.error, R2_OK);
                Checked();
            }
        CHECK(hit > 100);
    }
    paint = 1;
}

/* no memory for the index list; the heap out of reach (P96 not giving the
 * bitmap); either way the old picture and no lock left */
static ULONG lost, begins;
static ULONG *VBegin(APTR env) { (void) env; begins++; return lost ? NULL : vram + TEX_GPU / 4; }
static void VEnd(APTR env) { (void) env; }

static void SNoMem(const struct Layout *l) { (void) l; fail_size = 512; }
static void SNoMemPieces(const struct Layout *l) { (void) l; fail_size = CORE_SPLIT_MAX_IDX * 4; }
static void SDirect(const struct Layout *l) { (void) l; Core_SetVram(&core, VBegin, VEnd, NULL); }

static void test_memory(void)
{
    const struct Layout *l;
    ULONG mode;

    l = &layouts[1];
    salt = 2;
    Fill(l, 0, 30000);
    for (mode = 0; mode <= GL_POLYGON; mode++)
    {
        Both(l, SNoMem, mode, 0, 100, 0, MIN);
        Both(l, SNoMemPieces, mode, 0, 25000, 2, MIN);
        lost = 0;
        begins = 0;
        Both(l, SDirect, mode, 0, 100, mode != GL_LINE_LOOP, MIN);
        CHECK(mode == GL_LINE_LOOP || begins > 0);
        lost = 1;
        Both(l, SDirect, mode, 0, 100, 2, MIN);
        CHECK_INT(core.stat_lock_draws, 0);
        lost = 0;
    }
}

/* the switch */
static ULONG asked, answer;
static ULONG Ask(ULONG def) { asked++; return answer == 12345 ? def : answer; }

static ULONG Locks(LONG count)
{
    ULONG n;

    n = core.stat_lock_draws;
    Core_DrawArraysRun(&core, GL_POINTS, 0, count);
    return core.stat_lock_draws - n;
}

static void test_switch(void)
{
    what = "switch";
    salt = 0;
    Fill(&layouts[1], 0, 1100);
    out = &rec[0];
    core_auto_ask = NULL;
    Fresh();
    Arrays(&layouts[1]);
    CHECK_INT(core_auto_min, 0);                        /* a context ended: not asked yet */
    CHECK_INT(Locks(MIN - 1), 0);
    CHECK_INT(core_auto_min, MIN);
    CHECK_INT(Locks(MIN), 1);
    core_auto_ask = Ask;
    asked = 0;
    answer = 12345;                                     /* unset: the default */
    CHECK_INT(Locks(MIN), 1);
    CHECK_INT(asked, 0);                                /* once a context */
    Fresh();
    Arrays(&layouts[1]);
    CHECK_INT(Locks(MIN - 1), 0);
    CHECK_INT(asked, 1);
    CHECK_INT(Locks(MIN), 1);
    CHECK_INT(asked, 1);
    answer = 0;                                         /* never */
    Fresh();
    Arrays(&layouts[1]);
    CHECK_INT(Locks(1000), 0);
    CHECK_INT(Locks(MIN), 0);
    CHECK_INT(Locks(1), 0);
    CHECK_INT(asked, 2);
    answer = 5;
    Fresh();
    Arrays(&layouts[1]);
    CHECK_INT(Locks(5), 1);
    CHECK_INT(Locks(4), 0);
    CHECK_INT(asked, 3);
    core_auto_ask = NULL;
    answer = 0;
}

/* --- glDrawElements --------------------------------------------------------------- */

#define NI 70100
static ULONG ix_mem[NI];

/* count indices over the range vertices from first on, both ends of it used
 * (count >= 2). kind 0: in order; 1: backwards; 2: anyhow, some of them twice */
static void List(ULONG type, ULONG kind, ULONG first, ULONG range, ULONG count)
{
    ULONG i, v;

    for (i = 0; i < count; i++)
    {
        v = (count <= 1) ? 0 : (range >= count) ? i * (range - 1) / (count - 1) : i % range;
        if (kind == 1)
            v = range - 1 - v;
        else if (kind == 2 && i > 1)
            v = (((i + salt) * 2654435761UL) >> 7) % range;
        else if (kind == 2)
            v = i ? 0 : range - 1;
        v += first;
        if (type == GL_UNSIGNED_SHORT)
            ((UWORD *) (void *) ix_mem)[i] = (UWORD) v;
        else if (type == GL_UNSIGNED_BYTE)
            ((UBYTE *) (void *) ix_mem)[i] = (UBYTE) v;
        else
            ix_mem[i] = v;
    }
    ix_list = ix_mem;
    ix_type = type;
}

static const ULONG ix_types[3] = { GL_UNSIGNED_SHORT, GL_UNSIGNED_BYTE, GL_UNSIGNED_INT };

static void test_ixmodes(void)
{
    static const LONG counts[] = { 1, 2, 3, 7, 8, 9, 12, 13, 14, 15, 16, 17, 18, 19, 20, 24, 36, 64, 100, 254, 255, 256, 257, 258, 259,
                                   260, 511, 515, 1000 };
    ULONG mode, i, t, kind, n, range;

    salt = 0;
    Fill(&layouts[1], 0, 1100);
    for (mode = 0; mode <= GL_POLYGON; mode++)
        for (i = 0; i < sizeof(counts) / sizeof(counts[0]); i++)
            for (t = 0; t < 3; t++)
                for (kind = 0; kind < 3; kind++)
                {
                    n = (ULONG) counts[i];
                    range = (kind == 2) ? (n + 1) / 2 : n;
                    if (ix_types[t] == GL_UNSIGNED_BYTE && range > 200)
                        range = 200;
                    List(ix_types[t], kind, 50, range, n);
                    Both(&layouts[1], NULL, mode, 50, (LONG) n, Worth(n, range) && mode != GL_LINE_LOOP, MIN);
                    if (n <= 16)
                        Both(&layouts[1], NULL, mode, 50, (LONG) n, 2, 1);
                }
    ix_list = NULL;
}

static void test_ixlayouts(void)
{
    ULONG i, mode;

    for (i = 0; i < LAYOUTS; i++)
    {
        salt = i;
        Fill(&layouts[i], 0, 1100);
        for (mode = 0; mode <= GL_POLYGON; mode++)
        {
            List(ix_types[i % 3], 2, 5, 20, 24);
            Both(&layouts[i], NULL, mode, 5, 24, layouts[i].fast && mode != GL_LINE_LOOP, MIN);
            List(ix_types[(i & 1) * 2], 2, 700, 250, 301);
            Both(&layouts[i], NULL, mode, 700, 301, layouts[i].fast && mode != GL_LINE_LOOP, MIN);
        }
    }
    ix_list = NULL;
}

static void test_ixrange(void)
{
    static const LONG counts[] = { 18, 19, 20, 21, 24, 30, 100, 1000 };
    const struct Layout *l;
    struct CoreAuto a;
    ULONG i, n, w, mode, need;

    l = &layouts[1];
    salt = 7;
    Fill(l, 0, NV);
    for (i = 0; i < sizeof(counts) / sizeof(counts[0]); i++)
        for (mode = 0; mode <= GL_POLYGON; mode++)
        {
            /* few vertices of a wide range: up to the limit, one more, far more */
            n = (ULONG) counts[i];
            w = Widest(n);
            List(GL_UNSIGNED_SHORT, 0, 3, w, n);
            Both(l, NULL, mode, 3, (LONG) n, mode != GL_LINE_LOOP, MIN);
            List(GL_UNSIGNED_SHORT, 1, 3, w + 1, n);
            Both(l, NULL, mode, 3, (LONG) n, 0, MIN);
            CHECK(w < 60000);
            List(GL_UNSIGNED_INT, 0, 0, 60000, n);
            Both(l, NULL, mode, 0, (LONG) n, 0, MIN);
            if (n < 20)
                continue;                               /* as many vertices as indices: from 20 on */
            /* the last vertex a word can name */
            List(GL_UNSIGNED_SHORT, 2, 65536 - n, n, n);
            Both(l, NULL, mode, (LONG) (65536 - n), (LONG) n, mode != GL_LINE_LOOP, MIN);
            /* longs past it: across, and all behind it */
            List(GL_UNSIGNED_INT, 2, 65536 - n / 2, n, n);
            Both(l, NULL, mode, (LONG) (65536 - n / 2), (LONG) n, mode != GL_LINE_LOOP, MIN);
            List(GL_UNSIGNED_INT, 1, 69000, n, n);
            Both(l, NULL, mode, 69000, (LONG) n, mode != GL_LINE_LOOP, MIN);
        }
    /* the stream holds it, or not: no pieces here */
    for (mode = 0; mode <= GL_POLYGON; mode++)
    {
        n = 1200;
        need = ((1000 * 24 + 31) & ~31UL) + ((n * 2 + 31) & ~31UL);
        List(GL_UNSIGNED_SHORT, 2, 0, 1000, n);
        set_stream = need;
        Both(l, SStream, mode, 0, (LONG) n, mode != GL_LINE_LOOP, MIN);
        set_stream = need - 32;
        Both(l, SStream, mode, 0, (LONG) n, 0, MIN);
    }
    List(GL_UNSIGNED_SHORT, 2, 0, 15000, 65535);
    Both(l, NULL, GL_TRIANGLES, 0, 65535, 1, MIN);
    List(GL_UNSIGNED_SHORT, 2, 0, 15000, 65536);
    Both(l, NULL, GL_TRIANGLES, 0, 65536, 0, MIN);
    List(GL_UNSIGNED_INT, 0, 0, 70000, 65535);
    Both(l, NULL, GL_TRIANGLES, 0, 65535, 0, MIN);
    /* what no array reaches is not asked to: the answer alone */
    Begin(1, MIN);
    Arrays(l);
    List(GL_UNSIGNED_INT, 0, 0x7fffffecUL, 20, 20);
    CHECK_INT(Core_AutoElements(&core, &a, GL_TRIANGLES, 20, GL_UNSIGNED_INT, ix_mem), 1);
    CHECK_INT(core.lock_first, 0x7fffffecL);
    Core_AutoDone(&core, &a);
    List(GL_UNSIGNED_INT, 0, 0x7fffffedUL, 20, 20);
    CHECK_INT(Core_AutoElements(&core, &a, GL_TRIANGLES, 20, GL_UNSIGNED_INT, ix_mem), 0);
    List(GL_UNSIGNED_INT, 0, 0xffffffecUL, 20, 20);
    CHECK_INT(Core_AutoElements(&core, &a, GL_TRIANGLES, 20, GL_UNSIGNED_INT, ix_mem), 0);
    CHECK_INT(Core_AutoElements(&core, &a, GL_TRIANGLES, 20, GL_UNSIGNED_INT, NULL), 0);
    CHECK_INT(core.lock_count, 0);
    ix_list = NULL;
}

/* The scan by itself, eight at a time: the smallest and the largest index at
 * every place of lists of every length up to 41, from every alignment, and
 * one index that makes the range too wide at every place */
static void PutIx(ULONG type, ULONG at, ULONG v)
{
    if (type == GL_UNSIGNED_SHORT)
        ((UWORD *) (void *) ix_mem)[at] = (UWORD) v;
    else if (type == GL_UNSIGNED_BYTE)
        ((UBYTE *) (void *) ix_mem)[at] = (UBYTE) v;
    else
        ix_mem[at] = v;
}

static ULONG Scan(ULONG type, ULONG from, ULONG n, ULONG lo, ULONG hi, ULONG last)
{
    const UBYTE *p;
    struct CoreAuto a;
    ULONG on;

    p = (const UBYTE *) (const void *) ix_mem
      + from * (type == GL_UNSIGNED_SHORT ? 2 : type == GL_UNSIGNED_BYTE ? 1 : sizeof(ULONG));
    on = Core_AutoElements(&core, &a, GL_TRIANGLES, (LONG) n, type, p);
    if (on)
    {
        if (core.lock_first != (LONG) lo || core.lock_count != (LONG) (hi - lo + 1) || a.last != last)
            printf("  %lu indices of 0x%lx from %lu: %ld, %ld and %lu, not %lu, %lu and %lu\n", (unsigned long) n,
                   (unsigned long) type, (unsigned long) from, (long) core.lock_first, (long) core.lock_count,
                   (unsigned long) a.last, (unsigned long) lo, (unsigned long) (hi - lo + 1), (unsigned long) last);
        CHECK_INT(core.lock_first, lo);
        CHECK_INT(core.lock_count, hi - lo + 1);
        CHECK_INT(a.last, last);
        Core_AutoDone(&core, &a);
    }
    CHECK_INT(core.lock_count, 0);
    return on;
}

static void test_ixscan(void)
{
    ULONG t, type, from, n, i, k, m, base;

    what = "ixscan";
    salt = 0;
    Fill(&layouts[1], 0, 1100);
    Begin(1, 1);                                        /* 1 + 4 * range < 11 * n */
    Arrays(&layouts[1]);
    for (t = 0; t < 3; t++)
        for (from = 0; from < 4; from++)
            for (n = 4; n <= 41; n++)
            {
                type = ix_types[t];
                base = (type == GL_UNSIGNED_BYTE) ? 100 : 1000;
                for (i = 0; i < n; i++)
                    PutIx(type, from + i, base);
                CHECK_INT(Scan(type, from, n, base, base, base), 1);
                for (k = 0; k < n; k++)
                    for (m = 0; m < n; m++)
                        if (k != m)
                        {
                            PutIx(type, from + k, base - 3);
                            PutIx(type, from + m, base + 5);
                            CHECK_INT(Scan(type, from, n, base - 3, base + 5,
                                           k == n - 1 ? base - 3 : m == n - 1 ? base + 5 : base), 1);
                            PutIx(type, from + k, base);
                            PutIx(type, from + m, base);
                        }
                for (k = 0; k < n; k++)
                {
                    /* the widest there may be, one more, up and down */
                    m = (11 * n - 2) / 4;
                    if (type == GL_UNSIGNED_BYTE && m > 100)
                        m = 100;
                    PutIx(type, from + k, base + m - 1);
                    CHECK_INT(Scan(type, from, n, base, base + m - 1, k == n - 1 ? base + m - 1 : base), 1);
                    PutIx(type, from + k, base - (m - 1));
                    CHECK_INT(Scan(type, from, n, base - (m - 1), base, k == n - 1 ? base - (m - 1) : base), 1);
                    if (type != GL_UNSIGNED_BYTE || m < 100)
                    {
                        PutIx(type, from + k, base + m);
                        CHECK_INT(Scan(type, from, n, 0, 0, 0), 0);
                        PutIx(type, from + k, base - m);
                        CHECK_INT(Scan(type, from, n, 0, 0, 0), 0);
                    }
                    PutIx(type, from + k, base);
                }
            }
    /* a word's ends, and longs whose distance does not fit a word: a long
     * list is allowed that range, 16-bit indices are not */
    for (i = 0; i < 30000; i++)
        PutIx(GL_UNSIGNED_SHORT, i, 1 + i % 100);
    PutIx(GL_UNSIGNED_SHORT, 29990, 0xffff);
    CHECK_INT(Scan(GL_UNSIGNED_SHORT, 0, 30000, 1, 0xffff, 100), 1);
    PutIx(GL_UNSIGNED_SHORT, 29991, 0);
    CHECK_INT(Scan(GL_UNSIGNED_SHORT, 0, 30000, 0, 0, 0), 0);
    for (i = 0; i < 30000; i++)
        PutIx(GL_UNSIGNED_INT, i, 500 + i % 100);
    PutIx(GL_UNSIGNED_INT, 29999, 500 + 0xfffe);
    CHECK_INT(Scan(GL_UNSIGNED_INT, 0, 30000, 500, 500 + 0xfffe, 500 + 0xfffe), 1);
    PutIx(GL_UNSIGNED_INT, 29999, 500 + 0xffff);
    CHECK_INT(Scan(GL_UNSIGNED_INT, 0, 30000, 0, 0, 0), 0);
    PutIx(GL_UNSIGNED_INT, 29999, 500 + 0x40000000UL);    /* four times that is little again */
    CHECK_INT(Scan(GL_UNSIGNED_INT, 0, 30000, 0, 0, 0), 0);
    ix_list = NULL;
}

static void test_ixerrors(void)
{
    static const struct { ULONG mode; LONG count; ULONG type; ULONG err; } e[] = {
        { GL_TRIANGLES, -1, GL_UNSIGNED_SHORT, GL_INVALID_VALUE },
        { GL_TRIANGLES, -70000, GL_UNSIGNED_SHORT, GL_INVALID_VALUE },
        { GL_POLYGON + 1, 30, GL_UNSIGNED_SHORT, GL_INVALID_ENUM }, { 0x1234, 30, GL_UNSIGNED_INT, GL_INVALID_ENUM },
        { GL_TRIANGLES, 30, GL_FLOAT, GL_INVALID_ENUM }, { GL_TRIANGLES, 30, GL_SHORT, GL_INVALID_ENUM },
        { GL_TRIANGLES, 0, GL_UNSIGNED_SHORT, GL_NO_ERROR }
    };
    ULONG i, way;
    float col[2][4];

    salt = 0;
    Fill(&layouts[1], 0, 100);
    List(GL_UNSIGNED_INT, 0, 0, 30, 30);
    for (i = 0; i < sizeof(e) / sizeof(e[0]); i++)
    {
        what = "errors, elements";
        for (way = 0; way < 2; way++)
        {
            Begin(way, MIN);
            Arrays(&layouts[1]);
            CHECK_INT(DrawIx(e[i].mode, e[i].count, e[i].type, ix_mem), 0);
            CHECK_HEX(Core_GetError(&core), e[i].err);
            End(way);
        }
        CHECK_INT(Differ(0), 0);
        CHECK(SameStream());
        CHECK_INT(rec[1].prims, 0);
    }
    for (i = 0; i < 2; i++)
    {
        what = i ? "no vertex array, elements" : "inside glBegin, elements";
        for (way = 0; way < 2; way++)
        {
            Begin(way, MIN);
            Arrays(&layouts[1]);
            if (i)
                Core_EnableClientState(&core, GL_VERTEX_ARRAY, 0);
            else
                Core_Begin(&core, GL_TRIANGLES);
            CHECK_INT(DrawIx(GL_TRIANGLES, 30, GL_UNSIGNED_INT, ix_mem), 0);
            CHECK_HEX(Core_GetError(&core), i ? GL_NO_ERROR : GL_INVALID_OPERATION);
            if (!i)
                Core_End(&core);
            End(way);
        }
        CHECK_INT(Differ(0), 0);
        CHECK(SameStream());
    }
    /* a program that is not valid: one error, nothing drawn, the current
     * colour the program's own still */
    for (way = 0; way < 2; way++)
    {
        what = "refused, elements";
        Begin(way, MIN);
        Arrays(&layouts[1]);
        Core_Color4ub(&core, 1, 2, 3, 4);
        VProg_Enable(&core, 1);
        CHECK_INT(DrawIx(GL_TRIANGLES, 30, GL_UNSIGNED_INT, ix_mem), way);
        CHECK_HEX(Core_GetError(&core), GL_INVALID_OPERATION);
        CHECK_HEX(Core_GetError(&core), GL_NO_ERROR);
        CHECK_INT(core.lock_count, 0);
        Core_GetFloatv(&core, GL_CURRENT_COLOR, col[way]);
        VProg_Enable(&core, 0);
        End(way);
    }
    CHECK_INT(Differ(0), 0);
    CHECK_INT(rec[1].prims, 0);
    CHECK_INT(memcmp(col[0], col[1], sizeof(col[0])), 0);
    ix_list = NULL;
}

/* The list changes at its address, and the vertices, with the hints on that
 * promise the opposite; the program's own locked draw of the same list
 * between, whose promise holds */
static void test_ixchange(void)
{
    static const ULONG lay[] = { 3, 4, 2 };
    static UWORD ix[60];
    ULONG k, way, i, r, a, u;

    for (k = 0; k < 3; k++)
    {
        what = "ixchange";
        for (way = 0; way < 2; way++)
        {
            Begin(way, MIN);
            Arrays(&layouts[lay[k]]);
            Hints(1);
            a = core.static_arrays;
            u = core.static_indices;
            CHECK(a != 0 && u != 0);
            for (r = 0; r < 6; r++)
            {
                salt = 0;
                Fill(&layouts[lay[k]], 0, 60);
                for (i = 0; i < 60; i++)
                    ix[i] = (UWORD) (59 - i);
                Core_LockArrays(&core, 0, 60);
                CHECK_INT(DrawIx(GL_TRIANGLES, 60, GL_UNSIGNED_SHORT, ix), 0);
                Core_UnlockArrays(&core);
                salt = 1 + r / 2 * 2 + (r & 1) * 40;
                Fill(&layouts[lay[k]], 0, 60);
                for (i = 0; i < 60; i++)
                    ix[i] = (UWORD) ((i * (r + 1) + r) % 59);
                CHECK_INT(DrawIx(GL_TRIANGLES, 60, GL_UNSIGNED_SHORT, ix), way);
                CHECK_INT(core.static_arrays, a);
                CHECK_INT(core.static_indices, u);
                CHECK_INT(core.static_tag, 7);
                CHECK_INT(core.dynamic_arrays, 0);
                CHECK_INT(core.no_ucache, 0);
                CHECK_INT(core.lock_count, 0);
                CHECK(way == 0 || core.lk_valid == 0);
                if (r == 3)
                {
                    Catch();
                    Core_GpuIdle(&core);
                }
            }
            CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
            End(way);
        }
        CHECK_INT(Differ(0), 0);
        CHECK_INT(rec[1].indexed, 12);
        CHECK_INT(rec[0].indexed, 6);
        CHECK_INT(after[1].c.stat_uc_hits, after[0].c.stat_uc_hits);
        CHECK_INT(after[1].c.uq_n, after[0].c.uq_n);
    }
}

/* the program's locks: its draws are its own, dword for dword */
static void test_ixlock(void)
{
    const struct Layout *l;
    ULONG way, i;

    l = &layouts[2];
    salt = 4;
    Fill(l, 0, 200);
    List(GL_UNSIGNED_SHORT, 2, 3, 60, 90);
    what = "locks, elements";
    for (way = 0; way < 2; way++)
    {
        Begin(way, MIN);
        Arrays(l);
        for (i = 0; i < 3; i++)
        {
            Core_LockArrays(&core, 0, 100);
            CHECK_INT(DrawIx(GL_TRIANGLES, 90, GL_UNSIGNED_SHORT, ix_mem), 0);
            CHECK_INT(core.lock_count, 100);
            Core_UnlockArrays(&core);
            Core_LockArrays(&core, 0, 40);              /* reached out of */
            CHECK_INT(DrawIx(GL_TRIANGLES, 90, GL_UNSIGNED_SHORT, ix_mem), 0);
            CHECK_INT(core.lock_count, 40);
            Core_UnlockArrays(&core);
        }
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        End(way);
    }
    CHECK_INT(Differ(0), 0);
    CHECK(SameStream());
    for (way = 0; way < 2; way++)
    {
        Begin(way, MIN);
        Arrays(l);
        for (i = 0; i < 3; i++)
        {
            CHECK_INT(DrawIx(GL_TRIANGLES, 90, GL_UNSIGNED_SHORT, ix_mem), way);
            CHECK_INT(core.lock_count, 0);
            CHECK_INT(core.lock_first, i ? 3 : 0);
            Core_LockArrays(&core, 3, 100);
            CHECK_INT(DrawIx(GL_TRIANGLES, 90, GL_UNSIGNED_SHORT, ix_mem), 0);
            Core_UnlockArrays(&core);
            CHECK_INT(DrawIx(GL_TRIANGLES, 90, GL_UNSIGNED_SHORT, ix_mem), way);
        }
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        End(way);
    }
    CHECK_INT(Differ(0), 0);
    CHECK_INT(rec[1].indexed, rec[0].indexed + 6);
    ix_list = NULL;
}

static void test_ixdropped(void)
{
    const struct Layout *l;
    ULONG left, hit;

    l = &layouts[1];
    salt = 9;
    Fill(l, 0, 100);
    List(GL_UNSIGNED_SHORT, 2, 10, 50, 60);
    paint = 0;
    hit = 0;
    for (need_how = 0; need_how < 2; need_how++)
        for (left = 0; left < 900; left += 7)
        {
            what = "dropped, elements";
            Begin(1, MIN);
            Arrays(l);
            CHECK_INT(DrawIx(GL_TRIANGLES, 60, GL_UNSIGNED_SHORT, ix_mem), 1);
            Catch();
            out->n = out->prims = out->packets = out->indexed = 0;
            cs.need = Need;
            needs = 0;
            cs.end = cs.ptr + left;
            CHECK_INT(DrawIx(GL_TRIANGLES, 60, GL_UNSIGNED_SHORT, ix_mem), 1);
            cs.need = NULL;
            cs.end = cmd + CMD_DW;
            hit += needs != 0;
            CHECK(needs <= 1);
            CHECK_INT(core.lock_count, 0);
            CHECK_INT(core.lk_valid, 0);
            Catch();
            CHECK_INT(out->indexed, 1);
            CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
            CHECK_INT(cs.error, R2_OK);
            Checked();
        }
    CHECK(hit > 50);
    paint = 1;
    ix_list = NULL;
}

static void test_ixmemory(void)
{
    ULONG mode;

    salt = 2;
    Fill(&layouts[1], 0, 200);
    List(GL_UNSIGNED_SHORT, 2, 10, 80, 100);
    for (mode = 0; mode <= GL_POLYGON; mode++)
    {
        lost = 0;
        begins = 0;
        Both(&layouts[1], SDirect, mode, 10, 100, mode != GL_LINE_LOOP, MIN);
        CHECK(mode == GL_LINE_LOOP || begins > 0);
        lost = 1;
        Both(&layouts[1], SDirect, mode, 10, 100, 2, MIN);
        CHECK_INT(core.stat_lock_draws, 0);
        lost = 0;
    }
    ix_list = NULL;
}

static void test_ixswitch(void)
{
    ULONG n;

    what = "switch, elements";
    salt = 0;
    Fill(&layouts[1], 0, 1100);
    List(GL_UNSIGNED_SHORT, 0, 0, 200, 200);
    out = &rec[0];
    core_autoix_ask = NULL;
    core_auto_ask = NULL;
    Fresh();
    Arrays(&layouts[1]);
    CHECK_INT(core_autoix_fixed, 0);
    CHECK_INT(core_autoix_least, 0);                    /* the hook asks here until then */
    CHECK_INT(DrawIx(GL_POINTS, 17, GL_UNSIGNED_SHORT, ix_mem), 0);
    CHECK_INT(core_autoix_fixed, IX_FIXED);
    CHECK_INT(core_autoix_least, IX_LEAST);
    CHECK_INT(DrawIx(GL_POINTS, 18, GL_UNSIGNED_SHORT, ix_mem), 1);
    core_autoix_ask = Ask;
    asked = 0;
    answer = 0;                                         /* never, and glDrawArrays as ever */
    Fresh();
    Arrays(&layouts[1]);
    CHECK_INT(DrawIx(GL_POINTS, 100, GL_UNSIGNED_SHORT, ix_mem), 0);
    CHECK_INT(DrawIx(GL_POINTS, 100, GL_UNSIGNED_SHORT, ix_mem), 0);
    CHECK_INT(asked, 1);
    CHECK_HEX(core_autoix_least, NEVER);
    CHECK_INT(Locks(MIN), 1);
    answer = 1;                                         /* nearly always */
    Fresh();
    CHECK_INT(core_autoix_fixed, 0);                    /* the next context asks again */
    CHECK_INT(core_autoix_least, 0);
    Arrays(&layouts[1]);
    CHECK_INT(DrawIx(GL_POINTS, 3, GL_UNSIGNED_SHORT, ix_mem), 0);
    CHECK_INT(DrawIx(GL_POINTS, 4, GL_UNSIGNED_SHORT, ix_mem), 1);
    CHECK_INT(core_autoix_least, 4);
    CHECK_INT(asked, 2);
    answer = 700;                                       /* 1111 - 404 is more, 1100 - 400 not */
    Fresh();
    Arrays(&layouts[1]);
    CHECK_INT(DrawIx(GL_POINTS, 101, GL_UNSIGNED_SHORT, ix_mem), 1);
    CHECK_INT(DrawIx(GL_POINTS, 100, GL_UNSIGNED_SHORT, ix_mem), 0);
    CHECK_INT(core_autoix_least, 101);
    answer = 1100;                                      /* what 100 indices cost: nothing left for a range */
    Fresh();
    Arrays(&layouts[1]);
    CHECK_INT(DrawIx(GL_POINTS, 100, GL_UNSIGNED_SHORT, ix_mem), 0);
    CHECK_INT(core_autoix_least, 158);
    /* whatever it is: the least is the first list worth a lock where no
     * vertex is used twice */
    for (answer = 1; answer < 160; answer++)
    {
        Fresh();
        Arrays(&layouts[1]);
        (void) DrawIx(GL_POINTS, 4, GL_UNSIGNED_SHORT, ix_mem);
        for (n = 4; answer + 4 * n >= 11 * n; n++)
            ;
        CHECK_INT(core_autoix_least, n);
    }
    asked = 4;
    answer = 0xfffffffeUL;
    Fresh();
    Arrays(&layouts[1]);
    CHECK_INT(DrawIx(GL_POINTS, 200, GL_UNSIGNED_SHORT, ix_mem), 0);
    CHECK(core_autoix_least > 65535);
    CHECK_INT(asked, 5);
    core_auto_ask = Ask;                                /* and the other way round */
    core_autoix_ask = NULL;
    answer = 0;
    Fresh();
    Arrays(&layouts[1]);
    CHECK_INT(Locks(100), 0);
    CHECK_INT(DrawIx(GL_POINTS, 20, GL_UNSIGNED_SHORT, ix_mem), 1);
    core_auto_ask = NULL;
    ix_list = NULL;
}

/* --- the fog between the draws --------------------------------------------------- */

static void FogOn(ULONG on) { Core_Enable(&core, GL_FOG, on); }

static void FogColour(float r, float g, float b)
{
    float v[4];

    v[0] = r; v[1] = g; v[2] = b; v[3] = 1.0f;
    Core_Fogfv(&core, GL_FOG_COLOR, v, 4);
}

static void FogClear(void)
{
    VProg_Quiet(&core, 1);          /* as the library's hooks (rgltable.c, rgl31.c) */
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    VProg_Quiet(&core, 0);
}

/* what the program does ahead of draw i; the draws and clears so far that
 * have another fog than the one before them */
#define FOGSTEPS 11
static ULONG FogStep(ULONG i)
{
    static const ULONG changes[FOGSTEPS] = { 0, 1, 2, 2, 3, 4, 6, 7, 8, 9, 11 };
    float v;

    switch (i)
    {
        case 1: FogOn(1); break;
        case 2: FogColour(0.0f, 1.0f, 0.0f); break;
        case 3: v = 7.0f; Core_Fogfv(&core, GL_FOG_END, &v, 1); break;     /* no switch */
        case 4: FogOn(0); break;
        case 5: FogOn(1); FogColour(0.0f, 0.0f, 1.0f); break;
        case 6: FogClear(); break;                              /* off for the clear, on again */
        case 7: FogOn(0); FogClear(); break;                    /* the clear brings it to the card */
        case 8: FogClear(); FogOn(1); break;
        case 9: FogColour(1.0f, 0.0f, 0.0f); break;
        case 10: FogOn(0); FogClear(); FogOn(1); break;         /* off for the clear alone */
        default: break;
    }
    return changes[i];
}

static ULONG FogBad(ULONG way, ULONG changes)
{
    struct FogRuleState fog;
    ULONG bad;

    memset(&fog, 0, sizeof(fog));
    bad = FogRule(&fog, cmd, (ULONG) (cs.ptr - cmd), cs.swap);
    if (fog.changes != changes || bad != 0)
        printf("  %s, %s: %lu switches of %lu without the group\n", what, way ? "own locks" : "no locks",
               (unsigned long) bad, (unsigned long) fog.changes);
    CHECK_INT(fog.changes, changes);
    return bad;
}

/* A draw behind every step, and a small one the old way behind every second:
 * all the draws the same with and without locks of their own, registers
 * included, and none with another fog without the group. stream: bytes of
 * it, too few for the draw in one piece; 0: as it is */
static void FogDraws(const struct Layout *l, Fn state, const char *name, ULONG elements, ULONG count, ULONG stream)
{
    static char text[120];
    ULONG way, i, n, changes;

    snprintf(text, sizeof(text), "fog, %s, %s, %s, count %lu", elements ? "elements" : "arrays", l->name, name,
             (unsigned long) count);
    what = text;
    paint = count <= 60;
    changes = 0;
    for (way = 0; way < 2; way++)
    {
        Begin(way, MIN);
        Core_Color4ub(&core, 200, 150, 100, 250);
        Arrays(l);
        if (state != NULL)
            state(l);
        if (stream != 0)
            core.stream_size = stream;
        FogColour(1.0f, 0.0f, 0.0f);
        for (i = 0; i < FOGSTEPS; i++)
        {
            changes = FogStep(i);
            n = core.stat_lock_draws;
            if (elements)
                CHECK_INT(DrawIx(GL_TRIANGLES, (LONG) count, ix_type, ix_list), way);
            else
                Draw(GL_TRIANGLES, 6, (LONG) count);
            CHECK((core.stat_lock_draws != n) == way);
            if (i & 1)
                Draw(GL_TRIANGLES, 3, 3);
            CHECK_INT(core.lock_count, 0);
        }
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        End(way);
        CHECK_INT(FogBad(way, changes), 0);
    }
    CHECK_INT(rec[0].indexed, 0);
    CHECK(stream != 0 ? rec[1].indexed >= 3 * FOGSTEPS : rec[1].indexed == FOGSTEPS);
    CHECK_INT(Differ(0), 0);
    paint = 1;
}

/* The frame lost, or its state forgotten, somewhere in the draw behind a
 * switch: what comes afterwards has the group. (Not here: the fog switched off
 * in a buffer that never ran. PP_CNTL goes out alone then, on a card that
 * card.c found idle.) */
static void FogDropped(ULONG elements)
{
    struct FogRuleState fog;
    ULONG left, k, hit;

    what = "fog, dropped";
    paint = 0;
    hit = 0;
    for (need_how = 0; need_how < 2; need_how++)
        for (k = 0; k < 3; k++)
            for (left = 0; left < 900; left += 7)
            {
                Begin(1, MIN);
                Arrays(&layouts[1]);
                FogOn(k != 0);
                Draw(GL_TRIANGLES, 0, 60);
                memset(&fog, 0, sizeof(fog));
                CHECK_INT(FogRule(&fog, cmd, (ULONG) (cs.ptr - cmd), cs.swap), 0);
                Catch();
                R2Cs_InitBuffer(&cs, cmd, CMD_DW, 1);
                ran = 0;
                if (k == 0)
                    FogOn(1);
                else if (k == 1)
                    FogColour(0.0f, 0.0f, 1.0f);
                else
                    FogClear();
                cs.need = Need;
                needs = 0;
                cs.end = cs.ptr + left;
                if (elements)
                    CHECK_INT(DrawIx(GL_TRIANGLES, 60, ix_type, ix_list), 1);
                else
                    Draw(GL_TRIANGLES, 0, 60);
                cs.need = NULL;
                cs.end = cmd + CMD_DW;
                hit += needs != 0;
                CHECK(needs <= 1);
                CHECK_INT(FogRule(&fog, cmd, (ULONG) (cs.ptr - cmd), cs.swap), 0);
                CHECK_INT(fog.on, 1);
                CHECK_HEX(fog.color, (3UL << 25) | (k == 1 ? 0x0000ffUL : 0UL));
                CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
                CHECK_INT(cs.error, R2_OK);
                Checked();
            }
    CHECK(hit > 150);
    paint = 1;
}

static void Fogs(ULONG elements)
{
    static const struct { const char *name; Fn fn; } states[] = {
        { "nothing", NULL }, { "a program", SProg }, { "a shader", SShader }, { "both", SBoth },
        { "a framebuffer", SFbo }, { "a program into it", SFboProg }
    };
    static const ULONG lay[] = { 0, 1, 4 };
    ULONG i, k;

    salt = 11;
    for (k = 0; k < sizeof(lay) / sizeof(lay[0]); k++)
    {
        Fill(&layouts[lay[k]], 0, 1300);
        List(GL_UNSIGNED_SHORT, 2, 10, 50, 60);
        for (i = 0; i < sizeof(states) / sizeof(states[0]); i++)
        {
            FogDraws(&layouts[lay[k]], states[i].fn, states[i].name, elements, 60, 0);
            if (!elements)
                FogDraws(&layouts[lay[k]], states[i].fn, states[i].name, 0, 1200, 6144);    /* in pieces */
        }
    }
    Fill(&layouts[1], 0, 100);
    FogDropped(elements);
    ix_list = NULL;
}

static void test_fog(void) { Fogs(0); }
static void test_ixfog(void) { Fogs(1); }

/* test_autolock [name]: that test only */
int main(int argc, char **argv)
{
    static const struct { const char *name; void (*fn)(void); } tests[] = {
        { "modes", test_modes }, { "layouts", test_layouts }, { "states", test_states },
        { "limits", test_limits }, { "errors", test_errors }, { "changing", test_changing },
        { "lock", test_lock }, { "dropped", test_dropped }, { "memory", test_memory },
        { "switch", test_switch }, { "fog", test_fog },
        { "ixmodes", test_ixmodes }, { "ixlayouts", test_ixlayouts }, { "ixstates", test_ixstates },
        { "ixrange", test_ixrange }, { "ixscan", test_ixscan }, { "ixerrors", test_ixerrors }, { "ixchange", test_ixchange },
        { "ixlock", test_ixlock }, { "ixdropped", test_ixdropped }, { "ixmemory", test_ixmemory },
        { "ixswitch", test_ixswitch }, { "ixfog", test_ixfog }
    };
    struct CoreFSArg a;
    const char *why;
    ULONG i, f;

    arena = (UBYTE *) malloc(ARENA);
    vram = (ULONG *) calloc(1, VRAM_SIZE);
    old_cmd = (ULONG *) malloc(sizeof(cmd));
    varr = (UBYTE *) calloc(NV, 32);
    carr = (UBYTE *) calloc(NV, 32);
    narr = (UBYTE *) calloc(NV, 12);
    for (i = 0; i < 3; i++)
        tarr[i] = (UBYTE *) calloc(NV, 32);
    if (arena == NULL || vram == NULL || old_cmd == NULL || varr == NULL || carr == NULL || narr == NULL
        || tarr[0] == NULL || tarr[1] == NULL || tarr[2] == NULL)
        return 1;
    memset(&prog, 0, sizeof(prog));
    CHECK_INT(VProg_Load(&prog, vp_transform, sizeof(vp_transform), &why), 0);
    a.index = GL_PRIMARY_COLOR;
    a.rep = GL_NONE;
    a.mod = 0;
    FShader_Init(&fs);
    CHECK_INT(FShader_Begin(&fs), 0);
    CHECK_INT(FShader_ColorOp(&fs, R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, GL_NONE, 0, 1, &a), 0);
    CHECK_INT(FShader_AlphaOp(&fs, R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, 0, 1, &a), 0);
    CHECK_INT(FShader_End(&fs), 0);
    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
    {
        if (argc > 1 && strcmp(argv[1], tests[i].name) != 0)
            continue;
        f = (ULONG) tk_fail;
        tests[i].fn();
        printf("  %-9s %s\n", tests[i].name, (ULONG) tk_fail == f ? "ok" : "FAILED");
        fflush(stdout);
    }
    VProg_Free(&core);
    Core31_Free(&core);
    Core_Free(&core);
    return tk_done("test_autolock");
}
