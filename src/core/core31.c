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
#include "sprite.h"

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
    ULONG z24_due;                  /* the defaults came under a program: Core31_ProgPre sends all */
    ULONG post_active;              /* Core31_Active at the last Post: its 1 -> 0 tells the table */
    /* M8: a framebuffer object's target */
    ULONG fbo_on, fbo_tex, fbo_level;
    ULONG fbo_zoff, fbo_zpitch;     /* its Z16 depth in the heap */
    ULONG fbo_zown, fbo_zbytes;     /* ... ours (no depth attached: its test off) */
    struct CoreTarget fbo_last;     /* the target we set */
    struct CoreTarget win;          /* the window's, to come back to */
    ULONG stip_up;                  /* the stipple's rows went out upright (an FBO's) */
    ULONG stip_rx, stip_ry;         /* ... for a window of so many pixels a program's (supersampling) */
    /* M10: the accumulation buffer */
    WORD *acc;
    ULONG acc_w, acc_h;
    WORD acc_clear[4];
    /* M9: vertex blending and the matrix palette (made at its first call) */
    struct Core31Vb *vb;
    /* 2026-12-26: point sprites, a vertex program's point size (sprite.c) */
    struct CoreSprite sp;
};

static struct Core31X *x31_list = NULL;
ULONG core31_tab_used = 0;                 /* (core31.h) */
void (*core31_tex_r)(struct Core *c) = NULL;    /* (core31.h) */

void Core31_TexR(struct Core *c)
{
    if (core31_tex_r != NULL)
        core31_tex_r(c);
}

/* M9 (at the end) */
struct Core31Vb;
static void VbFree(struct Core *c, struct Core31X *x);
static void VbHome(struct Core *c, struct Core31X *x, ULONG in);
static ULONG VbEnable(struct Core *c, ULONG cap, ULONG on, ULONG query, ULONG *was);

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
    x->z24_due = 0;
    x->post_active = 1;
    x->fbo_on = 0;
    x->fbo_tex = x->fbo_level = 0;
    x->fbo_zoff = 0xffffffffUL;
    x->fbo_zpitch = x->fbo_zown = x->fbo_zbytes = 0;
    x->stip_up = 0;
    x->stip_rx = x->stip_ry = 1;
    x->acc = NULL;
    x->acc_w = x->acc_h = 0;
    x->acc_clear[0] = x->acc_clear[1] = x->acc_clear[2] = x->acc_clear[3] = 0;
    x->vb = NULL;
    x->sp.on = x->sp.replace = x->sp.vpsize = x->sp.twice = x->sp.flat = 0;
    x->sp.sent = R_PS_SE_SEL_STATE | R_PS_MULT_CONST;   /* fog.c's, without a record */
    x->next = x31_list;
    x31_list = x;
    core31_tab_used = 1;                    /* rgltable.c asks V31_Want from now on */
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
    c->comb_x &= ~COMB_X_Z24;       /* the narrow validate again */
    if (x->fbo_zown)
        Heap_Free(c, x->fbo_zoff);
    if (x->acc != NULL)
        c->env.free(c->env.env, x->acc, x->acc_w * x->acc_h * 4 * sizeof(WORD));
    VbFree(c, x);
    c->env.free(c->env.env, x, sizeof(*x));
}

static ULONG ActiveOf(struct Core *c, const struct Core31X *x)
{
    /* the logic op and the stipple only while on, or until the draw that
     * takes their registers back (2026-12-13: their caps' glEnable is
     * watched in rgl31.c, which tells the table) */
    return ((x->logic_used && ((c->enables & EN_LOGIC_OP) || x->rop_sent))
            || (x->stip_used && ((c->enables & EN_POLY_STIPPLE) || x->stip_en_sent))
            || x->ucp_on || x->fbo_on || ((x->sp.on || x->sp.vpsize) && Sprite_Active(c))
            || (x->vb != NULL && Core31_VbSelected(c))) ? 1UL : 0UL;
}

ULONG Core31_Active(struct Core *c)
{
    const struct Core31X *x;

    x = X31(c, 0);
    return (x != NULL && ActiveOf(c, x)) ? 1UL : 0UL;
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
    ULONG was;

    if (VbEnable(c, cap, on, 0, &was))
        return 1;                           /* M9's (below) */
    if (Sprite_Enable(c, cap, on))
        return 1;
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

    if (VbEnable(c, cap, 0, 1, on))
        return 1;                           /* M9's (below) */
    if (Sprite_IsEnabled(c, cap, on))
        return 1;
    if (!(cap >= GL_CLIP_PLANE0 && cap <= GL_CLIP_PLANE5))
        return 0;
    x = X31(c, 0);
    *on = (x != NULL) ? ((x->ucp_on >> (cap - GL_CLIP_PLANE0)) & 1UL) : 0UL;
    return 1;
}

struct CoreSprite *Core31_Sprite(struct Core *c, ULONG make)
{
    struct Core31X *x;

    x = X31(c, make);
    return (x != NULL) ? &x->sp : NULL;
}

/* RE_CNTL as the last draw that was no sprite needed it (sprite.c) */
ULONG Core31_ReCntl(struct Core *c)
{
    const struct Core31X *x;
    ULONG v;

    x = X31(c, 0);
    v = R_PERSPECTIVE_ENABLE | R_SCISSOR_ENABLE;
    if (c->hw_stq_d3d != 0xffffffffUL)
        v |= c->hw_stq_d3d;
    if (x != NULL && x->stip_used && x->stip_en_sent)
        v |= R31_STIPPLE_ENABLE;
    return v;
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

/* --- The pixel store aside, for an image of the library's own (core31.h) --------- */

static ULONG *StoreField(struct Core *c, ULONG i)
{
    switch (i)
    {
        case 0:     return &c->pack_align;
        case 1:     return &c->pack_row;
        case 2:     return &c->pack_skip_px;
        case 3:     return &c->pack_skip_rows;
        case 4:     return &c->pack_swap;
        case 5:     return &c->pack_lsb;
        case 6:     return &c->unpack_align;
        case 7:     return &c->unpack_row;
        case 8:     return &c->unpack_skip_px;
        case 9:     return &c->unpack_skip_rows;
        case 10:    return &c->unpack_swap;
        case 11:    return &c->unpack_lsb;
    }
    return &c->unpack_plain;            /* (0 with alignment 1: compat.c PlainState) */
}

void Core31_StorePlain(struct Core *c, struct CoreStore *s)
{
    ULONG *f;
    ULONG i;

    for (i = 0; i < 13; i++)
    {
        f = StoreField(c, i);
        s->v[i] = *f;
        *f = (i == 0 || i == 6) ? 1UL : 0UL;
    }
}

void Core31_StoreBack(struct Core *c, const struct CoreStore *s)
{
    ULONG i;

    for (i = 0; i < 13; i++)
        *StoreField(c, i) = s->v[i];
}

UBYTE *Core31_Rows(struct Core *c, ULONG w, ULONG h, ULONG bpp, ULONG s, ULONG pad, const void *pixels,
                   ULONG *size)
{
    const UBYTE *in;
    const UBYTE *p;
    UBYTE *out;
    UBYTE *o;
    ULONG stride;
    ULONG row;
    ULONG a;
    ULONG i;
    ULONG k;

    if (w > 0x0fffffffUL)
        return NULL;
    /* GL 1.1 3.6.3: rows aligned when an element is smaller than that */
    stride = (c->unpack_row ? c->unpack_row : w) * bpp;
    a = c->unpack_align;
    if (s < a)
        stride = (stride + a - 1) & ~(a - 1);
    row = (w * bpp + pad - 1) & ~(pad - 1);
    if (h > 0x7fffffffUL / row)
        return NULL;
    *size = row * h;
    if ((out = (UBYTE *) c->env.alloc(c->env.env, *size)) == NULL)
        return NULL;
    in = (const UBYTE *) pixels + c->unpack_skip_rows * stride + c->unpack_skip_px * bpp;
    for (o = out; h != 0; h--, in += stride, o += row)
        if (c->unpack_swap && s > 1)
        {
            for (i = 0, p = in; i < w * bpp; i += s, p += s)
                for (k = 0; k < s; k++)
                    o[i + k] = p[s - 1 - k];
        }
        else
            for (i = 0; i < w * bpp; i++)
                o[i] = in[i];
    return out;
}

const UBYTE *Core31_BitRows(const UBYTE *p, ULONG w, ULONG align, ULONG row, ULONG skip_px, ULONG skip_rows,
                            ULONG *stride, ULONG *bit)
{
    *stride = (((row != 0 ? row : w) + 7) / 8 + align - 1) & ~(align - 1);
    *bit = skip_px & 7;
    return p + skip_rows * *stride + skip_px / 8;
}

/* gluBuild2DMipmaps. The levels compat.c makes have rows as texture.c reads
 * them; the program's unpack state is for its image alone. Up to 0.76 tex13.c,
 * which stores GL_RGB5_A1 and more, read the levels through it too. */
LONG Core_Build2DMipmaps(struct Core *c, ULONG target, LONG internal, LONG w, LONG h,
                         ULONG format, ULONG type, const void *data)
{
    UBYTE *rows;
    ULONG size;
    LONG e;

    /* compat.c lays out no image larger than a texture can be, and read one
     * as GL's default has it, whatever the program had set (up to 0.76) */
    rows = NULL;
    size = 0;
    if ((w > CORE_MAX_TEXSIZE || h > CORE_MAX_TEXSIZE) && w > 0 && h > 0 && !c->unpack_plain
        && target == GL_TEXTURE_2D && type == GL_UNSIGNED_BYTE && Comps(format) != 0 && data != NULL)
    {
        if ((rows = Core31_Rows(c, (ULONG) w, (ULONG) h, Comps(format), 1, 4, data, &size)) == NULL)
            return 100902L;                 /* GLU_OUT_OF_MEMORY */
        data = rows;
    }
    c->unpack_done = 1;
    e = Core_Build2DMipmapsBase(c, target, internal, w, h, format, type, data);
    c->unpack_done = 0;
    if (rows != NULL)
        c->env.free(c->env.env, rows, size);
    return e;
}

/* glPolygonStipple's 32 x 32 bits as the unpack state lays them out (up to
 * 0.76 as GL's default does, whatever was set): by default four bytes a row
 * from the bottom row up, the leftmost pixel in a byte's MSB */
void Core31_PolygonStipple(struct Core *c, const UBYTE *mask)
{
    struct Core31X *x;
    const UBYTE *p;
    ULONG stride;
    ULONG bit;
    ULONG r;
    ULONG k;
    ULONG v;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (mask == NULL || (x = X31(c, 1)) == NULL)
        return;
    p = Core31_BitRows(mask, 32, c->unpack_align, c->unpack_row, c->unpack_skip_px, c->unpack_skip_rows,
                       &stride, &bit);
    for (r = 0; r < 32; r++, p += stride)
        if (bit == 0 && c->unpack_lsb == 0)
            x->stip[r] = ((ULONG) p[0] << 24) | ((ULONG) p[1] << 16) | ((ULONG) p[2] << 8) | p[3];
        else
        {
            for (k = v = 0; k < 32; k++)
                v = (v << 1) | CORE31_BIT(p, bit + k, c->unpack_lsb);
            x->stip[r] = v;
        }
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
    UBYTE *p;
    ULONG stride;
    ULONG bit;
    ULONG r;
    ULONG k;
    ULONG v;
    ULONG m;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (mask == NULL)
        return;
    x = X31(c, 0);
    p = mask + (Core31_BitRows(mask, 32, c->pack_align, c->pack_row, c->pack_skip_px, c->pack_skip_rows,
                               &stride, &bit) - mask);
    for (r = 0; r < 32; r++, p += stride)
    {
        v = (x != NULL) ? x->stip[r] : 0xffffffffUL;
        for (k = bit; k < bit + 32; k++, v <<= 1)       /* the program's other bits stay */
        {
            m = c->pack_lsb ? 1UL << (k & 7) : 0x80UL >> (k & 7);
            if ((LONG) v < 0)
                p[k >> 3] = (UBYTE) (p[k >> 3] | m);
            else
                p[k >> 3] = (UBYTE) (p[k >> 3] & ~m);
        }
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
 * the other way round for the setup engine -- so texture row 0 is GL's y 0.
 * The TCL culls ahead of the viewport, and its front face (two-sided
 * lighting's as well) is GL's own as in the window: up to 0.76 it was turned
 * over, too, and with one face culled nothing was left (GLV31 on the card,
 * 2026-12-27). The card's rebase writes its own addresses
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

/* A vertex program's last draw may still run when the target changes: the
 * TCL state flushed ahead of the defaults, whose SE_VAP_CNTL comes without
 * the program's bit (as VProg_Quiet does before a clear: MEASURED 2026-12-24,
 * without it the CP stopped in 17 runs of 17). The caller has the room; never
 * into a glBegin's open packet. A program switched off before has flushed
 * already (VProg_Update). */
#define TCL_DONE_DW 2
static void TclDone(struct Core *c)
{
    if (c->vp != NULL && c->vp->active && !IN_BEGIN(c))
        (void) R2E_Reg(c->cs, R_SE_TCL_STATE_FLUSH, 0);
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
    {
        TclDone(c);
        Core_Retarget(c, &ft);
    }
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

/* What a draw into an FBO may need in the command stream after Core31_Prep's
 * CORE_ROOM: the flush ahead of a new target (TclDone), a program's
 * preparation (vprog.c VProg_Prepare: the state, its code and parameters),
 * then everything VProg_Prepare asks for at the draw itself -- twice the
 * state, the program (a large one, vplarge.c), the vertices of a glBegin at
 * their widest (coord4.c Tex13_Dw: 31 dwords with a q on every unit) */
#define FBO_ROOM (TCL_DONE_DW + VPL_SEND_MAX + VPL_ROOM + 2 + CORE_SPLIT_VD_MAX * (CORE_IMMD_VERTS + 1))
typedef char FboRoomLarge[(CORE_STATE_MAX + FBO_ROOM >= TCL_DONE_DW + CORE_STATE_MAX + VPL_SEND_MAX
                           + VPL_ROOM + 2 + 31 * (CORE_IMMD_VERTS + 1)) ? 1 : -1];

/* After the validate: the viewport, scissor and front face upright (under a
 * program, the dirty bits they answer cleared instead of a validate ahead;
 * with the defaults due: FboProg). Core31_Prep asked for the room. */
static void FboRegs(struct Core *c, struct Core31X *x, ULONG vp)
{
    struct R2Cs *cs;
    ULONG v[6];
    float f[6];
    ULONG i;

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
    Core_CoordFit(f + 2, c->target.height);     /* a 2048-row FBO (clrfinal.c) */
    for (i = 0; i < 6; i++)
        v[i] = R2Cs_FloatBits(f[i]);
    (void) R2E_Regs(cs, R_SE_VPORT_XSCALE, 6, v);
    FboScissor(c);
    (void) R2E_Reg(cs, R_SE_CNTL, SeCntl(c) ^ R_FFACE_CULL_CCW);
    (void) R2E_Reg(cs, R_SE_TCL_UCP_VERT_BLEND_CTL, Ucp(c) | (x->ucp_on << 2));
    if (x->fbo_zown)
        (void) R2E_Reg(cs, R_RB3D_CNTL, Rb3d(c));       /* no depth test without depth */
    if (vp)
        c->dirty &= ~(D_TARGET | D_VIEWPORT | D_SCISSOR | D_SECNTL | (x->fbo_zown ? D_RB3D : 0UL));
}

/* A vertex program's or fragment shader's draw with the defaults due (a
 * bind, a present, a rebase: D_INIT). Nothing can go out ahead of its
 * validate then -- the defaults would overwrite it -- and nothing from
 * inside it (Core31_Validate24's note), so until 0.76 that draw went as the
 * window's do: upside down in the texture (GLYuv on the card, 2026-12-26).
 * The program's own preparation here instead of at the draw, which finds
 * nothing left to do, with the client's values the other way round: the
 * validate turns them over once more, for the window, and what it sends is
 * upright -- FboRegs' values, in the order of every program draw. The front
 * face is the setup engine's alone to turn over: the validate makes both
 * registers' bits of front_face, GL_CW sets neither, and the one that is due
 * comes in with x_ucp or x_se. Refused
 * (not valid), it sends nothing, and the error is the draw's own call's
 * (glDrawPixels and glGenerateMipmapEXT make none, as before). */
static void FboProg(struct Core *c, struct Core31X *x)
{
    LONG vp_y, vp_h, sc_y;
    ULONG front, enables, error;

    vp_y = c->vp_y;
    vp_h = c->vp_h;
    sc_y = c->sc_y;
    front = c->front_face;
    enables = c->enables;
    error = c->error;
    c->vp_y = (LONG) c->target.height - vp_y;
    c->vp_h = -vp_h;
    c->sc_y = (LONG) c->target.height - sc_y - c->sc_h;
    c->front_face = GL_CW;
    if (front == GL_CCW)
        c->x_ucp |= R_CULL_FRONT_IS_CCW;
    else
        c->x_se |= R_FFACE_CULL_CCW;
    if (x->fbo_zown)
        c->enables &= ~EN_DEPTH_TEST;           /* no depth test without depth */
    (void) VProg_Prepare(c);
    c->x_ucp &= ~R_CULL_FRONT_IS_CCW;
    c->x_se &= ~R_FFACE_CULL_CCW;
    c->vp_y = vp_y;
    c->vp_h = vp_h;
    c->sc_y = sc_y;
    c->front_face = front;
    c->enables = enables;
    c->error = error;
}

void (*core31_units)(struct Core *c, ULONG *rx, ULONG *ry) = NULL;

static void WinUnits(struct Core *c, ULONG *rx, ULONG *ry)
{
    *rx = 1;
    *ry = 1;
    if (core31_units != NULL)
        core31_units(c, rx, ry);
}

/* The stipple's 32 rows for a window whose pixels are 1 x 2 or 2 x 2 of the
 * target's (rows[0] at the bottom). The card's pattern is 32 x 32 of the
 * target's pixels: a program's bit fits into it as two only where the
 * pattern comes again after 16 -- checkerboards, screen-door patterns, lines
 * do. In a direction in which one does not, it stays as it was up to 0.76:
 * half the size. */
static void StipRows(const struct Core31X *x, ULONG rx, ULONG ry, ULONG *rows)
{
    ULONG i, k, v, out;

    if (ry == 2)
        for (k = 0; k < 16; k++)
            if (x->stip[k] != x->stip[k + 16])
                ry = 1;
    if (rx == 2)
        for (k = 0; k < 32; k++)
            if ((x->stip[k] >> 16) != (x->stip[k] & 0xffffUL))
                rx = 1;
    for (k = 0; k < 32; k++)
    {
        v = x->stip[ry == 2 ? k / 2 : k];
        if (rx == 2)
        {
            out = 0;
            for (i = 0; i < 16; i++)
                out |= ((v >> (15 - i)) & 1UL) * (3UL << (30 - 2 * i));
            v = out;
        }
        rows[k] = v;
    }
}

/* Viewport, scissor box, line width and point size are kept in the target's
 * pixels: from ox x oy of them a program's pixel to nx x ny (1 or 2 each, the
 * division exact: they came in multiplied). The widths count both ways or
 * not at all: doubled with 2 x 2 only (rglss.c Wide). */
void Core31_Rescale(struct Core *c, ULONG ox, ULONG oy, ULONG nx, ULONG ny)
{
    float f;

    if (ox == nx && oy == ny)
        return;
    c->vp_x = c->vp_x / (LONG) ox * (LONG) nx;
    c->vp_w = c->vp_w / (LONG) ox * (LONG) nx;
    c->vp_y = c->vp_y / (LONG) oy * (LONG) ny;
    c->vp_h = c->vp_h / (LONG) oy * (LONG) ny;
    c->sc_x = c->sc_x / (LONG) ox * (LONG) nx;
    c->sc_w = c->sc_w / (LONG) ox * (LONG) nx;
    c->sc_y = c->sc_y / (LONG) oy * (LONG) ny;
    c->sc_h = c->sc_h / (LONG) oy * (LONG) ny;
    f = ((nx == ny) ? (float) nx : 1.0f) / ((ox == oy) ? (float) ox : 1.0f);
    if (f != 1.0f)
    {
        c->point_size *= f;
        c->line_width *= f;
        if (c->line_width > 64.0f)
            c->line_width = 64.0f;          /* U6.4 (fog.c Core_LineWidth) */
        c->wide_line = (c->line_width > 1.0f) ? 1UL : 0UL;
        Core_Extras(c);
    }
    c->dirty |= D_VIEWPORT | D_SCISSOR | D_POINTSIZE | D_FOG | D_SECNTL;
}

/* The target changes between the window and a framebuffer object, whose
 * pixels are the program's own. Up to 0.76 the window's factors stayed: a
 * glViewport of the whole texture, before or after the bind, covered twice
 * its size. */
static void FboUnits(struct Core *c, ULONG on)
{
    ULONG rx, ry;

    WinUnits(c, &rx, &ry);
    if (on)
        Core31_Rescale(c, rx, ry, 1, 1);
    else
        Core31_Rescale(c, 1, 1, rx, ry);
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
    if (!IN_BEGIN(c))
        CORE_ROOM(c, TCL_DONE_DW);  /* (TclDone's, first: a rebase in it moves the window's target) */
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
    FboUnits(c, 1);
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
    CORE_ROOM(c, 8);                /* (first: a rebase in it moves the window's target) */
    FboCapture(c, x);
    /* what was drawn into the texture out of the destination cache before
     * anything samples it (the present's flush, frame.c), and the units
     * drawing it take TXOFFSET again (the texel cache, Retake) */
    cs = c->cs;
    (void) R2E_Reg(cs, R_RB3D_DSTCACHE_CTLSTAT, R_RB3D_DC_FLUSH_ALL);
    (void) R2E_Reg(cs, R_WAIT_UNTIL, R_WAIT_3D_IDLECLEAN);
    TclDone(c);
    t = c->tex[x->fbo_tex];
    if (t != NULL)
    {
        Retake(c, t);
        t->use_epoch = c->epoch;        /* an upload into it waits for the GPU (Core_TexHazard) */
    }
    if (x->fbo_zown)
    {
        Heap_Free(c, x->fbo_zoff);
        c->ug_busy = c->epoch;      /* the GPU may still write it (ucgrow.c) */
    }
    x->fbo_zown = 0;
    x->fbo_zoff = 0xffffffffUL;
    x->fbo_on = 0;
    FboUnits(c, 0);
    Core_Retarget(c, &x->win);
    Tell(c);                            /* the X31 group off again (Core31_Active) */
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

    if (!core31_tab_used)
        return;                     /* (no record yet: glClear's own way) */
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
    return (x->z24 && !x->fbo_on && (c->enables & EN_STENCIL)) ? 1UL : 0UL;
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
        c->ug_busy = c->epoch;          /* (as Core31_FboOff) */
        off = Heap_Alloc(c, bytes, 4096);
        if (off == 0xffffffffUL)
        {
            /* no room for the new size: no stencil from here on, the card's
             * Z16 buffer again (GL_OUT_OF_MEMORY said) */
            x->z24 = 0;
            c->comb_x &= ~COMB_X_Z24;   /* the narrow validate again */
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

/* 2026-12-13 (0.71): the Z24S8 registers from the validate itself (its wide
 * copy, hwvalid.h, while comb_x has COMB_X_Z24), for every draw: 0.70 sent
 * them around the draws of rgltable.c's X31 hooks alone, so a display
 * list's draws and GLU's quadrics validated with the 16-bit depth format
 * against the 32-bit buffer -- striped depth (GLBench's scenes after
 * fill.stencil) -- and without stencil, and every later draw went through
 * the hooks. Here: the target at the buffer (again after a rebase or a
 * resize, which put the card's Z16 buffer back), then of the blocks due
 * RB3D_ZSTENCILCNTL in 24 bits with STENCILREFMASK, SE_ZBIAS in 24-bit
 * steps and, while stencil is on, RB3D_CNTL with STENCIL_ENABLE; what it
 * sent leaves d. An FBO bound: its own Z16 buffer, the validate's way.
 * Under a vertex program or fragment shader they go out ahead of its
 * validate instead (Core31_ProgPre, from VProg_Prepare): sent from inside
 * it -- any one of them, ZSTENCILCNTL or STENCILREFMASK alone too -- the
 * R200 stopped (GLBench shader.vp.light1 after the fill tests: 3 CP resets
 * a run; MEASURED 2026-12-13, run072-074), as 0.70's order never did. */
static ULONG z24_pre;               /* Core31_ProgPre's call */

ULONG Core31_Validate24(struct Core *c, ULONG d)
{
    struct Core31X *x;

    x = X31(c, 0);
    if (x == NULL || !x->z24)
    {
        c->comb_x &= ~COMB_X_Z24;           /* no buffer: the narrow copy from now on */
        return d;
    }
    if (x->fbo_on || (!z24_pre && VProg_Enabled(c)) || !Repoint(c, x))
        return d;
    d |= c->dirty & D_TARGET;               /* (Repoint's: the target moved to the buffer) */
    if (d & D_TARGET)
        d |= D_ZSTENCIL | D_RB3D | D_ZBIAS; /* the depth format follows the buffer */
    if (d & D_ZSTENCIL)
    {
        (void) R2E_Reg(c->cs, R_RB3D_ZSTENCILCNTL, Zst(c, x, R_DEPTH_FORMAT_24BIT_INT_Z));
        (void) R2E_Reg(c->cs, R_RB3D_STENCILREFMASK, (x->st_ref > 255 ? 255UL : x->st_ref)
                                                     | (x->st_vmask << R_STENCIL_MASK_SHIFT)
                                                     | (x->st_wmask << R_STENCIL_WRITEMASK_SHIFT));
        d &= ~D_ZSTENCIL;
    }
    if (d & D_ZBIAS)
    {
        Zbias(c, 16777215.0f);
        d &= ~D_ZBIAS;
    }
    if ((d & D_RB3D) && StencilOn(c, x))
    {
        (void) R2E_Reg(c->cs, R_RB3D_CNTL, Rb3d(c) | R_STENCIL_ENABLE);
        if (c->blend_x)
            d |= D_BLEND;                   /* as the validate: blending's registers follow RB3D_CNTL */
        d &= ~D_RB3D;
    }
    return d;
}

/* Before a program's validate (VProg_Prepare): the registers, the blocks
 * they answer taken off. With the defaults due (D_INIT: a rebase) nothing
 * yet -- they would overwrite it, and the validate sends the target the
 * rebase gave with the Z16 values that go with it -- but all at the next
 * program draw. An FBO has its own Z16: nothing for it, and no RB3D_CNTL
 * behind FboRegs' or FboProg's. */
void Core31_ProgPre(struct Core *c)
{
    struct Core31X *x;

    x = X31(c, 0);
    if (x == NULL || x->fbo_on)
        return;
    if (c->dirty & D_INIT)
    {
        x->z24_due = 1;
        return;
    }
    if (x->z24_due)
    {
        c->dirty |= D_ZSTENCIL | D_RB3D | D_ZBIAS;
        x->z24_due = 0;
    }
    CORE_ROOM(c, 16);
    z24_pre = 1;
    c->dirty = Core31_Validate24(c, c->dirty);
    z24_pre = 0;
}

/* After the draw */
void Core31_Post(struct Core *c)
{
    struct Core31X *x;
    ULONG v;

    x = X31(c, 0);
    if (x == NULL)
        return;
    VbHome(c, x, 0);                        /* M9: the selected matrix's stack back */
    v = Core31_Active(c);
    if (!v && x->post_active)
        Tell(c);                            /* 2026-12-13: nothing of ours on: the table drops X31 */
    x->post_active = v;
}

/* glEnable / glDisable (GL_STENCIL_TEST), from lib/rglsmooth.c: state.c
 * keeps the cap without a word (Core_Enable is hot code), so its blocks
 * here */
void Core31_StencilCap(struct Core *c)
{
    c->dirty |= D_ZSTENCIL | D_RB3D;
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
    c->dirty |= D_ZSTENCIL;             /* STENCILREFMASK and the ops (Core31_Validate24) */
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
    c->comb_x |= COMB_X_Z24;            /* every validate sends the buffer's registers */
    c->dirty |= D_TARGET | D_ZSTENCIL | D_RB3D | D_ZBIAS;
    return GL_NO_ERROR;
}

ULONG Core31_Z24On(struct Core *c)
{
    struct Core31X *x;

    if (!core31_tab_used)
        return 0;                   /* (no record yet: glClear's own way) */
    x = X31(c, 0);
    if (x != NULL && x->fbo_on)
    {
        CORE_ROOM(c, CORE_DRAW_DW); /* (Core_Clear's: a rebase in it would take the target back) */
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
    ULONG i, j, k, rx, ry;
    ULONG vals[4], rows[32];
    float inv[16], p[4];

    if (IN_BEGIN(c))
        return R2_OK;                       /* (a glBegin inside glBegin: nothing into the open packet) */
    x = X31(c, 0);
    if (x != NULL)
        VbHome(c, x, 1);                    /* M9: the modelview's own stack for the draw */
    if (x != NULL && x->fbo_on)
    {
        /* M8: the target at the FBO's texture (again after a rebase), the
         * validate, then the registers an upright target needs. The room for
         * them, and for what the draw's own calls ask for again behind them,
         * first: a flush can drop the frame (a rebase: the target is the
         * window's then) or, with a second GL context, forget the state */
        CORE_ROOM(c, FBO_ROOM);
        if (!FboRepoint(c, x))
            return R2_OK;
        if (VProg_Enabled(c) && (c->dirty & D_INIT))
            FboProg(c, x);
        else
        {
            e = VProg_Enabled(c) ? R2_OK : Core_Validate(c);
            if (e != R2_OK)
                return e;
            FboRegs(c, x, VProg_Enabled(c));
        }
    }
    /* nothing of M3's in use (the X31 group can be on for M1b's palettes
     * alone): no early validate -- the draw validates as always. A vertex
     * program or fragment shader runs its own preparation inside the draw
     * (vprog.c, VAP_CNTL with the TCL flush before it): validating the
     * fixed-function state ahead of it stopped the card (GLBench
     * shader.vp.matrix after the palette tests, 2026-12-12: CP reset). */
    if (x == NULL || VProg_Enabled(c)
        || !((x->logic_used && ((c->enables & EN_LOGIC_OP) || x->rop_sent))
             || (x->stip_used && ((c->enables & EN_POLY_STIPPLE) || x->stip_en_sent)) || x->ucp_on))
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
        rx = ry = 1;
        if (!x->fbo_on)
            WinUnits(c, &rx, &ry);
        if (!x->stip_sent || x->stip_gen != c->rebase_gen || x->stip_h != c->target.height
            || x->stip_up != x->fbo_on || x->stip_rx != rx || x->stip_ry != ry)
        {
            /* the card's row k is the screen's line k from the top: GL's
             * pattern is window-aligned from the bottom, so line k takes
             * row (height - 1 - k) mod 32 -- in an FBO (drawn upright)
             * row k mod 32 */
            StipRows(x, rx, ry, rows);
            (void) R2E_Reg(c->cs, R31_RE_STIPPLE_ADDR, 0);
            for (k = 0; k < 32; k++)
                (void) R2E_Reg(c->cs, R31_RE_STIPPLE_DATA,
                               rows[(x->fbo_on ? k : c->target.height - 1 - k) & 31UL]);
            x->stip_up = x->fbo_on;
            x->stip_rx = rx;
            x->stip_ry = ry;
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
        (void) R2E_Reg(c->cs, R_SE_TCL_UCP_VERT_BLEND_CTL, Ucp(c) | (x->ucp_on << 2));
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
            off = Core_TexAlloc(c, total, 32);      /* the upload cache gives way */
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
        case GL_RGB: case GL_BGR:               n = 3; break;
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
        case GL_UNSIGNED_SHORT_5_6_5_REV:
                                                s = 2; px = 2; break;
        case GL_UNSIGNED_BYTE_3_3_2: case GL_UNSIGNED_BYTE_2_3_3_REV:
                                                s = 1; px = 1; break;
        case GL_UNSIGNED_INT_8_8_8_8: case GL_UNSIGNED_INT_8_8_8_8_REV:
        case GL_UNSIGNED_INT_10_10_10_2: case GL_UNSIGNED_INT_2_10_10_10_REV:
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
    ULONG bytes, W, H;

    if ((x = X31(c, 1)) == NULL)
        return NULL;
    WinUnits(c, &W, &H);
    W = c->target.width / W;                /* the program's pixels, supersampled or not */
    H = c->target.height / H;
    if (x->acc == NULL || x->acc_w != W || x->acc_h != H)
    {
        if (x->acc != NULL)
            c->env.free(c->env.env, x->acc, x->acc_w * x->acc_h * 4 * sizeof(WORD));
        x->acc = NULL;
        bytes = W * H * 4 * sizeof(WORD);
        x->acc = (WORD *) c->env.alloc(c->env.env, bytes);     /* zeros (MEMF_CLEAR) */
        if (x->acc == NULL)
        {
            x->acc_w = x->acc_h = 0;
            Core_Error(c, GL_OUT_OF_MEMORY);
            return NULL;
        }
        x->acc_w = W;
        x->acc_h = H;
    }
    *w = x->acc_w;
    *h = x->acc_h;
    return x->acc;
}

ULONG Core31_AccumArea(struct Core *c, LONG *px, LONG *py, LONG *pw, LONG *ph)
{
    LONG x0, y0, x1, y1;
    ULONG rx, ry;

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
    WinUnits(c, &rx, &ry);                  /* the buffer's: the program's (whole: x0 >= 0, */
    *px = x0 / (LONG) rx;                   /* the scissor box came in doubled) */
    *py = y0 / (LONG) ry;
    *pw = (x1 - x0) / (LONG) rx;
    *ph = (y1 - y0) / (LONG) ry;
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

/* --- M9: vertex blending and the matrix palette (slots 237-251) -------------------
 * GL_ARB_vertex_blend through the R200's own TCL, as ATI's R200 driver
 * programs it (fglrx 8.28.8; radeon-ref/ATI-VERTEX-BLEND-2026-12-12.md):
 * SE_TCL_UCP_VERT_BLEND_CTL's position and normal blend (bits 16, 17),
 * blending in eye space (23: each unit's MV and IT, then the projection at
 * vector 0xb8), bit 24 with two units; the weights in each vertex after
 * x, y, z (SE_VTX_FMT_0's WEIGHT_COUNT); each unit's MV, IT and MVP at the
 * matrix indices MATRIX_SEL_0..2 name. RadeonGL's own indices stay (MV 0,
 * IMV 1, MVP 2, the texture matrices 3-8): unit 1 at 9-11 (vectors
 * 0xa4-0xaf), units 2 and 3 at 12-17 (an index from 12 on is vector
 * 4 (i - 12), 0x00-0x17: ATI's own layout depends on the same wrap). All n
 * weights go into the vertex: GL_WEIGHT_SUM_UNITY_ARB's last one is
 * computed at glWeight*, not by the card's bit 22.
 * GL_ARB_matrix_palette: no R200 driver ever drove the card's per-vertex
 * matrix select, so the palette blends on the CPU: each vertex's position
 * and normal into eye space, drawn with the identity as modelview.
 * Both draw through a collector: the core packs each vertex (vertex.c's
 * Emit, every layout it has) into fast RAM instead of a packet, and
 * Core31_VbEnd writes the packets, the weights put in (or the vertices
 * blended). MODELVIEW1..3 and the palette's matrices: glMatrixMode swaps
 * the one selected into the core's modelview stack, so every matrix call
 * works on it; a draw meanwhile gets the modelview's own back
 * (Core31_Prep, Core31_Post).
 * RadeonGLBlendProbe (Core31_VbProbe, the library reads it): bit 0 blends
 * in clip space (bit 23 clear: each unit's MVP only), 1 sets bit 24 never,
 * 2 sets it always, 3 blends on the CPU. */

#define VB_UNITS        CORE31_VB_UNITS
#define VB_PAL          CORE31_PALETTE
#define VB_SEL_PAL      (VB_UNITS)              /* sel: a palette matrix */
#define VB_BAD          0xffffffffUL
#define VB_PROBE_CLIP   1UL
#define VB_PROBE_NO24   2UL
#define VB_PROBE_ALL24  4UL
#define VB_PROBE_CPU    8UL
#define R31_POSITION_BLEND  (1UL << 16)         /* UCP_VERT_BLEND_CTL (R100 VERTEX_BLEND_*) */
#define R31_NORMAL_BLEND    (1UL << 17)
#define R31_BLEND_EYE       (1UL << 23)
#define R31_BLEND_TWO       (1UL << 24)
#define R31_VS_EYE2CLIP     0xb8UL
#define VB_CNTL             (R_VF_COLOR_ORDER_RGBA | R_VF_TCL_OUTPUT_VTX_ENABLE)    /* vertex.c's */

/* layout (a): unit k's matrix indices (MV, IT, MVP) */
static const UBYTE vb_mv_idx[VB_UNITS] = { 0, 11, 14, 17 };
static const UBYTE vb_it_idx[VB_UNITS] = { 1, 10, 13, 16 };
static const UBYTE vb_mvp_idx[VB_UNITS] = { 2, 9, 12, 15 };

#define VB_NOEDGE           0x80000000UL    /* in ix[] of unit 3: the vertex's edge flag was off */
#define VB_OUT              240UL           /* vertices a packet of edges, corners or triangles holds */

struct Core31Vb
{
    ULONG on, unity, pal_on;        /* GL_VERTEX_BLEND_ARB, GL_WEIGHT_SUM_UNITY_ARB, GL_MATRIX_PALETTE_ARB */
    ULONG units;                    /* glVertexBlendARB's count (GL_ACTIVE_VERTEX_UNITS_ARB) */
    float w[VB_UNITS];              /* the current weights (GL: 1, 0, 0, 0) */
    ULONG mi[VB_UNITS];             /* the current matrix indices (0) */
    ULONG pal_cur;                  /* glCurrentPaletteMatrixARB's */
    ULONG sel, sel_pal;             /* in the core's modelview stack: 0 its own, k MODELVIEWk_ARB, VB_SEL_PAL palette matrix sel_pal */
    ULONG home_in;                  /* a draw has the modelview's own back in (Core31_Prep) */
    ULONG probe;                    /* RadeonGLBlendProbe */
    ULONG wa_on, ma_on;             /* GL_WEIGHT_ARRAY_ARB, GL_MATRIX_INDEX_ARRAY_ARB (the library's arrays) */
    struct CoreMat mv[VB_UNITS - 1][CORE_MV_DEPTH];
    ULONG top[VB_UNITS - 1];
    struct CoreMat home[CORE_MV_DEPTH];
    ULONG home_top;
    float pal[VB_PAL][16];
    /* the collector */
    ULONG capturing;
    ULONG vdw;                      /* the core's packed vertex, dwords */
    ULONG cap;                      /* vertices there is room for (2 spare behind) */
    ULONG *buf;
    ULONG buf_dw;
    float *wt;                      /* VB_UNITS a vertex */
    ULONG *ix;
    ULONG wcap;                     /* vertices wt and ix hold */
};

/* light.c's NormalMatrix (static there): the inverse of m's upper 3 x 3,
 * transposed, column-major 4 x 4 for R2E_Matrix; a singular m gives the
 * identity */
static void NormalMatrix31(float *out, const float *m)
{
    float a, b, cc, d, e, f, g, h, i;
    float det;
    float inv[9];
    ULONG k;

    a = m[0]; b = m[4]; cc = m[8];
    d = m[1]; e = m[5]; f = m[9];
    g = m[2]; h = m[6]; i = m[10];
    inv[0] = e * i - f * h;
    inv[1] = cc * h - b * i;
    inv[2] = b * f - cc * e;
    inv[3] = f * g - d * i;
    inv[4] = a * i - cc * g;
    inv[5] = cc * d - a * f;
    inv[6] = d * h - e * g;
    inv[7] = b * g - a * h;
    inv[8] = a * e - b * d;
    det = a * inv[0] + b * inv[3] + cc * inv[6];
    for (k = 0; k < 16; k++)
        out[k] = (k % 5 == 0) ? 1.0f : 0.0f;
    if (det == 0.0f)
        return;
    det = 1.0f / det;
    for (k = 0; k < 3; k++)
    {
        out[k * 4 + 0] = inv[k * 3 + 0] * det;
        out[k * 4 + 1] = inv[k * 3 + 1] * det;
        out[k * 4 + 2] = inv[k * 3 + 2] * det;
    }
}

static void Ident16(float *m)
{
    ULONG k;

    for (k = 0; k < 16; k++)
        m[k] = (k % 5 == 0) ? 1.0f : 0.0f;
}

/* M9's state, made at its first call (NULL with GL_OUT_OF_MEMORY raised) */
static struct Core31Vb *Vb(struct Core *c, ULONG make)
{
    struct Core31X *x;
    struct Core31Vb *vb;
    ULONG i, k;

    if ((x = X31(c, make)) == NULL)
        return NULL;
    if (x->vb != NULL || !make)
        return x->vb;
    vb = (struct Core31Vb *) c->env.alloc(c->env.env, sizeof(*vb));
    if (vb == NULL)
    {
        Core_Error(c, GL_OUT_OF_MEMORY);
        return NULL;
    }
    vb->units = 1;
    vb->w[0] = 1.0f;
    for (k = 0; k < VB_UNITS - 1; k++)
    {
        Ident16(vb->mv[k][0].m);
        vb->mv[k][0].ver = ++c->mat_ver;
    }
    for (i = 0; i < VB_PAL; i++)
        Ident16(vb->pal[i]);
    x->vb = vb;
    return vb;
}

static void VbFree(struct Core *c, struct Core31X *x)
{
    struct Core31Vb *vb;

    if ((vb = x->vb) == NULL)
        return;
    if (vb->buf != NULL)
        c->env.free(c->env.env, vb->buf, vb->buf_dw * 4);
    if (vb->wt != NULL)
        c->env.free(c->env.env, vb->wt, vb->wcap * VB_UNITS * sizeof(float));
    if (vb->ix != NULL)
        c->env.free(c->env.env, vb->ix, vb->wcap * VB_UNITS * 4);
    c->env.free(c->env.env, vb, sizeof(*vb));
    x->vb = NULL;
}

void Core31_VbProbe(struct Core *c, ULONG bits)
{
    struct Core31Vb *vb;

    if ((vb = Vb(c, 1)) != NULL)
        vb->probe = bits;
}

/* --- the matrices -------------------------------------------------------------- */

/* The core's modelview stack out to m (its top to *top) and in from it */
static void StackOut(struct Core *c, struct CoreMat *m, ULONG *top)
{
    ULONG i;

    for (i = 0; i <= c->mv_top; i++)
        m[i] = c->mv[i];
    *top = c->mv_top;
}

static void StackIn(struct Core *c, const struct CoreMat *m, ULONG top)
{
    ULONG i;

    for (i = 0; i <= top; i++)
        c->mv[i] = m[i];
    c->mv_top = top;
    c->mv[top].ver = ++c->mat_ver;      /* the MVP and the lighting's matrices again */
    c->dirty |= D_MATRIX;
}

/* The selected matrix (vb->sel) back to its own place, the core's stack in
 * from it */
static void SelOut(struct Core *c, struct Core31Vb *vb)
{
    ULONG k;

    if (vb->sel == VB_SEL_PAL)
    {
        for (k = 0; k < 16; k++)
            vb->pal[vb->sel_pal][k] = c->mv[c->mv_top].m[k];
    }
    else if (vb->sel != 0)
        StackOut(c, vb->mv[vb->sel - 1], &vb->top[vb->sel - 1]);
}

static void SelIn(struct Core *c, struct Core31Vb *vb)
{
    struct CoreMat one;
    ULONG k;

    if (vb->sel == VB_SEL_PAL)
    {
        for (k = 0; k < 16; k++)
            one.m[k] = vb->pal[vb->sel_pal][k];
        one.ver = 0;
        StackIn(c, &one, 0);            /* a palette matrix's stack is 1 deep */
    }
    else if (vb->sel != 0)
        StackIn(c, vb->mv[vb->sel - 1], vb->top[vb->sel - 1]);
}

/* The matrix mode's vertex unit: 1..3 MODELVIEWn_ARB, VB_SEL_PAL the
 * palette, VB_BAD a MODELVIEWn_ARB past GL_MAX_VERTEX_UNITS_ARB, 0 others */
static ULONG ModeUnit(ULONG mode)
{
    if (mode == GL_MODELVIEW1_ARB)
        return 1;
    if (mode >= GL_MODELVIEW2_ARB && mode <= GL_MODELVIEW2_ARB + 29)
        return (mode - GL_MODELVIEW2_ARB + 2 < VB_UNITS) ? mode - GL_MODELVIEW2_ARB + 2 : VB_BAD;
    if (mode == GL_MATRIX_PALETTE_ARB)
        return VB_SEL_PAL;
    return 0;
}

ULONG Core31_VbMatrixMode(struct Core *c, ULONG mode)
{
    struct Core31Vb *vb;
    ULONG k;

    k = ModeUnit(mode);
    vb = Vb(c, 0);
    if (k == 0)
    {
        /* the core's own modes: the modelview's own stack back first */
        if (vb != NULL && vb->sel != 0 && !IN_BEGIN(c)
            && (mode == GL_MODELVIEW || mode == GL_PROJECTION || mode == GL_TEXTURE))
        {
            SelOut(c, vb);
            StackIn(c, vb->home, vb->home_top);
            vb->sel = 0;
            Tell(c);
        }
        return 0;
    }
    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return 1;
    }
    if (k == VB_BAD)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return 1;
    }
    if ((vb = Vb(c, 1)) == NULL)
        return 1;
    c->matrix_mode = GL_MODELVIEW;
    if (vb->sel == k && (k != VB_SEL_PAL || vb->sel_pal == vb->pal_cur))
        return 1;
    if (vb->sel != 0)
        SelOut(c, vb);
    else
        StackOut(c, vb->home, &vb->home_top);
    vb->sel = k;
    vb->sel_pal = vb->pal_cur;
    SelIn(c, vb);
    Tell(c);                            /* the draws through Core31_Prep (Core31_Active) */
    return 1;
}

/* The matrix mode GL reports (GL_MATRIX_MODE), the core's otherwise */
ULONG Core31_VbMatrixModeOf(struct Core *c)
{
    struct Core31Vb *vb;

    vb = Vb(c, 0);
    if (vb == NULL || vb->sel == 0 || c->matrix_mode != GL_MODELVIEW)
        return c->matrix_mode;
    if (vb->sel == VB_SEL_PAL)
        return GL_MATRIX_PALETTE_ARB;
    return (vb->sel == 1) ? GL_MODELVIEW1_ARB : GL_MODELVIEW2_ARB + vb->sel - 2;
}

/* Around a draw (Core31_Prep / Core31_Post): the modelview's own stack in
 * while one of ours is selected, and back */
static void VbHome(struct Core *c, struct Core31X *x, ULONG in)
{
    struct Core31Vb *vb;

    vb = x->vb;
    if (vb == NULL || vb->sel == 0)
        return;
    if (in && !vb->home_in)
    {
        SelOut(c, vb);
        StackIn(c, vb->home, vb->home_top);
        vb->home_in = 1;
    }
    else if (!in && vb->home_in)
    {
        StackOut(c, vb->home, &vb->home_top);
        SelIn(c, vb);
        vb->home_in = 0;
    }
}

/* MODELVIEWn's top (n 0: the modelview's own, as a draw sees it) */
static const float *VbTop(struct Core *c, struct Core31Vb *vb, ULONG n)
{
    if (n == 0)
        return (vb->sel != 0 && !vb->home_in) ? vb->home[vb->home_top].m : c->mv[c->mv_top].m;
    if (vb->sel == n && !vb->home_in)
        return c->mv[c->mv_top].m;
    return vb->mv[n - 1][vb->top[n - 1]].m;
}

static const float *VbPal(struct Core *c, struct Core31Vb *vb, ULONG i)
{
    if (i >= VB_PAL)
        i = 0;
    if (vb->sel == VB_SEL_PAL && vb->sel_pal == i && !vb->home_in)
        return c->mv[c->mv_top].m;
    return vb->pal[i];
}

void Core31_CurrentPalette(struct Core *c, LONG index)
{
    struct Core31Vb *vb;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (index < 0 || index >= VB_PAL)
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    if ((vb = Vb(c, 1)) == NULL)
        return;
    if (vb->sel == VB_SEL_PAL && vb->sel_pal != (ULONG) index)
    {
        SelOut(c, vb);
        vb->sel_pal = (ULONG) index;
        SelIn(c, vb);
    }
    vb->pal_cur = (ULONG) index;
}

void Core31_VertexBlend(struct Core *c, LONG count)
{
    struct Core31Vb *vb;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (count < 1 || count > VB_UNITS)
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    if ((vb = Vb(c, 1)) != NULL)
        vb->units = (ULONG) count;
}

/* glWeight*vARB (as floats; GL 1.2 table 2.6 applied by the library):
 * the first size weights, with GL_WEIGHT_SUM_UNITY_ARB the next one 1 -
 * their sum, the rest 0 */
void Core31_Weights(struct Core *c, LONG size, const float *w)
{
    struct Core31Vb *vb;
    float sum;
    ULONG i;

    if ((vb = Vb(c, 1)) == NULL)
        return;
    if (size < 0 || size > VB_UNITS || (vb->unity && size == VB_UNITS))
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    sum = 0.0f;
    for (i = 0; i < (ULONG) size; i++)
    {
        vb->w[i] = w[i];
        sum += w[i];
    }
    if (vb->unity)
        vb->w[i++] = 1.0f - sum;
    for (; i < VB_UNITS; i++)
        vb->w[i] = 0.0f;
}

/* glMatrixIndex*vARB: the first size indices (the rest as they were). All
 * four with GL_WEIGHT_SUM_UNITY_ARB too: that limit is glWeight's alone
 * (ARB_matrix_palette; refused until 2026-12-23) */
void Core31_MatrixIndices(struct Core *c, LONG size, const ULONG *ix)
{
    struct Core31Vb *vb;
    ULONG i;

    if ((vb = Vb(c, 1)) == NULL)
        return;
    if (size < 0 || size > VB_UNITS)
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    for (i = 0; i < (ULONG) size; i++)
        vb->mi[i] = ix[i];
}

/* Draws blend: 0 no, 1 through the TCL (vertex blending), 2 on the CPU
 * (the palette, or RadeonGLBlendProbe's bit 3) */
ULONG Core31_VbOn(struct Core *c)
{
    struct Core31Vb *vb;

    vb = Vb(c, 0);
    if (vb == NULL || !vb->on)
        return 0;
    return (vb->pal_on || (vb->probe & VB_PROBE_CPU)) ? 2UL : 1UL;
}

/* glGet's M9 values into v: how many, 0 when pname is not M9's. The
 * weight and matrix index arrays are the library's (rgl31.c). */
ULONG Core31_VbQuery(struct Core *c, ULONG pname, float *v)
{
    struct Core31Vb *vb;
    const float *m;
    ULONG k, n;

    vb = Vb(c, 0);
    switch (pname)
    {
        case GL_MAX_VERTEX_UNITS_ARB:               v[0] = (float) VB_UNITS; return 1;
        case GL_MAX_PALETTE_MATRICES_ARB:           v[0] = (float) VB_PAL; return 1;
        case GL_MAX_MATRIX_PALETTE_STACK_DEPTH_ARB: v[0] = 1.0f; return 1;
        case GL_ACTIVE_VERTEX_UNITS_ARB:            v[0] = (float) (vb ? vb->units : 1); return 1;
        case GL_VERTEX_BLEND_ARB:                   v[0] = (vb && vb->on) ? 1.0f : 0.0f; return 1;
        case GL_WEIGHT_SUM_UNITY_ARB:               v[0] = (vb && vb->unity) ? 1.0f : 0.0f; return 1;
        case GL_MATRIX_PALETTE_ARB:                 v[0] = (vb && vb->pal_on) ? 1.0f : 0.0f; return 1;
        case GL_CURRENT_PALETTE_MATRIX_ARB:         v[0] = (float) (vb ? vb->pal_cur : 0); return 1;
        case GL_CURRENT_WEIGHT_ARB:
            for (k = 0; k < VB_UNITS; k++)
                v[k] = vb ? vb->w[k] : (k == 0 ? 1.0f : 0.0f);
            return VB_UNITS;
        case GL_CURRENT_MATRIX_INDEX_ARB:
            for (k = 0; k < VB_UNITS; k++)
                v[k] = vb ? (float) vb->mi[k] : 0.0f;
            return VB_UNITS;
        case GL_MATRIX_MODE:
            v[0] = (float) Core31_VbMatrixModeOf(c);
            return 1;
        case GL_MODELVIEW_MATRIX:
            if (vb == NULL || vb->sel == 0)
                return 0;                   /* the core's */
            m = VbTop(c, vb, 0);
            break;
        default:
            k = ModeUnit(pname);
            if (k == 0 || k == VB_BAD)
                return 0;
            if (k == VB_SEL_PAL)
            {
                if (vb == NULL)
                    return 0;
                m = VbPal(c, vb, vb->pal_cur);
            }
            else if (vb == NULL)
            {
                for (n = 0; n < 16; n++)
                    v[n] = (n % 5 == 0) ? 1.0f : 0.0f;
                return 16;
            }
            else
                m = VbTop(c, vb, k);
            break;
    }
    for (n = 0; n < 16; n++)
        v[n] = m[n];
    return 16;
}

/* --- the collector ----------------------------------------------------------- */

/* Room for verts vertices (2 spare) of vb->vdw dwords, their weights and
 * indices; the first keep vertices kept */
static ULONG VbGrow(struct Core *c, struct Core31Vb *vb, ULONG verts, ULONG keep)
{
    ULONG dw, k;
    ULONG *nb;
    float *nw;
    ULONG *ni;

    dw = (verts + 2) * vb->vdw;
    if (dw > vb->buf_dw)
    {
        nb = (ULONG *) c->env.alloc(c->env.env, dw * 4);
        if (nb == NULL)
            return 0;
        for (k = 0; k < keep * vb->vdw; k++)
            nb[k] = vb->buf[k];
        if (vb->buf != NULL)
            c->env.free(c->env.env, vb->buf, vb->buf_dw * 4);
        vb->buf = nb;
        vb->buf_dw = dw;
    }
    if (verts + 2 > vb->wcap)
    {
        nw = (float *) c->env.alloc(c->env.env, (verts + 2) * VB_UNITS * sizeof(float));
        ni = (ULONG *) c->env.alloc(c->env.env, (verts + 2) * VB_UNITS * 4);
        if (nw == NULL || ni == NULL)
        {
            if (nw != NULL)
                c->env.free(c->env.env, nw, (verts + 2) * VB_UNITS * sizeof(float));
            if (ni != NULL)
                c->env.free(c->env.env, ni, (verts + 2) * VB_UNITS * 4);
            return 0;
        }
        for (k = 0; k < keep * VB_UNITS; k++)
        {
            nw[k] = vb->wt[k];
            ni[k] = vb->ix[k];
        }
        if (vb->wt != NULL)
        {
            c->env.free(c->env.env, vb->wt, vb->wcap * VB_UNITS * sizeof(float));
            c->env.free(c->env.env, vb->ix, vb->wcap * VB_UNITS * 4);
        }
        vb->wt = nw;
        vb->ix = ni;
        vb->wcap = verts + 2;
    }
    vb->cap = verts;
    return 1;
}

/* The core's vertex pointers at vertex n of the buffer, as vertex.c's Open
 * sets them for a packet */
static void VbPoint(struct Core *c, struct Core31Vb *vb, ULONG n)
{
    ULONG *end;

    c->vbase = vb->buf;
    c->vptr = vb->buf + n * vb->vdw;
    end = vb->buf + vb->cap * vb->vdw;
    if (c->vslow)
    {
        c->vlimit_lit = end;            /* lit or wide: Emit's slow branch, which knows the limit */
        c->vlimit = vb->buf;
    }
    else
        c->vlimit = end;
}

void Core31_VbBegin(struct Core *c, ULONG mode)
{
    struct Core31Vb *vb;
    ULONG units;

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if (mode > GL_POLYGON)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if ((vb = Vb(c, 1)) == NULL)
        return;
    /* vertex.c's Core_Begin, the packet a buffer of ours */
    units = Core_UnitsOn(c);
    c->units_on = units;
    c->vtx_dw = 4 + c->x_vdw + ((units & 1) ? 2 : 0) + ((units & 2) ? 2 : 0);
    if (c->wide_on)
        c->vtx_dw = Tex13_Dw(c, units);
    c->prim = mode;
    c->hwprim = Vtx_HwPrim(mode);
    c->nverts = 0;
    vb->vdw = c->vtx_dw;
    vb->capturing = 1;
    if (CORE_SCISSOR_EMPTY(c) || !VbGrow(c, vb, (vb->cap > 64) ? vb->cap : 64, 0))
    {
        /* nothing to draw (or no room): the vertices go nowhere */
        c->vbase = NULL;
        c->vptr = NULL;
        c->vlimit = NULL;
        c->vfast = 0;
        return;
    }
    VbPoint(c, vb, 0);
    c->vfast = c->cs->swap ? 1UL : 0UL;
}

void Core31_VbRoom(struct Core *c, const float *w, const ULONG *ix)
{
    struct Core31Vb *vb;
    ULONG n, k;

    vb = Vb(c, 0);
    if (vb == NULL || !vb->capturing || c->vbase == NULL || !IN_BEGIN(c))
        return;
    n = c->nverts;
    if (n + 1 >= vb->cap)
    {
        if (!VbGrow(c, vb, vb->cap * 2, n))
        {
            Core_Error(c, GL_OUT_OF_MEMORY);
            c->vbase = NULL;            /* the rest goes nowhere */
            c->vptr = NULL;
            c->vlimit = NULL;
            c->vfast = 0;
            return;
        }
        VbPoint(c, vb, n);
    }
    for (k = 0; k < VB_UNITS; k++)
    {
        vb->wt[n * VB_UNITS + k] = (w != NULL) ? w[k] : vb->w[k];
        vb->ix[n * VB_UNITS + k] = ((ix != NULL) ? ix[k] : vb->mi[k]) & ~VB_NOEDGE;
    }
    if (!c->cur_edge)
        vb->ix[n * VB_UNITS + VB_UNITS - 1] |= VB_NOEDGE;   /* (VbModes) */
}

/* A float of the packed vertex (as the stream keeps it), from its IEEE
 * bits by arithmetic -- exact (a power of two at a time), no type punning,
 * which SAS/C gets wrong (memory: sasc-union-punning); zero and the
 * denormals as 0 -- and back */
static float VbF(struct Core *c, ULONG v)
{
    LONG e;
    float f;

    if (c->cs->swap)
        R2_SWAPI(v);
    e = (LONG) ((v >> 23) & 0xffUL);
    if (e == 0)
        return 0.0f;
    f = 1.0f + (float) (v & 0x7fffffUL) / 8388608.0f;
    for (e -= 127; e > 0; e--)
        f *= 2.0f;
    for (; e < 0; e++)
        f *= 0.5f;
    if (v & 0x80000000UL)
        f = -f;
    return f;
}

static ULONG VbB(struct Core *c, float f)
{
    ULONG v;

    v = R2_FBITS(f);
    if (c->cs->swap)
        R2_SWAPI(v);
    return v;
}

/* On the CPU: each vertex's position and normal into eye space by its
 * weighted matrices (the palette's, or MODELVIEW0..n-1); drawn with the
 * identity as modelview. ARB_vertex_blend 2.10: the position's w blends
 * too (divided here, as glVertex4f divides); the normal by each matrix's
 * inverse transpose, the alternative form the spec allows. */
static void VbCpu(struct Core *c, struct Core31Vb *vb, ULONG nv)
{
    const float *m[VB_UNITS];
    float it[VB_UNITS][16];
    float p[4], o[3], nn[3], q[3];
    ULONG i, j, k, u, lit;
    ULONG *d;
    float w;

    u = vb->units;
    lit = (c->x_vdw == 3) ? 1UL : 0UL;
    o[0] = o[1] = o[2] = 0.0f;
    q[0] = q[1] = q[2] = 0.0f;
    if (!vb->pal_on)
        for (j = 0; j < u; j++)
        {
            m[j] = VbTop(c, vb, j);
            NormalMatrix31(it[j], m[j]);
        }
    for (i = 0; i < nv; i++)
    {
        d = vb->buf + i * vb->vdw;
        for (k = 0; k < 3; k++)
            o[k] = VbF(c, d[k]);
        if (lit)
            for (k = 0; k < 3; k++)
                q[k] = VbF(c, d[3 + k]);
        p[0] = p[1] = p[2] = p[3] = 0.0f;
        nn[0] = nn[1] = nn[2] = 0.0f;
        for (j = 0; j < u; j++)
        {
            const float *mm;
            float wj;

            wj = vb->wt[i * VB_UNITS + j];
            if (vb->pal_on)
            {
                mm = VbPal(c, vb, vb->ix[i * VB_UNITS + j] & ~VB_NOEDGE);
                if (lit)
                    NormalMatrix31(it[0], mm);
            }
            else
                mm = m[j];
            p[0] += wj * (mm[0] * o[0] + mm[4] * o[1] + mm[8] * o[2] + mm[12]);
            p[1] += wj * (mm[1] * o[0] + mm[5] * o[1] + mm[9] * o[2] + mm[13]);
            p[2] += wj * (mm[2] * o[0] + mm[6] * o[1] + mm[10] * o[2] + mm[14]);
            p[3] += wj * (mm[3] * o[0] + mm[7] * o[1] + mm[11] * o[2] + mm[15]);
            if (lit)
            {
                const float *t;

                t = vb->pal_on ? it[0] : it[j];
                nn[0] += wj * (t[0] * q[0] + t[4] * q[1] + t[8] * q[2]);
                nn[1] += wj * (t[1] * q[0] + t[5] * q[1] + t[9] * q[2]);
                nn[2] += wj * (t[2] * q[0] + t[6] * q[1] + t[10] * q[2]);
            }
        }
        w = p[3];
        if (w != 1.0f && w != 0.0f)
        {
            p[0] /= w;
            p[1] /= w;
            p[2] /= w;
        }
        for (k = 0; k < 3; k++)
            d[k] = VbB(c, p[k]);
        if (lit)
            for (k = 0; k < 3; k++)
                d[3 + k] = VbB(c, nn[k]);
    }
}

/* The blend's registers (hw 1) or back as the core keeps them (hw 0) */
static void VbRegs(struct Core *c, struct Core31X *x, struct Core31Vb *vb, ULONG hw)
{
    struct R2Cs *cs;
    const float *mk;
    float it[16], mvp[16];
    ULONG v[3], ctl, base, k, u;

    cs = c->cs;
    base = Ucp(c) | (x->ucp_on << 2);
    if (!hw)
    {
        v[0] = R_MTX_MV;
        v[1] = R_MTX_IMV;
        v[2] = R_MTX_MVP;
        (void) R2E_Regs(cs, R_SE_TCL_MATRIX_SEL_0, 3, v);
        (void) R2E_Reg(cs, R_SE_TCL_UCP_VERT_BLEND_CTL, base);
        (void) R2E_Reg(cs, R_SE_VTX_FMT_0, R_VTX_Z0 | c->x_fmt0 | (R_VTX_PK_RGBA << R_VTX_COLOR_0_SHIFT));
        c->hw_mvl_ver = 0xffffffffUL;   /* the lighting's MV and IT again */
        return;
    }
    u = vb->units;
    for (k = 0; k < u; k++)
    {
        mk = VbTop(c, vb, k);
        NormalMatrix31(it, mk);
        Mat_Mul(mvp, c->proj[c->proj_top].m, mk);
        (void) R2E_Matrix(cs, 0x80UL + 4UL * vb_mv_idx[k] - ((vb_mv_idx[k] >= 12) ? 0xb0UL : 0UL), mk);
        (void) R2E_Matrix(cs, 0x80UL + 4UL * vb_it_idx[k] - ((vb_it_idx[k] >= 12) ? 0xb0UL : 0UL), it);
        (void) R2E_Matrix(cs, 0x80UL + 4UL * vb_mvp_idx[k] - ((vb_mvp_idx[k] >= 12) ? 0xb0UL : 0UL), mvp);
    }
    (void) R2E_Matrix(cs, R31_VS_EYE2CLIP, c->proj[c->proj_top].m);
    v[0] = v[1] = v[2] = 0;
    for (k = 0; k < VB_UNITS; k++)
    {
        v[0] |= (ULONG) vb_mv_idx[k] << (8 * k);
        v[1] |= (ULONG) vb_it_idx[k] << (8 * k);
        v[2] |= (ULONG) vb_mvp_idx[k] << (8 * k);
    }
    (void) R2E_Regs(cs, R_SE_TCL_MATRIX_SEL_0, 3, v);
    ctl = base | R31_POSITION_BLEND | R31_NORMAL_BLEND;
    if (!(vb->probe & VB_PROBE_CLIP))
        ctl |= R31_BLEND_EYE;
    if (((u == 2) && !(vb->probe & VB_PROBE_NO24)) || (vb->probe & VB_PROBE_ALL24))
        ctl |= R31_BLEND_TWO;
    (void) R2E_Reg(cs, R_SE_TCL_UCP_VERT_BLEND_CTL, ctl);
    (void) R2E_Reg(cs, R_SE_VTX_FMT_0, R_VTX_Z0 | (u << R_VTX_WEIGHT_COUNT_SHIFT) | c->x_fmt0
                                       | (R_VTX_PK_RGBA << R_VTX_COLOR_0_SHIFT));
}

/* The packets of vertices [s, e) (fan or polygon: vertex 0 first, then
 * [s, e)); hw: the unit weights after x, y, z */
static void VbPacket(struct Core *c, struct Core31Vb *vb, ULONG hw, ULONG hwprim, ULONG first0,
                     ULONG s, ULONG e)
{
    ULONG *p;
    const ULONG *d;
    ULONG n, vd, i, j, k, u, idx;

    u = hw ? vb->units : 0;
    vd = vb->vdw + u;
    n = e - s + (first0 ? 1 : 0);
    p = R2E_ImmdOpen(c->cs, vd, n);
    if (p == NULL)
        return;
    for (i = 0; i < n; i++)
    {
        idx = first0 ? (i == 0 ? 0 : s + i - 1) : s + i;
        d = vb->buf + idx * vb->vdw;
        p[0] = d[0];
        p[1] = d[1];
        p[2] = d[2];
        for (j = 0; j < u; j++)
            p[3 + j] = VbB(c, vb->wt[idx * VB_UNITS + j]);
        for (k = 3; k < vb->vdw; k++)
            p[u + k] = d[k];
        p += vd;
    }
    (void) R2E_ImmdCloseN(c->cs, n, hwprim | VB_CNTL);
    c->stat_prims++;
    c->stat_verts += n;
}

/* --- polygons not filled (glPolygonMode), 2026-12-23 ---------------------------
 * As polymode.c: each polygon culled and given its face's mode by the sign
 * of its area in clip space, drawn as its edges, corners or triangles. The
 * corners are the blended ones, which polymode.c cannot know. */

struct VbRun
{
    struct Core31X *x;
    struct Core31Vb *vb;
    float *clip;                    /* x, y, w a vertex; NULL: no facing needed */
    ULONG *out;                     /* the packet being built (VB_OUT) */
    ULONG hw, units, prim, n;
};

/* out[] as one packet, the state ahead of it as VbDraw sends it */
static void VbFlush(struct Core *c, struct VbRun *r)
{
    struct Core31Vb *vb;
    const ULONG *d;
    ULONG *p;
    ULONG n, i, j, k, u;

    vb = r->vb;
    n = r->n;
    r->n = 0;
    if (n == 0)
        return;
    u = r->hw ? vb->units : 0;
    CORE_ROOM(c, 600 + (vb->vdw + VB_UNITS) * (n + 1));
    (void) Core31_Prep(c);
    if (!VProg_Enabled(c))
        (void) Core_Validate(c);
    Hw_VertexFormat(c, r->units);
    Core_MarkTextures(c, r->units);
    if (r->hw)
        VbRegs(c, r->x, vb, 1);
    p = R2E_ImmdOpen(c->cs, vb->vdw + u, n);
    if (p != NULL)
    {
        for (i = 0; i < n; i++)
        {
            d = vb->buf + r->out[i] * vb->vdw;
            for (k = 0; k < 3; k++)
                *p++ = d[k];
            for (j = 0; j < u; j++)
                *p++ = VbB(c, vb->wt[r->out[i] * VB_UNITS + j]);
            for (k = 3; k < vb->vdw; k++)
                *p++ = d[k];
        }
        (void) R2E_ImmdCloseN(c->cs, n, Vtx_HwPrim(r->prim) | VB_CNTL);
        c->stat_prims++;
        c->stat_verts += n;
    }
    if (r->hw)
        VbRegs(c, r->x, vb, 0);
}

/* room for need vertices of prim (whole primitives a packet) */
static void VbKind(struct Core *c, struct VbRun *r, ULONG prim, ULONG need)
{
    if (r->prim != prim || r->n + need > VB_OUT)
    {
        VbFlush(c, r);
        r->prim = prim;
    }
}

/* corner i of polygon p of a primitive, in boundary order */
static ULONG VbCorner(ULONG prim, ULONG p, ULONG i)
{
    switch (prim)
    {
        case GL_TRIANGLES:      return 3 * p + i;
        case GL_TRIANGLE_STRIP: return (i == 2 || !(p & 1)) ? p + i : p + 1 - i;
        case GL_TRIANGLE_FAN:   return (i == 0) ? 0 : p + i;
        case GL_QUADS:          return 4 * p + i;
        case GL_QUAD_STRIP:     return 2 * p + ((i < 2) ? i : 5 - i);
    }
    return i;                       /* GL_POLYGON */
}

/* each vertex's x, y, w in clip space: how 1 by its weighted matrices, else
 * by the modelview (how 2: VbCpu's eye space, the modelview the identity) */
static void VbClip(struct Core *c, struct Core31Vb *vb, ULONG how, ULONG nv, float *o)
{
    float m[VB_UNITS][16];
    float x, y, z, w;
    const float *a;
    const ULONG *d;
    ULONG i, j, u;

    u = (how == 1) ? vb->units : 1;
    for (j = 0; j < u; j++)
        Mat_Mul(m[j], c->proj[c->proj_top].m, (how == 1) ? VbTop(c, vb, j) : c->mv[c->mv_top].m);
    for (i = 0; i < nv; i++, o += 3)
    {
        d = vb->buf + i * vb->vdw;
        x = VbF(c, d[0]);
        y = VbF(c, d[1]);
        z = VbF(c, d[2]);
        o[0] = o[1] = o[2] = 0.0f;
        for (j = 0; j < u; j++)
        {
            a = m[j];
            w = (how == 1) ? vb->wt[i * VB_UNITS + j] : 1.0f;
            o[0] += w * (a[0] * x + a[4] * y + a[8] * z + a[12]);
            o[1] += w * (a[1] * x + a[5] * y + a[9] * z + a[13]);
            o[2] += w * (a[3] * x + a[7] * y + a[11] * z + a[15]);
        }
    }
}

/* polygon p, k corners */
static void VbPoly(struct Core *c, struct VbRun *r, ULONG prim, ULONG p, ULONG k)
{
    const float *a;
    const float *b;
    const float *d;
    float area;
    ULONG front, mode, flags, i, v;

    mode = c->pm_front;
    if (r->clip != NULL)
    {
        area = 0.0f;
        a = r->clip + 3 * VbCorner(prim, p, 0);
        for (i = 1; i + 1 < k; i++)
        {
            b = r->clip + 3 * VbCorner(prim, p, i);
            d = r->clip + 3 * VbCorner(prim, p, i + 1);
            area += a[0] * (b[1] * d[2] - b[2] * d[1]) - a[1] * (b[0] * d[2] - b[2] * d[0])
                  + a[2] * (b[0] * d[1] - b[1] * d[0]);
        }
        front = (c->front_face == GL_CW) ? (area < 0.0f) : (area > 0.0f);
        if (c->enables & EN_CULL_FACE)
        {
            if (c->cull_mode == GL_FRONT_AND_BACK)
                return;
            if ((c->cull_mode == GL_FRONT) ? front : !front)
                return;
        }
        if (!front)
            mode = c->pm_back;
    }
    flags = (prim == GL_TRIANGLES || prim == GL_QUADS || prim == GL_POLYGON) ? 1UL : 0UL;
    if (mode == GL_FILL)
    {
        for (i = 1; i + 1 < k; i++)
        {
            VbKind(c, r, GL_TRIANGLES, 3);
            r->out[r->n++] = VbCorner(prim, p, 0);
            r->out[r->n++] = VbCorner(prim, p, i);
            r->out[r->n++] = VbCorner(prim, p, i + 1);
        }
        return;
    }
    for (i = 0; i < k; i++)
    {
        v = VbCorner(prim, p, i);
        if (flags && (r->vb->ix[v * VB_UNITS + VB_UNITS - 1] & VB_NOEDGE))
            continue;
        if (mode == GL_LINE)
        {
            VbKind(c, r, GL_LINES, 2);
            r->out[r->n++] = v;
            r->out[r->n++] = VbCorner(prim, p, (i + 1 < k) ? i + 1 : 0);
        }
        else
        {
            VbKind(c, r, GL_POINTS, 1);
            r->out[r->n++] = v;
        }
    }
}

/* the nv collected vertices as the polygon mode says */
static void VbModes(struct Core *c, struct Core31X *x, struct Core31Vb *vb, ULONG how, ULONG prim, ULONG nv)
{
    struct VbRun r;
    ULONG size, npoly, k, p;
    float *mem;

    k = (prim == GL_POLYGON) ? nv : (prim == GL_QUADS || prim == GL_QUAD_STRIP) ? 4 : 3;
    if (nv < 3 || nv < k)
        return;
    npoly = (prim == GL_POLYGON) ? 1 : (prim == GL_TRIANGLES) ? nv / 3 : (prim == GL_QUADS) ? nv / 4
          : (prim == GL_QUAD_STRIP) ? nv / 2 - 1 : nv - 2;
    size = VB_OUT * sizeof(ULONG) + nv * 3 * sizeof(float);
    mem = (float *) c->env.alloc(c->env.env, size);
    if (mem == NULL)
    {
        Core_Error(c, GL_OUT_OF_MEMORY);
        return;
    }
    r.x = x;
    r.vb = vb;
    r.out = (ULONG *) (void *) (mem + nv * 3);
    r.hw = (how == 1) ? 1UL : 0UL;
    r.units = c->units_on;
    r.prim = GL_LINES;
    r.n = 0;
    r.clip = NULL;
    if ((c->enables & EN_CULL_FACE) || c->pm_front != c->pm_back)
    {
        r.clip = mem;
        VbClip(c, vb, how, nv, mem);
    }
    for (p = 0; p < npoly; p++)
        VbPoly(c, &r, prim, p, k);
    VbFlush(c, &r);
    c->env.free(c->env.env, mem, size);
}

/* The draw of nv collected vertices, in pieces a packet holds: whole
 * primitives for the lists, strips carried on by their last two (an even
 * start keeps the winding), fans and polygons by the first vertex again */
static void VbDraw(struct Core *c, struct Core31X *x, struct Core31Vb *vb, ULONG prim, ULONG hwprim,
                   ULONG nv)
{
    ULONG how, hw, max, s, e, step, keep, first0, units, saved_ver;
    struct CoreMat saved;

    VbHome(c, x, 1);                        /* (rgl31.c's V31_Post takes it back) */
    how = VProg_Enabled(c) ? 0UL : Core31_VbOn(c);  /* a vertex program replaces the TCL's blend */
    hw = (how == 1) ? 1UL : 0UL;
    max = 0x3fffUL / (vb->vdw + VB_UNITS);
    if (max > CORE_IMMD_VERTS)
        max = CORE_IMMD_VERTS;
    first0 = (prim == GL_TRIANGLE_FAN || prim == GL_POLYGON) ? 1UL : 0UL;
    switch (prim)
    {
        case GL_POINTS:         step = max; keep = 0; break;
        case GL_LINES:          step = max & ~1UL; keep = 0; break;
        case GL_TRIANGLES:      step = max - max % 3; keep = 0; break;
        case GL_QUADS:          step = max & ~3UL; keep = 0; break;
        case GL_LINE_STRIP:
        case GL_LINE_LOOP:      step = max - 1; keep = 1; break;
        case GL_TRIANGLE_STRIP:
        case GL_QUAD_STRIP:     step = (max - 2) & ~1UL; keep = 2; break;
        default:                step = max - 2; keep = 1; break;   /* fan, polygon: vertex 0 + carried one */
    }
    saved_ver = 0;
    saved = c->mv[c->mv_top];
    if (how == 2)
    {
        /* on the CPU: into eye space, drawn with the identity as modelview */
        VbCpu(c, vb, nv);
        saved_ver = 1;
        Ident16(c->mv[c->mv_top].m);
        c->mv[c->mv_top].ver = ++c->mat_ver;
        c->dirty |= D_MATRIX;
    }
    units = c->units_on;
    s = first0 ? 1 : 0;
    if ((c->pm_mask >> prim) & 1)
    {
        VbModes(c, x, vb, how, prim, nv);
        s = nv;                         /* drawn */
    }
    while (s < nv)
    {
        e = s + step + keep;
        if (e > nv)
            e = nv;
        CORE_ROOM(c, 600 + (vb->vdw + VB_UNITS) * (max + 1));
        (void) Core31_Prep(c);
        if (!VProg_Enabled(c))
            (void) Core_Validate(c);
        Hw_VertexFormat(c, units);
        Core_MarkTextures(c, units);
        if (hw)
            VbRegs(c, x, vb, 1);
        VbPacket(c, vb, hw, hwprim, first0, s, e);
        if (hw)
            VbRegs(c, x, vb, 0);
        if (e >= nv)
            break;
        s = e - keep;
    }
    if (saved_ver)
    {
        c->mv[c->mv_top] = saved;
        c->mv[c->mv_top].ver = ++c->mat_ver;
        c->dirty |= D_MATRIX;
    }
}

void Core31_VbEnd(struct Core *c)
{
    struct Core31X *x;
    struct Core31Vb *vb;
    ULONG n, nw, k, prim, hwprim;
    ULONG *base;

    if (!IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    x = X31(c, 0);
    vb = Vb(c, 0);
    prim = c->prim;
    hwprim = c->hwprim;
    n = c->nverts;
    base = c->vbase;
    c->prim = CORE_NO_PRIM;
    c->vbase = NULL;
    c->vptr = NULL;
    c->vfast = 0;
    if (vb == NULL || x == NULL)
        return;
    vb->capturing = 0;
    if (base == NULL)
        return;
    nw = Vtx_Whole(prim, n);
    if (prim == GL_LINE_LOOP && nw >= 2)
    {
        /* closed: the first vertex once more (the spare room) */
        for (k = 0; k < vb->vdw; k++)
            vb->buf[nw * vb->vdw + k] = vb->buf[k];
        for (k = 0; k < VB_UNITS; k++)
        {
            vb->wt[nw * VB_UNITS + k] = vb->wt[k];
            vb->ix[nw * VB_UNITS + k] = vb->ix[k];
        }
        nw++;
    }
    if (nw != 0)
        VbDraw(c, x, vb, prim, hwprim, nw);
}

/* glEnable's M9 caps (query: glIsEnabled's answer into *was): 1 when cap
 * is one */
static ULONG VbEnable(struct Core *c, ULONG cap, ULONG on, ULONG query, ULONG *was)
{
    struct Core31Vb *vb;
    ULONG *p;

    if (cap == GL_WEIGHT_ARRAY_ARB || cap == GL_MATRIX_INDEX_ARRAY_ARB)
    {
        /* client state: glIsEnabled answers, glEnable is not for them */
        if (!query)
            return 0;
        vb = Vb(c, 0);
        *was = (vb == NULL) ? 0UL : (cap == GL_WEIGHT_ARRAY_ARB) ? vb->wa_on : vb->ma_on;
        return 1;
    }
    if (cap != GL_VERTEX_BLEND_ARB && cap != GL_WEIGHT_SUM_UNITY_ARB && cap != GL_MATRIX_PALETTE_ARB)
        return 0;
    if (query)
    {
        vb = Vb(c, 0);
        *was = (vb == NULL) ? 0UL : (cap == GL_VERTEX_BLEND_ARB) ? vb->on
             : (cap == GL_WEIGHT_SUM_UNITY_ARB) ? vb->unity : vb->pal_on;
        return 1;
    }
    if ((vb = Vb(c, 1)) == NULL)
        return 1;
    p = (cap == GL_VERTEX_BLEND_ARB) ? &vb->on : (cap == GL_WEIGHT_SUM_UNITY_ARB) ? &vb->unity : &vb->pal_on;
    if ((*p != 0) != (on != 0))
    {
        *p = on ? 1UL : 0UL;
        Tell(c);                            /* the table's blend slots (rgl31.c V31_Aim) */
    }
    return 1;
}

/* One of M9's matrices is in the core's modelview stack */
ULONG Core31_VbSelected(struct Core *c)
{
    struct Core31Vb *vb;

    vb = Vb(c, 0);
    return (vb != NULL && vb->sel != 0) ? 1UL : 0UL;
}

/* --- The draws the library's table does not send (2026-12-27) ----------------------
 * Every direct draw comes through Core31_Prep while Core31_Active (rgltable.c's
 * X31 hooks). A display list's runs of arrays and GLU's quadrics call the core
 * themselves: up to 0.76 they went into a framebuffer object the window's way,
 * upside down, and without the logic op, the stipple, the clip planes or a
 * point sprite's registers. The two calls here stand where theirs did, with
 * the same arguments, so rgldlist.o and compat.o keep their bytes. (A list's
 * own glBegin and glEnd: rgl31.c V31_Replay.) */

/* rgldlist.c RunUsable's last question, outside glBegin / glEnd: 1, the run
 * cannot be drawn as arrays -- vertex blending is on, or one of M9's matrices
 * is selected, whose stack only glEnd puts back; its calls then. 0: drawn
 * next, and its registers are out. (Triangles, filled: nothing for
 * Sprite_Points, and nothing for Core31_Post.) */
ULONG Core31_RunPrep(struct Core *c)
{
    const struct Core31X *x;

    x = X31(c, 0);
    if (x == NULL)
        return 0;
    if (x->vb != NULL && (x->vb->on || x->vb->sel != 0))
        return 1;
    if (ActiveOf(c, x))
    {
        Sprite_Sync(c);
        (void) Core31_Prep(c);
    }
    return 0;
}

/* compat.c's quadrics, each strip: the X31 hooks' glBegin and glEnd. A
 * program or shader prepares again behind the registers, as at every
 * glBegin (the caller's own preparation was the first strip's). */
void Core31_BeginX(struct Core *c, ULONG mode)
{
    if (core31_tab_used && Core31_Active(c))
    {
        Sprite_Sync(c);
        (void) Core31_Prep(c);
        Sprite_Points(c, mode);
    }
    if (c->vp != NULL && VProg_Prepare(c))
        return;                             /* enabled but not valid: refused */
    Core_BeginX(c, mode);
}

void Core31_EndX(struct Core *c)
{
    Core_EndX(c);
    if (core31_tab_used && Core31_Active(c))
    {
        Sprite_Post(c);
        Core31_Post(c);
    }
}

/* glEnableClientState's M9 arrays (the library keeps them): 1 when cap is one */
ULONG Core31_VbArray(struct Core *c, ULONG cap, ULONG on)
{
    struct Core31Vb *vb;

    if (cap != GL_WEIGHT_ARRAY_ARB && cap != GL_MATRIX_INDEX_ARRAY_ARB)
        return 0;
    if ((vb = Vb(c, 1)) == NULL)
        return 1;
    if (cap == GL_WEIGHT_ARRAY_ARB)
        vb->wa_on = on ? 1UL : 0UL;
    else
        vb->ma_on = on ? 1UL : 0UL;
    return 1;
}

/* The weight rule of glWeight*vARB for an array's size weights, into out */
void Core31_VbWeightsOf(struct Core *c, ULONG size, const float *in, float *out)
{
    struct Core31Vb *vb;
    float sum;
    ULONG i;

    vb = Vb(c, 0);
    sum = 0.0f;
    for (i = 0; i < size && i < VB_UNITS; i++)
    {
        out[i] = in[i];
        sum += in[i];
    }
    if (vb != NULL && vb->unity && i < VB_UNITS)
        out[i++] = 1.0f - sum;
    for (; i < VB_UNITS; i++)
        out[i] = 0.0f;
}

/* The arrays' flags as glIsEnabled keeps them */
ULONG Core31_VbArrayOn(struct Core *c, ULONG cap)
{
    struct Core31Vb *vb;

    vb = Vb(c, 0);
    if (vb == NULL)
        return 0;
    return (cap == GL_WEIGHT_ARRAY_ARB) ? vb->wa_on : vb->ma_on;
}
