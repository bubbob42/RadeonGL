/*
 * test_texrow.c -- texel uploads against a slow reference of this file's
 * own (2026-12-28, src/core/texrow.c).
 *
 * The reference knows a pixel layout as the place and width of its red,
 * green, blue and alpha in a word (Lay[]) and a storage as the bits a
 * component keeps (Sto[]), and nothing of the core's functions. A model of
 * the texture's memory takes every upload the core takes; the two are
 * compared whole, with 64 bytes on either side, so a texel beside the
 * rectangle that changes is a fault too.
 *
 *   Words   all 65536 values of a 16-bit pixel, and 32-bit ones with every
 *           level of every channel, into every storage
 *   Rects   x 0..3, widths 0..9
 *   Unpack  GL_UNPACK_ALIGNMENT, ROW_LENGTH, SKIP_*, SWAP_BYTES and
 *           pointers off their alignment, drawn at random
 *
 * each into a texture texture.c stores, one tex13.c stores, a mip level, a
 * cube face and a 3D texture, with the bytes reversed for the bus
 * (tex_swap) and not. It passed on 0.77's uploads before texrow.c was
 * there: the reference is what the general way gives.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "testkit.h"
#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "core31.h"

#define TEX_GPU     0x00400000UL
#define TEX_SIZE    0x00800000UL
#define VRAM_SIZE   0x01000000UL
#define EDGE        64UL                /* bytes watched on either side */

static ULONG stream[200000];
static ULONG *vram;
static struct Core core;
static struct R2Cs cs;

static APTR HostAlloc(APTR env, ULONG size) { (void) env; return calloc(1, size); }
static void HostFree(APTR env, APTR mem, ULONG size) { (void) env; (void) size; free(mem); }
static LONG HostIdle(APTR env) { (void) env; return 0; }

static ULONG seed = 20261228UL;
static ULONG Rnd(void)
{
    seed = seed * 1664525UL + 1013904223UL;
    return (seed >> 11) ^ (seed << 13);
}
static ULONG Below(ULONG n) { return (Rnd() >> 4) % n; }

static void Fresh(ULONG tex_swap)
{
    struct CoreTarget t;
    struct CoreEnv e;

    Core_Free(&core);
    memset(&core, 0, sizeof(core));
    memset(&e, 0, sizeof(e));
    R2Cs_InitBuffer(&cs, stream, sizeof(stream) / 4, 1);
    t.width = 320;
    t.height = 240;
    t.color_gpu = 0x00100000UL;
    t.color_pitch = 320;
    t.color_format = R_COLOR_FORMAT_RGB565;
    t.depth_gpu = 0x00200000UL;
    t.depth_pitch = 320;
    e.alloc = HostAlloc;
    e.free = HostFree;
    e.wait_idle = HostIdle;
    e.env = NULL;
    CHECK_INT(Core_Init(&core, &cs, &e, &t, TEX_GPU, vram + TEX_GPU / 4, TEX_SIZE), GL_NO_ERROR);
    core.tex_swap = tex_swap;
}

/* --- The reference ---------------------------------------------------------------- */

#define NATIVE  0                       /* a word in the CPU's order, GL_UNPACK_SWAP_BYTES turns it */
#define BIG     1                       /* big-endian whatever the CPU, SWAP_BYTES turns it (MiniGL's) */
#define BYTES   2                       /* bytes: big-endian here, SWAP_BYTES leaves them */

struct Lay
{
    const char *name;
    ULONG format, type;
    ULONG bytes;                        /* a pixel */
    ULONG elem;                         /* GL's element: what GL_UNPACK_ALIGNMENT is compared with */
    ULONG order;
    ULONG at[4], bits[4];               /* R, G, B, A in the word; 0 bits: not there */
};

static const struct Lay lay[] =
{
    { "RGB 565", GL_RGB, GL_UNSIGNED_SHORT_5_6_5, 2, 2, NATIVE, { 11, 5, 0, 0 }, { 5, 6, 5, 0 } },
    { "RGB 565_REV", GL_RGB, GL_UNSIGNED_SHORT_5_6_5_REV, 2, 2, NATIVE, { 0, 5, 11, 0 }, { 5, 6, 5, 0 } },
    { "BGR 565", GL_BGR, GL_UNSIGNED_SHORT_5_6_5, 2, 2, NATIVE, { 0, 5, 11, 0 }, { 5, 6, 5, 0 } },
    { "BGR 565_REV", GL_BGR, GL_UNSIGNED_SHORT_5_6_5_REV, 2, 2, NATIVE, { 11, 5, 0, 0 }, { 5, 6, 5, 0 } },
    { "RGBA 4444", GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, 2, 2, NATIVE, { 12, 8, 4, 0 }, { 4, 4, 4, 4 } },
    { "RGBA 4444_REV", GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4_REV, 2, 2, NATIVE, { 0, 4, 8, 12 }, { 4, 4, 4, 4 } },
    { "BGRA 4444", GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4, 2, 2, NATIVE, { 4, 8, 12, 0 }, { 4, 4, 4, 4 } },
    { "BGRA 4444_REV", GL_BGRA, GL_UNSIGNED_SHORT_4_4_4_4_REV, 2, 2, NATIVE, { 8, 4, 0, 12 }, { 4, 4, 4, 4 } },
    { "RGBA 5551", GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, 2, 2, NATIVE, { 11, 6, 1, 0 }, { 5, 5, 5, 1 } },
    { "RGBA 1555_REV", GL_RGBA, GL_UNSIGNED_SHORT_1_5_5_5_REV, 2, 2, NATIVE, { 0, 5, 10, 15 }, { 5, 5, 5, 1 } },
    { "BGRA 5551", GL_BGRA, GL_UNSIGNED_SHORT_5_5_5_1, 2, 2, NATIVE, { 1, 6, 11, 0 }, { 5, 5, 5, 1 } },
    { "BGRA 1555_REV", GL_BGRA, GL_UNSIGNED_SHORT_1_5_5_5_REV, 2, 2, NATIVE, { 10, 5, 0, 15 }, { 5, 5, 5, 1 } },
    { "MGL 565", MGL_UNSIGNED_SHORT_5_6_5, GL_UNSIGNED_BYTE, 2, 2, BIG, { 11, 5, 0, 0 }, { 5, 6, 5, 0 } },
    { "RGB, MGL 565", GL_RGB, MGL_UNSIGNED_SHORT_5_6_5, 2, 2, BIG, { 11, 5, 0, 0 }, { 5, 6, 5, 0 } },
    { "MGL 4444", MGL_UNSIGNED_SHORT_4_4_4_4, GL_UNSIGNED_BYTE, 2, 2, BIG, { 8, 4, 0, 12 }, { 4, 4, 4, 4 } },
    { "RGBA, MGL 4444", GL_RGBA, MGL_UNSIGNED_SHORT_4_4_4_4, 2, 2, BIG, { 8, 4, 0, 12 }, { 4, 4, 4, 4 } },
    { "BGRA 8888_REV", GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, 4, 4, NATIVE, { 16, 8, 0, 24 }, { 8, 8, 8, 8 } },
    { "BGRA 8888", GL_BGRA, GL_UNSIGNED_INT_8_8_8_8, 4, 4, NATIVE, { 8, 16, 24, 0 }, { 8, 8, 8, 8 } },
    { "RGBA 8888_REV", GL_RGBA, GL_UNSIGNED_INT_8_8_8_8_REV, 4, 4, NATIVE, { 0, 8, 16, 24 }, { 8, 8, 8, 8 } },
    { "RGBA 8888", GL_RGBA, GL_UNSIGNED_INT_8_8_8_8, 4, 4, NATIVE, { 24, 16, 8, 0 }, { 8, 8, 8, 8 } },
    { "RGBA 1010102", GL_RGBA, GL_UNSIGNED_INT_10_10_10_2, 4, 4, NATIVE, { 22, 12, 2, 0 }, { 10, 10, 10, 2 } },
    { "RGBA bytes", GL_RGBA, GL_UNSIGNED_BYTE, 4, 1, BYTES, { 24, 16, 8, 0 }, { 8, 8, 8, 8 } },
    { "BGRA bytes", GL_BGRA, GL_UNSIGNED_BYTE, 4, 1, BYTES, { 8, 16, 24, 0 }, { 8, 8, 8, 8 } }
};
#define LAYS    (sizeof(lay) / sizeof(lay[0]))

struct Sto
{
    const char *name;
    LONG internal;
    ULONG hwfmt;                        /* what the core must choose: R_TXFORMAT_..., without its flags */
    ULONG cpp;
    ULONG at[4], bits[4];               /* R, G, B, A in the texel */
    ULONG own;                          /* texture.c can store it (GL_RGB5_A1: tex13.c alone) */
    ULONG ones;                         /* bits set whatever the pixel says (GL_RGB8's alpha) */
};

static const struct Sto sto[] =
{
    { "GL_RGB", GL_RGB, R_TXFORMAT_RGB565, 2, { 11, 5, 0, 0 }, { 5, 6, 5, 0 }, 1, 0 },
    { "GL_RGBA", GL_RGBA, R_TXFORMAT_ARGB4444, 2, { 8, 4, 0, 12 }, { 4, 4, 4, 4 }, 1, 0 },
    { "GL_RGB5_A1", GL_RGB5_A1, R_TXFORMAT_ARGB1555, 2, { 10, 5, 0, 15 }, { 5, 5, 5, 1 }, 0, 0 },
    { "GL_LUMINANCE_ALPHA", GL_LUMINANCE_ALPHA, R_TXFORMAT_AI88, 2, { 0, 0, 0, 8 }, { 8, 0, 0, 8 }, 1, 0 },
    { "GL_LUMINANCE", GL_LUMINANCE, R_TXFORMAT_I8, 1, { 0, 0, 0, 0 }, { 8, 0, 0, 0 }, 1, 0 },
    { "GL_RGB8", GL_RGB8, R_TXFORMAT_ARGB8888, 4, { 16, 8, 0, 0 }, { 8, 8, 8, 0 }, 1, 0xff000000UL },
    { "GL_RGBA8", GL_RGBA8, R_TXFORMAT_ARGB8888, 4, { 16, 8, 0, 24 }, { 8, 8, 8, 8 }, 1, 0 }
};
#define STOS    (sizeof(sto) / sizeof(sto[0]))

/* The pixel's word: its value, whatever the CPU's byte order */
static ULONG PixelWord(const struct Lay *l, ULONG swap, const UBYTE *p)
{
    UBYTE b[4];
    UWORD w16;
    ULONG w32;
    ULONG i;

    for (i = 0; i < l->bytes; i++)
        b[i] = p[(swap && l->order != BYTES) ? l->bytes - 1 - i : i];
    if (l->order == NATIVE)
    {
        if (l->bytes == 2)
        {
            memcpy(&w16, b, 2);
            return w16;
        }
        memcpy(&w32, b, 4);
        return w32;
    }
    w32 = 0;
    for (i = 0; i < l->bytes; i++)
        w32 = w32 * 256 + b[i];
    return w32;
}

/* The texel: each component to the nearest of 256 levels, then its top bits
 * (one bit: set from 128) */
static ULONG Want(const struct Lay *l, const struct Sto *s, ULONG word)
{
    ULONG k, v, max, level, texel;

    texel = s->ones;
    for (k = 0; k < 4; k++)
    {
        if (s->bits[k] == 0)
            continue;
        level = (k == 3) ? 255 : 0;     /* GL: no alpha is 1 */
        if (l->bits[k] != 0)
        {
            max = (1UL << l->bits[k]) - 1;
            v = (word >> l->at[k]) & max;
            level = (ULONG) ((double) v * 255.0 / (double) max + 0.5);
        }
        texel |= (level >> (8 - s->bits[k])) << s->at[k];
    }
    return texel;
}

/* --- The model ---------------------------------------------------------------------- */

#define R_OWN       0                   /* a 2D texture texture.c stores (GL_RGB5_A1: tex13.c) */
#define R_X13       1                   /* ... one tex13.c stores */
#define R_MIP       2                   /* its level 1 */
#define R_CUBE      3                   /* a cube map's face */
#define R_VOL       4                   /* a 3D texture's slices */
#define ROUTES      5
static const char *const route_name[ROUTES] = { "texture.c", "tex13.c", "mip level", "cube face", "3D" };

static ULONG model32[0x00300000 / 4];   /* the texture's bytes as the GPU sees them */
#define model   ((UBYTE *) model32)
static struct CoreTex *tex;
static ULONG span;
static ULONG bad;                       /* faults said for the case at hand */

/* Random texels in and around the texture, and the model the same (this
 * host is little-endian, as the GPU) */
static void Fill(void)
{
    ULONG *v;
    ULONG i;

    v = vram + (tex->gpu - EDGE) / 4;
    span = tex->bytes + 2 * EDGE;
    if (tex->gpu == 0 || span > sizeof(model32))
    {
        printf("test_texrow: no texture, or one larger than the model\n");
        exit(1);
    }
    for (i = 0; i < span / 4; i++)
    {
        model32[i] = Rnd();
        v[i] = core.tex_swap ? R2Cs_Swap32(model32[i]) : model32[i];
    }
}

static int Same(void)
{
    const ULONG *v;
    ULONG i;

    v = vram + (tex->gpu - EDGE) / 4;
    for (i = 0; i < span / 4; i++)
        if (v[i] != (core.tex_swap ? R2Cs_Swap32(model32[i]) : model32[i]))
            return 0;
    return 1;
}

static void Make(ULONG route, const struct Sto *s, LONG w, LONG h)
{
    static const ULONG name = 1;
    ULONG f;

    Core_DeleteTextures(&core, 1, &name);   /* tex13.c keeps a texture it stored once */
    Core_PixelStore(&core, GL_UNPACK_ALIGNMENT, 4);
    Core_PixelStore(&core, GL_UNPACK_ROW_LENGTH, 0);
    Core_PixelStore(&core, GL_UNPACK_SKIP_PIXELS, 0);
    Core_PixelStore(&core, GL_UNPACK_SKIP_ROWS, 0);
    Core_PixelStore(&core, GL_UNPACK_SWAP_BYTES, 0);
    switch (route)
    {
        case R_OWN:
            Core_BindTexture(&core, GL_TEXTURE_2D, 1);
            Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, s->internal, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            break;
        case R_X13:
            Core_BindTexture(&core, GL_TEXTURE_2D, 1);
            Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, s->internal, w, h, 0, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, NULL);
            break;
        case R_MIP:
            Core_BindTexture(&core, GL_TEXTURE_2D, 1);
            Core_TexImage2DX(&core, GL_TEXTURE_2D, 0, s->internal, 2 * w, 2 * h, 0, GL_RGBA,
                             GL_UNSIGNED_SHORT_5_5_5_1, NULL);
            Core_TexImage2DX(&core, GL_TEXTURE_2D, 1, s->internal, w, h, 0, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, NULL);
            break;
        case R_CUBE:
            Core_BindTexture(&core, GL_TEXTURE_CUBE_MAP, 1);
            for (f = 0; f < 6; f++)
                Core_TexImage2DX(&core, GL_TEXTURE_CUBE_MAP_POSITIVE_X + f, 0, s->internal, w, h, 0, GL_RGBA,
                                 GL_UNSIGNED_BYTE, NULL);
            break;
        default:
            Core_BindTexture(&core, GL_TEXTURE_3D, 1);
            Core31_TexImage3D(&core, GL_TEXTURE_3D, 0, s->internal, w, h, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
            break;
    }
    CHECK_INT(Core_GetError(&core), GL_NO_ERROR);
    tex = core.tex[1];
    CHECK_HEX(tex->hwfmt & R_TXFORMAT_FORMAT_MASK, s->hwfmt);
    CHECK_INT(tex->cpp, s->cpp);
    CHECK_INT(tex->x13 != 0, route != R_OWN || !s->own);
}

struct Unp
{
    ULONG align, row, skip_px, skip_rows, swap;
};
static const struct Unp plain_unpack = { 4, 0, 0, 0, 0 };

/* One sub-image into the core and into the model; image: 1 for
 * glTexImage2D (x and y 0, the level's whole size) */
static void Put(ULONG route, const struct Lay *l, const struct Sto *s, const struct Unp *u, ULONG x, ULONG y,
                ULONG w, ULONG h, const UBYTE *pixels, ULONG image)
{
    ULONG stride, base, level, face, i, j, k, texel;
    ULONG target;
    const UBYTE *in;
    UBYTE *m;

    level = (route == R_MIP) ? 1 : 0;
    face = (route == R_CUBE) ? Below(6) : 0;
    target = (route == R_CUBE) ? GL_TEXTURE_CUBE_MAP_POSITIVE_X + face : GL_TEXTURE_2D;
    Core_PixelStore(&core, GL_UNPACK_ALIGNMENT, (LONG) u->align);
    Core_PixelStore(&core, GL_UNPACK_ROW_LENGTH, (LONG) u->row);
    Core_PixelStore(&core, GL_UNPACK_SKIP_PIXELS, (LONG) u->skip_px);
    Core_PixelStore(&core, GL_UNPACK_SKIP_ROWS, (LONG) u->skip_rows);
    Core_PixelStore(&core, GL_UNPACK_SWAP_BYTES, (LONG) u->swap);
    if (route == R_VOL)
    {
        if (image)
            Core31_TexImage3D(&core, GL_TEXTURE_3D, 0, s->internal, (LONG) w, (LONG) h / 2, 2, 0, l->format,
                              l->type, pixels);
        else
            Core31_TexSubImage3D(&core, GL_TEXTURE_3D, 0, (LONG) x, (LONG) y % ((LONG) tex->h / 2),
                                 (LONG) y / ((LONG) tex->h / 2), (LONG) w, (LONG) h, 1, l->format, l->type, pixels);
    }
    else if (image)
        Core_TexImage2DX(&core, target, (LONG) level, s->internal, (LONG) w, (LONG) h, 0, l->format, l->type,
                         pixels);
    else
        Core_TexSubImage2DX(&core, target, (LONG) level, (LONG) x, (LONG) y, (LONG) w, (LONG) h, l->format, l->type,
                            pixels);
    /* GL 1.1 3.6.3 */
    stride = (u->row ? u->row : w) * l->bytes;
    if (l->elem < u->align)
        stride = (stride + u->align - 1) / u->align * u->align;
    base = EDGE + face * tex->face_bytes + tex->lofs[level];
    for (j = 0; j < h; j++)
    {
        in = pixels + (u->skip_rows + j) * stride + u->skip_px * l->bytes;
        m = model + base + (y + j) * tex->pitch[level] + x * s->cpp;
        for (i = 0; i < w; i++)
        {
            texel = Want(l, s, PixelWord(l, u->swap, in + i * l->bytes));
            for (k = 0; k < s->cpp; k++)
                *m++ = (UBYTE) (texel >> (8 * k));
        }
    }
    if (Core_GetError(&core) != GL_NO_ERROR || !Same())
    {
        tk_run++;
        tk_fail++;
        if (bad++ == 0)
            printf("FAIL %s: %s into %s, tex_swap %u: %ux%u at %u, %u, alignment %u row %u skip %u, %u swap %u, "
                   "pointer +%u%s\n", route_name[route], l->name, s->name, core.tex_swap, w, h, x, y, u->align,
                   u->row, u->skip_px, u->skip_rows, u->swap, (ULONG) ((size_t) pixels & 3), image ? ", image" : "");
        Fill();                         /* and on from a known state */
    }
    else
        tk_run++;
}

/* What texture.c does otherwise in its own textures, up to 0.77 and as it
 * was before texrow.c, left out here: GL_BGRA + 8_8_8_8_REV read as GL's
 * default has it whatever the unpack state (compat.c's Unpack hands it on
 * as it is), and MiniGL's words into storage of 8 bits a component (565 cut
 * off, not rounded, to bytes; 4444's alpha in GL_RGB8, which nothing reads).
 * And GL_UNPACK_SWAP_BYTES does not turn MiniGL's words for a 3D texture:
 * compat.c does that, for the 2D calls alone. */
static int Reads(ULONG route, const struct Lay *l, const struct Sto *s, const struct Unp *u)
{
    if (route == R_VOL && l->order == BIG && u->swap)
        return 0;
    if (route != R_OWN || tex->x13)
        return 1;
    if (l->order == BIG)
        return s->hwfmt == R_TXFORMAT_RGB565 || s->hwfmt == R_TXFORMAT_ARGB4444;
    return !(l->format == GL_BGRA && l->type == GL_UNSIGNED_INT_8_8_8_8_REV
             && (u->align == 8 || u->row || u->skip_px || u->skip_rows || u->swap));
}

/* --- The cases ------------------------------------------------------------------------ */

#define PIX     0x00080000
static ULONG pix32[PIX / 4];
#define pix     ((UBYTE *) pix32)

/* 256 x 256 pixels: all 65536 words, or every level of each channel among
 * random ones */
static void Words(const struct Lay *l)
{
    ULONG i, v;
    UWORD w;

    for (i = 0; i < 65536UL; i++)
        if (l->bytes == 2)
        {
            w = (UWORD) i;
            memcpy(pix + 2 * i, &w, 2);
        }
        else
        {
            v = Rnd() ^ (Rnd() << 7);
            memcpy(pix + 4 * i, &v, 4);
            pix[4 * i + (i >> 8) % 4] = (UBYTE) i;
        }
}

static void Noise(void)
{
    ULONG i;

    for (i = 0; i < 4096; i++)
        pix[i] = (UBYTE) (Rnd() >> 5);
}

static void Case(ULONG route, const struct Lay *l, const struct Sto *s)
{
    struct Unp u;
    ULONG x, w, h, k;

    bad = 0;
    /* every value, glTexImage2D and glTexSubImage2D */
    if (s->cpp == 2 || route <= R_X13)
    {
        Make(route, s, 256, (route == R_VOL) ? 128 : 256);
        if (!Reads(route, l, s, &plain_unpack))
            return;
        Fill();
        Words(l);
        if (route != R_VOL)             /* (a 3D sub-image here is one slice) */
            Put(route, l, s, &plain_unpack, 0, 0, 256, 256, pix, 0);
        Put(route, l, s, &plain_unpack, 0, 0, 256, 256, pix, 1);
    }
    /* small rectangles */
    Make(route, s, 16, (route == R_VOL) ? 8 : 16);
    Fill();
    Noise();
    for (x = 0; x < 4; x++)
        for (w = 0; w < 10; w++)
            Put(route, l, s, &plain_unpack, x, x + 1, w, 1 + (w & 1), pix, 0);
    for (k = 0; k < 300; k++)
    {
        x = Below(7);
        w = Below(10);
        h = Below(4);
        u.align = 1UL << Below(4);
        u.row = Below(3) ? w + Below(5) : 0;
        u.skip_px = Below(2) ? Below(4) : 0;
        u.skip_rows = Below(2) ? Below(3) : 0;
        u.swap = Below(4) ? 0 : 1;
        if (Reads(route, l, s, &u))
            Put(route, l, s, &u, x, (route == R_VOL) ? Below(2) * 8 + Below(5) : Below(12), w, h,
                pix + 64 + Below(8), 0);
    }
}

int main(void)
{
    ULONG l, s, r, sw;
    UWORD one;

    one = 1;
    if (*(UBYTE *) &one != 1)
    {
        printf("test_texrow: needs a little-endian host\n");
        return 1;
    }
    vram = (ULONG *) calloc(1, VRAM_SIZE);
    memset(&core, 0, sizeof(core));
    for (sw = 0; sw < 2; sw++)
        for (r = 0; r < ROUTES; r++)
        {
            Fresh(sw);
            for (s = 0; s < STOS; s++)
                for (l = 0; l < LAYS; l++)
                    Case(r, &lay[l], &sto[s]);
        }
    Core_Free(&core);
    free(vram);
    return tk_done("test_texrow");
}
