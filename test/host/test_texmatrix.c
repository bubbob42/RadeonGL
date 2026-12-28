/*
 * test_texmatrix.c -- texture matrices and planes as GL defines them
 * (2026-12-28): what a draw shows against values worked out here, not by the
 * library. test_texfinal.c compares two contexts of the same code; a fault
 * both have shows here only.
 *
 * The program keeps GL's state itself, in double: a stack of texture matrices
 * for two units, the planes, the current coordinates. The two are 0 and
 * 1 in every second picture, else any other pair of the six. Between any
 * two draws it changes some of it through the library's calls: glLoadMatrixf,
 * glLoadIdentity, glMultMatrixf, glTranslatef, glScalef, glRotatef,
 * glPushMatrix and glPopMatrix on GL_TEXTURE, glActiveTextureARB, the units on
 * and off (the first off with the second on as well), glTexGen for S, T, R
 * and Q in GL_OBJECT_LINEAR and GL_EYE_LINEAR, all four, some or one of them
 * (gltexgen.h: which the TCL can do), eye planes under a modelview of their
 * own, glBindTexture (another of the same size, one of 48 x 40, which clamps).
 * Every draw has a cell of its own in a 32-bit picture and samples textures
 * whose texels say where they are: the first unit's column in red and row in
 * green, the second's in blue and alpha. A third of the matrices loaded have a q row of their own: s'
 * and t' are divided by q', at each pixel, which the coordinates' slope over
 * the quad tells from a division at its corners. In between: the modelview,
 * the state lost, a vertex program and a fragment shader, a cube map or a 3D
 * texture on one of the units (their draws go to a cell nobody reads), a clear
 * of that cell. The picture is the reference
 * rasteriser's (r200sim.c), which divides where the card does since
 * 2026-12-28; the draws go by glBegin, glDrawArrays and glDrawElements,
 * locked and not.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "testkit.h"
#include "core.h"
#include "coreint.h"
#include "core31.h"
#include "sprite.h"
#include "r200reg.h"
#include "r200sim.h"
#include "fshader.h"
#include "gltexgen.h"
#include "vp_transform.h"

#define CELL_W      16
#define CELL_H      12
#define COLS        20
#define ROWS        20
#define W_          (CELL_W * COLS)
#define H_          (CELL_H * ROWS)
#define COLOR_GPU   0x00100000UL
#define DEPTH_GPU   0x00200000UL
#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00200000UL
#define VRAM_SIZE   0x00800000UL
#define TEX_N       64
#define DEPTH_MAX   8

static ULONG stream[400000];
static ULONG *vram;
static struct Core core;
static struct R2Cs cs;
static struct Sim sim;
static struct CoreVProg *prog;
static struct CoreFShader fs;

static ULONG rnd;
static ULONG Rand(ULONG n) { rnd = (rnd * 1103515245UL + 12345UL) & 0xffffffffUL; return (rnd >> 16) % n; }

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; return 0; }

/* --- GL's state, kept here --------------------------------------------------------------- */

struct Unit
{
    double m[DEPTH_MAX][16];            /* column-major, as GL has them */
    ULONG top;
    struct GlTexGen g;
    ULONG on;
    double tc[4];                       /* the coordinates in the quad's middle, */
    double slope[2];                    /* s to the right of it and t above */
    ULONG tex;                          /* the texture: TEXTURES of them a unit */
};
#define TEXTURES    3
static const ULONG tex_size[TEXTURES][2] = { { TEX_N, TEX_N }, { TEX_N, TEX_N }, { 48, 40 } };
#define NAME(u, k)  (1 + (u) * TEXTURES + (k))
#define NAME_CUBE   20
#define NAME_VOL    21

static struct Unit gl[2];
static ULONG unit;                      /* glActiveTextureARB: gl[unit], */
static ULONG at[2];                     /* which is GL's unit at[unit] */

/* a = a x b */
static void Mul(double *a, const double *b)
{
    double t[16];
    ULONG r, c, k;

    for (c = 0; c < 4; c++)
        for (r = 0; r < 4; r++)
        {
            t[c * 4 + r] = 0;
            for (k = 0; k < 4; k++)
                t[c * 4 + r] += a[k * 4 + r] * b[c * 4 + k];
        }
    memcpy(a, t, sizeof(t));
}

static void Ident(double *m)
{
    ULONG i;

    for (i = 0; i < 16; i++)
        m[i] = (i % 5 == 0) ? 1.0 : 0.0;
}

/* a value the float the library gets holds exactly */
static double Some(void)
{
    static const double v[10] = { 0.0, 0.0, 1.0, 0.5, -0.5, 0.25, 2.0, -1.0, 0.75, 1.25 };

    return v[Rand(10)];
}

static void MatrixCall(void)
{
    struct Unit *u;
    double *m, b[16], a;
    float f[16];
    ULONG i;

    u = &gl[unit];
    m = u->m[u->top];
    Ident(b);
    Core_MatrixMode(&core, GL_TEXTURE);
    switch (Rand(12))
    {
        case 0:
            Core_LoadIdentity(&core);
            Ident(m);
            break;
        case 1:
            b[12] = Some(); b[13] = Some(); b[14] = Some();
            Core_Translatef(&core, (float) b[12], (float) b[13], (float) b[14]);
            Mul(m, b);
            break;
        case 2:
            b[0] = 0.5 + Some() / 4; b[5] = 0.5 + Some() / 4; b[10] = 1.0;
            Core_Scalef(&core, (float) b[0], (float) b[5], (float) b[10]);
            Mul(m, b);
            break;
        case 3:
            i = 30 * Rand(12);
            a = (double) i * 3.14159265358979323846 / 180.0;
            b[0] = cos(a); b[1] = sin(a); b[4] = -sin(a); b[5] = cos(a);
            Core_Rotatef(&core, (float) i, 0, 0, 1);
            Mul(m, b);
            break;
        case 4: case 5:
            Core_PushMatrix(&core);
            if (u->top + 1 < CORE_T_DEPTH)
            {
                memcpy(u->m[u->top + 1], u->m[u->top], sizeof(u->m[0]));
                u->top++;
            }
            break;
        case 6: case 7:
            Core_PopMatrix(&core);
            if (u->top > 0)
                u->top--;
            break;
        default:
            /* any two rows for s and t, now and then a q row */
            for (i = 0; i < 4; i++)
            {
                b[4 * i] = Some();
                b[4 * i + 1] = Some();
            }
            b[12] += 27.0 / 4096;               /* off the texels' edges */
            b[13] += 21.0 / 4096;
            switch (Rand(12))
            {
                case 0: b[15] = 0.625; break;
                case 1: b[15] = 2.0; break;
                case 2: b[7] = 1.0; break;          /* q' = 1 + t */
                case 3:
                    for (i = 0; i < 3; i++)
                        b[4 * i + 3] = Some() / 2;
                    b[15] = 1.5;
                    break;
            }
            for (i = 0; i < 16; i++)
                f[i] = (float) b[i];
            if (Rand(5) == 0)
            {
                Core_MultMatrixf(&core, f);
                Mul(m, b);
            }
            else
            {
                Core_LoadMatrixf(&core, f);
                memcpy(m, b, sizeof(b));
            }
            break;
    }
    /* products must not run away: what the rasteriser's floats hold */
    m = u->m[u->top];
    for (i = 0; i < 16; i++)
        if (fabs(m[i]) > 40.0)
        {
            Core_LoadIdentity(&core);
            Ident(m);
            break;
        }
    if (Rand(2))
        Core_MatrixMode(&core, GL_MODELVIEW);
    (void) Core_GetError(&core);        /* the stacks' ends */
}

static void Active(ULONG u)
{
    unit = u;
    Core_ActiveTexture(&core, GL_TEXTURE0_ARB + at[u]);
}

static const ULONG coord[4] = { GL_S, GL_T, GL_R, GL_Q };

/* the coordinates of bits on or off, as glEnable and glDisable have them */
static void GenOn(ULONG on)
{
    static const ULONG cap[4] = { GL_TEXTURE_GEN_S, GL_TEXTURE_GEN_T, GL_TEXTURE_GEN_R, GL_TEXTURE_GEN_Q };
    ULONG k;

    for (k = 0; k < 4; k++)
        if (((gl[unit].g.on ^ on) >> k) & 1)
            Core_Enable(&core, cap[k], (on >> k) & 1);
    gl[unit].g.on = on;
}

/* a plane for coordinate k: slow in the eye's coordinates, which are the
 * picture's pixels; an R or Q with an x and a y in every second one, a Q that
 * stays away from 0 */
static void GenPlane(ULONG k, ULONG eye)
{
    double p[4], mv[16], b[16], a;
    float f[4];
    ULONG i, far;

    far = (k >= 2) ? Rand(2) : 0;
    for (i = 0; i < 3; i++)
        p[i] = (i == 2) ? Some() : far ? 0.0 : Some() / (eye ? 512 : 16);
    p[3] = (k == 3) ? 1.0 + (double) Rand(5) / 4.0 : Some() + 23.0 / 4096;
    if (k == 3)
        p[2] /= 8;
    for (i = 0; i < 4; i++)
        f[i] = (float) p[i];
    if (!eye)
    {
        Core_TexGenfv(&core, coord[k], GL_OBJECT_PLANE, f, 4);
        memcpy(gl[unit].g.plane[0][k], p, sizeof(p));
        return;
    }
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Ident(mv);
    if (Rand(2))
    {
        Ident(b);
        b[12] = 8.0 * Rand(9); b[13] = -4.0 * (double) Rand(9); b[14] = Some();
        Core_Translatef(&core, (float) b[12], (float) b[13], (float) b[14]);
        Mul(mv, b);
    }
    if (Rand(2))
    {
        i = 30 * Rand(12);
        a = (double) i * 3.14159265358979323846 / 180.0;
        Ident(b);
        b[0] = cos(a); b[1] = sin(a); b[4] = -sin(a); b[5] = cos(a);
        Core_Rotatef(&core, (float) i, 0, 0, 1);
        Mul(mv, b);
    }
    if (Rand(2))
    {
        Ident(b);
        b[0] = 2.0; b[5] = 0.5; b[10] = -1.0;
        Core_Scalef(&core, 2.0f, 0.5f, -1.0f);
        Mul(mv, b);
    }
    Core_TexGenfv(&core, coord[k], GL_EYE_PLANE, f, 4);
    GlTexGen_EyePlane(&gl[unit].g, (int) k, p, mv);
}

static void PlaneCall(void)
{
    static const UBYTE sets[16] = { 0, 0, 0, 3, 3, 3, 15, 15, 11, 11, 8, 8, 4, 12, 7, 9 };
    struct Unit *u;
    ULONG k, m;

    u = &gl[unit];
    switch (Rand(8))
    {
        case 0: case 1: case 2: GenOn(sets[Rand(16)]); break;
        case 3:
            /* one mode for all, now and then for one alone */
            m = Rand(2) ? GL_OBJECT_LINEAR : GL_EYE_LINEAR;
            if (Rand(6) == 0)
            {
                k = Rand(4);
                Core_TexGeni(&core, coord[k], GL_TEXTURE_GEN_MODE, m);
                u->g.mode[k] = m;
                break;
            }
            for (k = 0; k < 4; k++)
            {
                Core_TexGeni(&core, coord[k], GL_TEXTURE_GEN_MODE, m);
                u->g.mode[k] = m;
            }
            break;
        case 4:
            /* a projection's four */
            m = Rand(2);
            for (k = 0; k < 4; k++)
                GenPlane(k, m);
            break;
        default: GenPlane(Rand(4), Rand(2)); break;
    }
}

static void Bind(void)
{
    ULONG k;

    k = Rand(4);
    gl[unit].tex = (k < TEXTURES) ? k : 0;
    Core_BindTexture(&core, GL_TEXTURE_2D, NAME(unit, gl[unit].tex));
}

static void Units(void)
{
    ULONG u, on;

    on = 1 + Rand(3);                   /* the first alone, the second, both */
    for (u = 0; u < 2; u++)
        if (gl[u].on != ((on >> u) & 1))
        {
            gl[u].on ^= 1;
            Active(u);
            Core_Enable(&core, GL_TEXTURE_2D, gl[u].on);
        }
}

/* --- Draws ----------------------------------------------------------------------------------- */

static float CellX(ULONG n) { return (float) (CELL_W * (n % COLS)) + 7.5f; }
static float CellY(ULONG n) { return (float) (CELL_H * (n / COLS)) + 5.5f; }

/* what unit u samples in the middle of cell n's quad at depth z, in texels;
 * FALSE when it is too near a texel's edge to be told, or q' to 0, or its
 * planes are none of the TCL's. *done: the coordinates generated, *proj: the
 * matrix behind them has a q row of its own */
static int Expect(ULONG u, ULONG n, double z, ULONG *col, ULONG *row, ULONG *done, ULONG *proj)
{
    const struct Unit *g;
    const double *m;
    double in[4], out[4], obj[4], eye[4], v;
    unsigned long d;
    ULONG r;
    int k;

    g = &gl[u];
    m = g->m[g->top];
    obj[0] = obj[1] = 0.0;
    eye[0] = CellX(n);
    eye[1] = CellY(n);
    obj[2] = eye[2] = z;
    obj[3] = eye[3] = 1.0;
    k = GlTexGen_Coord(&g->g, obj, eye, g->tc, in, &d);
    *done = (ULONG) d;
    *proj = ((d & 8) || m[3] != 0.0 || m[7] != 0.0 || m[11] != 0.0 || m[15] != 1.0) ? 1UL : 0UL;
    if (!k)
        return 0;
    for (r = 0; r < 4; r++)
        out[r] = m[r] * in[0] + m[4 + r] * in[1] + m[8 + r] * in[2] + m[12 + r] * in[3];
    if (fabs(out[3]) < 0.2)
        return 0;
    for (k = 0; k < 2; k++)
    {
        v = out[k] / out[3];
        if (tex_size[g->tex][k] == TEX_N)
            v -= floor(v);                              /* GL_REPEAT */
        else if (v < 0.0 || v > 1.0)
            v = (v < 0.0) ? 0.5 / TEX_N : 1.0 - 0.5 / TEX_N;    /* clamped: the texel at the end */
        v *= (double) tex_size[g->tex][k];
        if (v - floor(v) < 0.05 || v - floor(v) > 0.95)
            return 0;
        *(k ? row : col) = (ULONG) v;
    }
    return 1;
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

/* a quad in cell n, its middle on the middle of a pixel */
static void Quad(ULONG n, ULONG how, double z)
{
    static const UWORD idx[6] = { 0, 1, 2, 0, 2, 3 };
    static float pos[12], st[2][8];
    float cx, cy;
    ULONG i, u;

    /* the modelview takes object (0, 0) to the quad's middle */
    cx = CellX(n);
    cy = CellY(n);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_LoadIdentity(&core);
    Core_Translatef(&core, cx, cy, 0);
    for (i = 0; i < 4; i++)
    {
        pos[3 * i] = (i == 1 || i == 2) ? 7.5f : -7.5f;
        pos[3 * i + 1] = (i >= 2) ? 5.5f : -5.5f;
        pos[3 * i + 2] = (float) z;
        for (u = 0; u < 2; u++)
        {
            st[u][2 * i] = (float) (gl[u].tc[0] + ((i == 1 || i == 2) ? gl[u].slope[0] : -gl[u].slope[0]));
            st[u][2 * i + 1] = (float) (gl[u].tc[1] + ((i >= 2) ? gl[u].slope[1] : -gl[u].slope[1]));
        }
    }
    if (how == 0)
    {
        if (Prep(GL_QUADS))
            return;
        Core_Begin(&core, GL_QUADS);
        for (i = 0; i < 4; i++)
        {
            if (at[0] == 0)
                Core_TexCoord2f(&core, st[0][2 * i], st[0][2 * i + 1]);
            else
                Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + at[0], st[0][2 * i], st[0][2 * i + 1]);
            Core_MultiTexCoord2f(&core, GL_TEXTURE0_ARB + at[1], st[1][2 * i], st[1][2 * i + 1]);
            Core_Vertex3f(&core, pos[3 * i], pos[3 * i + 1], pos[3 * i + 2]);
        }
        Core_End(&core);
    }
    else
    {
        Core_VertexPointer(&core, 3, GL_FLOAT, 0, pos);
        Core_EnableClientState(&core, GL_VERTEX_ARRAY, 1);
        for (u = 0; u < 2; u++)
        {
            Core_ClientActiveTexture(&core, GL_TEXTURE0_ARB + at[u]);
            Core_TexCoordPointer(&core, 2, GL_FLOAT, 0, st[u]);
            Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 1);
        }
        if (how & 1)
            Core_LockArrays(&core, 0, 4);
        if (Prep(GL_TRIANGLES) == 0)
        {
            if (how & 2)
                Core_DrawElements(&core, GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, idx);
            else
                Core_DrawArrays(&core, GL_QUADS, 0, 4);
        }
        if (how & 1)
            Core_UnlockArrays(&core);
        Core_EnableClientState(&core, GL_VERTEX_ARRAY, 0);
        for (u = 0; u < 2; u++)
        {
            Core_ClientActiveTexture(&core, GL_TEXTURE0_ARB + at[u]);
            Core_EnableClientState(&core, GL_TEXTURE_COORD_ARRAY, 0);
        }
    }
    Sprite_Post(&core);
    Core31_Post(&core);
}

/* a cube map or a 3D texture over the active unit's 2D one, and its q row
 * changed meanwhile or not. The 3D texture's quads lie behind the far plane:
 * the reference rasteriser samples none */
static void Target(void)
{
    double z;
    ULONG t;

    t = Rand(2) ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_3D;
    z = (t == GL_TEXTURE_3D) ? 50.0 : 0.0;
    if (core.tex[NAME_CUBE] == NULL)
        return;
    if (!gl[unit].on)
        Core_Enable(&core, GL_TEXTURE_2D, 1);
    Core_BindTexture(&core, t, (t == GL_TEXTURE_3D) ? NAME_VOL : NAME_CUBE);
    Core_Enable(&core, t, 1);
    if (Rand(3))
        Quad(0, Rand(5), z);
    if (Rand(3) == 0)
        MatrixCall();
    if (Rand(3) == 0)
        Quad(0, Rand(5), z);
    Core_Enable(&core, t, 0);
    if (!gl[unit].on)
        Core_Enable(&core, GL_TEXTURE_2D, 0);
}

/* what else a program does between two draws; its pictures go to cell 0 */
static void Between(void)
{
    ULONG k;

    switch (Rand(9))
    {
        case 0: Core_Forget(&core); break;
        case 1:
            VProg_Bind(&core, prog);
            VProg_Enable(&core, 1);
            if (Rand(3))
            {
                if (Rand(2))
                    MatrixCall();       /* while the program runs */
                Quad(0, Rand(5), 0);
            }
            VProg_Enable(&core, 0);
            break;
        case 2:
            VProg_FsBind(&core, &fs);
            VProg_FsEnable(&core, 1);
            if (Rand(3))
            {
                if (Rand(2))
                    MatrixCall();
                Quad(0, Rand(5), 0);
            }
            VProg_FsEnable(&core, 0);
            break;
        case 3:
            Core_Scissor(&core, 0, 0, CELL_W, CELL_H);
            Core_Enable(&core, GL_SCISSOR_TEST, 1);
            VProg_Quiet(&core, 1);
            Core_Clear(&core, GL_COLOR_BUFFER_BIT);
            VProg_Quiet(&core, 0);
            Core_Enable(&core, GL_SCISSOR_TEST, 0);
            break;
        case 4:
            k = Rand(CORE_UNITS);
            Core_ActiveTexture(&core, GL_TEXTURE0_ARB + k);     /* away and back: no change */
            Core_ActiveTexture(&core, GL_TEXTURE0_ARB + at[unit]);
            break;
        case 5:
            Core_Enable(&core, GL_LIGHTING, 1);
            Quad(0, Rand(5), 0);
            Core_Enable(&core, GL_LIGHTING, 0);
            break;
        case 6: Target(); break;
        default: break;
    }
}

static void Fresh(ULONG seed)
{
    static const UBYTE pair[8][2] = { { 0, 2 }, { 2, 3 }, { 1, 4 }, { 0, 5 }, { 3, 5 }, { 1, 2 }, { 4, 5 }, { 0, 4 } };
    static UBYTE px[TEX_N * TEX_N * 4];
    struct CoreTarget t;
    struct CoreEnv e;
    struct CoreFSArg a[1];
    const char *why = NULL;
    ULONG i, u, x, y, k, w, h;

    at[0] = (seed & 1) ? 0 : pair[(seed >> 1) & 7][0];
    at[1] = (seed & 1) ? 1 : pair[(seed >> 1) & 7][1];
    if (core.cs != NULL)
    {
        VProgL_FreeProg(&core, prog);
        VProg_Free(&core);
        Core31_Free(&core);
        Core_Free(&core);
    }
    memset(&core, 0, sizeof(core));
    memset(vram, 0, VRAM_SIZE);
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, 1);
    memset(&t, 0, sizeof(t));
    t.width = W_;
    t.height = H_;
    t.color_gpu = COLOR_GPU;
    t.color_pitch = W_;
    t.color_format = R_COLOR_FORMAT_ARGB8888;
    t.depth_gpu = DEPTH_GPU;
    t.depth_pitch = W_;
    memset(&e, 0, sizeof(e));
    e.alloc = HostAlloc;
    e.free = HostFree;
    e.wait_idle = HostIdle;
    CHECK_INT(Core_Init(&core, &cs, &e, &t, TEX_GPU, vram + TEX_GPU / 4, TEX_SIZE), GL_NO_ERROR);
    prog = VProgL_NewProg(&core);
    CHECK_INT(VProgL_Load(&core, prog, vp_transform, sizeof(vp_transform), &why), 0);
    FShader_Init(&fs);
    (void) FShader_Begin(&fs);
    (void) FShader_SampleMap(&fs, R2AFS_GL_REG_0_ATI, GL_TEXTURE0_ARB + at[0],
                             (seed & 2) ? R2AFS_GL_SWIZZLE_STR_ATI : R2AFS_GL_SWIZZLE_STQ_DQ_ATI);
    memset(a, 0, sizeof(a));
    a[0].index = R2AFS_GL_REG_0_ATI;
    (void) FShader_ColorOp(&fs, R2AFS_GL_MOV_ATI, R2AFS_GL_REG_0_ATI, GL_NONE, 0, 1, a);
    CHECK_INT(FShader_End(&fs), 0);

    Core_Viewport(&core, 0, 0, W_, H_);
    Core_MatrixMode(&core, GL_PROJECTION);
    Core_LoadIdentity(&core);
    Core_Ortho(&core, 0, W_, 0, H_, -10, 10);
    Core_MatrixMode(&core, GL_MODELVIEW);
    Core_Color4ub(&core, 0, 0, 0, 255);
    for (u = 0; u < 2; u++)
    {
        Active(u);
        for (k = TEXTURES; k-- > 0; )
        {
            w = tex_size[k][0];
            h = tex_size[k][1];
            for (y = 0; y < h; y++)
                for (x = 0; x < w; x++)
                {
                    UBYTE *p = &px[(y * w + x) * 4];

                    p[0] = (UBYTE) (u ? 0 : x * 4 + 2);
                    p[1] = (UBYTE) (u ? 0 : y * 4 + 2);
                    p[2] = (UBYTE) (u ? x * 4 + 2 : 0);
                    p[3] = (UBYTE) (u ? y * 4 + 2 : 255);
                }
            Core_BindTexture(&core, GL_TEXTURE_2D, NAME(u, k));
            Core_TexImage2D(&core, GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
            Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            Core_TexParameteri(&core, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
        /* 0: its texel; 1: added to it, or to black, the alphas multiplied */
        Core_TexEnvi(&core, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, u ? GL_ADD : GL_REPLACE);
        Core_Enable(&core, GL_TEXTURE_2D, 1);
        memset(&gl[u], 0, sizeof(gl[u]));
        Ident(gl[u].m[0]);
        GlTexGen_Init(&gl[u].g);
        gl[u].on = 1;
        gl[u].tc[3] = 1.0;
    }
    /* they send the context through the wide validate for good (tex_x): in
     * the other pictures it starts in the narrow one */
    if (seed & 4)
        return;
    Core_BindTexture(&core, GL_TEXTURE_CUBE_MAP, NAME_CUBE);
    for (i = 0; i < 6; i++)
        Core_TexImage2D(&core, GL_TEXTURE_CUBE_MAP_POSITIVE_X + i, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    Core_TexParameteri(&core, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    Core_BindTexture(&core, GL_TEXTURE_3D, NAME_VOL);
    Core31_TexImage3D(&core, GL_TEXTURE_3D, 0, GL_RGBA8, 4, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    Core_TexParameteri(&core, GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
}

struct Want { ULONG on, known[2], col[2], row[2], tex[2], gen[2], proj[2], how; };

static ULONG checked[4], unknown;       /* by the units that were on */
static ULONG projected;                 /* ... with a q row of their own, */
static ULONG beside, high, sized;       /* ... with the other unit on without one, on a unit above
                                         * 1, with a texture of 48 x 40 */
static ULONG made[3];                   /* a generated Q, a generated R, either with the vertex's s, t */

static ULONG frame(ULONG seed)
{
    static struct Want want[COLS * ROWS];
    ULONG n, k, u, rgb, a, got[2][2], bad;
    double z;

    rnd = seed * 7919;
    Fresh(seed);
    for (n = 1; n < COLS * ROWS; n++)
    {
        for (k = Rand(5); k > 0; k--)
            switch (Rand(8))
            {
                case 0: case 1: case 2: MatrixCall(); break;
                case 3: Active(Rand(2)); break;
                case 4: if (Rand(2)) Units(); break;
                case 5: PlaneCall(); break;
                case 6: Bind(); break;
                default: Between(); break;
            }
        for (u = 0; u < 2; u++)
            for (k = 0; k < 2; k++)
                if (Rand(3))
                {
                    gl[u].tc[k] = (double) Rand(64) / 32.0 + 29.0 / 4096;
                    gl[u].slope[k] = (double) Rand(16) / 32.0;
                }
        z = Some();
        want[n].on = gl[0].on | (gl[1].on << 1);
        want[n].how = Rand(5);
        for (u = 0; u < 2; u++)
        {
            want[n].known[u] = (ULONG) Expect(u, n, z, &want[n].col[u], &want[n].row[u], &want[n].gen[u],
                                              &want[n].proj[u]);
            want[n].tex[u] = gl[u].tex;
        }
        Quad(n, want[n].how, z);
    }
    CHECK_INT(cs.error, R2_OK);
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    Sim_Init(&sim, vram, 0, VRAM_SIZE, cs.swap, 1);
    Sim_Run(&sim, stream, (ULONG) (cs.ptr - stream));
    CHECK_INT(sim.unsupported, 0);
    CHECK_INT(sim.pvs_errors, 0);
    bad = 0;
    for (n = 1; n < COLS * ROWS; n++)
    {
        k = W_ * (H_ - 1 - (CELL_H * (n / COLS) + 5)) + CELL_W * (n % COLS) + 7;
        rgb = Sim_Pixel(&sim, COLOR_GPU, W_, R_COLOR_FORMAT_ARGB8888, k % W_, k / W_);
        a = R2Cs_Swap32(vram[COLOR_GPU / 4 + k]) >> 24;
        got[0][0] = ((rgb >> 16) & 255) / 4;
        got[0][1] = ((rgb >> 8) & 255) / 4;
        got[1][0] = (rgb & 255) / 4;
        got[1][1] = a / 4;
        for (u = 0; u < 2; u++)
        {
            if (!((want[n].on >> u) & 1))
                continue;
            if (!want[n].known[u])
            {
                unknown++;
                continue;
            }
            checked[want[n].on]++;
            made[0] += (want[n].gen[u] >> 3) & 1;
            made[1] += (want[n].gen[u] >> 2) & 1;
            made[2] += want[n].gen[u] != 0 && (want[n].gen[u] & 3) == 0;
            if (want[n].proj[u])
            {
                projected++;
                beside += (want[n].on == 3 && !want[n].proj[1 - u]) ? 1 : 0;
                high += (at[u] > 1) ? 1 : 0;
                sized += (want[n].tex[u] == 2) ? 1 : 0;
            }
            tk_run++;
            if (got[u][0] == want[n].col[u] && got[u][1] == want[n].row[u])
                continue;
            tk_fail++;
            if (bad++ < 4)
                printf("FAIL frame %lu cell %lu unit %lu (units %lu, planes %lu, q row %lu, texture %lu, draw %lu): texel %lu %lu, want %lu %lu\n",
                       (unsigned long) seed, (unsigned long) n, (unsigned long) at[u], (unsigned long) want[n].on,
                       (unsigned long) want[n].gen[u], (unsigned long) want[n].proj[u], (unsigned long) want[n].tex[u],
                       (unsigned long) want[n].how,
                       (unsigned long) got[u][0], (unsigned long) got[u][1], (unsigned long) want[n].col[u],
                       (unsigned long) want[n].row[u]);
        }
    }
    return bad;
}

int main(int argc, char **argv)
{
    ULONG i, n, bad;

    n = argc > 1 ? (ULONG) atol(argv[1]) : 100;
    vram = (ULONG *) calloc(1, VRAM_SIZE);
    if (vram == NULL)
        return 1;
    bad = 0;
    for (i = 1; i <= n; i++)
        bad += frame(i);
    printf("  texels as GL says: the first unit alone %lu, the second %lu, both %lu; %lu not told, %lu wrong\n",
           (unsigned long) checked[1], (unsigned long) checked[2], (unsigned long) checked[3],
           (unsigned long) unknown, (unsigned long) bad);
    printf("  projected %lu: %lu beside a unit that is not, %lu above unit 1, %lu from 48 x 40\n",
           (unsigned long) projected, (unsigned long) beside, (unsigned long) high, (unsigned long) sized);
    printf("  generated: Q %lu, R %lu, one of them with the vertex's s and t %lu\n", (unsigned long) made[0],
           (unsigned long) made[1], (unsigned long) made[2]);
    CHECK(checked[1] > 20 * n && checked[2] > 20 * n && checked[3] > 40 * n && projected > 40 * n);
    CHECK(beside > 20 * n && high > 10 * n && sized > 5 * n);
    CHECK(made[0] > 20 * n && made[1] > 20 * n && made[2] > 5 * n);
    return tk_done("test_texmatrix");
}
