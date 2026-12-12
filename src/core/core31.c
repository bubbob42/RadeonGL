/*
 * core31.c -- the core's part of minigl.library 31.0's slots 206-275
 * (docs/plan-v31-2026-12.md, 2026-12-12). Linked behind everything in the
 * library (Makefile RGL31_LAST), so none of it moves GLQuake's code.
 *
 * M1: glTexParameterf/fv/iv, glGetTexParameterfv/iv (the border colour
 * included: struct CoreTex had its field and tex13.c its register since
 * GL 1.3 phase 1, 2026-11-14, but no 29.1 slot could set it), and
 * glColorSubTable with the colour-table queries.
 */
#include <stddef.h>
#include "core.h"
#include "coreint.h"
#include "gl31.h"
#include "r200reg.h"
#include "r2emit.h"
#include "core31.h"

/* --- The texture a texture call names ---------------------------------------- */

/* NULL with the error said when the target is wrong; NULL quietly when no
 * object is bound (texture name 0 has none: as Core_TexParameteri) */
static struct CoreTex *BoundTex(struct Core *c, ULONG target)
{
    ULONG name;

    if (target == GL_TEXTURE_2D)
        name = c->x_route ? c->bound_2d[c->active_unit] : c->bound[c->active_unit];
    else if (target == GL_TEXTURE_CUBE_MAP)
        name = c->bound_cube[c->active_unit];
    else
    {
        Core_Error(c, GL_INVALID_ENUM);
        return NULL;
    }
    return c->tex[name];
}

/* Every unit that draws t takes its registers again at the next draw
 * (tex13.c's Touched: the border colour register goes out with them) */
static void Retake(struct Core *c, const struct CoreTex *t)
{
    ULONG u;

    for (u = 0; u < CORE_UNITS; u++)
        if (c->bound[u] == t->name || c->bound_2d[u] == t->name || c->bound_cube[u] == t->name
            || c->bound_3d[u] == t->name)
        {
            DIRTY_UNIT(c, u);
            c->hw_tex[u][6] = 0xffffffffUL;
        }
}

/* The R200 keeps a bound texture's old texels in its texel cache until
 * TXOFFSET is written, and the register's shadow keeps an unchanged
 * address from going out (found 2026-12-12 with GLV31). texture.c's own
 * glTexSubImage2D -- GLQuake's lightmaps -- never touched its units: a
 * lightmap kept bound, drawn, changed and drawn again could show its
 * old texels. Only the unit's own registers are marked (not DIRTY_UNIT's
 * combiner and PP_CNTL), so the next draw sends TXOFFSET and nothing
 * else changes. Cube maps, tex13.c's formats and 3D textures do this in
 * tex13.c and Retake already. */
void Core31_SubImaged(struct Core *c)
{
    ULONG u;
    ULONG name;

    name = c->bound[c->active_unit];
    for (u = 0; u < CORE_UNITS; u++)
        if (c->bound[u] == name)
        {
            c->dirty |= D_TEX0 << u;
            c->hw_tex[u][6] = 0xffffffffUL;
        }
}

static ULONG ByteOf(float f)
{
    if (!(f > 0.0f))
        return 0;
    if (f >= 1.0f)
        return 255;
    return (ULONG) Core_Floor(f * 255.0f + 0.5f);
}

/* GL_TEXTURE_BORDER_COLOR as PP_BORDER_COLOR takes it: A R G B bytes */
static void SetBorder(struct Core *c, ULONG target, const float *v)
{
    struct CoreTex *t;

    t = BoundTex(c, target);
    if (t == NULL)
        return;
    t->border = (ByteOf(v[3]) << 24) | (ByteOf(v[0]) << 16) | (ByteOf(v[1]) << 8) | ByteOf(v[2]);
    Retake(c, t);
}

/* The parameters whose value is a name or a whole number take it exactly;
 * the others round to the whole number the core keeps (LODs in whole
 * levels, the anisotropy as a ratio) */
static ULONG IsEnumParam(ULONG pname)
{
    return (pname == GL_TEXTURE_MIN_FILTER || pname == GL_TEXTURE_MAG_FILTER
            || pname == GL_TEXTURE_WRAP_S || pname == GL_TEXTURE_WRAP_T
            || pname == GL_TEXTURE_WRAP_R) ? 1UL : 0UL;
}

void Core31_TexParameterf(struct Core *c, ULONG target, ULONG pname, float param)
{
    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (pname == GL_TEXTURE_BORDER_COLOR)
    {
        Core_Error(c, GL_INVALID_ENUM);         /* a vector: glTexParameterfv only */
        return;
    }
    if (IsEnumParam(pname))
        Core_TexParameteri(c, target, pname, (LONG) param);
    else
        Core_TexParameteri(c, target, pname, Core_Floor((double) param + 0.5));
}

void Core31_TexParameterfv(struct Core *c, ULONG target, ULONG pname, const float *params)
{
    if (params == NULL)
        return;
    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (pname == GL_TEXTURE_BORDER_COLOR)
        SetBorder(c, target, params);
    else
        Core31_TexParameterf(c, target, pname, params[0]);
}

void Core31_TexParameteriv(struct Core *c, ULONG target, ULONG pname, const LONG *params)
{
    float v[4];
    ULONG i;

    if (params == NULL)
        return;
    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (pname == GL_TEXTURE_BORDER_COLOR)
    {
        /* an integer colour: the whole positive range is [0, 1] (GL 1.1 2.13) */
        for (i = 0; i < 4; i++)
            v[i] = (float) params[i] / 2147483647.0f;
        SetBorder(c, target, v);
    }
    else
        Core_TexParameteri(c, target, pname, params[0]);
}

/* glGetTexParameterfv/iv: how many values went into v (0: the error said) */
ULONG Core31_GetTexParameter(struct Core *c, ULONG target, ULONG pname, float *v)
{
    struct CoreTex *t;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return 0;
    }
    t = BoundTex(c, target);
    if (t == NULL)
    {
        if (target == GL_TEXTURE_2D || target == GL_TEXTURE_CUBE_MAP)
            Core_Error(c, GL_INVALID_OPERATION);    /* no object: nothing to tell */
        return 0;
    }
    switch (pname)
    {
        case GL_TEXTURE_MIN_FILTER: v[0] = (float) t->min_filter; return 1;
        case GL_TEXTURE_MAG_FILTER: v[0] = (float) t->mag_filter; return 1;
        /* GL_CLAMP_TO_EDGE is kept as GL_CLAMP (the R200 clamps to the
         * last texel for both: texture.c), so it reads back as GL_CLAMP */
        case GL_TEXTURE_WRAP_S:     v[0] = (float) t->wrap_s; return 1;
        case GL_TEXTURE_WRAP_T:     v[0] = (float) t->wrap_t; return 1;
        case GL_TEXTURE_BORDER_COLOR:
            v[0] = (float) ((t->border >> 16) & 0xffUL) / 255.0f;
            v[1] = (float) ((t->border >> 8) & 0xffUL) / 255.0f;
            v[2] = (float) (t->border & 0xffUL) / 255.0f;
            v[3] = (float) ((t->border >> 24) & 0xffUL) / 255.0f;
            return 4;
        case GL_TEXTURE_PRIORITY:   v[0] = 1.0f; return 1;
        case GL_TEXTURE_RESIDENT:   v[0] = 1.0f; return 1;     /* one heap, every texture in it */
        case GL_TEXTURE_MAX_ANISOTROPY_EXT:
            v[0] = (t->aniso > 1) ? (float) t->aniso : 1.0f;
            return 1;
        case GL_TEXTURE_MIN_LOD:    v[0] = t->lod_set ? (float) t->min_lod : -1000.0f; return 1;
        case GL_TEXTURE_MAX_LOD:    v[0] = t->lod_set ? (float) t->max_lod : 1000.0f; return 1;
        case GL_TEXTURE_BASE_LEVEL: v[0] = (float) t->base_level; return 1;
        case GL_TEXTURE_MAX_LEVEL:  v[0] = t->max_level_set ? (float) t->max_level : 1000.0f; return 1;
    }
    Core_Error(c, GL_INVALID_ENUM);
    return 0;
}

/* --- glColorSubTable and the colour-table queries --------------------------------
 * compat.c's palette: 256 x R, G, B, A bytes, pal_size entries, pal_base the
 * internal format's base. The same rules as Core_ColorTable: the source's
 * missing components take GL's defaults, then the base's; a GL_RGBA source
 * is read A, R, G, B (MiniGL's order, which 29.1 keeps for its callers, and
 * so does glColorTable here). */

static ULONG IsPalTarget(ULONG target)
{
    return (target == GL_COLOR_TABLE || target == GL_SHARED_TEXTURE_PALETTE_EXT
            || target == GL_TEXTURE_2D) ? 1UL : 0UL;
}

static ULONG Comps(ULONG format)
{
    switch (format)
    {
        case GL_RED: case GL_GREEN: case GL_BLUE: case GL_ALPHA: case GL_LUMINANCE: return 1;
        case GL_LUMINANCE_ALPHA:                                                     return 2;
        case GL_RGB:                                                                 return 3;
        case GL_RGBA:                                                                return 4;
    }
    return 0;
}

static ULONG TypeSize(ULONG type)
{
    switch (type)
    {
        case GL_UNSIGNED_BYTE: case GL_BYTE:    return 1;
        case GL_UNSIGNED_SHORT: case GL_SHORT:  return 2;
        case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT: return 4;
    }
    return 0;
}

/* One source component as a byte (big-endian memory: the 68k's order) */
static ULONG InByte(const UBYTE *p, ULONG type)
{
    ULONG u;
    LONG s;

    switch (type)
    {
        case GL_UNSIGNED_BYTE:  return p[0];
        case GL_BYTE:           s = (LONG) (signed char) p[0]; return (s <= 0) ? 0 : (ULONG) (s * 255 / 127);
        case GL_UNSIGNED_SHORT: return p[0];                    /* the high byte */
        case GL_SHORT:
            s = (LONG) (short) (((ULONG) p[0] << 8) | p[1]);
            return (s <= 0) ? 0 : (ULONG) (s >> 7);
        case GL_UNSIGNED_INT:   return p[0];
        case GL_INT:
            u = ((ULONG) p[0] << 24) | ((ULONG) p[1] << 16) | ((ULONG) p[2] << 8) | p[3];
            return ((LONG) u <= 0) ? 0 : (u >> 23);
        case GL_FLOAT:
            /* the caller's data IS floats: read as one, never through a
             * union (SAS/C 6.58 reads a union's other half from a slot it
             * never wrote: memory sasc-union-punning) */
            return ByteOf(*(const float *) (const void *) p);
    }
    return 0;
}

void Core31_ColorSubTable(struct Core *c, ULONG target, LONG start, LONG count, ULONG format,
                          ULONG type, const void *data)
{
    ULONG n, s, i, r, g, b, a;
    const UBYTE *p;
    UBYTE *o;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (!IsPalTarget(target))
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    n = Comps(format);
    s = TypeSize(type);
    if (n == 0 || s == 0)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if (c->pal == NULL || c->pal_size == 0)
    {
        Core_Error(c, GL_INVALID_OPERATION);    /* no table to change */
        return;
    }
    if (start < 0 || count < 0 || (ULONG) (start + count) > c->pal_size)
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    if (count == 0 || data == NULL)
        return;
    p = (const UBYTE *) data;
    o = c->pal + 4 * (ULONG) start;
    for (i = 0; i < (ULONG) count; i++)
    {
        r = g = b = 0;
        a = 255;
        switch (format)
        {
            case GL_RED:    r = InByte(p, type); break;
            case GL_GREEN:  g = InByte(p, type); break;
            case GL_BLUE:   b = InByte(p, type); break;
            case GL_ALPHA:  a = InByte(p, type); break;
            case GL_LUMINANCE: r = g = b = InByte(p, type); break;
            case GL_LUMINANCE_ALPHA:
                r = g = b = InByte(p, type);
                a = InByte(p + s, type);
                break;
            case GL_RGB:
                r = InByte(p, type);
                g = InByte(p + s, type);
                b = InByte(p + 2 * s, type);
                break;
            default:        /* GL_RGBA: A, R, G, B (MiniGL's order, as glColorTable) */
                a = InByte(p, type);
                r = InByte(p + s, type);
                g = InByte(p + 2 * s, type);
                b = InByte(p + 3 * s, type);
                break;
        }
        switch (c->pal_base)
        {
            case GL_ALPHA:              r = g = b = 255; break;
            case GL_LUMINANCE:          g = b = r; a = 255; break;
            case GL_LUMINANCE_ALPHA:    g = b = r; break;
            case GL_INTENSITY:          g = b = a = r; break;
            case GL_RGB:                a = 255; break;
        }
        o[0] = (UBYTE) r;
        o[1] = (UBYTE) g;
        o[2] = (UBYTE) b;
        o[3] = (UBYTE) a;
        o += 4;
        p += n * s;
    }
}

/* glGetColorTable: GL_UNSIGNED_BYTE or GL_FLOAT, in the order glColorTable
 * reads (GL_RGBA as A, R, G, B) so that what goes in comes back out */
void Core31_GetColorTable(struct Core *c, ULONG target, ULONG format, ULONG type, void *table)
{
    ULONG n, i, k;
    ULONG comp[4];
    const UBYTE *e;
    UBYTE *ob;
    float *of;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (!IsPalTarget(target))
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    n = Comps(format);
    if (n == 0 || (type != GL_UNSIGNED_BYTE && type != GL_FLOAT))
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if (c->pal == NULL || table == NULL)
        return;
    ob = (UBYTE *) table;
    of = (float *) table;
    for (i = 0; i < c->pal_size; i++)
    {
        e = c->pal + 4 * i;
        switch (format)
        {
            case GL_RED:   comp[0] = e[0]; break;
            case GL_GREEN: comp[0] = e[1]; break;
            case GL_BLUE:  comp[0] = e[2]; break;
            case GL_ALPHA: comp[0] = e[3]; break;
            case GL_LUMINANCE: comp[0] = e[0]; break;
            case GL_LUMINANCE_ALPHA: comp[0] = e[0]; comp[1] = e[3]; break;
            case GL_RGB:   comp[0] = e[0]; comp[1] = e[1]; comp[2] = e[2]; break;
            default:       comp[0] = e[3]; comp[1] = e[0]; comp[2] = e[1]; comp[3] = e[2]; break;
        }
        for (k = 0; k < n; k++)
        {
            if (type == GL_UNSIGNED_BYTE)
                *ob++ = (UBYTE) comp[k];
            else
                *of++ = (float) comp[k] / 255.0f;
        }
    }
}

ULONG Core31_GetColorTableParameter(struct Core *c, ULONG target, ULONG pname, float *v)
{
    ULONG base;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return 0;
    }
    if (!IsPalTarget(target))
    {
        Core_Error(c, GL_INVALID_ENUM);
        return 0;
    }
    base = (c->pal_size != 0) ? c->pal_base : 0UL;
    switch (pname)
    {
        case GL_COLOR_TABLE_WIDTH:  v[0] = (float) c->pal_size; return 1;
        case GL_COLOR_TABLE_FORMAT: v[0] = (float) (base ? base : GL_RGBA); return 1;
        case GL_COLOR_TABLE_RED_SIZE:
        case GL_COLOR_TABLE_GREEN_SIZE:
        case GL_COLOR_TABLE_BLUE_SIZE:
            v[0] = (base == GL_RGB || base == GL_RGBA) ? 8.0f : 0.0f;
            return 1;
        case GL_COLOR_TABLE_ALPHA_SIZE:
            v[0] = (base == GL_RGBA || base == GL_ALPHA || base == GL_LUMINANCE_ALPHA) ? 8.0f : 0.0f;
            return 1;
        case GL_COLOR_TABLE_LUMINANCE_SIZE:
            v[0] = (base == GL_LUMINANCE || base == GL_LUMINANCE_ALPHA) ? 8.0f : 0.0f;
            return 1;
        case GL_COLOR_TABLE_INTENSITY_SIZE:
            v[0] = (base == GL_INTENSITY) ? 8.0f : 0.0f;
            return 1;
    }
    Core_Error(c, GL_INVALID_ENUM);
    return 0;
}

/* --- M3: the logic op, the polygon stipple, user clip planes -------------------
 * Their state is in a side list (struct Core keeps its size: everything
 * behind a new field would move), one entry per core that used one of them,
 * freed by Core31_Free. The R200 has all three (Mesa r200_reg.h):
 * RB3D_CNTL's ROP_ENABLE with RB3D_ROPCNTL, RE_CNTL's STIPPLE_ENABLE with 32
 * rows through RE_STIPPLE_DATA, UCP_VERT_BLEND_CTL's UCP_ENABLE_0..5 with
 * the planes at TCL vector 0x60 + i, in clip space.
 *
 * The registers they need are built in hwvalid.h, which GLQuake's narrow
 * validate shares: nothing is added there. While one of them is on, the
 * library's table sends the draws through Core31_Prep first (lib/rgltable.c,
 * TAB_X31): it validates the state as the draw would, then writes the
 * registers again with these bits in; the draw's own validate then finds
 * nothing to send and leaves them.
 *
 * GL_COLOR_LOGIC_OP and GL_POLYGON_STIPPLE are 29.1 caps the core stores
 * itself (state.c: EN_LOGIC_OP, EN_POLY_STIPPLE, no effect, nothing told):
 * a core that used glLogicOp or glPolygonStipple keeps its draws on
 * Core31_Prep, which reads those bits at each draw and puts the registers
 * back when they went off. The clip planes' caps are new: they come here
 * from the end of glEnable's unknown-cap path (tex13.c), which GLQuake's
 * caps never reach. */

#define R31_ROP_ENABLE          (1UL << 6)      /* RB3D_CNTL */
#define R31_RE_STIPPLE_ADDR     0x1cc8UL
#define R31_RE_STIPPLE_DATA     0x1cccUL
#define R31_STIPPLE_ENABLE      0x1UL           /* RE_CNTL */
#define R31_UCP_ENABLE_0        (1UL << 2)      /* UCP_VERT_BLEND_CTL, 6 bits */
#define R31_STIPPLE_BIG_BIT_ORDER (1UL << 16)   /* RE_MISC: bit 31 the leftmost pixel (Mesa's) */
#define R31_VS_UCP_ADDR         0x60UL          /* TCL vector memory */

struct Core31X
{
    struct Core31X *next;
    struct Core *c;
    ULONG logic_used, logic_op;     /* glLogicOp called; its GL name */
    ULONG rop_sent;                 /* RB3D_CNTL went out with the op */
    ULONG stip_used;                /* glPolygonStipple called */
    ULONG stip_en_sent;             /* RE_CNTL went out with the stipple on */
    ULONG stip[32];                 /* rows, GL's order (row 0 at the window's bottom), x 0 in bit 31 */
    ULONG stip_sent, stip_gen, stip_h;  /* the rows on the card: rebase_gen and height they went with */
    ULONG ucp_on;                   /* bit i: GL_CLIP_PLANEi */
    float ucp[6][4];                /* the planes in eye space, as glClipPlane leaves them */
    /* M4: stencil (GL's state), the Z24S8 buffer in the heap */
    ULONG st_used;                  /* a stencil call: the library makes the buffer */
    ULONG st_func, st_ref, st_vmask, st_wmask, st_clear;
    ULONG st_fail, st_zfail, st_zpass;  /* the R200's op codes */
    ULONG z24, z24_off, z24_bytes;  /* the buffer: made, its heap offset, its size */
    ULONG z24_w, z24_h, z24_pitch;  /* the target it was made for */
    ULONG z24_sent;                 /* Core31_Prep sent its registers: Core31_Post takes them back */
    /* M8: a framebuffer object's target */
    ULONG fbo_on, fbo_tex, fbo_level;
    ULONG fbo_zoff, fbo_zpitch;     /* its Z16 depth in the heap */
    ULONG fbo_zown, fbo_zbytes;     /* ... ours (no depth attached: its test off) */
    struct CoreTarget fbo_last;     /* the target we set */
    struct CoreTarget win;          /* the window's, to come back to */
    ULONG stip_up;                  /* the stipple's rows went out upright (an FBO's) */
    /* M10: the accumulation buffer */
    WORD *acc;
    ULONG acc_w, acc_h;
    WORD acc_clear[4];
};

static struct Core31X *x31_list = NULL;

static struct Core31X *X31(struct Core *c, ULONG make)
{
    struct Core31X *x;
    ULONG i;

    for (x = x31_list; x != NULL && x->c != c; x = x->next)
        ;
    if (x != NULL || !make)
        return x;
    x = (struct Core31X *) c->env.alloc(c->env.env, sizeof(*x));
    if (x == NULL)
    {
        Core_Error(c, GL_OUT_OF_MEMORY);
        return NULL;
    }
    x->c = c;
    x->logic_used = 0;
    x->logic_op = GL_COPY;
    x->rop_sent = 0;
    x->stip_used = 0;
    x->stip_en_sent = 0;
    for (i = 0; i < 32; i++)
        x->stip[i] = 0xffffffffUL;          /* GL's default: every pixel */
    x->stip_sent = 0;
    x->stip_gen = 0;
    x->stip_h = 0;
    x->ucp_on = 0;
    for (i = 0; i < 6 * 4; i++)
        x->ucp[i / 4][i % 4] = 0.0f;
    x->st_used = 0;
    x->st_func = GL_ALWAYS;         /* GL's defaults: ALWAYS, 0, all ones; KEEP thrice */
    x->st_ref = 0;
    x->st_vmask = 0xff;
    x->st_wmask = 0xff;
    x->st_clear = 0;
    x->st_fail = x->st_zfail = x->st_zpass = 0;
    x->z24 = 0;
    x->z24_off = x->z24_bytes = 0;
    x->z24_w = x->z24_h = x->z24_pitch = 0;
    x->z24_sent = 0;
    x->fbo_on = 0;
    x->fbo_tex = x->fbo_level = 0;
    x->fbo_zoff = 0xffffffffUL;
    x->fbo_zpitch = x->fbo_zown = x->fbo_zbytes = 0;
    x->stip_up = 0;
    x->acc = NULL;
    x->acc_w = x->acc_h = 0;
    x->acc_clear[0] = x->acc_clear[1] = x->acc_clear[2] = x->acc_clear[3] = 0;
    x->next = x31_list;
    x31_list = x;
    return x;
}

void Core31_Free(struct Core *c)
{
    struct Core31X **pp;
    struct Core31X *x;

    for (pp = &x31_list; *pp != NULL && (*pp)->c != c; pp = &(*pp)->next)
        ;
    if ((x = *pp) == NULL)
        return;
    *pp = x->next;
    if (x->z24)
        Heap_Free(c, x->z24_off);   /* (before Core_Free: the library's order) */
    if (x->fbo_zown)
        Heap_Free(c, x->fbo_zoff);
    if (x->acc != NULL)
        c->env.free(c->env.env, x->acc, x->acc_w * x->acc_h * 4 * sizeof(WORD));
    c->env.free(c->env.env, x, sizeof(*x));
}

ULONG Core31_Active(struct Core *c)
{
    struct Core31X *x;

    x = X31(c, 0);
    return (x != NULL && (x->logic_used || x->stip_used || x->ucp_on || x->z24 || x->fbo_on)) ? 1UL : 0UL;
}

/* the library's table follows (rgltable.c's Sync, when armed) */
static void Tell(struct Core *c)
{
    if (core_state_hook != NULL)
        core_state_hook(c);
}

ULONG Core31_Enable(struct Core *c, ULONG cap, ULONG on)
{
    struct Core31X *x;
    ULONG bit;

    if (!(cap >= GL_CLIP_PLANE0 && cap <= GL_CLIP_PLANE5))
        return 0;
    if ((x = X31(c, 1)) == NULL)
        return 1;                           /* said: out of memory */
    bit = 1UL << (cap - GL_CLIP_PLANE0);
    if (((x->ucp_on & bit) != 0) == (on != 0))
        return 1;
    x->ucp_on ^= bit;
    c->dirty |= D_SECNTL;                   /* UCP_VERT_BLEND_CTL again (cull, fog, the enables) */
    Tell(c);
    return 1;
}

ULONG Core31_IsEnabled(struct Core *c, ULONG cap, ULONG *on)
{
    struct Core31X *x;

    if (!(cap >= GL_CLIP_PLANE0 && cap <= GL_CLIP_PLANE5))
        return 0;
    x = X31(c, 0);
    *on = (x != NULL) ? ((x->ucp_on >> (cap - GL_CLIP_PLANE0)) & 1UL) : 0UL;
    return 1;
}

void Core31_LogicOp(struct Core *c, ULONG op)
{
    struct Core31X *x;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (op < GL_CLEAR || op > GL_SET)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if ((x = X31(c, 1)) != NULL)
    {
        x->logic_op = op;
        if (!x->logic_used)
        {
            x->logic_used = 1;
            Tell(c);
        }
    }
}

ULONG Core31_LogicOpMode(struct Core *c)
{
    struct Core31X *x;

    x = X31(c, 0);
    return (x != NULL) ? x->logic_op : (ULONG) GL_COPY;
}

/* glPolygonStipple's 32 x 32 bits, as the default unpack lays them: four
 * bytes a row from the bottom row up, the leftmost pixel in a byte's MSB */
void Core31_PolygonStipple(struct Core *c, const UBYTE *mask)
{
    struct Core31X *x;
    ULONG r;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (mask == NULL || (x = X31(c, 1)) == NULL)
        return;
    for (r = 0; r < 32; r++)
        x->stip[r] = ((ULONG) mask[4 * r] << 24) | ((ULONG) mask[4 * r + 1] << 16)
                   | ((ULONG) mask[4 * r + 2] << 8) | mask[4 * r + 3];
    x->stip_sent = 0;
    if (!x->stip_used)
    {
        x->stip_used = 1;
        Tell(c);
    }
}

void Core31_GetPolygonStipple(struct Core *c, UBYTE *mask)
{
    struct Core31X *x;
    ULONG r;
    ULONG v;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (mask == NULL)
        return;
    x = X31(c, 0);
    for (r = 0; r < 32; r++)
    {
        v = (x != NULL) ? x->stip[r] : 0xffffffffUL;
        mask[4 * r] = (UBYTE) (v >> 24);
        mask[4 * r + 1] = (UBYTE) (v >> 16);
        mask[4 * r + 2] = (UBYTE) (v >> 8);
        mask[4 * r + 3] = (UBYTE) v;
    }
}

/* the inverse of a column-major 4 x 4 (the cofactors over the determinant);
 * 0 when it has none */
static ULONG Invert(const float *m, float *inv)
{
    double t[16], det;
    ULONG i;

    t[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15]
         + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    t[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15]
         - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    t[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15]
         + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    t[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14]
          - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    t[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15]
         - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    t[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15]
         + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    t[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15]
         - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    t[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14]
          + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    t[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15]
         + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    t[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15]
         - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    t[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15]
          + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    t[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14]
          - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    t[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11]
         - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    t[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11]
         + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    t[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11]
          - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    t[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10]
          + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    det = m[0] * t[0] + m[1] * t[4] + m[2] * t[8] + m[3] * t[12];
    if (det == 0.0)
        return 0;
    det = 1.0 / det;
    for (i = 0; i < 16; i++)
        inv[i] = (float) (t[i] * det);
    return 1;
}

/* a plane (row vector) times a column-major matrix: p'_j = sum_i p_i M[i][j],
 * M[i][j] = m[j * 4 + i] */
static void PlaneTimes(const float *p, const float *m, float *out)
{
    ULONG j;

    for (j = 0; j < 4; j++)
        out[j] = p[0] * m[j * 4] + p[1] * m[j * 4 + 1] + p[2] * m[j * 4 + 2] + p[3] * m[j * 4 + 3];
}

/* glClipPlane: the plane goes into eye space with the modelview matrix of
 * the moment (GL 1.1 2.11: p_eye = p * M^-1) */
void Core31_ClipPlane(struct Core *c, ULONG plane, const double *eq)
{
    struct Core31X *x;
    float p[4], inv[16];
    ULONG i;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (plane < GL_CLIP_PLANE0 || plane > GL_CLIP_PLANE5)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if (eq == NULL || (x = X31(c, 1)) == NULL)
        return;
    for (i = 0; i < 4; i++)
        p[i] = (float) eq[i];
    if (!Invert(c->mv[c->mv_top].m, inv))
    {
        for (i = 0; i < 4; i++)
            x->ucp[plane - GL_CLIP_PLANE0][i] = p[i];
        return;
    }
    PlaneTimes(p, inv, x->ucp[plane - GL_CLIP_PLANE0]);
}

void Core31_GetClipPlane(struct Core *c, ULONG plane, double *eq)
{
    struct Core31X *x;
    ULONG i;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (plane < GL_CLIP_PLANE0 || plane > GL_CLIP_PLANE5)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if (eq == NULL)
        return;
    x = X31(c, 0);
    for (i = 0; i < 4; i++)
        eq[i] = (x != NULL) ? (double) x->ucp[plane - GL_CLIP_PLANE0][i] : 0.0;
}

/* GL's logic ops to the R200's ROP codes (Mesa's gl_logicop_mode order) */
static const UBYTE rop_of[16] = {
    0,      /* GL_CLEAR */
    8,      /* GL_AND */
    4,      /* GL_AND_REVERSE */
    12,     /* GL_COPY */
    2,      /* GL_AND_INVERTED */
    10,     /* GL_NOOP */
    6,      /* GL_XOR */
    14,     /* GL_OR */
    1,      /* GL_NOR */
    9,      /* GL_EQUIV */
    5,      /* GL_INVERT */
    13,     /* GL_OR_REVERSE */
    3,      /* GL_COPY_INVERTED */
    11,     /* GL_OR_INVERTED */
    7,      /* GL_NAND */
    15      /* GL_SET */
};

/* RB3D_CNTL as the validate builds it (hwvalid.h Rb3dCntl, kept in step);
 * an FBO without a depth attachment has no depth test (M8) */
static ULONG Rb3d(struct Core *c)
{
    struct Core31X *x;
    ULONG v;

    v = c->target.color_format;
    x = X31(c, 0);
    if ((c->enables & EN_DEPTH_TEST) && !(x != NULL && x->fbo_on && x->fbo_zown))
        v |= R_Z_ENABLE;
    if (c->enables & EN_BLEND)
        v |= R_ALPHA_BLEND_ENABLE | c->blend_x * R_SEPARATE_ALPHA_ENABLE;
    if (c->color_mask != 0xf)
        v |= R_PLANE_MASK_ENABLE;
    if ((c->enables & EN_DITHER) && (c->target.color_format == R_COLOR_FORMAT_RGB565
                                     || c->target.color_format == R_COLOR_FORMAT_ARGB1555))
        v |= R_DITHER_ENABLE;
    else
        v |= R_ROUND_ENABLE;
    return v;
}

/* UCP_VERT_BLEND_CTL as the validate builds it (hwstate.c UcpCtl) */
static ULONG Ucp(struct Core *c)
{
    ULONG v;

    v = R_UCP_IN_CLIP_SPACE | c->x_ucp;
    if (c->front_face == GL_CCW)
        v |= R_CULL_FRONT_IS_CCW;
    if (c->enables & EN_CULL_FACE)
    {
        if (c->cull_mode != GL_BACK)
            v |= R_CULL_FRONT;
        if (c->cull_mode != GL_FRONT)
            v |= R_CULL_BACK;
    }
    return v;
}

/* --- M8: framebuffer objects (core side) ------------------------------------------
 * Draws go into a texture level in the heap: RB3D_COLOROFFSET at the level,
 * its pitch (32-byte rows: 8 pixels at 32 bits, 16 at 16 -- the colour
 * buffer's multiple), the RB3D colour format of its TXFORMAT (the R200
 * writes and samples the same layout, no conversion). Depth: a Z16 buffer
 * in the heap, the library's renderbuffer or one of ours (no depth
 * attached: its test off). Drawn upright, as Mesa's r200 draws into a user
 * framebuffer (r200UpdateWindow, radeonUpdateScissor, r200FrontFace): the
 * viewport's y not flipped, the scissor box as GL gives it, the front face
 * the other way round for the setup engine and the TCL's culling -- so
 * texture row 0 is GL's y 0. The card's rebase writes its own addresses
 * into the target: Core31_Prep takes them as the window's and points the
 * target back (FboRepoint). */

static ULONG FboColor(ULONG hwfmt)
{
    switch (hwfmt & ~R_TXFORMAT_ALPHA_IN_MAP)
    {
        case R_TXFORMAT_ARGB8888:   return R_COLOR_FORMAT_ARGB8888;
        case R_TXFORMAT_RGB565:     return R_COLOR_FORMAT_RGB565;
        case R_TXFORMAT_ARGB1555:   return R_COLOR_FORMAT_ARGB1555;
        case R_TXFORMAT_ARGB4444:   return R_COLOR_FORMAT_ARGB4444;
    }
    return 0;
}

ULONG Core31_FboFormat(struct Core *c, ULONG tex, ULONG level, ULONG *w, ULONG *h)
{
    struct CoreTex *t;
    ULONG f;

    t = (tex != 0 && tex < CORE_MAX_TEX) ? c->tex[tex] : NULL;
    if (t == NULL || t->gpu == 0 || t->view != 0 || t->cube || t->vol || level >= CORE_MAX_LEVELS
        || !(t->levels & (1UL << level)) || t->cpp == 0)
        return 0;
    f = FboColor(t->hwfmt);
    if (f == 0 || (t->pitch[level] / t->cpp) % 8 != 0 || (t->gpu + t->lofs[level]) % 16 != 0)
        return 0;
    *w = (t->w >> level) ? (t->w >> level) : 1;
    *h = (t->h >> level) ? (t->h >> level) : 1;
    return f;
}

static BOOL SameTarget(const struct CoreTarget *a, const struct CoreTarget *b)
{
    return (BOOL) (a->width == b->width && a->height == b->height && a->color_gpu == b->color_gpu
                   && a->color_pitch == b->color_pitch && a->color_format == b->color_format
                   && a->depth_gpu == b->depth_gpu && a->depth_pitch == b->depth_pitch);
}

/* What the card changed in the target since we set it is the window's */
static void FboCapture(struct Core *c, struct Core31X *x)
{
    const struct CoreTarget *t;

    t = &c->target;
    if (SameTarget(t, &x->fbo_last))
        return;
    if (t->width == x->fbo_last.width && t->height == x->fbo_last.height
        && t->color_pitch == x->fbo_last.color_pitch && t->color_format == x->fbo_last.color_format
        && t->depth_pitch == x->fbo_last.depth_pitch)
    {
        x->win.color_gpu = t->color_gpu;            /* a rebase: the addresses */
        x->win.depth_gpu = t->depth_gpu;
    }
    else
        x->win = *t;                                /* a new target (a resize) */
}

static ULONG FboRepoint(struct Core *c, struct Core31X *x)
{
    struct CoreTarget ft;
    struct CoreTex *t;
    ULONG lv;

    FboCapture(c, x);
    t = c->tex[x->fbo_tex];
    lv = x->fbo_level;
    ft.color_format = (t != NULL && t->gpu != 0 && t->cpp != 0) ? FboColor(t->hwfmt) : 0;
    if (ft.color_format == 0 || !(t->levels & (1UL << lv)))
    {
        /* the texture went (deleted, or no longer of a renderable kind):
         * the window again */
        Core31_FboOff(c);
        return 0;
    }
    ft.width = (t->w >> lv) ? (t->w >> lv) : 1;
    ft.height = (t->h >> lv) ? (t->h >> lv) : 1;
    ft.color_gpu = t->gpu + t->lofs[lv];
    ft.color_pitch = t->pitch[lv] / t->cpp;
    ft.depth_gpu = c->heap.gpu + x->fbo_zoff;
    ft.depth_pitch = x->fbo_zpitch;
    x->fbo_last = ft;
    if (!SameTarget(&c->target, &ft))
        Core_Retarget(c, &ft);
    return 1;
}

/* SE_CNTL as the validate builds it (hwvalid.h SeCntl, kept in step) */
static ULONG SeCntl(struct Core *c)
{
    ULONG v;

    v = R_FLAT_SHADE_VTX_LAST | R_VTX_PIX_CENTER_OGL | R_ROUND_MODE_TRUNC | R_ROUND_PREC_8TH_PIX
      | R_BFACE_SOLID | R_FFACE_SOLID;
    if (c->shade_model == GL_FLAT)
        v |= R_DIFFUSE_SHADE_FLAT | R_ALPHA_SHADE_FLAT | R_SPECULAR_SHADE_FLAT
           | R_FOG_SHADE_GOURAUD | R_DISC_FOG_SHADE_GOURAUD;
    else
        v |= R_DIFFUSE_SHADE_GOURAUD | R_ALPHA_SHADE_GOURAUD | R_SPECULAR_SHADE_GOURAUD
           | R_FOG_SHADE_GOURAUD | R_DISC_FOG_SHADE_GOURAUD;
    if (c->front_face == GL_CCW)
        v |= R_FFACE_CULL_CCW;
    if (c->enables & EN_CULL_FACE)
    {
        if (c->cull_mode != GL_BACK)
            v &= ~R_FFACE_SOLID;
        if (c->cull_mode != GL_FRONT)
            v &= ~R_BFACE_SOLID;
    }
    if (c->enables & (EN_POLY_OFFSET | EN_ZOFFSET))
        v |= R_ZBIAS_ENABLE_TRI;
    v |= c->x_se;
    return v;
}

/* The scissor box upright: GL's rows are the buffer's */
static void FboScissor(struct Core *c)
{
    LONG x1, y1, x2, y2;
    LONG W, H;

    W = (LONG) c->target.width;
    H = (LONG) c->target.height;
    if (c->enables & EN_SCISSOR)
    {
        x1 = c->sc_x;
        x2 = c->sc_x + c->sc_w - 1;
        y1 = c->sc_y;
        y2 = c->sc_y + c->sc_h - 1;
    }
    else
    {
        x1 = 0;
        y1 = 0;
        x2 = W - 1;
        y2 = H - 1;
    }
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 > W - 1) x2 = W - 1;
    if (y2 > H - 1) y2 = H - 1;
    if (x2 < x1 || y2 < y1)
    {
        x2 = x1;
        y2 = y1;
    }
    (void) R2E_Scissor(c->cs, (ULONG) x1, (ULONG) y1, (ULONG) x2, (ULONG) y2);
}

/* After the validate: the viewport, scissor and front face upright (under a
 * vertex program, the dirty bits they answer cleared instead of a validate
 * ahead; with the defaults due, that one draw goes as the validate sends it) */
static void FboRegs(struct Core *c, struct Core31X *x, ULONG vp)
{
    struct R2Cs *cs;
    ULONG v[6];
    float f[6];
    ULONG i;

    if (vp && (c->dirty & D_INIT))
        return;
    CORE_ROOM(c, 32);
    cs = c->cs;
    if (vp && (c->dirty & D_TARGET))
    {
        R2E_ColorTarget(cs, c->target.color_gpu, c->target.color_pitch, 0);
        R2E_DepthTarget(cs, c->target.depth_gpu, c->target.depth_pitch);
    }
    f[0] = (float) c->vp_w * 0.5f;
    f[1] = (float) c->vp_x + (float) c->vp_w * 0.5f;
    f[2] = (float) c->vp_h * 0.5f;
    f[3] = (float) c->vp_y + (float) c->vp_h * 0.5f;
    f[4] = (c->depth_far - c->depth_near) * 0.5f;
    f[5] = (c->depth_far + c->depth_near) * 0.5f;
    for (i = 0; i < 6; i++)
        v[i] = R2Cs_FloatBits(f[i]);
    (void) R2E_Regs(cs, R_SE_VPORT_XSCALE, 6, v);
    FboScissor(c);
    (void) R2E_Reg(cs, R_SE_CNTL, SeCntl(c) ^ R_FFACE_CULL_CCW);
    (void) R2E_Reg(cs, R_SE_TCL_UCP_VERT_BLEND_CTL, (Ucp(c) | (x->ucp_on << 2)) ^ R_CULL_FRONT_IS_CCW);
    if (x->fbo_zown)
        (void) R2E_Reg(cs, R_RB3D_CNTL, Rb3d(c));       /* no depth test without depth */
    if (vp)
        c->dirty &= ~(D_TARGET | D_VIEWPORT | D_SCISSOR | D_SECNTL | (x->fbo_zown ? D_RB3D : 0UL));
}

ULONG Core31_FboOn(struct Core *c, ULONG tex, ULONG level, ULONG zoff, ULONG zpitch)
{
    struct Core31X *x;
    ULONG w, h, bytes;

    x = X31(c, 1);
    if (x == NULL)
        return GL_OUT_OF_MEMORY;
    if (Core31_FboFormat(c, tex, level, &w, &h) == 0)
        return GL_INVALID_OPERATION;
    if (x->fbo_on)
        Core31_FboOff(c);           /* the last one's texture ready to sample */
    x->win = c->target;             /* (a Z24S8 context's: Repoint's, back with it) */
    x->fbo_tex = tex;
    x->fbo_level = level;
    x->fbo_zown = 0;
    if (zoff == 0xffffffffUL)
    {
        /* no depth attached: a Z16 buffer of ours, its test off */
        zpitch = (w + 63) & ~63UL;
        bytes = zpitch * ((h + 15) & ~15UL) * 2;
        zoff = Heap_Alloc(c, bytes, 4096);
        if (zoff == 0xffffffffUL)
            return GL_OUT_OF_MEMORY;
        x->fbo_zown = 1;
        x->fbo_zbytes = bytes;
    }
    x->fbo_zoff = zoff;
    x->fbo_zpitch = zpitch;
    x->fbo_on = 1;
    x->fbo_last = c->target;            /* (FboCapture: nothing changed by the card yet) */
    (void) FboRepoint(c, x);
    return GL_NO_ERROR;
}

void Core31_FboOff(struct Core *c)
{
    struct Core31X *x;
    struct CoreTex *t;
    struct R2Cs *cs;

    x = X31(c, 0);
    if (x == NULL || !x->fbo_on)
        return;
    FboCapture(c, x);
    /* what was drawn into the texture out of the destination cache before
     * anything samples it (the present's flush, frame.c), and the units
     * drawing it take TXOFFSET again (the texel cache, Retake) */
    CORE_ROOM(c, 8);
    cs = c->cs;
    (void) R2E_Reg(cs, R_RB3D_DSTCACHE_CTLSTAT, R_RB3D_DC_FLUSH_ALL);
    (void) R2E_Reg(cs, R_WAIT_UNTIL, R_WAIT_3D_IDLECLEAN);
    t = c->tex[x->fbo_tex];
    if (t != NULL)
    {
        Retake(c, t);
        t->use_epoch = c->epoch;        /* an upload into it waits for the GPU (Core_TexHazard) */
    }
    if (x->fbo_zown)
        Heap_Free(c, x->fbo_zoff);
    x->fbo_zown = 0;
    x->fbo_zoff = 0xffffffffUL;
    x->fbo_on = 0;
    Core_Retarget(c, &x->win);
}

ULONG Core31_FboBound(struct Core *c)
{
    struct Core31X *x;

    x = X31(c, 0);
    return (x != NULL && x->fbo_on) ? x->fbo_tex : 0UL;
}

void Core31_ClearFbo(struct Core *c)
{
    struct Core31X *x;

    x = X31(c, 0);
    if (x != NULL && x->fbo_on)
        FboScissor(c);              /* the clear's box upright too */
}

/* One texel of an FBO's level as 0xAARRGGBB: v the 32-bit texel, or the
 * 16-bit one in its low half, as the GPU reads it (texture.c's In: the
 * dword undone from tex_swap) */
static ULONG FboTexel(ULONG v, ULONG f)
{
    ULONG r, g, b, a;

    if (f == R_COLOR_FORMAT_ARGB8888)
        return v;
    if (f == R_COLOR_FORMAT_RGB565)
    {
        r = (v >> 11) & 31;
        g = (v >> 5) & 63;
        b = v & 31;
        return 0xff000000UL | (((r << 3) | (r >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8)
             | ((b << 3) | (b >> 2));
    }
    if (f == R_COLOR_FORMAT_ARGB1555)
    {
        r = (v >> 10) & 31;
        g = (v >> 5) & 31;
        b = v & 31;
        return ((v & 0x8000UL) ? 0xff000000UL : 0UL) | (((r << 3) | (r >> 2)) << 16)
             | (((g << 3) | (g >> 2)) << 8) | ((b << 3) | (b >> 2));
    }
    a = (v >> 12) & 15;                 /* ARGB4444 */
    r = (v >> 8) & 15;
    g = (v >> 4) & 15;
    b = v & 15;
    return ((a * 17UL) << 24) | ((r * 17UL) << 16) | ((g * 17UL) << 8) | (b * 17UL);
}

ULONG Core31_FboRead(struct Core *c, LONG x0, LONG x1, LONG y0, LONG y1, ULONG *buf,
                     void (*fn)(APTR ud, LONG row, const ULONG *argb), APTR ud)
{
    struct Core31X *x;
    struct CoreTex *t;
    struct R2Cs *cs;
    ULONG *heap;
    const ULONG *q;
    ULONG f, w, h, i, n, v, xi, amask;
    LONG row;

    x = X31(c, 0);
    if (x == NULL || !x->fbo_on)
        return 0;
    f = Core31_FboFormat(c, x->fbo_tex, x->fbo_level, &w, &h);
    if (f == 0 || x0 < 0 || y0 < 0 || x1 > (LONG) w || y1 > (LONG) h || x1 <= x0 || y1 <= y0)
        return 0;
    t = c->tex[x->fbo_tex];
    /* everything drawn into it finished and out of the destination cache
     * (as Core31_FboOff), then read through the heap's lock */
    CORE_ROOM(c, 8);
    cs = c->cs;
    (void) R2E_Reg(cs, R_RB3D_DSTCACHE_CTLSTAT, R_RB3D_DC_FLUSH_ALL);
    (void) R2E_Reg(cs, R_WAIT_UNTIL, R_WAIT_3D_IDLECLEAN);
    if (c->env.wait_idle != NULL)
        (void) c->env.wait_idle(c->env.env);
    heap = c->heap.cpu;
    if (c->vram_begin != NULL)
    {
        heap = c->vram_begin(c->env.env);
        if (heap == NULL)
        {
            c->stat_vram_lost++;
            return 0;
        }
        c->heap.cpu = heap;
    }
    /* a level without alpha in its map (GL_RGB's ARGB8888) reads alpha 1 */
    amask = (t->hwfmt & R_TXFORMAT_ALPHA_IN_MAP) ? 0UL : 0xff000000UL;
    n = (ULONG) (x1 - x0);
    for (row = y0; row < y1; row++)
    {
        /* rows of whole dwords: the level 16-byte aligned, its pitch 8 texels */
        q = heap + (t->gpu - c->heap.gpu + t->lofs[x->fbo_level]
                    + (ULONG) row * t->pitch[x->fbo_level]) / 4;
        for (i = 0; i < n; i++)
        {
            xi = (ULONG) x0 + i;
            v = q[(t->cpp == 4) ? xi : (xi >> 1)];
            if (c->tex_swap)
                R2_SWAPI(v);
            if (t->cpp != 4)
                v = (xi & 1) ? (v >> 16) : (v & 0xffffUL);     /* texel 0 the low half */
            buf[i] = FboTexel(v, f) | amask;
        }
        fn(ud, row, buf);
    }
    if (c->vram_end != NULL)
        c->vram_end(c->env.env);
    return 1;
}

/* --- M4: stencil and the Z24S8 buffer (slots 252-255) ---------------------------
 * The R200's stencil lives in the depth buffer: 8 bits beside 24 of depth
 * (RB3D_ZSTENCILCNTL's DEPTH_FORMAT_24BIT_INT_Z, Mesa r200_reg.h), the test,
 * its three ops (EXT_stencil_wrap's two among them) and the reference,
 * compare and write masks (RB3D_STENCILREFMASK), RB3D_CNTL's
 * STENCIL_ENABLE. The buffer: whole 64-pixel tiles across, bands of 16
 * rows, 4 bytes a pixel (card.c's Z16 rules, Z32-class tiles 32 wide fit
 * them), 4 KB aligned, from the core's VRAM heap: the card's own target
 * keeps its Z16 size, card.c (in front of GLQuake's hot code) stays as it
 * is. */

static ULONG StencilOn(struct Core *c, const struct Core31X *x)
{
    return (x->z24 && (c->enables & EN_STENCIL)) ? 1UL : 0UL;
}

static ULONG StencilBit(struct Core *c, const struct Core31X *x)
{
    return StencilOn(c, x) ? R_STENCIL_ENABLE : 0UL;
}

/* RB3D_ZSTENCILCNTL: the validate's depth test and write, the format given,
 * the stencil test and ops when on */
static ULONG Zst(struct Core *c, const struct Core31X *x, ULONG fmt)
{
    ULONG v;

    v = fmt | (Hw_DepthFunc(c->depth_func) << R_Z_TEST_SHIFT) | (c->depth_mask ? R_Z_WRITE_ENABLE : 0UL);
    if (fmt == R_DEPTH_FORMAT_24BIT_INT_Z && StencilOn(c, x))
        v |= (Hw_DepthFunc(x->st_func) << R_STENCIL_TEST_SHIFT) | (x->st_fail << R_STENCIL_FAIL_SHIFT)
           | (x->st_zpass << R_STENCIL_ZPASS_SHIFT) | (x->st_zfail << R_STENCIL_ZFAIL_SHIFT);
    else
        v |= R_STENCIL_TEST_ALWAYS;
    return v;
}

/* SE_ZBIAS as the validate sends it, glPolygonOffset's units steps of a
 * buffer of the given depth (Mesa: units / DepthMax) */
static void Zbias(struct Core *c, float depth_max)
{
    ULONG v[2];
    float k;

    k = 0.0f;
    v[0] = 0;
    if (c->enables & EN_POLY_OFFSET)
    {
        k = c->poly_units / depth_max;
        v[0] = R2Cs_FloatBits(c->poly_factor);
    }
    if (c->enables & EN_ZOFFSET)
        k += c->zoffset;
    v[1] = R2Cs_FloatBits(k);
    (void) R2E_Regs(c->cs, R_SE_ZBIAS_FACTOR, 2, v);
}

/* The target's depth at the buffer, made anew for a target of another size */
static ULONG Repoint(struct Core *c, struct Core31X *x)
{
    ULONG want;
    ULONG off;
    ULONG bytes;

    if (x->z24_w != c->target.width || x->z24_h != c->target.height || x->z24_pitch != c->target.depth_pitch)
    {
        bytes = c->target.depth_pitch * ((c->target.height + 15) & ~15UL) * 4;
        Heap_Free(c, x->z24_off);
        off = Heap_Alloc(c, bytes, 4096);
        if (off == 0xffffffffUL)
        {
            /* no room for the new size: no stencil from here on, the card's
             * Z16 buffer again (GL_OUT_OF_MEMORY said) */
            x->z24 = 0;
            Core_Error(c, GL_OUT_OF_MEMORY);
            return 0;
        }
        x->z24_off = off;
        x->z24_bytes = bytes;
        x->z24_w = c->target.width;
        x->z24_h = c->target.height;
        x->z24_pitch = c->target.depth_pitch;
    }
    want = c->heap.gpu + x->z24_off;
    if (c->target.depth_gpu != want)
    {
        c->target.depth_gpu = want;
        c->dirty |= D_TARGET;
    }
    return 1;
}

/* Before a draw, after Core31_Prep's validate: the Z24S8 registers over the
 * validate's Z16 ones. Under a vertex program (vp: no validate ahead of its
 * draw, which validates inside) the dirty bits they answer are cleared
 * instead, so that validate sends no Z16 over them -- unless the defaults
 * are due (D_INIT: a new context or a rebase), which rewrite every block:
 * that one draw goes without stencil. */
static void Z24Prep(struct Core *c, struct Core31X *x, ULONG vp)
{
    struct R2Cs *cs;
    ULONG v;

    if (vp && (c->dirty & D_INIT))
        return;
    CORE_ROOM(c, 16);
    cs = c->cs;
    if (vp && (c->dirty & D_TARGET))
    {
        R2E_ColorTarget(cs, c->target.color_gpu, c->target.color_pitch, 0);
        R2E_DepthTarget(cs, c->target.depth_gpu, c->target.depth_pitch);
    }
    (void) R2E_Reg(cs, R_RB3D_ZSTENCILCNTL, Zst(c, x, R_DEPTH_FORMAT_24BIT_INT_Z));
    v = (x->st_ref > 255 ? 255UL : x->st_ref) | (x->st_vmask << R_STENCIL_MASK_SHIFT)
      | (x->st_wmask << R_STENCIL_WRITEMASK_SHIFT);
    (void) R2E_Reg(cs, R_RB3D_STENCILREFMASK, v);
    if ((vp && (c->dirty & D_ZBIAS)) || (c->enables & (EN_POLY_OFFSET | EN_ZOFFSET)))
        Zbias(c, 16777215.0f);      /* (switched off since: its zeros, as the validate) */
    v = Rb3d(c) | StencilBit(c, x);
    if (x->logic_used && (c->enables & EN_LOGIC_OP))
        v = (v & ~(R_ALPHA_BLEND_ENABLE | R_SEPARATE_ALPHA_ENABLE)) | R31_ROP_ENABLE;
    (void) R2E_Reg(cs, R_RB3D_CNTL, v);
    if (vp)
    {
        if ((c->dirty & D_RB3D) && c->blend_x)
            c->dirty |= D_BLEND;    /* as the validate: blending's registers follow RB3D_CNTL */
        c->dirty &= ~(D_TARGET | D_ZSTENCIL | D_ZBIAS | D_RB3D);
    }
    x->z24_sent = 1;
}

/* After the draw: the validate's Z16 values back (the depth target stays) */
void Core31_Post(struct Core *c)
{
    struct Core31X *x;
    ULONG v;

    x = X31(c, 0);
    if (x == NULL || !x->z24_sent)
        return;
    CORE_ROOM(c, 8);
    (void) R2E_Reg(c->cs, R_RB3D_ZSTENCILCNTL, Zst(c, x, R_DEPTH_FORMAT_16BIT_INT_Z));
    v = Rb3d(c);
    if (x->logic_used && (c->enables & EN_LOGIC_OP))
        v = (v & ~(R_ALPHA_BLEND_ENABLE | R_SEPARATE_ALPHA_ENABLE)) | R31_ROP_ENABLE;
    (void) R2E_Reg(c->cs, R_RB3D_CNTL, v);
    if (c->enables & (EN_POLY_OFFSET | EN_ZOFFSET))
        Zbias(c, 65535.0f);
    x->z24_sent = 0;
}

static ULONG StencilOp(ULONG op)
{
    switch (op)
    {
        case GL_KEEP:       return 0;
        case GL_ZERO:       return 1;
        case GL_REPLACE:    return 2;
        case GL_INCR:       return 3;
        case GL_DECR:       return 4;
        case GL_INVERT:     return 5;
        case GL_INCR_WRAP:  return 6;
        case GL_DECR_WRAP:  return 7;
    }
    return 0xffffffffUL;
}

static const ULONG gl_op_of[8] = { GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT,
                                   GL_INCR_WRAP, GL_DECR_WRAP };

/* A stencil call's side list, NULL with the error said */
static struct Core31X *StX(struct Core *c)
{
    struct Core31X *x;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return NULL;
    }
    x = X31(c, 1);
    if (x != NULL)
        x->st_used = 1;
    return x;
}

void Core31_StencilFunc(struct Core *c, ULONG func, LONG ref, ULONG mask)
{
    struct Core31X *x;

    if (func < GL_NEVER || func > GL_ALWAYS)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if ((x = StX(c)) == NULL)
        return;
    x->st_func = func;
    x->st_ref = (ref < 0) ? 0UL : (ULONG) ref;      /* clamped to 0..255 where it is sent */
    x->st_vmask = mask & 0xffUL;
}

void Core31_StencilOp(struct Core *c, ULONG fail, ULONG zfail, ULONG zpass)
{
    struct Core31X *x;
    ULONG f, zf, zp;

    f = StencilOp(fail);
    zf = StencilOp(zfail);
    zp = StencilOp(zpass);
    if (f > 7 || zf > 7 || zp > 7)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if ((x = StX(c)) == NULL)
        return;
    x->st_fail = f;
    x->st_zfail = zf;
    x->st_zpass = zp;
}

void Core31_StencilMask(struct Core *c, ULONG mask)
{
    struct Core31X *x;

    if ((x = StX(c)) == NULL)
        return;
    x->st_wmask = mask & 0xffUL;
}

void Core31_ClearStencil(struct Core *c, LONG s)
{
    struct Core31X *x;

    if ((x = StX(c)) == NULL)
        return;
    x->st_clear = (ULONG) s & 0xffUL;   /* GL: masked to the buffer's bits */
}

ULONG Core31_StencilWanted(struct Core *c)
{
    struct Core31X *x;

    x = X31(c, 0);
    return (x != NULL && x->st_used && !x->z24) ? 1UL : 0UL;
}

ULONG Core31_Z24(struct Core *c)
{
    struct Core31X *x;

    x = X31(c, 1);
    if (x == NULL)
        return GL_OUT_OF_MEMORY;
    if (x->z24)
        return GL_NO_ERROR;
    x->z24 = 1;
    x->z24_off = 0xffffffffUL;          /* (Heap_Free of no block: nothing) */
    x->z24_w = x->z24_h = x->z24_pitch = 0xffffffffUL;
    if (!Repoint(c, x))
        return GL_OUT_OF_MEMORY;
    return GL_NO_ERROR;
}

ULONG Core31_Z24On(struct Core *c)
{
    struct Core31X *x;

    x = X31(c, 0);
    if (x != NULL && x->fbo_on)
    {
        FboRepoint(c, x);           /* M8: the clear goes into the FBO (no stencil there) */
        return 0;
    }
    return (x != NULL && x->z24) ? Repoint(c, x) : 0UL;
}

ULONG Core31_Z24Bytes(struct Core *c)
{
    struct Core31X *x;

    x = X31(c, 0);
    return (x != NULL && x->z24) ? x->z24_bytes : 0UL;
}

ULONG Core31_ClearZst(struct Core *c, ULONG mask, ULONG *rb3d)
{
    struct Core31X *x;
    ULONG v;

    x = X31(c, 0);
    v = R_DEPTH_FORMAT_24BIT_INT_Z | R_Z_TEST_ALWAYS
      | ((mask & GL_DEPTH_BUFFER_BIT) ? R_Z_WRITE_ENABLE : 0UL);
    if (x != NULL && (mask & GL_STENCIL_BUFFER_BIT))
    {
        /* every pixel the clear covers: REPLACE with the clear value, through
         * the write mask (GL 1.1 4.2.3) */
        v |= R_STENCIL_TEST_ALWAYS | (2UL << R_STENCIL_FAIL_SHIFT) | (2UL << R_STENCIL_ZPASS_SHIFT)
           | (2UL << R_STENCIL_ZFAIL_SHIFT);
        (void) R2E_Reg(c->cs, R_RB3D_STENCILREFMASK, x->st_clear | (0xffUL << R_STENCIL_MASK_SHIFT)
                                                     | (x->st_wmask << R_STENCIL_WRITEMASK_SHIFT));
        *rb3d |= R_STENCIL_ENABLE;
    }
    else
        v |= R_STENCIL_TEST_ALWAYS;
    if (x != NULL)
        x->z24_sent = 0;            /* the clear marks its blocks dirty: the next Prep sends all */
    return v;
}

ULONG Core31_StencilQuery(struct Core *c, ULONG pname, float *v)
{
    struct Core31X *x;

    x = X31(c, 0);
    switch (pname)
    {
        case GL_STENCIL_BITS:
            v[0] = 8.0f;            /* the buffer comes with the first stencil call */
            return 1;
        case GL_DEPTH_BITS:
            v[0] = (x != NULL && x->z24) ? 24.0f : 16.0f;
            return 1;
        case GL_STENCIL_FUNC:           v[0] = (float) (x ? x->st_func : GL_ALWAYS); return 1;
        case GL_STENCIL_REF:            v[0] = (float) (x ? x->st_ref : 0); return 1;
        case GL_STENCIL_VALUE_MASK:     v[0] = (float) (x ? x->st_vmask : 0xff); return 1;
        case GL_STENCIL_WRITEMASK:      v[0] = (float) (x ? x->st_wmask : 0xff); return 1;
        case GL_STENCIL_CLEAR_VALUE:    v[0] = (float) (x ? x->st_clear : 0); return 1;
        case GL_STENCIL_FAIL:           v[0] = (float) gl_op_of[x ? x->st_fail : 0]; return 1;
        case GL_STENCIL_PASS_DEPTH_FAIL: v[0] = (float) gl_op_of[x ? x->st_zfail : 0]; return 1;
        case GL_STENCIL_PASS_DEPTH_PASS: v[0] = (float) gl_op_of[x ? x->st_zpass : 0]; return 1;
    }
    return 0;
}

LONG Core31_Prep(struct Core *c)
{
    struct Core31X *x;
    LONG e;
    ULONG i, j, k;
    ULONG vals[4];
    float inv[16], p[4];

    x = X31(c, 0);
    if (x != NULL && x->fbo_on)
    {
        /* M8: the target at the FBO's texture (again after a rebase), the
         * validate, then the registers an upright target needs */
        if (!FboRepoint(c, x))
            return R2_OK;
        e = VProg_Enabled(c) ? R2_OK : Core_Validate(c);
        if (e != R2_OK)
            return e;
        FboRegs(c, x, VProg_Enabled(c));
    }
    else if (x != NULL && x->z24)
    {
        /* M4: the target at the Z24S8 buffer, then the validate (its Z16
         * values, the defaults when due), then ours over them -- under a
         * vertex program without the validate (below) */
        if (!Repoint(c, x))
            return R2_OK;
        e = VProg_Enabled(c) ? R2_OK : Core_Validate(c);
        if (e != R2_OK)
            return e;
        Z24Prep(c, x, VProg_Enabled(c));
    }
    /* nothing of M3's in use (the X31 group can be on for M1b's palettes
     * alone): no early validate -- the draw validates as always. A vertex
     * program or fragment shader runs its own preparation inside the draw
     * (vprog.c, VAP_CNTL with the TCL flush before it): validating the
     * fixed-function state ahead of it stopped the card (GLBench
     * shader.vp.matrix after the palette tests, 2026-12-12: CP reset). */
    if (x == NULL || !(x->logic_used || x->stip_used || x->ucp_on) || VProg_Enabled(c))
        return R2_OK;
    e = Core_Validate(c);
    if (e != R2_OK)
        return e;
    if (x->logic_used && (c->enables & EN_LOGIC_OP))
    {
        /* GL 1.1 4.1.8: the logic op replaces blending */
        (void) R2E_Reg(c->cs, R_RB3D_CNTL, (Rb3d(c) & ~(R_ALPHA_BLEND_ENABLE | R_SEPARATE_ALPHA_ENABLE))
                                           | R31_ROP_ENABLE | StencilBit(c, x));
        (void) R2E_Reg(c->cs, R_RB3D_ROPCNTL, (ULONG) rop_of[(x->logic_op - GL_CLEAR) & 15] << 8);
        x->rop_sent = 1;
    }
    else if (x->rop_sent)
    {
        /* off since: the validate's own (state.c told nobody) */
        (void) R2E_Reg(c->cs, R_RB3D_CNTL, Rb3d(c) | StencilBit(c, x));
        x->rop_sent = 0;
    }
    if (x->stip_used && !(c->enables & EN_POLY_STIPPLE) && x->stip_en_sent)
    {
        (void) R2E_Reg(c->cs, R_RE_CNTL, R_PERSPECTIVE_ENABLE | R_SCISSOR_ENABLE | c->hw_stq_d3d);
        x->stip_en_sent = 0;
    }
    if (x->stip_used && (c->enables & EN_POLY_STIPPLE))
    {
        if (!x->stip_sent || x->stip_gen != c->rebase_gen || x->stip_h != c->target.height
            || x->stip_up != x->fbo_on)
        {
            /* the card's row k is the screen's line k from the top: GL's
             * pattern is window-aligned from the bottom, so line k takes
             * row (height - 1 - k) mod 32 -- in an FBO (drawn upright)
             * row k mod 32 */
            (void) R2E_Reg(c->cs, R31_RE_STIPPLE_ADDR, 0);
            for (k = 0; k < 32; k++)
                (void) R2E_Reg(c->cs, R31_RE_STIPPLE_DATA,
                               x->stip[(x->fbo_on ? k : c->target.height - 1 - k) & 31UL]);
            x->stip_up = x->fbo_on;
            x->stip_sent = 1;
            x->stip_gen = c->rebase_gen;
            x->stip_h = c->target.height;
        }
        /* RadeonGL never writes RE_MISC: its default reads a row's bit 0 as
         * the leftmost pixel (GLBench fill.stipple, 2026-12-12); the rows
         * keep GL's order, MSB leftmost, as Mesa sets it (r200_state_init.c) */
        (void) R2E_Reg(c->cs, R_RE_MISC, R31_STIPPLE_BIG_BIT_ORDER);
        (void) R2E_Reg(c->cs, R_RE_CNTL, R_PERSPECTIVE_ENABLE | R_SCISSOR_ENABLE | c->hw_stq_d3d
                                         | R31_STIPPLE_ENABLE);
        x->stip_en_sent = 1;
    }
    if (x->ucp_on)
    {
        (void) R2E_Reg(c->cs, R_SE_TCL_UCP_VERT_BLEND_CTL,
                       (Ucp(c) | (x->ucp_on << 2)) ^ (x->fbo_on ? R_CULL_FRONT_IS_CCW : 0UL));
        /* the planes in clip space: p_clip = p_eye * P^-1 (UCP_IN_CLIP_SPACE) */
        if (Invert(c->proj[c->proj_top].m, inv))
            for (i = 0; i < 6; i++)
                if (x->ucp_on & (1UL << i))
                {
                    PlaneTimes(x->ucp[i], inv, p);
                    for (j = 0; j < 4; j++)
                        vals[j] = R2Cs_FloatBits(p[j]);
                    (void) R2E_Vectors(c->cs, R31_VS_UCP_ADDR + i, 4, vals);
                }
    }
    return R2_OK;
}

/* --- M5: S3TC compressed textures (slots 267-268) ------------------------------------
 * The R200 samples DXT1, DXT3 and DXT5 itself (Mesa r200_tex.h: TXFORMAT_DXT1,
 * DXT23, DXT45, ALPHA_IN_MAP for the alpha kinds). The blocks go into the
 * heap as they come, in their file order (the bytes of a block row as
 * texture.c writes an 8-bit texture's bytes): Mesa's layout, levels one
 * after the other, a block row at least 32 bytes (radeon_mipmap_tree.c,
 * texture_compressed_row_align), every level 32-byte aligned. GL 1.1's
 * textures are powers of two; so are these.
 *
 * A compressed texture is one tex13.c stores (x13): glTexImage2D with
 * colours makes it a plain one again there, and tex13.c refuses
 * glTexSubImage2D on it (Core31_IsCompressed) -- texel rows written at a
 * block row's pitch would run far past its storage. */

#define R31_TXFORMAT_DXT1       12UL
#define R31_TXFORMAT_DXT23      14UL
#define R31_TXFORMAT_DXT45      15UL

static ULONG DxtOf(ULONG internal, ULONG *bb, ULONG *base)
{
    switch (internal)
    {
        case GL_COMPRESSED_RGB_S3TC_DXT1_EXT:
            *bb = 8;  *base = GL_RGB;  return R31_TXFORMAT_DXT1;
        case GL_COMPRESSED_RGBA_S3TC_DXT1_EXT:
            *bb = 8;  *base = GL_RGBA; return R31_TXFORMAT_DXT1 | R_TXFORMAT_ALPHA_IN_MAP;
        case GL_COMPRESSED_RGBA_S3TC_DXT3_EXT:
            *bb = 16; *base = GL_RGBA; return R31_TXFORMAT_DXT23 | R_TXFORMAT_ALPHA_IN_MAP;
        case GL_COMPRESSED_RGBA_S3TC_DXT5_EXT:
            *bb = 16; *base = GL_RGBA; return R31_TXFORMAT_DXT45 | R_TXFORMAT_ALPHA_IN_MAP;
    }
    return 0;
}

ULONG Core31_IsCompressed(const struct CoreTex *t)
{
    ULONG f;

    if (t == NULL || !t->x13 || t->cpp != 0)
        return 0;
    f = t->hwfmt & ~R_TXFORMAT_ALPHA_IN_MAP;
    return (f == R31_TXFORMAT_DXT1 || f == R31_TXFORMAT_DXT23 || f == R31_TXFORMAT_DXT45) ? 1UL : 0UL;
}

static ULONG IsPot(ULONG v)
{
    return (v != 0 && (v & (v - 1)) == 0) ? 1UL : 0UL;
}

static ULONG Lg2(ULONG v)
{
    ULONG n;

    n = 0;
    while ((1UL << n) < v)
        n++;
    return n;
}

/* a level's block rows: stride (bytes) and count */
static void BlockRows(ULONG w, ULONG h, ULONG bb, ULONG *stride, ULONG *rows)
{
    *stride = ((w + 3) / 4) * bb;
    if (*stride < 32)
        *stride = 32;
    *rows = (h + 3) / 4;
}

/* the blocks of rows [r0, r0 + n) of level l from data (bytes per row:
 * rowbytes), each row from block column x0 on, into the heap */
static void PutBlocks(struct Core *c, struct CoreTex *t, ULONG l, ULONG x0, ULONG r0, ULONG n,
                      ULONG rowbytes, const UBYTE *data, ULONG bb)
{
    ULONG *dst;
    ULONG r, i, v;
    const UBYTE *p;
    ULONG *p32;

    Core_TexHazard(c, t);               /* the card may still read the old blocks */
    if (c->vram_begin != NULL)
    {
        p32 = c->vram_begin(c->env.env);
        if (p32 == NULL)
        {
            c->stat_vram_lost++;
            return;
        }
        c->heap.cpu = p32;
    }
    for (r = 0; r < n; r++)
    {
        dst = c->heap.cpu + (t->gpu - c->heap.gpu + t->lofs[l] + (r0 + r) * t->pitch[l] + x0 * bb) / 4;
        p = data + r * rowbytes;
        for (i = 0; i < rowbytes; i += 4, p += 4)
        {
            /* the bytes in their order, as texture.c's 8-bit rows (WriteRow8) */
            v = ((ULONG) p[0] << 24) | ((ULONG) p[1] << 16) | ((ULONG) p[2] << 8) | (ULONG) p[3];
            if (!c->tex_swap)
                R2_SWAPI(v);
            *dst++ = v;
        }
    }
    if (c->vram_end != NULL)
        c->vram_end(c->env.env);
}

void Core31_CompressedTexImage2D(struct Core *c, ULONG target, LONG level, ULONG internal, LONG w, LONG h,
                                 LONG border, LONG size, const void *data)
{
    struct CoreTex *t;
    ULONG fmt, bb, base, lw, lh, l, stride, rows, total, off, n;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (target != GL_TEXTURE_2D)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if ((fmt = DxtOf(internal, &bb, &base)) == 0)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if (level < 0 || level >= CORE_MAX_LEVELS || border != 0 || w < 1 || h < 1
        || w > CORE_MAX_TEXSIZE || h > CORE_MAX_TEXSIZE || !IsPot((ULONG) w) || !IsPot((ULONG) h))
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    BlockRows((ULONG) w, (ULONG) h, bb, &stride, &rows);
    if (size != (LONG) (((ULONG) w + 3) / 4 * bb * rows))
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    if ((t = BoundTex(c, GL_TEXTURE_2D)) == NULL)
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (t->view != 0 || t->cube)
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (level == 0)
    {
        if (!(t->gpu != 0 && Core31_IsCompressed(t) && t->hwfmt == fmt && t->w == (ULONG) w
              && t->h == (ULONG) h))
        {
            /* the whole chain, as Allocate13 lays one out */
            if (t->gpu != 0)
            {
                Core_TexHazard(c, t);
                Heap_Free(c, t->gpu - c->heap.gpu);
                t->gpu = 0;
                t->bytes = 0;
            }
            total = 0;
            for (l = 0; l < CORE_MAX_LEVELS; l++)
            {
                lw = ((ULONG) w >> l) ? ((ULONG) w >> l) : 1;
                lh = ((ULONG) h >> l) ? ((ULONG) h >> l) : 1;
                BlockRows(lw, lh, bb, &t->pitch[l], &n);
                t->lofs[l] = total;
                total += t->pitch[l] * n;
                if (lw == 1 && lh == 1)
                    break;
            }
            off = Heap_Alloc(c, total, 32);
            if (off == 0xffffffffUL)
            {
                t->levels = 0;
                Core_Error(c, GL_OUT_OF_MEMORY);
                Retake(c, t);
                return;
            }
            t->gpu = c->heap.gpu + off;
            t->bytes = total;
            t->w = (ULONG) w;
            t->h = (ULONG) h;
            t->pot = 1;
            t->lw = Lg2((ULONG) w);
            t->lh = Lg2((ULONG) h);
            t->base = base;
            t->hwfmt = fmt;
            t->cpp = 0;                 /* blocks, not texels: Core31_IsCompressed */
            t->x13 = 1;                 /* tex13.c's from now on (it refuses texel uploads) */
            t->levels = 0;
        }
    }
    else
    {
        /* a level of the chain level 0 set up, of its size */
        lw = (t->w >> level) ? (t->w >> level) : 1;
        lh = (t->h >> level) ? (t->h >> level) : 1;
        if (!Core31_IsCompressed(t) || t->gpu == 0 || t->hwfmt != fmt || lw != (ULONG) w || lh != (ULONG) h)
        {
            Core_Error(c, GL_INVALID_OPERATION);
            return;
        }
    }
    if (data != NULL)
        PutBlocks(c, t, (ULONG) level, 0, 0, rows, ((ULONG) w + 3) / 4 * bb, (const UBYTE *) data, bb);
    t->levels |= 1UL << level;
    Retake(c, t);
}

void Core31_CompressedTexSubImage2D(struct Core *c, ULONG target, LONG level, LONG x, LONG y, LONG w, LONG h,
                                    ULONG format, LONG size, const void *data)
{
    struct CoreTex *t;
    ULONG fmt, bb, base, lw, lh, bw, rows;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (target != GL_TEXTURE_2D)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if ((fmt = DxtOf(format, &bb, &base)) == 0)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    t = BoundTex(c, GL_TEXTURE_2D);
    if (t == NULL || !Core31_IsCompressed(t) || t->hwfmt != fmt || level < 0 || level >= CORE_MAX_LEVELS
        || !(t->levels & (1UL << level)))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    lw = (t->w >> level) ? (t->w >> level) : 1;
    lh = (t->h >> level) ? (t->h >> level) : 1;
    /* whole blocks (S3TC: offsets on 4, sizes on 4 or to the level's edge) */
    if (x < 0 || y < 0 || w < 0 || h < 0 || (ULONG) (x + w) > lw || (ULONG) (y + h) > lh
        || (x & 3) || (y & 3) || ((w & 3) && (ULONG) (x + w) != lw) || ((h & 3) && (ULONG) (y + h) != lh))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    bw = ((ULONG) w + 3) / 4;
    rows = ((ULONG) h + 3) / 4;
    if (size != (LONG) (bw * bb * rows))
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    if (data == NULL || w == 0 || h == 0)
        return;
    PutBlocks(c, t, (ULONG) level, (ULONG) x / 4, (ULONG) y / 4, rows, bw * bb, (const UBYTE *) data, bb);
    Retake(c, t);
}

/* --- M6: 3D textures (slots 269-270) ------------------------------------------------ */

static ULONG Log2Of(ULONG v)
{
    ULONG l;

    l = 0;
    while (v > 1)
    {
        v >>= 1;
        l++;
    }
    return l;
}

void Core31_VolRegs(const struct CoreTex *t, struct R2Tex *r)
{
    ULONG lh;
    ULONG q;

    /* the stack's height is h << log2 depth: TXFORMAT takes h's */
    lh = (t->lh > t->vol_ld) ? t->lh - t->vol_ld : 0;
    r->format = (r->format & ~R_TXFORMAT_HEIGHT_MASK) | (lh << R_TXFORMAT_HEIGHT_SHIFT);
    switch (t->wrap_r)
    {
        case GL_CLAMP:              q = R_CLAMP_LAST; break;    /* GL_CLAMP_TO_EDGE too (tex13.c) */
        case GL_MIRRORED_REPEAT:    q = R_CLAMP_MIRROR; break;
        case GL_CLAMP_TO_BORDER:    q = R_CLAMP_GL; break;
        default:                    q = R_CLAMP_WRAP; break;
    }
    r->format_x = (r->format_x & ~(R_DEPTH_LOG2_MASK | R_VOLUME_FILTER_MASK | R_CLAMP_Q_MASK | R_TEXCOORD_MASK))
                | (t->vol_ld << R_DEPTH_LOG2_SHIFT) | R_TEXCOORD_VOLUME | (q << R_CLAMP_Q_SHIFT)
                | ((t->mag_filter == GL_LINEAR) ? R_VOLUME_FILTER_LINEAR : 0UL);
    if (t->wrap_r == GL_CLAMP_TO_BORDER)
        r->filter |= R_BORDER_MODE_D3D;
    /* level 0 alone: the stack's 2D levels are not the 3D ones */
    r->filter &= ~R_MAX_MIP_LEVEL_MASK;
}

/* The active unit's 3D texture, NULL with the error said */
static struct CoreTex *VolTex(struct Core *c, ULONG target)
{
    struct CoreTex *t;
    ULONG name;

    if (target != GL_TEXTURE_3D)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return NULL;
    }
    name = c->bound_3d[c->active_unit];
    t = (name != 0) ? c->tex[name] : NULL;
    if (t == NULL || !t->vol)
    {
        Core_Error(c, GL_INVALID_OPERATION);    /* name 0: the 2D texture's object here */
        return NULL;
    }
    return t;
}

void Core31_TexImage3D(struct Core *c, ULONG target, LONG level, LONG internal, LONG w, LONG h, LONG d,
                       LONG border, ULONG format, ULONG type, const void *pixels)
{
    struct CoreTex *t;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (target != GL_TEXTURE_3D)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if (level < 0 || level >= CORE_MAX_LEVELS || border != 0 || w < 1 || h < 1 || d < 1
        || w > CORE31_MAX_3D || h > CORE31_MAX_3D || d > CORE31_MAX_3D
        || !IsPot((ULONG) w) || !IsPot((ULONG) h) || !IsPot((ULONG) d))
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    if ((t = VolTex(c, target)) == NULL)
        return;
    if (level > 0)
        return;                         /* level 0 alone (core31.h) */
    Tex13_TexImage2D(c, CORE31_VOL_TARGET, 0, internal, w, h * d, 0, format, type, pixels);
    if (t->gpu != 0 && t->w == (ULONG) w && t->h == (ULONG) (h * d))
        t->vol_ld = Log2Of((ULONG) d);
}

/* Bytes from one row of the client's image to the next (GL 1.2 3.6.4:
 * the row length or the width, aligned when a component is smaller than
 * GL_UNPACK_ALIGNMENT); 0 for a format or type tex13.c would refuse too */
static ULONG SrcRow(struct Core *c, ULONG w, ULONG format, ULONG type)
{
    ULONG n;
    ULONG s;
    ULONG px;
    ULONG row;
    ULONG a;

    switch (format)
    {
        case GL_RGBA: case GL_BGRA:             n = 4; break;
        case GL_RGB:                            n = 3; break;
        case GL_LUMINANCE_ALPHA:                n = 2; break;
        case GL_LUMINANCE: case GL_ALPHA: case GL_INTENSITY: case GL_COLOR_INDEX:
                                                n = 1; break;
        default:                                n = 0; break;
    }
    switch (type)
    {
        case GL_UNSIGNED_BYTE: case GL_BYTE:    s = 1; px = n; break;
        case GL_UNSIGNED_SHORT: case GL_SHORT:  s = 2; px = 2 * n; break;
        case GL_UNSIGNED_INT: case GL_INT: case GL_FLOAT:
                                                s = 4; px = 4 * n; break;
        case GL_UNSIGNED_SHORT_5_6_5: case GL_UNSIGNED_SHORT_4_4_4_4: case GL_UNSIGNED_SHORT_5_5_5_1:
        case GL_UNSIGNED_SHORT_4_4_4_4_REV: case GL_UNSIGNED_SHORT_1_5_5_5_REV:
                                                s = 2; px = 2; break;
        case GL_UNSIGNED_INT_8_8_8_8: case GL_UNSIGNED_INT_8_8_8_8_REV:
                                                s = 4; px = 4; break;
        default:                                s = 0; px = 0; break;
    }
    if (format == MGL_UNSIGNED_SHORT_4_4_4_4 || format == MGL_UNSIGNED_SHORT_5_6_5
        || type == MGL_UNSIGNED_SHORT_4_4_4_4 || type == MGL_UNSIGNED_SHORT_5_6_5)
    {
        s = 2;
        px = 2;
    }
    if (px == 0)
        return 0;
    row = (c->unpack_row != 0 ? c->unpack_row : w) * px;
    a = (c->unpack_align != 0) ? c->unpack_align : 1;
    if (s < a)
        row = (row + a - 1) & ~(a - 1);
    return row;
}

void Core31_TexSubImage3D(struct Core *c, ULONG target, LONG level, LONG x, LONG y, LONG z, LONG w, LONG h,
                          LONG d, ULONG format, ULONG type, const void *pixels)
{
    struct CoreTex *t;
    ULONG H;
    ULONG D;
    ULONG row;
    LONG k;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if ((t = VolTex(c, target)) == NULL)
        return;
    if (level != 0)
        return;                         /* level 0 alone (core31.h) */
    if (t->gpu == 0 || !(t->levels & 1UL))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    D = 1UL << t->vol_ld;
    H = t->h >> t->vol_ld;
    if (x < 0 || y < 0 || z < 0 || w < 0 || h < 0 || d < 0 || (ULONG) (y + h) > H || (ULONG) (z + d) > D)
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    if (w == 0 || h == 0 || d == 0 || pixels == NULL)
        return;
    /* whole slices: one 2D image across them, as the client lays them out */
    if (y == 0 && (ULONG) h == H)
        Tex13_TexSubImage2D(c, CORE31_VOL_TARGET, 0, x, z * (LONG) H, w, h * d, format, type, pixels);
    else
    {
        row = SrcRow(c, (ULONG) w, format, type);
        if (row == 0)
        {
            Core_Error(c, GL_INVALID_ENUM);
            return;
        }
        for (k = 0; k < d; k++)
            Tex13_TexSubImage2D(c, CORE31_VOL_TARGET, 0, x, (z + k) * (LONG) H + y, w, h, format, type,
                                (const UBYTE *) pixels + (ULONG) k * (ULONG) h * row);
    }
    /* the units drawing it send TXOFFSET again: that drops the R200's texel
     * cache, which would show the old slices (GLV31 M6 on Hamiller,
     * 2026-12-12: the slice replaced after a draw read back as before) */
    Retake(c, t);
}

/* --- M10: the accumulation buffer (slots 256-257, with the library) ---------------
 * The R200 has no buffer of more than 8 bits a channel to draw into: the
 * sums live in fast RAM, 16 bits a channel (CORE31_ACC_ONE = 1.0). The
 * library reads the colour buffer (glReadPixels) for GL_LOAD and GL_ACCUM
 * and draws GL_RETURN's colours (glDrawPixels' way); glClear's
 * GL_ACCUM_BUFFER_BIT is here. Every operation keeps to the scissor box
 * when it is on (GL 1.1 4.2.4). */

/* GL: clamped to -1 .. 1 (here, not at the call: SAS/C 6.58 types a
 * conditional of float constants double, Warning 88) */
static WORD AccOf(float f)
{
    if (f > 1.0f)
        f = 1.0f;
    if (f < -1.0f)
        f = -1.0f;
    f *= (float) CORE31_ACC_ONE;
    if (f > 32767.0f)
        return 32767;
    if (f < -32767.0f)
        return -32767;
    return (WORD) (LONG) (f < 0.0f ? f - 0.5f : f + 0.5f);
}

void Core31_ClearAccum(struct Core *c, float r, float g, float b, float a)
{
    struct Core31X *x;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if ((x = X31(c, 1)) == NULL)
        return;
    x->acc_clear[0] = AccOf(r);
    x->acc_clear[1] = AccOf(g);
    x->acc_clear[2] = AccOf(b);
    x->acc_clear[3] = AccOf(a);
}

WORD *Core31_AccumBuf(struct Core *c, ULONG *w, ULONG *h)
{
    struct Core31X *x;
    ULONG bytes;

    if ((x = X31(c, 1)) == NULL)
        return NULL;
    if (x->acc == NULL || x->acc_w != c->target.width || x->acc_h != c->target.height)
    {
        if (x->acc != NULL)
            c->env.free(c->env.env, x->acc, x->acc_w * x->acc_h * 4 * sizeof(WORD));
        x->acc = NULL;
        bytes = c->target.width * c->target.height * 4 * sizeof(WORD);
        x->acc = (WORD *) c->env.alloc(c->env.env, bytes);     /* zeros (MEMF_CLEAR) */
        if (x->acc == NULL)
        {
            x->acc_w = x->acc_h = 0;
            Core_Error(c, GL_OUT_OF_MEMORY);
            return NULL;
        }
        x->acc_w = c->target.width;
        x->acc_h = c->target.height;
    }
    *w = x->acc_w;
    *h = x->acc_h;
    return x->acc;
}

ULONG Core31_AccumArea(struct Core *c, LONG *px, LONG *py, LONG *pw, LONG *ph)
{
    LONG x0, y0, x1, y1;

    x0 = 0;
    y0 = 0;
    x1 = (LONG) c->target.width;
    y1 = (LONG) c->target.height;
    if (c->enables & EN_SCISSOR)
    {
        if (c->sc_x > x0) x0 = c->sc_x;
        if (c->sc_y > y0) y0 = c->sc_y;
        if (c->sc_x + c->sc_w < x1) x1 = c->sc_x + c->sc_w;
        if (c->sc_y + c->sc_h < y1) y1 = c->sc_y + c->sc_h;
    }
    if (x1 <= x0 || y1 <= y0)
        return 0;
    *px = x0;
    *py = y0;
    *pw = x1 - x0;
    *ph = y1 - y0;
    return 1;
}

void Core31_AccumClear(struct Core *c)
{
    struct Core31X *x;
    WORD *a, *row;
    ULONG w, h;
    LONG ax, ay, aw, ah, i, j;

    if ((x = X31(c, 0)) == NULL || x->fbo_on)
        return;                     /* (no accumulation buffer in an FBO) */
    if ((a = Core31_AccumBuf(c, &w, &h)) == NULL || !Core31_AccumArea(c, &ax, &ay, &aw, &ah))
        return;
    for (j = 0; j < ah; j++)
    {
        row = a + ((ULONG) (ay + j) * w + (ULONG) ax) * 4;
        for (i = 0; i < aw; i++)
        {
            row[4 * i] = x->acc_clear[0];
            row[4 * i + 1] = x->acc_clear[1];
            row[4 * i + 2] = x->acc_clear[2];
            row[4 * i + 3] = x->acc_clear[3];
        }
    }
}
