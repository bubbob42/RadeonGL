/*
 * rglread.c -- reading the frame back (2026-11-07, for Reflector's quick
 * frames): glReadPixels, glPixelStorei and MiniGL's mglWriteShotPPM.
 *
 * The frame is in video RAM: the back buffer of a screen or window
 * context (our target bitmap), or the program's bitmap of a bitmap
 * context. Everything drawn so far is finished first (Card_WaitIdle), then
 * the rows are read through a P96 lock of that bitmap -- across the bus at
 * about 4.4 MB/s on the A4000D (MEASURED, BusBench), so 320 x 256 x 32 bit
 * is about 75 ms; the lock holds the board's other drawing for as long.
 * The null card has no pixels: it reads zeros.
 *
 * Triple buffering (cardflip.c, 2026-11-12): glReadPixels and the copies
 * into textures read the screen buffer the frame draws into;
 * mglWriteShotPPM, called between frames, reads the last frame finished.
 *
 * Linked after the hot code (Makefile RGL_OBJS, as rgllight.c).
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <libraries/Picasso96.h>
#include <proto/Picasso96.h>
#include <libraries/minigl_dispatch.h>

#include "rgl_dispatch.h"
#include "rgl.h"
#include "rglint.h"
#include "coreint.h"
#include "r200reg.h"
#include "cardflip.h"
#include <dos/dosextens.h>
#include <intuition/intuitionbase.h>
#include <intuition/intuition.h>
#include <proto/intuition.h>

extern struct IntuitionBase *IntuitionBase;

/* a game on a screen of its own has the card (2026-12-02, at the end) */
static BOOL Held(struct Rgl *r);
static void TaskName(struct Task *t, char *out, ULONG size);
static void HeldDrop(struct Rgl *r);
/* video memory (2026-12-02, at the end) */
static void VramRefused(struct Rgl *r);
static BOOL VramAsk(void);
static BOOL VramText(struct Rgl *r, char *msg, ULONG len);
static void VramRequester(const char *msg);

extern struct Library *P96Base;

/* mglWriteShotPPM reads: with triple buffering, the last frame finished
 * rather than the buffer the next frame will draw into */
static ULONG read_shot = 0;

/* One row of the frame as 0xAARRGGBB, from its bytes in video RAM: the
 * R200's own little-endian formats (the aperture does not swap) */
static void RowArgb(ULONG *out, const UBYTE *p, ULONG n, ULONG fmt)
{
    ULONG i;
    ULONG v;
    ULONG r, g, b;

    for (i = 0; i < n; i++)
    {
        if (fmt == R_COLOR_FORMAT_ARGB8888)
        {
            out[i] = ((ULONG) p[3] << 24) | ((ULONG) p[2] << 16) | ((ULONG) p[1] << 8) | p[0];
            p += 4;
            continue;
        }
        v = (ULONG) p[0] | ((ULONG) p[1] << 8);
        p += 2;
        if (fmt == R_COLOR_FORMAT_ARGB1555)
        {
            r = (v >> 10) & 31;
            g = (v >> 5) & 31;
            b = v & 31;
            out[i] = ((v & 0x8000UL) ? 0xff000000UL : 0) | (((r << 3) | (r >> 2)) << 16)
                   | (((g << 3) | (g >> 2)) << 8) | ((b << 3) | (b >> 2));
        }
        else
        {
            r = (v >> 11) & 31;
            g = (v >> 5) & 63;
            b = v & 31;
            out[i] = 0xff000000UL | (((r << 3) | (r >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8)
                   | ((b << 3) | (b >> 2));
        }
    }
}

/* The frame's bitmap: k->b[]'s index */
static ULONG FrameIndex(const struct Card *k)
{
    return (k->kind == CARD_KIND_BITMAP || CARD_DIRECT(k)) ? CARD_SCREEN : CARD_TARGET;
}

/* Triple buffering: the byte offset of the third drawn into (shot: the
 * newest finished frame -- kicked (now finished), else waiting to be shown,
 * else shown); 0 otherwise -- supersampled too: the frame is in the doubled
 * back buffer, the third holds what the present made of it */
static ULONG FrameThird(const struct Card *k, ULONG idx, ULONG shot)
{
    struct CardFlip *f;
    ULONG i;

    if (idx != CARD_SCREEN || k->kind == CARD_KIND_BITMAP)
        return 0;
    f = k->flip;
    i = f->sm.draw;
    if (shot)
        i = (f->sm.kick != CARD_FLIP_NONE) ? f->sm.kick
          : (f->sm.ready != CARD_FLIP_NONE) ? f->sm.ready : f->sm.show;
    return i * f->panel;
}

/* Inside a lock of the frame's bitmap (ri from it; idx: FrameIndex's): the
 * frame's first pixel (the top row), bytes a row, colour format */
static UBYTE *FrameBase(const struct Card *k, ULONG idx, const struct RenderInfo *ri, ULONG third,
                        ULONG *bpr, ULONG *fmt)
{
    ULONG gpu;

    if (idx == CARD_SCREEN)
    {
        *bpr = (ULONG) ri->BytesPerRow;
        *fmt = k->show_format;
        return (UBYTE *) ri->Memory + third;    /* triple buffering: its third */
    }
    /* the colour buffer starts at the bitmap's first 4 KB boundary of the
     * GPU's address space (card.c TargetAt) */
    gpu = k->fb_start + ((ULONG) ri->Memory - (ULONG) k->membase) % k->ap_size;
    *bpr = k->pitch * k->bpp;
    *fmt = k->color_format;
    return (UBYTE *) ri->Memory + (((gpu + 4095UL) & ~4095UL) - gpu);
}

/* Rows [y0, y1) (GL's, from the bottom) of columns [x0, x1) of the frame,
 * each to fn(ud, GL row, its pixels). FALSE when the frame was out of reach
 * (fn is then never called). fn runs inside the lock: no I/O. */
static BOOL ReadRows(struct Rgl *r, LONG x0, LONG x1, LONG y0, LONG y1,
                     void (*fn)(APTR ud, LONG row, const ULONG *argb), APTR ud)
{
    struct Card *k;
    struct CardBm *b;
    struct BitMap *bm;
    struct RenderInfo ri;
    ULONG *buf;
    UBYTE *base;
    ULONG bpr, bpp, fmt, i, idx;
    LONG lock;
    LONG row;

    buf = (ULONG *) AllocVec((ULONG) (x1 - x0) * 4, MEMF_ANY);
    if (buf == NULL)
        return FALSE;
    k = &r->rad;
    if (!r->real || k->lost != 0 || P96Base == NULL)
    {
        /* the null card: nothing was drawn */
        for (row = 0; row < x1 - x0; row++)
            buf[row] = 0;
        for (row = y0; row < y1; row++)
            fn(ud, row, buf);
        FreeVec(buf);
        return TRUE;
    }
    Card_Obtain();                  /* no other card's frame while this one is read (W3) */
    (void) Card_WaitIdle(k);
    idx = FrameIndex(k);
    b = &k->b[idx];
    bm = b->bm;
    i = FrameThird(k, idx, read_shot);      /* the third drawn into; for the shot the newest */
    if (bm == NULL || b->lock != 0)
    {
        Card_Release();
        FreeVec(buf);
        return FALSE;
    }
    lock = p96LockBitMap(bm, (UBYTE *) &ri, sizeof(ri));
    if (lock == 0 || ri.Memory == NULL || !p96GetBitMapAttr(bm, P96BMA_ISONBOARD))
    {
        p96UnlockBitMap(bm, lock);          /* a lock of 0 too (card.c LockBm) */
        Card_Release();
        FreeVec(buf);
        return FALSE;
    }
    bpp = k->bpp;
    base = FrameBase(k, idx, &ri, i, &bpr, &fmt);
    for (row = y0; row < y1; row++)
    {
        RowArgb(buf, base + (ULONG) ((LONG) k->height - 1 - row) * bpr + (ULONG) x0 * bpp,
                (ULONG) (x1 - x0), fmt);
        fn(ud, row, buf);
    }
    p96UnlockBitMap(bm, lock);
    Card_Release();
    FreeVec(buf);
    return TRUE;
}

/* --- glReadPixels ------------------------------------------------------------------- */

struct ReadTo
{
    UBYTE *pixels;              /* the request's first pixel, GL_PACK_SKIP_* applied */
    LONG x, y, x0;              /* the request's corner; the first column read */
    ULONG stride;               /* bytes a row (GL 1.1 4.3.2: the pack state) */
    ULONG cpp;                  /* bytes a pixel out */
    ULONG format;
    ULONG type, tsize;          /* the component type and its bytes */
    ULONG swap;                 /* GL_PACK_SWAP_BYTES */
    ULONG n;                    /* columns read */
};

/* One component (0..255) as type, GL 1.1 table 2.7's conversion */
static void PutComp(UBYTE *p, ULONG v, ULONG type, ULONG swap)
{
    ULONG u;
    float f;
    UBYTE *fb;

    switch (type)
    {
        case GL_UNSIGNED_BYTE:  p[0] = (UBYTE) v; return;
        case GL_BYTE:           p[0] = (UBYTE) (v >> 1); return;
        case GL_UNSIGNED_SHORT: u = v * 257UL; break;
        case GL_SHORT:          u = (v * 257UL) >> 1; break;
        case GL_UNSIGNED_INT:   u = v * 0x01010101UL; break;
        case GL_INT:            u = (v * 0x01010101UL) >> 1; break;
        default:                /* GL_FLOAT: its bytes, as the 68k keeps them */
            f = (float) v / 255.0f;
            fb = (UBYTE *) &f;
            u = ((ULONG) fb[0] << 24) | ((ULONG) fb[1] << 16) | ((ULONG) fb[2] << 8) | fb[3];
            break;
    }
    if (type == GL_UNSIGNED_SHORT || type == GL_SHORT)
    {
        p[swap ? 1 : 0] = (UBYTE) (u >> 8);
        p[swap ? 0 : 1] = (UBYTE) u;
        return;
    }
    p[swap ? 3 : 0] = (UBYTE) (u >> 24);
    p[swap ? 2 : 1] = (UBYTE) (u >> 16);
    p[swap ? 1 : 2] = (UBYTE) (u >> 8);
    p[swap ? 0 : 3] = (UBYTE) u;
}

static void ToClient(APTR ud, LONG row, const ULONG *argb)
{
    struct ReadTo *t;
    UBYTE *p;
    ULONG i;
    ULONG v;
    ULONG c[4];
    ULONG k;
    ULONG n;
    ULONG s;

    t = (struct ReadTo *) ud;
    s = t->tsize;
    p = t->pixels + (ULONG) (row - t->y) * t->stride + (ULONG) (t->x0 - t->x) * t->cpp;
    for (i = 0; i < t->n; i++)
    {
        v = argb[i];
        n = 1;
        switch (t->format)
        {
            case GL_RGBA:
                c[0] = (v >> 16) & 0xff; c[1] = (v >> 8) & 0xff; c[2] = v & 0xff; c[3] = v >> 24;
                n = 4;
                break;
            case GL_RGB:
                c[0] = (v >> 16) & 0xff; c[1] = (v >> 8) & 0xff; c[2] = v & 0xff;
                n = 3;
                break;
            case GL_RED:    c[0] = (v >> 16) & 0xff; break;
            case GL_GREEN:  c[0] = (v >> 8) & 0xff; break;
            case GL_BLUE:   c[0] = v & 0xff; break;
            case GL_ALPHA:  c[0] = v >> 24; break;
            default:        /* GL_LUMINANCE(_ALPHA): GL's R + G + B, clamped */
                c[0] = ((v >> 16) & 0xff) + ((v >> 8) & 0xff) + (v & 0xff);
                if (c[0] > 255)
                    c[0] = 255;
                if (t->format == GL_LUMINANCE_ALPHA)
                {
                    c[1] = v >> 24;
                    n = 2;
                }
                break;
        }
        if (t->type == GL_UNSIGNED_BYTE)
            for (k = 0; k < n; k++)
                p[k] = (UBYTE) c[k];
        else
            for (k = 0; k < n; k++)
                PutComp(p + k * s, c[k], t->type, t->swap);
        p += t->cpp;
    }
}

static ULONG ReadComps(ULONG format)
{
    switch (format)
    {
        case GL_RGBA:               return 4;
        case GL_RGB:                return 3;
        case GL_LUMINANCE_ALPHA:    return 2;
        case GL_RED:
        case GL_GREEN:
        case GL_BLUE:
        case GL_ALPHA:
        case GL_LUMINANCE:          return 1;
    }
    return 0;
}

static ULONG ReadTypeSize(ULONG type)
{
    switch (type)
    {
        case GL_UNSIGNED_BYTE:
        case GL_BYTE:           return 1;
        case GL_UNSIGNED_SHORT:
        case GL_SHORT:          return 2;
        case GL_UNSIGNED_INT:
        case GL_INT:
        case GL_FLOAT:          return 4;
    }
    return 0;
}

/* glReadPixels: rglss.c's hook reads the doubled area under supersampling
 * and averages it (2026-11-30: the name alone, this object keeps its bytes) */
void RglHook_GLReadPixels(GLcontext context, GLint x, GLint y, GLsizei width, GLsizei height,
                       GLenum format, GLenum type, GLvoid *pixels)
{
    struct Rgl *r;
    struct Core *c;
    struct ReadTo t;
    LONG x0, x1, y0, y1;
    ULONG n, s, l, k, a;

    r = (struct Rgl *) context;
    if (r == NULL)
        return;
    c = &r->core;
    if (Held(r))
    {
        /* a game in front has the card: no read of the board meanwhile
         * (a bitmap context hears so; a window's, silently, as its frames) */
        r->prio_reads++;
        if (r->kind == CARD_KIND_BITMAP)
            Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (width < 0 || height < 0)
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    /* no depth buffer to read (it is tiled), no colour index */
    if (format == GL_DEPTH_COMPONENT || format == GL_COLOR_INDEX)
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    n = ReadComps(format);
    s = ReadTypeSize(type);
    if (n == 0 || s == 0)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if (pixels == NULL || width == 0 || height == 0)
        return;
    /* GL 1.1 4.3.2: rows of k elements of s bytes */
    l = c->pack_row ? c->pack_row : (ULONG) width;
    a = c->pack_align;
    if (s >= a)
        k = n * l;
    else
        k = (a / s) * ((s * n * l + a - 1) / a);
    t.stride = s * k;
    t.pixels = (UBYTE *) pixels + c->pack_skip_rows * t.stride + c->pack_skip_px * s * n;
    t.x = x;
    t.y = y;
    t.format = format;
    t.type = type;
    t.tsize = s;
    t.swap = c->pack_swap;
    t.cpp = n * s;
    /* the part inside the frame; GL leaves the rest undefined (untouched) */
    x0 = (x < 0) ? 0 : x;
    y0 = (y < 0) ? 0 : y;
    x1 = x + width;
    y1 = y + height;
    if (x1 > (LONG) c->target.width)
        x1 = (LONG) c->target.width;
    if (y1 > (LONG) c->target.height)
        y1 = (LONG) c->target.height;
    if (x1 <= x0 || y1 <= y0)
        return;
    t.x0 = x0;
    t.n = (ULONG) (x1 - x0);
    if (!ReadRows(r, x0, x1, y0, y1, ToClient, &t))
        Core_Error(c, GL_OUT_OF_MEMORY);
}

void Hook_GLPixelStorei(GLcontext context, GLenum pname, GLint param)
{
    if (context != NULL)
        Core_PixelStore((struct Core *) context, pname, param);   /* compat.c: all twelve */
}

/* --- glCopyTexImage2D, glCopyTexSubImage2D (29.1's, 2026-11-08) ---------------------------
 * A rectangle of the frame into a texture: read through ReadRows (which
 * first draws whatever is pending, Card_WaitIdle) as RGBA bytes, rows from
 * the bottom as a texture's go, then uploaded as glTexImage2D and
 * glTexSubImage2D upload them. Pixels outside the frame are black. */

struct CopyTo
{
    UBYTE *buf;                 /* w x h RGBA */
    LONG x, y, x0;              /* the rectangle's corner; the first column read */
    ULONG w;                    /* the rectangle's width */
    ULONG n;                    /* columns read */
};

static void ToCopy(APTR ud, LONG row, const ULONG *argb)
{
    struct CopyTo *t;
    UBYTE *p;
    ULONG i;
    ULONG v;

    t = (struct CopyTo *) ud;
    p = t->buf + ((ULONG) (row - t->y) * t->w + (ULONG) (t->x0 - t->x)) * 4;
    for (i = 0; i < t->n; i++)
    {
        v = argb[i];
        p[0] = (UBYTE) (v >> 16);
        p[1] = (UBYTE) (v >> 8);
        p[2] = (UBYTE) v;
        p[3] = (UBYTE) (v >> 24);
        p += 4;
    }
}

/* The w x h rectangle at (x, y) as RGBA bytes (AllocVec, w * h * 4); NULL
 * with a GL error raised */
static UBYTE *CopyRect(struct Rgl *r, LONG x, LONG y, LONG w, LONG h)
{
    struct CopyTo t;
    UBYTE *buf;
    LONG x0, x1, y0, y1;

    buf = (UBYTE *) AllocVec((ULONG) w * (ULONG) h * 4, MEMF_ANY | MEMF_CLEAR);
    if (buf == NULL)
    {
        Core_Error(&r->core, GL_OUT_OF_MEMORY);
        return NULL;
    }
    t.buf = buf;
    t.x = x;
    t.y = y;
    t.w = (ULONG) w;
    x0 = (x < 0) ? 0 : x;
    y0 = (y < 0) ? 0 : y;
    x1 = x + w;
    y1 = y + h;
    if (x1 > (LONG) r->core.target.width)
        x1 = (LONG) r->core.target.width;
    if (y1 > (LONG) r->core.target.height)
        y1 = (LONG) r->core.target.height;
    if (x1 > x0 && y1 > y0)
    {
        t.x0 = x0;
        t.n = (ULONG) (x1 - x0);
        if (!ReadRows(r, x0, x1, y0, y1, ToCopy, &t))
        {
            FreeVec(buf);
            Core_Error(&r->core, GL_OUT_OF_MEMORY);
            return NULL;
        }
    }
    return buf;
}

/* GL's checks before the read: GL_INVALID_OPERATION inside glBegin,
 * GL_INVALID_ENUM for another target, GL_INVALID_VALUE for a size the
 * texture code would refuse anyway. TRUE: go on. */
static BOOL CopyArgs(struct Rgl *r, ULONG target, LONG w, LONG h)
{
    if (IN_BEGIN(&r->core))
        Core_Error(&r->core, GL_INVALID_OPERATION);
    else if (target != GL_TEXTURE_2D)
        Core_Error(&r->core, GL_INVALID_ENUM);
    else if (w < 1 || h < 1 || w > CORE_MAX_TEXSIZE || h > CORE_MAX_TEXSIZE)
        Core_Error(&r->core, GL_INVALID_VALUE);
    else
        return TRUE;
    return FALSE;
}

void RglHook_GLCopyTexImage2D(GLcontext context, GLenum target, GLint level, GLenum internalformat,
                              GLint x, GLint y, GLsizei width, GLsizei height, GLint border)
{
    struct Rgl *r;
    UBYTE *buf;

    r = (struct Rgl *) context;
    if (r == NULL || !CopyArgs(r, target, width, height))
        return;
    if (border != 0)
    {
        Core_Error(&r->core, GL_INVALID_VALUE);
        return;
    }
    if ((buf = CopyRect(r, x, y, width, height)) == NULL)
        return;
    Core_TexImage2D(&r->core, target, level, (LONG) internalformat, width, height, 0, GL_RGBA,
                    GL_UNSIGNED_BYTE, buf);
    FreeVec(buf);
}

void RglHook_GLCopyTexSubImage2D(GLcontext context, GLenum target, GLint level, GLint xoffset,
                                 GLint yoffset, GLint x, GLint y, GLsizei width, GLsizei height)
{
    struct Rgl *r;
    UBYTE *buf;

    r = (struct Rgl *) context;
    if (r == NULL || !CopyArgs(r, target, width, height))
        return;
    if ((buf = CopyRect(r, x, y, width, height)) == NULL)
        return;
    Core_TexSubImage2D(&r->core, target, level, xoffset, yoffset, width, height, GL_RGBA,
                       GL_UNSIGNED_BYTE, buf);
    FreeVec(buf);
}

/* --- mglWriteShotPPM: the frame as a binary PPM --------------------------------------- */

struct Shot
{
    UBYTE *rgb;
    LONG w, h;
};

static void ToShot(APTR ud, LONG row, const ULONG *argb)
{
    struct Shot *s;
    UBYTE *p;
    LONG i;

    s = (struct Shot *) ud;
    p = s->rgb + (ULONG) (s->h - 1 - row) * (ULONG) s->w * 3;   /* PPM: top row first */
    for (i = 0; i < s->w; i++)
    {
        p[0] = (UBYTE) (argb[i] >> 16);
        p[1] = (UBYTE) (argb[i] >> 8);
        p[2] = (UBYTE) argb[i];
        p += 3;
    }
}

static ULONG Digits(char *d, ULONG v)
{
    char t[12];
    ULONG n;
    ULONG i;

    n = 0;
    do
    {
        t[n++] = (char) ('0' + v % 10);
        v /= 10;
    }
    while (v != 0);
    for (i = 0; i < n; i++)
        d[i] = t[n - 1 - i];
    return n;
}

/* (the hook is rglss.c's: a supersampled picture is averaged first) */
void RglHook_MGLWriteShotPPM(GLcontext context, char *filename)
{
    struct Rgl *r;
    struct Shot s;
    char head[40];
    ULONG n;
    BPTR f;

    r = (struct Rgl *) context;
    if (r == NULL || filename == NULL)
        return;
    s.w = (LONG) r->core.target.width;
    s.h = (LONG) r->core.target.height;
    s.rgb = (UBYTE *) AllocVec((ULONG) s.w * (ULONG) s.h * 3, MEMF_ANY | MEMF_CLEAR);
    if (s.rgb == NULL)
        return;
    read_shot = 1;
    n = ReadRows(r, 0, s.w, 0, s.h, ToShot, &s) ? 1UL : 0UL;
    read_shot = 0;
    if (n != 0)
    {
        /* the file after the unlock */
        n = 0;
        head[n++] = 'P';
        head[n++] = '6';
        head[n++] = '\n';
        n += Digits(head + n, (ULONG) s.w);
        head[n++] = ' ';
        n += Digits(head + n, (ULONG) s.h);
        head[n++] = '\n';
        head[n++] = '2';
        head[n++] = '5';
        head[n++] = '5';
        head[n++] = '\n';
        f = Open((STRPTR) filename, MODE_NEWFILE);
        if (f != 0)
        {
            Write(f, head, (LONG) n);
            Write(f, s.rgb, (LONG) ((ULONG) s.w * (ULONG) s.h * 3));
            Close(f);
        }
    }
    FreeVec(s.rgb);
}

/* --- mglLockBack (2026-11-25, scheduled item 4) ------------------------------------------- */

/* The back buffer to the program, as V30 does (PiStorm3D gl/src/context.c
 * MGLLockBack, MGLUnlockDisplay): everything drawn so far finished
 * (Card_WaitIdle, whose fence wait outside the lock also guards against a
 * hung engine), then a P96 lock of the frame's bitmap, its address and
 * pitch handed out until MGLUnlockDisplay -- or MGLSwitchDisplay,
 * mglResizeContext or MGLDeleteContext, which give it back first (the
 * Hook_ entries below; their bodies stay in rgl.c, whose size the 060's
 * layout keeps). The lock sits in the card's own slot for that bitmap
 * (b->lock): while the program holds it the card's flushes and reads leave
 * the bitmap alone, and Card_Close's UnlockAll gives it back in any case.
 *
 * The frame is the one being drawn: the target, a bitmap context's bitmap,
 * or triple buffering's third. pixel_format is Warp3D's W3D_FMT_ flag for
 * the bytes as they lie (the R200's little-endian formats; the aperture
 * does not swap), as MiniGL 1.x filled it in (mglQ3 context.c:1315); V30
 * gives 0. Reads cross the bus slowly behind the Mediator (~4.4 MB/s,
 * BusBench). Refused, with the size filled in, as 29.1 refuses: the null
 * card, a lost context, inside glBegin, a second lock, a bitmap not on the
 * board. */
#define LB_W3D_FMT_R5G5B5PC     (1UL << 3)      /* ggg bbbbb a rrrrr gg */
#define LB_W3D_FMT_R5G6B5PC     (1UL << 7)      /* ggg bbbbb rrrrr ggg */
#define LB_W3D_FMT_B8G8R8A8     (1UL << 14)     /* bbbbbbbb gggggggg rrrrrrrr aaaaaaaa */

static void LockInfo(struct Rgl *r, MGLLockInfo *info, UBYTE *base, ULONG bpr, ULONG fmt)
{
    if (info == NULL)
        return;
    info->width = (r == NULL) ? 0 : r->real ? r->rad.width : r->core.target.width;
    info->height = (r == NULL) ? 0 : r->real ? r->rad.height : r->core.target.height;
    info->depth = (fmt == R_COLOR_FORMAT_ARGB8888) ? 32 : 16;
    info->pixel_format = (base == NULL) ? 0
                       : (fmt == R_COLOR_FORMAT_ARGB8888) ? LB_W3D_FMT_B8G8R8A8
                       : (fmt == R_COLOR_FORMAT_ARGB1555) ? LB_W3D_FMT_R5G5B5PC : LB_W3D_FMT_R5G6B5PC;
    info->base_address = (void *) base;
    info->pitch = bpr;
}

GLboolean Hook_MGLLockBack(GLcontext context, MGLLockInfo *info)
{
    struct Rgl *r;
    struct Card *k;
    struct CardBm *b;
    struct RenderInfo ri;
    UBYTE *base;
    ULONG idx, third, bpr, fmt;
    LONG lock;

    r = (struct Rgl *) context;
    LockInfo(r, info, NULL, 0, (r != NULL) ? r->core.target.color_format : R_COLOR_FORMAT_RGB565);
    if (r == NULL || !r->real || r->lb_lock != 0 || IN_BEGIN(&r->core) || P96Base == NULL)
        return GL_FALSE;
    k = &r->rad;
    if (k->lost != 0)
        return GL_FALSE;
    Card_Obtain();
    (void) Card_WaitIdle(k);
    idx = FrameIndex(k);
    b = &k->b[idx];
    third = FrameThird(k, idx, 0);
    if (k->lost != 0 || b->bm == NULL || b->lock != 0)
    {
        Card_Release();
        return GL_FALSE;
    }
    lock = p96LockBitMap(b->bm, (UBYTE *) &ri, sizeof(ri));
    if (lock == 0 || ri.Memory == NULL || !p96GetBitMapAttr(b->bm, P96BMA_ISONBOARD))
    {
        p96UnlockBitMap(b->bm, lock);       /* a lock of 0 too (card.c LockBm) */
        Card_Release();
        return GL_FALSE;
    }
    b->lock = lock;                 /* the card's slot: its flushes leave the bitmap alone */
    r->lb_lock = lock;
    r->lb_index = idx;
    base = FrameBase(k, idx, &ri, third, &bpr, &fmt);
    Card_Release();
    LockInfo(r, info, base, bpr, fmt);
    return GL_TRUE;
}

/* mglLockBack's lock back to P96, unless the card already gave it back
 * (UnlockAll: a flush the program drew into the lock, which failed) */
static void UnlockBack(struct Rgl *r)
{
    struct CardBm *b;

    if (r == NULL || r->lb_lock == 0)
        return;
    Card_Obtain();
    b = &r->rad.b[r->lb_index];
    if (b->lock == r->lb_lock && b->bm != NULL)
    {
        p96UnlockBitMap(b->bm, b->lock);
        b->lock = 0;
    }
    r->lb_lock = 0;
    Card_Release();
}

void Hook_MGLUnlockDisplay(GLcontext context)
{
    UnlockBack((struct Rgl *) context);
    Rgl_UnlockDisplay(context);
}

void Hook_MGLSwitchDisplay(GLcontext context)
{
    struct Rgl *r;

    r = (struct Rgl *) context;
    UnlockBack(r);                          /* a lock the program forgot ends here */
    if (r != NULL && Held(r))
    {
        /* a game in front has the card: nothing reaches it. A bitmap
         * context's program shows the bitmap itself, so it hears so; a
         * window keeps its last picture (as a hidden game), silently */
        HeldDrop(r);
        if (r->kind == CARD_KIND_BITMAP)
            Core_Error(&r->core, GL_INVALID_OPERATION);
        return;
    }
    if (r != NULL)
    {
        /* 2026-12-02 (docs/concept-vram-2026-12.md): a texture that did not
         * fit shows at the frame's end; the port's list every 64th frame */
        if (r->core.heap.fails != r->vram_seen)
            VramRefused(r);
        else if ((r->frame & 63) == 0)
            Port_Live(r);
    }
    Rgl_SwitchDisplay(context);
}

GLboolean Hook_MGLResizeContext(GLcontext context, GLsizei width, GLsizei height)
{
    UnlockBack((struct Rgl *) context);
    return Rgl_ResizeContext(context, width, height);
}

void RglHook_MGLDeleteContext(GLcontext context)
{
    struct Rgl *p;
    BOOL tell;
    char msg[480];

    /* only a context of the list: the body checks the rest */
    Forbid();
    for (p = rgl_list; p != NULL && p != (struct Rgl *) context; p = p->next)
        ;
    Permit();
    tell = FALSE;
    if (p != NULL)
    {
        UnlockBack(p);
        if (Held(p))
            HeldDrop(p);    /* what it built never goes to the card on the way out */
        /* a game whose textures did not fit: the requester after its screen
         * has gone (2026-12-02, docs/concept-vram-2026-12.md) */
        if (p->core.heap.fails != p->vram_seen)
            VramRefused(p);     /* the last frame's, before it goes */
        if (p->kind == CARD_KIND_SCREEN && p->real && p->vram_tex != 0
            && p->tex_lost == p->tex_back      /* else rgl31.c says what went wrong */ && VramAsk())
            tell = VramText(p, msg, sizeof(msg));
    }
    Rgl_DeleteContext(context);
    Prio_Reset();           /* as rgl.c's window wish: what one program chose is not the next one's */
    if (tell)
        VramRequester(msg);
}

/* --- A game on a screen of its own has the Radeon to itself (2026-12-02) ---------------
 * docs/concept-own-screen-priority-2026-12.md; the user: "a game running on
 * its own screen must have priority always". While ANOTHER task holds a
 * context on a screen of its own (CARD_KIND_SCREEN), a window or bitmap
 * context is refused at its creation (NULL; the asker's log says busy, the
 * game's log counts it), and one that exists already is HELD: its frames
 * are dropped before anything reaches the card and its reads refused. Only
 * while the game's screen is IN FRONT (the user's refinement): flip to the
 * Workbench and its GL draws again, the hidden game draws nothing (card.c
 * 1c). A held BITMAP context hears GL_INVALID_OPERATION (its program shows
 * the bitmap itself: Herald falls back to software); a held window keeps
 * its last picture silently, as a hidden game does. The public port's rp_ScreenContexts tells a client
 * beforehand. Here, behind the hot code: rgl.c's creators keep their bytes
 * under new names (RglMake_*). */

static ULONG prio_window;   /* mglChooseWindowMode, as rgl.c's own (static) copy */

/* 2026-12-02, the user's refinement: the card follows the FRONT screen.
 * Another task's game whose screen is in front now (under Forbid), or NULL.
 * A null card's game (RadeonGLPrioNull=1, tests) has no screen of its own
 * to compare: it counts as in front. */
static struct Rgl *GameElsewhere(struct Task *me)
{
    struct Rgl *p;

    for (p = rgl_list; p != NULL; p = p->next)
        if (p->prio_game && p->owner != me
            && (!p->real || (p->rad.scr != NULL && IntuitionBase->FirstScreen == p->rad.scr)))
            return p;
    return NULL;
}

/* A new context on a screen of its own is a game when it is on the Radeon
 * (RadeonGLPrioNull=1: the null card's too, so the rule and the port can be
 * tested in FS-UAE); the port counts it from here */
static void *Born(void *ctx)
{
    struct Rgl *r;
    char flag[4];

    r = (struct Rgl *) ctx;
    if (r == NULL)
        return ctx;
    Core_UCacheTop(&r->core);       /* the upload cache where it can grow (ucgrow.c, 2026-12-29) */
    TaskName(r->owner, r->prio_name, sizeof(r->prio_name));    /* the port's list (2026-12-02) */
    r->vram_seen = r->core.heap.fails;      /* what its creation took is not a texture */
    r->vram_shr = r->core.stat_uc_shrinks;
    r->vram_ucr = r->core.stat_uc_refused;
    if (r->kind == CARD_KIND_SCREEN)
        r->prio_game = r->real ? 1UL
            : ((GetVar((STRPTR) "RadeonGLPrioNull", (STRPTR) flag, sizeof(flag), 0) > 0 && flag[0] == '1') ? 1UL : 0UL);
    Port_Count();
    return ctx;
}

/* the task's name as a Shell shows it: the command for a CLI process */
static void TaskName(struct Task *t, char *out, ULONG size)
{
    struct Process *pr;
    struct CommandLineInterface *cli;
    const UBYTE *b;
    ULONG i, n;

    out[0] = 0;
    if (t->tc_Node.ln_Type == NT_PROCESS)
    {
        pr = (struct Process *) t;
        cli = (struct CommandLineInterface *) BADDR(pr->pr_CLI);
        if (cli != NULL && cli->cli_CommandName != 0)
        {
            ULONG from;

            /* the file part only: "DEV:GLSmoke/GLVram" is GLVram (2026-12-02,
             * RadeonStat's column) */
            b = (const UBYTE *) BADDR(cli->cli_CommandName);
            n = b[0];
            for (from = 0, i = 0; i < n; i++)
                if (b[i + 1] == ':' || b[i + 1] == '/')
                    from = i + 1;
            for (i = 0; from + i < n && i < size - 1; i++)
                out[i] = (char) b[from + i + 1];
            out[i] = 0;
            if (i != 0)
                return;
        }
    }
    b = (const UBYTE *) t->tc_Node.ln_Name;
    for (i = 0; b != NULL && b[i] != 0 && i < size - 1; i++)
        out[i] = (char) b[i];
    out[i] = 0;
}

/* TRUE: a context of this kind is refused now */
static BOOL Refuse(ULONG kind)
{
    struct Task *me;
    struct Rgl *g;
    char name[32];
    char path[160];
    ULONG i;
    LONG n;

    if (kind == CARD_KIND_SCREEN)
        return FALSE;
    me = FindTask(NULL);
    TaskName(me, name, sizeof(name));
    Forbid();
    g = GameElsewhere(me);
    if (g != NULL)
    {
        g->prio_refused++;
        for (i = 0; i < sizeof(g->prio_last); i++)
            g->prio_last[i] = name[i];
    }
    Permit();
    if (g == NULL)
        return FALSE;
    n = GetVar((STRPTR) "RadeonGLLog", (STRPTR) path, sizeof(path), 0);
    if (n <= 0)
        for (i = 0; i < sizeof("PROGDIR:radeongl.log"); i++)
            path[i] = "PROGDIR:radeongl.log"[i];
    Rgl_RefusedBusy(path, name);
    return TRUE;
}

/* TRUE: this context is held now (a game of another task has the card) */
static BOOL Held(struct Rgl *r)
{
    BOOL held;

    if (r->kind == CARD_KIND_SCREEN)
        return FALSE;
    Forbid();
    held = (BOOL) (GameElsewhere(r->owner) != NULL);
    Permit();
    return held;
}

/* What the held frame built is dropped, as card.c's Drop for a hidden
 * screen: the GPU never saw it, so the core sends its whole state again
 * and forgets the uploads it carried. The command buffer is the card's
 * own memory (fast RAM): nothing here touches the board. */
static void HeldDrop(struct Rgl *r)
{
    struct Card *k;

    r->prio_held++;
    if (!r->real)
        return;
    k = &r->rad;
    if (k->core == NULL)
        return;
    k->cs.ptr = k->cmd;
    k->cs.end = k->cmd + CARD_CMD_DW - CARD_RESERVE;
    k->cs.error = R2_OK;
    k->cs.immd = NULL;
    Core_Rebase(k->core, k->heap_gpu, k->color_gpu, k->depth_gpu);
    R2Chk_Reset(&k->chk);
    k->copied = 0;
    k->gen = k->core->stream_gen;
}

void Prio_Reset(void)
{
    prio_window = 0;
}

void Hook_mglChooseWindowMode(GLboolean flag)
{
    prio_window = (flag != GL_FALSE) ? 1UL : 0UL;
    RglMake_ChooseWindowMode(flag);
}

void *Hook_MGLCreateContext(int offx, int offy, int w, int h)
{
    if (Refuse(prio_window ? CARD_KIND_WINDOW : CARD_KIND_SCREEN))
        return NULL;
    return Born(RglMake_Context(offx, offy, w, h));
}

void *Hook_MGLCreateContextFromWindow(struct Window *window)
{
    if (window != NULL && Refuse(CARD_KIND_WINDOW))
        return NULL;
    return Born(RglMake_FromWindow(window));
}

void *Hook_MGLCreateContextFromBitMap(struct BitMap *bitmap)
{
    if (bitmap != NULL && Refuse(CARD_KIND_BITMAP))
        return NULL;
    return Born(RglMake_FromBitMap(bitmap));
}

void *Hook_MGLCreateContextFromID(GLint ID, GLint *w, GLint *h)
{
    if ((ULONG) ID == MGL_SM_WINDOWMODE && w != NULL && h != NULL && Refuse(CARD_KIND_WINDOW))
        return NULL;
    return Born(RglMake_FromID(ID, w, h));
}

/* --- Video memory: tell the user (2026-12-02, docs/concept-vram-2026-12.md) -------------
 * The user: "we don't have a mechanism to signal to the user if the card is
 * running out of vram". A texture that does not fit (core.heap.fails) is seen
 * at the frame's end: the first one writes a line into the program's log at
 * once, every one counts in the port (RadeonStat's warning). A game (a
 * screen of its own) whose textures did not fit gets a requester when it
 * deletes its context, after its screen has gone. RadeonGLVramRequester=0:
 * no requester (tests). Nothing here runs in a frame that fits. */

/* heap.fails counts every failed heap allocation: a texture that is retried
 * after the upload cache gave memory back (texture.c: one more try per
 * shrink) and the cache's own refused grows count too. Textures that did
 * not fit = new fails - shrinks - grows the heap refused (GLVramNull,
 * 2026-12-02: 23 fails for 20 GL_OUT_OF_MEMORY). */
static void VramRefused(struct Rgl *r)
{
    struct Core *c;
    ULONG n, ds, du;

    c = &r->core;
    n = c->heap.fails - r->vram_seen;
    ds = c->stat_uc_shrinks - r->vram_shr;
    du = c->stat_uc_refused - r->vram_ucr;
    r->vram_seen = c->heap.fails;
    r->vram_shr = c->stat_uc_shrinks;
    r->vram_ucr = c->stat_uc_refused;
    n -= (ds < n) ? ds : n;
    if (c->ug_why == UG_HEAP)
        n -= (du < n) ? du : n;
    if (n == 0)
        return;
    r->vram_tex += n;
    if (r->vram_first == 0)
    {
        r->vram_first = r->frame + 1;
        Rgl_VramLine(r);
    }
    Port_Refused(r, n);
}

static BOOL VramAsk(void)
{
    char flag[4];

    return (BOOL) !(GetVar((STRPTR) "RadeonGLVramRequester", (STRPTR) flag, sizeof(flag), 0) > 0
                    && flag[0] == '0');
}

static void Cat(char *s, ULONG len, ULONG *pos, const char *t)
{
    while (*t != 0 && *pos + 1 < len)
        s[(*pos)++] = *t++;
    s[*pos] = 0;
}

static void CatU(char *s, ULONG len, ULONG *pos, ULONG v)
{
    char d[12];
    int k;

    k = 11;
    d[k] = 0;
    do
    {
        d[--k] = (char) ('0' + v % 10);
        v /= 10;
    } while (v != 0 && k > 0);
    Cat(s, len, pos, &d[k]);
}

static void CatMB(char *s, ULONG len, ULONG *pos, ULONG bytes)
{
    ULONG t;

    t = (bytes / 1024UL * 10UL + 512UL) / 1024UL;   /* tenths of a MB */
    CatU(s, len, pos, t / 10);
    Cat(s, len, pos, ".");
    CatU(s, len, pos, t % 10);
    Cat(s, len, pos, " MB");
}

static BOOL VramText(struct Rgl *r, char *msg, ULONG len)
{
    char list[200];
    ULONG pos, ours, total, freemem, largest, other;

    Card_BoardMem(&r->rad, &total, &freemem, &largest);
    (void) Port_List(list, sizeof(list), &ours);
    other = (total > freemem + ours) ? total - freemem - ours : 0;
    pos = 0;
    msg[0] = 0;
    Cat(msg, len, &pos, r->prio_name[0] != 0 ? r->prio_name : "A program");
    Cat(msg, len, &pos, " ran out of video memory:\n");
    CatU(msg, len, &pos, r->vram_tex);
    Cat(msg, len, &pos, r->vram_tex == 1 ? " texture did not fit on the card.\n\n"
                                              : " textures did not fit on the card.\n\n");
    Cat(msg, len, &pos, "On the card: ");
    Cat(msg, len, &pos, list);
    Cat(msg, len, &pos, ",\nother programs ");
    CatMB(msg, len, &pos, other);
    Cat(msg, len, &pos, ". Free ");
    CatMB(msg, len, &pos, freemem);
    Cat(msg, len, &pos, ", the largest block ");
    CatMB(msg, len, &pos, largest);
    /* the board has room (Hamiller, 2026-12-02: a 4 MB heap, 98 MB free):
     * the heap was too small, not the card full */
    if (largest >= 2 * r->core.heap.size)
    {
        Cat(msg, len, &pos, ".\n\nThe card has room: the texture heap (");
        CatMB(msg, len, &pos, r->core.heap.size);
        Cat(msg, len, &pos, ") is too small for this game.\nRemove RadeonGLHeapMax, or set it higher (up to 32).");
    }
    else
        Cat(msg, len, &pos, ".\n\nClose other programs that use the card,\nor start the game in a smaller mode.");
    return TRUE;
}

static void VramRequester(const char *msg)
{
    struct EasyStruct es;

    es.es_StructSize = sizeof(es);
    es.es_Flags = 0;
    es.es_Title = (UBYTE *) "RadeonGL";
    es.es_TextFormat = (UBYTE *) "%s";
    es.es_GadgetFormat = (UBYTE *) "OK";
    EasyRequest(NULL, &es, NULL, (ULONG) msg);
}

/* rglread.o at 8664 bytes, 0.75's size (as vprog.c's pad, 2026-12-24; 8
 * until 2026-12-28, FrameIndex's result handed on instead of three tests):
 * nothing reads it */
const char RglRead_LayoutPad[32] = "layout pad (rglread.c)";
