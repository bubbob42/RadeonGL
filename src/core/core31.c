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
        if (c->bound[u] == t->name || c->bound_2d[u] == t->name || c->bound_cube[u] == t->name)
        {
            DIRTY_UNIT(c, u);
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
