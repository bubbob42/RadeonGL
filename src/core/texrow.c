/*
 * texrow.c -- rows of texels into 16-bit storage, two a dword (2026-12-28)
 *
 * tex13.c takes a pixel apart into four bytes and packs them again, two
 * calls and up to four divisions a texel; texture.c's general way does the
 * same in line, without the divisions. MEASURED on the A4000D with 0.77, us
 * a texel (GLBench traffic.up16, glTexSubImage2D 256 x 256):
 *   words        RGB 565 -> RGB565 6.2, BGRA 4444_REV and RGBA 4444 ->
 *                ARGB4444 7.3, RGBA 5551 -> ARGB1555 6.6; but 0.26 for
 *                BGRA 1555_REV -> ARGB1555, which tex13.c copied
 *   ARGB words   -> ARGB1555 4.6, -> ARGB4444 4.4, -> RGB565 1.7
 *   RGBA bytes   -> ARGB4444 3.1, -> RGB565 1.6; -> ARGB1555 0.50, which
 *                had a loop of its own in tex13.c
 * (Bytes and ARGB words into GL_RGB, GL_RGB5 and GL_RGBA are texture.c's;
 * GL_RGBA4, GL_RGB5_A1 and GL 1.2's 16-bit words are tex13.c's.)
 *
 * Here the pairs whose texel is a few shifts away from the pixel, exactly
 * as the general way makes it: a component of 5, 6 or 4 bits goes to a byte
 * and back unchanged, one of 8 bits keeps its top bits, alpha in ARGB1555
 * is its top bit (set from 128).
 *
 *   the same words   GL_RGB + 5_6_5, GL_BGR + 5_6_5_REV and MiniGL's 5_6_5
 *                    into RGB565; GL_BGRA + 4_4_4_4_REV and MiniGL's 4_4_4_4
 *                    into ARGB4444; GL_BGRA + 1_5_5_5_REV into ARGB1555
 *   rotated          GL_RGBA + 4_4_4_4 into ARGB4444, GL_RGBA + 5_5_5_1 into
 *                    ARGB1555: alpha from the low end to the high one
 *   32-bit pixels    GL_BGRA + 8_8_8_8_REV (native ARGB words) and GL_RGBA
 *                    bytes into all three
 *
 * No storage of these has an alpha the pixel must not reach: GL_RGB is
 * RGB565 (or ARGB8888, not here), ARGB4444 and ARGB1555 are GL_RGBA's alone
 * (tex13.c Store, texture.c HwOf). test_texrow.c compares every pair with
 * the general way's texels.
 *
 * Linked behind everything (Makefile CORE_V31), so that no code moves.
 */

#include "core.h"
#include "coreint.h"
#include "r200reg.h"

/* The ways, Tex_RowWay's answer; from ROW_PIXEL32 on a pixel has 4 bytes */
#define ROW_WORDS       1               /* native words as they are */
#define ROW_WORDSBE     2               /* big-endian ones: the 68k's own */
#define ROW_ROR4        3               /* RGBA 4444 -> ARGB4444 */
#define ROW_ROR1        4               /* RGBA 5551 -> ARGB1555 */
#define ROW_PIXEL32     5
#define ROW_ARGB565     5               /* native ARGB words */
#define ROW_ARGB4444    6
#define ROW_ARGB1555    7
#define ROW_RGBA565     8               /* R G B A bytes */
#define ROW_RGBA4444    9
#define ROW_RGBA1555    10

/* TWO: two 16-bit pixels, the first in the high half. ARGB, RGBA: a pixel of
 * 32 bits as 0xAARRGGBB. The library's compiler loads a longword from any
 * address (its CPUs, the 68020 and up, do); elsewhere byte by byte. */
#if defined(__GNUC__) && defined(__mc68000__)
#define ROW_LOAD(p)     (*(const ULONG *) (const void *) (p))
#define ROW_TWO(p, way) ROW_LOAD(p)
#define ROW_ONE(p, way) ((ULONG) *(const UWORD *) (const void *) (p))
#define ROW_ARGB(p)     ROW_LOAD(p)
#define ROW_RGBA(p)     ((ROW_LOAD(p) >> 8) | (ROW_LOAD(p) << 24))
#else
static ULONG One(const UBYTE *p, ULONG way)
{
    UWORD w;
    UBYTE *d;

    if (way == ROW_WORDSBE)
        return ((ULONG) p[0] << 8) | p[1];
    d = (UBYTE *) &w;
    d[0] = p[0];
    d[1] = p[1];
    return w;
}

static ULONG Argb(const UBYTE *p)
{
    ULONG w;
    UBYTE *d;

    d = (UBYTE *) &w;
    d[0] = p[0];
    d[1] = p[1];
    d[2] = p[2];
    d[3] = p[3];
    return w;
}
#define ROW_TWO(p, way) ((One((p), (way)) << 16) | One((p) + 2, (way)))
#define ROW_ONE(p, way) One((p), (way))
#define ROW_ARGB(p)     Argb(p)
#define ROW_RGBA(p)     (((ULONG) (p)[3] << 24) | ((ULONG) (p)[0] << 16) | ((ULONG) (p)[1] << 8) | (p)[2])
#endif

/* 0xAARRGGBB as a texel added to g, its 16 bits together where green sits
 * already: red (and alpha) come down to it, blue comes up. The texel's
 * lowest bit is bit AT_... */
#define ADD565(g, v)    (g) |= (v) & 0x0000fc00UL; (g) |= ((v) >> 3) & 0x001f0000UL; \
                        (g) |= ((v) << 2) & 0x000003e0UL
#define ADD4444(g, v)   (g) |= (v) & 0x0000f000UL; (g) |= ((v) >> 4) & 0x000f0000UL; \
                        (g) |= ((v) >> 8) & 0x00f00000UL; (g) |= ((v) << 4) & 0x00000f00UL
#define ADD1555(g, v)   (g) |= (v) & 0x0000f800UL; (g) |= ((v) >> 3) & 0x001f0000UL; \
                        (g) |= ((v) >> 10) & 0x00200000UL; (g) |= ((v) << 3) & 0x000007c0UL
#define AT_565      5
#define AT_4444     8
#define AT_1555     6

#define ROR(v, n)   (((v) >> (n)) | ((v) << (32 - (n))))

/* two words of RGBA 4444 or 5551, turned by its alpha's bits as one: only
 * the two alphas are in each other's place then */
#define ROR4(v)     (v = ROR(v, 4), (ROR(v, 16) & 0x0fff0fffUL) | (v & 0xf000f000UL))
#define ROR1(v)     (v = ROR(v, 1), (ROR(v, 16) & 0x7fff7fffUL) | (v & 0x80008000UL))
#define AS_IS(v)    ROR(v, 16)

/* a dword as the CPU stores it, and back (tex_swap) */
#define ROW_SWAP(sw, v) { if (sw) R2_SWAPI(v); }

/* The way of 32-bit pixels into 16-bit storage f, argb: native words, else
 * R G B A bytes */
static ULONG Way32(ULONG f, ULONG argb)
{
    ULONG way;

    way = (f == R_TXFORMAT_RGB565) ? ROW_ARGB565 : (f == R_TXFORMAT_ARGB4444) ? ROW_ARGB4444 : ROW_ARGB1555;
    return argb ? way : way + (ROW_RGBA565 - ROW_ARGB565);
}

#if defined(__GNUC__) && defined(__mc68000__)
#define ROW_APART __attribute__((noinline))
#else
#define ROW_APART
#endif

/* How a row of these pixels goes into storage hwfmt here, or 0: not at all.
 * swap: GL_UNPACK_SWAP_BYTES (tex13.c ignores it for MiniGL's words and for
 * bytes) */
ULONG Tex_RowWay(ULONG hwfmt, ULONG format, ULONG type, ULONG swap)
{
    ULONG f;

    f = hwfmt & R_TXFORMAT_FORMAT_MASK;
    if (f != R_TXFORMAT_RGB565 && f != R_TXFORMAT_ARGB4444 && f != R_TXFORMAT_ARGB1555)
        return 0;
    if (format == MGL_UNSIGNED_SHORT_4_4_4_4 || type == MGL_UNSIGNED_SHORT_4_4_4_4)
        return (f == R_TXFORMAT_ARGB4444) ? (ULONG) ROW_WORDSBE : 0UL;
    if (format == MGL_UNSIGNED_SHORT_5_6_5 || type == MGL_UNSIGNED_SHORT_5_6_5)
        return (f == R_TXFORMAT_RGB565) ? (ULONG) ROW_WORDSBE : 0UL;
    if (type == GL_UNSIGNED_BYTE)
        return (format == GL_RGBA) ? Way32(f, 0) : 0UL;
    if (swap)
        return 0;
    switch (type)
    {
        case GL_UNSIGNED_INT_8_8_8_8_REV:
            return (format == GL_BGRA) ? Way32(f, 1) : 0UL;
        case GL_UNSIGNED_SHORT_5_6_5:
            return (f == R_TXFORMAT_RGB565 && format == GL_RGB) ? (ULONG) ROW_WORDS : 0UL;
        case GL_UNSIGNED_SHORT_5_6_5_REV:
            return (f == R_TXFORMAT_RGB565 && format == GL_BGR) ? (ULONG) ROW_WORDS : 0UL;
        case GL_UNSIGNED_SHORT_4_4_4_4_REV:
            return (f == R_TXFORMAT_ARGB4444 && format == GL_BGRA) ? (ULONG) ROW_WORDS : 0UL;
        case GL_UNSIGNED_SHORT_1_5_5_5_REV:
            return (f == R_TXFORMAT_ARGB1555 && format == GL_BGRA) ? (ULONG) ROW_WORDS : 0UL;
        case GL_UNSIGNED_SHORT_4_4_4_4:
            return (f == R_TXFORMAT_ARGB4444 && format == GL_RGBA) ? (ULONG) ROW_ROR4 : 0UL;
        case GL_UNSIGNED_SHORT_5_5_5_1:
            return (f == R_TXFORMAT_ARGB1555 && format == GL_RGBA) ? (ULONG) ROW_ROR1 : 0UL;
    }
    return 0;
}

/* One pixel as a texel, in the low half */
static ULONG Texel(const UBYTE *p, ULONG way)
{
    ULONG v;
    ULONG g;

    if (way < ROW_PIXEL32)
    {
        v = ROW_ONE(p, way);
        if (way == ROW_ROR4)
            v = (v >> 4) | ((v & 0x000fUL) << 12);
        else if (way == ROW_ROR1)
            v = (v >> 1) | ((v & 0x0001UL) << 15);
        return v;
    }
    v = (way >= ROW_RGBA565) ? ROW_RGBA(p) : ROW_ARGB(p);
    g = 0;
    if (way == ROW_ARGB565 || way == ROW_RGBA565)
    {
        ADD565(g, v);
        return g >> AT_565;
    }
    if (way == ROW_ARGB4444 || way == ROW_RGBA4444)
    {
        ADD4444(g, v);
        return g >> AT_4444;
    }
    ADD1555(g, v);
    return g >> AT_1555;
}

/* n dwords (not 0) from words */
#define WORDS(CONV)                                 \
    do                                              \
    {                                               \
        v = ROW_TWO(p, way);                        \
        p += 4;                                     \
        g = CONV(v);                                \
        ROW_SWAP(sw, g)                             \
        *dst++ = g;                                 \
    }                                               \
    while (--n != 0)

/* n dwords (not 0) from pixels of 32 bits. The second pixel's texel turned
 * by 16 bits goes around the first's, and a turn puts both in place, the
 * first in the low half. */
#define PIXELS(LOAD, ADD, AT)                       \
    do                                              \
    {                                               \
        v = LOAD(p + 4);                            \
        g = 0;                                      \
        ADD(g, v);                                  \
        g = ROR(g, 16);                             \
        v = LOAD(p);                                \
        p += 8;                                     \
        ADD(g, v);                                  \
        g = ROR(g, AT);                             \
        ROW_SWAP(sw, g)                             \
        *dst++ = g;                                 \
    }                                               \
    while (--n != 0)

/* w texels of one source row to byte offset at of the heap (even: texel by
 * texel), the way Tex_RowWay gave. Whole dwords are only written; at a row's
 * ends the half beside it is read and stays. The ends come first, so that
 * the loops have the registers to themselves. */
static void Row16(struct Core *c, ULONG way, ULONG at, ULONG w, const UBYTE *p)
{
    ULONG *dst;
    ULONG sw;
    ULONG n;
    ULONG v;
    ULONG g;

    if (w == 0)
        return;
    dst = c->heap.cpu + at / 4;
    sw = c->tex_swap;
    if ((at & 2) != 0)
    {
        v = *dst;
        ROW_SWAP(sw, v)
        g = (Texel(p, way) << 16) | (v & 0x0000ffffUL);
        ROW_SWAP(sw, g)
        *dst++ = g;
        p += (way >= ROW_PIXEL32) ? 4 : 2;
        w--;
    }
    n = w / 2;
    if ((w & 1) != 0)
    {
        v = dst[n];
        ROW_SWAP(sw, v)
        g = (v & 0xffff0000UL) | Texel(p + n * ((way >= ROW_PIXEL32) ? 8 : 4), way);
        ROW_SWAP(sw, g)
        dst[n] = g;
    }
    if (n == 0)
        return;
    switch (way)
    {
        case ROW_ROR4:      WORDS(ROR4); break;
        case ROW_ROR1:      WORDS(ROR1); break;
        case ROW_ARGB565:   PIXELS(ROW_ARGB, ADD565, AT_565); break;
        case ROW_ARGB4444:  PIXELS(ROW_ARGB, ADD4444, AT_4444); break;
        case ROW_ARGB1555:  PIXELS(ROW_ARGB, ADD1555, AT_1555); break;
        case ROW_RGBA565:   PIXELS(ROW_RGBA, ADD565, AT_565); break;
        case ROW_RGBA4444:  PIXELS(ROW_RGBA, ADD4444, AT_4444); break;
        case ROW_RGBA1555:  PIXELS(ROW_RGBA, ADD1555, AT_1555); break;
        default:            WORDS(AS_IS); break;
    }
}

void Tex_Rows(struct Core *c, struct CoreTex *t, ULONG way, ULONG at, ULONG pitch, ULONG w, ULONG h,
              const UBYTE *pixels, ULONG stride)
{
    ULONG *p;

    Core_TexHazard(c, t);           /* the GPU may still read the old texels */
    if (c->vram_begin != NULL)
    {
        /* where the heap is now (a back end's video RAM may have moved) */
        p = c->vram_begin(c->env.env);
        if (p == NULL)
        {
            c->stat_vram_lost++;
            return;
        }
        c->heap.cpu = p;
    }
    at += t->gpu - c->heap.gpu;
    for (; h != 0; h--)
    {
        Row16(c, way, at, w, pixels);
        at += pitch;
        pixels += stride;
    }
    if (c->vram_end != NULL)
        c->vram_end(c->env.env);
}

/* texture.c's uploads come by here: its general way took about 60
 * instructions a texel of GL_RGBA bytes or ARGB words into RGB565 or
 * ARGB4444. Everything else goes on to it at once, GLQuake's lightmaps
 * among it. Rows as in Upload, GL's default layout. */
static ROW_APART void Upload32(struct Core *c, struct CoreTex *t, ULONG l, ULONG x, ULONG y, ULONG w, ULONG h,
                               ULONG argb, const UBYTE *pixels)
{
#ifdef RGL_PROBES
    R2E_TexDirty = 1;               /* RadeonGLTexFlush, as in Upload */
#endif
    Tex_Rows(c, t, Way32(t->hwfmt & R_TXFORMAT_FORMAT_MASK, argb), t->lofs[l] + y * t->pitch[l] + x * 2,
             t->pitch[l], w, h, pixels, w * 4);
}

void Tex_Upload(struct Core *c, struct CoreTex *t, ULONG l, ULONG x, ULONG y, ULONG w, ULONG h, ULONG src,
                ULONG bpp, const UBYTE *pixels)
{
    if (bpp == 4 && t->cpp == 2 && (t->base == GL_RGB || t->base == GL_RGBA))
        Upload32(c, t, l, x, y, w, h, src == TEX_SRC_ARGB32, pixels);
    else
        Upload(c, t, l, x, y, w, h, src, bpp, pixels);
}
