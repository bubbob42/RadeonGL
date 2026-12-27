/*
 * test_fogsame.c -- the fog's group computes nothing twice (src/core/
 * fogfinal.c, c->fog_last, 2026-12-27) and must send what it sent when it
 * computed everything: fogside.c has that module beside today's.
 *
 *   worlds     the same random calls to two contexts, the core calling the old
 *              module in the one and today's in the other: the streams equal
 *              dword for dword, buffers that go in between included
 *   side       both at each call, from the same state
 *   values     each value's old, new and old again, with the fog on and off
 *
 * The calls: the fog's switch and its values (few of them, so that they come
 * back), the alpha test, the line width, clears, presents, another context's
 * turn, a dropped frame, programs of all kinds (some overwrite the fog's
 * vector), a fragment shader, point sprites, lights, arrays, a lock.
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
#include "fshader.h"
#include "fogside.h"
#include "vp_transform.h"
#include "vpt_fogcoord.h"
#include "vpr_93.h"
#include "vpr_94.h"
#include "vp_largerows.h"

#define W_          320
#define H_          240
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define SCREEN_GPU  0x00300000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00200000UL
#define VRAM_SIZE   0x01000000UL
#define LOG_DW      6000000UL
#define PROGS       5

static ULONG stream[70000];
static ULONG *vram;
static ULONG *dw[2];                    /* a world's whole stream */
static ULONG used[2], world;
static struct Core core;
static struct R2Cs cs;
static struct CoreVProg *prog[PROGS];
static struct CoreFShader fs;
static ULONG fs_made, flushes, drops;

static ULONG rnd;
static ULONG Rand(ULONG n) { rnd = (rnd * 1103515245UL + 12345UL) & 0xffffffffUL; return (rnd >> 16) % n; }

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; return 0; }

static void Take(void)
{
    ULONG n;

    n = (ULONG) (cs.ptr - stream);
    if (used[world] + n <= LOG_DW)
        memcpy(dw[world] + used[world], stream, n * 4);
    used[world] += n;
    cs.ptr = stream;
}

/* cs.need (lib/card.c): the buffer goes, and now and then the card's state */
static LONG Need(struct R2Cs *s, ULONG n)
{
    if (n > (ULONG) (s->end - stream))
        return R2_ETOOBIG;
    Take();
    s->immd = NULL;
    flushes++;
    if (Rand(8) == 0)
        Core_Forget(&core);
    return R2_OK;
}

static void Program(ULONG n, const unsigned char *blob, ULONG size)
{
    const char *why = NULL;

    prog[n] = VProgL_NewProg(&core);
    CHECK(prog[n] != NULL);
    CHECK_INT(VProgL_Load(&core, prog[n], blob, size, &why), 0);
}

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
    fs_made = 1;
}

static void Fresh(ULONG dwords)
{
    struct CoreTarget t;
    struct CoreEnv e;
    ULONG i;

    if (core.cs != NULL)
    {
        for (i = 0; i < PROGS; i++)
            VProgL_FreeProg(&core, prog[i]);
        VProg_Free(&core);
        Core31_Free(&core);
        Core_Free(&core);
    }
    memset(&core, 0, sizeof(core));
    memset(vram, 0, VRAM_SIZE);
    R2Cs_InitBuffer(&cs, stream, dwords, 1);
    cs.need = Need;
    memset(&t, 0, sizeof(t));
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
    Program(0, vp_transform, sizeof(vp_transform));
    Program(1, vpt_fogcoord, sizeof(vpt_fogcoord));
    Program(2, vpr_93, sizeof(vpr_93));
    Program(3, vpr_94, sizeof(vpr_94));
    Program(4, vp_largerows, sizeof(vp_largerows));
    if (!fs_made)
        Shader();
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

static void Elements(void)
{
    static const float pos[12] = { -1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0 };
    static const UWORD idx[6] = { 0, 1, 2, 0, 2, 3 };

    if (Prep(GL_TRIANGLES))
        return;
    Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
    if (Rand(2))
        Core_LockArrays(&core, 0, 4);
    Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
    Core_UnlockArrays(&core);
    Core_EnableClientState(&core, GL_VERTEX_ARRAY, 0);
    Sprite_Post(&core);
    Core31_Post(&core);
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

static void Param(ULONG pname, float v) { Core_Fogfv(&core, pname, &v, 1); }

/* one of the fog's values; -0 and 0, an end at the start among them */
static void FogValue(void)
{
    static const float modes[3] = { (float) GL_LINEAR, (float) GL_EXP, (float) GL_EXP2 };
    static const float some[6] = { 0.0f, -0.0f, 1.0f, 0.25f, 900.0f, 100.0f };
    float v[4];
    ULONG i;

    switch (Rand(6))
    {
        case 0: Param(GL_FOG_MODE, modes[Rand(3)]); break;
        case 1: Param(GL_FOG_DENSITY, some[Rand(6)]); break;
        case 2: Param(GL_FOG_START, some[Rand(6)]); break;
        case 3: Param(GL_FOG_END, some[Rand(6)]); break;
        default:
            for (i = 0; i < 4; i++)
                v[i] = some[Rand(5)] - (Rand(5) == 0 ? 0.5f : 0.0f);
            Core_Fogfv(&core, GL_FOG_COLOR, v, 4);
    }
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
    if (Rand(2))
        (void) Need(&cs, 0);
}

static void Step(void)
{
    static const ULONG funcs[8] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };
    float v[4];
    ULONG n;

    switch (Rand(22))
    {
        case 0: case 1: case 2: Core_Enable(&core, GL_FOG, Rand(2)); break;
        case 3: case 4: FogValue(); break;
        case 5: Core_AlphaFunc(&core, funcs[Rand(8)], (float) Rand(4) / 3.0f); break;
        case 6: Core_Enable(&core, GL_ALPHA_TEST, Rand(2)); break;
        case 7: Core_LineWidth(&core, (float) (1 + Rand(3)) * 0.75f); Draw(GL_LINES); break;
        case 8: if (Rand(3) == 0) Texture(Rand(2)); break;
        case 9:
            VProg_Quiet(&core, 1);
            Core_Clear(&core, GL_COLOR_BUFFER_BIT | (Rand(2) ? GL_DEPTH_BUFFER_BIT : 0));
            VProg_Quiet(&core, 0);
            break;
        case 10:
            if (Rand(6) == 0)
                Present();
            break;
        case 11:
            if (Rand(20) == 0)
                Core_Forget(&core);
            else if (Rand(20) == 0)
            {
                cs.ptr = stream;        /* a dropped frame */
                drops++;
                Core_Rebase(&core, TEX_GPU, COLOR_GPU, DEPTH_GPU);
            }
            break;
        case 12: VProg_Bind(&core, prog[Rand(PROGS)]); break;
        case 13: case 14: VProg_Enable(&core, Rand(2)); break;
        case 15:
            for (n = 0; n < 4; n++)
                v[n] = (float) Rand(3);
            n = Rand(4) == 0 ? VP_FOG_ROW : Rand(90);
            if (Rand(2))
                (void) VProgL_Env(&core, n, v);
            else
                (void) VProgL_Local(&core, n, v);
            break;
        case 16:
            VProg_FsBind(&core, Rand(2) ? &fs : NULL);
            VProg_FsEnable(&core, Rand(2));
            break;
        case 17:
            Core_Enable(&core, GL_POINT_SPRITE_ARB, Rand(2));
            Core_PointSize(&core, (float) (1 + Rand(3)));
            Draw(GL_POINTS);
            break;
        case 18: Core_Enable(&core, GL_LIGHTING, Rand(2)); break;
        case 19: Elements(); break;
        default: Draw(GL_TRIANGLE_STRIP); break;
    }
    (void) Core_GetError(&core);        /* both worlds make the same ones */
}

static void Scene(ULONG seed, ULONG steps, ULONG dwords)
{
    ULONG i;

    rnd = seed;
    Fresh(dwords);
    core.no_shadow = (seed % 5 == 4);
    CHECK(VProg_State(&core) != NULL);
    for (i = 0; i < steps; i++)
        Step();
    CHECK_INT(cs.error, R2_OK);
    Take();
}

static void test_worlds(void)
{
    static const ULONG size[4] = { 7000, 9001, 16384, 65536 };
    ULONG run, i, calls;

    calls = 0;
    for (run = 0; run < 24; run++)
    {
        for (world = 0; world < 2; world++)
        {
            used[world] = 0;
            fogside_mode = (world == 0) ? FOGSIDE_REF : FOGSIDE_NEW;
            fogside_calls = 0;
            Scene(run + 1, 20000, size[run % 4]);
            if (world == 0)
                calls = fogside_calls;
        }
        CHECK(used[0] < LOG_DW && used[0] > 20000);
        CHECK_INT(used[1], used[0]);
        CHECK_INT(fogside_calls, calls);
        CHECK(calls > 2000);
        for (i = 0; i < used[0] && i < used[1] && dw[0][i] == dw[1][i]; i++)
            ;
        CHECK_INT(i, used[0]);
    }
    CHECK(flushes > 100 && drops > 10);
    world = 0;
}

static void test_side(void)
{
    ULONG run;

    fogside_mode = FOGSIDE_BOTH;
    fogside_calls = fogside_sent = fogside_near = 0;
    for (run = 0; run < 24; run++)
    {
        used[0] = 0;
        Scene(run + 101, 20000, 65536);
    }
    CHECK(fogside_calls > 60000 && fogside_sent > 200000);
    CHECK(fogside_near < fogside_calls / 100);
}

/* one value at a time: old, new, old; the draw between them with the fog on,
 * off, or the value changed twice without one */
static void test_values(void)
{
    static const ULONG name[4] = { GL_FOG_MODE, GL_FOG_DENSITY, GL_FOG_START, GL_FOG_END };
    static const float a[4] = { (float) GL_LINEAR, 0.5f, 10.0f, 20.0f };
    static const float b[4] = { (float) GL_EXP2, 0.25f, 11.0f, 30.0f };
    float v[4];
    ULONG i, k, m, u;

    fogside_mode = FOGSIDE_BOTH;
    Fresh(65536);
    for (m = 0; m < 2; m++)
        for (i = 0; i < 4 + 4 + 3; i++)
            for (k = 0; k < 64; k++)
            {
                for (u = 0; u < 4; u++)
                    Param(name[u], u == 0 && m ? (float) GL_EXP : a[u]);
                for (u = 0; u < 3; u++)
                {
                    v[0] = 0.25f; v[1] = 0.5f; v[2] = 0.75f; v[3] = 1.0f;
                    if (i < 4)
                        Param(name[i], (u == 1) ? b[i] : u == 0 && i == 0 && m ? (float) GL_EXP : a[i]);
                    else if (i < 8)
                    {
                        if (u == 1)
                            v[i - 4] = 0.0f;
                        Core_Fogfv(&core, GL_FOG_COLOR, v, 4);
                    }
                    else if (i == 8)
                        Core_LineWidth(&core, u == 1 ? 3.0f : 1.0f);
                    else
                        Core_AlphaFunc(&core, i == 9 && u == 1 ? GL_LESS : GL_GREATER, i == 10 && u == 1 ? 0.25f : 0.5f);
                    if (k & (1UL << (2 * u)))
                        Core_Enable(&core, GL_FOG, (k >> (2 * u + 1)) & 1);
                    if (k & (2UL << (2 * u)))
                        Draw(GL_TRIANGLE_STRIP);
                }
                Core_Enable(&core, GL_FOG, 1);
                Draw(GL_TRIANGLE_STRIP);
                Core_Enable(&core, GL_FOG, 0);
                Draw(GL_TRIANGLE_STRIP);
            }
    CHECK_INT(cs.error, R2_OK);
}

int main(void)
{
    vram = (ULONG *) calloc(1, VRAM_SIZE);
    dw[0] = (ULONG *) malloc(LOG_DW * sizeof(ULONG));
    dw[1] = (ULONG *) malloc(LOG_DW * sizeof(ULONG));
    if (vram == NULL || dw[0] == NULL || dw[1] == NULL)
        return 1;
    test_worlds();
    test_side();
    test_values();
    return tk_done("test_fogsame");
}
