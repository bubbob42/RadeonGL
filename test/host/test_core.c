/*
 * test_core.c -- host tests for the GL core (src/core): GL call sequences
 * in, R200 packets out, every stream through the packet checker.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include "core.h"
#include "coreint.h"
#include "r2check.h"
#include "r2pm4.h"
#include "r200reg.h"
#include "simcp.h"
#include "vtxfast.h"
#include "vtxlit.h"
#include "gtframe.h"
#include "core31.h"

#define W_          640
#define H_          480
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00300000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00400000UL
#define FENCE_REG   R_SCRATCH_REG2
#define SCREEN_GPU  0x01000000UL

#define BIG_GPU     0x02000000UL     /* test_ucache_grow's heap: past SCREEN_GPU's range */
#define BIG_SIZE    0x02000000UL

static ULONG stream[400000];
static ULONG vram[BIG_SIZE / 4];
static ULONG heap_gpu = TEX_GPU;    /* the heap Fresh gives the core (BIG_* for the */
static ULONG heap_size = TEX_SIZE;  /* growing cache's tests, TEX_* for every other) */
static ULONG raw_fail_from;         /* HostAllocRaw refuses this many bytes and more (0: never) */
static ULONG raw_fail_once;         /* ... or its next call alone */
static struct Core core;
static struct R2Cs cs;
static ULONG idle_waits;
static ULONG vram_held;         /* a VRAM hook's lock is held now */
static ULONG idle_in_lock;      /* idle waits (flushes) while one was */
static void (*idle_hook)(void); /* called at an idle wait: what was emitted has been drawn */

static APTR HostAlloc(APTR env, ULONG size)
{
    (void) env;
    return calloc(1, size);
}

/* CoreEnv alloc_raw: the bytes are not zeroed in the library either, so
 * fill them with a pattern no draw writes: an index 0xa5a5 lies past every
 * lock, so the checker and SameAsGl refuse a read of an unwritten byte */
static APTR HostAllocRaw(APTR env, ULONG size)
{
    APTR p;

    (void) env;
    if (raw_fail_from != 0 && size >= raw_fail_from)
        return NULL;
    if (raw_fail_once)
    {
        raw_fail_once = 0;
        return NULL;
    }
    p = malloc(size);
    if (p != NULL)
        memset(p, 0xa5, size);
    return p;
}

static void HostFree(APTR env, APTR mem, ULONG size)
{
    (void) env;
    (void) size;
    free(mem);
}

static LONG HostIdle(APTR env)
{
    (void) env;
    idle_waits++;
    if (vram_held)
        idle_in_lock++;
    if (idle_hook != NULL)
        idle_hook();
    return 0;
}

static void Target(struct CoreTarget *t)
{
    t->width = W_;
    t->height = H_;
    t->color_gpu = COLOR_GPU;
    t->color_pitch = W_;
    t->color_format = R_COLOR_FORMAT_RGB565;
    t->depth_gpu = DEPTH_GPU;
    t->depth_pitch = W_;
}

static void Env(struct CoreEnv *e)
{
    e->alloc = HostAlloc;
    e->alloc_raw = HostAllocRaw;
    e->free = HostFree;
    e->wait_idle = HostIdle;
    e->env = NULL;
}

static void Fresh(ULONG swap)
{
    struct CoreTarget t;
    struct CoreEnv e;

    Core_Free(&core);
    memset(&core, 0, sizeof(core));     /* Core_Init's promise (core.h) */
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, swap);
    Target(&t);
    Env(&e);
    CHECK_INT(Core_Init(&core, &cs, &e, &t, heap_gpu, vram, heap_size), GL_NO_ERROR);
    idle_waits = 0;
}

/* the checker reads every index of an indexed draw from the heap */
static LONG Peek(APTR ctx, ULONG gpu, ULONG *val)
{
    (void) ctx;
    if (gpu < heap_gpu || gpu - heap_gpu + 4 > heap_size)
        return -1;
    *val = vram[(gpu - heap_gpu) / 4];
    return 0;
}

static void Cfg(struct R2ChkCfg *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->range[0].gpu = COLOR_GPU; cfg->range[0].size = W_ * H_ * 2;
    cfg->range[0].kinds = R2K_COLOR | R2K_TEXTURE;     /* the present reads it */
    cfg->range[1].gpu = DEPTH_GPU; cfg->range[1].size = W_ * H_ * 2; cfg->range[1].kinds = R2K_DEPTH;
    cfg->range[2].gpu = heap_gpu;  cfg->range[2].size = heap_size;
    cfg->range[2].kinds = R2K_TEXTURE | R2K_VERTEX | R2K_INDEX;    /* textures, the stream */
    cfg->range[3].gpu = SCREEN_GPU; cfg->range[3].size = 1024 * 768 * 4; cfg->range[3].kinds = R2K_COLOR;
    cfg->nranges = 4;
    cfg->fence_reg = FENCE_REG;
    cfg->peek = Peek;
    cfg->peek_ctx = NULL;
}

/* Where Collect starts: a frame's draws only, checked before the next
 * frame may reuse what they read (test_ucache). */
static ULONG collect_from;
/* Where Checked starts reading indices (0: everywhere). The draws before
 * it are run for their state only: video RAM has moved on since -- an
 * upload cache entry no longer drawn may be written over -- and they were
 * checked in their own frame (test_ucache_live, test_ucache_clock). */
static ULONG check_from;

static LONG Checked(struct R2ChkState *st)
{
    struct R2ChkCfg cfg;
    struct R2ChkError err;
    LONG e;

    Cfg(&cfg);
    R2Chk_Reset(st);
    e = R2CE_OK;
    if (check_from != 0 && check_from <= (ULONG) (cs.ptr - stream))
    {
        cfg.peek = NULL;
        e = R2Chk_Run(&cfg, st, stream, check_from, cs.swap, 0, &err);
        st->index_unchecked = 0;        /* checked in their own frames */
        Cfg(&cfg);
        if (e == R2CE_OK)
            e = R2Chk_Run(&cfg, st, stream + check_from, (ULONG) (cs.ptr - stream) - check_from,
                          cs.swap, check_from, &err);
    }
    else
        e = R2Chk_Run(&cfg, st, stream, (ULONG) (cs.ptr - stream), cs.swap, 0, &err);
    if (e != R2CE_OK)
        printf("  checker: %s at %lu what 0x%lx value 0x%lx\n", R2Chk_ErrorName(e),
               (unsigned long) err.at, (unsigned long) err.what, (unsigned long) err.value);
    return e;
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

/* --- Rebuilding primitives from the packets ------------------------------------ */

#define MAXP 8192
static LONG got[MAXP][3];
static LONG want[MAXP][3];
static int ngot, nwant;
static ULONG packets_seen;

/* A triangle with its winding, rotated so the smallest id leads; a line
 * as an ordered pair (lines have no winding). */
static void Add(LONG (*l)[3], int *n, LONG a, LONG b, LONG c, int line)
{
    LONG t;

    if (line)
    {
        if (a > b) { t = a; a = b; b = t; }
        c = -1;
    }
    else
    {
        if (a == b || b == c || a == c)
            return;                 /* degenerate: draws nothing */
        while (a > b || a > c)
        {
            t = a; a = b; b = c; c = t;
        }
    }
    l[*n][0] = a;
    l[*n][1] = b;
    l[*n][2] = c;
    (*n)++;
}

static void Expand(LONG (*l)[3], int *n, ULONG prim, const LONG *v, ULONG cnt)
{
    ULONG i;

    switch (prim)
    {
        case R_VF_PRIM_LINES:
            for (i = 0; i + 1 < cnt; i += 2) Add(l, n, v[i], v[i + 1], 0, 1);
            break;
        case R_VF_PRIM_LINE_STRIP:
            for (i = 0; i + 1 < cnt; i++) Add(l, n, v[i], v[i + 1], 0, 1);
            break;
        case R_VF_PRIM_TRIANGLES:
            for (i = 0; i + 2 < cnt; i += 3) Add(l, n, v[i], v[i + 1], v[i + 2], 0);
            break;
        case R_VF_PRIM_TRIANGLE_STRIP:
            for (i = 0; i + 2 < cnt; i++)
            {
                if (i & 1) Add(l, n, v[i + 1], v[i], v[i + 2], 0);
                else       Add(l, n, v[i], v[i + 1], v[i + 2], 0);
            }
            break;
        case R_VF_PRIM_TRIANGLE_FAN:
        case R_VF_PRIM_POLYGON:
            for (i = 1; i + 1 < cnt; i++) Add(l, n, v[0], v[i], v[i + 1], 0);
            break;
        case R_VF_PRIM_QUADS:
            for (i = 0; i + 3 < cnt; i += 4)
            {
                Add(l, n, v[i], v[i + 1], v[i + 2], 0);
                Add(l, n, v[i], v[i + 2], v[i + 3], 0);
            }
            break;
        case R_VF_PRIM_QUAD_STRIP:
            for (i = 0; i + 3 < cnt; i += 2)
            {
                Add(l, n, v[i], v[i + 1], v[i + 3], 0);
                Add(l, n, v[i], v[i + 3], v[i + 2], 0);
            }
            break;
        case R_VF_PRIM_POINTS:
        case R_VF_PRIM_POINT_SPRITES:
            for (i = 0; i < cnt; i++) Add(l, n, v[i], v[i], 0, 1);
            break;
    }
}

/* A heap dword as the core stored it, in the stream's byte order. */
static ULONG HeapV(ULONG gpu)
{
    ULONG v;

    v = vram[(gpu - heap_gpu) / 4];
    return cs.swap ? R2Cs_Swap32(v) : v;
}

/* Every draw in the stream (immediate packets, and indexed draws from the
 * arrays in the heap), its vertices' x as ids. */
static void Collect(void)
{
    ULONG i;
    ULONG n;
    ULONG h;
    ULONG cntl;
    ULONG nv;
    ULONG vd;
    ULONG k;
    ULONG aos_gpu;
    ULONG aos_stride;
    ULONG pend_cntl;
    ULONG ix;
    ULONG a;
    LONG ids[4096];

    aos_gpu = 0;
    aos_stride = 0;
    pend_cntl = 0;

    ngot = 0;
    packets_seen = 0;
    n = (ULONG) (cs.ptr - stream);
    i = collect_from;
    while (i < n)
    {
        h = V(i);
        if (R2_PKT_TYPE(h) == 2)
        {
            i++;
            continue;
        }
        if (R2_PKT_TYPE(h) == 3 && R2_PKT3_OPCODE(h) == R2_OP_3D_DRAW_IMMD_2)
        {
            cntl = V(i + 1);
            nv = cntl >> 16;
            vd = R2_PKT_COUNT(h) / nv;
            for (k = 0; k < nv && k < 4096; k++)
                ids[k] = (LONG) F(V(i + 2 + k * vd));
            if ((cntl & R_VF_PRIM_MASK) != R_VF_PRIM_RECT_LIST)
            {
                Expand(got, &ngot, cntl & R_VF_PRIM_MASK, ids, nv);
                packets_seen++;
            }
        }
        if (R2_PKT_TYPE(h) == 3 && R2_PKT3_OPCODE(h) == R2_OP_3D_LOAD_VBPNTR)
        {
            aos_stride = (V(i + 2) >> 8) & 0x7f;    /* one array: the whole vertex */
            aos_gpu = V(i + 3);
        }
        if (R2_PKT_TYPE(h) == 3 && R2_PKT3_OPCODE(h) == R2_OP_3D_DRAW_INDX_2)
            pend_cntl = V(i + 1);
        if (R2_PKT_TYPE(h) == 3 && R2_PKT3_OPCODE(h) == R2_OP_INDX_BUFFER)
        {
            nv = pend_cntl >> 16;
            for (k = 0; k < nv && k < 4096; k++)
            {
                a = V(i + 2) + 4 * (k / 2);
                ix = (k & 1) ? HeapV(a) >> 16 : HeapV(a) & 0xffffUL;
                ids[k] = (LONG) F(HeapV(aos_gpu + 4 * aos_stride * ix));
            }
            Expand(got, &ngot, pend_cntl & R_VF_PRIM_MASK, ids, nv);
            packets_seen++;
        }
        i += 2 + R2_PKT_COUNT(h);
    }
}

static int Cmp(const void *a, const void *b)
{
    const LONG *x = (const LONG *) a;
    const LONG *y = (const LONG *) b;
    int k;

    for (k = 0; k < 3; k++)
        if (x[k] != y[k])
            return x[k] < y[k] ? -1 : 1;
    return 0;
}

static ULONG GlToHw(ULONG mode)
{
    static const ULONG m[10] = { R_VF_PRIM_POINT_SPRITES, R_VF_PRIM_LINES, R_VF_PRIM_LINE_STRIP,
        R_VF_PRIM_LINE_STRIP, R_VF_PRIM_TRIANGLES, R_VF_PRIM_TRIANGLE_STRIP,
        R_VF_PRIM_TRIANGLE_FAN, R_VF_PRIM_QUADS, R_VF_PRIM_QUAD_STRIP, R_VF_PRIM_POLYGON };
    return m[mode];
}

/* Draw mode with n vertices (x = vertex number), rebuild what was drawn
 * from the packets, compare with what GL draws for it. */
static int SamePrims(ULONG mode, ULONG n)
{
    LONG ids[4096];
    ULONG i;
    struct R2ChkState st;

    Fresh(1);
    Core_Begin(&core, mode);
    for (i = 0; i < n; i++)
        Core_Vertex3f(&core, (float) i, 0.0f, 0.0f);
    Core_End(&core);
    if (Checked(&st) != R2CE_OK)
        return 0;
    Collect();
    nwant = 0;
    for (i = 0; i < n; i++)
        ids[i] = (LONG) i;
    /* GL's ignored incomplete tail: what Whole() keeps */
    if (mode == GL_LINE_LOOP)
    {
        if (n >= 2)
        {
            Expand(want, &nwant, R_VF_PRIM_LINE_STRIP, ids, n);
            Add(want, &nwant, ids[n - 1], ids[0], 0, 1);
        }
    }
    else
    {
        ULONG k = n;
        if (mode == GL_LINES) k &= ~1UL;
        if (mode == GL_TRIANGLES) k -= k % 3;
        if (mode == GL_QUADS) k &= ~3UL;
        if (mode == GL_QUAD_STRIP) k = k >= 4 ? (k & ~1UL) : 0;
        Expand(want, &nwant, GlToHw(mode), ids, k);
    }
    if (ngot != nwant)
    {
        printf("  mode %lu n %lu: %d drawn, %d wanted\n", (unsigned long) mode,
               (unsigned long) n, ngot, nwant);
        return 0;
    }
    qsort(got, (size_t) ngot, sizeof(got[0]), Cmp);
    qsort(want, (size_t) nwant, sizeof(want[0]), Cmp);
    if (memcmp(got, want, (size_t) ngot * sizeof(got[0])) != 0)
    {
        printf("  mode %lu n %lu: different primitives\n", (unsigned long) mode, (unsigned long) n);
        return 0;
    }
    return 1;
}

static void test_splits(void)
{
    static const ULONG lens[] = { 0, 1, 2, 3, 4, 5, 255, 256, 257, 258, 259, 511, 512, 513, 600, 1001 };
    ULONG mode;
    ULONG i;
    int ok;

    for (mode = GL_POINTS; mode <= GL_POLYGON; mode++)
    {
        ok = 1;
        for (i = 0; i < sizeof(lens) / sizeof(lens[0]); i++)
            if (!SamePrims(mode, lens[i]))
                ok = 0;
        CHECK(ok);
    }
    /* a long strip really was split, with its winding kept */
    SamePrims(GL_TRIANGLE_STRIP, 600);
    CHECK(core.stat_splits >= 2);
    CHECK(packets_seen >= 3);
}

/* --- A first triangle, byte for byte -------------------------------------------- */

static void test_triangle(void)
{
    struct R2ChkState st;
    ULONG n;
    ULONG i;
    ULONG h;
    ULONG found;

    Fresh(1);
    Core_Viewport(&core, 0, 0, W_, H_);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Frustum(&core, -1, 1, -1, 1, 1, 100);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Core_Enable(&core, GL_DEPTH_TEST, 1);
    Core_Begin(&core, GL_TRIANGLES);
    Core_Color4ub(&core, 0x11, 0x22, 0x33, 0x44);
    Core_Vertex3f(&core, -1.0f, -1.0f, -5.0f);
    Core_Vertex3f(&core, 1.0f, -1.0f, -5.0f);
    Core_Vertex3f(&core, 0.0f, 1.0f, -5.0f);
    Core_End(&core);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_INT(st.draws, 2);             /* the clear and the triangle */
    /* the triangle's packet: last IMMD in the stream */
    n = (ULONG) (cs.ptr - stream);
    found = 0;
    for (i = 0; i < n; i += (R2_PKT_TYPE(h) == 2) ? 1 : 2 + R2_PKT_COUNT(h))
    {
        h = V(i);
        if (R2_PKT_TYPE(h) == 3 && R2_PKT3_OPCODE(h) == R2_OP_3D_DRAW_IMMD_2)
            found = i;
    }
    CHECK_HEX(V(found), R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 12));
    CHECK_HEX(V(found + 1), R_VF_PRIM_TRIANGLES | R_VF_COLOR_ORDER_RGBA | R_VF_TCL_OUTPUT_VTX_ENABLE
                            | R_VF_PRIM_WALK_RING | (3UL << 16));
    CHECK_HEX(V(found + 2), R2Cs_FloatBits(-1.0f));
    CHECK_HEX(V(found + 4), R2Cs_FloatBits(-5.0f));
    /* colour as the GPU reads it: a << 24 | b << 16 | g << 8 | r */
    CHECK_HEX(V(found + 5), 0x44332211UL);
    CHECK_INT(core.stat_prims, 1);
}

/* --- Lighting (light.c, 2026-11-07) ---------------------------------------------- */

static ULONG DrawStates(ULONG *hash, ULONG max);
static ULONG LastReg(ULONG reg);
static void Draw1(void);
static ULONG vecmem[256 * 4];
static ULONG scalmem[256];

static int NearF(ULONG bits, float want)
{
    float f;

    f = F(bits);
    return f > want - 0.0005f && f < want + 0.0005f;
}

/* The TCL's light state as the stream leaves it: the light and its eye
 * position, the normal matrix of a rotated and scaled modelview, the
 * material, glColorMaterial's sources, normals in every vertex (immediate
 * and arrays), locked arrays the immediate way, and lighting off again. */
static void test_lighting(void)
{
    struct R2ChkState st;
    static const float lpos[4] = { 0.0f, 0.0f, 1.0f, 0.0f };
    static const float ldif[4] = { 0.5f, 0.25f, 1.0f, 1.0f };
    static const float mdif[4] = { 0.1f, 0.2f, 0.3f, 0.4f };
    static const float norms[9] = { 0, 0, 1, 0, 1, 0, 1, 0, 0 };
    static const float pos[9] = { -1, -1, -5, 1, -1, -5, 0, 1, -5 };
    ULONG hash[4];
    ULONG n;
    ULONG i;
    ULONG h;
    ULONG found;
    ULONG draws0;

    Fresh(1);
    Core_Viewport(&core, 0, 0, W_, H_);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Frustum(&core, -1, 1, -1, 1, 1, 100);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Rotatef(&core, 90.0f, 0.0f, 1.0f, 0.0f);
    Core_Lightfv(&core, GL_LIGHT0, GL_POSITION, lpos, 4);   /* eye: (1, 0, 0, 0) */
    Core_Lightfv(&core, GL_LIGHT0, GL_DIFFUSE, ldif, 4);
    Core_Scalef(&core, 2.0f, 2.0f, 2.0f);
    Core_Materialfv(&core, GL_FRONT, GL_DIFFUSE, mdif, 4);
    Core_Enable(&core, GL_LIGHTING, 1);
    Core_Enable(&core, GL_LIGHT0, 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Core_Begin(&core, GL_TRIANGLES);
    Core_Color4ub(&core, 0x11, 0x22, 0x33, 0x44);
    Core_Normal3f(&core, 0.0f, 0.0f, 1.0f);
    Core_Vertex3f(&core, -1.0f, -1.0f, -5.0f);
    Core_Vertex3f(&core, 1.0f, -1.0f, -5.0f);
    Core_Vertex3f(&core, 0.0f, 1.0f, -5.0f);
    Core_End(&core);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* the vertex: position, normal, colour */
    n = (ULONG) (cs.ptr - stream);
    found = 0;
    for (i = 0; i < n; i += (R2_PKT_TYPE(h) == 2) ? 1 : 2 + R2_PKT_COUNT(h))
    {
        h = V(i);
        if (R2_PKT_TYPE(h) == 3 && R2_PKT3_OPCODE(h) == R2_OP_3D_DRAW_IMMD_2)
            found = i;
    }
    CHECK_HEX(V(found), R2_PKT3(R2_OP_3D_DRAW_IMMD_2, 21));     /* 3 x 7 dwords */
    CHECK_HEX(V(found + 4), R2Cs_FloatBits(-5.0f));
    CHECK_HEX(V(found + 7), R2Cs_FloatBits(1.0f));              /* nz */
    CHECK_HEX(V(found + 8), 0x44332211UL);
    CHECK(LastReg(R_SE_VTX_FMT_0) & R_VTX_N0);
    CHECK(LastReg(R_SE_TCL_OUTPUT_VTX_COMP_SEL) & R_OUTPUT_COLOR_0);
    CHECK(LastReg(R_SE_TCL_LIGHT_MODEL_CTL_0) & R_LIGHTING_ENABLE);
    CHECK_HEX(LastReg(R_SE_TCL_PER_LIGHT_CTL_0), 7UL);         /* light 0: on, ambient, specular */
    CHECK_HEX(LastReg(R_SE_TCL_LIGHT_MODEL_CTL_0 + 4), 0xffff1111UL);

    /* the TCL memory: light 0's diffuse, its direction, the half vector */
    (void) DrawStates(hash, 4);
    CHECK(NearF(vecmem[0x30 * 4 + 0], 0.5f) && NearF(vecmem[0x30 * 4 + 1], 0.25f));
    CHECK(NearF(vecmem[0x40 * 4 + 0], 1.0f) && NearF(vecmem[0x40 * 4 + 2], 0.0f)
          && NearF(vecmem[0x40 * 4 + 3], 0.0f));
    CHECK(NearF(vecmem[0x48 * 4 + 0], 0.70711f) && NearF(vecmem[0x48 * 4 + 2], 0.70711f));
    /* the front material's diffuse, the back's untouched */
    CHECK(NearF(vecmem[0xb2 * 4 + 0], 0.1f) && NearF(vecmem[0xb2 * 4 + 3], 0.4f));
    CHECK(NearF(vecmem[0xb6 * 4 + 0], 0.8f));
    /* the normal matrix: rows as Mesa uploads them, the inverse
     * column-major -- (R S)^-1 = R^T / 2, R_y(90) maps z to x and x to -z,
     * so its columns are (0, 0, 0.5), (0, 0.5, 0), (-0.5, 0, 0) */
    CHECK(NearF(vecmem[0x84 * 4 + 0], 0.0f) && NearF(vecmem[0x84 * 4 + 2], 0.5f));
    CHECK(NearF(vecmem[0x84 * 4 + 8], -0.5f) && NearF(vecmem[0x84 * 4 + 10], 0.0f));
    CHECK(NearF(vecmem[0x84 * 4 + 5], 0.5f));
    /* the modelview itself, row 0: (0, 0, 2, 0) */
    CHECK(NearF(vecmem[0x80 * 4 + 2], 2.0f) && NearF(vecmem[0x80 * 4 + 0], 0.0f));
    /* scalars: range cutoff big, 1 / constant attenuation 1 */
    CHECK(F(scalmem[0x28]) > 1e30f);
    CHECK(NearF(scalmem[0x30], 1.0f));

    /* glColorMaterial(GL_FRONT, GL_DIFFUSE): the front diffuse from the vertex */
    Core_ColorMaterial(&core, GL_FRONT, GL_DIFFUSE);
    Core_Enable(&core, GL_COLOR_MATERIAL, 1);
    Draw1();
    CHECK_HEX(LastReg(R_SE_TCL_LIGHT_MODEL_CTL_0 + 4), 0xffff1211UL);

    /* normals from an array, and a locked draw goes the immediate way */
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
    Core_NormalPointer(&core, GL_FLOAT, 0, norms);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_EnableClientState(&core, GL_NORMAL_ARRAY, 1);
    draws0 = core.stat_lock_draws;
    Core_LockArrays(&core, 0, 3);
    Core_DrawArrays(&core, GL_TRIANGLES, 0, 3);
    Core_UnlockArrays(&core);
    CHECK_INT(core.stat_lock_draws, draws0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    n = (ULONG) (cs.ptr - stream);
    for (i = 0; i < n; i += (R2_PKT_TYPE(h) == 2) ? 1 : 2 + R2_PKT_COUNT(h))
    {
        h = V(i);
        if (R2_PKT_TYPE(h) == 3 && R2_PKT3_OPCODE(h) == R2_OP_3D_DRAW_IMMD_2)
            found = i;
    }
    CHECK_HEX(V(found + 2 + 7 + 4), R2Cs_FloatBits(1.0f));     /* vertex 1's ny */
    CHECK_HEX(V(found + 2 + 14 + 3), R2Cs_FloatBits(1.0f));    /* vertex 2's nx */
    CHECK_INT(Checked(&st), R2CE_OK);

    /* a lit fan longer than a packet: split, its first vertex (11 dwords
     * with two texture sets would not fit first[]) carried */
    i = core.stat_splits;
    Core_Begin(&core, GL_TRIANGLE_FAN);
    Core_Normal3f(&core, 0.0f, 0.0f, 1.0f);
    for (n = 0; n < 600; n++)
        Core_Vertex3f(&core, (float) (n % 7), (float) (n % 5), -5.0f);
    Core_End(&core);
    CHECK(core.stat_splits > i);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* lighting off: no normal, the colour passes */
    Core_EnableClientState(&core, GL_NORMAL_ARRAY, 0);
    Core_Enable(&core, GL_LIGHTING, 0);
    Draw1();
    CHECK(!(LastReg(R_SE_VTX_FMT_0) & R_VTX_N0));
    CHECK(!(LastReg(R_SE_TCL_OUTPUT_VTX_COMP_SEL) & R_OUTPUT_COLOR_0));
    CHECK(!(LastReg(R_SE_TCL_LIGHT_MODEL_CTL_0) & R_LIGHTING_ENABLE));
    CHECK_INT(Checked(&st), R2CE_OK);

    /* GL's errors */
    Core_Lightfv(&core, GL_LIGHT0 + 8, GL_DIFFUSE, ldif, 4);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core_Lightfv(&core, GL_LIGHT0, GL_DIFFUSE, ldif, 1);      /* glLightf with a vector */
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core_Materialfv(&core, GL_FRONT, GL_SHININESS, ldif + 3, 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* Lit draws from locked arrays (2026-11-08): the stream's vertices carry
 * the normal after the position, and under GL_RGL_STATIC_ARRAYS_HINT a lit
 * mesh is kept in the upload cache (any layout keyed by address). */
static void test_lit_locked(void)
{
    struct R2ChkState st;
    static const float pos[12] = { -1, -1, -5, 1, -1, -5, 1, 1, -5, -1, 1, -5 };
    static const float nrm[12] = { 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 0, 1 };
    static const UWORD idx[6] = { 0, 1, 2, 0, 2, 3 };
    ULONG draws0, hits0, ups0;
    ULONG n, i, h, found, gpu;

    Fresh(1);
    Core_Viewport(&core, 0, 0, W_, H_);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Frustum(&core, -1, 1, -1, 1, 1, 100);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Enable(&core, GL_LIGHTING, 1);
    Core_Enable(&core, GL_LIGHT0, 1);
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
    Core_NormalPointer(&core, GL_FLOAT, 0, nrm);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_EnableClientState(&core, GL_NORMAL_ARRAY, 1);
    draws0 = core.stat_lock_draws;
    Core_LockArrays(&core, 0, 4);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(core.stat_lock_draws, draws0 + 1);
    CHECK_INT(Checked(&st), R2CE_OK);
    /* LOAD_VBPNTR: 7 dwords a vertex (x y z, nx ny nz, colour) */
    n = (ULONG) (cs.ptr - stream);
    found = 0;
    for (i = 0; i < n; i += (R2_PKT_TYPE(h) == 2) ? 1 : 2 + R2_PKT_COUNT(h))
    {
        h = V(i);
        if (R2_PKT_TYPE(h) == 3 && R2_PKT3_OPCODE(h) == R2_OP_3D_LOAD_VBPNTR)
            found = i;
    }
    CHECK(found != 0);
    CHECK_INT(V(found + 2) & 0x7fUL, 7);                /* comps */
    gpu = V(found + 3);
    CHECK_HEX(HeapV(gpu + 1 * 28 + 16), R2Cs_FloatBits(1.0f));     /* vertex 1's ny */
    CHECK_HEX(HeapV(gpu + 2 * 28 + 12), R2Cs_FloatBits(1.0f));     /* vertex 2's nx */
    CHECK(LastReg(R_SE_VTX_FMT_0) & R_VTX_N0);

    /* the static hint: the second draw of the same mesh hits the cache */
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    Core_GpuIdle(&core);
    Core_LockArrays(&core, 0, 4);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    Core_GpuIdle(&core);
    hits0 = core.stat_uc_hits;
    ups0 = core.stat_uc_written;
    Core_LockArrays(&core, 0, 4);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    CHECK(core.stat_uc_hits >= hits0 + 2);              /* vertices and indices */
    CHECK_INT(core.stat_uc_written, ups0);              /* nothing written again */
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    check_from = 0;
    CHECK_INT(Checked(&st), R2CE_OK);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_DONT_CARE);
}

/* 2026-11-14, Reflector's report (0.9, null card): a lit, textured,
 * coloured model of 64,703 vertices drawn in runs, each run its own lock of
 * up to ~11,000 vertices, under GL_RGL_STATIC_ARRAYS_HINT -- the checker
 * found indices past the arrays (only with the hint, only in the big scene).
 * Six locks of 10,700 such vertices in ONE frame are more than the upload
 * cache holds; every draw must still check clean, in that frame and the
 * next (when the first ones hit). */
#define RF_NV   10700
#define RF_RUNS 6
static float rf_pos[RF_NV * RF_RUNS * 3];
static float rf_nrm[RF_NV * RF_RUNS * 3];
static float rf_st[RF_NV * RF_RUNS * 2];
static UBYTE rf_col[RF_NV * RF_RUNS * 4];
static UWORD rf_idx[RF_RUNS][(RF_NV - 2) * 3];

static int UcRingOrdered(void);

/* One draw of the test below, checked as the library's flushes check: the
 * draws before it while their bytes are still there, and after a stream
 * wrap (a flush and an idle wait in the library, StreamWrap) only what
 * follows it */
static int RfDraw(LONG n, const UWORD *idx)
{
    struct R2ChkState st;
    ULONG wraps;
    ULONG pos;
    int ok;

    ok = (Checked(&st) == R2CE_OK);
    wraps = core.stat_stream_wraps;
    pos = (ULONG) (cs.ptr - stream);
    Core_DrawElements(&core, GL_TRIANGLES, n, GL_UNSIGNED_SHORT, idx);
    if (core.stat_stream_wraps != wraps)
        check_from = pos;
    return ok;
}

static void test_static_lit_overflow(void)
{
    static const UBYTE white[4] = { 255, 255, 255, 255 };
    struct R2ChkState st;
    ULONG i, r, k, frame, n;

    for (i = 0; i < RF_NV * RF_RUNS; i++)
    {
        rf_pos[i * 3 + 0] = (float) (i % 100) * 0.01f - 0.5f;
        rf_pos[i * 3 + 1] = (float) ((i / 100) % 100) * 0.01f - 0.5f;
        rf_pos[i * 3 + 2] = -5.0f;
        rf_nrm[i * 3 + 2] = 1.0f;
        rf_st[i * 2 + 0] = (float) (i % 7) * 0.1f;
        rf_st[i * 2 + 1] = (float) (i % 5) * 0.1f;
        rf_col[i * 4 + 0] = (UBYTE) i;
        rf_col[i * 4 + 3] = 255;
    }
    for (r = 0; r < RF_RUNS; r++)
        for (k = 0; k < RF_NV - 2; k++)
        {
            rf_idx[r][k * 3 + 0] = (UWORD) (r * RF_NV + k);
            rf_idx[r][k * 3 + 1] = (UWORD) (r * RF_NV + k + 1);
            rf_idx[r][k * 3 + 2] = (UWORD) (r * RF_NV + k + 2);
        }
    Fresh(1);
    Core_Viewport(&core, 0, 0, W_, H_);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Frustum(&core, -1, 1, -1, 1, 1, 100);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Enable(&core, GL_LIGHTING, 1);
    Core_Enable(&core, GL_LIGHT0, 1);
    Core_Enable(&core, GL_COLOR_MATERIAL, 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 3);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    Core_BindTexture(&core, GL_TEXTURE_2D, 4);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, rf_pos);
    Core_NormalPointer(&core, GL_FLOAT, 0, rf_nrm);
    Core_TexCoordPointer(&core, 2, GL_FLOAT, 0, rf_st);
    Core_ColorPointer(&core, 4, GL_UNSIGNED_BYTE, 0, rf_col);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_EnableClientState(&core, GL_NORMAL_ARRAY, 1);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    for (frame = 0; frame < 3; frame++)
    {
        Core_GpuIdle(&core);            /* the frame before has run */
        check_from = (ULONG) (cs.ptr - stream);     /* this frame's draws */
        for (r = 0; r < RF_RUNS; r++)
        {
            Core_LockArrays(&core, (LONG) (r * RF_NV), RF_NV);
            /* two parts a lock, a texture bind between them, texturing
             * toggled on the second (Reflector's two cases) */
            n = ((RF_NV - 2) / 2) * 3;
            Core_BindTexture(&core, GL_TEXTURE_2D, 3);
            if (!RfDraw((LONG) n, rf_idx[r]))
                printf("  (before frame %lu run %lu, first part)\n", (unsigned long) frame, (unsigned long) r);
            Core_BindTexture(&core, GL_TEXTURE_2D, 4);
            if (frame == 2)
                Core_Enable(&core, GL_TEXTURE_2D, 0);
            if (!RfDraw((LONG) ((RF_NV - 2) * 3 - n), rf_idx[r] + n))
                printf("  (before frame %lu run %lu, second part)\n", (unsigned long) frame, (unsigned long) r);
            Core_Enable(&core, GL_TEXTURE_2D, 1);
            Core_UnlockArrays(&core);
            if (!UcRingOrdered())
            {
                printf("  (the ring's order broke: frame %lu, run %lu, full %d)\n", (unsigned long) frame,
                       (unsigned long) r, (int) (core.ufull_epoch == core.epoch));
                CHECK(0);
                break;
            }
        }
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        if (Checked(&st) != R2CE_OK)
        {
            printf("  (frame %lu: uc hits %lu misses %lu, written %lu)\n", (unsigned long) frame,
                   (unsigned long) core.stat_uc_hits, (unsigned long) core.stat_uc_misses,
                   (unsigned long) core.stat_uc_written);
            CHECK(0);
        }
    }
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_DONT_CARE);
    check_from = 0;
}

/* The last LOAD_VBPNTR in the stream: the vertices' address (0: none) */
static ULONG LastVbGpu(void)
{
    ULONG n, i, h, found;

    n = (ULONG) (cs.ptr - stream);
    found = 0;
    for (i = 0; i < n; i += (R2_PKT_TYPE(h) == 2) ? 1 : 2 + R2_PKT_COUNT(h))
    {
        h = V(i);
        if (R2_PKT_TYPE(h) == 3 && R2_PKT3_OPCODE(h) == R2_OP_3D_LOAD_VBPNTR)
            found = i;
    }
    return found ? V(found + 3) : 0;
}

static void UsDraw(const UWORD *idx, ULONG n)
{
    Core_LockArrays(&core, 0, 4);
    Core_DrawElements(&core, GL_TRIANGLES, (LONG) n, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
}

/* Unlit, untextured draws from locked arrays under the static hint
 * (2026-11-12, GLTron's cycle shadows: lighting off, the normal array left
 * on, no colour or texture array, the current colour): kept in the upload
 * cache by address (array.c VertexKey, units 0), x y z and the colour as
 * the stream would carry them; a new colour is a new key. Without the
 * hint, or with a texture unit on in a layout GLQuake does not use, the
 * vertices go into the stream every draw, as before. */
static void test_unlit_static_locked(void)
{
    struct R2ChkState st;
    static const float pos[12] = { -1, -1, -5, 1, -1, -5, 1, 1, -5, -1, 1, -5 };
    static const float nrm[12] = { 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 0, 1 };
    static const float tc[8] = { 0, 0, 1, 0, 1, 1, 0, 1 };
    static const UWORD idx[6] = { 0, 1, 2, 0, 2, 3 };
    static const UBYTE texel[4] = { 255, 255, 255, 255 };
    ULONG hits0, ups0, gpu, i, k, col, pass;

    for (pass = 0; pass < 2; pass++)
    {
        /* pass 1: without the normal array */
        Fresh(1);
        Core_Viewport(&core, 0, 0, W_, H_);
        Core_MatrixMode(&core, GL_PROJECTION);
        Core_LoadIdentity(&core);
        Core_Frustum(&core, -1, 1, -1, 1, 1, 100);
        Core_MatrixMode(&core, GL_MODELVIEW);
        Core_LoadIdentity(&core);
        Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
        Core_NormalPointer(&core, GL_FLOAT, 0, nrm);
        Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
        Core_EnableClientState(&core, GL_NORMAL_ARRAY, pass == 0);
        Core_Color4ub(&core, 0, 0, 0, 255);
        CHECK_INT(core.vnorm, 0);

        /* no hint: the indices hit, the vertices are packed again */
        UsDraw(idx, 6);
        Core_GpuIdle(&core);
        hits0 = core.stat_uc_hits;
        UsDraw(idx, 6);
        CHECK_INT(core.stat_uc_hits, hits0 + 1);

        /* the static hint: one miss, then both hit and nothing is written */
        Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
        Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_NICEST);
        UsDraw(idx, 6);
        Core_GpuIdle(&core);
        hits0 = core.stat_uc_hits;
        ups0 = core.stat_uc_written;
        UsDraw(idx, 6);
        CHECK_INT(core.stat_uc_hits, hits0 + 2);
        CHECK_INT(core.stat_uc_written, ups0);
        gpu = LastVbGpu();
        CHECK(gpu != 0);
        col = core.cur_color;
        for (i = 0; i < 4; i++)
        {
            /* x y z, the colour: 4 dwords a vertex */
            for (k = 0; k < 3; k++)
                CHECK_HEX(HeapV(gpu + i * 16 + k * 4), R2Cs_FloatBits(pos[i * 3 + k]));
            CHECK_HEX(HeapV(gpu + i * 16 + 12), col);
        }

        /* a new current colour: a new key, the new colour in the vertices */
        Core_Color4ub(&core, 10, 20, 30, 128);
        CHECK(core.cur_color != col);
        Core_GpuIdle(&core);
        hits0 = core.stat_uc_hits;
        UsDraw(idx, 6);
        CHECK_INT(core.stat_uc_hits, hits0 + 1);    /* the indices only */
        gpu = LastVbGpu();
        CHECK_HEX(HeapV(gpu + 3 * 16 + 12), core.cur_color);
        CHECK_HEX(HeapV(gpu + 3 * 16 + 8), R2Cs_FloatBits(-5.0f));
        Core_GpuIdle(&core);
        hits0 = core.stat_uc_hits;
        UsDraw(idx, 6);
        CHECK_INT(core.stat_uc_hits, hits0 + 2);

        /* a texture unit on, no texture array: not GLQuake's layouts and
         * not units 0 -- still packed every draw */
        Core_BindTexture(&core, GL_TEXTURE_2D, 1);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
        Core_Enable(&core, GL_TEXTURE_2D, 1);
        Core_TexCoordPointer(&core, 2, GL_FLOAT, 0, tc);
        UsDraw(idx, 6);
        Core_GpuIdle(&core);
        hits0 = core.stat_uc_hits;
        UsDraw(idx, 6);
        CHECK_INT(core.stat_uc_hits, hits0 + 1);
        Core_Enable(&core, GL_TEXTURE_2D, 0);

        /* GL_FASTEST forgets the keys -- the static indices' too (one
         * generation): both new, then both hit again */
        Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_FASTEST);
        Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
        Core_GpuIdle(&core);
        hits0 = core.stat_uc_hits;
        UsDraw(idx, 6);
        CHECK_INT(core.stat_uc_hits, hits0);
        Core_GpuIdle(&core);
        hits0 = core.stat_uc_hits;
        UsDraw(idx, 6);
        CHECK_INT(core.stat_uc_hits, hits0 + 2);

        /* polygon mode GL_LINE (GLTron's Recognizer outline): the edge list
         * is keyed by its bytes, the vertices by address -- both hit */
        Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
        Core_LockArrays(&core, 0, 4);
        Core_DrawElementsX(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
        Core_UnlockArrays(&core);
        Core_GpuIdle(&core);
        hits0 = core.stat_uc_hits;
        ups0 = core.stat_uc_written;
        Core_LockArrays(&core, 0, 4);
        Core_DrawElementsX(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
        Core_UnlockArrays(&core);
        CHECK_INT(core.stat_uc_hits, hits0 + 2);
        CHECK_INT(core.stat_uc_written, ups0);
        Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_FILL);

        Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_DONT_CARE);
        Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_DONT_CARE);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        check_from = 0;
        CHECK_INT(Checked(&st), R2CE_OK);
    }
}

/* Texgen and texture matrices (texgen.c): the registers, the planes'
 * matrix, COMP_SEL, normals for a sphere map, and back to pass-through. */
static void test_texgen(void)
{
    struct R2ChkState st;
    static const float splane[4] = { 0.5f, 0.0f, 0.0f, 0.25f };
    static const float tplane[4] = { 0.0f, 2.0f, 0.0f, 0.0f };
    UBYTE rgb[4 * 4 * 3];
    ULONG hash[4];
    ULONG i;

    Fresh(1);
    memset(rgb, 0x80, sizeof(rgb));
    Core_BindTexture(&core, GL_TEXTURE_2D, 3);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 3, 4, 4, 0, GL_RGB, GL_UNSIGNED_BYTE, rgb);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexGeni(&core, GL_S, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
    Core_TexGeni(&core, GL_T, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
    Core_TexGenfv(&core, GL_S, GL_OBJECT_PLANE, splane, 4);
    Core_TexGenfv(&core, GL_T, GL_OBJECT_PLANE, tplane, 4);
    Core_Enable(&core, GL_TEXTURE_GEN_S, 1);
    Core_Enable(&core, GL_TEXTURE_GEN_T, 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(Core_IsEnabled(&core, GL_TEXTURE_GEN_S), 1);
    Draw1();
    CHECK_INT(Checked(&st), R2CE_OK);
    /* unit 0: R from the vertex, Q from the position -- S's plane has a w
     * term (the R200 picks input components before the planes, texgen.c;
     * 0.21 passed Q too: 0x00fffffc) */
    CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_2), 0x00fffff4UL);
    CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_0), 0x101UL);          /* computed, through the matrix */
    CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_1), 0x00543218UL);     /* unit 0: the object position */
    CHECK(LastReg(R_SE_TCL_OUTPUT_VTX_COMP_SEL) & R_OUTPUT_TEX_0);
    CHECK(!(LastReg(R_SE_VTX_FMT_0) & R_VTX_N0));                 /* linear: no normals */
    (void) DrawStates(hash, 4);
    /* the matrix's rows are the planes: row 0 = S, row 1 = T */
    CHECK(NearF(vecmem[0x8c * 4 + 0], 0.5f) && NearF(vecmem[0x8c * 4 + 3], 0.25f));
    CHECK(NearF(vecmem[0x8c * 4 + 5], 2.0f) && NearF(vecmem[0x8c * 4 + 4], 0.0f));
    CHECK(NearF(vecmem[0x8c * 4 + 10], 1.0f) && NearF(vecmem[0x8c * 4 + 15], 1.0f));
    /* a z term too (GLBench's wheel, 2026-11-29: T from z was 0.5 everywhere
     * on the card): z from the position as well, R's row 0 */
    {
        static const float zplane[4] = { 0.0f, 0.0f, 2.62f, 0.5f };

        Core_TexGenfv(&core, GL_T, GL_OBJECT_PLANE, zplane, 4);
        Draw1();
        CHECK_INT(Checked(&st), R2CE_OK);
        CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_2), 0x00fffff0UL);
        (void) DrawStates(hash, 4);
        CHECK(NearF(vecmem[0x8c * 4 + 6], 2.62f) && NearF(vecmem[0x8c * 4 + 7], 0.5f));
        CHECK(NearF(vecmem[0x8c * 4 + 10], 0.0f) && NearF(vecmem[0x8c * 4 + 15], 1.0f));
        /* x and y terms only, no constant: everything but S and T passed */
        Core_TexGenfv(&core, GL_S, GL_OBJECT_PLANE, tplane, 4);
        Core_TexGenfv(&core, GL_T, GL_OBJECT_PLANE, tplane, 4);
        Draw1();
        CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_2), 0x00fffffcUL);
        Core_TexGenfv(&core, GL_S, GL_OBJECT_PLANE, splane, 4);
        Core_TexGenfv(&core, GL_T, GL_OBJECT_PLANE, tplane, 4);
    }

    /* a sphere map: normals in the vertices, the local viewer, the sphere input */
    Core_TexGeni(&core, GL_S, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP);
    Core_TexGeni(&core, GL_T, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP);
    Draw1();
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_1), 0x0054321dUL);
    CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_0), 0x1UL);            /* no matrix */
    CHECK(LastReg(R_SE_VTX_FMT_0) & R_VTX_N0);
    CHECK(!(LastReg(R_SE_TCL_OUTPUT_VTX_COMP_SEL) & R_OUTPUT_COLOR_0));    /* nothing lit */
    CHECK(LastReg(R_SE_TCL_LIGHT_MODEL_CTL_0) & (1UL << 2));        /* LOCAL_VIEWER */

    /* off: pass-through again, and a texture matrix alone */
    Core_Enable(&core, GL_TEXTURE_GEN_S, 0);
    Core_Enable(&core, GL_TEXTURE_GEN_T, 0);
    Core_MatrixMode(&core, GL_TEXTURE);
    Core_Scalef(&core, 0.5f, 1.0f, 1.0f);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Draw1();
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_1), 0x00543210UL);
    CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_0), 0x101UL);
    CHECK(!(LastReg(R_SE_VTX_FMT_0) & R_VTX_N0));
    (void) DrawStates(hash, 4);
    CHECK(NearF(vecmem[0x8c * 4 + 0], 0.5f) && NearF(vecmem[0x8c * 4 + 5], 1.0f));
    Core_MatrixMode(&core, GL_TEXTURE);
    Core_LoadIdentity(&core);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Draw1();
    CHECK_HEX(LastReg(R_SE_TCL_TEX_PROC_CTL_0), 0UL);
    CHECK(!(LastReg(R_SE_TCL_OUTPUT_VTX_COMP_SEL) & R_OUTPUT_TEX_MASK));
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    i = 0;
    (void) i;
}

/* W2: GL_RGBA8 and GL_RGB8 stored as ARGB8888, one texel a dword */
static ULONG Texel(const struct CoreTex *t, ULONG l, ULONG x, ULONG y);
static int Near(float a, float b);
static ULONG RegSince(ULONG start, ULONG reg);

static void test_tex32(void)
{
    static const UBYTE px[2 * 2 * 4] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                                         0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xf0, 0x01 };
    struct CoreTex *t;
    struct R2ChkState st;

    Fresh(1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 7);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    t = core.tex[7];
    CHECK(t != NULL);
    if (t == NULL)
        return;
    CHECK_INT(t->cpp, 4);
    CHECK_HEX(t->hwfmt, R_TXFORMAT_ARGB8888 | R_TXFORMAT_ALPHA_IN_MAP);
    CHECK_HEX(Texel(t, 0, 0, 0), 0x44112233UL);     /* A R G B */
    CHECK_HEX(Texel(t, 0, 1, 1), 0x01ddeef0UL);
    /* RGB8: alpha 1, no alpha in the map */
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK_HEX(t->hwfmt, R_TXFORMAT_ARGB8888);
    CHECK_HEX(Texel(t, 0, 1, 0), 0xff556677UL);
    /* 2026-11-14: native ARGB words (GL_BGRA + 8_8_8_8_REV) copied as they
     * are, and RGBA bytes from an unaligned source (the byte path) */
    {
        static const ULONG argb[4] = { 0x80102030UL, 0x40506070UL, 0xff8090a0UL, 0x00b0c0d0UL };
        static UBYTE odd[1 + 16];
        int k;

        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, argb);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        CHECK_HEX(Texel(t, 0, 0, 0), 0x80102030UL);
        CHECK_HEX(Texel(t, 0, 1, 0), 0x40506070UL);
        CHECK_HEX(Texel(t, 0, 1, 1), 0x00b0c0d0UL);
        Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_RGB8, 2, 2, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, argb);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        CHECK_HEX(Texel(t, 0, 1, 1), 0xffb0c0d0UL);     /* RGB8: alpha 1 */
        Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 1, 0, 1, 1, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, argb + 3);
        CHECK_HEX(Texel(t, 0, 1, 0), 0xffb0c0d0UL);
        /* into a 16-bit texture: through the generic path (ARGB4444) */
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, argb);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        CHECK_INT(t->cpp, 2);
        CHECK_HEX(Texel(t, 0, 0, 0) & 0xffffUL, 0x8123UL);
        {
            /* RGBA bytes from a longword-aligned buffer: the rotate path */
            static ULONG al[4];
            UBYTE *ab = (UBYTE *) al;

            for (k = 0; k < 16; k++)
                ab[k] = px[k];
            Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, ab);
            CHECK_HEX(Texel(t, 0, 0, 0), 0x44112233UL);
            CHECK_HEX(Texel(t, 0, 0, 1), 0xcc99aabbUL);
            Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, ab);
            CHECK_HEX(Texel(t, 0, 0, 1), 0xff99aabbUL);
        }
        for (k = 0; k < 16; k++)
            odd[1 + k] = px[k];
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, odd + 1);
        CHECK_HEX(Texel(t, 0, 0, 0), 0x44112233UL);
        CHECK_HEX(Texel(t, 0, 1, 1), 0x01ddeef0UL);
    }
    /* generic GL_RGBA stays ARGB4444 (GLQuake's) */
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK_INT(t->cpp, 2);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    Draw1();
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* 2026-11-14, R4 (texview.c): a texture that IS a board bitmap's
 * rectangle, through a test back end. The view's address lies inside the
 * test heap's map, so the checker reads it as any texture. */
struct TvView
{
    ULONG gpu, pitch, fmt, ok;
};
static ULONG tv_opens, tv_closes, tv_last_rgba;

static LONG TvOpen(APTR env, const void *view, ULONG w, ULONG h, ULONG rgba, ULONG *gpu, ULONG *pitch,
                   ULONG *fmt, ULONG *handle)
{
    const struct TvView *v;

    (void) env;
    (void) w;
    (void) h;
    v = (const struct TvView *) view;
    tv_last_rgba = rgba;
    if (!v->ok)
        return 1;
    *gpu = v->gpu;
    *pitch = v->pitch;
    *fmt = v->fmt;
    *handle = ++tv_opens;
    return 0;
}

static void TvClose(APTR env, ULONG handle)
{
    (void) env;
    (void) handle;
    tv_closes++;
}

static void test_texview(void)
{
    static const UBYTE px[2 * 2 * 4] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
    struct TvView v16, v32, bad;
    struct R2ChkState st;
    struct CoreTex *t;

    Fresh(1);
    tv_opens = tv_closes = 0;
    v16.gpu = TEX_GPU + 0x200000UL; v16.pitch = 1280; v16.fmt = CORE_VIEW_RGB565; v16.ok = 1;
    v32.gpu = TEX_GPU + 0x2c0000UL; v32.pitch = 2560; v32.fmt = CORE_VIEW_ARGB8888; v32.ok = 1;
    bad = v16; bad.ok = 0;
    Core_BindTexture(&core, GL_TEXTURE_2D, 9);
    /* no back end offering views: refused */
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 300, 200, 0, GL_RGL_BITMAP_VIEW, GL_UNSIGNED_BYTE, &v16);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    core.view_open = TvOpen;
    core.view_close = TvClose;
    /* refused by the back end: an error, the texture incomplete */
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 300, 200, 0, GL_RGL_BITMAP_VIEW, GL_UNSIGNED_BYTE, &bad);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    CHECK(Core_Texture(&core, 0) == NULL);
    /* a 16-bit view: drawn from its address, NPOT, its pitch */
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 300, 200, 0, GL_RGL_BITMAP_VIEW, GL_UNSIGNED_BYTE, &v16);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    t = core.tex[9];
    CHECK(t != NULL && t->view != 0 && t->bytes == 0);
    CHECK_INT(core.views, 1);
    CHECK_INT(tv_last_rgba, 0);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Draw1();
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_HEX(LastReg(R_PP_TXOFFSET_0), v16.gpu);
    CHECK_HEX(LastReg(R_PP_TXFORMAT_0) & 0x1fUL, R_TXFORMAT_RGB565);
    CHECK(LastReg(R_PP_TXFORMAT_0) & R_TXFORMAT_NON_POWER2);
    CHECK(!(LastReg(R_PP_TXFORMAT_0) & R_TXFORMAT_ALPHA_IN_MAP));
    CHECK_HEX(LastReg(R_PP_TXPITCH_0), 1280UL - 32);
    CHECK_HEX(LastReg(R_PP_TXSIZE_0), 299UL | (199UL << 16));
    CHECK_INT(Checked(&st), R2CE_OK);
    /* a sub-image into a view: refused */
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    /* the bitmap moved: the next draw takes the new address */
    Core_TexViewMoved(&core, t->view, TEX_GPU + 0x240000UL);
    Draw1();
    CHECK_HEX(LastReg(R_PP_TXOFFSET_0), TEX_GPU + 0x240000UL);
    /* a 32-bit view as GL_RGBA: its alpha counts; the 16-bit one given back */
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 640, 480, 0, GL_RGL_BITMAP_VIEW, GL_UNSIGNED_BYTE, &v32);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(tv_closes, 1);
    CHECK_INT(core.views, 1);
    CHECK_INT(tv_last_rgba, 1);
    Draw1();
    CHECK_HEX(LastReg(R_PP_TXOFFSET_0), v32.gpu);
    CHECK_HEX(LastReg(R_PP_TXFORMAT_0) & 0x1fUL, R_TXFORMAT_ARGB8888);
    CHECK(LastReg(R_PP_TXFORMAT_0) & R_TXFORMAT_ALPHA_IN_MAP);
    CHECK_HEX(LastReg(R_PP_TXPITCH_0), 2560UL - 32);
    /* a view on unit 0 and an ordinary texture on unit 1 together */
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 10);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Draw1();
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_HEX(LastReg(R_PP_TXOFFSET_0), v32.gpu);
    CHECK_HEX(LastReg(R_PP_TXOFFSET_0 + R_PP_TXOFFSET_STRIDE), core.tex[10]->gpu);
    CHECK_INT(Checked(&st), R2CE_OK);
    /* an ordinary upload into the view's texture: the view given back, the
     * heap used again */
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK_INT(tv_closes, 2);
    CHECK_INT(core.views, 0);
    CHECK(t->view == 0 && t->bytes != 0);
    /* deleting a view gives it back */
    Core_BindTexture(&core, GL_TEXTURE_2D, 11);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 64, 64, 0, GL_RGL_BITMAP_VIEW, GL_UNSIGNED_BYTE, &v16);
    CHECK_INT(core.views, 1);
    {
        ULONG name = 11;

        Core_DeleteTextures(&core, 1, &name);
    }
    CHECK_INT(tv_closes, 3);
    CHECK_INT(core.views, 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    core.view_open = NULL;
    core.view_close = NULL;
}

/* --- minigl.library 29.1's other calls (compat.c, 2026-11-08) ------------------------ */

/* The packets of one triangle as the stream holds them, for comparing two
 * ways of sending it */
static ULONG CpDump(ULONG *buf, ULONG max)
{
    ULONG n;
    ULONG i;

    n = (ULONG) (cs.ptr - stream);
    if (n > max)
        n = max;
    for (i = 0; i < n; i++)
        buf[i] = stream[i];
    return n;
}

static void test_compat(void)
{
    static const float pos[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
    static const UBYTE col[12] = { 255, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 64 };
    static ULONG a[2048], b[2048];
    /* 2 x 2 RGB, rows padded to 4 bytes (GL_UNPACK_ALIGNMENT 4) */
    static const UBYTE rgb[16] = { 1, 2, 3, 4, 5, 6, 0xee, 0xee, 7, 8, 9, 10, 11, 12, 0xee, 0xee };
    static const UBYTE tight[18] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18 };
    /* a 4 x 3 RGBA image, of which the 2 x 2 at (1, 1) is uploaded */
    UBYTE big[4 * 3 * 4];
    static const float fl[2 * 4] = { 0.0f, 0.5f, 1.0f, 2.0f, -1.0f, 0.25f, 0.75f, 1.0f };
    static const UBYTE us[4] = { 0xff, 0xff, 0x80, 0x00 };     /* big-endian, as on the Amiga */
    static const BYTE sb[2] = { -5, 127 };
    static const UBYTE red[2] = { 200, 100 };
    static const float plain[4] = { 1.0f, 0.5f, 0.0f, 0.25f };
    struct R2ChkState st;
    struct CoreTex *t;
    struct CoreMat *m;
    LONG iv[4];
    float fv[16];
    void *ptr;
    ULONG na, nb;
    ULONG i;
    ULONG start;
    ULONG names[2];
    LONG cur, peak;

    /* glArrayElement sends what glColor + glVertex send */
    Fresh(1);
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
    Core_ColorPointer(&core, 4, GL_UNSIGNED_BYTE, 0, col);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
    Core_Begin(&core, GL_TRIANGLES);
    for (i = 0; i < 3; i++)
        Core_ArrayElement(&core, (LONG) i);
    Core_End(&core);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    na = CpDump(a, 2048);
    Fresh(1);
    Core_Begin(&core, GL_TRIANGLES);
    for (i = 0; i < 3; i++)
    {
        Core_Color4ub(&core, col[i * 4], col[i * 4 + 1], col[i * 4 + 2], col[i * 4 + 3]);
        Core_Vertex3f(&core, pos[i * 3], pos[i * 3 + 1], pos[i * 3 + 2]);
    }
    Core_End(&core);
    nb = CpDump(b, 2048);
    CHECK_INT(na, nb);
    CHECK(na == nb && memcmp(a, b, na * 4) == 0);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* enables and client states 29.1 has */
    Fresh(1);
    CHECK_INT(Core_IsEnabled(&core, MGL_ARRAY_TRANSFORMATIONS), 1);
    Core_Enable(&core, MGL_ARRAY_TRANSFORMATIONS, 0);
    CHECK_INT(Core_IsEnabled(&core, MGL_ARRAY_TRANSFORMATIONS), 0);
    Core_Enable(&core, GL_DEPTH_WRITEMASK, 0);
    CHECK_INT(core.depth_mask, 0);
    CHECK_INT(Core_IsEnabled(&core, GL_DEPTH_WRITEMASK), 0);
    Core_Enable(&core, GL_POLYGON_OFFSET_LINE, 1);
    CHECK_INT(Core_IsEnabled(&core, GL_POLYGON_OFFSET_LINE), 1);
    Core_EnableClientState(&core, GL_EDGE_FLAG_ARRAY, 1);
    Core_EnableClientState(&core, GL_INDEX_ARRAY, 1);
    CHECK_INT(Core_IsEnabled(&core, GL_EDGE_FLAG_ARRAY), 1);
    CHECK_INT(Core_IsEnabled(&core, GL_INDEX_ARRAY), 1);
    CHECK_INT(Core_IsEnabled(&core, GL_VERTEX_ARRAY), 0);
    Core_Enable(&core, GL_BLEND, 1);                       /* passed on */
    CHECK_INT(Core_IsEnabled(&core, GL_BLEND), 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* the glGet names 29.1 answers */
    Core_GetIntegervX(&core, GL_RED_BITS, iv);   CHECK_INT(iv[0], 5);
    Core_GetIntegervX(&core, GL_GREEN_BITS, iv); CHECK_INT(iv[0], 6);
    Core_GetIntegervX(&core, GL_ALPHA_BITS, iv); CHECK_INT(iv[0], 0);
    Core_GetIntegervX(&core, GL_DEPTH_BITS, iv); CHECK_INT(iv[0], 16);
    Core_GetIntegervX(&core, GL_DOUBLEBUFFER, iv); CHECK_INT(iv[0], 1);
    Core_GetIntegervX(&core, GL_DRAW_BUFFER, iv); CHECK_INT(iv[0], (LONG) GL_BACK);
    core.single_buffer = 1;
    Core_GetIntegervX(&core, GL_DOUBLEBUFFER, iv); CHECK_INT(iv[0], 0);
    Core_GetIntegervX(&core, GL_READ_BUFFER, iv); CHECK_INT(iv[0], (LONG) GL_FRONT);
    core.single_buffer = 0;
    CHECK_INT(Core_GetCountX(GL_MAX_VIEWPORT_DIMS), 2);
    Core_GetIntegervX(&core, GL_MAX_VIEWPORT_DIMS, iv);
    CHECK_INT(iv[0], 2048);
    CHECK_INT(iv[1], 2048);
    Core_PushMatrix(&core);
    Core_GetIntegervX(&core, GL_MODELVIEW_STACK_DEPTH, iv); CHECK_INT(iv[0], 2);
    Core_PopMatrix(&core);
    Core_GetIntegervX(&core, GL_EDGE_FLAG_ARRAY, iv); CHECK_INT(iv[0], 1);
    Core_GetIntegervX(&core, GL_POLYGON_MODE, iv);
    CHECK_INT(iv[0], (LONG) GL_FILL);
    CHECK_INT(iv[1], (LONG) GL_FILL);
    Core_Enable(&core, GL_LIGHT3, 1);
    Core_GetIntegervX(&core, GL_LIGHT3, iv); CHECK_INT(iv[0], 1);
    Core_GetIntegervX(&core, GL_LIGHT2, iv); CHECK_INT(iv[0], 0);
    Core_GetFloatvX(&core, GL_LINE_WIDTH, fv); CHECK(fv[0] == 1.0f);
    Core_GetIntegervX(&core, GL_VERTEX_ARRAY_TYPE, iv); CHECK_INT(iv[0], (LONG) GL_FLOAT);
    Core_GetIntegervX(&core, GL_VIEWPORT, iv);          /* get.c's, passed on */
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Core_GetIntegervX(&core, 0x7fff, iv);               /* nobody's */
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
    ptr = NULL;
    Core_GetPointerv(&core, GL_VERTEX_ARRAY_POINTER, &ptr);
    CHECK(ptr == (void *) pos);
    Core_GetPointerv(&core, GL_TEXTURE_COORD_ARRAY_POINTER, &ptr);
    CHECK(ptr == NULL);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* the pixel store */
    Core_GetIntegervX(&core, GL_UNPACK_ALIGNMENT, iv); CHECK_INT(iv[0], 4);
    Core_PixelStore(&core, GL_UNPACK_ROW_LENGTH, 8);
    Core_GetIntegervX(&core, GL_UNPACK_ROW_LENGTH, iv); CHECK_INT(iv[0], 8);
    Core_PixelStore(&core, GL_UNPACK_ROW_LENGTH, 0);
    Core_PixelStore(&core, GL_PACK_ALIGNMENT, 3);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    Core_PixelStore(&core, GL_UNPACK_SKIP_ROWS, -1);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    Core_PixelStore(&core, 0x7fff, 1);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);

    /* uploads in other layouts: alignment, row length and skips, types */
    Fresh(1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 3);
    Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_RGB8, 2, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, rgb);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    t = core.tex[3];
    CHECK(t != NULL);
    if (t == NULL)
        return;
    CHECK_HEX(Texel(t, 0, 1, 0), 0xff040506UL);
    CHECK_HEX(Texel(t, 0, 0, 1), 0xff070809UL);     /* the second row after the padding */
    CHECK_HEX(Texel(t, 0, 1, 1), 0xff0a0b0cUL);
    Core_PixelStore(&core, GL_UNPACK_ALIGNMENT, 1);
    Core_TexSubImage2DX(&core, GL_TEXTURE_2D, 0, 0, 1, 2, 1, GL_RGB, GL_UNSIGNED_BYTE, rgb + 8);
    CHECK_HEX(Texel(t, 0, 1, 1), 0xff0a0b0cUL);
    /* alignment 1: tight 6-byte rows (texture.c alone reads 8-byte ones) */
    Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_RGB8, 2, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, tight);
    CHECK_HEX(Texel(t, 0, 0, 1), 0xff070809UL);
    CHECK_HEX(Texel(t, 0, 1, 1), 0xff0a0b0cUL);
    Core_TexSubImage2DX(&core, GL_TEXTURE_2D, 0, 0, 0, 2, 2, GL_RGB, GL_UNSIGNED_BYTE, tight + 6);
    CHECK_HEX(Texel(t, 0, 0, 0), 0xff070809UL);
    Core_PixelStore(&core, GL_UNPACK_ALIGNMENT, 4);
    for (i = 0; i < sizeof(big); i++)
        big[i] = (UBYTE) i;
    Core_PixelStore(&core, GL_UNPACK_ROW_LENGTH, 4);
    Core_PixelStore(&core, GL_UNPACK_SKIP_PIXELS, 1);
    Core_PixelStore(&core, GL_UNPACK_SKIP_ROWS, 1);
    Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, big);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_HEX(Texel(t, 0, 0, 0), 0x17141516UL);     /* pixel (1, 1) = bytes 20..23: A R G B */
    CHECK_HEX(Texel(t, 0, 1, 1), 0x2b28292aUL);     /* pixel (2, 2) = bytes 40..43 */
    Core_PixelStore(&core, GL_UNPACK_ROW_LENGTH, 0);
    Core_PixelStore(&core, GL_UNPACK_SKIP_PIXELS, 0);
    Core_PixelStore(&core, GL_UNPACK_SKIP_ROWS, 0);
    /* glColorTable and GL_COLOR_INDEX uploads (29.1's paletted textures):
     * indices expanded through the palette, past its end opaque black */
    {
        static const UBYTE pal3[3 * 3] = { 10, 20, 30, 40, 50, 60, 70, 80, 90 };
        static const UBYTE pal4[2 * 4] = { 0x80, 1, 2, 3, 0x40, 4, 5, 6 };    /* A, R, G, B */
        static const UBYTE idx[8] = { 0, 1, 0xee, 0xee, 2, 9, 0xee, 0xee };   /* rows of 4 */

        Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx);
        CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);     /* no palette yet */
        Core_ColorTable(&core, GL_COLOR_TABLE, GL_RGB, 3, GL_RGB, GL_UNSIGNED_BYTE, pal3);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        CHECK_HEX(Texel(t, 0, 0, 0), 0xff0a141eUL);
        CHECK_HEX(Texel(t, 0, 1, 0), 0xff28323cUL);
        CHECK_HEX(Texel(t, 0, 0, 1), 0xff46505aUL);
        CHECK_HEX(Texel(t, 0, 1, 1), 0xff000000UL);                /* index 9 of 3 */
        Core_ColorTable(&core, GL_SHARED_TEXTURE_PALETTE_EXT, GL_RGBA, 2, GL_RGBA, GL_UNSIGNED_BYTE, pal4);
        Core_TexSubImage2DX(&core, GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_COLOR_INDEX, GL_UNSIGNED_BYTE, idx);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        CHECK_HEX(Texel(t, 0, 0, 0), 0x80010203UL);
        CHECK_HEX(Texel(t, 0, 1, 0), 0x40040506UL);
        CHECK_HEX(Texel(t, 0, 0, 1), 0xff46505aUL);                /* the sub image's one row */
        /* EXT_paletted_texture's internal format: stored as the palette's base */
        Core_ColorTable(&core, GL_TEXTURE_2D, GL_RGB, 3, GL_RGB, GL_UNSIGNED_BYTE, pal3);
        Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_COLOR_INDEX8_EXT, 2, 2, 0, GL_COLOR_INDEX,
                         GL_UNSIGNED_BYTE, idx);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        CHECK_INT(t->base, GL_RGB);
        Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_COLOR_INDEX, GL_FLOAT, idx);
        CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
        Core_ColorTable(&core, GL_COLOR_TABLE, GL_RGB, 257, GL_RGB, GL_UNSIGNED_BYTE, pal3);
        CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
        Core_ColorTable(&core, GL_TEXTURE_1D, GL_RGB, 3, GL_RGB, GL_UNSIGNED_BYTE, pal3);
        CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
        Core_Enable(&core, GL_SHARED_TEXTURE_PALETTE_EXT, 1);
        CHECK_INT(Core_IsEnabled(&core, GL_SHARED_TEXTURE_PALETTE_EXT), 1);
        Core_Enable(&core, GL_SHARED_TEXTURE_PALETTE_EXT, 0);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        CHECK(strstr(CORE_EXTENSIONS RGL_PALETTE_EXTENSIONS, "GL_EXT_shared_texture_palette") != NULL);
    }
    Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_RGBA, GL_FLOAT, fl);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_HEX(Texel(t, 0, 0, 0), 0xff0080ffUL);     /* 0, 0.5, 1, 2 -> 00 80 ff ff */
    CHECK_HEX(Texel(t, 0, 1, 0), 0xff0040bfUL);     /* -1, 0.25, 0.75, 1 */
    Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_LUMINANCE, 2, 1, 0, GL_LUMINANCE, GL_UNSIGNED_SHORT, us);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_HEX(Texel(t, 0, 0, 0), 0xffUL);
    CHECK_HEX(Texel(t, 0, 1, 0), 0x80UL);
    Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_LUMINANCE, 2, 1, 0, GL_LUMINANCE, GL_BYTE, sb);
    CHECK_HEX(Texel(t, 0, 0, 0), 0x00UL);
    CHECK_HEX(Texel(t, 0, 1, 0), 0xffUL);
    Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_RGB8, 2, 1, 0, GL_RED, GL_UNSIGNED_BYTE, red);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_HEX(Texel(t, 0, 0, 0), 0xffc80000UL);
    CHECK_HEX(Texel(t, 0, 1, 0), 0xff640000UL);
    Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_RGB8, 2, 1, 0, GL_RGB, 0x7fff, red);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);   /* refused where it always was */
    Core_TexMemStat(&core, &cur, &peak);
    CHECK(cur > 0 && peak >= cur);

    /* the environment colour: GL_BLEND and RGBA GL_DECAL on the combiner */
    Fresh(1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 4);
    Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_LUMINANCE, 2, 1, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, red);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexEnvfv(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, plain);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_BLEND);
    Draw1();
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_HEX(LastReg(R_PP_TFACTOR_0), 0x40ff8000UL);
    CHECK_HEX(LastReg(R_PP_TXCBLEND_0), (R_TXC_ARG_DIFFUSE_COLOR << R_TXC_ARG_A_SHIFT)
              | (R_TXC_ARG_TFACTOR_COLOR << R_TXC_ARG_B_SHIFT)
              | (R_TXC_ARG_R0_COLOR << R_TXC_ARG_C_SHIFT) | R_TXC_OP_LERP);
    CHECK_HEX(LastReg(R_PP_TXABLEND_0), (R_TXA_ARG_DIFFUSE_ALPHA << R_TXC_ARG_C_SHIFT) | R_TXC_OP_MADD);
    start = (ULONG) (cs.ptr - stream);
    Draw1();                                        /* nothing changed: no TFACTOR */
    CHECK_HEX(RegSince(start, R_PP_TFACTOR_0), 0xdeadbeefUL);
    fv[0] = 0.0f; fv[1] = 0.0f; fv[2] = 1.0f; fv[3] = 1.0f;
    Core_TexEnvfv(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, fv);
    start = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK_HEX(RegSince(start, R_PP_TFACTOR_0), 0xff0000ffUL);
    Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_RGBA, GL_FLOAT, fl);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
    Draw1();
    CHECK_HEX(LastReg(R_PP_TXCBLEND_0), (R_TXC_ARG_DIFFUSE_COLOR << R_TXC_ARG_A_SHIFT)
              | (R_TXC_ARG_R0_COLOR << R_TXC_ARG_B_SHIFT)
              | (R_TXC_ARG_R0_ALPHA << R_TXC_ARG_C_SHIFT) | R_TXC_OP_LERP);
    CHECK_HEX(LastReg(R_PP_TXABLEND_0), (R_TXA_ARG_DIFFUSE_ALPHA << R_TXC_ARG_C_SHIFT) | R_TXC_OP_MADD);
    Core_TexEnvfv(&core, GL_TEXTURE_ENV, 0x7fff, fv);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* gluPerspective and gluLookAt */
    Fresh(1);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_Perspective(&core, 90.0f, 2.0f, 1.0f, 3.0f);
    m = Core_TopMatrix(&core, GL_PROJECTION);
    CHECK(Near(m->m[0], 0.5f));                     /* near / (aspect * near tan 45) */
    CHECK(Near(m->m[5], 1.0f));
    CHECK(Near(m->m[10], -2.0f));                   /* -(f + n) / (f - n) */
    CHECK(Near(m->m[14], -3.0f));                   /* -2 f n / (f - n) */
    CHECK(Near(m->m[11], -1.0f));
    Core_Perspective(&core, 90.0f, 0.0f, 1.0f, 3.0f);   /* GLU returns early */
    CHECK(Near(m->m[0], 0.5f));
    Core_MatrixMode(&core, GL_MODELVIEW);
    fv[0] = 5.0f; fv[1] = 0.0f; fv[2] = 0.0f;           /* the eye on +x */
    fv[3] = 0.0f; fv[4] = 0.0f; fv[5] = 0.0f;           /* looking at the origin */
    fv[6] = 0.0f; fv[7] = 1.0f; fv[8] = 0.0f;
    Core_LookAt(&core, fv, fv + 3, fv + 6);
    m = Core_TopMatrix(&core, GL_MODELVIEW);
    /* the origin lands 5 in front of the eye: (0, 0, -5) */
    CHECK(Near(m->m[12], 0.0f));
    CHECK(Near(m->m[13], 0.0f));
    CHECK(Near(m->m[14], -5.0f));
    /* +z of the world points to the eye's left: x_eye = -1 */
    CHECK(Near(m->m[8], -1.0f));
    CHECK(Near(m->m[5], 1.0f));                     /* up stays up */
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* glTexCoord4f, glMultiDrawArrays, buffers, residency */
    Core_TexCoord4f(&core, 2.0f, 4.0f, 0.0f, 2.0f);     /* (as they are: the card divides, coord4.c) */
    Coord4_Current(&core, fv);
    CHECK(fv[0] == 2.0f && fv[1] == 4.0f && fv[2] == 0.0f && fv[3] == 2.0f);
    Core_TexCoord4f(&core, 3.0f, 5.0f, 7.0f, 0.0f);
    Coord4_Current(&core, fv);
    CHECK(fv[0] == 3.0f && fv[1] == 5.0f && fv[2] == 7.0f && fv[3] == 0.0f);
    Core_TexCoord4f(&core, 3.0f, 5.0f, 0.0f, 1.0f);
    Core_MultiDrawArrays(&core, GL_TRIANGLES, NULL, NULL, -1);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    Core_DrawBuffer(&core, GL_FRONT);
    Core_GetIntegervX(&core, GL_DRAW_BUFFER, iv); CHECK_INT(iv[0], (LONG) GL_FRONT);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Core_DrawBuffer(&core, GL_RIGHT);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    Core_ReadBuffer(&core, GL_NONE);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core_GenTextures(&core, 1, names);
    Core_BindTexture(&core, GL_TEXTURE_2D, names[0]);
    CHECK_INT(Core_AreTexturesResident(&core, 1, names), 1);
    names[1] = 999;
    CHECK_INT(Core_AreTexturesResident(&core, 2, names), 0);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    Core_IndexPointer(&core, GL_UNSIGNED_SHORT, 0, NULL);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core_EdgeFlag(&core, 0);
    Core_GetIntegervX(&core, GL_EDGE_FLAG, iv); CHECK_INT(iv[0], 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* glInterleavedArrays: GL_T2F_C4UB_V3F sets three arrays, the normal off */
    {
        static UBYTE ilv[2 * 24];

        Core_EnableClientState(&core, GL_NORMAL_ARRAY, 1);
        Core_InterleavedArrays(&core, GL_T2F_C4UB_V3F, 0, ilv);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        CHECK(core.va.enabled && core.ca.enabled && core.ta[core.client_unit].enabled);
        CHECK_INT(core.na.enabled, 0);
        CHECK(core.ta[core.client_unit].ptr == ilv && core.ca.ptr == ilv + 8 && core.va.ptr == ilv + 12);
        CHECK_INT(core.va.stride, 24);
        CHECK_INT(core.ca.type, GL_UNSIGNED_BYTE);
        CHECK_INT(core.va.size, 3);
        Core_InterleavedArrays(&core, GL_V2F, 40, ilv);
        CHECK_INT(core.ca.enabled, 0);
        CHECK_INT(core.va.stride, 40);
        Core_InterleavedArrays(&core, 0x7fff, 0, ilv);
        CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    }

    /* gluBuild2DMipmaps: 3 x 3 goes to 4 x 4 (GLU's nearest power), then
     * 2 x 2 and 1 x 1, each the mean of the level above */
    {
        static const UBYTE l3[3 * 4] = { 0, 0, 0, 0, 0, 0, 0, 0, 255, 255, 255, 0 };   /* rows of 4 */
        struct CoreTex *tm;

        Fresh(1);
        Core_BindTexture(&core, GL_TEXTURE_2D, 9);
        CHECK_INT(Core_Build2DMipmaps(&core, GL_TEXTURE_2D, GL_LUMINANCE, 3, 3, GL_LUMINANCE,
                                      GL_UNSIGNED_BYTE, l3), 0);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        tm = core.tex[9];
        CHECK(tm != NULL && tm->w == 4 && tm->h == 4);
        if (tm != NULL)
        {
            CHECK_HEX(tm->levels, 0x7UL);           /* 4 x 4, 2 x 2, 1 x 1 */
            CHECK_HEX(Texel(tm, 0, 0, 0), 0x00UL);
            CHECK_HEX(Texel(tm, 0, 3, 3), 0xffUL);  /* the bottom row of 3 at 255 */
            CHECK_HEX(Texel(tm, 2, 0, 0), 0x40UL);  /* a quarter of the 4 x 4 is 255 */
        }
        CHECK_INT(Core_Build2DMipmaps(&core, GL_TEXTURE_2D, GL_LUMINANCE, 0, 3, GL_LUMINANCE,
                                      GL_UNSIGNED_BYTE, l3), 100901);
        CHECK_INT(Core_Build2DMipmaps(&core, 0x7fff, GL_LUMINANCE, 3, 3, GL_LUMINANCE,
                                      GL_UNSIGNED_BYTE, l3), 100900);
    }
}

/* --- Textures ------------------------------------------------------------------- */

/* texel k of a level, as the GPU reads it */
static ULONG Texel(const struct CoreTex *t, ULONG l, ULONG x, ULONG y)
{
    ULONG byte;
    ULONG g;

    byte = t->lofs[l] + y * t->pitch[l] + x * t->cpp;
    g = R2Cs_Swap32(vram[(t->gpu - TEX_GPU + byte) / 4]);   /* tex_swap: stored reversed */
    g >>= (byte & 3) * 8;
    return t->cpp == 1 ? (g & 0xff) : t->cpp == 4 ? g : (g & 0xffff);
}

static void test_textures(void)
{
    UBYTE rgba[8 * 8 * 4];
    UBYTE lm[16 * 16 * 2];
    UBYTE l8[4 * 4];
    struct CoreTex *t;
    struct R2ChkState st;
    ULONG i;
    LONG lvl;
    ULONG wd;

    Fresh(1);
    for (i = 0; i < 8 * 8; i++)
    {
        rgba[i * 4 + 0] = (UBYTE) (i * 3);
        rgba[i * 4 + 1] = (UBYTE) (i * 5);
        rgba[i * 4 + 2] = (UBYTE) (i * 7);
        rgba[i * 4 + 3] = (UBYTE) (i & 1 ? 255 : 0);
    }
    Core_BindTexture(&core, GL_TEXTURE_2D, 5);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    t = core.tex[5];
    CHECK(t != NULL && t->gpu != 0);
    CHECK_INT(t->cpp, 2);
    CHECK_INT(t->pitch[0], 32);         /* 16 bytes of texels padded to 32 */
    /* ARGB4444 */
    for (i = 0; i < 8 * 8; i++)
        if (Texel(t, 0, i % 8, i / 8) != ((((ULONG) rgba[i * 4 + 3] >> 4) << 12)
                                          | (((ULONG) rgba[i * 4 + 0] >> 4) << 8)
                                          | (((ULONG) rgba[i * 4 + 1] >> 4) << 4)
                                          | ((ULONG) rgba[i * 4 + 2] >> 4)))
            break;
    CHECK_INT(i, 64);
    /* the stored dword holds texel 0 in its LOW half, byte-reversed */
    CHECK_HEX(vram[(t->gpu - TEX_GPU) / 4],
              R2Cs_Swap32((Texel(t, 0, 1, 0) << 16) | Texel(t, 0, 0, 0)));
    /* mip levels 1..3 */
    for (lvl = 1; lvl <= 3; lvl++)
    {
        wd = 8 >> lvl;
        Core_TexImage2D(&core, GL_TEXTURE_2D, lvl, 4, (LONG) wd, (LONG) wd, 0, GL_RGBA,
                        GL_UNSIGNED_BYTE, rgba);
    }
    CHECK_INT(core.tex[5]->levels, 0xf);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 1, 4, 3, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);      /* not the chain's size */

    /* a lightmap in MiniGL's 4_4_4_4 source format, as GLQuake uploads it */
    for (i = 0; i < 16 * 16; i++)
    {
        lm[i * 2 + 0] = (UBYTE) (0xf0 | (i & 15));      /* A = 15, R = i & 15 */
        lm[i * 2 + 1] = (UBYTE) i;
    }
    Core_BindTexture(&core, GL_TEXTURE_2D, 6);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, MGL_UNSIGNED_SHORT_4_4_4_4, 16, 16, 0,
                    MGL_UNSIGNED_SHORT_4_4_4_4, GL_UNSIGNED_BYTE, lm);
    t = core.tex[6];
    CHECK_HEX(Texel(t, 0, 3, 2), ((ULONG) lm[(2 * 16 + 3) * 2] << 8) | lm[(2 * 16 + 3) * 2 + 1]);
    /* a sub-rectangle starting at an odd column: the edge dwords merge */
    memset(lm, 0, sizeof(lm));
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 3, 4, 5, 2, MGL_UNSIGNED_SHORT_4_4_4_4,
                       GL_UNSIGNED_BYTE, lm);
    CHECK_HEX(Texel(t, 0, 3, 4), 0);
    CHECK_HEX(Texel(t, 0, 7, 5), 0);
    CHECK_HEX(Texel(t, 0, 2, 4), 0xf000UL | (((4 * 16 + 2) & 15) << 8) | ((4 * 16 + 2) & 0xff));
    CHECK_HEX(Texel(t, 0, 8, 5), 0xf000UL | (((5 * 16 + 8) & 15) << 8) | ((5 * 16 + 8) & 0xff));

    /* hazards: an upload waits only for a texture drawn in this epoch, and
     * one wait makes every texture safe (Regression 2026-11-02: each
     * texture kept its own flag, so a frame of lightmap updates waited
     * once per lightmap) */
    {
        ULONG w0 = idle_waits;
        UBYTE row[16 * 2];
        memset(row, 0x55, sizeof(row));
        core.tex[5]->use_epoch = core.epoch;        /* both drawn this epoch */
        core.tex[6]->use_epoch = core.epoch;
        Core_BindTexture(&core, GL_TEXTURE_2D, 6);
        Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 0, 16, 1, MGL_UNSIGNED_SHORT_4_4_4_4,
                           GL_UNSIGNED_BYTE, row);
        CHECK_INT(idle_waits - w0, 1);
        Core_BindTexture(&core, GL_TEXTURE_2D, 5);
        Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 0, 8, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        CHECK_INT(idle_waits - w0, 1);              /* the GPU was idle already */
        core.tex[5]->use_epoch = core.epoch;
        Core_GpuIdle(&core);                        /* a frame's fence passed */
        Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 0, 8, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        CHECK_INT(idle_waits - w0, 1);
        Core_BindTexture(&core, GL_TEXTURE_2D, 6);
    }

    /* Regression (2026-11-02, found reviewing the epochs): a texture drawn
     * in a later frame without its registers being emitted again is still
     * in use -- the use is stamped at the draw, not at the emit */
    {
        ULONG w0;
        UBYTE row[16 * 2];
        memset(row, 0x11, sizeof(row));
        Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
        Core_BindTexture(&core, GL_TEXTURE_2D, 6);
        Core_Enable(&core, GL_TEXTURE_2D, 1);
        Core_Begin(&core, GL_TRIANGLES);
        Core_Vertex3f(&core, 0, 0, 0); Core_Vertex3f(&core, 1, 0, 0); Core_Vertex3f(&core, 0, 1, 0);
        Core_End(&core);
        Core_GpuIdle(&core);                    /* frame over */
        Core_Begin(&core, GL_TRIANGLES);        /* the same texture, nothing re-emitted */
        Core_Vertex3f(&core, 0, 0, 0); Core_Vertex3f(&core, 1, 0, 0); Core_Vertex3f(&core, 0, 1, 0);
        Core_End(&core);
        w0 = idle_waits;
        Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 0, 16, 1, MGL_UNSIGNED_SHORT_4_4_4_4,
                           GL_UNSIGNED_BYTE, row);
        CHECK_INT(idle_waits - w0, 1);
        Core_Enable(&core, GL_TEXTURE_2D, 0);
    }

    /* luminance: four texels a dword */
    for (i = 0; i < 16; i++)
        l8[i] = (UBYTE) (0x10 * i);
    Core_BindTexture(&core, GL_TEXTURE_2D, 7);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_LUMINANCE, 4, 4, 0, GL_LUMINANCE,
                    GL_UNSIGNED_BYTE, l8);
    CHECK_INT(core.tex[7]->cpp, 1);
    CHECK_HEX(Texel(core.tex[7], 0, 2, 3), 0xe0);

    /* draw with unit 0 = texture 5 (MODULATE), unit 1 = lightmap 6 */
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 5);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 6);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    CHECK_INT(Core_UnitsOn(&core), 3);
    Core_Begin(&core, GL_POLYGON);
    for (i = 0; i < 5; i++)
    {
        Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, (float) i, 0.5f);
        Core_MultiTexCoord2f(&core, GL_TEXTURE1_ARB, 0.25f, (float) i);
        Core_Vertex3f(&core, (float) i, 1.0f, 2.0f);
    }
    Core_End(&core);
    CHECK_INT(core.vtx_dw, 8);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_INT(st.draws, 3);         /* the two hazard-test triangles and the polygon */
}

/* --- State encoding -------------------------------------------------------------- */

/* The last value written to reg in the stream (0xdeadbeef if none). */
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

static void Draw1(void)
{
    Core_Begin(&core, GL_TRIANGLES);
    Core_Vertex3f(&core, 0, 0, 0);
    Core_Vertex3f(&core, 1, 0, 0);
    Core_Vertex3f(&core, 0, 1, 0);
    Core_End(&core);
}

/* The most dwords one Core_Validate writes: the defaults and every block,
 * two textures, every switch on. A draw reserves CORE_STATE_MAX before it
 * validates, so a flush (and a dropped frame) cannot fall between the
 * state and the draw. */
static void test_state_max(void)
{
    UBYTE rgba[8 * 8 * 4];
    ULONG *at;
    ULONG n;
    ULONG i;

    Fresh(1);
    for (i = 0; i < sizeof(rgba); i++)
        rgba[i] = (UBYTE) i;
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 6);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 5);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_Enable(&core, GL_DEPTH_TEST, 1);
    Core_Enable(&core, GL_BLEND, 1);
    Core_Enable(&core, GL_ALPHA_TEST, 1);
    Core_Enable(&core, GL_CULL_FACE, 1);
    Core_Scissor(&core, 10, 20, 100, 50);
    Core_Enable(&core, GL_SCISSOR_TEST, 1);
    Core_SetZOffset(&core, -0.0005f);
    Core_Enable(&core, MGL_Z_OFFSET, 1);
    Core_ColorMask(&core, 1, 1, 0, 1);
    Core_PointSize(&core, 3.0f);
    /* 2026-11-07: lighting, every light on */
    Core_Enable(&core, GL_LIGHTING, 1);
    Core_Enable(&core, GL_COLOR_MATERIAL, 1);
    for (i = 0; i < CORE_LIGHTS; i++)
        Core_Enable(&core, GL_LIGHT0 + i, 1);
    core.dirty = D_ALL;
    core.vnorm = 1;
    at = cs.ptr;
    Core_Validate(&core);
    Hw_VertexFormat(&core, 3);
    n = (ULONG) (cs.ptr - at);
    printf("  the whole state: %lu dwords (CORE_STATE_MAX %lu)\n", (unsigned long) n,
           (unsigned long) CORE_STATE_MAX);
    CHECK(n <= CORE_STATE_MAX);
}

static void test_state(void)
{
    struct R2ChkState st;
    ULONG v;

    Fresh(0);
    Core_DepthFunc(&core, GL_LEQUAL);
    Core_Enable(&core, GL_DEPTH_TEST, 1);
    Core_DepthMask(&core, 0);
    Core_BlendFunc(&core, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    Core_Enable(&core, GL_BLEND, 1);
    Core_AlphaFunc(&core, GL_GREATER, 0.666f);
    Core_Enable(&core, GL_ALPHA_TEST, 1);
    Core_CullFace(&core, GL_FRONT);
    Core_Enable(&core, GL_CULL_FACE, 1);
    Core_ShadeModel(&core, GL_FLAT);
    Core_Scissor(&core, 10, 20, 100, 50);
    Core_Enable(&core, GL_SCISSOR_TEST, 1);
    Core_SetZOffset(&core, -0.0005f);
    Core_Enable(&core, MGL_Z_OFFSET, 1);
    Core_ColorMask(&core, 1, 1, 0, 1);
    Draw1();
    CHECK_INT(Checked(&st), R2CE_OK);
    v = LastReg(R_RB3D_ZSTENCILCNTL);
    CHECK_HEX(v & R_Z_TEST_LESS * 7, 2UL << 4);     /* LEQUAL = R200 2 */
    CHECK(!(v & R_Z_WRITE_ENABLE));
    v = LastReg(R_RB3D_CNTL);
    CHECK(v & R_Z_ENABLE);
    CHECK(v & R_ALPHA_BLEND_ENABLE);
    CHECK(!(v & R_SEPARATE_ALPHA_ENABLE));      /* only for equations / separate factors */
    CHECK(v & R_PLANE_MASK_ENABLE);
    CHECK_HEX(LastReg(R_RB3D_PLANEMASK), 0xffe0UL);  /* RGB565 without blue */
    CHECK_HEX(LastReg(R_RB3D_BLENDCNTL), (R_BLEND_GL_SRC_ALPHA << 16) | (R_BLEND_GL_ONE_MINUS_SRC_ALPHA << 24));
    CHECK_HEX(LastReg(R_RB3D_CBLENDCNTL), (R_BLEND_GL_SRC_ALPHA << 16) | (R_BLEND_GL_ONE_MINUS_SRC_ALPHA << 24));
    CHECK_HEX(LastReg(R_RB3D_ABLENDCNTL), (R_BLEND_GL_SRC_ALPHA << 16) | (R_BLEND_GL_ONE_MINUS_SRC_ALPHA << 24));
    /* glBlendEquation, glBlendFuncSeparate: colour by CBLENDCNTL, alpha by ABLENDCNTL */
    Core_BlendFuncSeparate(&core, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ZERO);
    Core_BlendEquation(&core, GL_FUNC_REVERSE_SUBTRACT);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Draw1();
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK(LastReg(R_RB3D_CNTL) & R_SEPARATE_ALPHA_ENABLE);
    CHECK_HEX(LastReg(R_RB3D_CBLENDCNTL), R_COMB_FCN_RSUB_CLAMP | (R_BLEND_GL_SRC_ALPHA << 16)
              | (R_BLEND_GL_ONE_MINUS_SRC_ALPHA << 24));
    CHECK_HEX(LastReg(R_RB3D_BLENDCNTL), LastReg(R_RB3D_CBLENDCNTL));
    CHECK_HEX(LastReg(R_RB3D_ABLENDCNTL), R_COMB_FCN_RSUB_CLAMP | (R_BLEND_GL_ONE << 16) | (R_BLEND_GL_ZERO << 24));
    Core_BlendEquation(&core, GL_MAX);      /* MIN, MAX: factors ONE, ONE (as Mesa's r200) */
    Draw1();
    CHECK_HEX(LastReg(R_RB3D_CBLENDCNTL), R_COMB_FCN_MAX | (R_BLEND_GL_ONE << 16) | (R_BLEND_GL_ONE << 24));
    CHECK_HEX(LastReg(R_RB3D_ABLENDCNTL), R_COMB_FCN_MAX | (R_BLEND_GL_ONE << 16) | (R_BLEND_GL_ONE << 24));
    /* blending off: ADD, ONE, ZERO, or MIN/RSUB spoil unblended drawing; on again: MAX back */
    Core_Enable(&core, GL_BLEND, 0);
    Draw1();
    CHECK_HEX(LastReg(R_RB3D_CBLENDCNTL), (R_BLEND_GL_ONE << 16) | (R_BLEND_GL_ZERO << 24));
    CHECK_HEX(LastReg(R_RB3D_ABLENDCNTL), (R_BLEND_GL_ONE << 16) | (R_BLEND_GL_ZERO << 24));
    CHECK(!(LastReg(R_RB3D_CNTL) & R_ALPHA_BLEND_ENABLE));
    Core_Enable(&core, GL_BLEND, 1);
    Draw1();
    CHECK_HEX(LastReg(R_RB3D_CBLENDCNTL), R_COMB_FCN_MAX | (R_BLEND_GL_ONE << 16) | (R_BLEND_GL_ONE << 24));
    Core_BlendEquation(&core, GL_ONE);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core_BlendFuncSeparate(&core, GL_ONE, GL_SRC_ALPHA_SATURATE, GL_ONE, GL_ZERO);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    /* back to GL_FUNC_ADD and plain glBlendFunc: the separate alpha factors end, the
     * three registers hold one value again */
    Core_BlendEquation(&core, GL_FUNC_ADD);
    Core_BlendFunc(&core, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    CHECK_INT((LONG) core.blend_x, 0);
    Draw1();
    CHECK(!(LastReg(R_RB3D_CNTL) & R_SEPARATE_ALPHA_ENABLE));
    CHECK_HEX(LastReg(R_RB3D_BLENDCNTL), (R_BLEND_GL_SRC_ALPHA << 16) | (R_BLEND_GL_ONE_MINUS_SRC_ALPHA << 24));
    CHECK_HEX(LastReg(R_RB3D_CBLENDCNTL), (R_BLEND_GL_SRC_ALPHA << 16) | (R_BLEND_GL_ONE_MINUS_SRC_ALPHA << 24));
    CHECK_HEX(LastReg(R_RB3D_ABLENDCNTL), (R_BLEND_GL_SRC_ALPHA << 16) | (R_BLEND_GL_ONE_MINUS_SRC_ALPHA << 24));
    CHECK_HEX(LastReg(R_PP_MISC), 170UL | (5UL << 8));   /* round(0.666 * 255), GREATER */
    CHECK(LastReg(R_PP_CNTL) & R_ALPHA_TEST_ENABLE);
    v = LastReg(R_SE_CNTL);
    CHECK(!(v & R_FFACE_SOLID));
    CHECK(v & R_BFACE_SOLID);
    CHECK(v & R_DIFFUSE_SHADE_FLAT);
    CHECK(v & R_ZBIAS_ENABLE_TRI);
    CHECK(LastReg(R_SE_TCL_UCP_VERT_BLEND_CTL) & R_CULL_FRONT);
    /* GL box (10, 20) 100 x 50, lower-left origin -> top-left inclusive */
    CHECK_HEX(LastReg(R_RE_TOP_LEFT), 10UL | ((ULONG) (H_ - 70) << 16));
    CHECK_HEX(LastReg(R_RE_WIDTH_HEIGHT), 109UL | ((ULONG) (H_ - 21) << 16));
    CHECK_HEX(LastReg(R_SE_ZBIAS_CONSTANT), R2Cs_FloatBits(-0.0005f));
    /* a scissor box past the edge is clamped, not wrapped */
    Core_Scissor(&core, -50, -50, 2000, 2000);
    Draw1();
    CHECK_HEX(LastReg(R_RE_TOP_LEFT), 0);
    CHECK_HEX(LastReg(R_RE_WIDTH_HEIGHT), (W_ - 1) | ((ULONG) (H_ - 1) << 16));
    CHECK_INT(Checked(&st), R2CE_OK);
    /* nothing changed: nothing re-emitted */
    v = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK_INT((ULONG) (cs.ptr - stream) - v, 2 + 12);
    /* errors */
    Core_BlendFunc(&core, GL_SRC_COLOR, GL_ZERO);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core_Begin(&core, GL_TRIANGLES);
    Core_Begin(&core, GL_TRIANGLES);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    Core_Enable(&core, GL_BLEND, 0);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    Core_End(&core);
    Core_End(&core);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_PopMatrix(&core);
    CHECK_INT(Core_GetError(&core), GL_STACK_UNDERFLOW);
    /* Regression (GLQuake in FS-UAE): valid caps without an R200 effect
     * are accepted and remembered, not refused */
    Core_Enable(&core, GL_STENCIL_TEST, 1);
    Core_Enable(&core, MGL_PERSPECTIVE_MAPPING, 0);
    Core_Enable(&core, GL_LIGHT0 + 3, 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(Core_IsEnabled(&core, GL_STENCIL_TEST), 1);
    CHECK_INT(Core_IsEnabled(&core, MGL_PERSPECTIVE_MAPPING), 0);
    CHECK_INT(Core_IsEnabled(&core, GL_LIGHT0 + 3), 1);
    CHECK_INT(Core_IsEnabled(&core, GL_LIGHT0 + 2), 0);
    Core_Enable(&core, 0x1234, 1);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
}

/* The last value written to reg from stream index start on (0xdeadbeef if
 * none). */
static ULONG RegSince(ULONG start, ULONG reg)
{
    ULONG i;
    ULONG n;
    ULONG h;
    ULONG k;
    ULONG val;

    val = 0xdeadbeefUL;
    n = (ULONG) (cs.ptr - stream);
    for (i = start; i < n; i += (R2_PKT_TYPE(h) == 2) ? 1 : 2 + R2_PKT_COUNT(h))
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

/* The shadow registers: a bind sends what differs, the rest stays; a lost
 * GPU state (clear, present) and a texture's new storage send it again. */
static void test_bind_shadow(void)
{
    static UBYTE pix[32 * 16 * 4];
    struct R2ChkState st;
    ULONG at;
    ULONG off1;
    ULONG off2;
    ULONG fmt3;

    Fresh(1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB, GL_UNSIGNED_BYTE, pix);
    Core_BindTexture(&core, GL_TEXTURE_2D, 2);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB, GL_UNSIGNED_BYTE, pix);
    Core_BindTexture(&core, GL_TEXTURE_2D, 3);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 32, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix);
    off1 = core.tex[1]->gpu;
    off2 = core.tex[2]->gpu;
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Draw1();
    CHECK_HEX(LastReg(R_PP_TXOFFSET_0), off1);

    /* the same format and size: TXOFFSET alone, no vertex format */
    at = (ULONG) (cs.ptr - stream);
    Core_BindTexture(&core, GL_TEXTURE_2D, 2);
    Draw1();
    CHECK_HEX(RegSince(at, R_PP_TXOFFSET_0), off2);
    CHECK_HEX(RegSince(at, R_PP_TXFILTER_0), 0xdeadbeefUL);
    CHECK_HEX(RegSince(at, R_PP_TXCBLEND_0), 0xdeadbeefUL);
    CHECK_HEX(RegSince(at, R_PP_CNTL), 0xdeadbeefUL);
    CHECK_HEX(RegSince(at, R_SE_VTX_FMT_0), 0xdeadbeefUL);
    CHECK_INT((ULONG) (cs.ptr - stream) - at, 2 + 2 + 3 * 6);

    /* another size and an alpha base: the format block and the combiner */
    at = (ULONG) (cs.ptr - stream);
    Core_BindTexture(&core, GL_TEXTURE_2D, 3);
    Draw1();
    fmt3 = RegSince(at, R_PP_TXFORMAT_0);
    CHECK(fmt3 != 0xdeadbeefUL);
    CHECK_HEX(RegSince(at, R_PP_TXOFFSET_0), core.tex[3]->gpu);
    CHECK(RegSince(at, R_PP_TXABLEND_0) != 0xdeadbeefUL);
    CHECK_HEX(RegSince(at, R_SE_VTX_FMT_0), 0xdeadbeefUL);

    /* back to 1: every texture register it differs in */
    at = (ULONG) (cs.ptr - stream);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Draw1();
    CHECK_HEX(RegSince(at, R_PP_TXOFFSET_0), off1);
    CHECK(RegSince(at, R_PP_TXFORMAT_0) != 0xdeadbeefUL && RegSince(at, R_PP_TXFORMAT_0) != fmt3);

    /* new storage of the bound texture at the same address: TXOFFSET again */
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB, GL_UNSIGNED_BYTE, pix);
    CHECK_HEX(core.tex[1]->gpu, off1);
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK_HEX(RegSince(at, R_PP_TXOFFSET_0), off1);
    /* a sub-image: nothing (as before the shadows) */
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_RGB, GL_UNSIGNED_BYTE, pix);
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK_INT((ULONG) (cs.ptr - stream) - at, 2 + 3 * 6);

    /* off and on: PP_CNTL and the vertex format both ways, the texture stays */
    at = (ULONG) (cs.ptr - stream);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Draw1();
    CHECK(!(RegSince(at, R_PP_CNTL) & R_TEX_0_ENABLE));
    CHECK(RegSince(at, R_SE_VTX_FMT_1) == 0);
    at = (ULONG) (cs.ptr - stream);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Draw1();
    CHECK(RegSince(at, R_PP_CNTL) & R_TEX_0_ENABLE);
    CHECK(RegSince(at, R_SE_VTX_FMT_1) != 0xdeadbeefUL);
    CHECK_HEX(RegSince(at, R_PP_TXOFFSET_0), 0xdeadbeefUL);

    /* a clear overwrites PP_CNTL and the combiner, not the texture */
    Core_Clear(&core, GL_COLOR_BUFFER_BIT);
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK(RegSince(at, R_PP_CNTL) & R_TEX_0_ENABLE);
    CHECK(RegSince(at, R_PP_TXCBLEND_0) != 0xdeadbeefUL);
    CHECK_HEX(RegSince(at, R_SE_VAP_CNTL), R_VAP_TCL_ENABLE | (9UL << R_VAP_VF_MAX_VTX_NUM_SHIFT));
    CHECK(RegSince(at, R_SE_VTX_FMT_1) != 0xdeadbeefUL);
    CHECK_HEX(RegSince(at, R_PP_TXOFFSET_0), 0xdeadbeefUL);
    /* nor did it break the next bind */
    at = (ULONG) (cs.ptr - stream);
    Core_BindTexture(&core, GL_TEXTURE_2D, 2);
    Draw1();
    CHECK_HEX(RegSince(at, R_PP_TXOFFSET_0), off2);
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* The register state at every draw, as hashes: a register file (type-0
 * writes, data ports as their last value), the TCL's vector and scalar
 * memory (the MVP lives there), and the draw packet. Returns the draws
 * seen. */
static ULONG regfile[0x4000 / 4];

static ULONG DrawStates(ULONG *hash, ULONG max)
{
    ULONG i;
    ULONG n;
    ULONG h;
    ULONG k;
    ULONG reg;
    ULONG len;
    ULONG f;
    ULONG nd;

    ULONG vaddr;
    ULONG saddr;

    memset(regfile, 0, sizeof(regfile));
    memset(vecmem, 0, sizeof(vecmem));
    memset(scalmem, 0, sizeof(scalmem));
    vaddr = 0;
    saddr = 0;
    nd = 0;
    n = (ULONG) (cs.ptr - stream);
    for (i = 0; i < n; i += len)
    {
        h = V(i);
        len = (R2_PKT_TYPE(h) == 2) ? 1 : 2 + R2_PKT_COUNT(h);
        if (R2_PKT_TYPE(h) == 0)
        {
            for (k = 0; k <= R2_PKT_COUNT(h); k++)
            {
                reg = R2_PKT0_ONE_REG_WR(h) ? R2_PKT0_REG(h) : R2_PKT0_REG(h) + 4 * k;
                if (reg == R_SE_TCL_VECTOR_INDX_REG)
                    vaddr = (V(i + 1 + k) & 0xffffUL) * 4;
                else if (reg == R_SE_TCL_VECTOR_DATA_REG)
                    vecmem[vaddr++ % (sizeof(vecmem) / 4)] = V(i + 1 + k);
                else if (reg == R_SE_TCL_SCALAR_INDX_REG)
                    saddr = V(i + 1 + k) & 0xffffUL;
                else if (reg == R_SE_TCL_SCALAR_DATA_REG)
                    scalmem[saddr++ % (sizeof(scalmem) / 4)] = V(i + 1 + k);
                else if (reg < sizeof(regfile) / sizeof(regfile[0]) * 4)
                    regfile[reg / 4] = V(i + 1 + k);
            }
        }
        else if (R2_PKT_TYPE(h) == 3 && R2_PKT3_OPCODE(h) != R2_OP_NOP && nd < max)
        {
            f = 2166136261UL;
            for (k = 0; k < sizeof(regfile) / sizeof(regfile[0]); k++)
                f = (f ^ regfile[k]) * 16777619UL;
            for (k = 0; k < sizeof(vecmem) / 4; k++)
                f = (f ^ vecmem[k]) * 16777619UL;
            for (k = 0; k < sizeof(scalmem) / 4; k++)
                f = (f ^ scalmem[k]) * 16777619UL;
            for (k = 0; k < len; k++)
                f = (f ^ V(i + k)) * 16777619UL;
            hash[nd++] = f;
        }
    }
    return nd;
}

static ULONG ShRand(ULONG *seed)
{
    *seed = *seed * 1103515245UL + 12345UL;
    return (*seed >> 16) & 0x7fff;
}

/* A random GL sequence of binds, texture units, enables, environments,
 * filters, uploads, clears and draws. */
static void ShadowRun(ULONG no_shadow, ULONG seed)
{
    static UBYTE pix[32 * 32 * 4];
    static const ULONG fmt[6] = { GL_RGB, GL_RGB, GL_RGBA, GL_LUMINANCE, GL_ALPHA,
                                  MGL_UNSIGNED_SHORT_4_4_4_4 };
    static const ULONG env[4] = { GL_MODULATE, GL_REPLACE, GL_DECAL, GL_ADD };
    ULONG step;
    ULONG r;
    ULONG name;
    ULONG sz;

    Fresh(1);
    core.no_shadow = no_shadow;
    for (name = 1; name <= 8; name++)
    {
        Core_BindTexture(&core, GL_TEXTURE_2D, name);
        sz = (name & 1) ? 16 : 32;
        if (fmt[name % 6] == MGL_UNSIGNED_SHORT_4_4_4_4)
            Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, (LONG) sz, 16, 0, GL_RGBA,
                            MGL_UNSIGNED_SHORT_4_4_4_4, pix);
        else
            Core_TexImage2D(&core, GL_TEXTURE_2D, 0, (LONG) fmt[name % 6], (LONG) sz, 16, 0,
                            fmt[name % 6], GL_UNSIGNED_BYTE, pix);
    }
    for (step = 0; step < 600; step++)
    {
        r = ShRand(&seed);
        if ((r & 0x700) == 0x700)
        {
            /* the matrices, GLQuake's way: push, turn, draw later, pop */
            switch (ShRand(&seed) % 6)
            {
                case 0: Core_PushMatrix(&core); break;
                case 1: Core_PopMatrix(&core); break;
                case 2: Core_Rotatef(&core, (float) (ShRand(&seed) % 360), 0.0f, 0.0f, 1.0f); break;
                case 3: Core_Translatef(&core, 0.5f, (float) (ShRand(&seed) % 7), -1.0f); break;
                case 4: Core_LoadIdentity(&core); break;
                default:
                    Core_MatrixMode(&core, GL_PROJECTION);
                    if (ShRand(&seed) & 1)
                        Core_PushMatrix(&core);
                    else
                        Core_PopMatrix(&core);
                    Core_MatrixMode(&core, GL_MODELVIEW);
                    break;
            }
            (void) Core_GetError(&core);    /* stack under/overflow: fine here */
            continue;
        }
        switch (r % 13)
        {
            case 0: case 1: case 2:
                Core_BindTexture(&core, GL_TEXTURE_2D, 1 + ShRand(&seed) % 8);
                break;
            case 3:
                Core_ActiveTexture(&core, GL_TEXTURE0_ARB + ShRand(&seed) % 2);
                break;
            case 4:
                Core_Enable(&core, GL_TEXTURE_2D, ShRand(&seed) % 3 != 0);
                break;
            case 5:
                Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (LONG) env[ShRand(&seed) % 4]);
                break;
            case 6:
                Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                                   (ShRand(&seed) & 1) ? GL_LINEAR : GL_NEAREST);
                break;
            case 7:
                if (core.bound[core.active_unit] != 0 && core.tex[core.bound[core.active_unit]]->base == GL_RGBA)
                    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_RGBA,
                                       MGL_UNSIGNED_SHORT_4_4_4_4, pix);
                break;
            case 8:
                if (ShRand(&seed) % 4 == 0)
                    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
                else
                    Core_Enable(&core, GL_BLEND, ShRand(&seed) & 1);
                break;
            case 9:
                if (ShRand(&seed) % 8 == 0)
                    Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
                else
                    Core_Enable(&core, GL_ALPHA_TEST, ShRand(&seed) & 1);
                break;
            default:
                Core_Begin(&core, GL_TRIANGLE_FAN);
                Core_MultiTexCoord2f(&core, GL_TEXTURE1_ARB, 0.5f, 0.5f);
                Core_TexCoord2f(&core, 0.0f, 0.0f);
                Core_Vertex3f(&core, 0, 0, 0);
                Core_TexCoord2f(&core, 1.0f, 0.0f);
                Core_Vertex3f(&core, 1, 0, 0);
                Core_TexCoord2f(&core, 1.0f, 1.0f);
                Core_Vertex3f(&core, 1, 1, 0);
                Core_End(&core);
                break;
        }
    }
}

static void test_shadow_equivalence(void)
{
    static ULONG with[4000];
    static ULONG without[4000];
    struct R2ChkState st;
    ULONG nw;
    ULONG nwo;
    ULONG dw_with;
    ULONG dw_without;
    ULONG seed;
    ULONG i;
    int same;
    int smaller;

    same = 1;
    smaller = 1;
    for (seed = 1; seed <= 12; seed++)
    {
        ShadowRun(1, seed);
        CHECK_INT(Checked(&st), R2CE_OK);
        nwo = DrawStates(without, 4000);
        dw_without = (ULONG) (cs.ptr - stream);
        ShadowRun(0, seed);
        CHECK_INT(Checked(&st), R2CE_OK);
        nw = DrawStates(with, 4000);
        dw_with = (ULONG) (cs.ptr - stream);
        if (nw != nwo || nw < 50)
            same = 0;
        for (i = 0; i < nw && i < nwo; i++)
            if (with[i] != without[i])
            {
                if (same)
                    printf("  seed %lu: draw %lu differs\n", (unsigned long) seed, (unsigned long) i);
                same = 0;
            }
        if (dw_with >= dw_without)
            smaller = 0;
    }
    CHECK(same);
    CHECK(smaller);
    core.no_shadow = 0;
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* The bit-pattern vertex path (the hooks' hot path) writes the stream the
 * float path writes. */
static void BitsDraw(ULONG bits)
{
    static const float xyz[5][3] = { { -0.5f, -0.5f, 0.0f }, { 0.5f, -0.5f, 0.25f },
                                     { 0.6f, 0.4f, -0.75f }, { 0.0f, 0.6f, 1.0f },
                                     { -0.6f, 0.4f, 0.5f } };
    ULONG i;

    Core_Begin(&core, GL_TRIANGLE_FAN);
    for (i = 0; i < 5; i++)
    {
        if (bits)
        {
            CORE_TEXCOORD_BITS(&core, 0, R2_FBITS(xyz[i][1]), R2_FBITS(xyz[i][0]));
            CORE_TEXCOORD_BITS(&core, 1, R2_FBITS(xyz[i][2]), R2_FBITS(xyz[i][1]));
            Core_VertexBits(&core, R2_FBITS(xyz[i][0]), R2_FBITS(xyz[i][1]), R2_FBITS(xyz[i][2]));
        }
        else
        {
            Core_TexCoord2f(&core, xyz[i][1], xyz[i][0]);
            Core_MultiTexCoord2f(&core, GL_TEXTURE1_ARB, xyz[i][2], xyz[i][1]);
            Core_Vertex3f(&core, xyz[i][0], xyz[i][1], xyz[i][2]);
        }
    }
    Core_End(&core);
}

static void test_vertex_bits(void)
{
    static ULONG a[400];
    static UBYTE pix[16 * 16 * 3];
    ULONG na;
    ULONG nb;
    ULONG i;
    ULONG start;
    int same;

    Fresh(1);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 2);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB, GL_UNSIGNED_BYTE, pix);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB, GL_UNSIGNED_BYTE, pix);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    BitsDraw(0);                        /* the state goes out with the first */
    start = (ULONG) (cs.ptr - stream);
    BitsDraw(0);
    na = (ULONG) (cs.ptr - stream) - start;
    for (i = 0; i < na && i < 400; i++)
        a[i] = stream[start + i];
    start = (ULONG) (cs.ptr - stream);
    BitsDraw(1);
    nb = (ULONG) (cs.ptr - stream) - start;
    CHECK_INT(nb, na);
    CHECK_INT(na, 2 + 5 * 8);           /* xyz, colour, two coordinate sets */
    same = 1;
    for (i = 0; i < na && i < nb; i++)
        if (stream[start + i] != a[i])
            same = 0;
    CHECK(same);
    /* outside glBegin: ignored, as Core_Vertex3f */
    start = (ULONG) (cs.ptr - stream);
    Core_VertexBits(&core, 0, 0, 0);
    CHECK_INT((ULONG) (cs.ptr - stream), start);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* The MVP goes to the TCL only when its matrices differ from the ones
 * there (versions: a push copies one, a pop brings the saved one back). */
static void test_matrix_versions(void)
{
    ULONG at;

    Fresh(1);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Draw1();
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK_HEX(RegSince(at, R_SE_TCL_VECTOR_DATA_REG), 0xdeadbeefUL);   /* unchanged */
    /* push, change, pop without a draw: the world's MVP is still there */
    Core_PushMatrix(&core);
    Core_Rotatef(&core, 30.0f, 0.0f, 0.0f, 1.0f);
    Core_PopMatrix(&core);
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK_HEX(RegSince(at, R_SE_TCL_VECTOR_DATA_REG), 0xdeadbeefUL);
    /* push, change, draw: the entity's goes out; pop, draw: the world's again */
    Core_PushMatrix(&core);
    Core_Rotatef(&core, 30.0f, 0.0f, 0.0f, 1.0f);
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK(RegSince(at, R_SE_TCL_VECTOR_DATA_REG) != 0xdeadbeefUL);
    Core_PopMatrix(&core);
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK(RegSince(at, R_SE_TCL_VECTOR_DATA_REG) != 0xdeadbeefUL);
    /* a projection change sends it */
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_Rotatef(&core, 10.0f, 0.0f, 0.0f, 1.0f);
    Core_MatrixMode(&core, GL_MODELVIEW);
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK(RegSince(at, R_SE_TCL_VECTOR_DATA_REG) != 0xdeadbeefUL);
    /* a clear leaves the TCL's matrices alone: nothing again */
    Core_Clear(&core, GL_COLOR_BUFFER_BIT);
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK_HEX(RegSince(at, R_SE_TCL_VECTOR_DATA_REG), 0xdeadbeefUL);
    /* a rebase (a dropped frame: the GPU never saw it) sends it */
    Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK(RegSince(at, R_SE_TCL_VECTOR_DATA_REG) != 0xdeadbeefUL);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* glColor4f skips the conversion only for its own last floats: not after
 * a glColor4ub, whatever the floats left behind. */
static void test_color4f_repeat(void)
{
    float v[4];

    Fresh(1);
    Core_Color4f(&core, 1.0f, 0.5f, 0.0f, 1.0f);
    CHECK_HEX(core.cur_color, 0xff0080ffUL);
    Core_Color4f(&core, 1.0f, 0.5f, 0.0f, 1.0f);
    CHECK_HEX(core.cur_color, 0xff0080ffUL);
    Core_Color4ub(&core, 1, 2, 3, 4);
    CHECK_HEX(core.cur_color, 0x04030201UL);
    Core_Color4f(&core, 1.0f, 0.5f, 0.0f, 1.0f);       /* again after the ub */
    CHECK_HEX(core.cur_color, 0xff0080ffUL);
    Core_Color4ub(&core, 1, 2, 3, 4);
    Core_GetFloatv(&core, GL_CURRENT_COLOR, v);        /* floats from the bytes */
    Core_Color4f(&core, v[0], v[1], v[2], v[3]);
    CHECK_HEX(core.cur_color, 0x04030201UL);
    Core_Color4f(&core, 0.0f, 0.0f, 0.0f, 1.0f);
    CHECK_HEX(core.cur_color, 0xff000000UL);
    /* a glColor4ub leaves -1 in the first float: a glColor4f that happens
     * to match what is left must still convert (-1 clamps to 0) */
    Core_Color4f(&core, 1.0f, 0.5f, 0.0f, 1.0f);
    Core_Color4ub(&core, 1, 2, 3, 4);
    Core_Color4f(&core, -1.0f, 0.5f, 0.0f, 1.0f);
    CHECK_HEX(core.cur_color, 0xff008000UL);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* --- Matrices -------------------------------------------------------------------- */

static int Near(float a, float b)
{
    return a - b < 1e-5f && b - a < 1e-5f;
}

static void test_matrices(void)
{
    float m[16];
    float r[16];
    ULONG i;
    int ok;
    float d;

    Fresh(1);
    ok = 1;
    for (d = -720.0f; d <= 720.0f; d += 0.5f)
    {
        /* against the identities, no libm needed */
        if (!Near(Core_Sin(d) * Core_Sin(d) + Core_Cos(d) * Core_Cos(d), 1.0f))
            ok = 0;
    }
    CHECK(ok);
    CHECK(Near(Core_Sin(30.0f), 0.5f));
    CHECK(Near(Core_Sin(-210.0f), 0.5f));
    CHECK(Near(Core_Cos(60.0f), 0.5f));
    CHECK(Near(Core_Sin(90.0f), 1.0f));
    CHECK(Near(Core_Cos(180.0f), -1.0f));

    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Rotatef(&core, 90.0f, 0.0f, 0.0f, 1.0f);
    Core_GetFloatv(&core, GL_MODELVIEW_MATRIX, m);
    /* x -> y: column 0 = (0, 1, 0, 0) */
    CHECK(Near(m[0], 0.0f) && Near(m[1], 1.0f) && Near(m[4], -1.0f) && Near(m[5], 0.0f));
    Core_LoadIdentity(&core);
    Core_RotateAxisDeg(&core, 90.0f, (LONG) GLROT_001);
    Core_GetFloatv(&core, GL_MODELVIEW_MATRIX, r);
    ok = 1;
    for (i = 0; i < 16; i++)
        if (!Near(m[i], r[i]))
            ok = 0;
    CHECK(ok);
    Core_RotateAxisDeg(&core, 10.0f, (LONG) GLROT_011);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    /* translate then scale, and push/pop */
    Core_LoadIdentity(&core);
    Core_PushMatrix(&core);
    Core_Translatef(&core, 1.0f, 2.0f, 3.0f);
    Core_Scalef(&core, 2.0f, 2.0f, 2.0f);
    Core_GetFloatv(&core, GL_MODELVIEW_MATRIX, m);
    CHECK(Near(m[0], 2.0f) && Near(m[12], 1.0f) && Near(m[13], 2.0f) && Near(m[14], 3.0f));
    Core_PopMatrix(&core);
    Core_GetFloatv(&core, GL_MODELVIEW_MATRIX, m);
    CHECK(Near(m[12], 0.0f) && Near(m[0], 1.0f));
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* The fast matrix paths (a unit-axis rotation, a translation, a scale
 * touch only their columns) against the full multiply with the explicit
 * matrix: the same products in the same order, so equal. */
static void Explicit(float *t, ULONG op, float a, float b, float cc, float s, float co)
{
    ULONG i;

    for (i = 0; i < 16; i++)
        t[i] = (i % 5 == 0) ? 1.0f : 0.0f;
    switch (op)
    {
        case 0:                         /* rotation about x */
            t[5] = co; t[6] = s; t[9] = -s; t[10] = co;
            break;
        case 1:                         /* about y */
            t[0] = co; t[2] = -s; t[8] = s; t[10] = co;
            break;
        case 2:                         /* about z */
            t[0] = co; t[1] = s; t[4] = -s; t[5] = co;
            break;
        case 3:                         /* translation */
            t[12] = a; t[13] = b; t[14] = cc;
            break;
        default:                        /* scale */
            t[0] = a; t[5] = b; t[10] = cc;
            break;
    }
}

static void test_matrix_fast(void)
{
    float start[16];
    float fast[16];
    float full[16];
    float t[16];
    ULONG op;
    ULONG i;
    ULONG round;
    int same;
    int near;
    float ang;

    Fresh(1);
    Core_MatrixMode(&core, GL_MODELVIEW);
    same = 1;
    for (round = 0; round < 40; round++)
    {
        for (i = 0; i < 16; i++)
            start[i] = (float) ((LONG) ((round * 37 + i * 11) % 23) - 11) * 0.37f;
        ang = (float) round * 23.5f - 400.0f;
        for (op = 0; op < 5; op++)
        {
            Core_LoadMatrixf(&core, start);
            if (op < 3)
                Core_Rotatef(&core, ang, op == 0 ? 1.0f : 0.0f, op == 1 ? 1.0f : 0.0f,
                             op == 2 ? 1.0f : 0.0f);
            else if (op == 3)
                Core_Translatef(&core, ang * 0.01f, -1.5f, 2.25f);
            else
                Core_Scalef(&core, ang * 0.01f, -1.5f, 2.25f);
            Core_GetFloatv(&core, GL_MODELVIEW_MATRIX, fast);
            Explicit(t, op, ang * 0.01f, -1.5f, 2.25f, Core_Sin(ang), Core_Cos(ang));
            Core_LoadMatrixf(&core, start);
            Core_MultMatrixf(&core, t);
            Core_GetFloatv(&core, GL_MODELVIEW_MATRIX, full);
            for (i = 0; i < 16; i++)
                if (fast[i] != full[i])
                    same = 0;
            if (op < 3)
            {
                /* RotateAxis takes the same path */
                Core_LoadMatrixf(&core, start);
                Core_RotateAxis(&core, Core_Sin(ang), Core_Cos(ang),
                                (LONG) (op == 0 ? GLROT_100 : op == 1 ? GLROT_010 : GLROT_001));
                Core_GetFloatv(&core, GL_MODELVIEW_MATRIX, fast);
                for (i = 0; i < 16; i++)
                    if (fast[i] != full[i])
                        same = 0;
            }
        }
    }
    CHECK(same);
    /* a non-unit axis is normalised, a negative unit axis takes the general
     * path: both still the rotation */
    Core_LoadIdentity(&core);
    Core_Rotatef(&core, 30.0f, 0.0f, 0.0f, 2.0f);
    Core_GetFloatv(&core, GL_MODELVIEW_MATRIX, fast);
    Core_LoadIdentity(&core);
    Core_Rotatef(&core, -30.0f, 0.0f, 0.0f, -1.0f);
    Core_GetFloatv(&core, GL_MODELVIEW_MATRIX, full);
    near = Near(fast[0], 0.8660254f) && Near(fast[1], 0.5f) && Near(fast[4], -0.5f);
    for (i = 0; i < 16; i++)
        if (!Near(fast[i], full[i]))
            near = 0;
    CHECK(near);
    /* inside glBegin: an error, the matrix untouched */
    Core_LoadIdentity(&core);
    Core_Begin(&core, GL_TRIANGLES);
    Core_Rotatef(&core, 30.0f, 0.0f, 0.0f, 1.0f);
    Core_Translatef(&core, 1.0f, 0.0f, 0.0f);
    Core_End(&core);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    Core_GetFloatv(&core, GL_MODELVIEW_MATRIX, fast);
    CHECK(fast[0] == 1.0f && fast[1] == 0.0f && fast[12] == 0.0f);
}

/* --- Clear, arrays, a GLQuake-shaped frame through the ring ---------------------- */

static void test_arrays(void)
{
    float pos[4 * 3];
    float st0[4 * 2];
    UBYTE col[4 * 4];
    UWORD idx[6] = { 0, 1, 2, 0, 2, 3 };
    struct R2ChkState st;
    ULONG i;

    Fresh(1);
    for (i = 0; i < 4; i++)
    {
        pos[i * 3 + 0] = (float) i;
        pos[i * 3 + 1] = (float) (i & 1);
        pos[i * 3 + 2] = 0.0f;
        st0[i * 2 + 0] = 0.0f;
        st0[i * 2 + 1] = 1.0f;
        col[i * 4 + 0] = col[i * 4 + 1] = col[i * 4 + 2] = col[i * 4 + 3] = 0x80;
    }
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
    Core_ColorPointer(&core, 4, GL_UNSIGNED_BYTE, 0, col);
    Core_TexCoordPointer(&core, 2, GL_FLOAT, 0, st0);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
    Core_LockArrays(&core, 0, 4);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    Core_DrawArrays(&core, GL_TRIANGLE_FAN, 0, 4);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_INT(st.draws, 2);
    CHECK_INT(st.vertices, 10);
    Core_UnlockArrays(&core);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);

    /* Regression (2026-11-02, GLQuake in FS-UAE): alias models declare their
     * colours as MiniGL's MGL_UBYTE_ARGB; the core refused the type, kept
     * the old pointer and drew every model black. */
    Fresh(1);
    for (i = 0; i < 4; i++)
    {
        col[i * 4 + 0] = 0x80;          /* A */
        col[i * 4 + 1] = 0x11;          /* R */
        col[i * 4 + 2] = 0x22;          /* G */
        col[i * 4 + 3] = 0x33;          /* B */
    }
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
    Core_ColorPointer(&core, 4, MGL_UBYTE_ARGB, 0, col);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
    Core_DrawArrays(&core, GL_TRIANGLES, 0, 3);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_HEX(core.cur_color, 0x80332211UL);    /* a << 24 | b << 16 | g << 8 | r */
    Core_ColorPointer(&core, 4, MGL_UBYTE_BGRA, 0, col);
    Core_DrawArrays(&core, GL_TRIANGLES, 0, 3);
    CHECK_HEX(core.cur_color, 0x33801122UL);    /* B = 0x80, G = 0x11, R = 0x22, A = 0x33 */
    Core_ColorPointer(&core, 3, MGL_UBYTE_ARGB, 0, col);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    CHECK_INT(Checked(&st), R2CE_OK);
}

/* --- Locked arrays from the stream (array.c DrawLocked) --------------------------- */

#define LK_MAX 12000
static float lk_pos[LK_MAX * 3];
static ULONG lk_rand;

static ULONG LkRand(void)
{
    lk_rand = lk_rand * 1103515245UL + 12345UL;
    return (lk_rand >> 16) & 0x7fff;
}

/* Arrays whose vertex k has x = k (the id Collect reads back). */
static void LkArrays(ULONG swap)
{
    ULONG k;

    Fresh(swap);
    core.no_ucache = 1;             /* these tests are about the stream (test_ucache) */
    for (k = 0; k < LK_MAX; k++)
    {
        lk_pos[k * 3 + 0] = (float) k;
        lk_pos[k * 3 + 1] = (float) (k & 7);
        lk_pos[k * 3 + 2] = 0.0f;
    }
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, lk_pos);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
}

/* What was drawn equals what GL draws for mode over the indices, times
 * times. */
static int SameAsGlTimes(ULONG mode, const UWORD *idx, ULONG n, ULONG times)
{
    LONG ids[4096];
    ULONG i;
    ULONG k;
    struct R2ChkState st;

    if (Checked(&st) != R2CE_OK)
        return 0;
    if (st.index_unchecked != 0)
        return 0;
    Collect();
    nwant = 0;
    for (i = 0; i < n; i++)
        ids[i] = (LONG) idx[i];
    if (mode == GL_LINE_LOOP)
    {
        if (n >= 2)
        {
            Expand(want, &nwant, R_VF_PRIM_LINE_STRIP, ids, n);
            Add(want, &nwant, ids[n - 1], ids[0], 0, 1);
        }
    }
    else
    {
        k = Vtx_Whole(mode, n);
        for (i = 0; i < times; i++)
            Expand(want, &nwant, GlToHw(mode), ids, k);
    }
    if (ngot != nwant)
    {
        printf("  mode %lu n %lu: %d drawn, %d wanted\n", (unsigned long) mode,
               (unsigned long) n, ngot, nwant);
        return 0;
    }
    qsort(got, (size_t) ngot, sizeof(got[0]), Cmp);
    qsort(want, (size_t) nwant, sizeof(want[0]), Cmp);
    if (memcmp(got, want, (size_t) ngot * sizeof(got[0])) != 0)
    {
        printf("  mode %lu n %lu: different primitives\n", (unsigned long) mode, (unsigned long) n);
        return 0;
    }
    return 1;
}

static int SameAsGl(ULONG mode, const UWORD *idx, ULONG n)
{
    return SameAsGlTimes(mode, idx, n, 1);
}

static void test_locked(void)
{
    static const ULONG lens[] = { 1, 2, 3, 4, 5, 6, 7, 8, 12, 255, 256, 257, 600, 1001 };
    static UWORD idx[2048];
    UBYTE idx8[6];
    ULONG idx32[6];
    UBYTE col[4];
    UBYTE texel[2 * 2 * 4];
    ULONG swap;
    ULONG mode;
    ULONG i;
    ULONG l;
    ULONG bad;
    ULONG lock_draws;
    struct R2ChkState st;

    /* every mode but the line loop goes the locked way, in both byte
     * orders, and draws what GL draws over the same indices */
    bad = 0;
    lk_rand = 1;
    for (swap = 0; swap < 2; swap++)
        for (mode = GL_POINTS; mode <= GL_POLYGON; mode++)
            for (l = 0; l < sizeof(lens) / sizeof(lens[0]); l++)
            {
                LkArrays(swap);
                for (i = 0; i < lens[l]; i++)
                    idx[i] = (UWORD) (5 + LkRand() % 40);
                Core_LockArrays(&core, 5, 40);
                Core_DrawElements(&core, mode, (LONG) lens[l], GL_UNSIGNED_SHORT, idx);
                Core_UnlockArrays(&core);
                lock_draws = (mode != GL_LINE_LOOP && Vtx_Whole(mode, lens[l]) != 0) ? 1 : 0;
                if (!SameAsGl(mode, idx, lens[l]) || core.stat_lock_draws != lock_draws
                    || Core_GetError(&core) != GL_NO_ERROR)
                {
                    printf("  locked: swap %lu mode %lu n %lu (locked draws %lu)\n",
                           (unsigned long) swap, (unsigned long) mode, (unsigned long) lens[l],
                           (unsigned long) core.stat_lock_draws);
                    bad++;
                }
            }
    CHECK_INT(bad, 0);

    /* the range is written once per lock: two draws, one upload */
    LkArrays(1);
    for (i = 0; i < 6; i++)
        idx[i] = (UWORD) (i < 3 ? i : 5 - i + 3);
    Core_LockArrays(&core, 0, 8);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_uploads, 1);
    CHECK_INT(core.stat_lock_draws, 2);
    CHECK_INT(core.stat_stream_bytes, 8 * 4 * 4 + 2 * 3 * 4);  /* 8 vertices, 2 x 6 indices */
    /* a current colour without a colour array is in the packed vertices:
     * a new one writes them again, the same one does not */
    Core_Color4ub(&core, 1, 2, 3, 4);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_uploads, 2);
    Core_Color4ub(&core, 1, 2, 3, 4);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_uploads, 2);
    /* with a colour array the current colour does not matter */
    col[0] = col[1] = col[2] = col[3] = 0x40;
    Core_ColorPointer(&core, 4, GL_UNSIGNED_BYTE, 0, col);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
    Core_UnlockArrays(&core);
    Core_LockArrays(&core, 0, 1);
    idx[0] = 0; idx[1] = 0; idx[2] = 0;
    Core_DrawElements(&core, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_uploads, 3);           /* a new lock */
    Core_Color4ub(&core, 9, 9, 9, 9);
    Core_DrawElements(&core, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_uploads, 3);
    /* a texture set more: a longer vertex, written again */
    memset(texel, 0xff, sizeof(texel));
    Core_BindTexture(&core, GL_TEXTURE_2D, 3);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    Core_DrawElements(&core, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_uploads, 3);           /* (not enabled yet) */
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_DrawElements(&core, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_uploads, 4);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    /* an array pointer set while locked */
    Core_ColorPointer(&core, 4, GL_UNSIGNED_BYTE, 0, col);
    Core_DrawElements(&core, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_uploads, 5);
    Core_UnlockArrays(&core);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* the other index types go the locked way too */
    LkArrays(1);
    for (i = 0; i < 6; i++)
    {
        idx[i] = (UWORD) (10 + (i * 7) % 6);
        idx8[i] = (UBYTE) idx[i];
        idx32[i] = idx[i];
    }
    Core_LockArrays(&core, 10, 6);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, idx8);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_INT, idx32);
    Core_UnlockArrays(&core);
    CHECK_INT(core.stat_lock_draws, 2);
    CHECK_INT(core.stat_lock_uploads, 1);

    /* fallbacks to the immediate way, drawing the same: an index outside
     * the lock, no lock, no stream */
    LkArrays(1);
    for (i = 0; i < 6; i++)
        idx[i] = (UWORD) (i == 4 ? 30 : i);
    Core_LockArrays(&core, 0, 8);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    CHECK_INT(core.stat_lock_draws, 0);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 6));
    LkArrays(1);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_draws, 0);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 6));
    /* an index below a lock that starts at 4 (checked while packed: the
     * last pair, and an odd count's last index) */
    for (swap = 0; swap < 2; swap++)
    {
        LkArrays(swap);
        for (i = 0; i < 6; i++)
            idx[i] = (UWORD) (4 + i);
        idx[5] = 2;
        Core_LockArrays(&core, 4, 8);
        Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
        CHECK_INT(core.stat_lock_draws, 0);
        CHECK(SameAsGl(GL_TRIANGLES, idx, 6));
        cs.ptr = stream;
        Fresh(swap);
        LkArrays(swap);
        idx[0] = 4; idx[1] = 5; idx[2] = 6; idx[3] = 12; idx[4] = 7;
        Core_LockArrays(&core, 4, 8);
        Core_DrawElements(&core, GL_POINTS, 5, GL_UNSIGNED_SHORT, idx);
        Core_UnlockArrays(&core);
        CHECK_INT(core.stat_lock_draws, 0);
        idx[3] = 7; idx[4] = 3;
        Core_LockArrays(&core, 4, 8);
        Core_DrawElements(&core, GL_POINTS, 5, GL_UNSIGNED_SHORT, idx);
        Core_UnlockArrays(&core);
        CHECK_INT(core.stat_lock_draws, 0);
        idx[4] = 11;
        Core_LockArrays(&core, 4, 8);
        Core_DrawElements(&core, GL_POINTS, 5, GL_UNSIGNED_SHORT, idx);
        Core_UnlockArrays(&core);
        CHECK_INT(core.stat_lock_draws, 1);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    }
    LkArrays(1);
    core.stream_size = 0;
    Core_LockArrays(&core, 0, 40);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    CHECK_INT(core.stat_lock_draws, 0);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 6));
    /* a lock larger than the stream */
    LkArrays(1);
    Core_LockArrays(&core, 0, (LONG) (CORE_STREAM_BYTES / 16 + 1));
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    CHECK_INT(core.stat_lock_draws, 0);
    CHECK_INT(core.stat_stream_wraps, 0);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 6));

    /* the stream runs full: one wait for the GPU, from 0 again. Four locks
     * of 10000 vertices (160000 bytes each) need 640000 of 524288. */
    LkArrays(1);
    for (i = 0; i < 6; i++)
        idx[i] = (UWORD) (9990 + i);
    for (l = 0; l < 4; l++)
    {
        Core_LockArrays(&core, 0, 10000);
        Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
        Core_UnlockArrays(&core);
    }
    CHECK_INT(core.stat_lock_draws, 4);
    CHECK_INT(core.stat_lock_uploads, 4);
    CHECK_INT(core.stat_stream_wraps, 1);
    CHECK_INT(idle_waits, 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK(SameAsGlTimes(GL_TRIANGLES, idx, 6, 4));  /* (the rewritten stream holds the same) */
    /* the wrap forgot the lock: the next draw of the same lock writes it */
    Core_LockArrays(&core, 0, 10000);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    CHECK_INT(core.stat_lock_uploads, 5);
    /* and so does the end of a frame (the GPU idle) */
    Core_LockArrays(&core, 0, 10000);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_uploads, 6);
    Core_GpuIdle(&core);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_uploads, 7);
    CHECK_INT(core.stream_pos, 160000 + 32);    /* from 0 again: one range, one index block */
    Core_UnlockArrays(&core);
    CHECK_INT(core.stat_lock_draws, 8);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

#define RING_DW 16384
static ULONG ring_mem[RING_DW];
static ULONG ring_shadow[RING_DW];

/* PackFast against the general way (Fetch + Pack): the same packed
 * vertices, dword for dword, for every array layout it takes. */
static ULONG pf_out[2][64 * 8];
static ULONG pf_n;

static void PfDraw(ULONG fast, ULONG which)
{
    static const UWORD idx[6] = { 0, 1, 2, 3, 4, 5 };
    ULONG vd;

    core.no_fast = fast ? 0 : 1;
    Core_LockArrays(&core, 0, 40);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    vd = 4 + ((Core_UnitsOn(&core) & 1) ? 2 : 0) + ((Core_UnitsOn(&core) & 2) ? 2 : 0);
    pf_n = 40 * vd;
    memcpy(pf_out[which], &vram[(core.lk_gpu - TEX_GPU) / 4], pf_n * 4);
}

static void test_packfast(void)
{
    static float pos3[40 * 4];
    static float st[40 * 3];
    static UBYTE col[40 * 5];
    static const ULONG ctypes[5] = { 0, MGL_UBYTE_ARGB, MGL_UBYTE_BGRA, GL_UNSIGNED_BYTE, GL_UNSIGNED_BYTE };
    static const ULONG csizes[5] = { 0, 4, 4, 4, 3 };
    UBYTE texel[2 * 2 * 4];
    ULONG swap;
    ULONG ci;
    ULONG psize;
    ULONG tmode;
    ULONG bad;
    ULONG cases;
    ULONG i;

    for (i = 0; i < 40 * 4; i++)
        pos3[i] = (float) i * 0.25f - 7.0f;
    for (i = 0; i < 40 * 3; i++)
        st[i] = (float) i / 64.0f;
    for (i = 0; i < 40 * 5; i++)
        col[i] = (UBYTE) (i * 37 + 11);
    for (i = 0; i < sizeof(texel); i++)
        texel[i] = (UBYTE) (i * 29);
    bad = 0;
    cases = 0;
    for (swap = 0; swap < 2; swap++)
        for (ci = 0; ci < 5; ci++)
            for (psize = 2; psize <= 3; psize++)
                for (tmode = 0; tmode < 4; tmode++)
                {
                    /* tmode: 0 no texture; 1 unit 0 from an array; 2 unit 0
                     * current st; 3 both units, unit 0 an array of 3 with a
                     * padded stride, unit 1 current */
                    Fresh(swap);
                    Core_VertexPointer(&core, (LONG) psize, GL_FLOAT,
                                       psize == 2 ? 16 : 0, pos3);
                    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
                    if (ctypes[ci] != 0)
                    {
                        Core_ColorPointer(&core, (LONG) csizes[ci], ctypes[ci],
                                          csizes[ci] == 3 ? 5 : 0, col);
                        Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
                    }
                    else
                        Core_Color4ub(&core, 10, 20, 30, 40);
                    if (tmode != 0)
                    {
                        Core_BindTexture(&core, GL_TEXTURE_2D, 1);
                        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 2, 2, 0, GL_RGBA,
                                        GL_UNSIGNED_BYTE, texel);
                        Core_Enable(&core, GL_TEXTURE_2D, 1);
                        Core_TexCoord2f(&core, 0.375f, 0.625f);
                    }
                    if (tmode == 1)
                    {
                        Core_TexCoordPointer(&core, 2, GL_FLOAT, 0, st);
                        Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
                    }
                    if (tmode == 3)
                    {
                        Core_TexCoordPointer(&core, 3, GL_FLOAT, 12, st);
                        Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
                        Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
                        Core_BindTexture(&core, GL_TEXTURE_2D, 1);
                        Core_Enable(&core, GL_TEXTURE_2D, 1);
                        Core_MultiTexCoord2f(&core, GL_TEXTURE1_ARB, 0.125f, 0.875f);
                        Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
                    }
                    PfDraw(1, 0);
                    PfDraw(0, 1);
                    cases++;
                    if (memcmp(pf_out[0], pf_out[1], pf_n * 4) != 0
                        || Core_GetError(&core) != GL_NO_ERROR)
                    {
                        printf("  packfast: swap %lu colour %lu pos %lu tex %lu differs\n",
                               (unsigned long) swap, (unsigned long) ci, (unsigned long) psize,
                               (unsigned long) tmode);
                        bad++;
                    }
                }
    CHECK_INT(cases, 80);
    CHECK_INT(bad, 0);

    /* GLQuake's qglarray_t: x y z s t w floats and A R G B bytes in one
     * 28-byte record (the straight-through path's case, interleaved) */
    for (swap = 0; swap < 2; swap++)
    {
        static UBYTE il[40 * 28];
        float f;

        for (i = 0; i < 40 * 7; i++)
        {
            f = (float) i * 0.37f - 11.0f;
            if (i % 7 == 6)
            {
                il[i * 4] = (UBYTE) (i * 13 + 1);
                il[i * 4 + 1] = (UBYTE) (i * 7 + 2);
                il[i * 4 + 2] = (UBYTE) (i * 5 + 3);
                il[i * 4 + 3] = (UBYTE) (i * 3 + 4);
            }
            else
                memcpy(&il[i * 4], &f, 4);
        }
        Fresh(swap);
        Core_VertexPointer(&core, 3, GL_FLOAT, 28, il);
        Core_TexCoordPointer(&core, 3, GL_FLOAT, 28, il + 12);
        Core_ColorPointer(&core, 4, MGL_UBYTE_ARGB, 28, il + 24);
        Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
        Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
        Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
        Core_BindTexture(&core, GL_TEXTURE_2D, 1);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
        Core_Enable(&core, GL_TEXTURE_2D, 1);
        PfDraw(1, 0);
        PfDraw(0, 1);
        CHECK_INT(pf_n, 40 * 6);
        CHECK(memcmp(pf_out[0], pf_out[1], pf_n * 4) == 0);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    }

    /* GLQuake's world batches: x y z s0 t0 s1 t1 floats in 28-byte records,
     * no colour array (the current colour), both units from the arrays */
    for (swap = 0; swap < 2; swap++)
    {
        static float wb[40 * 7];

        for (i = 0; i < 40 * 7; i++)
            wb[i] = (float) i * 0.29f - 5.0f;
        Fresh(swap);
        Core_Color4ub(&core, 200, 150, 100, 50);
        Core_VertexPointer(&core, 3, GL_FLOAT, 28, wb);
        Core_TexCoordPointer(&core, 2, GL_FLOAT, 28, wb + 3);
        Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
        Core_ClientActiveTexture(&core, GL_TEXTURE1_ARB);
        Core_TexCoordPointer(&core, 2, GL_FLOAT, 28, wb + 5);
        Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
        Core_ClientActiveTexture(&core, GL_TEXTURE0_ARB);
        Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
        Core_BindTexture(&core, GL_TEXTURE_2D, 1);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
        Core_Enable(&core, GL_TEXTURE_2D, 1);
        Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
        Core_BindTexture(&core, GL_TEXTURE_2D, 1);
        Core_Enable(&core, GL_TEXTURE_2D, 1);
        Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
        PfDraw(1, 0);
        PfDraw(0, 1);
        CHECK_INT(pf_n, 40 * 8);
        CHECK(memcmp(pf_out[0], pf_out[1], pf_n * 4) == 0);
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    }
    core.no_fast = 0;
}

/* The upload cache: a draw repeated in a later frame writes nothing and
 * still draws its own vertices; new data is written; many distinct draws
 * in one frame, more than the cache holds, never overwrite one another
 * (an entry drawn in the current epoch is not evicted). GLQuake's model
 * layout (x y z, A R G B bytes, one coordinate set): a layout the cache
 * keys. */
static UWORD uc_idx[40][96];
static UWORD uc_all[40 * 96 * 2];
static UBYTE uc_col[LK_MAX * 4];
static float uc_st[LK_MAX * 2];

static void UcSetup(void)
{
    static UBYTE texel[2 * 2 * 4];
    ULONG k;

    LkArrays(1);
    core.no_ucache = 0;
    for (k = 0; k < LK_MAX; k++)
    {
        uc_col[k * 4] = 255;
        uc_col[k * 4 + 1] = (UBYTE) k;
        uc_col[k * 4 + 2] = (UBYTE) (k >> 8);
        uc_col[k * 4 + 3] = 7;
        uc_st[k * 2] = (float) k * 0.5f;
        uc_st[k * 2 + 1] = (float) (k & 15);
    }
    Core_ColorPointer(&core, 4, MGL_UBYTE_ARGB, 0, uc_col);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
    Core_TexCoordPointer(&core, 2, GL_FLOAT, 0, uc_st);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
}

static void UcDraw(ULONG d, ULONG first, ULONG count)
{
    Core_LockArrays(&core, (LONG) first, (LONG) count);
    Core_DrawElements(&core, GL_TRIANGLES, 96, GL_UNSIGNED_SHORT, uc_idx[d]);
    Core_UnlockArrays(&core);
}

/* Mat_Mul's affine ways (a modelview on the right; both affine) give the
 * general product's floats exactly. */
static void GeneralMul(float *out, const float *a, const float *b)
{
    float t[16];
    ULONG r;
    ULONG k;

    for (k = 0; k < 4; k++)
        for (r = 0; r < 4; r++)
            t[k * 4 + r] = a[0 * 4 + r] * b[k * 4 + 0] + a[1 * 4 + r] * b[k * 4 + 1]
                         + a[2 * 4 + r] * b[k * 4 + 2] + a[3 * 4 + r] * b[k * 4 + 3];
    for (k = 0; k < 16; k++)
        out[k] = t[k];
}

static void test_mat_mul_affine(void)
{
    float a[16];
    float b[16];
    float want[16];
    float got[16];
    ULONG round;
    ULONG kind;
    ULONG i;
    ULONG bad;

    bad = 0;
    lk_rand = 7;
    for (round = 0; round < 200; round++)
        for (kind = 0; kind < 4; kind++)
        {
            for (i = 0; i < 16; i++)
            {
                a[i] = (float) ((LONG) LkRand() - 16384) / 997.0f;
                b[i] = (float) ((LONG) LkRand() - 16384) / 1013.0f;
            }
            if (kind & 1)       /* b affine */
            {
                b[3] = 0.0f; b[7] = 0.0f; b[11] = 0.0f; b[15] = 1.0f;
            }
            if (kind & 2)       /* a affine */
            {
                a[3] = 0.0f; a[7] = 0.0f; a[11] = 0.0f; a[15] = 1.0f;
            }
            GeneralMul(want, a, b);
            Mat_Mul(got, a, b);
            for (i = 0; i < 16; i++)
                if (got[i] != want[i])
                    bad++;
            /* in place, as glMultMatrix does it */
            Mat_Mul(a, a, b);
            for (i = 0; i < 16; i++)
                if (a[i] != want[i])
                    bad++;
        }
    CHECK_INT(bad, 0);
}

/* The hooks' fast glVertex (vtxfast.h) puts exactly Core_VertexBits'
 * dwords into the stream: fans and polygons (the first vertex kept for a
 * split), strips long enough to split, every unit combination, and the
 * unswapped stream (where it is never taken). */
static ULONG vf_out[2][8192];

static ULONG VfDraw(ULONG fast, ULONG mode, ULONG nv, ULONG base, ULONG *out)
{
    ULONG i;
    ULONG start;
    ULONG n;
    ULONG x;
    ULONG y;
    ULONG z;
    float fx;
    float fy;
    float fz;

    start = (ULONG) (cs.ptr - stream);
    Core_Begin(&core, mode);
    for (i = 0; i < nv; i++)
    {
        Core_Color4ub(&core, i & 255, (i * 3) & 255, 9, 200);
        Core_TexCoord2f(&core, (float) i * 0.25f, 1.0f - (float) i);
        Core_MultiTexCoord2f(&core, GL_TEXTURE1_ARB, (float) i * 0.5f, 3.0f);
        fx = (float) (i + base);
        fy = (float) (i & 7) * 0.5f;
        fz = (float) (i % 5) * 0.125f;
        x = R2_FBITS(fx);
        y = R2_FBITS(fy);
        z = R2_FBITS(fz);
        if (fast)
            CORE_VERTEX_FAST(&core, x, y, z);
        else
            Core_VertexBits(&core, x, y, z);
    }
    Core_End(&core);
    n = (ULONG) (cs.ptr - stream) - start;
    for (i = 0; i < n && i < 8192; i++)
        out[i] = stream[start + i];
    return n;
}

/* 2026-11-09, GLQuake's underwater surfaces (gl_rsurf.c, the warped branch):
 * a fan of glMultiTexCoord2fv x 2 + glVertex3fv. Every record of the
 * stream must hold its own vertex: x, y, z, colour, s0, t0, s1, t1. */
static void test_vertex_fan2(void)
{
    static UBYTE pix[16 * 16 * 3];
    ULONG swap, fast, i, k, at, bad, want, got, x, y, z;
    float f, g;

    bad = 0;
    for (swap = 0; swap < 2; swap++)
        for (fast = 0; fast < 2; fast++)
        {
            Fresh(swap);
            Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
            Core_BindTexture(&core, GL_TEXTURE_2D, 2);
            Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB, GL_UNSIGNED_BYTE, pix);
            Core_Enable(&core, GL_TEXTURE_2D, 1);
            Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
            Core_BindTexture(&core, GL_TEXTURE_2D, 1);
            Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB, GL_UNSIGNED_BYTE, pix);
            Core_Enable(&core, GL_TEXTURE_2D, 1);
            at = (ULONG) (cs.ptr - stream);
            Core_Begin(&core, GL_TRIANGLE_FAN);
            for (i = 0; i < 7; i++)
            {
                f = 10.0f + (float) i;
                g = f + 0.5f;
                CORE_TEXCOORD_BITS(&core, 0, R2_FBITS(f), R2_FBITS(g));
                f = 30.0f + (float) i;
                g = f + 0.5f;
                CORE_TEXCOORD_BITS(&core, 1, R2_FBITS(f), R2_FBITS(g));
                f = 100.0f + (float) i;
                x = R2_FBITS(f);
                f = 200.0f + (float) i;
                y = R2_FBITS(f);
                f = 300.0f + (float) i;
                z = R2_FBITS(f);
                if (fast)
                    CORE_VERTEX_FAST(&core, x, y, z);
                else
                    Core_VertexBits(&core, x, y, z);
            }
            Core_End(&core);
            /* the first record: where x = 100.0 is */
            f = 100.0f;
            want = R2_FBITS(f);
            if (swap)
                R2_SWAPI(want);
            for (k = at; k < (ULONG) (cs.ptr - stream) && stream[k] != want; k++)
                ;
            for (i = 0; i < 7; i++)
            {
                static const float base[8] = { 100.0f, 200.0f, 300.0f, 0.0f, 10.0f, 10.5f, 30.0f, 30.5f };
                ULONG j;

                for (j = 0; j < 8; j++)
                {
                    if (j == 3)
                        continue;   /* the colour */
                    f = base[j] + (float) i;
                    want = R2_FBITS(f);
                    got = stream[k + i * 8 + j];
                    if (swap)
                        R2_SWAPI(got);
                    if (got != want)
                    {
                        if (bad < 6)
                            printf("  fan2: swap %lu fast %lu vertex %lu dword %lu: %08lx, want %08lx\n",
                                   (unsigned long) swap, (unsigned long) fast, (unsigned long) i,
                                   (unsigned long) j, (unsigned long) got, (unsigned long) want);
                        bad++;
                    }
                }
            }
        }
    CHECK_INT(bad, 0);
}

static void test_vertex_fast(void)
{
    static UBYTE pix[16 * 16 * 3];
    static const ULONG modes[] = { GL_TRIANGLE_FAN, GL_POLYGON, GL_TRIANGLE_STRIP, GL_TRIANGLES,
                                   GL_QUADS, GL_LINE_LOOP };
    static const ULONG counts[] = { 1, 3, 5, 255, 256, 257, 700 };
    ULONG swap;
    ULONG units;
    ULONG m;
    ULONG k;
    ULONG na;
    ULONG nb;
    ULONG bad;
    ULONG fasts;

    bad = 0;
    fasts = 0;
    for (swap = 0; swap < 2; swap++)
        for (units = 0; units < 4; units++)
            for (m = 0; m < sizeof(modes) / sizeof(modes[0]); m++)
                for (k = 0; k < sizeof(counts) / sizeof(counts[0]); k++)
                {
                    Fresh(swap);
                    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
                    Core_BindTexture(&core, GL_TEXTURE_2D, 2);
                    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB,
                                    GL_UNSIGNED_BYTE, pix);
                    Core_Enable(&core, GL_TEXTURE_2D, (units & 2) ? 1 : 0);
                    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
                    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
                    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB,
                                    GL_UNSIGNED_BYTE, pix);
                    Core_Enable(&core, GL_TEXTURE_2D, (units & 1) ? 1 : 0);
                    /* each draw after another primitive (other vertices),
                     * so a first vertex not kept would show in a split or
                     * the line loop's closing vertex */
                    (void) VfDraw(0, modes[m], 3, 1000, vf_out[0]);   /* the state goes out */
                    na = VfDraw(0, modes[m], counts[k], 0, vf_out[0]);
                    (void) VfDraw(0, modes[m], 3, 2000, vf_out[1]);
                    nb = VfDraw(1, modes[m], counts[k], 0, vf_out[1]);
                    if (core.cs->swap)
                        fasts++;
                    if (na != nb || na > 8192 || memcmp(vf_out[0], vf_out[1], na * 4) != 0
                        || Core_GetError(&core) != GL_NO_ERROR)
                    {
                        printf("  vertex fast: swap %lu units %lu mode %lu n %lu: %lu vs %lu dwords\n",
                               (unsigned long) swap, (unsigned long) units, (unsigned long) modes[m],
                               (unsigned long) counts[k], (unsigned long) na, (unsigned long) nb);
                        bad++;
                    }
                }
    CHECK_INT(bad, 0);
    CHECK(fasts > 0);
    /* outside glBegin: nothing, as Core_VertexBits */
    Fresh(1);
    na = (ULONG) (cs.ptr - stream);
    {
        ULONG x = 1, y = 2, z = 3;
        CORE_VERTEX_FAST(&core, x, y, z);
    }
    CHECK_INT((ULONG) (cs.ptr - stream), na);
    CHECK_INT(core.vfast, 0);
}

/* 2026-11-12, lib/rgltable.c: with lighting on, the lit glVertex/glNormal
 * (vtxlit.h) put exactly Core_Normal3f + Core_VertexBits' dwords into the
 * stream -- every unit combination, fans and polygons (the first vertex),
 * strips and triangles long enough to split, the unswapped stream (never
 * taken), and polygon mode GL_LINE (the private stream, polymode.c).
 * GLTron's explosion fragments: GL_TRIANGLES, glNormal3fv + glVertex3f. */
#define VL_MAX 32768
static ULONG vl_out[2][VL_MAX];

static ULONG VlDraw(ULONG fast, ULONG pm, ULONG mode, ULONG nv, ULONG base, ULONG *out)
{
    ULONG i;
    ULONG start;
    ULONG n;
    ULONG x, y, z;
    ULONG a, b, d;
    float fx, fy, fz;

    start = (ULONG) (cs.ptr - stream);
    if (pm)
        Core_BeginX(&core, mode);
    else
        Core_Begin(&core, mode);
    for (i = 0; i < nv; i++)
    {
        Core_Color4ub(&core, i & 255, (i * 3) & 255, 9, 200);
        Core_TexCoord2f(&core, (float) i * 0.25f, 1.0f - (float) i);
        Core_MultiTexCoord2f(&core, GL_TEXTURE1_ARB, (float) i * 0.5f, 3.0f);
        fx = (float) (i % 3) * 0.6f;
        fy = 0.8f - (float) (i % 7) * 0.1f;
        fz = (float) (i + base) * -0.001f;
        a = R2_FBITS(fx);
        b = R2_FBITS(fy);
        d = R2_FBITS(fz);
        if (fast)
            CORE_NORMAL_BITS(&core, a, b, d);
        else
            Core_Normal3f(&core, fx, fy, fz);
        fx = (float) ((i * 37) % 200) * 0.01f - 1.0f;
        fy = (float) ((i * 53) % 190) * 0.01f - 0.9f;
        fz = -2.0f - (float) (i % 5) * 0.125f;
        x = R2_FBITS(fx);
        y = R2_FBITS(fy);
        z = R2_FBITS(fz);
        if (fast)
            CORE_VERTEX_LIT(&core, x, y, z);
        else
            Core_VertexBits(&core, x, y, z);
    }
    if (pm)
        Core_EndX(&core);
    else
        Core_End(&core);
    n = (ULONG) (cs.ptr - stream) - start;
    for (i = 0; i < n && i < VL_MAX; i++)
        out[i] = stream[start + i];
    return n;
}

static void test_vertex_lit(void)
{
    static UBYTE pix[16 * 16 * 3];
    static const ULONG modes[] = { GL_TRIANGLES, GL_TRIANGLE_FAN, GL_POLYGON, GL_TRIANGLE_STRIP,
                                   GL_QUADS, GL_LINE_LOOP };
    static const ULONG counts[] = { 1, 3, 5, 255, 256, 257, 700 };
    ULONG swap, units, pm, m, k, na, nb, bad, fasts, lit;

    bad = 0;
    fasts = 0;
    lit = 0;
    for (swap = 0; swap < 2; swap++)
        for (units = 0; units < 4; units++)
            for (pm = 0; pm < 2; pm++)
                for (m = 0; m < sizeof(modes) / sizeof(modes[0]); m++)
                    for (k = 0; k < sizeof(counts) / sizeof(counts[0]); k++)
                    {
                        if (pm && counts[k] > 300)
                            continue;       /* the private buffer: long ones in test_polygon_mode */
                        Fresh(swap);
                        Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
                        Core_BindTexture(&core, GL_TEXTURE_2D, 2);
                        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB,
                                        GL_UNSIGNED_BYTE, pix);
                        Core_Enable(&core, GL_TEXTURE_2D, (units & 2) ? 1 : 0);
                        Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
                        Core_BindTexture(&core, GL_TEXTURE_2D, 1);
                        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB, 16, 16, 0, GL_RGB,
                                        GL_UNSIGNED_BYTE, pix);
                        Core_Enable(&core, GL_TEXTURE_2D, (units & 1) ? 1 : 0);
                        Core_Enable(&core, GL_LIGHTING, 1);
                        Core_Enable(&core, GL_LIGHT0, 1);
                        if (pm)
                            Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
                        if (core.vnorm)
                            lit++;
                        (void) VlDraw(0, pm, modes[m], 3, 1000, vl_out[0]);     /* the state goes out */
                        na = VlDraw(0, pm, modes[m], counts[k], 0, vl_out[0]);
                        (void) VlDraw(0, pm, modes[m], 3, 2000, vl_out[1]);
                        nb = VlDraw(1, pm, modes[m], counts[k], 0, vl_out[1]);
                        if (core.cs->swap)
                            fasts++;
                        if (na != nb || na > VL_MAX || memcmp(vl_out[0], vl_out[1], na * 4) != 0
                            || Core_GetError(&core) != GL_NO_ERROR)
                        {
                            if (bad < 8)
                                printf("  vertex lit: swap %lu units %lu pm %lu mode %lu n %lu: %lu vs %lu dwords\n",
                                       (unsigned long) swap, (unsigned long) units, (unsigned long) pm,
                                       (unsigned long) modes[m], (unsigned long) counts[k],
                                       (unsigned long) na, (unsigned long) nb);
                            bad++;
                        }
                    }
    CHECK_INT(bad, 0);
    CHECK(fasts > 0);
    CHECK(lit > 0);
    /* outside glBegin: nothing, as Core_VertexBits; unlit: the unlit
     * record (Core_VertexBits' own), never a lit one */
    Fresh(1);
    Core_Enable(&core, GL_LIGHTING, 1);
    na = (ULONG) (cs.ptr - stream);
    {
        ULONG x = 1, y = 2, z = 3;
        CORE_VERTEX_LIT(&core, x, y, z);
    }
    CHECK_INT((ULONG) (cs.ptr - stream), na);
    Fresh(1);
    (void) VlDraw(0, 0, GL_TRIANGLES, 3, 1000, vl_out[0]);
    na = VlDraw(0, 0, GL_TRIANGLES, 30, 0, vl_out[0]);
    nb = VlDraw(1, 0, GL_TRIANGLES, 30, 0, vl_out[1]);
    CHECK(na == nb && memcmp(vl_out[0], vl_out[1], na * 4) == 0);
}

/* 2026-11-12: Core_SetStateHook's function hears every change of vnorm
 * (lighting, sphere maps) and pm_mask (glPolygonMode) -- the library's
 * task table follows them (lib/rgltable.c) -- and nothing else */
static ULONG sh_calls;
static ULONG sh_vnorm;
static ULONG sh_pm;

static void ShCount(struct Core *c)
{
    sh_calls++;
    sh_vnorm = c->vnorm;
    sh_pm = c->pm_mask;
}

static void test_state_hook(void)
{
    Fresh(1);
    sh_calls = 0;
    Core_SetStateHook(ShCount);
    Core_Enable(&core, GL_LIGHTING, 1);
    CHECK_INT(sh_calls, 1);
    CHECK_INT(sh_vnorm, 1);
    Core_Enable(&core, GL_LIGHTING, 1);             /* no change */
    Core_Enable(&core, GL_LIGHT0, 1);
    CHECK_INT(sh_calls, 1);
    Core_PolygonModeX(&core, GL_FRONT, GL_LINE);
    CHECK_INT(sh_calls, 2);
    CHECK(sh_pm != 0);
    Core_PolygonModeX(&core, GL_BACK, GL_POINT);    /* still not filled: no change */
    CHECK_INT(sh_calls, 2);
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_FILL);
    CHECK_INT(sh_calls, 3);
    CHECK_INT(sh_pm, 0);
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, 0x1234);    /* an error: no change */
    CHECK_INT(sh_calls, 3);
    Core_Enable(&core, GL_LIGHTING, 0);
    CHECK_INT(sh_calls, 4);
    CHECK_INT(sh_vnorm, 0);
    Core_TexGeni(&core, GL_S, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP);
    Core_TexGeni(&core, GL_T, GL_TEXTURE_GEN_MODE, GL_SPHERE_MAP);
    Core_TexGenEnable(&core, GL_TEXTURE_GEN_S, 1);  /* a sphere map: normals */
    CHECK_INT(sh_vnorm, core.vnorm);
    CHECK(sh_calls >= 4);
    Core_SetStateHook(NULL);
    (void) Core_GetError(&core);
}

/* GLQuake's two interleaved layouts, hashed as one block (array.c
 * OneBlock): its models (x y z, s t w, A R G B in 28 bytes) and its world
 * batches (x y z, s t, s t: 7 floats). A repeat is a hit; a change the
 * packer reads -- any attribute, the last vertex too -- is a miss; the
 * same bytes in another layout are another entry. The 16-bit indices of a
 * lock at 0 go the index packer's longword way: an index outside the lock
 * in either half of a pair refuses the draw. */
struct UcModelVtx
{
    float x, y, z;
    float s, t, w;
    UBYTE c[4];
};

static struct UcModelVtx uc_mv[600];
static float uc_wv[600 * 7];

static void UbDraw(ULONG count, const UWORD *idx, ULONG n)
{
    collect_from = (ULONG) (cs.ptr - stream);   /* SameAsGl: this draw only */
    Core_LockArrays(&core, 0, (LONG) count);
    Core_DrawElements(&core, GL_TRIANGLES, (LONG) n, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
}

/* A flush that drops the frame (the card's Need -> Card_Flush -> Drop): the
 * built commands go, the core is rebased. Wherever that lands inside a draw,
 * the buffer after it must stand on its own (audit 2026-11-03). */
static ULONG drop_next;
static ULONG drops;

static LONG DropNeed(struct R2Cs *c, ULONG ndw)
{
    (void) ndw;
    c->ptr = stream;
    c->end = stream + sizeof(stream) / 4;
    c->immd = NULL;
    if (drop_next)
    {
        drop_next = 0;
        drops++;
        Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
    }
    return R2_OK;
}

static void test_drop_mid_draw(void)
{
    static UWORD idx[96];
    struct R2ChkState st;
    ULONG n;
    ULONG k;

    /* 1: the buffer runs out at glBegin's packet */
    Fresh(1);
    cs.need = DropNeed;
    Draw1();
    cs.ptr = stream;
    cs.end = stream + 4;
    drops = 0;
    drop_next = 1;
    Draw1();
    CHECK_INT(drops, 1);
    CHECK_HEX(core.dirty & ~D_VTXFMT, 0);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* 2: inside Core_Validate, near the end of the state */
    Fresh(1);
    cs.need = DropNeed;
    core.dirty = D_ALL;
    Core_Validate(&core);
    n = (ULONG) (cs.ptr - stream);
    cs.ptr = stream;
    cs.end = stream + n - 20;
    core.dirty = D_ALL;
    drops = 0;
    drop_next = 1;
    Core_Validate(&core);
    CHECK_INT(drops, 1);
    CHECK_HEX(core.dirty & ~D_VTXFMT, 0);       /* the rebase's request kept */
    Draw1();
    CHECK_INT(Checked(&st), R2CE_OK);

    /* 3: at a split's new packet, in the middle of a strip */
    Fresh(1);
    cs.need = DropNeed;
    Core_Begin(&core, GL_TRIANGLE_STRIP);
    for (k = 0; k < 200; k++)
        Core_Vertex3f(&core, (float) k, (float) (k & 1), 0.0f);
    cs.end = cs.ptr + 2 + 4 * (CORE_IMMD_VERTS + 1) + 8;   /* this packet, no more */
    drops = 0;
    drop_next = 1;
    for (k = 200; k < 400; k++)
        Core_Vertex3f(&core, (float) k, (float) (k & 1), 0.0f);
    Core_End(&core);
    CHECK_INT(drops, 1);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* 4: at a locked draw through the upload cache */
    for (k = 0; k < 96; k++)
        idx[k] = (UWORD) ((k * 7) % 250);
    UcSetup();
    cs.need = DropNeed;
    UbDraw(250, idx, 96);
    cs.ptr = stream;
    cs.end = stream + 4;
    drops = 0;
    drop_next = 1;
    UbDraw(250, idx, 96);
    CHECK_INT(drops, 1);
    CHECK_INT(Checked(&st), R2CE_OK);
    cs.need = NULL;
}

/* A texture hazard between two draws of one lock: the second draw must
 * stamp its cache entry with the new epoch, or later misses in that epoch
 * may overwrite vertices the GPU has not read (audit 2026-11-03). */
static void test_hazard_restamp(void)
{
    static UBYTE texel[4];
    static UWORD idx[2][96];
    struct CoreUEntry *e;
    ULONG i;
    ULONG found;

    for (i = 0; i < 96; i++)
    {
        idx[0][i] = (UWORD) ((i * 7) % 250);
        idx[1][i] = (UWORD) ((i * 11) % 250);
    }
    UcSetup();
    Core_LockArrays(&core, 0, 250);
    Core_DrawElements(&core, GL_TRIANGLES, 96, GL_UNSIGNED_SHORT, idx[0]);
    i = core.epoch;
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    CHECK(core.epoch != i);                     /* the hazard waited */
    CHECK_INT(core.lk_valid, 0);
    Core_DrawElements(&core, GL_TRIANGLES, 96, GL_UNSIGNED_SHORT, idx[1]);
    Core_UnlockArrays(&core);
    found = 0;
    for (i = 0; i < core.uq_n; i++)
    {
        e = &core.uq[(core.uq_head + i) & core.uq_mask];
        if (core.heap.gpu + core.ucache_off + e->pos == core.lk_gpu)
        {
            found = 1;
            CHECK_INT(e->epoch, core.epoch);
        }
    }
    CHECK_INT(found, 1);
}

/* Two sign flips 64 dwords apart in one interleaved block are a different
 * draw: the key must change (it did not in one trial of five). */
static void test_ucache_signs(void)
{
    static UBYTE texel[2 * 2 * 4];
    static UWORD idx[60];
    ULONG trial;
    ULONG k;
    ULONG i;
    ULONG w;
    ULONG misses;
    ULONG same;

    for (k = 0; k < 60; k++)
        idx[k] = (UWORD) (k % 20);
    LkArrays(1);
    core.no_ucache = 0;
    Core_VertexPointer(&core, 3, GL_FLOAT, (LONG) sizeof(struct UcModelVtx), &uc_mv[0].x);
    Core_ColorPointer(&core, 4, MGL_UBYTE_ARGB, (LONG) sizeof(struct UcModelVtx), uc_mv[0].c);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
    Core_TexCoordPointer(&core, 3, GL_FLOAT, (LONG) sizeof(struct UcModelVtx), &uc_mv[0].s);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    lk_rand = 11;
    same = 0;
    for (trial = 0; trial < 300; trial++)
    {
        for (k = 0; k < 20 * 7; k++)
        {
            w = LkRand() & 0x7fffffffUL;
            memcpy((UBYTE *) uc_mv + k * 4, &w, 4);
        }
        UbDraw(20, idx, 60);
        Core_GpuIdle(&core);
        i = trial % (20 * 7 - 64 - 4);
        for (k = i; k <= i + 64; k += 64)
        {
            memcpy(&w, (UBYTE *) uc_mv + k * 4, 4);
            w ^= 0x80000000UL;
            memcpy((UBYTE *) uc_mv + k * 4, &w, 4);
        }
        misses = core.stat_uc_misses;
        UbDraw(20, idx, 60);
        Core_GpuIdle(&core);
        if (core.stat_uc_misses == misses)
            same++;
    }
    CHECK_INT(same, 0);
}

/* An empty scissor box: draws and clears touch nothing. */
/* A target 2048 rows high (supersampling's 1x2 at 1024 rows, a 2048 FBO):
 * the viewport and the clear stay above the R200's row 2048 (clrfinal.c,
 * r2emit.h R2E_COORD_MAX; MEASURED 2026-12-16 -- at 2048 the clear cleared
 * nothing and edge triangles wrapped); 2048 columns are drawn as before */
static float RegF(ULONG reg)
{
    ULONG v;
    float f;

    v = LastReg(reg);
    memcpy(&f, &v, 4);
    return f;
}

/* dwords from n0 to the end equal to the float f's bits */
static ULONG CountF(ULONG n0, float f)
{
    ULONG i, n, b, k;

    b = R2Cs_FloatBits(f);
    n = (ULONG) (cs.ptr - stream);
    k = 0;
    for (i = n0; i < n; i++)
        if (V(i) == b)
            k++;
    return k;
}

static void test_coord_2048(void)
{
    ULONG w0, h0, n0;
    float xs, xo, ys, yo;

    Fresh(1);
    w0 = core.target.width;
    h0 = core.target.height;
    /* below 2048: R2E_Viewport's values, as before */
    Core_Viewport(&core, 0, 0, (LONG) w0, (LONG) h0);
    Draw1();
    CHECK(RegF(R_SE_VPORT_XSCALE) == (float) w0 * 0.5f);
    CHECK(RegF(R_SE_VPORT_YSCALE) == -(float) h0 * 0.5f);
    CHECK(RegF(R_SE_VPORT_YOFFSET) == (float) h0 * 0.5f);
    n0 = (ULONG) (cs.ptr - stream);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    CHECK(CountF(n0, (float) h0) >= 2);                 /* the clear's corner at the target's edge */

    /* 1280 x 2048 (1x2 of 1280 x 1024): y squeezed, x as before */
    core.target.width = 1280;
    core.target.height = 2048;
    core.dirty |= D_TARGET | D_VIEWPORT | D_SCISSOR;
    Core_Viewport(&core, 0, 0, 1280, 2048);
    Draw1();
    xs = RegF(R_SE_VPORT_XSCALE);
    xo = RegF(R_SE_VPORT_XOFFSET);
    ys = RegF(R_SE_VPORT_YSCALE);
    yo = RegF(R_SE_VPORT_YOFFSET);
    CHECK(xs == 640.0f && xo == 640.0f);
    CHECK(yo - ys <= R2E_COORD_MAX && yo - ys > R2E_COORD_MAX - 0.01f);  /* the bottom edge */
    CHECK(yo + ys == 0.0f);                                             /* the top edge at 0 */
    CHECK_HEX(LastReg(R_RE_WIDTH_HEIGHT), 1279UL | (2047UL << 16));    /* every row in the box */
    /* half the target: the same mapping (no seam where two viewports meet) */
    Core_Viewport(&core, 0, 1024, 1280, 1024);
    Draw1();
    CHECK(RegF(R_SE_VPORT_YOFFSET) + RegF(R_SE_VPORT_YSCALE) == 0.0f);
    CHECK(RegF(R_SE_VPORT_YOFFSET) - RegF(R_SE_VPORT_YSCALE) < 1024.0f);
    Core_Viewport(&core, 0, 0, 1280, 2048);
    n0 = (ULONG) (cs.ptr - stream);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    CHECK_INT(CountF(n0, 2048.0f), 0);
    CHECK(CountF(n0, R2E_COORD_MAX) >= 2);
    CHECK(CountF(n0, 1280.0f) >= 2);

    /* 2048 x 1536 (2x2 of 1024 x 768): as before (x has no such limit) */
    core.target.width = 2048;
    core.target.height = 1536;
    core.dirty |= D_TARGET | D_VIEWPORT | D_SCISSOR;
    Core_Viewport(&core, 0, 0, 2048, 1536);
    Draw1();
    CHECK(RegF(R_SE_VPORT_XSCALE) == 1024.0f && RegF(R_SE_VPORT_XOFFSET) == 1024.0f);
    CHECK(RegF(R_SE_VPORT_YSCALE) == -768.0f && RegF(R_SE_VPORT_YOFFSET) == 768.0f);
    n0 = (ULONG) (cs.ptr - stream);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT);
    CHECK(CountF(n0, 2048.0f) >= 2);
    CHECK(CountF(n0, 1536.0f) >= 2);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    core.target.width = w0;
    core.target.height = h0;
    core.dirty |= D_TARGET | D_VIEWPORT | D_SCISSOR;
}

static void test_scissor_empty(void)
{
    ULONG n;

    Fresh(1);
    Draw1();
    Core_Scissor(&core, 10, 10, 0, 50);
    Core_Enable(&core, GL_SCISSOR_TEST, 1);
    n = (ULONG) (cs.ptr - stream);
    Draw1();
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    CHECK_INT((ULONG) (cs.ptr - stream), n);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Core_Scissor(&core, 700, 10, 20, 50);       /* right of a 640 target */
    Draw1();
    CHECK_INT((ULONG) (cs.ptr - stream), n);
    Core_Enable(&core, GL_SCISSOR_TEST, 0);
    Draw1();
    CHECK((ULONG) (cs.ptr - stream) > n);
    /* glDeleteTextures inside glBegin: refused, the packet stays open */
    Core_Begin(&core, GL_TRIANGLES);
    Core_DeleteTextures(&core, 1, &n);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    Core_Vertex3f(&core, 0, 0, 0);
    Core_Vertex3f(&core, 1, 0, 0);
    Core_Vertex3f(&core, 0, 1, 0);
    Core_End(&core);
    CHECK_INT((LONG) cs.error, R2_OK);
    Core_Hint(&core, 0x1234, GL_FASTEST);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core_Hint(&core, MGL_W_ONE_HINT, GL_FASTEST);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void test_ucache_block(void)
{
    static UBYTE texel[2 * 2 * 4];
    static UWORD idx[200];
    ULONG k;
    ULONG hits;
    ULONG misses;
    ULONG draws;

    for (k = 0; k < 200; k++)
        idx[k] = (UWORD) ((k * 7) % 250);

    /* the models */
    LkArrays(1);
    core.no_ucache = 0;
    for (k = 0; k < 600; k++)
    {
        uc_mv[k].x = (float) k;
        uc_mv[k].y = (float) (k & 7);
        uc_mv[k].z = 0.0f;
        uc_mv[k].s = (float) k * 0.5f;
        uc_mv[k].t = (float) (k & 15);
        uc_mv[k].w = 1.0f;
        uc_mv[k].c[0] = 255;
        uc_mv[k].c[1] = (UBYTE) k;
        uc_mv[k].c[2] = (UBYTE) (k >> 8);
        uc_mv[k].c[3] = 7;
    }
    Core_VertexPointer(&core, 3, GL_FLOAT, (LONG) sizeof(struct UcModelVtx), &uc_mv[0].x);
    Core_ColorPointer(&core, 4, MGL_UBYTE_ARGB, (LONG) sizeof(struct UcModelVtx), uc_mv[0].c);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
    Core_TexCoordPointer(&core, 3, GL_FLOAT, (LONG) sizeof(struct UcModelVtx), &uc_mv[0].s);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    CHECK_INT(sizeof(struct UcModelVtx), 28);
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_misses, 2);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));
    Core_GpuIdle(&core);
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, 2);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));
    hits = core.stat_uc_hits;
    uc_mv[100].c[2] ^= 0x40;                    /* a colour */
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 1);     /* the indices only */
    uc_mv[17].t += 1.0f;                        /* a coordinate */
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 2);
    uc_mv[249].c[3] ^= 1;                       /* the last vertex's last byte */
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 3);
    uc_mv[249].z = 0.5f;                        /* the last vertex's position */
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 4);
    hits = core.stat_uc_hits;
    uc_mv[250].x = 9999.0f;                     /* outside the lock: the same */
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 2);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));
    uc_mv[250].x = 250.0f;

    /* 2026-11-07: GL_RGL_static_arrays with GL_RGL_arrays_tag: the model
     * format keyed by address and tag, its bytes not read; a new tag, or
     * GL_FASTEST, is a new key */
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    Core_Hint(&core, GL_RGL_ARRAYS_TAG_HINT, 1);
    UbDraw(250, idx, 96);                       /* a new kind of key: a vertex miss */
    Core_GpuIdle(&core);
    hits = core.stat_uc_hits;
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 2);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));
    uc_mv[10].y += 1.0f;                        /* changed against the promise: */
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 4);     /* not seen, a hit */
    Core_Hint(&core, GL_RGL_ARRAYS_TAG_HINT, 2);    /* the program's word: new bytes */
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 5);     /* the indices only */
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));     /* and the new bytes drawn */
    uc_mv[10].y -= 1.0f;
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_FASTEST);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    hits = core.stat_uc_hits;
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 1);     /* a new generation: the indices only */
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_DONT_CARE);
    Core_Hint(&core, GL_RGL_ARRAYS_TAG_HINT, 0);
    CHECK_INT(core.static_tag, 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    /* the same bytes, another layout: the coordinates from y z */
    hits = core.stat_uc_hits;
    Core_TexCoordPointer(&core, 2, GL_FLOAT, (LONG) sizeof(struct UcModelVtx), &uc_mv[0].y);
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 1);     /* the indices only */
    Core_TexCoordPointer(&core, 3, GL_FLOAT, (LONG) sizeof(struct UcModelVtx), &uc_mv[0].s);
    /* the index packer's longword way: odd counts, a bad index in either
     * half refuses the draw; from an odd index on, the general way */
    draws = core.stat_lock_draws;
    UbDraw(250, idx, 95);
    CHECK_INT(core.stat_lock_draws, draws + 1);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 93));
    idx[10] = 250;                              /* the high half of pair 5 */
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_lock_draws, draws + 1);
    idx[10] = 3;
    idx[11] = 300;                              /* the low half of pair 5 */
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_lock_draws, draws + 1);
    idx[11] = 77;
    idx[92] = 251;                              /* the odd last one of 93 */
    UbDraw(250, idx, 93);
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_lock_draws, draws + 1);
    idx[92] = 5;
    UbDraw(250, idx + 1, 96);                   /* not on a longword boundary */
    CHECK_INT(core.stat_lock_draws, draws + 2);
    CHECK(SameAsGl(GL_TRIANGLES, idx + 1, 96));
    {
        /* indices above 255: both bytes of each half swapped */
        static UWORD big[120];

        for (k = 0; k < 120; k++)
            big[k] = (UWORD) ((k * 211 + 13) % 600);
        UbDraw(600, big, 120);
        CHECK_INT(core.stat_lock_draws, draws + 3);
        CHECK(SameAsGl(GL_TRIANGLES, big, 120));
    }
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* the world batches: two units from the arrays, the current colour */
    LkArrays(1);
    core.no_ucache = 0;
    for (k = 0; k < 600 * 7; k++)
        uc_wv[k] = (k % 7 == 0) ? (float) (k / 7) : (float) k * 0.01f;
    Core_Color4ub(&core, 200, 150, 100, 255);
    Core_VertexPointer(&core, 3, GL_FLOAT, 28, uc_wv);
    Core_TexCoordPointer(&core, 2, GL_FLOAT, 28, uc_wv + 3);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_ClientActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_TexCoordPointer(&core, 2, GL_FLOAT, 28, uc_wv + 5);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_ClientActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    UbDraw(250, idx, 96);
    misses = core.stat_uc_misses;
    CHECK_INT(misses, 2);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));
    Core_GpuIdle(&core);
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, 2);
    uc_wv[249 * 7 + 6] += 1.0f;                 /* the last vertex's lightmap t */
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, 3);
    Core_Color4ub(&core, 201, 150, 100, 255);   /* the current colour */
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, 4);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* GL_RGL_static_arrays: the world format keyed by address, its bytes
     * not read; the colour stays in the key; GL_FASTEST forgets the keys */
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    CHECK_INT(core.static_arrays, 1);
    UbDraw(250, idx, 96);                       /* a new kind of key: a vertex miss */
    Core_GpuIdle(&core);
    hits = core.stat_uc_hits;
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 2);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));
    uc_wv[10 * 7 + 1] += 1.0f;                  /* changed against the promise: */
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 4);     /* not seen, a hit */
    uc_wv[10 * 7 + 1] -= 1.0f;
    Core_Color4ub(&core, 202, 150, 100, 255);
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 5);     /* the indices only */
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_FASTEST);
    CHECK_INT(core.static_arrays, 0);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    Core_GpuIdle(&core);
    hits = core.stat_uc_hits;
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 1);     /* the indices only: a new generation */
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_DONT_CARE);
    CHECK_INT(core.static_arrays, 0);

    /* GL_RGL_STATIC_INDICES_HINT: index lists keyed by address, count and
     * lock; changed against the promise, not seen; GL_FASTEST forgets */
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_NICEST);
    CHECK_INT(core.static_indices, 1);
    UbDraw(250, idx, 96);                       /* new keys of both kinds */
    Core_GpuIdle(&core);
    hits = core.stat_uc_hits;
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 2);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));
    k = idx[7];
    idx[7] = idx[8];                            /* changed against the promise: */
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits + 4);     /* not seen */
    idx[7] = (UWORD) k;
    UbDraw(250, idx, 93);                       /* another count: another key */
    CHECK_INT(core.stat_uc_hits, hits + 5);     /* the vertices only */
    Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_FASTEST);
    CHECK_INT(core.static_indices, 0);
    Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_NICEST);
    Core_GpuIdle(&core);
    hits = core.stat_uc_hits;
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_uc_hits, hits);         /* a new generation: both new */
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));
    Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_DONT_CARE);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_DONT_CARE);
    CHECK_INT(core.static_indices, 0);

    /* GL_RGL_DYNAMIC_ARRAYS_HINT (2026-11-06): no vertex key -- every draw
     * streams its vertices (neither a hit nor a miss for them), the index
     * list still from the cache; the same picture; off again */
    UbDraw(250, idx, 96);                       /* the content-keyed list in the cache */
    Core_GpuIdle(&core);
    Core_Hint(&core, GL_RGL_DYNAMIC_ARRAYS_HINT, GL_NICEST);
    CHECK_INT(core.dynamic_arrays, 1);
    hits = core.stat_uc_hits;
    misses = core.stat_uc_misses;
    draws = core.stat_dyn_v;
    UbDraw(250, idx, 96);
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_dyn_v, draws + 2);
    CHECK_INT(core.stat_uc_misses, misses);     /* no vertex miss */
    CHECK_INT(core.stat_uc_hits, hits + 2);     /* the index list, twice */
    CHECK(SameAsGl(GL_TRIANGLES, idx, 96));
    Core_Hint(&core, GL_RGL_DYNAMIC_ARRAYS_HINT, GL_DONT_CARE);
    CHECK_INT(core.dynamic_arrays, 0);
    UbDraw(250, idx, 96);
    CHECK_INT(core.stat_dyn_v, draws + 2);
    Core_Hint(&core, GL_RGL_DYNAMIC_ARRAYS_HINT, GL_NICEST);
    Core_Hint(&core, GL_RGL_DYNAMIC_ARRAYS_HINT, GL_FASTEST);
    CHECK_INT(core.dynamic_arrays, 0);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_LINEAR);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    collect_from = 0;
}

/* 2026-11-29 (GLBench's car: glDrawArrays at ~100K vertices a second):
 * glDrawArrays inside a lock goes the card's way (arrayrun.c) -- what is
 * drawn equals GL's run, the upload cache keeps it, and two runs of the
 * same length at other starts are not taken for each other under
 * GL_RGL_STATIC_INDICES_HINT (the index buffer is one address). Outside
 * the lock, or without one: the immediate way, as before. */
static void test_drawarrays_run(void)
{
    static UWORD seq[200];
    static UBYTE texel[2 * 2 * 4];
    ULONG k;
    ULONG draws;

    LkArrays(1);
    core.no_ucache = 0;
    Core_VertexPointer(&core, 3, GL_FLOAT, (LONG) sizeof(struct UcModelVtx), &uc_mv[0].x);
    Core_ColorPointer(&core, 4, MGL_UBYTE_ARGB, (LONG) sizeof(struct UcModelVtx), uc_mv[0].c);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
    Core_TexCoordPointer(&core, 3, GL_FLOAT, (LONG) sizeof(struct UcModelVtx), &uc_mv[0].s);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_NICEST);
    Core_LockArrays(&core, 0, 250);
    for (k = 0; k < 2; k++)
    {
        ULONG i;

        for (i = 0; i < 96; i++)
            seq[i] = (UWORD) (k * 96 + i);
        draws = core.stat_lock_draws;
        collect_from = (ULONG) (cs.ptr - stream);
        Core_DrawArraysRun(&core, GL_TRIANGLES, (LONG) (k * 96), 96);
        CHECK_INT(core.stat_lock_draws, draws + 1);     /* the card's way */
        CHECK(SameAsGl(GL_TRIANGLES, seq, 96));         /* the second run: its own triangles */
        CHECK_INT(core.static_indices, 1);              /* the hint as the program set it */
    }
    /* a strip, which cannot be cut: one draw */
    for (k = 0; k < 40; k++)
        seq[k] = (UWORD) (10 + k);
    draws = core.stat_lock_draws;
    collect_from = (ULONG) (cs.ptr - stream);
    Core_DrawArraysRun(&core, GL_TRIANGLE_STRIP, 10, 40);
    CHECK_INT(core.stat_lock_draws, draws + 1);
    CHECK(SameAsGl(GL_TRIANGLE_STRIP, seq, 40));
    /* past the lock's end, and a line loop: the immediate way */
    draws = core.stat_lock_draws;
    Core_DrawArraysRun(&core, GL_TRIANGLES, 240, 30);
    Core_DrawArraysRun(&core, GL_LINE_LOOP, 0, 8);
    CHECK_INT(core.stat_lock_draws, draws);
    Core_UnlockArrays(&core);
    /* no lock: the immediate way for a few vertices, a lock of the draw's own
     * for more (autolock.c, 2026-12-27; test_autolock.c) */
    Core_DrawArraysRun(&core, GL_TRIANGLES, 0, 9);
    CHECK_INT(core.stat_lock_draws, draws);
    Core_DrawArraysRun(&core, GL_TRIANGLES, 0, 30);
    CHECK_INT(core.stat_lock_draws, draws + 1);
    CHECK_INT(core.lock_count, 0);
    /* the errors are Core_DrawArrays' */
    Core_DrawArraysRun(&core, GL_TRIANGLES, -1, 3);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    Core_DrawArraysRun(&core, 0x1234, 0, 3);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_DONT_CARE);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_DONT_CARE);
    CHECK(core.da_ix != NULL);
    Core_DrawArraysRunFree(&core);
    CHECK(core.da_ix == NULL);
    CHECK_INT(core.da_ix_n, 0);
    collect_from = 0;
}

static void test_ucache(void)
{
    ULONG d;
    ULONG i;
    ULONG n;
    ULONG written;
    ULONG frame;

    for (d = 0; d < 40; d++)
        for (i = 0; i < 96; i++)
            uc_idx[d][i] = (UWORD) (d * 250 + (i * 7 + d) % 250);

    /* two frames of the same three draws: the second writes nothing */
    UcSetup();
    CHECK_INT(core.ucache_on, 1);
    n = 0;
    for (frame = 0; frame < 2; frame++)
    {
        written = core.stat_uc_written;
        for (d = 0; d < 3; d++)
        {
            UcDraw(d, d * 250, 250);
            for (i = 0; i < 96; i++)
                uc_all[n++] = uc_idx[d][i];
        }
        if (frame == 1)
            CHECK_INT(core.stat_uc_written, written);
        Core_GpuIdle(&core);
    }
    CHECK_INT(core.stat_lock_draws, 6);
    CHECK_INT(core.stat_uc_hits, 6);            /* 3 vertex ranges, 3 index lists */
    CHECK(SameAsGl(GL_TRIANGLES, uc_all, n));

    /* new vertex data at the same place: written, drawn as it is now; a
     * colour or a coordinate alone counts too */
    for (i = 0; i < 250; i++)
        lk_pos[i * 3 + 0] = (float) (i + 5000);
    UcDraw(0, 0, 250);
    CHECK_INT(core.stat_uc_hits, 7);            /* the indices only */
    for (i = 0; i < 250; i++)
        lk_pos[i * 3 + 0] = (float) i;
    UcDraw(0, 0, 250);
    CHECK_INT(core.stat_uc_hits, 9);            /* the old range is still there */
    uc_col[100 * 4 + 2] ^= 0x40;
    UcDraw(0, 0, 250);
    CHECK_INT(core.stat_uc_hits, 10);
    uc_st[17 * 2 + 1] += 1.0f;
    UcDraw(0, 0, 250);
    CHECK_INT(core.stat_uc_hits, 11);
    /* the same indices against another lock: checked again, not a hit */
    Core_LockArrays(&core, 0, 251);
    Core_DrawElements(&core, GL_TRIANGLES, 96, GL_UNSIGNED_SHORT, uc_idx[0]);
    Core_UnlockArrays(&core);
    CHECK_INT(core.stat_uc_hits, 11);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* more than the cache holds in one frame: 30 locks of 3000 vertices,
     * 72 KB each (2160 KB of 2048; the rest goes to the stream, which does
     * not wrap: a wrap is a flush, after which the host cannot check the
     * earlier draws), three frames; every draw of a frame still draws its
     * own, checked before the next frame may reuse the space (2026-11-07:
     * was 1500 vertices, filling the 1 MB region of the time; the region
     * is 2 MB now) */
    UcSetup();
    for (frame = 0; frame < 3; frame++)
    {
        collect_from = (ULONG) (cs.ptr - stream);
        n = 0;
        for (d = 0; d < 30; d++)
        {
            UcDraw(d, d * 250, 3000);
            for (i = 0; i < 96; i++)
                uc_all[n++] = uc_idx[d][i];
        }
        CHECK(SameAsGl(GL_TRIANGLES, uc_all, n));
        Core_GpuIdle(&core);
    }
    collect_from = 0;
    CHECK(core.ufull_epoch != 0);               /* the region did run full */
    CHECK_INT(core.stat_lock_draws, 90);
    CHECK_INT(core.stat_stream_wraps, 0);
    CHECK(core.stat_uc_misses > 0 && core.stat_uc_hits > 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* an index outside the lock on a miss: nothing enters the cache */
    UcSetup();
    uc_idx[39][5] = 20000;              /* the lock is 9750..9999 */
    n = core.uq_n;
    UcDraw(39, 39 * 250, 250);
    CHECK_INT(core.stat_lock_draws, 0);
    CHECK(core.uq_n <= n + 1);                  /* at most the vertex range */
    UcDraw(39, 39 * 250, 250);
    CHECK_INT(core.stat_lock_draws, 0);         /* and not a hit the second time */

    /* a rebase forgets it all */
    UcDraw(0, 0, 250);
    Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
    CHECK_INT(core.uq_n, 0);
}

/* 2026-11-07: blocks drawn in every frame (the world's) stand at the
 * ring's head once it has wrapped; a new block drawn after them must still
 * enter the cache. The ring gave up at the first entry of the current
 * epoch, and GLQuake's models and weapon went to the stream uncached in
 * every frame. Each frame: three blocks as in the last one, then a new
 * block drawn twice -- the second draw hits -- and the picture is right,
 * and the queue stays in the ring's order, over 90 frames (the ring wraps
 * after 58). */
/* The upload cache's queue runs in the ring's order from ucache_pos (the
 * oldest entry next after it, the newest just before it), and no two
 * entries share a byte: eviction looks at the oldest entry only and
 * relies on both. */
static int UcRingOrdered(void)
{
    ULONG i;
    ULONG j;
    ULONG q;
    ULONG r;
    ULONG rel;
    ULONG prev;

    prev = 0;
    for (i = 0; i < core.uq_n; i++)
    {
        q = (core.uq_head + i) & core.uq_mask;
        rel = (core.uq[q].pos + core.ucache_size - core.ucache_pos) % core.ucache_size;
        if (rel < prev)
            return 0;
        prev = rel;
        for (j = i + 1; j < core.uq_n; j++)
        {
            r = (core.uq_head + j) & core.uq_mask;
            if (core.uq[q].pos < core.uq[r].pos + core.uq[r].bytes
                && core.uq[r].pos < core.uq[q].pos + core.uq[q].bytes)
                return 0;
        }
    }
    return 1;
}

static void test_ucache_live(void)
{
    ULONG d;
    ULONG i;
    ULONG k;
    ULONG n;
    ULONG frame;
    ULONG hits;
    ULONG disorder;
    ULONG missed;

    for (d = 0; d < 40; d++)
        for (i = 0; i < 96; i++)
            uc_idx[d][i] = (UWORD) (d * 250 + (i * 7 + d) % 250);
    UcSetup();
    disorder = 0;
    missed = 0;
    for (frame = 0; frame < 90; frame++)
    {
        collect_from = (ULONG) (cs.ptr - stream);
        check_from = collect_from;
        n = 0;
        for (d = 0; d < 3; d++)
        {
            hits = core.stat_uc_hits;
            UcDraw(d, d * 250, 250);
            if (frame > 0)
                CHECK_INT(core.stat_uc_hits, hits + 2);     /* the "world" stays */
            for (i = 0; i < 96; i++)
                uc_all[n++] = uc_idx[d][i];
        }
        for (k = 2500; k < 4000; k++)
            lk_pos[k * 3 + 1] = (float) (frame * 7 + k);   /* a new block */
        UcDraw(10, 2500, 1500);
        for (i = 0; i < 96; i++)
            uc_all[n++] = uc_idx[10][i];
        hits = core.stat_uc_hits;
        UcDraw(10, 2500, 1500);
        for (i = 0; i < 96; i++)
            uc_all[n++] = uc_idx[10][i];
        if (core.stat_uc_hits != hits + 2)
            missed++;
        CHECK(SameAsGl(GL_TRIANGLES, uc_all, n));
        if (!UcRingOrdered())
            disorder++;
        Core_GpuIdle(&core);
    }
    collect_from = 0;
    check_from = 0;
    CHECK_INT(missed, 0);
    CHECK(core.stat_uc_misses >= 90);           /* 90 new blocks, each written once */
    CHECK_INT(disorder, 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* 2026-11-07: the second chance. Three blocks drawn only every fifth
 * frame (the world's, in and out of view) beside a new block in every
 * frame (a model's, never hit), over 200 frames (the ring wraps three
 * times, at frames 57, 114 and 171: none draws the three): they always
 * hit. A ring that evicts in plain order dropped them whenever it passed
 * them in a frame that did not draw them. */
static void test_ucache_clock(void)
{
    ULONG d;
    ULONG i;
    ULONG k;
    ULONG n;
    ULONG frame;
    ULONG hits;
    ULONG disorder;
    ULONG wmiss;

    for (d = 0; d < 40; d++)
        for (i = 0; i < 96; i++)
            uc_idx[d][i] = (UWORD) (d * 250 + (i * 7 + d) % 250);
    UcSetup();
    disorder = 0;
    wmiss = 0;
    for (frame = 0; frame < 200; frame++)
    {
        collect_from = (ULONG) (cs.ptr - stream);
        check_from = collect_from;
        n = 0;
        if (frame % 5 == 0)
            for (d = 0; d < 3; d++)
            {
                hits = core.stat_uc_hits;
                UcDraw(d, d * 250, 250);
                if (frame > 0 && core.stat_uc_hits != hits + 2)
                    wmiss++;
                for (i = 0; i < 96; i++)
                    uc_all[n++] = uc_idx[d][i];
            }
        for (k = 2500; k < 4000; k++)
            lk_pos[k * 3 + 1] = (float) (frame * 7 + k);
        UcDraw(10, 2500, 1500);
        for (i = 0; i < 96; i++)
            uc_all[n++] = uc_idx[10][i];
        CHECK(SameAsGl(GL_TRIANGLES, uc_all, n));
        if (!UcRingOrdered())
            disorder++;
        Core_GpuIdle(&core);
    }
    collect_from = 0;
    check_from = 0;
    CHECK_INT(wmiss, 0);
    CHECK_INT(disorder, 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* A back end whose video RAM moves (P96 bitmaps): texels only between the
 * vram hooks, at the address they return; the stream into staging; a
 * rebase moves textures and target. */
static ULONG vram2[TEX_SIZE / 4];
static ULONG staging[CORE_STREAM_BYTES / 4];
static ULONG *vram_now;
static ULONG vram_begins;
static ULONG vram_ends;

static ULONG *HostVramBegin(APTR env)
{
    (void) env;
    vram_begins++;
    vram_held = (vram_now != NULL);
    return vram_now;
}

static void HostVramEnd(APTR env)
{
    (void) env;
    vram_ends++;
    vram_held = 0;
}

/* The stream written into the heap itself (no staging): one lock a locked
 * draw, released before anything that may flush, the draw still what GL
 * draws; out of reach, the immediate way. */
static void test_stream_direct(void)
{
    static UWORD idx[3000];
    ULONG i;
    ULONG r;
    ULONG draws;

    LkArrays(1);
    vram_now = vram;                    /* the heap Core_Init was given */
    vram_begins = 0;
    vram_ends = 0;
    vram_held = 0;
    idle_in_lock = 0;
    Core_SetVram(&core, HostVramBegin, HostVramEnd, NULL);
    CHECK_INT(core.stream_direct, 1);
    for (i = 0; i < 3000; i++)
        idx[i] = (UWORD) ((i * 7) % 300);
    Core_LockArrays(&core, 0, 300);
    Core_DrawElements(&core, GL_TRIANGLES, 300, GL_UNSIGNED_SHORT, idx);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 300));
    CHECK_INT(core.stat_lock_draws, 1);
    CHECK_INT(vram_begins, 1);
    CHECK_INT(vram_ends, 1);
    /* a second draw of the same lock: the indices only, one lock again */
    Core_DrawElements(&core, GL_TRIANGLES, 30, GL_UNSIGNED_SHORT, idx);
    CHECK_INT(core.stat_lock_uploads, 1);
    CHECK_INT(vram_begins, 2);
    Core_UnlockArrays(&core);
    /* enough to wrap the stream: the wraps flush outside every lock */
    for (r = 0; r < 60; r++)
    {
        Core_LockArrays(&core, 0, 3000);
        Core_DrawElements(&core, GL_TRIANGLES, 3000, GL_UNSIGNED_SHORT, idx);
        Core_UnlockArrays(&core);
    }
    CHECK(core.stat_stream_wraps > 0);
    CHECK_INT(idle_in_lock, 0);
    CHECK_INT(vram_begins, vram_ends);
    CHECK_INT(vram_begins, 62);
    /* the heap out of reach: counted, drawn the immediate way, no end */
    LkArrays(1);
    Core_SetVram(&core, HostVramBegin, HostVramEnd, NULL);
    vram_begins = 0;
    vram_ends = 0;
    draws = core.stat_lock_draws;
    vram_now = NULL;
    Core_LockArrays(&core, 0, 300);
    Core_DrawElements(&core, GL_TRIANGLES, 300, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    CHECK_INT(core.stat_vram_lost, 1);
    CHECK_INT(core.stat_lock_draws, draws);
    CHECK_INT(vram_ends, vram_begins - 1);
    CHECK(SameAsGl(GL_TRIANGLES, idx, 300));
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    vram_now = NULL;
}

/* GLQuake's lightmap updates (16-bit rows, two texels a longword load,
 * texture.c Pair16) and the general way side by side: whole rows,
 * rectangles, a re-specified level 0, at random; VRAM always holds what GL
 * holds. Then a card that needs no texel swap. (MEASURED 2026-11-03: a
 * fast-RAM copy that sent only the changed dwords was slower on the
 * A4000D than writing them all; it is gone.) */
static UWORD sh_ref[16 * 16];

static void ShPack(UBYTE *buf, ULONG x, ULONG y, ULONG w, ULONG h)
{
    ULONG r;
    ULONG i;
    UWORD v;

    for (r = 0; r < h; r++)
        for (i = 0; i < w; i++)
        {
            v = sh_ref[(y + r) * 16 + x + i];
            buf[(r * w + i) * 2] = (UBYTE) (v >> 8);
            buf[(r * w + i) * 2 + 1] = (UBYTE) v;
        }
}

static ULONG ShSame(const struct CoreTex *t)
{
    ULONG x;
    ULONG y;
    ULONG bad;

    bad = 0;
    for (y = 0; y < 16; y++)
        for (x = 0; x < 16; x++)
            if (Texel(t, 0, x, y) != sh_ref[y * 16 + x])
                bad++;
    return bad;
}

static void ShSub(ULONG x, ULONG y, ULONG w, ULONG h)
{
    static UBYTE buf[16 * 16 * 2];

    ShPack(buf, x, y, w, h);
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, (LONG) x, (LONG) y, (LONG) w, (LONG) h,
                       MGL_UNSIGNED_SHORT_4_4_4_4, GL_UNSIGNED_BYTE, buf);
}

/* 8-bit luminance rows (texture.c WriteRow8): every start column and
 * width, aligned and not, both byte orders, against what GL holds. */
static void test_tex_rows8(void)
{
    static UBYTE ref[16 * 16];
    static UBYTE buf[16 * 16 + 4];
    struct CoreTex *t;
    ULONG swap;
    ULONG x;
    ULONG y;
    ULONG w;
    ULONG r;
    ULONG i;
    ULONG off;
    ULONG bad;
    UBYTE *src;

    bad = 0;
    for (swap = 0; swap < 2; swap++)
    {
        LkArrays(1);
        core.tex_swap = swap;
        for (i = 0; i < 256; i++)
            ref[i] = (UBYTE) (i * 13 + 1);
        Core_BindTexture(&core, GL_TEXTURE_2D, 7);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_LUMINANCE, 16, 16, 0, GL_LUMINANCE,
                        GL_UNSIGNED_BYTE, ref);
        t = core.tex[7];
        lk_rand = 3 + swap;
        for (r = 0; r < 300; r++)
        {
            x = LkRand() % 16;
            y = LkRand() % 16;
            w = 1 + LkRand() % (16 - x);
            off = LkRand() % 4;         /* the source at any alignment */
            src = buf + off;
            for (i = 0; i < w; i++)
            {
                ref[y * 16 + x + i] = (UBYTE) LkRand();
                src[i] = ref[y * 16 + x + i];
            }
            /* one row (GL_UNPACK_ALIGNMENT does not matter for h = 1) */
            Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, (LONG) x, (LONG) y, (LONG) w, 1,
                               GL_LUMINANCE, GL_UNSIGNED_BYTE, src);
            for (i = 0; i < 256; i++)
            {
                ULONG byte;
                ULONG g;

                byte = t->lofs[0] + (i / 16) * t->pitch[0] + (i % 16);
                g = vram[(t->gpu - TEX_GPU + byte) / 4];
                if (swap)
                    g = R2Cs_Swap32(g);
                if (((g >> ((byte & 3) * 8)) & 0xff) != ref[i])
                    bad++;
            }
        }
    }
    CHECK_INT(bad, 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void test_tex_rows(void)
{
    static UBYTE buf[16 * 16 * 2];
    struct CoreTex *t;
    ULONG i;
    ULONG round;
    ULONG bad;
    ULONG x;
    ULONG y;
    ULONG w;
    ULONG h;

    LkArrays(1);
    for (i = 0; i < 256; i++)
        sh_ref[i] = (UWORD) (i * 37 + 5);
    ShPack(buf, 0, 0, 16, 16);
    Core_BindTexture(&core, GL_TEXTURE_2D, 5);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, MGL_UNSIGNED_SHORT_4_4_4_4, 16, 16, 0,
                    MGL_UNSIGNED_SHORT_4_4_4_4, GL_UNSIGNED_BYTE, buf);
    t = core.tex[5];
    CHECK(t != NULL);
    CHECK_INT(ShSame(t), 0);
    lk_rand = 11;
    bad = 0;
    for (round = 0; round < 400; round++)
    {
        for (i = 0; i < 6; i++)
            sh_ref[LkRand() % 256] = (UWORD) LkRand();
        if (round % 5 == 4)
        {
            x = LkRand() % 16;
            y = LkRand() % 16;
            w = 1 + LkRand() % (16 - x);
            h = 1 + LkRand() % (16 - y);
            ShSub(x, y, w, h);
            ShSub(0, 0, 16, 16);
        }
        else if (round % 97 == 50)
        {
            ShPack(buf, 0, 0, 16, 16);
            Core_TexImage2D(&core, GL_TEXTURE_2D, 0, MGL_UNSIGNED_SHORT_4_4_4_4, 16, 16, 0,
                            MGL_UNSIGNED_SHORT_4_4_4_4, GL_UNSIGNED_BYTE, buf);
        }
        else
        {
            y = LkRand() % 16;
            h = 1 + LkRand() % (16 - y);
            ShSub(0, y, 16, h);
            ShSub(0, 0, 16, 16);
        }
        bad += ShSame(t);
    }
    CHECK_INT(bad, 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* a card that needs no texel swap: each dword holds texel 2i in its
     * low half, 2i + 1 in its high half, both in the CPU's order */
    LkArrays(1);
    core.tex_swap = 0;
    for (i = 0; i < 256; i++)
        sh_ref[i] = (UWORD) (i * 91 + 7);
    ShPack(buf, 0, 0, 16, 16);
    Core_BindTexture(&core, GL_TEXTURE_2D, 6);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, MGL_UNSIGNED_SHORT_4_4_4_4, 16, 16, 0,
                    MGL_UNSIGNED_SHORT_4_4_4_4, GL_UNSIGNED_BYTE, buf);
    sh_ref[5 * 16 + 3] ^= 0x0ff0;
    ShSub(0, 4, 16, 3);
    t = core.tex[6];
    bad = 0;
    for (y = 0; y < 16; y++)
        for (x = 0; x < 16; x += 2)
            if (vram[(t->gpu - TEX_GPU + y * t->pitch[0] + x * 2) / 4]
                != (((ULONG) sh_ref[y * 16 + x + 1] << 16) | sh_ref[y * 16 + x]))
                bad++;
    CHECK_INT(bad, 0);
}

static void test_vram_hooks(void)
{
    UBYTE rgba[4 * 4 * 4];
    UWORD idx[3];
    struct CoreTex *t;
    struct R2ChkState st;
    ULONG off;
    ULONG gpu0;
    ULONG i;
    ULONG n;

    LkArrays(1);
    memset(vram, 0, sizeof(vram));
    memset(vram2, 0, sizeof(vram2));
    memset(staging, 0, sizeof(staging));
    vram_now = vram2;
    vram_begins = 0;
    vram_ends = 0;
    Core_SetVram(&core, HostVramBegin, HostVramEnd, staging);
    for (i = 0; i < sizeof(rgba); i++)
        rgba[i] = (UBYTE) (i * 7 + 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 3);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    t = core.tex[3];
    CHECK(t != NULL && t->gpu != 0);
    off = (t->gpu - TEX_GPU) / 4;
    CHECK_INT(t->pitch[0], 32);             /* 8 bytes of texels a row, padded */
    for (i = 0, n = 0; i < 8; i++)
        n += (vram2[off + (i / 2) * 8 + (i & 1)] != 0) ? 1 : 0;
    CHECK_INT(n, 8);                        /* written where vram_begin said */
    for (i = 0, n = 0; i < TEX_SIZE / 4; i++)
        n += (vram[i] != 0) ? 1 : 0;
    CHECK_INT(n, 0);                        /* never through the base Core_Init had */
    CHECK_INT(vram_begins, 1);
    CHECK_INT(vram_ends, 1);
    /* out of reach: the upload is lost and counted, no end without a begin */
    vram_now = NULL;
    rgba[0] ^= 0xff;
    memcpy(vram, vram2, sizeof(vram2));
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    CHECK_INT(core.stat_vram_lost, 1);
    CHECK_INT(vram_begins, 2);
    CHECK_INT(vram_ends, 1);
    CHECK(memcmp(vram, vram2, sizeof(vram2)) == 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* the locked-array stream goes into staging, not the heap */
    vram_now = vram2;
    memcpy(vram, vram2, sizeof(vram2));
    idx[0] = 0; idx[1] = 1; idx[2] = 2;
    Core_LockArrays(&core, 0, 3);
    Core_DrawElements(&core, GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    CHECK_INT(core.stat_lock_draws, 1);
    for (i = 0, n = 0; i < 3 * 4; i++)
        n += (staging[i] != 0) ? 1 : 0;
    CHECK(n >= 3);                          /* the colours at least (vertex 0 is 0,0,0) */
    CHECK(memcmp(vram, vram2, sizeof(vram2)) == 0);  /* the heap untouched */
    CHECK_INT(core.stat_stream_bytes, 3 * 4 * 4 + 2 * 4);  /* 3 vertices, 3 indices */

    /* a rebase: textures follow the heap, the target its new place, and
     * everything is emitted again from a restarted stream */
    gpu0 = t->gpu;
    n = core.stream_gen;
    Core_Rebase(&core, TEX_GPU + 0x00100000UL, COLOR_GPU + 0x1000, DEPTH_GPU + 0x1000);
    CHECK_HEX(core.tex[3]->gpu, gpu0 + 0x00100000UL);
    CHECK_INT(core.stream_gen, n + 1);
    CHECK_INT(core.stream_pos, 0);
    cs.ptr = stream;
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_Begin(&core, GL_TRIANGLES);
    Core_TexCoord2f(&core, 0.0f, 0.0f);
    Core_Vertex3f(&core, 0.0f, 0.0f, 0.0f);
    Core_Vertex3f(&core, 1.0f, 0.0f, 0.0f);
    Core_Vertex3f(&core, 0.0f, 1.0f, 0.0f);
    Core_End(&core);
    CHECK_HEX(LastReg(R_RB3D_COLOROFFSET), COLOR_GPU + 0x1000);
    CHECK_HEX(LastReg(R_RB3D_DEPTHOFFSET), DEPTH_GPU + 0x1000);
    CHECK_HEX(LastReg(R_PP_TXOFFSET_0) & ~0x1fUL, gpu0 + 0x00100000UL);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    (void) st;
}

/* The upload cache with a staged stream: no lock for it at all; new
 * entries wait in the fast-RAM mirror, and the back end's flush copies the
 * dirty ranges (here: what card.c does inside its lock). */
static void HostFlushStaged(void)
{
    ULONG i;
    ULONG r;

    for (i = 0; i < core.stream_pos / 4; i++)
        vram[core.stream_off / 4 + i] = staging[i];
    if (core.udirty_all)
        memcpy(&vram[core.ucache_off / 4], core.ushadow, core.ucache_size);
    else
        for (r = 0; r < core.udirty_n; r++)
            memcpy(&vram[(core.ucache_off + core.udirty_off[r]) / 4],
                   core.ushadow + core.udirty_off[r] / 4, core.udirty_len[r]);
    Core_UCacheCopied(&core);
}

static void test_ucache_staged(void)
{
    ULONG d;
    ULONG i;
    ULONG n;
    ULONG frame;

    UcSetup();
    /* a pattern where the cache will be: what the flush fails to copy
     * shows (test_ucache left the same entries at the same places) */
    memset(&vram[core.ucache_off / 4], 0x55, core.ucache_size);
    vram_now = vram;
    vram_begins = 0;
    vram_ends = 0;
    Core_SetVram(&core, HostVramBegin, HostVramEnd, staging);
    CHECK_INT(core.ustaged, 1);
    CHECK_INT(core.ucache_on, 1);
    for (frame = 0; frame < 3; frame++)
    {
        collect_from = (ULONG) (cs.ptr - stream);
        n = 0;
        for (d = 0; d < 30; d++)
        {
            UcDraw(d, d * 250, 1500);
            for (i = 0; i < 96; i++)
                uc_all[n++] = uc_idx[d][i];
        }
        HostFlushStaged();
        CHECK(SameAsGl(GL_TRIANGLES, uc_all, n));
        Core_GpuIdle(&core);
    }
    collect_from = 0;
    CHECK_INT(vram_begins, 0);                  /* not one lock */
    CHECK_INT(core.stat_lock_draws, 90);
    CHECK_INT(core.stat_stream_wraps, 0);
    CHECK(core.stat_uc_hits > 0 && core.stat_uc_misses > 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    vram_now = NULL;
}

/* 2026-11-12, the fast create: the mirror is not zeroed (CoreEnv alloc_raw;
 * here HostAllocRaw fills it with 0xa5). Sizes that leave unwritten bytes
 * behind every entry -- 1501 vertices of 24 bytes (36024, rounded to 36032)
 * and 93 indices (47 dwords, the last one half padding; 188 bytes rounded to
 * 192) -- so the flush copies never-written bytes into video RAM; a draw
 * that read one would take index 0xa5a5, past every lock, and fail the
 * checker or the picture. MEASURED: skipping the last index dword's write
 * fails here (3 checks), with this pattern and with a zeroed mirror alike
 * (index 0 draws the wrong vertex). */
static UWORD uc_odd[30][93];

/* uc_idx's first 93 indices, the last one the lock's LAST vertex: the 24
 * bytes right before its block's unwritten tail are drawn too */
static void UcDrawOdd(ULONG d, ULONG first, ULONG count)
{
    ULONG i;

    for (i = 0; i < 92; i++)
        uc_odd[d][i] = uc_idx[d][i];
    uc_odd[d][92] = (UWORD) (first + count - 1);
    Core_LockArrays(&core, (LONG) first, (LONG) count);
    Core_DrawElements(&core, GL_TRIANGLES, 93, GL_UNSIGNED_SHORT, uc_odd[d]);
    Core_UnlockArrays(&core);
}

static void test_ucache_staged_tails(void)
{
    ULONG d;
    ULONG i;
    ULONG n;
    ULONG frame;

    UcSetup();
    memset(&vram[core.ucache_off / 4], 0x55, core.ucache_size);
    vram_now = vram;
    vram_begins = 0;
    Core_SetVram(&core, HostVramBegin, HostVramEnd, staging);
    CHECK_INT(core.ustaged, 1);
    CHECK_INT(core.ushadow[0], 0xa5a5a5a5UL);      /* the raw allocator, not a cleared one */
    for (frame = 0; frame < 3; frame++)
    {
        collect_from = (ULONG) (cs.ptr - stream);
        n = 0;
        for (d = 0; d < 30; d++)
        {
            UcDrawOdd(d, d * 250, 1501);
            for (i = 0; i < 93; i++)
                uc_all[n++] = uc_odd[d][i];
        }
        HostFlushStaged();
        CHECK(SameAsGl(GL_TRIANGLES, uc_all, n));
        Core_GpuIdle(&core);
    }
    collect_from = 0;
    CHECK_INT(vram_begins, 0);
    CHECK_INT(core.stat_lock_draws, 90);
    CHECK(core.stat_uc_hits > 0 && core.stat_uc_misses > 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    vram_now = NULL;
}

/* --- The upload cache grows and shrinks (ucgrow.c, 2026-11-14) ------------------ */

/* UG_NB blocks of UG_BV points, each from its own array (16-bit indices
 * reach 65,536 vertices: one lock each). Drawn in a cycle bigger than the
 * cache, every block misses on a key the cache dropped: capacity misses. */
#define UG_BV 16384
#define UG_NB 48
static float ug_pos[UG_NB][UG_BV * 3];
static UWORD ug_idx[UG_BV];
static UBYTE ug_tex[512 * 512 * 4];

static void UgBig(void)
{
    ULONG b, i;

    heap_gpu = BIG_GPU;
    heap_size = BIG_SIZE;
    Fresh(1);
    Core_UCacheTop(&core);              /* as the library's creators (rglread.c Born) */
    for (i = 0; i < UG_BV; i++)
        ug_idx[i] = (UWORD) i;
    for (b = 0; b < UG_NB; b++)
        for (i = 0; i < UG_BV; i++)
        {
            ug_pos[b][i * 3 + 0] = (float) (i % 128) / 128.0f - 0.5f;
            ug_pos[b][i * 3 + 1] = (float) (i / 128) / 128.0f - 0.5f;
            ug_pos[b][i * 3 + 2] = (float) b * 0.001f;
        }
    Core_Viewport(&core, 0, 0, W_, H_);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    /* positions alone are keyed by their address under the hint (array.c
     * Core_StaticKey), as Reflector's models are */
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
}

static void UgDefault(void)
{
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_DONT_CARE);
    raw_fail_from = 0;
    heap_gpu = TEX_GPU;
    heap_size = TEX_SIZE;
    check_from = 0;
    Fresh(1);
}

/* One frame of nb blocks (dyn: every key new, as GL_FASTEST's new
 * generation makes them -- GLQuake's new data in every frame),
 * checked, then the end of the frame (the GPU idle) as rgl.c has it. The
 * misses of the frame. */
static ULONG UgFrame(ULONG nb, ULONG dyn)
{
    struct R2ChkState st;
    ULONG b, m;
    int ok;

    Core_GpuIdle(&core);
    check_from = (ULONG) (cs.ptr - stream);
    m = core.stat_uc_misses;
    ok = 1;
    if (dyn)
    {
        Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_FASTEST);
        Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    }
    for (b = 0; b < nb; b++)
    {
        Core_VertexPointer(&core, 3, GL_FLOAT, 0, ug_pos[b]);
        Core_LockArrays(&core, 0, UG_BV);
        ok &= RfDraw(UG_BV, ug_idx);
        Core_UnlockArrays(&core);
    }
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK(ok && Checked(&st) == R2CE_OK);
    Core_GpuIdle(&core);
    Core_UCacheFrame(&core);
    return core.stat_uc_misses - m;
}

/* Blocks that make about 6 MB of re-drawn vertices, more than the 4 MB
 * the cache starts with */
static ULONG UgBlocks(void)
{
    ULONG w, nb;

    w = core.stat_uc_written;
    (void) UgFrame(1, 0);
    w = core.stat_uc_written - w;           /* a block and its index list */
    nb = (6UL << 20) / (w ? w : 1);
    return nb > UG_NB ? UG_NB : (nb < 2 ? 2 : nb);
}

static void test_ucache_grow(void)
{
    ULONG nb, f, m;
    LONG err;
    ULONG i, shr;

    UgBig();
    CHECK_INT(core.ucache_size, CORE_UCACHE_BYTES);         /* the fixed safe start */
    CHECK_INT(core.ucache_start, CORE_UCACHE_BYTES);
    CHECK_INT(core.uq_mask + 1, CORE_UQ);
    CHECK_INT(core.uslot_mask + 1, CORE_USLOTS);
    CHECK_INT(core.ucache_off, BIG_SIZE - CORE_UCACHE_BYTES);
    nb = UgBlocks();
    /* the first frame that draws more than 4 MB finds the ring full of its
     * own blocks, and the program has promised they stay: it grows there */
    (void) UgFrame(nb, 0);
    CHECK_INT(core.stat_uc_cap, 0);
    CHECK_INT(core.stat_uc_grows, 1);
    CHECK_INT(core.ucache_size, 2 * CORE_UCACHE_BYTES);
    CHECK_INT(core.ucache_max, 2 * CORE_UCACHE_BYTES);
    CHECK_INT(core.uq_mask + 1, 2 * CORE_UQ);
    CHECK_INT(core.uslot_mask + 1, 2 * CORE_USLOTS);
    CHECK_INT(core.ucache_off, BIG_SIZE - 2 * CORE_UCACHE_BYTES);
    /* nothing lost in the grow: only the block that found it full misses */
    m = UgFrame(nb, 0);
    CHECK_INT(m, 1);
    CHECK_INT(UgFrame(nb, 0), 0);
    CHECK_INT(UgFrame(nb, 0), 0);
    CHECK_INT(core.stat_uc_grows, 1);                       /* and no more */

    /* textures fill the heap: the first one without room makes the cache
     * give back half (8 to 4 MB) and gets its room */
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    err = GL_NO_ERROR;
    for (i = 10; i < 200 && err == GL_NO_ERROR && core.stat_uc_shrinks == 0; i++)
    {
        Core_BindTexture(&core, GL_TEXTURE_2D, i);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 512, 512, 0, GL_RGBA, GL_UNSIGNED_BYTE, ug_tex);
        err = Core_GetError(&core);
    }
    CHECK_INT(err, GL_NO_ERROR);            /* room after the shrink */
    CHECK_INT(core.stat_uc_shrinks, 1);
    CHECK_INT(core.ucache_size, CORE_UCACHE_BYTES);
    CHECK_INT(core.ug_calm, 300);
    Core_BindTexture(&core, GL_TEXTURE_2D, 0);
    (void) UgFrame(nb, 0);                  /* draws still clean, from the smaller cache */

    /* calm over (forced), the cycle thrashes again: it takes half of what
     * the textures left free below it; the next grow, for the rest of the
     * set, is refused */
    core.ug_calm = 0;
    m = core.heap.size - core.heap.used;
    for (f = 0; f < 12; f++)
        (void) UgFrame(nb, 0);
    CHECK_INT(core.stat_uc_grows, 2);
    CHECK_INT(core.stat_uc_refused, 1);
    CHECK_INT(core.ug_why, UG_HEAP);
    CHECK(core.ucache_size > CORE_UCACHE_BYTES && core.ucache_size < 2 * CORE_UCACHE_BYTES);
    CHECK(core.heap.size - core.heap.used >= m / 2);

    /* more textures: below the start now (2026-11-21, Zod Engine's black
     * floor): half, half again down to CORE_UCACHE_MIN, then off; every
     * texture that caused a shrink gets its room */
    shr = core.stat_uc_shrinks;
    for (; i < 200 && err == GL_NO_ERROR; i++)
    {
        Core_BindTexture(&core, GL_TEXTURE_2D, i);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 512, 512, 0, GL_RGBA, GL_UNSIGNED_BYTE, ug_tex);
        err = Core_GetError(&core);
        if (core.stat_uc_shrinks != shr)
        {
            CHECK_INT(err, GL_NO_ERROR);                    /* room after the shrink */
            shr = core.stat_uc_shrinks;
        }
    }
    CHECK_INT(err, GL_OUT_OF_MEMORY);       /* full only with the cache gone */
    CHECK_INT(core.stat_uc_shrinks, 5);     /* 8 -> 4 MB; 5.7 -> 2.8 -> 1.4 -> 1 MB -> off */
    CHECK_INT(core.ucache_on, 0);
    CHECK_INT(core.ucache_size, 0);
    CHECK(core.uq == NULL && core.uslot == NULL && core.ughost == NULL);
    CHECK_INT(Core_UCacheShrink(&core), 0); /* nothing more to give */
    Core_BindTexture(&core, GL_TEXTURE_2D, 0);
    (void) UgFrame(nb, 0);                  /* draws still clean, through the stream */
    core.ug_calm = 0;
    for (f = 0; f < 12; f++)
        (void) UgFrame(nb, 0);
    CHECK_INT(core.ucache_on, 0);           /* off stays off */
    CHECK_INT(core.stat_uc_grows, 2);
    UgDefault();
}

/* Zod Engine's round end (2026-11-21): a 16 MB heap, no locked arrays at
 * all (0 hits, 0 misses), textures filling it. Until then 4 MB stayed the
 * cache's and 584 allocations were refused; now the textures get all of
 * the heap but the stream. RadeonGLUploadCache=0 gives it at once,
 * RadeonGLUploadCache=n never. */
static ULONG UgFill(ULONG *shrinks)
{
    ULONG i;
    LONG err;

    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    err = GL_NO_ERROR;
    for (i = 10; i < 100 && err == GL_NO_ERROR; i++)
    {
        Core_BindTexture(&core, GL_TEXTURE_2D, i);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 512, 512, 0, GL_RGBA, GL_UNSIGNED_BYTE, ug_tex);
        err = Core_GetError(&core);
    }
    CHECK_INT(err, GL_OUT_OF_MEMORY);
    Core_BindTexture(&core, GL_TEXTURE_2D, 0);
    *shrinks = core.stat_uc_shrinks;
    return i - 11;                          /* the textures that fit */
}

static void test_ucache_yields(void)
{
    ULONG n, shr, tex;

    tex = 512UL * 512 * 4 + 512UL * 512 * 4 / 3 + 4096;     /* a mip chain, about */
    heap_gpu = BIG_GPU;
    heap_size = 16UL << 20;
    Fresh(1);
    Core_UCacheTop(&core);
    CHECK_INT(core.ucache_size, CORE_UCACHE_BYTES);
    n = UgFill(&shr);
    CHECK_INT(core.stat_uc_hits + core.stat_uc_misses, 0);
    CHECK_INT(shr, 3);                      /* 4 -> 2 -> 1 MB -> off */
    CHECK_INT(core.ucache_on, 0);
    CHECK(n * tex > (16UL << 20) - CORE_STREAM_BYTES - (2UL << 20));  /* 13.5 MB; 11.5 beside 4 MB */
    CHECK(core.heap.used > (16UL << 20) - CORE_STREAM_BYTES - tex);

    /* RadeonGLUploadCache=0: never used, so all of it at the first miss */
    heap_gpu = BIG_GPU;
    heap_size = 16UL << 20;
    Fresh(1);
    Core_UCacheTop(&core);
    core.no_ucache = 1;
    n = UgFill(&shr);
    CHECK_INT(shr, 1);
    CHECK_INT(core.ucache_on, 0);
    CHECK(core.heap.used > (16UL << 20) - CORE_STREAM_BYTES - tex);

    /* RadeonGLUploadCache=2: fixed, never given (the user's choice) */
    heap_gpu = BIG_GPU;
    heap_size = 16UL << 20;
    Fresh(1);
    Core_UCacheTop(&core);
    Core_UCacheFix(&core, 2UL << 20);
    n = UgFill(&shr);
    CHECK_INT(shr, 0);
    CHECK_INT(core.ucache_on, 1);
    CHECK_INT(core.ucache_size, 2UL << 20);
    UgDefault();
}

/* GLQuake's pattern: new bytes in every frame. Misses, but none on a key
 * the cache had: it never grows. */
static void test_ucache_nogrow(void)
{
    ULONG nb, f;

    UgBig();
    nb = UgBlocks();
    for (f = 0; f < 20; f++)
        (void) UgFrame(nb, 1);
    CHECK_INT(core.stat_uc_cap, 0);
    CHECK_INT(core.stat_uc_grows, 0);
    CHECK_INT(core.ucache_size, CORE_UCACHE_BYTES);
    UgDefault();
}

/* A grow refused by fast RAM (the tables): the old cache goes on working;
 * RadeonGLUploadCache=n fixes the size either way */
static void test_ucache_refused_fixed(void)
{
    ULONG nb, f, h;

    UgBig();
    nb = UgBlocks();
    raw_fail_from = (CORE_UQ * 2) * sizeof(struct CoreUEntry);  /* the 8 MB cache's entries */
    for (f = 0; f < 12; f++)
        (void) UgFrame(nb, 0);
    CHECK_INT(core.stat_uc_grows, 0);
    CHECK_INT(core.stat_uc_refused, 1);
    CHECK_INT(core.ug_why, UG_FASTRAM);
    CHECK_INT(core.ucache_size, CORE_UCACHE_BYTES);
    raw_fail_from = 0;
    /* the old cache still hits: a cycle that fits */
    h = core.stat_uc_hits;
    (void) UgFrame(2, 0);
    (void) UgFrame(2, 0);
    CHECK(core.stat_uc_hits > h);

    UgBig();
    Core_UCacheFix(&core, 2UL << 20);
    CHECK_INT(core.ucache_size, 2UL << 20);
    CHECK_INT(core.ucache_fixed, 1);
    CHECK_INT(core.ucache_start, 2UL << 20);
    CHECK_INT(core.ucache_max, 2UL << 20);
    CHECK_INT(core.heap.peak, core.heap.used);
    CHECK_INT(core.uq_mask + 1, CORE_UQ / 2);
    nb = UgBlocks();
    for (f = 0; f < 12; f++)
        (void) UgFrame(nb, 0);
    CHECK(core.stat_uc_cap > 0);
    CHECK_INT(core.stat_uc_grows, 0);
    CHECK_INT(core.ucache_size, 2UL << 20);
    UgBig();
    Core_UCacheFix(&core, 12UL << 20);      /* bigger than the start: allowed when fixed */
    CHECK_INT(core.ucache_size, 12UL << 20);
    CHECK_INT(core.uq_mask + 1, 8192);      /* a power of two, one per KB at most */
    nb = UgBlocks();
    (void) UgFrame(nb, 0);
    CHECK_INT(UgFrame(nb, 0), 0);           /* 6 MB fit */
    UgDefault();
}

/* Staged: the grow replaces the fast-RAM mirror too, and the next frames
 * draw what GL draws (the flush copies from the new mirror) */
static void test_ucache_grow_staged(void)
{
    ULONG d, i, n, frame, misses;
    ULONG *old;

    heap_gpu = BIG_GPU;
    heap_size = BIG_SIZE;
    UcSetup();
    vram_now = vram;
    Core_SetVram(&core, HostVramBegin, HostVramEnd, staging);
    Core_UCacheTop(&core);
    CHECK_INT(core.ustaged, 1);
    CHECK_INT(core.ucache_size, CORE_UCACHE_BYTES);
    old = core.ushadow;
    misses = 0;
    for (frame = 0; frame < 6; frame++)
    {
        if (frame == 3)
        {
            /* as if the frames before had sent much of it again */
            core.ug_again = CORE_UCACHE_BYTES;
            Core_UCacheFrame(&core);
            CHECK_INT(core.stat_uc_grows, 1);
            CHECK_INT(core.ucache_size, 2 * CORE_UCACHE_BYTES);
            CHECK(core.ushadow != NULL && core.ushadow != old);
            CHECK_INT((ULONG) ((size_t) core.ushadow & 15), 0);
            misses = core.stat_uc_misses;
        }
        collect_from = (ULONG) (cs.ptr - stream);
        n = 0;
        for (d = 0; d < 30; d++)
        {
            UcDraw(d, d * 250, 1500);
            for (i = 0; i < 96; i++)
                uc_all[n++] = uc_idx[d][i];
        }
        HostFlushStaged();
        CHECK(SameAsGl(GL_TRIANGLES, uc_all, n));
        Core_GpuIdle(&core);
    }
    collect_from = 0;
    CHECK_INT(core.stat_uc_misses, misses);     /* the entries came along */
    CHECK_INT(core.stat_stream_wraps, 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    vram_now = NULL;
    UgDefault();
}

/* --- The cache grows before the frames stall (2026-12-29) -------------------------
 *
 * GLBench's The Valley on the A4000D: 7 MB of static meshes drawn in a
 * frame, some twice, and a 4 MB cache that sent up to 14.5 MB a frame over
 * the bus for nine frames before it grew. These run such patterns and look
 * at two things. What was sent AGAIN (a static block that had been sent
 * before): no frame may send more than a quarter of what it draws. And the
 * bytes: every draw's vertices and indices, where its packets say they are,
 * read when the GPU may be reading them LAST -- at the next wait for it, or
 * at the frame's end -- so a block written over too early, or left behind
 * by a grow, a shrink or the staged copy, shows. */
#define UP_BV   4000            /* vertices of a static block: 64,000 bytes */
#define UP_SH   64              /* the next one starts so many further on: its own bytes */
#define UP_NB   560
#define UP_NX   1200            /* ... and its indices, one further on each */
#define UP_NV   300             /* vertices of a block of new data (a model): 7,200 bytes */
#define UP_ND   1024

static float up_pos[(UP_BV + UP_NB * UP_SH) * 3];
static ULONG up_want[(UP_BV + UP_NB * UP_SH) * 4];
static UWORD up_ix[UP_NX + UP_NB + 1];
static ULONG up_mod[UP_NV * 6];         /* x y z, argb, s t */
static UBYTE up_seen[UP_NB];
static ULONG up_infr[UP_NB];            /* the frame + 1 it was last drawn in */
static struct { ULONG v, i, block, id; } up_draw[UP_ND];
static ULONG up_n;
static ULONG up_from;                   /* checked up to here */
static struct R2ChkState up_st;
static ULONG up_bad_bytes, up_bad_packets, up_disorder;     /* all to stay 0 */
static ULONG up_id, up_frame;
static ULONG up_set, up_again;          /* this frame: bytes of its distinct blocks, sent again */
static ULONG up_stalls, up_worst, up_total;     /* frames over a quarter, the worst, all */

static void UpModel(ULONG id, ULONG *m)
{
    ULONG i;
    float f;

    for (i = 0; i < UP_NV; i++, m += 6)
    {
        f = (float) (i % 17) * 0.05f;           memcpy(&m[0], &f, 4);
        f = (float) (i % 23) * 0.04f;           memcpy(&m[1], &f, 4);
        f = (float) (id * 512 + i) * 0.001f;    memcpy(&m[2], &f, 4);
        ((UBYTE *) &m[3])[0] = 255;
        ((UBYTE *) &m[3])[1] = (UBYTE) id;
        ((UBYTE *) &m[3])[2] = (UBYTE) (id >> 8);
        ((UBYTE *) &m[3])[3] = (UBYTE) i;
        f = (float) i;                          memcpy(&m[4], &f, 4);
        f = (float) id;                         memcpy(&m[5], &f, 4);
    }
}

/* Everything emitted has been drawn now, the last draw not before now */
static void UpCheck(void)
{
    static ULONG m[UP_NV * 6];
    struct R2ChkCfg cfg;
    struct R2ChkError err;
    const ULONG *v;
    const UBYTE *b;
    ULONG d, k, col;
    int ok;

    if (core.ustaged)
        HostFlushStaged();
    Cfg(&cfg);
    if (R2Chk_Run(&cfg, &up_st, stream + up_from, (ULONG) (cs.ptr - stream) - up_from, cs.swap, up_from, &err)
        != R2CE_OK)
        up_bad_packets++;
    up_from = (ULONG) (cs.ptr - stream);
    for (d = 0; d < up_n; d++)
    {
        ok = up_draw[d].v >= heap_gpu && up_draw[d].i >= heap_gpu
          && up_draw[d].v - heap_gpu < heap_size && up_draw[d].i - heap_gpu < heap_size;
        if (ok)
        {
            v = &vram[(up_draw[d].v - heap_gpu) / 4];
            if (up_draw[d].block != 0)
                ok = memcmp(v, up_want + (up_draw[d].block - 1) * UP_SH * 4, UP_BV * 16) == 0;
            else
            {
                UpModel(up_draw[d].id, m);
                for (k = 0; k < UP_NV * 6; k++)
                {
                    b = (const UBYTE *) &m[k];
                    col = ((ULONG) b[1] << 24) | ((ULONG) b[2] << 16) | ((ULONG) b[3] << 8) | b[0];
                    if (v[k] != (k % 6 == 3 ? col : R2_OUT(&cs, m[k])))
                        ok = 0;
                }
            }
            v = &vram[(up_draw[d].i - heap_gpu) / 4];
            col = up_draw[d].block;             /* its first index in up_ix */
            for (k = 0; k < (up_draw[d].block != 0 ? UP_NX : UP_NV) / 2; k++)
                if (v[k] != R2_OUT(&cs, ((ULONG) up_ix[col + k * 2 + 1] << 16) | up_ix[col + k * 2]))
                    ok = 0;
        }
        if (!ok)
            up_bad_bytes++;
    }
    up_n = 0;
}

static void UpStart(ULONG heap, ULONG staged)
{
    static UBYTE texel[2 * 2 * 4];
    ULONG i;
    float f;

    heap_gpu = BIG_GPU;
    heap_size = heap;
    idle_hook = NULL;
    Fresh(1);
    if (up_want[3] == 0)
        for (i = 0; i < UP_BV + UP_NB * UP_SH; i++)
        {
            f = up_pos[i * 3 + 0] = (float) (i % 101) * 0.01f - 0.5f;
            up_want[i * 4 + 0] = R2_OUT(&cs, R2Cs_FloatBits(f));
            f = up_pos[i * 3 + 1] = (float) (i % 89) * 0.01f - 0.5f;
            up_want[i * 4 + 1] = R2_OUT(&cs, R2Cs_FloatBits(f));
            f = up_pos[i * 3 + 2] = (float) i * 0.0001f;
            up_want[i * 4 + 2] = R2_OUT(&cs, R2Cs_FloatBits(f));
            up_want[i * 4 + 3] = 0xffffffffUL;
        }
    for (i = 0; i < UP_NX + UP_NB + 1; i++)
        up_ix[i] = (UWORD) ((i * i) % UP_NV);
    memset(vram, 0x55, heap_size);
    vram_now = vram;
    if (staged)
        Core_SetVram(&core, HostVramBegin, HostVramEnd, staging);
    Core_UCacheTop(&core);
    Core_Viewport(&core, 0, 0, W_, H_);
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_ColorPointer(&core, 4, MGL_UBYTE_ARGB, 24, up_mod + 3);
    Core_TexCoordPointer(&core, 2, GL_FLOAT, 24, up_mod + 4);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    memset(up_seen, 0, sizeof(up_seen));
    memset(up_infr, 0, sizeof(up_infr));
    R2Chk_Reset(&up_st);
    up_n = up_from = up_frame = up_id = 0;
    up_set = up_again = up_stalls = up_worst = up_total = 0;
    idle_hook = UpCheck;
}

static void UpEnd(void)
{
    idle_hook = NULL;
    vram_now = NULL;
    CHECK_INT(up_bad_bytes, 0);
    CHECK_INT(up_bad_packets, 0);
    CHECK_INT(up_disorder, 0);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    up_bad_bytes = up_bad_packets = up_disorder = 0;
    UgDefault();
}

/* The packets of the draw just made: LOAD_VBPNTR for one array, then
 * R2E_DrawIndexed's eight dwords */
static void UpNote(ULONG block, ULONG id)
{
    const ULONG *p;

    p = cs.ptr - 12;
    if (up_n == UP_ND || p < stream || p[0] != R2_OUT(&cs, R2_PKT3(R2_OP_3D_LOAD_VBPNTR, 2))
        || p[8] != R2_OUT(&cs, R2_PKT3(R2_OP_INDX_BUFFER, 2)))
    {
        up_bad_packets++;
        return;
    }
    up_draw[up_n].v = R2_OUT(&cs, p[3]);
    up_draw[up_n].i = R2_OUT(&cs, p[10]);
    up_draw[up_n].block = block;
    up_draw[up_n].id = id;
    up_n++;
}

static void UpStatic(ULONG b)
{
    ULONG w;

    w = core.stat_stream_bytes;
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, up_pos + b * UP_SH * 3);
    Core_LockArrays(&core, 0, UP_BV);
    Core_DrawElements(&core, GL_TRIANGLES, UP_NX, GL_UNSIGNED_SHORT, up_ix + b + 1);
    Core_UnlockArrays(&core);
    UpNote(b + 1, 0);
    w = core.stat_stream_bytes - w;
    if (up_infr[b] != up_frame + 1)
        up_set += UP_BV * 16;
    up_infr[b] = up_frame + 1;
    if (up_seen[b])
        up_again += w;
    up_seen[b] = 1;
}

/* A block no frame had before, keyed by its bytes (GLQuake's models) */
static void UpNew(void)
{
    UpModel(++up_id, up_mod);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_DONT_CARE);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_VertexPointer(&core, 3, GL_FLOAT, 24, up_mod);
    Core_LockArrays(&core, 0, UP_NV);
    Core_DrawElements(&core, GL_TRIANGLES, UP_NV, GL_UNSIGNED_SHORT, up_ix);
    Core_UnlockArrays(&core);
    UpNote(0, up_id);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 0);
    Core_EnableClientState(&core, GL_COLOR_ARRAY, 0);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
}

/* The frame's end as the library has it: the flush, the GPU idle, the cache */
static void UpFrame(void)
{
    UpCheck();
    if (!UcRingOrdered())
        up_disorder++;
    cs.ptr = stream;                    /* the back end took it */
    up_from = 0;
    Core_GpuIdle(&core);
    Core_UCacheFrame(&core);
    if (!UcRingOrdered())
        up_disorder++;
    if (up_again * 4 > up_set)
        up_stalls++;
    if (up_again > up_worst)
        up_worst = up_again;
    up_total += up_again;
    up_set = up_again = 0;
    up_frame++;
}

/* The program's promise does not count (as if buffers were loaded between
 * all frames): only what is sent again does */
static void UpFrameNoWord(void)
{
    UpFrame();
    core.ug_gen = ~core.static_gen;
}

/* 512 x 512 x 32 bit textures from name first on: 1.33 MB each, room for
 * their mipmaps included */
static ULONG UpTextures(ULONG first, ULONG n)
{
    ULONG i;

    for (i = 0; i < n; i++)
    {
        Core_BindTexture(&core, GL_TEXTURE_2D, first + i);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 512, 512, 0, GL_RGBA, GL_UNSIGNED_BYTE, ug_tex);
    }
    Core_BindTexture(&core, GL_TEXTURE_2D, 1);
    return Core_GetError(&core);
}

/* Blocks for kb KB of vertices and indices (64,000 + 2,400 bytes each) */
#define UP_KB(kb) ((ULONG) (kb) * 1024 / 66432)

/* A set that comes into view bit by bit, from half of it on, with a few new
 * blocks in every frame: below and above each size (a ring over 80% full
 * of blocks in use, with new ones coming, may have no piece left long enough) */
static void test_ucache_comes_in(void)
{
    static const struct { ULONG kb, grows, mb; } set[] = {
        { 3200, 0, 4 }, { 4300, 1, 8 }, { 7300, 1, 8 }, { 8500, 2, 16 }, { 15000, 2, 16 }, { 17000, 3, 0 }
    };
    ULONG k, f, b, up, nb, word, staged;

    for (word = 0; word < 2; word++)
        for (k = 0; k < sizeof(set) / sizeof(set[0]); k++)
        {
            staged = (word && k >= 1 && k <= 3);
            UpStart(32UL << 20, staged);
            nb = UP_KB(set[k].kb);
            for (f = 0; f < 50; f++)
            {
                up = nb / 2 + nb * f / 60;
                if (up > nb)
                    up = nb;
                UpNew();
                for (b = 0; b < up; b++)
                    UpStatic(b);
                UpNew();
                UpNew();
                if (word)
                    UpFrame();
                else
                    UpFrameNoWord();
            }
            CHECK_INT(core.stat_uc_grows, set[k].grows);
            CHECK(set[k].mb == 0 || core.ucache_size == set[k].mb << 20);
            CHECK_INT(core.stat_uc_refused, 0);
            CHECK_INT(core.stat_uc_shrinks, 0);
            CHECK_INT(up_stalls, 0);
            /* the block that found the ring full is all that goes twice */
            if (word)
                CHECK(up_total <= set[k].grows * 70000UL);
            CHECK_INT(core.ucache_off + core.ucache_size, core.heap.size);
            UpEnd();
        }
}

/* The Valley: 118 blocks (7.5 MB) in all; 110 in view as the ride begins,
 * 75 at its lake, every other one drawn a second time (the mirror); step:
 * the ride's speed. Until 2026-12-29 eight frames or more sent nearly all
 * of it again; at twice the speed the cache never grew. */
static void UpValley(ULONG step, ULONG word, ULONG frames)
{
    ULONG f, b, t, n, lo;

    for (f = 0; f < frames; f++)
    {
        t = f * step % 24;
        t = (t < 12) ? t : 24 - t;              /* 0 .. 12 .. 0 */
        n = 110 - t * 3;
        lo = t * 2 / 3;
        for (b = 0; b < n; b += 2)              /* the mirror's pass */
            UpStatic((lo + b) % 118);
        for (b = 0; b < n; b++)
            UpStatic((lo + b) % 118);
        UpNew();
        if (word)
            UpFrame();
        else
            UpFrameNoWord();
    }
}

static void test_ucache_valley(void)
{
    ULONG step, word;

    for (step = 1; step <= 2; step++)
        for (word = 0; word < 2; word++)
        {
            UpStart(30UL << 20, 0);
            CHECK_INT(UpTextures(10, 2), GL_NO_ERROR);
            UpValley(step, word, 30);
            CHECK_INT(core.stat_uc_grows, 1);
            CHECK_INT(core.ucache_size, 8UL << 20);
            CHECK_INT(up_stalls, 0);
            CHECK_INT(core.stat_uc_refused, 0);
            UpEnd();
        }
    /* a 16 MB heap has room for the 7.5 MB too, beside 4 MB of textures */
    UpStart(16UL << 20, 0);
    CHECK_INT(UpTextures(10, 3), GL_NO_ERROR);
    UpValley(1, 1, 30);
    CHECK(core.ucache_size > 15UL << 19);
    CHECK_INT(up_stalls, 0);
    UpEnd();
    /* staged, and memory in which the GPU may still write (a depth buffer
     * given back in this epoch): not before the frame's end */
    UpStart(30UL << 20, 1);
    core.ug_busy = core.epoch;
    UpValley(1, 1, 1);
    CHECK(core.stat_stream_wraps > 0);
    UpValley(1, 1, 30);
    CHECK_INT(core.ucache_size, 8UL << 20);
    CHECK(up_stalls <= 1);
    CHECK_INT(core.udirty_all, 0);
    UpEnd();
}

/* GLQuake: 7 MB of a world passed through, 14 blocks of it in view, 30
 * models new in every frame. And 5.6 MB new in every frame. Neither grows. */
static void test_ucache_quake(void)
{
    ULONG f, b;

    UpStart(16UL << 20, 0);
    CHECK_INT(UpTextures(10, 4), GL_NO_ERROR);
    for (f = 0; f < 800; f++)
    {
        for (b = 0; b < 14; b++)
            UpStatic((f / 8 + b) % 110);
        for (b = 0; b < 30; b++)
            UpNew();
        UpFrame();
    }
    CHECK_INT(core.stat_uc_grows, 0);
    CHECK_INT(core.stat_uc_refused, 0);
    CHECK_INT(core.ucache_size, CORE_UCACHE_BYTES);
    CHECK_INT(up_stalls, 0);
    CHECK(core.stat_uc_written > 800UL * 30 * UP_NV * 24);      /* the models went into it */
    UpEnd();

    UpStart(16UL << 20, 0);
    for (f = 0; f < 30; f++)
    {
        for (b = 0; b < 750; b++)
            UpNew();
        UpFrame();
    }
    CHECK(core.stat_uc_written > 100UL << 20);
    CHECK_INT(core.stat_uc_cap, 0);
    CHECK_INT(core.stat_uc_grows, 0);
    UpEnd();
}

/* The heap's room decides. Half of what is free below the cache at most:
 * with 4.8 MB free it takes 2.4; what is left stays for textures, and a
 * second try is refused and leaves it calm. Too little room: refused. */
static void test_ucache_full_heap(void)
{
    ULONG f, b, sent;

    UpStart(16UL << 20, 0);
    CHECK_INT(UpTextures(10, 5), GL_NO_ERROR);          /* 0.5 + 6.7 + 4 of 16 */
    for (f = 0; f < 20; f++)
    {
        for (b = 0; b < UP_KB(7700); b++)
            UpStatic(b);
        UpFrame();
    }
    CHECK_INT(core.stat_uc_grows, 1);
    CHECK(core.ucache_size > 6UL << 20 && core.ucache_size < 7UL << 20);
    CHECK_INT(core.ucache_size & 0xffff, 0);
    CHECK_INT(core.stat_uc_refused, 1);
    CHECK_INT(core.ug_why, UG_HEAP);
    CHECK_INT(core.heap.fails, 1);                      /* rglread.c VramRefused's sum */
    CHECK(core.ug_calm >= 280);
    CHECK(core.heap.size - core.heap.used >= 2UL << 20);
    CHECK_INT(UpTextures(30, 1), GL_NO_ERROR);          /* there is room for it */
    CHECK_INT(core.stat_uc_shrinks, 0);
    UpEnd();

    UpStart(16UL << 20, 0);
    CHECK_INT(UpTextures(10, 8), GL_NO_ERROR);          /* 0.8 left */
    for (f = 0; f < 20; f++)
    {
        for (b = 0; b < UP_KB(5000); b++)
            UpStatic(b);
        UpFrame();
    }
    CHECK_INT(core.stat_uc_grows, 0);
    CHECK_INT(core.stat_uc_refused, 1);
    CHECK_INT(core.ucache_size, CORE_UCACHE_BYTES);
    UpEnd();

    /* RadeonGLUploadCache=n: that size and no other */
    for (sent = 2; sent <= 12; sent += 5)
    {
        UpStart(16UL << 20, sent == 7);
        Core_UCacheFix(&core, sent << 20);
        CHECK_INT(core.ucache_size, sent << 20);
        CHECK_INT(core.ucache_off + core.ucache_size, core.heap.size);
        CHECK_INT(core.heap.used, core.stream_size + (sent << 20) + 96);    /* the 2 x 2 texture */
        for (f = 0; f < 6; f++)
        {
            for (b = 0; b < UP_KB(sent * 1024 * 5 / 4); b++)
                UpStatic(b);
            UpFrame();
        }
        CHECK(core.stat_uc_cap > 0);
        CHECK_INT(core.stat_uc_grows + core.stat_uc_refused + core.stat_uc_shrinks, 0);
        CHECK_INT(core.ucache_size, sent << 20);
        UpEnd();
    }
}

/* Textures in the middle: they get their room, the cache keeps the half it
 * can, and grows again only after the calm. staged: the mirror, too. */
static void test_ucache_textures(void)
{
    ULONG f, b, staged, hits, off, size;

    for (staged = 0; staged < 2; staged++)
    {
        UpStart(16UL << 20, staged);
        for (f = 0; f < 4; f++)
        {
            for (b = 0; b < UP_KB(6000); b++)
                UpStatic(b);
            UpFrame();
        }
        CHECK_INT(core.ucache_size, 8UL << 20);
        off = core.ucache_off;
        CHECK_INT(UpTextures(10, 6), GL_NO_ERROR);      /* 7.5 MB were free */
        CHECK_INT(core.stat_uc_shrinks, 1);
        CHECK_INT(core.ucache_size, 4UL << 20);
        CHECK_INT(core.ucache_off, off + (4UL << 20));
        CHECK(core.uq_n > 0);                           /* the upper half is still there */
        CHECK_INT(core.ug_calm, 300);
        hits = core.stat_uc_hits;
        up_seen[0] = up_seen[1] = 1;
        for (b = 0; b < UP_KB(6000); b++)
            UpStatic(b);
        UpFrame();
        CHECK(core.stat_uc_hits > hits);
        /* a set that fits again, long enough for the calm to pass; then the
         * big one: 3.5 MB are free, 1.7 of them for the cache */
        for (f = 0; f < 200; f++)
        {
            for (b = 0; b < (f < 100 ? UP_KB(6000) : 20); b += (f < 100 ? 9 : 1))
                UpStatic(b);
            UpFrame();
        }
        CHECK_INT(core.stat_uc_grows, 1);
        for (f = 0; f < 90; f++)
        {
            for (b = 0; b < 20; b++)
                UpStatic(b);
            UpFrame();
        }
        for (f = 0; f < 5; f++)                         /* still calm */
        {
            for (b = 0; b < UP_KB(5000); b++)
                UpStatic(b);
            UpFrame();
        }
        CHECK(core.ug_calm > 0);
        CHECK_INT(core.stat_uc_grows, 1);
        for (f = 0; f < 6; f++)
        {
            for (b = 0; b < UP_KB(5000); b++)
                UpStatic(b);
            UpFrame();
        }
        CHECK_INT(core.stat_uc_grows, 2);
        CHECK(core.ucache_size > 5UL << 20 && core.ucache_size < 6UL << 20);
        /* all of it to textures in the end, and the draws are still right */
        for (f = 0; f < 12 && core.ucache_on; f++)
        {
            size = core.ucache_size;
            CHECK_INT(UpTextures(20 + f, 1), GL_NO_ERROR);
            CHECK(core.ucache_size <= size);
            for (b = 0; b < 30; b++)
                UpStatic(b);
            UpFrame();
        }
        CHECK_INT(core.ucache_on, 0);
        UpEnd();
    }
}

/* S3TC blocks and a cube map in a full heap: the cache makes room for them
 * as it does for any texture (until 2026-12-29 GL_OUT_OF_MEMORY) */
static void test_ucache_other_textures(void)
{
    ULONG kind, b, f;

    for (kind = 0; kind < 2; kind++)
    {
        UpStart(16UL << 20, 0);
        for (b = 0; b < 50; b++)
            UpStatic(b);
        UpFrame();
        CHECK_INT(UpTextures(10, 8), GL_NO_ERROR);              /* 0.8 MB left */
        CHECK_INT(core.stat_uc_shrinks, 0);
        if (kind == 0)
        {
            Core_BindTexture(&core, GL_TEXTURE_2D, 40);         /* 1.33 MB with its levels */
            Core31_CompressedTexImage2D(&core, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 1024, 1024,
                                        0, 1L << 20, ug_tex);
            Core_BindTexture(&core, GL_TEXTURE_2D, 1);
        }
        else
        {
            Core_BindTexture(&core, GL_TEXTURE_CUBE_MAP, 40);   /* 2 MB */
            for (f = 0; f < 6; f++)
                Core_TexImage2DX(&core, GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, GL_RGBA8, 256, 256, 0,
                                 GL_RGBA, GL_UNSIGNED_BYTE, ug_tex);
        }
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        CHECK(core.tex[40] != NULL && core.tex[40]->gpu != 0);
        CHECK_INT(core.stat_uc_shrinks, 1);
        CHECK_INT(core.ucache_size, 2UL << 20);
        for (b = 0; b < 50; b++)
            UpStatic(b);
        UpFrame();
        UpEnd();
    }
}

/* A resize in the middle of things: the ring half round, and the staged
 * copy with ranges still to do -- as many as it can note, the last two out of
 * order, or all of the cache */
static void test_ucache_midway(void)
{
    ULONG way, b, i, bad;

    for (way = 0; way < 4; way++)
    {
        UpStart(16UL << 20, 1);
        memset(core.ushadow, 0x55, core.ucache_size);   /* the ring's end that no block fits in */
        for (b = 0; b < 60; b++)
            UpStatic(b);
        UpFrame();
        core.ug_calm = 10;                      /* no grow of its own */
        for (b = 100; b < 140; b++)             /* 2.6 MB: over the oldest */
            UpStatic(b);
        UpFrame();
        CHECK_INT(core.stat_uc_grows, 0);
        CHECK(core.ucache_pos > 2UL << 20 && core.ucache_pos < 3UL << 20);
        if (way != 0)
        {
            /* new bytes in the mirror, not yet copied */
            for (i = 0; i < CORE_UDIRTY; i++)
            {
                core.udirty_off[i] = 65536 + i * 131072 - (i == CORE_UDIRTY - 1 ? 180000 & ~31UL : 0);
                core.udirty_len[i] = 4096;
                for (b = 0; b < 1024; b++)
                    core.ushadow[core.udirty_off[i] / 4 + b] ^= 0x01010101UL * (i + 1);
            }
            core.udirty_n = CORE_UDIRTY;
            if (way == 2)
            {
                core.udirty_n = 5;              /* (of no meaning then) */
                core.udirty_all = 1;
            }
        }
        if (way == 3)
            CHECK_INT(Core_UCacheShrink(&core), 1);     /* the host's idle copies it first */
        else
        {
            core.ug_calm = 0;
            core.ug_again = core.ucache_size;
            core.ug_busy = core.epoch;      /* the GPU may still write below it: not now */
            CHECK_INT(Core_UGrow(&core, 0), 0);
            CHECK_INT(core.stat_uc_refused, 0);
            core.ug_busy = core.epoch - 1;
            CHECK_INT(Core_UGrow(&core, 0), 1);
            CHECK_INT(core.ucache_size, 8UL << 20);
            CHECK_INT(core.ucache_pos, 0);
            CHECK_INT(core.udirty_all, 0);
            CHECK(core.udirty_n < CORE_UDIRTY);
        }
        CHECK(UcRingOrdered());
        if (way == 0)
        {
            CHECK_INT(Core_UCacheShrink(&core), 1);     /* and back: the old size, the same bytes */
            CHECK(UcRingOrdered());
        }
        HostFlushStaged();
        bad = 0;
        /* (a grow's new half: written by nobody yet) */
        for (i = (way == 1 || way == 2) ? core.ucache_size / 8 : 0; i < core.ucache_size / 4; i++)
            if (vram[core.ucache_off / 4 + i] != core.ushadow[i])
                bad++;
        CHECK_INT(bad, 0);
        CHECK_INT(core.udirty_n, 0);
        if (way != 0)
            up_n = 0;
        else
            for (b = 100; b < 140; b++)
                UpStatic(b);
        UpFrame();
        UpEnd();
    }
    /* the ring's position in the half that stays */
    UpStart(16UL << 20, 0);
    core.ug_calm = 10;
    for (b = 0; b < 60; b++)
        UpStatic(b);
    UpFrame();
    for (b = 100; b < 140; b++)
        UpStatic(b);
    UpFrame();
    i = core.ucache_pos;
    b = core.uq_n;
    CHECK(i > 2UL << 20);
    CHECK_INT(Core_UCacheShrink(&core), 1);
    CHECK_INT(core.ucache_pos, i - (2UL << 20));
    CHECK(UcRingOrdered());
    CHECK(core.uq_n > b / 3 && core.uq_n < b * 2 / 3);
    for (b = 110; b < 140; b++)
        UpStatic(b);
    UpFrame();
    UpEnd();
}

/* The staged copy has all its ranges in use, and a block goes to the mirror
 * (until 2027-01-01 a block that ended inside the last range made that range
 * END there, and what was behind it never reached video RAM). Where the
 * block lies, and what the last range -- from 1 MB on, 2 MB long -- has to be
 * then; before its start: all of the cache. */
static void test_udirty_full(void)
{
    static const struct { ULONG pos, len, all; } at[] = {
        { 0x200000UL, 0x200000UL, 0 },              /* in a gap inside it */
        { 0x100000UL, 0x200000UL, 0 },              /* at its start */
        { 0x300000UL - 66400, 0x200000UL, 0 },      /* ends where it ends */
        { 0x300000UL - 32768, 0x200000UL - 32768 + 66400, 0 },
        { 0x300000UL, 0x200000UL + 66400, 0 },      /* goes on from its end */
        { 0x310000UL, 0x210000UL + 66400, 0 },
        { 0x0e0000UL, 0x200000UL, 1 }               /* before it */
    };
    ULONG k, i, b, bad;

    for (k = 0; k < sizeof(at) / sizeof(at[0]); k++)
    {
        UpStart(16UL << 20, 1);
        memset(core.ushadow, 0x55, core.ucache_size);
        UpStatic(0);
        UpFrame();
        CHECK_INT(core.udirty_n, 0);
        for (i = 0; i < CORE_UDIRTY; i++)           /* new bytes in the mirror, not yet copied */
        {
            core.udirty_off[i] = (i == CORE_UDIRTY - 1) ? 0x100000UL : 0x20000UL + i * 0x4000UL;
            core.udirty_len[i] = (i == CORE_UDIRTY - 1) ? 0x200000UL : 0x1000UL;
            for (b = 0; b < core.udirty_len[i] / 4; b++)
                core.ushadow[core.udirty_off[i] / 4 + b] ^= 0x01010101UL * (i + 1);
        }
        core.udirty_n = CORE_UDIRTY;
        core.ucache_pos = at[k].pos;
        UpStatic(1);
        CHECK_INT(core.ucache_pos, at[k].pos + 66400);
        CHECK_INT(core.udirty_n, CORE_UDIRTY);
        CHECK_INT(core.udirty_all, at[k].all);
        CHECK_INT(core.udirty_off[CORE_UDIRTY - 1], 0x100000UL);
        CHECK_INT(core.udirty_len[CORE_UDIRTY - 1], at[k].len);
        UpFrame();
        bad = 0;
        for (i = 0; i < core.ucache_size / 4; i++)
            if (vram[core.ucache_off / 4 + i] != core.ushadow[i])
                bad++;
        CHECK_INT(bad, 0);
        UpEnd();
    }
}

/* The same by itself: 36 MB of static blocks in every frame, far more than a
 * 16 MB heap's cache can grow to hold. The ring goes round within one flush,
 * over what the frame has drawn already, and finds gaps in the last range.
 * UpFrame draws what was written from video RAM. */
static void test_udirty_round(void)
{
    ULONG f, b, full;

    full = 0;
    UpStart(16UL << 20, 1);
    for (f = 0; f < 12; f++)
    {
        for (b = 0; b < UP_KB(36000); b++)
        {
            UpStatic(b);
            full += (core.udirty_n == CORE_UDIRTY);
        }
        UpFrame();
    }
    CHECK(full != 0);
    CHECK_INT(core.ucache_size, 12255232UL);
    UpEnd();
}

/* What the mirror is for, as a property: after every flush each entry of the
 * cache has the same bytes in video RAM as in the mirror. Blocks of many
 * sizes, more and less than the cache holds in a frame, flushes in the middle
 * of one, grows, shrinks for textures, and a size that is fixed. */
static ULONG um_bad, um_checks, um_full;

static void UmCheck(void)
{
    const struct CoreUEntry *e;
    ULONG i;

    um_checks++;
    um_full += (core.udirty_n == CORE_UDIRTY);
    HostFlushStaged();
    for (i = 0; core.ucache_on && i < core.uq_n; i++)
    {
        e = &core.uq[(core.uq_head + i) & core.uq_mask];
        if (memcmp(&vram[(core.ucache_off + e->pos) / 4], core.ushadow + e->pos / 4, e->bytes) != 0)
            um_bad++;
    }
}

static ULONG um_rnd;
static ULONG UmRnd(ULONG n)
{
    um_rnd = (um_rnd * 1103515245UL + 12345UL) & 0xffffffffUL;
    return (um_rnd >> 8) % n;
}

/* block b, of a size of its own: 300 to 4000 vertices, 4.8 to 64 KB */
static void UmDraw(ULONG b)
{
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, up_pos + b * UP_SH * 3);
    Core_LockArrays(&core, 0, (LONG) (UP_NV + (b * 2654435761UL >> 7) % (UP_BV - UP_NV + 1)));
    Core_DrawElements(&core, GL_TRIANGLES, 300 + (LONG) (b % 97) * 6, GL_UNSIGNED_SHORT, up_ix + b % 31);
    Core_UnlockArrays(&core);
}

static void test_ucache_mirror(void)
{
    ULONG run, f, d, at, n, tex;

    um_bad = um_checks = um_full = 0;
    for (run = 0; run < 24; run++)
    {
        um_rnd = run * 7919 + 1;
        UpStart(((run & 1) ? 30UL : 16UL) << 20, 1);
        idle_hook = UmCheck;
        if (run % 3 == 2)
            Core_UCacheFix(&core, (4UL + run / 3) << 20);
        at = 0;
        tex = 0;
        for (f = 0; f < 24; f++)
        {
            /* some of the last frames' blocks, here and there: they stay, and
             * what is new goes into the gaps between them -- up to more than
             * the whole cache in one flush */
            n = UmRnd(3) ? UmRnd(90) : 0;
            for (d = 0; d < n; d++)
                UmDraw((at + UP_NB - UmRnd(200)) % UP_NB);
            n = 20 + UmRnd(UP_NB);
            for (d = 0; d < n; d++)
            {
                UmDraw((at + d) % UP_NB);
                if (UmRnd(700) == 0)
                    UmCheck();                      /* the command buffer full: a flush, no wait */
            }
            at = (at + n) % UP_NB;
            if (run % 3 == 1 && UmRnd(6) == 0)
            {
                (void) UpTextures(10 + tex % 12, 2);    /* room from the cache */
                tex += 2;
            }
            UmCheck();
            CHECK(UcRingOrdered());
            cs.ptr = stream;
            Core_GpuIdle(&core);
            core.ug_calm = UmRnd(2) ? 0 : core.ug_calm;
            Core_UCacheFrame(&core);
        }
        up_n = up_from = 0;
        idle_hook = NULL;
        vram_now = NULL;
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        UgDefault();
    }
    printf("  the cache's mirror: %lu flushes, %lu with all the ranges in use\n", (unsigned long) um_checks,
           (unsigned long) um_full);
    CHECK_INT(um_bad, 0);
    CHECK(um_full > 20);                    /* all the ranges were in use often enough */
}

/* A shrink with no fast RAM for two mirrors at a time: an empty cache, not
 * a wrong one; none for one: off */
static void test_ucache_less_poor(void)
{
    ULONG b, round;

    for (round = 0; round < 2; round++)
    {
        UpStart(16UL << 20, 1);
        for (b = 0; b < 50; b++)
            UpStatic(b);
        UpFrame();
        raw_fail_once = round ? 0 : 1;
        raw_fail_from = round ? (2UL << 20) : 0;
        CHECK_INT(Core_UCacheShrink(&core), 1);
        raw_fail_once = 0;
        raw_fail_from = 0;
        CHECK_INT(core.ucache_on, round ? 0 : 1);
        CHECK_INT(core.uq_n, 0);
        CHECK_INT(core.ucache_size, round ? 0 : 2UL << 20);
        for (b = 0; b < 50; b++)
            UpStatic(b);
        UpFrame();
        UpEnd();
    }
}

/* Two contexts, a heap each: one grows, the other does not notice */
static void test_ucache_two_contexts(void)
{
    static struct Core other;
    static struct R2Cs other_cs;
    static ULONG other_stream[200000];
    static ULONG other_vram[(8UL << 20) / 4];
    struct CoreTarget t;
    struct CoreEnv e;
    ULONG f, b;

    memset(&other, 0, sizeof(other));
    R2Cs_InitBuffer(&other_cs, other_stream, sizeof(other_stream) / 4, 1);
    Target(&t);
    Env(&e);
    e.wait_idle = NULL;
    CHECK_INT(Core_Init(&other, &other_cs, &e, &t, 0x08000000UL, other_vram, 8UL << 20), GL_NO_ERROR);
    Core_UCacheTop(&other);
    CHECK_INT(other.ucache_off, 4UL << 20);
    Core_EnableClientState(&other, GL_VERTEX_ARRAY, 1);
    Core_Hint(&other, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    UpStart(32UL << 20, 0);
    for (f = 0; f < 6; f++)
    {
        for (b = 0; b < 100; b++)
        {
            UpStatic(b);
            if (b < 10)
            {
                Core_VertexPointer(&other, 3, GL_FLOAT, 0, up_pos + b * UP_SH * 3);
                Core_LockArrays(&other, 0, UP_BV);
                Core_DrawElements(&other, GL_TRIANGLES, UP_NX, GL_UNSIGNED_SHORT, up_ix + b + 1);
                Core_UnlockArrays(&other);
            }
        }
        UpFrame();
        Core_GpuIdle(&other);
        Core_UCacheFrame(&other);
    }
    CHECK_INT(core.ucache_size, 8UL << 20);
    CHECK_INT(up_stalls, 0);
    CHECK_INT(other.ucache_size, 4UL << 20);
    CHECK_INT(other.stat_uc_misses, 20);
    CHECK_INT(other.stat_uc_hits, 100);
    CHECK_INT(other.stat_uc_grows + other.stat_uc_refused, 0);
    Core_Free(&other);
    UpEnd();
}

static void test_frames_through_ring(void)
{
    struct SimCp sim;
    struct R2ChkCfg cfg;
    struct R2Ring ring;
    struct CoreTarget t;
    struct CoreEnv e;
    UBYTE tex[64 * 64 * 4];
    UBYTE lm[128 * 128 * 2];
    ULONG frame;
    ULONG p;
    ULONG i;
    ULONG seq;

    Core_Free(&core);
    memset(&core, 0, sizeof(core));     /* Core_Init's promise (core.h) */
    Cfg(&cfg);
    SimCp_Init(&sim, ring_mem, ring_shadow, RING_DW, 1, FENCE_REG, 0, 300, &cfg);
    CHECK_INT(R2Ring_Init(&ring, ring_mem, 0x01000000UL, RING_DW, &sim.hw, 1, FENCE_REG, 100000),
              R2_OK);
    Target(&t);
    Env(&e);
    CHECK_INT(Core_Init(&core, &ring.cs, &e, &t, TEX_GPU, vram, TEX_SIZE), GL_NO_ERROR);
    for (i = 0; i < sizeof(tex); i++)
        tex[i] = (UBYTE) (i * 13);
    for (i = 0; i < sizeof(lm); i++)
        lm[i] = (UBYTE) (i * 7);
    /* a "level load": 20 textures with mips, 8 lightmaps */
    for (i = 1; i <= 20; i++)
    {
        Core_BindTexture(&core, GL_TEXTURE_2D, i);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 3, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 1, 3, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, tex);
    }
    for (i = 100; i < 108; i++)
    {
        Core_BindTexture(&core, GL_TEXTURE_2D, i);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, MGL_UNSIGNED_SHORT_4_4_4_4, 128, 128, 0,
                        MGL_UNSIGNED_SHORT_4_4_4_4, GL_UNSIGNED_BYTE, lm);
    }
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    for (frame = 0; frame < 20; frame++)
    {
        Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        Core_MatrixMode(&core, GL_PROJECTION);
        Core_LoadIdentity(&core);
        Core_Frustum(&core, -1, 1, -0.75, 0.75, 4, 4096);
        Core_MatrixMode(&core, GL_MODELVIEW);
        Core_LoadIdentity(&core);
        Core_RotateAxisDeg(&core, (float) frame * 3.0f, (LONG) GLROT_001);
        Core_Enable(&core, GL_DEPTH_TEST, 1);
        /* the world: multitextured polygons, lightmap updates between */
        Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
        Core_Enable(&core, GL_TEXTURE_2D, 1);
        Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
        Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
        Core_Enable(&core, GL_TEXTURE_2D, 1);
        Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        for (p = 0; p < 150; p++)
        {
            Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
            Core_BindTexture(&core, GL_TEXTURE_2D, 1 + p % 20);
            Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
            Core_BindTexture(&core, GL_TEXTURE_2D, 100 + p % 8);
            if (p % 40 == 0)
                Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 16, 128, 8,
                                   MGL_UNSIGNED_SHORT_4_4_4_4, GL_UNSIGNED_BYTE, lm);
            Core_Begin(&core, GL_POLYGON);
            for (i = 0; i < 4 + p % 4; i++)
            {
                Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB, (float) i, 0.0f);
                Core_MultiTexCoord2f(&core, GL_TEXTURE1_ARB, 0.0f, (float) i);
                Core_Vertex3f(&core, (float) i, (float) p, -10.0f);
            }
            Core_End(&core);
        }
        Core_Enable(&core, GL_TEXTURE_2D, 0);
        Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
        /* models: blended, alpha tested, through arrays would be here;
         * particles: one long point list */
        Core_Enable(&core, GL_BLEND, 1);
        Core_BlendFunc(&core, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        Core_PointSize(&core, 2.5f);
        Core_Begin(&core, GL_POINTS);
        for (i = 0; i < 700; i++)
        {
            Core_Color4ub(&core, 255, (ULONG) i & 255, 0, 128);
            Core_Vertex3f(&core, (float) i, 0.0f, -20.0f);
        }
        Core_End(&core);
        Core_Enable(&core, GL_BLEND, 0);
        R2Ring_Fence(&ring, &seq);
        R2Ring_Commit(&ring);
    }
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(R2Ring_WaitFence(&ring, seq), R2_OK);
    SimCp_Drain(&sim);
    CHECK(SimCp_Clean(&sim));
    CHECK_INT(sim.st.draws, 20 * (1 + 150 + 3));     /* 700 points: 256 + 256 + 188 */
    CHECK(ring.stats.wraps > 0);
    printf("  20 frames: %lu dwords, %lu state blocks, %lu packets split, %lu idle waits\n",
           (unsigned long) sim.consumed, (unsigned long) core.stat_state_emits,
           (unsigned long) core.stat_splits, (unsigned long) idle_waits);
    Core_Free(&core);
}

static void test_present(void)
{
    struct CoreScreen scr;
    struct R2ChkState st;
    ULONG before;

    Fresh(1);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Core_Enable(&core, GL_DEPTH_TEST, 1);
    Draw1();
    scr.gpu = SCREEN_GPU;
    scr.pitch = 1024;
    scr.format = R_COLOR_FORMAT_ARGB8888;
    scr.width = 1024;
    scr.height = 768;
    Core_Present(&core, &scr, 192, 144);        /* centred */
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_INT(st.draws, 3);                     /* clear, triangle, the copy */
    CHECK_HEX(LastReg(R_RB3D_COLOROFFSET), SCREEN_GPU);
    CHECK_HEX(LastReg(R_PP_TXOFFSET_0), COLOR_GPU);
    CHECK_HEX(LastReg(R_PP_TXPITCH_0), W_ * 2 - 32);
    CHECK_HEX(LastReg(R_RE_TOP_LEFT), 192UL | (144UL << 16));
    CHECK_HEX(LastReg(R_RE_WIDTH_HEIGHT), (192UL + W_ - 1) | ((144UL + H_ - 1) << 16));
    CHECK_HEX(LastReg(R_RB3D_DSTCACHE_CTLSTAT), R_RB3D_DC_FLUSH_ALL);
    /* the next draw is back on the back buffer, TCL on */
    before = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK(LastReg(R_SE_VAP_CNTL) & R_VAP_TCL_ENABLE);
    CHECK_HEX(LastReg(R_RB3D_COLOROFFSET), COLOR_GPU);
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK((ULONG) (cs.ptr - stream) - before < 400);   /* one full state re-emit, no more */
    /* a screen smaller than the frame: only the visible part is copied */
    scr.width = 320;
    scr.height = 200;
    Core_Present(&core, &scr, 0, 0);
    CHECK_HEX(LastReg(R_RE_WIDTH_HEIGHT), 319UL | (199UL << 16));
    CHECK_INT(Checked(&st), R2CE_OK);
}

/* --- glPolygonMode (polymode.c, 2026-11-11) ------------------------------------- */

/* vertices of every 3D_DRAW_IMMD_2 and 3D_DRAW_INDX_2 in the stream drawn as
 * R200 primitive prim (indexed: the indices) */
static ULONG ImmdVerts(ULONG prim)
{
    ULONG n;
    ULONG i;
    ULONG h;
    ULONG len;
    ULONG cntl;
    ULONG total;

    n = (ULONG) (cs.ptr - stream);
    total = 0;
    for (i = 0; i < n; i += len)
    {
        h = V(i);
        len = (R2_PKT_TYPE(h) == 2) ? 1 : (R2_PKT_TYPE(h) == 1) ? 3 : R2_PKT_COUNT(h) + 2;
        if (R2_PKT_TYPE(h) == 3 && (R2_PKT3_OPCODE(h) == R2_OP_3D_DRAW_IMMD_2
                                    || R2_PKT3_OPCODE(h) == R2_OP_3D_DRAW_INDX_2))
        {
            cntl = V(i + 1);
            if ((cntl & R_VF_PRIM_MASK) == prim)
                total += cntl >> 16;
        }
    }
    return total;
}

/* an axis-aligned square at (x, y), side d: counter-clockwise (front) or not */
static void PmSquare(float x, float y, float d, ULONG ccw)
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

static void PmOrtho(void)
{
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Ortho(&core, 0, W_, 0, H_, -10, 10);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
}

static void test_polygon_mode(void)
{
    static ULONG fill_stream[4096];
    static float va[8 * 3];
    static const UWORD qidx[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    struct R2ChkState st;
    LONG got[2];
    ULONG fill_n;
    ULONG i;
    ULONG k;
    ULONG x;
    ULONG y;
    ULONG z;
    float a;

    /* GL_FILL: the wrappers pass the calls on, the stream is the same dwords */
    Fresh(1);
    PmOrtho();
    Core_Begin(&core, GL_QUADS);
    PmSquare(10, 10, 20, 1);
    Core_End(&core);
    fill_n = (ULONG) (cs.ptr - stream);
    CHECK(fill_n <= 4096);
    memcpy(fill_stream, stream, fill_n * 4);
    Fresh(1);
    PmOrtho();
    Core_BeginX(&core, GL_QUADS);
    PmSquare(10, 10, 20, 1);
    Core_EndX(&core);
    CHECK_INT((ULONG) (cs.ptr - stream), fill_n);
    CHECK(memcmp(fill_stream, stream, fill_n * 4) == 0);

    /* glGet answers front and back */
    Core_GetIntegervX(&core, GL_POLYGON_MODE, got);
    CHECK_HEX((ULONG) got[0], GL_FILL);
    CHECK_HEX((ULONG) got[1], GL_FILL);
    Core_PolygonModeX(&core, GL_FRONT, GL_LINE);
    Core_GetIntegervX(&core, GL_POLYGON_MODE, got);
    CHECK_HEX((ULONG) got[0], GL_LINE);
    CHECK_HEX((ULONG) got[1], GL_FILL);
    Core_PolygonModeX(&core, GL_BACK, GL_POINT);
    Core_GetIntegervX(&core, GL_POLYGON_MODE, got);
    CHECK_HEX((ULONG) got[0], GL_LINE);
    CHECK_HEX((ULONG) got[1], GL_POINT);
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, 0x1234);
    CHECK_HEX(Core_GetError(&core), GL_INVALID_ENUM);

    /* GL_LINE: two quads, four edges each, no diagonal, no triangles */
    Fresh(1);
    PmOrtho();
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_BeginX(&core, GL_QUADS);
    PmSquare(10, 10, 20, 1);
    PmSquare(40, 10, 20, 0);
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 16);
    CHECK_INT(ImmdVerts(R_VF_PRIM_QUADS) + ImmdVerts(R_VF_PRIM_TRIANGLES), 0);
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK(core.cs == &cs);
    CHECK_HEX(Core_GetError(&core), GL_NO_ERROR);

    /* culling happens before the polygon mode: the clockwise one is gone */
    Fresh(1);
    PmOrtho();
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_Enable(&core, GL_CULL_FACE, 1);
    Core_BeginX(&core, GL_QUADS);
    PmSquare(10, 10, 20, 1);
    PmSquare(40, 10, 20, 0);
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 8);
    Core_CullFace(&core, GL_FRONT);
    Core_BeginX(&core, GL_QUADS);
    PmSquare(10, 10, 20, 1);
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 8);          /* front culled: nothing more */
    Core_FrontFace(&core, GL_CW);
    Core_BeginX(&core, GL_QUADS);
    PmSquare(10, 10, 20, 1);                            /* counter-clockwise = back now */
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 16);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* front GL_LINE, back GL_FILL, no culling: one outline, one filled square */
    Fresh(1);
    PmOrtho();
    Core_PolygonModeX(&core, GL_FRONT, GL_LINE);
    Core_BeginX(&core, GL_QUADS);
    PmSquare(10, 10, 20, 1);
    PmSquare(40, 10, 20, 0);
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 8);
    CHECK_INT(ImmdVerts(R_VF_PRIM_TRIANGLES), 6);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* GL_POINT: a triangle's three corners */
    Fresh(1);
    PmOrtho();
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_POINT);
    Core_BeginX(&core, GL_TRIANGLES);
    Core_Vertex3f(&core, 10, 10, 0); Core_Vertex3f(&core, 30, 10, 0); Core_Vertex3f(&core, 20, 30, 0);
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_POINT_SPRITES), 3);
    CHECK_INT(ImmdVerts(R_VF_PRIM_TRIANGLES), 0);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* edge flags: a square of two triangles, the diagonal flagged off both times */
    Fresh(1);
    PmOrtho();
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_BeginX(&core, GL_TRIANGLES);
    Core_EdgeFlag(&core, 1);
    Core_Vertex3f(&core, 10, 10, 0); Core_Vertex3f(&core, 30, 10, 0);
    Core_EdgeFlag(&core, 0);
    Core_Vertex3f(&core, 30, 30, 0);
    Core_Vertex3f(&core, 10, 10, 0);
    Core_EdgeFlag(&core, 1);
    Core_Vertex3f(&core, 30, 30, 0); Core_Vertex3f(&core, 10, 30, 0);
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 8);
    /* in GL_POINT the vertex with a flag off is not drawn: 4 of 6 */
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_POINT);
    Core_BeginX(&core, GL_TRIANGLES);
    Core_EdgeFlag(&core, 1);
    Core_Vertex3f(&core, 10, 10, 0); Core_Vertex3f(&core, 30, 10, 0);
    Core_EdgeFlag(&core, 0);
    Core_Vertex3f(&core, 30, 30, 0);
    Core_Vertex3f(&core, 10, 10, 0);
    Core_EdgeFlag(&core, 1);
    Core_Vertex3f(&core, 30, 30, 0); Core_Vertex3f(&core, 10, 30, 0);
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_POINT_SPRITES), 4);
    Core_EdgeFlag(&core, 1);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* strips and fans: every triangle's three edges (GL ignores edge flags
     * there); a quad strip's quads without their diagonals */
    Fresh(1);
    PmOrtho();
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_BeginX(&core, GL_TRIANGLE_STRIP);
    Core_Vertex3f(&core, 10, 10, 0); Core_Vertex3f(&core, 10, 30, 0);
    Core_Vertex3f(&core, 30, 10, 0); Core_Vertex3f(&core, 30, 30, 0);
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 12);
    Core_BeginX(&core, GL_TRIANGLE_FAN);
    Core_Vertex3f(&core, 20, 20, 0); Core_Vertex3f(&core, 30, 20, 0);
    Core_Vertex3f(&core, 20, 30, 0); Core_Vertex3f(&core, 10, 20, 0);
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 24);
    Core_BeginX(&core, GL_QUAD_STRIP);
    Core_Vertex3f(&core, 10, 10, 0); Core_Vertex3f(&core, 10, 30, 0);
    Core_Vertex3f(&core, 30, 10, 0); Core_Vertex3f(&core, 30, 30, 0);
    Core_Vertex3f(&core, 50, 10, 0); Core_Vertex3f(&core, 50, 30, 0);
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 40);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* a polygon of 400 vertices, split by vertex.c: 400 edges, the closing
     * one included, no chord where it was split */
    Fresh(1);
    PmOrtho();
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_Enable(&core, GL_CULL_FACE, 1);
    Core_BeginX(&core, GL_POLYGON);
    for (i = 0; i < 400; i++)
    {
        a = 360.0f * (float) i / 400.0f;
        Core_Vertex3f(&core, 160.0f + 100.0f * Core_Cos(a), 120.0f + 100.0f * Core_Sin(a), 0.0f);
    }
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 800);
    CHECK(core.stat_splits >= 1);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* 3000 vertices: the private buffer fills and is drawn several times */
    Fresh(1);
    PmOrtho();
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_BeginX(&core, GL_TRIANGLES);
    for (i = 0; i < 1000; i++)
    {
        x = 10 + (i % 25) * 10;
        y = 10 + (i / 25) * 5;
        Core_Vertex3f(&core, (float) x, (float) y, 0); Core_Vertex3f(&core, (float) x + 8, (float) y, 0);
        Core_Vertex3f(&core, (float) x, (float) y + 4, 0);
    }
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 6000);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* the fast glVertex (vtxfast.h) writes into the private buffer the same way */
    Fresh(1);
    PmOrtho();
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_BeginX(&core, GL_QUADS);
    for (i = 0; i < 300; i++)
    {
        for (k = 0; k < 4; k++)
        {
            a = (float) (10 + (i % 30) * 10 + ((k == 1 || k == 2) ? 8 : 0));
            x = R2_FBITS(a);
            a = (float) (10 + (i / 30) * 10 + ((k >= 2) ? 8 : 0));
            y = R2_FBITS(a);
            a = 0.0f;
            z = R2_FBITS(a);
            CORE_VERTEX_FAST(&core, x, y, z);
        }
    }
    Core_EndX(&core);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 300 * 8);
    CHECK_INT(Checked(&st), R2CE_OK);

    /* GLTron's Recognizer: glDrawElements(GL_QUADS, GL_UNSIGNED_SHORT) inside
     * glLockArraysEXT under the static hints, culling on: one outline */
    Fresh(1);
    PmOrtho();
    for (i = 0; i < 2; i++)
    {
        /* quad 0 counter-clockwise, quad 1 clockwise */
        va[i * 12 + 0] = 10.0f + 40.0f * (float) i; va[i * 12 + 1] = 10.0f;
        va[i * 12 + 3] = i ? 10.0f + 40.0f * (float) i : 30.0f; va[i * 12 + 4] = i ? 30.0f : 10.0f;
        va[i * 12 + 6] = 30.0f + 40.0f * (float) i; va[i * 12 + 7] = 30.0f;
        va[i * 12 + 9] = i ? 30.0f + 40.0f * (float) i : 10.0f; va[i * 12 + 10] = i ? 10.0f : 30.0f;
        va[i * 12 + 2] = va[i * 12 + 5] = va[i * 12 + 8] = va[i * 12 + 11] = 0.0f;
    }
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, va);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_NICEST);
    Core_Enable(&core, GL_CULL_FACE, 1);
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_LockArrays(&core, 0, 8);
    k = core.stat_lock_draws;
    Core_DrawElementsX(&core, GL_QUADS, 8, GL_UNSIGNED_SHORT, qidx);
    /* the static arrays' way: one locked GL_LINES draw of the front quad's edges */
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 8);
    CHECK_INT(core.stat_lock_draws, k + 1);
    /* filled again: the locked path as before */
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_FILL);
    Core_DrawElementsX(&core, GL_QUADS, 8, GL_UNSIGNED_SHORT, qidx);
    CHECK_INT(core.stat_lock_draws, k + 2);
    /* without the static hints: the glArrayElement way, the same edges */
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_DONT_CARE);
    Core_DrawElementsX(&core, GL_QUADS, 8, GL_UNSIGNED_SHORT, qidx);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 16);
    CHECK_INT(core.stat_lock_draws, k + 2);
    Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_NICEST);
    Core_UnlockArrays(&core);
    /* glDrawArrays the same way */
    Core_DrawArraysX(&core, GL_QUADS, 0, 8);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 24);
    CHECK_INT(Checked(&st), R2CE_OK);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 0);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_FASTEST);
    Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_FASTEST);

    /* the real stream drops the frame while the outline is drawn: its state
     * goes ahead of the lines again */
    Fresh(1);
    PmOrtho();
    cs.need = DropNeed;
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_BeginX(&core, GL_QUADS);
    PmSquare(10, 10, 20, 1);
    PmSquare(40, 10, 20, 1);
    cs.end = cs.ptr + 4;            /* room for none of the lines */
    drops = 0;
    drop_next = 1;
    Core_EndX(&core);
    CHECK_INT(drops, 1);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 16);
    CHECK_INT(Checked(&st), R2CE_OK);
    /* ... and in the middle of a long primitive (the private buffer drawn
     * from vertex.c's split) */
    Fresh(1);
    PmOrtho();
    cs.need = DropNeed;
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_BeginX(&core, GL_TRIANGLE_STRIP);
    for (i = 0; i < 4000; i++)
    {
        if (i == 2500)
        {
            cs.end = cs.ptr + 4;
            drops = 0;
            drop_next = 1;
        }
        Core_Vertex3f(&core, (float) (i % 300), (float) (i & 1) * 10.0f + (float) (i / 300) * 20.0f, 0.0f);
        if (i == 2499)
            k = (ULONG) (cs.ptr - stream);      /* drawn before: a part already */
    }
    CHECK(k > 0);
    Core_EndX(&core);
    CHECK_INT(drops, 1);
    CHECK(ImmdVerts(R_VF_PRIM_LINES) > 0);
    CHECK_INT(Checked(&st), R2CE_OK);
    cs.need = NULL;
    CHECK(core.cs == &cs);
}

/* GLTron's frames, the outline filled (polygon mode never set, as 0.11
 * drew it) and in GL_LINE: outside the outline's own draw the two streams
 * must be the same packets (2026-11-11: the A/B on the A4000D dithered every
 * pixel differently -- glArrayElement had left the current normal at the
 * outline's last vertex, and the lit wall after it took that one). Array
 * and index addresses are masked: the filled outline goes through the
 * upload cache, the lines do not. */
static ULONG *gt_norm_a;
static ULONG *gt_norm_b;

/* stream s[0..n) without the windows [from[f], to[f]), addresses masked,
 * into out; returns the dwords written */
static ULONG GtNormal(const ULONG *s, ULONG n, const ULONG *from, const ULONG *to, ULONG nw,
                      ULONG *out)
{
    ULONG i;
    ULONG k;
    ULONG h;
    ULONG len;
    ULONG w;
    ULONG o;
    ULONG mask;

    o = 0;
    for (i = 0; i < n; i += len)
    {
        h = cs.swap ? R2Cs_Swap32(s[i]) : s[i];
        len = (R2_PKT_TYPE(h) == 2) ? 1 : (R2_PKT_TYPE(h) == 1) ? 3 : R2_PKT_COUNT(h) + 2;
        for (w = 0; w < nw; w++)
            if (i >= from[w] && i < to[w])
                break;
        if (w < nw)
            continue;
        mask = (R2_PKT_TYPE(h) == 3 && (R2_PKT3_OPCODE(h) == R2_OP_3D_LOAD_VBPNTR
                                        || R2_PKT3_OPCODE(h) == R2_OP_INDX_BUFFER));
        for (k = 0; k < len && i + k < n; k++)
            out[o++] = (mask && k > 0) ? 0 : s[i + k];
    }
    return o;
}

static void test_polymode_frames(void)
{
    static ULONG ref[400000];
    struct R2ChkState st;
    ULONG *a;
    ULONG *b;
    ULONG rfrom[3], rto[3], pfrom[3], pto[3];
    ULONG rn;
    ULONG pn;
    ULONG na;
    ULONG nb;
    ULONG f;
    ULONG i;

    gt_norm_a = (ULONG *) calloc(400000, 4);
    gt_norm_b = (ULONG *) calloc(400000, 4);
    CHECK(gt_norm_a != NULL && gt_norm_b != NULL);
    if (gt_norm_a == NULL || gt_norm_b == NULL)
        return;
    Fresh(1);
    GtSetup(&core);
    for (f = 0; f < 3; f++)
    {
        GtFrame(&core, f, 0, &a, &b);
        rfrom[f] = (ULONG) (a - stream);
        rto[f] = (ULONG) (b - stream);
    }
    rn = (ULONG) (cs.ptr - stream);
    memcpy(ref, stream, rn * 4);
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 0);

    Fresh(1);
    GtSetup(&core);
    for (f = 0; f < 3; f++)
    {
        GtFrame(&core, f, GL_LINE, &a, &b);
        pfrom[f] = (ULONG) (a - stream);
        pto[f] = (ULONG) (b - stream);
    }
    pn = (ULONG) (cs.ptr - stream);
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_INT(ImmdVerts(R_VF_PRIM_LINES), 3 * 2 * 8);  /* two front quads a frame */

    /* before the first outline: the very same dwords */
    CHECK_INT(pfrom[0], rfrom[0]);
    CHECK(memcmp(ref, stream, rfrom[0] * 4) == 0);
    na = GtNormal(ref, rn, rfrom, rto, 3, gt_norm_a);
    nb = GtNormal(stream, pn, pfrom, pto, 3, gt_norm_b);
    CHECK_INT(nb, na);
    for (i = 0; i < na && i < nb && gt_norm_a[i] == gt_norm_b[i]; i++)
        ;
    if (i < na || i < nb)
    {
        ULONG k;

        printf("  polymode frames: the streams part at normalised dword %lu of %lu\n",
               (unsigned long) i, (unsigned long) na);
        for (k = (i > 6 ? i - 6 : 0); k < i + 6 && k < na && k < nb; k++)
            printf("    %5lu %08lx %08lx%s\n", (unsigned long) k,
                   (unsigned long) (cs.swap ? R2Cs_Swap32(gt_norm_a[k]) : gt_norm_a[k]),
                   (unsigned long) (cs.swap ? R2Cs_Swap32(gt_norm_b[k]) : gt_norm_b[k]),
                   gt_norm_a[k] != gt_norm_b[k] ? "  <" : "");
    }
    CHECK(i == na && na == nb);
    free(gt_norm_a);
    free(gt_norm_b);
}

/* The static arrays' way (polymode.c Static: area forms, lines drawn by
 * the card) decides culling and the face as the glArrayElement way does:
 * a ball of quads, triangles and one polygon seen from many sides, both
 * front faces, back and front culling, GL_LINE and GL_POINT. */
/* Doom 64 EX/EX+'s FindExtension, as the Doom 64 session read it: start
 * moves on only after a whole-token match, so a hit inside another word is
 * found again forever. Returns 1 found, 0 not found, -1 the loop hangs. */
static int ExPlusFind(const char *ext, const char *name)
{
    const char *start;
    const char *where;
    const char *term;
    int loops;

    start = ext;
    for (loops = 0; loops < 100; loops++)
    {
        where = strstr(start, name);
        if (where == NULL)
            return 0;
        term = where + strlen(name);
        if (where == start || where[-1] == ' ')
        {
            if (*term == ' ' || *term == '\0')
                return 1;
            start = term;
        }
    }
    return -1;
}

/* Whole-token search, the usual client check. */
static int TokenFind(const char *ext, const char *name)
{
    const char *p;
    ULONG n;

    n = strlen(name);
    for (p = strstr(ext, name); p != NULL; p = strstr(p + 1, name))
        if ((p == ext || p[-1] == ' ') && (p[n] == ' ' || p[n] == '\0'))
            return 1;
    return 0;
}

static void test_extension_tokens(void)
{
    static const char ext[] = CORE_EXTENSIONS RGL_PALETTE_EXTENSIONS;

    CHECK_INT(ExPlusFind(ext, "GL_ARB_multitexture"), 1);
    CHECK_INT(ExPlusFind(ext, "GL_EXT_texture_env_add"), 1);
    CHECK_INT(ExPlusFind(ext, "GL_EXT_compiled_vertex_array"), 1);
    CHECK_INT(ExPlusFind(ext, "GL_ARB_texture_env_combine"), 0);
    /* the 0.12 string: the hang the token order cures */
    CHECK_INT(ExPlusFind("GL_MGL_ARB_multitexture GL_EXT_compiled_vertex_array", "GL_ARB_multitexture"), -1);
    CHECK_INT(TokenFind(ext, "GL_ARB_multitexture"), 1);
    CHECK_INT(TokenFind(ext, "GL_MGL_ARB_multitexture"), 1);
    CHECK_INT(TokenFind(ext, "GL_EXT_texture_env_add"), 1);
    CHECK_INT(TokenFind(ext, "GL_RGL_static_arrays"), 1);
    CHECK_INT(TokenFind(ext, "GL_RGL_resize_error"), 1);
    CHECK_INT(TokenFind(ext, "GL_EXT_shared_texture_palette"), 1);
    /* GLQuake's test: strstr with the trailing blank */
    CHECK(strstr(ext, "GL_MGL_ARB_multitexture ") != NULL);
    CHECK(ext[0] != ' ' && ext[strlen(ext) - 1] != ' ');
    CHECK(strstr(ext, "  ") == NULL);
}

static void test_polymode_static(void)
{
    static float bv[81 * 3];
    static UWORD qi[64 * 4];
    static UWORD ti[64 * 6];
    static UWORD pi[8];
    struct R2ChkState st;
    ULONG i;
    ULONG j;
    ULONG v;
    ULONG cfg;
    ULONG n0;
    ULONG n1;
    ULONG n2;
    ULONG mism;
    ULONG prim;
    float th;
    float ph;

    /* a 9 x 9 grid of points on a ball, quads facing out (counter-clockwise
     * from outside), the same as triangle pairs, and one octagon */
    for (j = 0; j < 9; j++)
        for (i = 0; i < 9; i++)
        {
            th = 20.0f + 140.0f * (float) j / 8.0f;
            ph = 360.0f * (float) i / 8.0f;
            bv[(j * 9 + i) * 3 + 0] = Core_Sin(th) * Core_Cos(ph);
            bv[(j * 9 + i) * 3 + 1] = Core_Sin(th) * Core_Sin(ph);
            bv[(j * 9 + i) * 3 + 2] = Core_Cos(th);
        }
    for (j = 0; j < 8; j++)
        for (i = 0; i < 8; i++)
        {
            v = j * 9 + i;
            qi[(j * 8 + i) * 4 + 0] = (UWORD) v;
            qi[(j * 8 + i) * 4 + 1] = (UWORD) (v + 9);
            qi[(j * 8 + i) * 4 + 2] = (UWORD) (v + 10);
            qi[(j * 8 + i) * 4 + 3] = (UWORD) (v + 1);
            ti[(j * 8 + i) * 6 + 0] = (UWORD) v;
            ti[(j * 8 + i) * 6 + 1] = (UWORD) (v + 9);
            ti[(j * 8 + i) * 6 + 2] = (UWORD) (v + 10);
            ti[(j * 8 + i) * 6 + 3] = (UWORD) v;
            ti[(j * 8 + i) * 6 + 4] = (UWORD) (v + 10);
            ti[(j * 8 + i) * 6 + 5] = (UWORD) (v + 1);
        }
    for (i = 0; i < 8; i++)
        pi[i] = (UWORD) (4 * 9 + i);        /* the equator, one way round */

    Fresh(1);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Frustum(&core, -1.0, 1.0, -0.75, 0.75, 1.0, 50.0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, bv);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_NICEST);
    mism = 0;
    for (cfg = 0; cfg < 48; cfg++)
    {
        Core_LoadIdentity(&core);
        Core_Translatef(&core, 0.3f * (float) (cfg % 3) - 0.3f, 0.0f, -4.0f);
        Core_Rotatef(&core, 37.0f * (float) cfg + 11.0f, 1.0f, 0.7f, 0.2f);
        Core_Enable(&core, GL_CULL_FACE, (cfg & 4) ? 0 : 1);
        Core_CullFace(&core, (cfg & 8) ? GL_FRONT : GL_BACK);
        Core_FrontFace(&core, (cfg & 16) ? GL_CW : GL_CCW);
        Core_PolygonModeX(&core, GL_FRONT_AND_BACK, (cfg & 32) ? GL_POINT : GL_LINE);
        prim = (cfg & 32) ? R_VF_PRIM_POINTS : R_VF_PRIM_LINES;
        Core_LockArrays(&core, 0, 81);
        for (i = 0; i < 3; i++)
        {
            /* the static arrays' way, then the glArrayElement way */
            n0 = ImmdVerts(prim);
            Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_NICEST);
            if (i == 0) Core_DrawElementsX(&core, GL_QUADS, 64 * 4, GL_UNSIGNED_SHORT, qi);
            if (i == 1) Core_DrawElementsX(&core, GL_TRIANGLES, 64 * 6, GL_UNSIGNED_SHORT, ti);
            if (i == 2) Core_DrawElementsX(&core, GL_POLYGON, 8, GL_UNSIGNED_SHORT, pi);
            n1 = ImmdVerts(prim);
            Core_Hint(&core, GL_RGL_STATIC_INDICES_HINT, GL_DONT_CARE);
            if (i == 0) Core_DrawElementsX(&core, GL_QUADS, 64 * 4, GL_UNSIGNED_SHORT, qi);
            if (i == 1) Core_DrawElementsX(&core, GL_TRIANGLES, 64 * 6, GL_UNSIGNED_SHORT, ti);
            if (i == 2) Core_DrawElementsX(&core, GL_POLYGON, 8, GL_UNSIGNED_SHORT, pi);
            n2 = ImmdVerts(prim);
            if (n1 - n0 != n2 - n1)
            {
                mism++;
                printf("  static way: cfg %lu kind %lu: %lu against %lu\n", (unsigned long) cfg,
                       (unsigned long) i, (unsigned long) (n1 - n0), (unsigned long) (n2 - n1));
            }
        }
        Core_UnlockArrays(&core);
        if (cs.ptr - stream > 300000)
        {
            CHECK_INT(Checked(&st), R2CE_OK);
            cs.ptr = stream;                /* room again; the state goes ahead anew */
            Core_Forget(&core);
        }
    }
    CHECK_INT(mism, 0);
    CHECK_INT(Checked(&st), R2CE_OK);
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_FILL);
    Core_Enable(&core, GL_CULL_FACE, 0);
    Core_FrontFace(&core, GL_CCW);
    Core_CullFace(&core, GL_BACK);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 0);
    Core_Hint(&core, GL_RGL_STATIC_ARRAYS_HINT, GL_DONT_CARE);
}

/* The synced present (2026-11-12): bands from the top down, edge to edge,
 * each with its own t range, the band heights growing; the present's own
 * dwords as CORE_PRESENT_DW counts them. */
static ULONG PresentBands(ULONG from, LONG x, LONG y, ULONG w, ULONG h)
{
    ULONG n, i, h0, len, cntl, bands, top, bot, last_h, want;
    float fx0, fx1, s1, ta;
    n = (ULONG) (cs.ptr - stream);
    bands = 0;
    top = (ULONG) y;
    last_h = 0;
    fx0 = (float) x;
    fx1 = (float) (x + (LONG) w);
    s1 = (float) w / (float) W_;
    ta = 0.0f;
    for (i = from; i < n; i += len)
    {
        h0 = V(i);
        len = (R2_PKT_TYPE(h0) == 2) ? 1 : (R2_PKT_TYPE(h0) == 1) ? 3 : R2_PKT_COUNT(h0) + 2;
        if (R2_PKT_TYPE(h0) != 3 || R2_PKT3_OPCODE(h0) != R2_OP_3D_DRAW_IMMD_2)
            continue;
        cntl = V(i + 1);
        CHECK_HEX(cntl & R_VF_PRIM_MASK, R_VF_PRIM_RECT_LIST);
        CHECK_INT(cntl >> 16, 3);
        CHECK_INT(len, 14);
        /* v0 bottom-left, v1 bottom-right, v2 top-right: x y s t each */
        bot = (ULONG) F(V(i + 3));
        CHECK(F(V(i + 2)) == fx0 && F(V(i + 6)) == fx1 && F(V(i + 10)) == fx1);
        CHECK(F(V(i + 7)) == F(V(i + 3)));
        CHECK(F(V(i + 11)) == (float) top);             /* the last band's bottom */
        CHECK(bot > top && (float) bot == F(V(i + 3)));
        CHECK(F(V(i + 4)) == 0.0f && F(V(i + 8)) == s1 && F(V(i + 12)) == s1);
        CHECK(F(V(i + 13)) == ta);                      /* the same bits as the last bottom */
        want = (ULONG) (top - (ULONG) y);
        CHECK(V(i + 5) == R2Cs_FloatBits((float) (bot - (ULONG) y) / (float) H_));
        CHECK(V(i + 9) == V(i + 5));
        if (bot != (ULONG) y + h)
        {
            CHECK_INT(bot - top, CORE_PRESENT_BAND0 + want / CORE_PRESENT_GROW);
            CHECK(bot - top >= last_h);                 /* growing down the screen */
        }
        last_h = bot - top;
        ta = F(V(i + 5));
        top = bot;
        bands++;
    }
    CHECK_INT(top, (ULONG) y + h);                      /* down to the last row */
    CHECK(bands <= CORE_PRESENT_BANDS);
    return bands;
}

static void test_present_bands(void)
{
    struct CoreScreen scr;
    struct R2ChkState st;
    ULONG from;
    ULONG bands;

    Fresh(1);
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    Draw1();
    scr.gpu = SCREEN_GPU;
    scr.pitch = 1024;
    scr.format = R_COLOR_FORMAT_ARGB8888;
    scr.width = 1024;
    scr.height = 768;
    /* without vertical sync: one rectangle, as before */
    from = (ULONG) (cs.ptr - stream);
    Core_Present(&core, &scr, 192, 144);
    CHECK_INT(PresentBands(from, 192, 144, W_, H_), 1);
    /* with it: 480 rows in 27 bands of 8, 8, 9 ... 35 rows and the rest */
    core.sync = 1;
    Draw1();
    from = (ULONG) (cs.ptr - stream);
    Core_Present(&core, &scr, 192, 144);
    bands = PresentBands(from, 192, 144, W_, H_);
    CHECK_INT(bands, 27);
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_INT(st.draws, 1 + 1 + 1 + 1 + 27);            /* clear, triangle, copy, triangle, bands */
    printf("  synced present: %lu bands, %lu dwords after the state (CORE_PRESENT_DW %lu)\n",
           (unsigned long) bands, (unsigned long) ((ULONG) (cs.ptr - stream) - from),
           (unsigned long) CORE_PRESENT_DW);
    /* the present's own dwords: a clean state, so its Core_Validate adds none */
    Draw1();
    Core_Validate(&core);
    from = (ULONG) (cs.ptr - stream);
    Core_Present(&core, &scr, 192, 144);
    CHECK_INT((ULONG) (cs.ptr - stream) - from, 58 + 14 * 27);
    /* clipped: 320 x 200 of the frame, 200 rows: 16 bands */
    scr.width = 320;
    scr.height = 200;
    Draw1();
    from = (ULONG) (cs.ptr - stream);
    Core_Present(&core, &scr, 0, 0);
    CHECK_INT(PresentBands(from, 0, 0, 320, 200), 16);
    CHECK_INT(Checked(&st), R2CE_OK);
    core.sync = 0;
}

/* V30's little-endian arrays (2026-11-25, docs/concept-v30-le-arrays.md):
 * with MGL_ARRAY_TRANSFORMATIONS off every multi-byte component is read
 * byte-swapped. "Native" here is the host's order, so the swapped copies
 * stand for a V30 program's arrays on the Amiga. */
static void LeCopy(void *dst, const void *src, ULONG bytes, ULONG ts)
{
    const UBYTE *s;
    UBYTE *d;
    ULONG b;
    ULONG j;

    s = (const UBYTE *) src;
    d = (UBYTE *) dst;
    for (b = 0; b < bytes; b += ts)
        for (j = 0; j < ts; j++)
            d[b + j] = s[b + ts - 1 - j];
}

/* GL_LINE_SMOOTH (2026-11-30, extras.c Core_LineSmooth): PP_CNTL's
 * ANTI_ALIAS_LINE follows the switch, stays through fog going on and off
 * (Core_Extras builds x_pp anew then), is refused inside glBegin, and the
 * queries read EN_SMOOTH as before. */
static void test_line_smooth(void)
{
    ULONG at;

    Fresh(1);
    Draw1();
    CHECK(!(LastReg(R_PP_CNTL) & R_ANTI_ALIAS_LINE));
    Core_LineSmooth(&core, 1);
    CHECK_INT(Core_IsEnabled(&core, GL_LINE_SMOOTH), 1);
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK(RegSince(at, R_PP_CNTL) & R_ANTI_ALIAS_LINE);
    CHECK(!(RegSince(at, R_PP_CNTL) & R_ANTI_ALIAS_POLY));
    /* fog on and off: Core_Extras builds x_pp anew, the bit stays */
    Core_Enable(&core, GL_FOG, 1);
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK(RegSince(at, R_PP_CNTL) & R_ANTI_ALIAS_LINE);
    CHECK(RegSince(at, R_PP_CNTL) & 0x00400000UL);     /* FOG_ENABLE */
    Core_Enable(&core, GL_FOG, 0);
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK(RegSince(at, R_PP_CNTL) & R_ANTI_ALIAS_LINE);
    CHECK(!(RegSince(at, R_PP_CNTL) & 0x00400000UL));
    /* inside glBegin: refused, nothing changes */
    Core_Begin(&core, GL_LINES);
    Core_LineSmooth(&core, 0);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    Core_Vertex3f(&core, 0, 0, 0);
    Core_Vertex3f(&core, 1, 1, 0);
    Core_End(&core);
    CHECK(core.x_pp & R_ANTI_ALIAS_LINE);
    /* off again */
    Core_LineSmooth(&core, 0);
    CHECK_INT(Core_IsEnabled(&core, GL_LINE_SMOOTH), 0);
    at = (ULONG) (cs.ptr - stream);
    Draw1();
    CHECK(!(RegSince(at, R_PP_CNTL) & R_ANTI_ALIAS_LINE));
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* How often reg was written in the stream since dword start. */
static ULONG RegCountSince(ULONG start, ULONG reg)
{
    ULONG i;
    ULONG n;
    ULONG h;
    ULONG k;
    ULONG count;

    count = 0;
    n = (ULONG) (cs.ptr - stream);
    for (i = start; i < n; i += (R2_PKT_TYPE(h) == 2) ? 1 : 2 + R2_PKT_COUNT(h))
    {
        h = V(i);
        if (R2_PKT_TYPE(h) != 0)
            continue;
        for (k = 0; k <= R2_PKT_COUNT(h); k++)
            if ((R2_PKT0_ONE_REG_WR(h) ? R2_PKT0_REG(h) : R2_PKT0_REG(h) + 4 * k) == reg)
                count++;
    }
    return count;
}

/* One draw; returns how many of the R200 hang's waits it sent (the
 * counter), and checks that the stream carries as many WAIT_UNTILs. */
static ULONG HangDraw(void)
{
    ULONG at;
    ULONG before;
    ULONG waits;

    at = (ULONG) (cs.ptr - stream);
    before = core.stat_unit_waits;
    Draw1();
    waits = core.stat_unit_waits - before;
    CHECK_INT(RegCountSince(at, R_WAIT_UNTIL), waits);
    return waits;
}

/* The R200 hang's waits (compat.c Compat_HangWait). A texture unit switched
 * while blended pixels may be in flight waits for an idle 3D engine, and
 * while blending every block with unit 1+ waits (November). 2026-12-06:
 * alpha-tested pixels in flight count too -- DevilutionX's seams build hung
 * the engine switching unit 1 on and off around an alpha-tested unit-0
 * pass with no blending anywhere (Diablo: 2 hangs a run; glFinish or a
 * GL_ONE/GL_ZERO blend around the pass: 0). Unblended, untested draws
 * never wait (GLQuake's world and models), and alpha-tested ones wait only
 * at a unit switch, not at every block. */
static void test_hang_alpha(void)
{
    UBYTE rgba[8 * 8 * 4];
    ULONG i;

    Fresh(1);
    for (i = 0; i < sizeof(rgba); i++)
        rgba[i] = (UBYTE) i;
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 6);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 7);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    Core_BindTexture(&core, GL_TEXTURE_2D, 5);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_GpuIdle(&core);

    /* GLQuake's way: unit 1 on and off between plain draws, no wait */
    CHECK_INT(HangDraw(), 0);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(Core_UnitsOn(&core), 3);
    CHECK_INT(HangDraw(), 0);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 0);

    /* the seams build: an alpha-tested unit-0 pass, then unit 1 on with
     * no blending -- the switch waits */
    Core_Enable(&core, GL_ALPHA_TEST, 1);
    (void) HangDraw();              /* the first call after an unguarded stretch:
                                     * a stale unit set may add a wait (compat.c) */
    Core_BindTexture(&core, GL_TEXTURE_2D, 7);
    CHECK_INT(HangDraw(), 0);       /* a block, no unit switch */
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 1);       /* unit 1 on under alpha-tested pixels */
    /* alpha-tested two-unit blocks: no wait at every block (blend only) */
    Core_BindTexture(&core, GL_TEXTURE_2D, 5);
    CHECK_INT(HangDraw(), 0);
    /* unit 1 off after the pass, the alpha test already off: the pass's
     * alpha-tested pixels are still in flight, but a unit switched OFF
     * under them is harmless (Diablo's ON/OFF probe, 2026-12-06) */
    Core_Enable(&core, GL_ALPHA_TEST, 0);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 0);
    /* unit 1 on again: nothing drained them yet -- the ON switch waits */
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 1);
    /* that wait drained them: plain draws after it switch without one */
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 0);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 0);

    /* an idle engine (a frame's fence) forgets the alpha-tested pixels */
    Core_Enable(&core, GL_ALPHA_TEST, 1);
    (void) HangDraw();              /* first call after an unguarded stretch */
    Core_GpuIdle(&core);
    Core_Enable(&core, GL_ALPHA_TEST, 0);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 0);

    /* November's rules unchanged: blending with unit 1 waits at every
     * block, and a switch after a blended draw waits */
    Core_Enable(&core, GL_BLEND, 1);
    (void) HangDraw();              /* the first call after an unguarded stretch:
                                     * a stale unit set may add a wait (compat.c) */
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 7);
    CHECK_INT(HangDraw(), 1);
    Core_Enable(&core, GL_BLEND, 0);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* glClear and the R200 hang's in-flight bits (clrfinal.c): the clear
 * validates the client's state but draws none of it (no alpha test, no
 * texture, no blending), so it marks nothing in flight. GLQuake clears the
 * depth buffer at every frame's start with the 2D pass's alpha test still
 * on; the world's first switch to unit 1 after it waited for nothing (with
 * hang-alpha ~1 wait a frame). Pixels in flight before a clear stay
 * guarded. */
static void test_hang_clear(void)
{
    UBYTE rgba[8 * 8 * 4];
    ULONG i;

    Fresh(1);
    for (i = 0; i < sizeof(rgba); i++)
        rgba[i] = (UBYTE) i;
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 6);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 7);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    Core_Enable(&core, GL_TEXTURE_2D, 1);

    /* the last frame's 2D pass: alpha-tested, unit 0; then the frame's
     * fence (an idle engine) */
    Core_Enable(&core, GL_ALPHA_TEST, 1);
    (void) HangDraw();
    Core_GpuIdle(&core);
    /* GLQuake's R_Clear with the alpha test still on, a block dirty */
    Core_AlphaFunc(&core, GL_GREATER, 0.666f);
    Core_Clear(&core, GL_DEPTH_BUFFER_BIT);
    CHECK_INT(core.blend_since, 0);
    /* R_SetupGL: the alpha test off; the world with unit 1 -- no wait */
    Core_Enable(&core, GL_ALPHA_TEST, 0);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 0);

    /* blended unit-0 pixels in flight, then a clear: still guarded, the
     * next unit switch waits */
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_Enable(&core, GL_BLEND, 1);
    (void) HangDraw();              /* first call after an unguarded stretch */
    CHECK_INT(core.blend_since, HANG_BLENDED);
    Core_Enable(&core, GL_BLEND, 0);
    Core_AlphaFunc(&core, GL_GREATER, 0.5f);
    Core_Clear(&core, GL_DEPTH_BUFFER_BIT);
    CHECK_INT(core.blend_since, HANG_BLENDED);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

/* A block called in only for the alpha test, with nothing guarded in
 * flight, skips the unit-switch wait (hangwait.c, branch hang-stale): the
 * stale hang_units of an unguarded stretch no longer waits for nothing.
 * Alpha-tested pixels in flight still guard the next switch, and a blended
 * block still waits at a switch even with nothing in flight (November). */
static void test_hang_stale(void)
{
    UBYTE rgba[8 * 8 * 4];
    ULONG i;

    Fresh(1);
    for (i = 0; i < sizeof(rgba); i++)
        rgba[i] = (UBYTE) i;
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 6);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 7);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    Core_Enable(&core, GL_TEXTURE_2D, 1);

    /* an alpha-tested unit-0 pass, then the frame's idle engine */
    Core_Enable(&core, GL_ALPHA_TEST, 1);
    (void) HangDraw();
    CHECK_INT(core.hang_units, 1);
    Core_GpuIdle(&core);
    /* an unguarded stretch with unit 1: hang_units stays stale (1) */
    Core_Enable(&core, GL_ALPHA_TEST, 0);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 0);
    CHECK_INT(core.hang_units, 1);
    /* the alpha test on again, nothing in flight: no wait for the stale set */
    Core_Enable(&core, GL_ALPHA_TEST, 1);
    CHECK_INT(HangDraw(), 0);
    CHECK_INT(core.hang_units, 3);
    /* its alpha-tested pixels guard the next switch that adds a unit:
     * unit 1 off passes (hang-on), on again waits, off again passes */
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 0);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 1);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 0);

    /* blending: a switch waits even with nothing in flight (November) */
    Core_Enable(&core, GL_ALPHA_TEST, 0);
    Core_Enable(&core, GL_BLEND, 1);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 1);       /* blended with unit 1: every block */
    Core_GpuIdle(&core);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(HangDraw(), 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

static void test_le_arrays(void)
{
    static const float pos[12] = { 0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0.5f };
    static const UBYTE col[16] = { 255, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 64, 9, 8, 7, 6 };
    static const float st[8] = { 0.25f, 0.5f, 0.75f, 1.0f, -1.5f, 2.25f, 3.0f, 4.0f };
    static const WORD sst[8] = { 1, -2, 300, 4, -500, 6, 7, 8 };
    static const float nrm[12] = { 0, 0, 1, 0, 1, 0, 0.6f, 0, -0.8f, 1, 0, 0 };
    static const float pos4[16] = { 2, 4, 6, 2, 1, 0, 0, 1, 0, 3, 0, 0.5f, 8, 8, 8, 4 };
    static const UWORD idx[6] = { 0, 1, 2, 2, 1, 3 };   /* index lists stay native */
    static ULONG a[4096], b[4096];
    float lpos[12], lst[8], lnrm[12], lpos4[16];
    WORD lsst[8];
    ULONG na, nb;
    ULONG i, j, k, n;

    LeCopy(lpos, pos, sizeof(pos), 4);
    LeCopy(lst, st, sizeof(st), 4);
    LeCopy(lnrm, nrm, sizeof(nrm), 4);
    LeCopy(lpos4, pos4, sizeof(pos4), 4);
    LeCopy(lsst, sst, sizeof(sst), 2);

    /* the switch: array draws go tex13.c's way while it is off, and back */
    Fresh(1);
    CHECK_INT(core.wide_on, 0);
    Core_Enable(&core, MGL_ARRAY_TRANSFORMATIONS, 0);
    CHECK_INT(core.wide_on, 1);
    CHECK_INT(Core_IsEnabled(&core, MGL_ARRAY_TRANSFORMATIONS), 0);
    Core_Enable(&core, MGL_ARRAY_TRANSFORMATIONS, 1);
    CHECK_INT(core.wide_on, 0);
    CHECK_INT(Core_IsEnabled(&core, MGL_ARRAY_TRANSFORMATIONS), 1);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);

    /* glDrawArrays, glDrawElements and glArrayElement of swapped float
     * positions and byte colours send what glColor4ub + glVertex3f send;
     * 3 and up: a 4-component position, divided by w */
    for (k = 0; k < 4; k++)
    {
        n = (k == 0 || k == 3) ? 4 : 6;
        Fresh(1);
        Core_Enable(&core, MGL_ARRAY_TRANSFORMATIONS, 0);
        if (k == 3)
            Core_VertexPointer(&core, 4, GL_FLOAT, 0, lpos4);
        else
            Core_VertexPointer(&core, 3, GL_FLOAT, 0, lpos);
        Core_ColorPointer(&core, 4, GL_UNSIGNED_BYTE, 0, col);
        Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
        Core_EnableClientState(&core, GL_COLOR_ARRAY, 1);
        if (k == 0 || k == 3)
            Core_DrawArrays(&core, GL_TRIANGLE_STRIP, 0, 4);
        else if (k == 1)
            Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
        else
        {
            Core_Begin(&core, GL_TRIANGLES);
            for (i = 0; i < 6; i++)
                Core_ArrayElement(&core, (LONG) idx[i]);
            Core_End(&core);
        }
        CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
        CHECK(core.va.ptr == (k == 3 ? (const UBYTE *) lpos4 : (const UBYTE *) lpos));
        CHECK(core.ca.ptr == col);          /* the program's pointers are back */
        na = CpDump(a, 4096);
        Fresh(1);
        Core_Enable(&core, MGL_ARRAY_TRANSFORMATIONS, 0);   /* the same route */
        Core_Begin(&core, (k == 0 || k == 3) ? GL_TRIANGLE_STRIP : GL_TRIANGLES);
        for (i = 0; i < n; i++)
        {
            j = (k == 0 || k == 3) ? i : idx[i];
            Core_Color4ub(&core, col[j * 4], col[j * 4 + 1], col[j * 4 + 2], col[j * 4 + 3]);
            if (k == 3)
                Core_Vertex3f(&core, pos4[j * 4] / pos4[j * 4 + 3], pos4[j * 4 + 1] / pos4[j * 4 + 3],
                              pos4[j * 4 + 2] / pos4[j * 4 + 3]);
            else
                Core_Vertex3f(&core, pos[j * 3], pos[j * 3 + 1], pos[j * 3 + 2]);
        }
        Core_End(&core);
        nb = CpDump(b, 4096);
        CHECK(na > 16);
        CHECK_INT(na, nb);
        CHECK(na == nb && memcmp(a, b, na * 4) == 0);
    }

    /* the attributes: float coordinates on unit 0, short ones on unit 3,
     * float normals -- glArrayElement without a vertex array sets them
     * alone (and must not read the vertex pointer: NULL here) */
    Fresh(1);
    Core_Enable(&core, MGL_ARRAY_TRANSFORMATIONS, 0);
    Core_TexCoordPointer(&core, 2, GL_FLOAT, 0, lst);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_ClientActiveTexture(&core, GL_TEXTURE0_ARB + 3);
    Core_TexCoordPointer(&core, 2, GL_SHORT, 0, lsst);
    Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
    Core_ClientActiveTexture(&core, GL_TEXTURE0_ARB);
    Core_NormalPointer(&core, GL_FLOAT, 0, lnrm);
    Core_EnableClientState(&core, GL_NORMAL_ARRAY, 1);
    Core_ArrayElement(&core, 2);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK(core.cur_st[0][0] == st[4] && core.cur_st[0][1] == st[5]);
    CHECK(core.cur_st[3][0] == (float) sst[4] && core.cur_st[3][1] == (float) sst[5]);
    CHECK(core.cur_normal[0] == nrm[6] && core.cur_normal[1] == nrm[7] && core.cur_normal[2] == nrm[8]);
    CHECK(core.ta[0].ptr == (const UBYTE *) lst && core.ta[3].ptr == (const UBYTE *) lsst);
    CHECK(core.na.ptr == (const UBYTE *) lnrm);
    /* switched back on, the same arrays are read as they are */
    Core_Enable(&core, MGL_ARRAY_TRANSFORMATIONS, 1);
    Core_TexCoordPointer(&core, 2, GL_FLOAT, 0, st);
    Core_ArrayElement(&core, 1);
    CHECK(core.cur_st[0][0] == st[2] && core.cur_st[0][1] == st[3]);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}


/* minigl.library 31, M1 (core31.c, 2026-12-12): the border colour through
 * glTexParameterfv/iv into PP_BORDER_COLOR at the next draw, the parameters
 * through the float path, their queries; the palette's sub-table and its
 * queries, round trip and errors. */
static int Near31(float got, float want)
{
    float d;

    d = got - want;
    return d < 0.002f && d > -0.002f;
}

static void test_v31_m1(void)
{
    UBYTE rgba[8 * 8 * 4];
    static const float border[4] = { 1.0f, 0.5f, 0.0f, 1.0f };
    LONG iborder[4];
    float v[4];
    ULONG n;
    ULONG i;
    /* glColorTable's GL_RGBA source is A, R, G, B (MiniGL's order) */
    static const UBYTE pal[4 * 4] = { 255, 10, 20, 30,  255, 40, 50, 60,  128, 70, 80, 90,  0, 1, 2, 3 };
    static const UBYTE sub[2 * 3] = { 100, 110, 120,  130, 140, 150 };
    UBYTE got[4 * 3];
    struct CoreTex *t;

    Fresh(1);
    for (i = 0; i < sizeof(rgba); i++)
        rgba[i] = (UBYTE) i;
    Core_BindTexture(&core, GL_TEXTURE_2D, 9);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    Core_Enable(&core, GL_TEXTURE_2D, 1);
    t = core.tex[9];
    CHECK(t != NULL);

    /* the border colour: A R G B bytes, read back as floats */
    Core31_TexParameterfv(&core, GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border);
    CHECK_INT(Core_GetError(&core), 0);
    CHECK_HEX(t->border, 0xffff8000UL);
    n = Core31_GetTexParameter(&core, GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, v);
    CHECK_INT(n, 4);
    CHECK(Near31(v[0], 1.0f) && Near31(v[1], 128.0f / 255.0f) && Near31(v[2], 0.0f) && Near31(v[3], 1.0f));
    /* and at the next draw, once the wrap clamps to it */
    Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
    Draw1();
    CHECK_HEX(LastReg(R_PP_BORDER_COLOR_0), 0xffff8000UL);
    /* a new colour reaches the register without another parameter */
    iborder[0] = 0; iborder[1] = 0x7fffffffL; iborder[2] = 0; iborder[3] = 0x7fffffffL;
    Core31_TexParameteriv(&core, GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, iborder);
    CHECK_HEX(t->border, 0xff00ff00UL);
    Draw1();
    CHECK_HEX(LastReg(R_PP_BORDER_COLOR_0), 0xff00ff00UL);
    /* a scalar through the float path, and back */
    Core31_TexParameterf(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (float) GL_LINEAR);
    n = Core31_GetTexParameter(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, v);
    CHECK_INT(n, 1);
    CHECK_INT((ULONG) v[0], GL_LINEAR);
    Core31_TexParameterf(&core, GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 3.6f);
    n = Core31_GetTexParameter(&core, GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, v);
    CHECK(n == 1 && Near31(v[0], 4.0f));
    CHECK_INT(Core_GetError(&core), 0);
    /* the errors: a colour through the scalar call, a target the core has not */
    Core31_TexParameterf(&core, GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, 1.0f);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    CHECK_INT(Core31_GetTexParameter(&core, 0x806f /* GL_TEXTURE_3D */, GL_TEXTURE_MIN_FILTER, v), 0);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    CHECK_INT(Core31_GetTexParameter(&core, GL_TEXTURE_2D, 0x1234, v), 0);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);

    /* the palette: a sub-table without a table is refused */
    Core31_ColorSubTable(&core, GL_TEXTURE_2D, 0, 1, GL_RGB, GL_UNSIGNED_BYTE, sub);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);
    Core_ColorTable(&core, GL_TEXTURE_2D, GL_RGBA, 4, GL_RGBA, GL_UNSIGNED_BYTE, pal);
    CHECK_INT(Core_GetError(&core), 0);
    Core31_ColorSubTable(&core, GL_TEXTURE_2D, 1, 2, GL_RGB, GL_UNSIGNED_BYTE, sub);
    CHECK_INT(Core_GetError(&core), 0);
    Core31_GetColorTable(&core, GL_TEXTURE_2D, GL_RGB, GL_UNSIGNED_BYTE, got);
    CHECK_INT(got[0], 10);  CHECK_INT(got[1], 20);  CHECK_INT(got[2], 30);
    CHECK_INT(got[3], 100); CHECK_INT(got[4], 110); CHECK_INT(got[5], 120);
    CHECK_INT(got[6], 130); CHECK_INT(got[7], 140); CHECK_INT(got[8], 150);
    CHECK_INT(got[9], 1);   CHECK_INT(got[10], 2);  CHECK_INT(got[11], 3);
    /* an RGB sub-table into an RGBA table: alpha GL's default, 1 */
    CHECK_INT(core.pal[1 * 4 + 3], 255);
    CHECK_INT(Core31_GetColorTableParameter(&core, GL_TEXTURE_2D, GL_COLOR_TABLE_WIDTH, v), 1);
    CHECK(Near31(v[0], 4.0f));
    CHECK_INT(Core31_GetColorTableParameter(&core, GL_TEXTURE_2D, GL_COLOR_TABLE_FORMAT, v), 1);
    CHECK_INT((ULONG) v[0], GL_RGBA);
    CHECK_INT(Core31_GetColorTableParameter(&core, GL_TEXTURE_2D, GL_COLOR_TABLE_ALPHA_SIZE, v), 1);
    CHECK(Near31(v[0], 8.0f));
    /* past the table's end: GL_INVALID_VALUE, nothing written */
    Core31_ColorSubTable(&core, GL_TEXTURE_2D, 3, 2, GL_RGB, GL_UNSIGNED_BYTE, sub);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    CHECK_INT(core.pal[3 * 4 + 0], 1);
    Core_Enable(&core, GL_TEXTURE_2D, 0);
}


/* minigl.library 31, M3 (core31.c): the caps through glEnable's unknown-cap
 * path, the logic op into RB3D_CNTL/ROPCNTL, the stipple rows flipped to the
 * card's lines, a clip plane into eye space and on to the TCL in clip space;
 * off again, the validate's own registers come back. */
static void test_v31_m3(void)
{
    UBYTE pat[128], back[128];
    static const double eq[4] = { 1.0, 0.0, 0.0, 0.5 };
    double got[4];
    ULONG i, k, row, hs[4];

    Fresh(1);
    Core31_Free(&core);
    /* the logic op: the cap, the mode, the registers */
    Core_Enable(&core, GL_BLEND, 1);
    Core_Enable(&core, GL_COLOR_LOGIC_OP, 1);
    CHECK_INT(Core_GetError(&core), 0);
    CHECK_INT(Core_IsEnabled(&core, GL_COLOR_LOGIC_OP), 1);
    CHECK_INT(Core31_Active(&core), 0);         /* the cap alone (GL_COPY): nothing to do */
    Core31_LogicOp(&core, GL_XOR);
    CHECK_INT(Core31_Active(&core), 1);
    CHECK_INT(Core31_LogicOpMode(&core), GL_XOR);
    Core31_LogicOp(&core, 0x1234);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    CHECK_INT(Core31_Prep(&core), R2_OK);
    CHECK_HEX(LastReg(R_RB3D_ROPCNTL), 6UL << 8);           /* XOR: the R200's 6 */
    CHECK(LastReg(R_RB3D_CNTL) & (1UL << 6));                /* ROP_ENABLE */
    CHECK(!(LastReg(R_RB3D_CNTL) & R_ALPHA_BLEND_ENABLE));   /* the op replaces blending */
    /* off: state.c tells nobody, the next prep puts the validate's back */
    Core_Enable(&core, GL_COLOR_LOGIC_OP, 0);
    CHECK_INT(Core31_Prep(&core), R2_OK);
    CHECK(!(LastReg(R_RB3D_CNTL) & (1UL << 6)));
    CHECK(LastReg(R_RB3D_CNTL) & R_ALPHA_BLEND_ENABLE);
    Core_Enable(&core, GL_BLEND, 0);

    /* the stipple: stored, read back, and the card's line k takes GL's row
     * (height - 1 - k) mod 32 */
    for (i = 0; i < 128; i++)
        pat[i] = (UBYTE) (i * 7 + 3);
    Core31_PolygonStipple(&core, pat);
    Core31_GetPolygonStipple(&core, back);
    CHECK(memcmp(pat, back, 128) == 0);
    Core_Enable(&core, GL_POLYGON_STIPPLE, 1);
    CHECK_INT(Core_IsEnabled(&core, GL_POLYGON_STIPPLE), 1);
    CHECK_INT(Core31_Prep(&core), R2_OK);
    CHECK(LastReg(R_RE_CNTL) & 1UL);                         /* STIPPLE_ENABLE */
    k = 31;
    row = (core.target.height - 1 - k) & 31UL;
    CHECK_HEX(LastReg(0x1ccc), ((ULONG) pat[4 * row] << 24) | ((ULONG) pat[4 * row + 1] << 16)
                               | ((ULONG) pat[4 * row + 2] << 8) | pat[4 * row + 3]);
    Draw1();
    {
        struct R2ChkState st;

        CHECK_INT(Checked(&st), R2CE_OK);                    /* the checker knows the rows (not up to 0.77) */
        CHECK(st.draws >= 1);
    }
    Core_Enable(&core, GL_POLYGON_STIPPLE, 0);
    CHECK_INT(Core31_Prep(&core), R2_OK);
    CHECK(!(LastReg(R_RE_CNTL) & 1UL));

    /* a clip plane: eye space with the identity modelview, clip space with
     * the identity projection -- the equation itself */
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core31_ClipPlane(&core, GL_CLIP_PLANE0, eq);
    Core31_GetClipPlane(&core, GL_CLIP_PLANE0, got);
    CHECK(got[0] == 1.0 && got[1] == 0.0 && got[2] == 0.0 && got[3] == 0.5);
    Core_Enable(&core, GL_CLIP_PLANE0, 1);
    CHECK_INT(Core_IsEnabled(&core, GL_CLIP_PLANE0), 1);
    CHECK_INT(Core_IsEnabled(&core, GL_CLIP_PLANE1), 0);
    CHECK_INT(Core31_Prep(&core), R2_OK);
    CHECK(LastReg(R_SE_TCL_UCP_VERT_BLEND_CTL) & (1UL << 2));    /* UCP_ENABLE_0 */
    (void) DrawStates(hs, 0);
    CHECK(NearF(vecmem[0x60 * 4 + 0], 1.0f) && NearF(vecmem[0x60 * 4 + 3], 0.5f));
    /* a scaling projection: the plane follows into clip space (p * P^-1) */
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_Scalef(&core, 2.0f, 1.0f, 1.0f);
    CHECK_INT(Core31_Prep(&core), R2_OK);
    (void) DrawStates(hs, 0);
    CHECK(NearF(vecmem[0x60 * 4 + 0], 0.5f) && NearF(vecmem[0x60 * 4 + 3], 0.5f));
    Core_Enable(&core, GL_CLIP_PLANE0, 0);
    Draw1();
    CHECK(!(LastReg(R_SE_TCL_UCP_VERT_BLEND_CTL) & (1UL << 2)));

    /* an unknown cap is still GL_INVALID_ENUM */
    Core_Enable(&core, 0x1234, 1);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core31_Free(&core);
}


/* minigl.library 31, M5 (core31.c): S3TC blocks into the heap in Mesa's
 * layout -- levels one after the other, a block row at least 32 bytes --
 * the texture tex13.c's (x13), texel uploads refused, sub-blocks in place */
static void test_v31_m5(void)
{
    UBYTE d[32], s[8], rgba[4 * 4 * 4];
    struct CoreTex *t;
    const ULONG *w;
    ULONG i, want;

    Fresh(1);
    for (i = 0; i < sizeof(d); i++)
        d[i] = (UBYTE) (i * 5 + 1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 11);
    /* 8 x 8 DXT1: 2 x 2 blocks of 8 bytes */
    Core31_CompressedTexImage2D(&core, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 8, 0, 32, d);
    CHECK_INT(Core_GetError(&core), 0);
    t = core.tex[11];
    CHECK(t != NULL && Core31_IsCompressed(t));
    CHECK_HEX(t->hwfmt, 12UL);                  /* TXFORMAT_DXT1, no alpha */
    CHECK_INT(t->x13, 1);
    CHECK_INT(t->pitch[0], 32);                 /* 16 bytes of blocks, rows of 32 */
    CHECK_INT(t->lofs[1], 64);                  /* two block rows */
    CHECK_INT(t->lofs[2], 96);
    CHECK_INT(t->lofs[3], 128);
    CHECK_INT(t->bytes, 160);
    CHECK_INT(t->levels, 1);
    /* the bytes in their order (with tex_swap the word as loaded) */
    w = core.heap.cpu + (t->gpu - core.heap.gpu) / 4;
    want = ((ULONG) d[0] << 24) | ((ULONG) d[1] << 16) | ((ULONG) d[2] << 8) | d[3];
    CHECK_HEX(w[0], core.tex_swap ? want : ((want >> 24) | ((want >> 8) & 0xff00UL)
                                           | ((want << 8) & 0xff0000UL) | (want << 24)));
    /* the second block row starts at the pitch, not at 16 */
    want = ((ULONG) d[16] << 24) | ((ULONG) d[17] << 16) | ((ULONG) d[18] << 8) | d[19];
    CHECK_HEX(w[8], core.tex_swap ? want : ((want >> 24) | ((want >> 8) & 0xff00UL)
                                           | ((want << 8) & 0xff0000UL) | (want << 24)));
    /* a sub-block: the block at (4, 4) */
    for (i = 0; i < sizeof(s); i++)
        s[i] = (UBYTE) (0xa0 + i);
    Core31_CompressedTexSubImage2D(&core, GL_TEXTURE_2D, 0, 4, 4, 4, 4, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, s);
    CHECK_INT(Core_GetError(&core), 0);
    want = 0xa0a1a2a3UL;
    CHECK_HEX(w[10], core.tex_swap ? want : 0xa3a2a1a0UL);
    /* level 1 (4 x 4): one block */
    Core31_CompressedTexImage2D(&core, GL_TEXTURE_2D, 1, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 4, 4, 0, 8, s);
    CHECK_INT(Core_GetError(&core), 0);
    CHECK_INT(t->levels, 3);
    /* the refusals */
    Core31_CompressedTexImage2D(&core, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 8, 0, 31, d);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    Core31_CompressedTexImage2D(&core, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 12, 8, 0, 48, d);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);       /* not a power of two */
    Core31_CompressedTexSubImage2D(&core, GL_TEXTURE_2D, 0, 2, 0, 4, 4, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, s);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);   /* not on a block */
    for (i = 0; i < sizeof(rgba); i++)
        rgba[i] = (UBYTE) i;
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    CHECK_INT(Core_GetError(&core), GL_INVALID_OPERATION);   /* texels into blocks */
    /* colours again: a plain texture, no longer compressed */
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    CHECK_INT(Core_GetError(&core), 0);
    CHECK(!Core31_IsCompressed(core.tex[11]));
    /* DXT5: alpha in the map, 16-byte blocks */
    Core_BindTexture(&core, GL_TEXTURE_2D, 12);
    Core31_CompressedTexImage2D(&core, GL_TEXTURE_2D, 0, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 4, 4, 0, 16, d);
    CHECK_INT(Core_GetError(&core), 0);
    CHECK_HEX(core.tex[12]->hwfmt, 15UL | R_TXFORMAT_ALPHA_IN_MAP);

    /* a draw with each kind passes the checker, whole chains too (it
     * refused every compressed texture up to 0.77) */
    {
        static const ULONG kind[4] = { GL_COMPRESSED_RGB_S3TC_DXT1_EXT, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT,
                                       GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT };
        struct R2ChkState st;
        static UBYTE zero[32 * 32];
        ULONG n, size, chain;

        for (chain = 0; chain < 2; chain++)
        {
            Fresh(1);
            Core_Enable(&core, GL_TEXTURE_2D, 1);
            for (i = 0; i < 4; i++)
            {
                Core_BindTexture(&core, GL_TEXTURE_2D, 20 + i);
                Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                                   chain ? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR);
                for (n = 0; n < (chain ? 6UL : 1UL); n++)
                {
                    size = ((32UL >> n) + 3) / 4;
                    size *= size * (i < 2 ? 8 : 16);
                    Core31_CompressedTexImage2D(&core, GL_TEXTURE_2D, (LONG) n, kind[i], 32 >> n, 32 >> n, 0,
                                                (LONG) size, zero);
                }
                CHECK_INT(Core_GetError(&core), 0);
                Draw1();
            }
            CHECK_INT(Checked(&st), R2CE_OK);
            CHECK(st.draws >= 4);
            CHECK_HEX(LastReg(R_PP_TXFORMAT_0) & 0x1f, 15UL);
        }
    }
}

/* minigl 31 M4: stencil -- the state, the Z24S8 buffer from the heap when
 * the library switches, the registers around a draw (Z24S8 with the
 * stencil, then the validate's Z16 values back), a draw that passes by,
 * the clear's stencil, a rebase, the block back at the end */
static void test_v31_m4(void)
{
    struct R2ChkState st;
    ULONG used, z, bytes, n0;
    float f[4];

    Fresh(1);
    Core31_Free(&core);
    CHECK_INT(Core31_StencilWanted(&core), 0);
    CHECK_INT(Core31_Z24On(&core), 0);
    Core31_StencilQuery(&core, GL_STENCIL_BITS, f);
    CHECK(f[0] == 8.0f);
    Core31_StencilQuery(&core, GL_DEPTH_BITS, f);
    CHECK(f[0] == 16.0f);
    Core31_StencilFunc(&core, GL_EQUAL, 1, 0x10f);
    Core31_StencilOp(&core, GL_KEEP, GL_INCR_WRAP, GL_REPLACE);
    Core31_StencilMask(&core, 0xf0);
    Core31_ClearStencil(&core, 0x1a5);
    CHECK_INT(Core_GetError(&core), 0);
    Core31_StencilOp(&core, GL_KEEP, 0x1234, GL_KEEP);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    Core31_StencilFunc(&core, 0x1234, 0, 0);
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);
    CHECK_INT(Core31_StencilWanted(&core), 1);
    CHECK_INT(Core31_StencilQuery(&core, GL_STENCIL_CLEAR_VALUE, f), 1);
    CHECK(f[0] == 165.0f);                              /* 0x1a5 masked to 8 bits */
    Core31_StencilQuery(&core, GL_STENCIL_VALUE_MASK, f);
    CHECK(f[0] == 15.0f);
    Core31_StencilQuery(&core, GL_STENCIL_PASS_DEPTH_FAIL, f);
    CHECK(f[0] == (float) GL_INCR_WRAP);
    used = core.heap.used;
    CHECK_INT(Core31_Z24(&core), GL_NO_ERROR);
    CHECK_INT(Core31_StencilWanted(&core), 0);
    bytes = core.target.depth_pitch * ((core.target.height + 15) & ~15UL) * 4;
    CHECK_INT(Core31_Z24Bytes(&core), bytes);
    CHECK_INT(core.heap.used - used, bytes);
    CHECK_HEX(core.target.depth_gpu & 4095UL, 0);
    CHECK(core.target.depth_gpu >= core.heap.gpu && core.target.depth_gpu + bytes <= core.heap.gpu + core.heap.size);
    Core31_StencilQuery(&core, GL_DEPTH_BITS, f);
    CHECK(f[0] == 24.0f);
    /* 0.71: no X31 hooks for stencil -- every validate takes the wide copy,
     * whose Core31_Validate24 sends the buffer's registers */
    CHECK_INT(Core31_Active(&core), 0);
    CHECK(core.comb_x & COMB_X_Z24);

    /* stencil off, a plain draw (as a display list's or GLU's): Z24S8's
     * format, the test ALWAYS, no STENCIL_ENABLE */
    Core_Enable(&core, GL_DEPTH_TEST, 1);
    Draw1();
    z = LastReg(R_RB3D_ZSTENCILCNTL);
    CHECK_HEX(z & 0xfUL, R_DEPTH_FORMAT_24BIT_INT_Z);
    CHECK_HEX(z & (7UL << 12), R_STENCIL_TEST_ALWAYS);
    CHECK(!(LastReg(R_RB3D_CNTL) & R_STENCIL_ENABLE));
    CHECK(LastReg(R_RB3D_CNTL) & R_Z_ENABLE);
    CHECK_HEX(LastReg(R_RB3D_DEPTHOFFSET), core.target.depth_gpu);
    memset(&st, 0, sizeof(st));
    CHECK_INT(Checked(&st), R2CE_OK);
    /* the next validate, nothing changed: not a dword */
    n0 = (ULONG) (cs.ptr - stream);
    CHECK_INT(Core_Validate(&core), R2_OK);
    CHECK_INT((ULONG) (cs.ptr - stream), n0);

    /* stencil on (glEnable through lib/rglsmooth.c: Core31_StencilCap) */
    Core_Enable(&core, GL_STENCIL_TEST, 1);
    Core31_StencilCap(&core);
    Core_DepthFunc(&core, GL_LEQUAL);
    Draw1();
    z = LastReg(R_RB3D_ZSTENCILCNTL);
    CHECK_HEX(z & 0xfUL, R_DEPTH_FORMAT_24BIT_INT_Z);
    CHECK_HEX((z >> 4) & 7UL, 2);                       /* depth LEQUAL */
    CHECK_HEX((z >> 12) & 7UL, 3);                      /* GL_EQUAL: the R200's 3 */
    CHECK_HEX((z >> 16) & 7UL, 0);                      /* fail KEEP */
    CHECK_HEX((z >> 24) & 7UL, 6);                      /* zfail INCR_WRAP */
    CHECK_HEX((z >> 20) & 7UL, 2);                      /* zpass REPLACE */
    CHECK_HEX(LastReg(R_RB3D_STENCILREFMASK), 1UL | (0x0fUL << 16) | (0xf0UL << 24));
    CHECK(LastReg(R_RB3D_CNTL) & R_STENCIL_ENABLE);
    CHECK(LastReg(R_RB3D_CNTL) & R_Z_ENABLE);
    memset(&st, 0, sizeof(st));
    CHECK_INT(Checked(&st), R2CE_OK);
    /* a stencil call between draws: its registers at the next one */
    Core31_StencilFunc(&core, GL_NOTEQUAL, 7, 0xff);
    Draw1();
    CHECK_HEX((LastReg(R_RB3D_ZSTENCILCNTL) >> 12) & 7UL, 6);   /* GL_NOTEQUAL: the R200's 6 */
    CHECK_HEX(LastReg(R_RB3D_STENCILREFMASK), 7UL | (0xffUL << 16) | (0xf0UL << 24));
    /* the test off: STENCIL_ENABLE gone, the 24-bit format stays */
    Core_Enable(&core, GL_STENCIL_TEST, 0);
    Core31_StencilCap(&core);
    Draw1();
    CHECK(!(LastReg(R_RB3D_CNTL) & R_STENCIL_ENABLE));
    CHECK_HEX(LastReg(R_RB3D_ZSTENCILCNTL) & 0xfUL, R_DEPTH_FORMAT_24BIT_INT_Z);
    CHECK_HEX(LastReg(R_RB3D_ZSTENCILCNTL) & (7UL << 12), R_STENCIL_TEST_ALWAYS);
    /* glPolygonOffset's units in steps of the 24-bit buffer */
    Core_PolygonOffset(&core, 1.0f, 2.0f);
    Core_Enable(&core, GL_POLYGON_OFFSET_FILL, 1);
    Draw1();
    CHECK_HEX(LastReg(R_SE_ZBIAS_CONSTANT), R2Cs_FloatBits(2.0f / 16777215.0f));
    CHECK_HEX(LastReg(R_SE_ZBIAS_FACTOR), R2Cs_FloatBits(1.0f));
    Core_Enable(&core, GL_POLYGON_OFFSET_FILL, 0);
    Core_Enable(&core, GL_STENCIL_TEST, 1);
    Core31_StencilCap(&core);
    Core31_StencilFunc(&core, GL_EQUAL, 1, 0x10f);
    Draw1();

    /* under a program the registers go out ahead of its validate
     * (Core31_ProgPre, from VProg_Prepare), the blocks taken off */
    Core_DepthFunc(&core, GL_LESS);
    Core31_ProgPre(&core);
    z = LastReg(R_RB3D_ZSTENCILCNTL);
    CHECK_HEX(z & 0xfUL, R_DEPTH_FORMAT_24BIT_INT_Z);
    CHECK_HEX((z >> 4) & 7UL, 1);                       /* depth LESS */
    CHECK_HEX(LastReg(R_RB3D_STENCILREFMASK), 1UL | (0x0fUL << 16) | (0xf0UL << 24));
    CHECK(!(core.dirty & D_ZSTENCIL));
    /* the defaults due: nothing yet (they would overwrite it), all at the next */
    core.dirty |= D_INIT;
    n0 = (ULONG) (cs.ptr - stream);
    Core31_ProgPre(&core);
    CHECK_INT((ULONG) (cs.ptr - stream), n0);
    CHECK_INT(Core_Validate(&core), R2_OK);
    CHECK(!(core.dirty & (D_INIT | D_ZSTENCIL)));
    n0 = (ULONG) (cs.ptr - stream);
    Core31_ProgPre(&core);
    CHECK((ULONG) (cs.ptr - stream) > n0);
    CHECK_HEX(LastReg(R_RB3D_ZSTENCILCNTL) & 0xfUL, R_DEPTH_FORMAT_24BIT_INT_Z);
    CHECK(LastReg(R_RB3D_CNTL) & R_STENCIL_ENABLE);
    memset(&st, 0, sizeof(st));
    CHECK_INT(Checked(&st), R2CE_OK);

    /* the clear: stencil REPLACEd through the write mask, Z24S8's format */
    Core_Clear(&core, GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    z = LastReg(R_RB3D_ZSTENCILCNTL);
    CHECK_HEX(z & 0xfUL, R_DEPTH_FORMAT_24BIT_INT_Z);
    CHECK_HEX((z >> 20) & 7UL, 2);
    CHECK(z & R_Z_WRITE_ENABLE);
    CHECK_HEX(LastReg(R_RB3D_STENCILREFMASK), 0xa5UL | (0xffUL << 16) | (0xf0UL << 24));
    CHECK(LastReg(R_RB3D_CNTL) & R_STENCIL_ENABLE);
    memset(&st, 0, sizeof(st));
    CHECK_INT(Checked(&st), R2CE_OK);
    /* stencil alone: no depth writes */
    Core_Clear(&core, GL_STENCIL_BUFFER_BIT);
    CHECK(!(LastReg(R_RB3D_ZSTENCILCNTL) & R_Z_WRITE_ENABLE));
    CHECK(!(LastReg(R_RB3D_CNTL) & R_Z_ENABLE));

    /* a rebase points the target at the card's buffer: the next validate
     * back at ours, with the 24-bit format and the stencil again */
    core.target.depth_gpu = DEPTH_GPU;
    core.dirty |= D_TARGET;
    Draw1();
    CHECK(core.target.depth_gpu != DEPTH_GPU);
    CHECK_HEX(LastReg(R_RB3D_DEPTHOFFSET), core.target.depth_gpu);
    CHECK_HEX(LastReg(R_RB3D_ZSTENCILCNTL) & 0xfUL, R_DEPTH_FORMAT_24BIT_INT_Z);
    CHECK(LastReg(R_RB3D_CNTL) & R_STENCIL_ENABLE);
    memset(&st, 0, sizeof(st));
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_INT(Core_GetError(&core), 0);

    /* the end: the block back to the heap, the narrow validate again */
    Core31_Free(&core);
    CHECK_INT(core.heap.used, used);
    CHECK(!(core.comb_x & COMB_X_Z24));
}

/* minigl 31 M8: a framebuffer object's target -- the texture level as the
 * colour buffer, a Z16 buffer from the heap, drawn upright (viewport,
 * scissor, front face), the checker's view, the card's rebase taken as the
 * window's, no depth attached (ours, its test off), the way back */
static void test_v31_m8(void)
{
    static UBYTE px[64 * 64 * 4];
    struct R2ChkState st;
    struct CoreTex *t;
    ULONG w, h, f, zoff, zpitch, used, v;
    float fy;

    Fresh(1);
    Core31_Free(&core);
    Core_BindTexture(&core, GL_TEXTURE_2D, 40);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    Core_BindTexture(&core, GL_TEXTURE_2D, 41);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_LUMINANCE, 64, 64, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, px);
    Core_BindTexture(&core, GL_TEXTURE_2D, 0);
    CHECK_INT(Core_GetError(&core), 0);
    t = core.tex[40];
    f = Core31_FboFormat(&core, 40, 0, &w, &h);
    CHECK_HEX(f, R_COLOR_FORMAT_ARGB8888);
    CHECK(w == 64 && h == 64);
    CHECK_INT(Core31_FboFormat(&core, 41, 0, &w, &h), 0);          /* luminance: not drawn into */
    CHECK_INT(Core31_FboFormat(&core, 40, 1, &w, &h), 0);          /* no level 1 */
    zpitch = 64;
    used = core.heap.used;
    zoff = Heap_Alloc(&core, zpitch * 64 * 2, 4096);
    CHECK(zoff != 0xffffffffUL);
    CHECK_INT(Core31_FboOn(&core, 40, 0, zoff, zpitch), GL_NO_ERROR);
    CHECK_INT(Core31_FboBound(&core), 40);
    CHECK_INT(Core31_Active(&core), 1);
    CHECK_HEX(core.target.color_gpu, t->gpu);
    CHECK_INT(core.target.color_pitch, 64);
    CHECK(core.target.width == 64 && core.target.height == 64);
    CHECK_HEX(core.target.depth_gpu, core.heap.gpu + zoff);

    /* a draw: into the texture, upright */
    Core_Viewport(&core, 0, 0, 64, 64);
    Core_Enable(&core, GL_DEPTH_TEST, 1);
    Core_Enable(&core, GL_SCISSOR_TEST, 1);
    Core_Scissor(&core, 4, 8, 16, 32);
    Core_FrontFace(&core, GL_CCW);
    CHECK_INT(Core31_Prep(&core), R2_OK);
    Draw1();
    CHECK_HEX(LastReg(R_RB3D_COLOROFFSET), t->gpu);
    CHECK_HEX(LastReg(R_RB3D_DEPTHOFFSET), core.heap.gpu + zoff);
    v = LastReg(R_SE_VPORT_XSCALE + 8);                 /* YSCALE: +h/2, not flipped */
    memcpy(&fy, &v, 4);
    CHECK(fy == 32.0f);
    CHECK_HEX(LastReg(R_RE_TOP_LEFT), 4UL | (8UL << 16));
    CHECK_HEX(LastReg(R_RE_WIDTH_HEIGHT), 19UL | (39UL << 16));
    CHECK(!(LastReg(R_SE_CNTL) & R_FFACE_CULL_CCW));    /* CCW the other way round */
    CHECK(LastReg(R_RB3D_CNTL) & R_Z_ENABLE);
    memset(&st, 0, sizeof(st));
    CHECK_INT(Checked(&st), R2CE_OK);
    /* the clear: its box upright too */
    Core_Clear(&core, GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    CHECK_HEX(LastReg(R_RE_TOP_LEFT), 4UL | (8UL << 16));
    memset(&st, 0, sizeof(st));
    CHECK_INT(Checked(&st), R2CE_OK);

    /* the card's rebase writes its addresses: the window's, the FBO's back */
    core.target.color_gpu = COLOR_GPU + 0x2000;
    core.target.depth_gpu = DEPTH_GPU + 0x2000;
    core.dirty |= D_TARGET;
    CHECK_INT(Core31_Prep(&core), R2_OK);
    CHECK_HEX(core.target.color_gpu, t->gpu);
    Draw1();
    CHECK_HEX(LastReg(R_RB3D_COLOROFFSET), t->gpu);

    /* off: flushed, the window's target as the rebase left it */
    Core31_FboOff(&core);
    CHECK_HEX(LastReg(R_RB3D_DSTCACHE_CTLSTAT), R_RB3D_DC_FLUSH_ALL);
    CHECK_HEX(core.target.color_gpu, COLOR_GPU + 0x2000);
    CHECK_HEX(core.target.depth_gpu, DEPTH_GPU + 0x2000);
    CHECK(core.target.width == W_ && core.target.height == H_);
    CHECK_INT(Core31_FboBound(&core), 0);
    core.target.color_gpu = COLOR_GPU;
    core.target.depth_gpu = DEPTH_GPU;
    core.dirty |= D_TARGET;
    Draw1();
    v = LastReg(R_SE_VPORT_XSCALE + 8);
    memcpy(&fy, &v, 4);
    CHECK(fy < 0.0f);                                   /* the window: flipped again */

    /* no depth attached: ours, its test off even with GL_DEPTH_TEST on */
    CHECK_INT(Core31_FboOn(&core, 40, 0, 0xffffffffUL, 0), GL_NO_ERROR);
    CHECK(core.heap.used > used + zpitch * 64 * 2);
    CHECK_INT(Core31_Prep(&core), R2_OK);
    Draw1();
    CHECK(!(LastReg(R_RB3D_CNTL) & R_Z_ENABLE));
    memset(&st, 0, sizeof(st));
    CHECK_INT(Checked(&st), R2CE_OK);
    Core31_FboOff(&core);
    Heap_Free(&core, zoff);
    CHECK_INT(core.heap.used, used);

    /* the texture deleted while bound: the window again at the next draw */
    CHECK_INT(Core31_FboOn(&core, 40, 0, 0xffffffffUL, 0), GL_NO_ERROR);
    {
        ULONG name = 40;

        Core_DeleteTextures(&core, 1, &name);
    }
    CHECK_INT(Core31_Prep(&core), R2_OK);
    CHECK_INT(Core31_FboBound(&core), 0);
    CHECK_HEX(core.target.color_gpu, COLOR_GPU);
    CHECK_INT(Core_GetError(&core), 0);
    Core_Enable(&core, GL_SCISSOR_TEST, 0);
    Core_Enable(&core, GL_DEPTH_TEST, 0);
}

/* minigl 31 M10: the accumulation buffer's core half -- its size, the
 * clear value clamped, glClear's bit inside the scissor box only */
static void test_v31_m10(void)
{
    WORD *a;
    ULONG w, h;
    LONG x, y, aw, ah;

    Fresh(1);
    Core31_Free(&core);
    a = Core31_AccumBuf(&core, &w, &h);
    CHECK(a != NULL && w == W_ && h == H_);
    if (a == NULL)
        return;
    CHECK_INT(a[0], 0);
    Core31_ClearAccum(&core, 0.25f, -2.0f, 1.5f, 0.0f);
    Core_Enable(&core, GL_SCISSOR_TEST, 1);
    Core_Scissor(&core, 10, 20, 4, 2);
    CHECK_INT(Core31_AccumArea(&core, &x, &y, &aw, &ah), 1);
    CHECK(x == 10 && y == 20 && aw == 4 && ah == 2);
    Core_Clear(&core, GL_ACCUM_BUFFER_BIT);
    CHECK_INT(Core_GetError(&core), 0);
    CHECK_INT(a[(20 * W_ + 10) * 4], CORE31_ACC_ONE / 4);
    CHECK_INT(a[(20 * W_ + 10) * 4 + 1], -CORE31_ACC_ONE);      /* -2 clamped to -1 */
    CHECK_INT(a[(20 * W_ + 10) * 4 + 2], CORE31_ACC_ONE);       /* 1.5 clamped to 1 */
    CHECK_INT(a[(21 * W_ + 13) * 4], CORE31_ACC_ONE / 4);
    CHECK_INT(a[(20 * W_ + 14) * 4], 0);                        /* outside the box */
    CHECK_INT(a[(22 * W_ + 10) * 4], 0);
    Core_Scissor(&core, 10, 20, 0, 2);
    CHECK_INT(Core31_AccumArea(&core, &x, &y, &aw, &ah), 0);    /* an empty box */
    Core_Enable(&core, GL_SCISSOR_TEST, 0);
    CHECK_INT(Core31_AccumArea(&core, &x, &y, &aw, &ah), 1);
    CHECK(x == 0 && y == 0 && aw == W_ && ah == H_);
    Core31_Free(&core);
}

/* The texel cache after texture.c's sub-image (v31-texel): texture.c leaves
 * the units alone (its bytes are GLQuake's), Core31_SubImaged then marks
 * every unit drawing the active unit's texture -- its own registers and
 * TXOFFSET's shadow, nothing else */
static void test_v31_texel(void)
{
    static const UBYTE px[4 * 4 * 4] = { 0 };
    ULONG u;

    Fresh(1);
    Core_BindTexture(&core, GL_TEXTURE_2D, 7);
    Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    Core_ActiveTexture(&core, GL_TEXTURE1_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 7);          /* the same texture on unit 1 */
    Core_ActiveTexture(&core, GL_TEXTURE2_ARB);
    Core_BindTexture(&core, GL_TEXTURE_2D, 8);          /* another one on unit 2 */
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    core.dirty = 0;
    for (u = 0; u < CORE_UNITS; u++)
        core.hw_tex[u][6] = 0x1000UL + u;               /* as if sent */
    Core_TexSubImage2D(&core, GL_TEXTURE_2D, 0, 1, 1, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, px);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    CHECK_INT(core.dirty & (0x3fUL * D_TEX0), 0);       /* texture.c: nothing (the gap) */
    CHECK_INT(core.hw_tex[0][6], 0x1000);
    Core31_SubImaged(&core);
    CHECK_INT(core.dirty, D_TEX0 | (D_TEX0 << 1));      /* units 0 and 1, nothing else */
    CHECK_INT(core.hw_tex[0][6], 0xffffffffUL);
    CHECK_INT(core.hw_tex[1][6], 0xffffffffUL);
    CHECK_INT(core.hw_tex[2][6], 0x1002);               /* unit 2 draws texture 8 */
}

/* minigl 31 M8: glReadPixels and the copies read a bound framebuffer object,
 * its texture level in the heap (2026-12-12: GLBench's tex.fbo.pingpong
 * read the window's corner on Hamiller). Both byte orders of the heap. */
static ULONG fr_rows[4][8];
static LONG fr_first;
static ULONG fr_count;

static void FrRow(APTR ud, LONG row, const ULONG *argb)
{
    ULONG i;

    (void) ud;
    if (fr_count == 0)
        fr_first = row;
    if (fr_count < 4)
        for (i = 0; i < 8; i++)
            fr_rows[fr_count][i] = argb[i];
    fr_count++;
}

static ULONG Exp5(ULONG v)
{
    v >>= 3;
    return (v << 3) | (v >> 2);
}

static ULONG Exp6(ULONG v)
{
    v >>= 2;
    return (v << 2) | (v >> 4);
}

static void test_v31_fboread(void)
{
    static UBYTE px[64 * 64 * 4];
    ULONG buf[8];
    ULONG x, y, i, sw, r, g, b, want;
    UBYTE *p;

    for (y = 0; y < 64; y++)
        for (x = 0; x < 64; x++)
        {
            p = px + (y * 64 + x) * 4;
            p[0] = (UBYTE) (x * 4);
            p[1] = (UBYTE) (y * 4);
            p[2] = 0x5a;
            p[3] = (UBYTE) (0xc0 + x);
        }
    for (sw = 0; sw < 2; sw++)
    {
        Fresh(1);
        Core31_Free(&core);
        core.tex_swap = sw;
        Core_BindTexture(&core, GL_TEXTURE_2D, 40);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        Core_BindTexture(&core, GL_TEXTURE_2D, 41);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB5, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        Core_BindTexture(&core, GL_TEXTURE_2D, 42);
        Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGB8, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
        Core_BindTexture(&core, GL_TEXTURE_2D, 0);
        CHECK_INT(Core_GetError(&core), 0);

        /* none bound: nothing read */
        fr_count = 0;
        CHECK_INT(Core31_FboRead(&core, 0, 4, 0, 1, buf, FrRow, NULL), 0);
        CHECK_INT(fr_count, 0);

        /* RGBA8: the texels as uploaded, rows from GL's y 0, after the
         * destination cache's flush */
        CHECK_INT(Core31_FboOn(&core, 40, 0, 0xffffffffUL, 0), GL_NO_ERROR);
        fr_count = 0;
        CHECK_INT(Core31_FboRead(&core, 3, 7, 5, 7, buf, FrRow, NULL), 1);
        CHECK_HEX(LastReg(R_RB3D_DSTCACHE_CTLSTAT), R_RB3D_DC_FLUSH_ALL);
        CHECK_INT(fr_count, 2);
        CHECK_INT(fr_first, 5);
        for (y = 0; y < 2; y++)
            for (i = 0; i < 4; i++)
                CHECK_HEX(fr_rows[y][i], ((0xc0UL + 3 + i) << 24) | (((3 + i) * 4UL) << 16)
                                         | (((5 + y) * 4UL) << 8) | 0x5aUL);
        /* outside the level, or an empty box: nothing */
        fr_count = 0;
        CHECK_INT(Core31_FboRead(&core, 60, 65, 0, 1, buf, FrRow, NULL), 0);
        CHECK_INT(Core31_FboRead(&core, 4, 4, 0, 1, buf, FrRow, NULL), 0);
        CHECK_INT(fr_count, 0);
        Core31_FboOff(&core);

        /* RGB565: even and odd texels from their halves, alpha 1 */
        CHECK_INT(Core31_FboOn(&core, 41, 0, 0xffffffffUL, 0), GL_NO_ERROR);
        fr_count = 0;
        CHECK_INT(Core31_FboRead(&core, 9, 14, 30, 31, buf, FrRow, NULL), 1);
        CHECK_INT(fr_count, 1);
        for (i = 0; i < 5; i++)
        {
            r = Exp5((9 + i) * 4);
            g = Exp6(30 * 4);
            b = Exp5(0x5a);
            want = 0xff000000UL | (r << 16) | (g << 8) | b;
            CHECK_HEX(fr_rows[0][i], want);
        }
        Core31_FboOff(&core);

        /* RGB8 (no alpha in the map): alpha reads 1 */
        CHECK_INT(Core31_FboOn(&core, 42, 0, 0xffffffffUL, 0), GL_NO_ERROR);
        fr_count = 0;
        CHECK_INT(Core31_FboRead(&core, 0, 2, 63, 64, buf, FrRow, NULL), 1);
        CHECK_HEX(fr_rows[0][1], 0xff000000UL | (4UL << 16) | ((63UL * 4) << 8) | 0x5aUL);
        Core31_FboOff(&core);
        CHECK_INT(Core_GetError(&core), 0);
    }
}

/* minigl 31 M9: vertex blending (the TCL's) and the matrix palette (the
 * CPU's) -- the state and its errors, MODELVIEW1 swapped through the
 * core's stack, a blended draw's packet (the weights after x, y, z, the
 * blend's registers in effect and back after), a palette draw's vertices
 * moved into eye space with the identity as modelview. */
static ULONG ImmdAt(ULONG start, ULONG *nv, ULONG *vd, ULONG *fmt0, ULONG *ctl, ULONG *sel0)
{
    ULONG i, n, h, k, reg;

    n = (ULONG) (cs.ptr - stream);
    *fmt0 = *ctl = *sel0 = 0xdeadbeefUL;
    for (i = 0; i < n; i += (R2_PKT_TYPE(h) == 2) ? 1 : 2 + R2_PKT_COUNT(h))
    {
        h = V(i);
        if (R2_PKT_TYPE(h) == 0)
        {
            for (k = 0; k <= R2_PKT_COUNT(h); k++)
            {
                reg = R2_PKT0_ONE_REG_WR(h) ? R2_PKT0_REG(h) : R2_PKT0_REG(h) + 4 * k;
                if (reg == R_SE_VTX_FMT_0)
                    *fmt0 = V(i + 1 + k);
                else if (reg == R_SE_TCL_UCP_VERT_BLEND_CTL)
                    *ctl = V(i + 1 + k);
                else if (reg == R_SE_TCL_MATRIX_SEL_0)
                    *sel0 = V(i + 1 + k);
            }
        }
        else if (R2_PKT_TYPE(h) == 3 && i >= start && R2_PKT3_OPCODE(h) == R2_OP_3D_DRAW_IMMD_2)
        {
            *nv = V(i + 1) >> 16;
            *vd = (*nv != 0) ? R2_PKT_COUNT(h) / *nv : 0;
            return i + 2;
        }
    }
    *nv = *vd = 0;
    return 0;
}

static void test_v31_m9(void)
{
    struct R2ChkState st;
    float w[4], v[16];
    ULONG ix[4], on, start, at, nv, vd, fmt0, ctl, sel0, i;

    Fresh(1);
    Core31_Free(&core);
    /* the caps, the count, the weights and their errors */
    CHECK_INT(Core31_VbOn(&core), 0);
    CHECK_INT(Core31_Enable(&core, GL_VERTEX_BLEND_ARB, 1), 1);
    CHECK_INT(Core31_IsEnabled(&core, GL_VERTEX_BLEND_ARB, &on), 1);
    CHECK_INT(on, 1);
    CHECK_INT(Core31_VbOn(&core), 1);
    Core31_VertexBlend(&core, 0);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    Core31_VertexBlend(&core, 5);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    Core31_VertexBlend(&core, 2);
    CHECK_INT(Core_GetError(&core), 0);
    CHECK_INT(Core31_VbQuery(&core, GL_ACTIVE_VERTEX_UNITS_ARB, v), 1);
    CHECK(v[0] == 2.0f);
    CHECK_INT(Core31_VbQuery(&core, GL_MAX_VERTEX_UNITS_ARB, v), 1);
    CHECK(v[0] == 4.0f);
    w[0] = 0.25f;
    w[1] = 0.75f;
    w[2] = w[3] = 0.5f;
    Core31_Weights(&core, 2, w);
    CHECK_INT(Core31_VbQuery(&core, GL_CURRENT_WEIGHT_ARB, v), 4);
    CHECK(v[0] == 0.25f && v[1] == 0.75f && v[2] == 0.0f && v[3] == 0.0f);
    CHECK_INT(Core31_Enable(&core, GL_WEIGHT_SUM_UNITY_ARB, 1), 1);
    w[0] = 0.125f;
    Core31_Weights(&core, 1, w);                        /* the second: 1 - 0.125 */
    CHECK_INT(Core31_VbQuery(&core, GL_CURRENT_WEIGHT_ARB, v), 4);
    CHECK(v[0] == 0.125f && v[1] == 0.875f && v[2] == 0.0f);
    Core31_Weights(&core, 4, w);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);  /* all four with SUM_UNITY */
    /* four matrix indices are fine with it (2026-12-23), five never */
    ix[0] = 3;
    ix[1] = 1;
    ix[2] = 0;
    ix[3] = 2;
    Core31_MatrixIndices(&core, 4, ix);
    CHECK_INT(Core_GetError(&core), 0);
    CHECK_INT(Core31_VbQuery(&core, GL_CURRENT_MATRIX_INDEX_ARB, v), 4);
    CHECK(v[0] == 3.0f && v[1] == 1.0f && v[2] == 0.0f && v[3] == 2.0f);
    Core31_MatrixIndices(&core, 5, ix);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    CHECK_INT(Core31_Enable(&core, GL_WEIGHT_SUM_UNITY_ARB, 0), 1);

    /* MODELVIEW1: its own stack, swapped through the core's */
    CHECK_INT(Core31_VbMatrixMode(&core, GL_MODELVIEW1_ARB), 1);
    CHECK_INT(Core31_VbMatrixModeOf(&core), GL_MODELVIEW1_ARB);
    CHECK_INT(Core31_VbSelected(&core), 1);
    Core_LoadIdentity(&core);
    Core_Translatef(&core, 12.0f, 0.0f, 0.0f);
    CHECK_INT(Core31_VbQuery(&core, GL_MODELVIEW1_ARB, v), 16);
    CHECK(v[12] == 12.0f);
    CHECK_INT(Core31_VbMatrixMode(&core, GL_MODELVIEW), 0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    CHECK_INT(Core31_VbSelected(&core), 0);
    CHECK(core.mv[core.mv_top].m[12] == 0.0f);          /* MODELVIEW0 untouched */
    CHECK_INT(Core31_VbQuery(&core, GL_MODELVIEW1_ARB, v), 16);
    CHECK(v[12] == 12.0f && v[0] == 1.0f);
    CHECK_INT(Core31_VbMatrixMode(&core, GL_MODELVIEW2_ARB + 2), 1);    /* MODELVIEW4: past the four */
    CHECK_INT(Core_GetError(&core), GL_INVALID_ENUM);

    /* a blended triangle: x y z w0 w1 colour, the registers in effect */
    start = (ULONG) (cs.ptr - stream);
    Core31_VbBegin(&core, GL_TRIANGLES);
    for (i = 0; i < 3; i++)
    {
        w[0] = 1.0f - 0.25f * (float) i;
        w[1] = 0.25f * (float) i;
        Core31_Weights(&core, 2, w);
        Core31_VbRoom(&core, NULL, NULL);
        Core_Vertex3f(&core, (float) i, 2.0f * (float) i, 3.0f * (float) i);
    }
    Core31_VbEnd(&core);
    CHECK_INT(Core_GetError(&core), 0);
    at = ImmdAt(start, &nv, &vd, &fmt0, &ctl, &sel0);
    CHECK(at != 0);
    CHECK_INT(nv, 3);
    CHECK_INT(vd, 6);
    CHECK_INT((fmt0 >> R_VTX_WEIGHT_COUNT_SHIFT) & 7, 2);
    CHECK_HEX(ctl & 0x01ff0000UL, (1UL << 16) | (1UL << 17) | (1UL << 23) | (1UL << 24));
    CHECK_HEX(sel0, 0x110e0b00UL);
    for (i = 0; i < 3; i++)
    {
        CHECK(F(V(at + i * 6 + 0)) == (float) i);
        CHECK(F(V(at + i * 6 + 2)) == 3.0f * (float) i);
        CHECK(F(V(at + i * 6 + 3)) == 1.0f - 0.25f * (float) i);
        CHECK(F(V(at + i * 6 + 4)) == 0.25f * (float) i);
        CHECK_HEX(V(at + i * 6 + 5), core.cur_color);
    }
    CHECK_INT((LastReg(R_SE_VTX_FMT_0) >> R_VTX_WEIGHT_COUNT_SHIFT) & 7, 0);    /* back after */
    CHECK_INT(LastReg(R_SE_TCL_UCP_VERT_BLEND_CTL) & (1UL << 16), 0);
    CHECK_HEX(LastReg(R_SE_TCL_MATRIX_SEL_0), 0);
    memset(&st, 0, sizeof(st));
    CHECK_INT(Checked(&st), R2CE_OK);

    /* a line loop: closed by the first vertex and its weights */
    start = (ULONG) (cs.ptr - stream);
    Core31_VbBegin(&core, GL_LINE_LOOP);
    for (i = 0; i < 3; i++)
    {
        w[0] = 0.5f;
        w[1] = 0.125f * (float) i;
        Core31_Weights(&core, 2, w);
        Core31_VbRoom(&core, NULL, NULL);
        Core_Vertex3f(&core, (float) i, 0.0f, 0.0f);
    }
    Core31_VbEnd(&core);
    at = ImmdAt(start, &nv, &vd, &fmt0, &ctl, &sel0);
    CHECK_INT(nv, 4);
    CHECK(F(V(at + 3 * 6 + 0)) == 0.0f && F(V(at + 3 * 6 + 4)) == 0.0f);

    /* the palette: unit 0 at palette matrix 1 = T(10, 0, 0), on the CPU */
    CHECK_INT(Core31_Enable(&core, GL_MATRIX_PALETTE_ARB, 1), 1);
    CHECK_INT(Core31_VbOn(&core), 2);
    Core31_CurrentPalette(&core, 1);
    CHECK_INT(Core31_VbMatrixMode(&core, GL_MATRIX_PALETTE_ARB), 1);
    Core_LoadIdentity(&core);
    Core_Translatef(&core, 10.0f, 0.0f, 0.0f);
    CHECK_INT(Core31_VbMatrixMode(&core, GL_MODELVIEW), 0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core31_CurrentPalette(&core, 64);
    CHECK_INT(Core_GetError(&core), GL_INVALID_VALUE);
    Core31_VertexBlend(&core, 1);
    w[0] = 1.0f;
    Core31_Weights(&core, 1, w);
    ix[0] = 1;
    Core31_MatrixIndices(&core, 1, ix);
    start = (ULONG) (cs.ptr - stream);
    Core31_VbBegin(&core, GL_TRIANGLES);
    for (i = 0; i < 3; i++)
    {
        Core31_VbRoom(&core, NULL, NULL);
        Core_Vertex3f(&core, (i == 1) ? 1.0f : 0.0f, (i == 2) ? 1.0f : 0.0f, 0.0f);
    }
    Core31_VbEnd(&core);
    CHECK_INT(Core_GetError(&core), 0);
    at = ImmdAt(start, &nv, &vd, &fmt0, &ctl, &sel0);
    CHECK_INT(nv, 3);
    CHECK_INT(vd, 4);
    CHECK_INT((fmt0 >> R_VTX_WEIGHT_COUNT_SHIFT) & 7, 0);
    CHECK(F(V(at + 0)) == 10.0f && F(V(at + 4)) == 11.0f && F(V(at + 9)) == 1.0f);
    CHECK(core.mv[core.mv_top].m[12] == 0.0f && core.mv[core.mv_top].m[0] == 1.0f);   /* the modelview back */
    memset(&st, 0, sizeof(st));
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_INT(Core31_Enable(&core, GL_MATRIX_PALETTE_ARB, 0), 1);

    /* long primitives in pieces: a fan's every packet starts at vertex 0
     * and carries the last one; a strip's at an even vertex, two carried */
    {
        ULONG mode, k, total, packets, first, ok, last;

        for (mode = 0; mode < 2; mode++)
        {
            Core31_VertexBlend(&core, 2);
            start = (ULONG) (cs.ptr - stream);
            Core31_VbBegin(&core, mode ? GL_TRIANGLE_STRIP : GL_TRIANGLE_FAN);
            for (i = 0; i < 600; i++)
            {
                Core31_VbRoom(&core, NULL, NULL);
                Core_Vertex3f(&core, (float) i, 0.0f, 0.0f);
            }
            Core31_VbEnd(&core);
            CHECK_INT(Core_GetError(&core), 0);
            total = packets = last = 0;
            ok = 1;
            for (k = start; (at = ImmdAt(k, &nv, &vd, &fmt0, &ctl, &sel0)) != 0; k = at + nv * vd)
            {
                first = (ULONG) F(V(at));
                if (mode == 0 && first != 0)
                    ok = 0;
                if (mode == 1 && (first & 1) != 0)
                    ok = 0;
                /* carried on: the fan's second vertex is the last one before,
                 * the strip's first two the last two before */
                if (packets > 0 && mode == 0 && (ULONG) F(V(at + vd)) != last)
                    ok = 0;
                if (packets > 0 && mode == 1 && first != last - 1)
                    ok = 0;
                last = (ULONG) F(V(at + (nv - 1) * vd));
                total += nv;
                packets++;
            }
            CHECK_INT(last, 599);
            CHECK(packets > 1);
            CHECK(ok);
            CHECK_INT(total, 600 + (packets - 1) * 2);
        }
    }
    memset(&st, 0, sizeof(st));
    CHECK_INT(Checked(&st), R2CE_OK);
    CHECK_INT(Core31_Enable(&core, GL_VERTEX_BLEND_ARB, 0), 1);
    CHECK_INT(Core31_VbOn(&core), 0);
}

static ULONG vb_at;

/* glPolygonMode with blending (2026-12-23): unit 1 mirrors x, so a quad
 * mostly on unit 1 turns clockwise -- culled by the blended corners, the
 * edges or corners of the other drawn with their weights */
static ULONG VbShape(ULONG prim, ULONG n, const float (*xy)[2], float w1, ULONG noedge, ULONG *vd, ULONG *hwprim)
{
    ULONG start, at, nv, fmt0, ctl, sel0, i;
    float w[4];

    w[0] = 1.0f - w1;
    w[1] = w1;
    w[2] = w[3] = 0.0f;
    start = (ULONG) (cs.ptr - stream);
    Core31_Weights(&core, 2, w);
    Core31_VbBegin(&core, prim);
    for (i = 0; i < n; i++)
    {
        Core_EdgeFlag(&core, (i == noedge) ? 0 : 1);
        Core31_VbRoom(&core, NULL, NULL);
        Core_Vertex3f(&core, xy[i][0], xy[i][1], 0.0f);
    }
    Core31_VbEnd(&core);
    Core_EdgeFlag(&core, 1);
    CHECK_INT(Core_GetError(&core), 0);
    at = ImmdAt(start, &nv, vd, &fmt0, &ctl, &sel0);
    *hwprim = at ? (V(at - 1) & R_VF_PRIM_MASK) : 0;
    vb_at = at;
    return nv;
}

static void test_v31_m9_modes(void)
{
    static const float quad[4][2] = { { 0.0f, 0.0f }, { 4.0f, 0.0f }, { 4.0f, 2.0f }, { 0.0f, 2.0f } };
    static const float strip[5][2] = { { 0.0f, 0.0f }, { 4.0f, 0.0f }, { 0.0f, 2.0f }, { 4.0f, 2.0f }, { 0.0f, 4.0f } };
    static const float qs[6][2] = { { 0.0f, 0.0f }, { 4.0f, 0.0f }, { 0.0f, 2.0f }, { 4.0f, 2.0f }, { 0.0f, 4.0f },
                                    { 4.0f, 4.0f } };
    struct R2ChkState st;
    ULONG vd, hp;

    Fresh(1);
    Core31_Free(&core);
    CHECK_INT(Core31_Enable(&core, GL_VERTEX_BLEND_ARB, 1), 1);
    Core31_VertexBlend(&core, 2);
    CHECK_INT(Core31_VbMatrixMode(&core, GL_MODELVIEW1_ARB), 1);
    Core_LoadIdentity(&core);
    Core_Scalef(&core, -1.0f, 1.0f, 1.0f);
    CHECK_INT(Core31_VbMatrixMode(&core, GL_MODELVIEW), 0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_Enable(&core, GL_CULL_FACE, 1);
    Core_CullFace(&core, GL_BACK);
    Core_FrontFace(&core, GL_CCW);

    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    CHECK_INT(VbShape(GL_QUADS, 4, quad, 0.25f, 9, &vd, &hp), 8);       /* four edges */
    CHECK_INT(vd, 6);
    CHECK_HEX(hp, R_VF_PRIM_LINES);
    CHECK(F(V(vb_at + 0)) == 0.0f && F(V(vb_at + 6)) == 4.0f && F(V(vb_at + 7)) == 0.0f);
    CHECK(F(V(vb_at + 3)) == 0.75f && F(V(vb_at + 4)) == 0.25f);        /* the weights with them */
    CHECK(F(V(vb_at + 42)) == 0.0f && F(V(vb_at + 43)) == 0.0f);        /* closed */
    CHECK_INT(VbShape(GL_QUADS, 4, quad, 0.25f, 1, &vd, &hp), 6);       /* an edge flag off */
    CHECK_INT(VbShape(GL_QUADS, 4, quad, 0.75f, 9, &vd, &hp), 0);       /* turned by the blend: culled */
    Core_CullFace(&core, GL_FRONT);
    CHECK_INT(VbShape(GL_QUADS, 4, quad, 0.75f, 9, &vd, &hp), 8);
    CHECK_INT(VbShape(GL_QUADS, 4, quad, 0.25f, 9, &vd, &hp), 0);
    Core_CullFace(&core, GL_BACK);
    CHECK_INT(VbShape(GL_TRIANGLES, 3, quad, 0.0f, 9, &vd, &hp), 6);
    CHECK_INT(VbShape(GL_TRIANGLE_FAN, 4, quad, 0.0f, 9, &vd, &hp), 12);
    CHECK_INT(VbShape(GL_POLYGON, 4, quad, 0.0f, 9, &vd, &hp), 8);
    CHECK_INT(VbShape(GL_TRIANGLE_STRIP, 5, strip, 0.0f, 9, &vd, &hp), 18);     /* every one faces us */
    CHECK_INT(VbShape(GL_TRIANGLE_STRIP, 5, strip, 1.0f, 9, &vd, &hp), 0);
    CHECK_INT(VbShape(GL_QUAD_STRIP, 6, qs, 0.0f, 9, &vd, &hp), 16);
    CHECK_INT(VbShape(GL_QUAD_STRIP, 6, qs, 1.0f, 9, &vd, &hp), 0);

    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_POINT);
    CHECK_INT(VbShape(GL_QUADS, 4, quad, 0.25f, 9, &vd, &hp), 4);
    CHECK_HEX(hp, R_VF_PRIM_POINT_SPRITES);
    CHECK_INT(VbShape(GL_QUADS, 4, quad, 0.75f, 9, &vd, &hp), 0);

    /* a mode a face: the turned one's back filled, no culling */
    Core_Enable(&core, GL_CULL_FACE, 0);
    Core_PolygonModeX(&core, GL_FRONT, GL_LINE);
    Core_PolygonModeX(&core, GL_BACK, GL_FILL);
    CHECK_INT(VbShape(GL_QUADS, 4, quad, 0.75f, 9, &vd, &hp), 6);
    CHECK_HEX(hp, R_VF_PRIM_TRIANGLES);
    CHECK_INT(VbShape(GL_QUADS, 4, quad, 0.25f, 9, &vd, &hp), 8);
    CHECK_HEX(hp, R_VF_PRIM_LINES);

    /* on the CPU too (the palette): matrix 1 the mirror */
    CHECK_INT(Core31_Enable(&core, GL_MATRIX_PALETTE_ARB, 1), 1);
    Core31_CurrentPalette(&core, 1);
    CHECK_INT(Core31_VbMatrixMode(&core, GL_MATRIX_PALETTE_ARB), 1);
    Core_LoadIdentity(&core);
    Core_Scalef(&core, -1.0f, 1.0f, 1.0f);
    CHECK_INT(Core31_VbMatrixMode(&core, GL_MODELVIEW), 0);
    Core_MatrixMode(&core, GL_MODELVIEW);
    {
        ULONG ix[4];

        ix[0] = 0;
        ix[1] = 1;
        ix[2] = ix[3] = 0;
        Core31_MatrixIndices(&core, 4, ix);
    }
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_LINE);
    Core_Enable(&core, GL_CULL_FACE, 1);
    CHECK_INT(VbShape(GL_QUADS, 4, quad, 0.25f, 1, &vd, &hp), 6);
    CHECK(F(V(vb_at + 4)) == 2.0f);                     /* moved: 0.75 * 4 - 0.25 * 4 */
    CHECK_INT(VbShape(GL_QUADS, 4, quad, 0.75f, 9, &vd, &hp), 0);
    CHECK_INT(Core31_Enable(&core, GL_MATRIX_PALETTE_ARB, 0), 1);

    memset(&st, 0, sizeof(st));
    CHECK_INT(Checked(&st), R2CE_OK);
    Core_PolygonModeX(&core, GL_FRONT_AND_BACK, GL_FILL);
    Core_Enable(&core, GL_CULL_FACE, 0);
    CHECK_INT(Core31_Enable(&core, GL_VERTEX_BLEND_ARB, 0), 1);
}

int main(void)
{
    struct CoreTarget t;
    struct CoreEnv e;

    memset(&core, 0, sizeof(core));
    Target(&t);
    Env(&e);
    test_splits();
    test_triangle();
    test_lighting();
    test_texgen();
    test_lit_locked();
    test_static_lit_overflow();
    test_unlit_static_locked();
    test_compat();
    test_tex32();
    test_texview();
    test_textures();
    test_state();
    test_state_max();
    test_bind_shadow();
    test_shadow_equivalence();
    test_vertex_bits();
    test_vertex_fast();
    test_vertex_lit();
    test_state_hook();
    test_vertex_fan2();
    test_matrix_versions();
    test_color4f_repeat();
    test_matrices();
    test_matrix_fast();
    test_mat_mul_affine();
    test_arrays();
    test_locked();
    test_present();
    test_present_bands();
    test_vram_hooks();
    test_tex_rows();
    test_tex_rows8();
    test_stream_direct();
    test_ucache();
    test_ucache_live();
    test_ucache_clock();
    test_ucache_block();
    test_drawarrays_run();
    test_ucache_signs();
    test_drop_mid_draw();
    test_hazard_restamp();
    test_scissor_empty();
    test_coord_2048();
    test_ucache_staged();
    test_ucache_staged_tails();
    test_ucache_grow();
    test_ucache_nogrow();
    test_ucache_yields();
    test_ucache_refused_fixed();
    test_ucache_grow_staged();
    test_ucache_comes_in();
    test_ucache_valley();
    test_ucache_quake();
    test_ucache_full_heap();
    test_ucache_textures();
    test_ucache_other_textures();
    test_ucache_midway();
    test_udirty_full();
    test_udirty_round();
    test_ucache_mirror();
    test_ucache_less_poor();
    test_ucache_two_contexts();
    test_packfast();
    test_frames_through_ring();
    test_polygon_mode();
    test_polymode_frames();
    test_polymode_static();
    test_extension_tokens();
    test_le_arrays();
    test_line_smooth();
    test_hang_alpha();
    test_hang_clear();
    test_hang_stale();
    test_v31_m1();
    test_v31_m3();
    test_v31_m5();
    test_v31_m4();
    test_v31_m8();
    test_v31_m10();
    test_v31_texel();
    test_v31_fboread();
    test_v31_m9();
    test_v31_m9_modes();
    (void) t;
    (void) e;
    return tk_done("test_core");
}
