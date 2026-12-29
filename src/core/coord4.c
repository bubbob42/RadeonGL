/*
 * coord4.c -- vertices with more than two texture coordinates a unit, or
 * with a unit above 1 (tex13.c's wide vertices, here since 2026-12-29), and
 * the fourth coordinate, q.
 *
 * GL divides s, t and r by q at each pixel, and so does the R200: q goes
 * along with the vertex. Up to 0.77 it did not. glTexCoord4f divided at the
 * call, which is right at the vertices and wrong between them where q
 * differs, and wrong everywhere behind a texture matrix with a last column;
 * glTexCoordPointer's fourth component was never read.
 *
 * The way of a q:
 *   SE_VTX_FMT_1        the unit's vertices have four coordinates: s t r q
 *                       (Tex13_Fmt1, Tex13_Emit)
 *   the TCL             the texture matrix takes all four. (A plane of S or T
 *                       beside a q is worked out at the vertex: texproj.c
 *                       Proj_Own)
 *   SE_TCL_OUTPUT_VTX_FMT_1, PP_TXFORMAT_X
 *                       four out and TEXCOORD_PROJ: texproj.c, as for a
 *                       matrix with a q row
 *
 * c->q_in has the units whose vertices carry four. The first q that is not
 * 1 puts a unit in, glTexCoord4f's or an array of four; while there is one
 * the vertices are wide ones (wide_on). Everything else keeps two and its
 * way: a program that has no q never comes here. After Q_IDLE draws in a row
 * that had none the unit goes back to two (Idle).
 *
 * The current q is kept as its bits exclusive or 1.0's (cur_qx): 0 is 1.0,
 * what a context starts with, and what glTexCoord2f leaves -- through slots
 * of the task's table that stand there from the first q on (lib/rglcoord4.c,
 * core_coord4_slots). A task on the shared table cannot have them: there
 * glTexCoord4f divides at the call as before, only arrays have their q.
 *
 * The first q can come inside glBegin and glEnd, behind vertices that are in
 * the packet with two. Restart closes it there, as vertex.c's split does,
 * and opens one with four; the vertices the rest needs get a q of 1.
 *
 * What the card does not do:
 *   a cube map          s t r is a direction, which q does not turn: three
 *                       leave the TCL. A q below 0 does: all four are
 *                       negated, the same coordinate with a q above 0. (One
 *                       triangle with both signs is wrong.)
 *   a 3D texture        no coordinate kind divides three: divided here, at
 *                       the vertex
 *   a vertex program    gets all four; what it writes is divided where it
 *                       writes a w (Coord4_Outputs)
 *
 * Linked behind everything (Makefile CORE_V31, RGL31_LAST). The wide
 * vertices came from tex13.c and widelock.c, fillers keep their places.
 */

#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "r2pvs.h"
#include "core31.h"
#include "sprite.h"
#define ARRAYFETCH_OWN              /* the attributes: Colour and Coords, below */
#include "arrayfetch.h"

#define Q_ONE       0x3f800000UL    /* 1.0f */
#define Q_SIGN      0x80000000UL
#define Q_IDLE      64UL            /* draws without a q until a unit has two coordinates again */
#define VERT_MAX    32              /* dwords of a vertex: 3 + 3 + 1 + 4 x 6 (core.h lit_first) */
#define CNTL_BITS   (R_VF_COLOR_ORDER_RGBA | R_VF_TCL_OUTPUT_VTX_ENABLE)    /* vertex.c's */

/* the library's: the table's glTexCoord2f and the like set r and q back from
 * now on; 0 where it cannot (coreint.h) */
ULONG (*core_coord4_slots)(struct Core *c) = NULL;

/* --- The layout ---------------------------------------------------------------------------- */

/* units with a third coordinate, and those of them with a fourth */
#define MORE(c)     ((c)->cube_on | (c)->vol_on | (c)->q_in)
#define FOUR(c)     ((c)->q_in & ~(c)->vol_on)

static const UBYTE bits[64] =
{
    0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4, 1, 2, 2, 3, 2, 3, 3, 4, 2, 3, 3, 4, 3, 4, 4, 5,
    1, 2, 2, 3, 2, 3, 3, 4, 2, 3, 3, 4, 3, 4, 4, 5, 2, 3, 3, 4, 3, 4, 4, 5, 3, 4, 4, 5, 4, 5, 5, 6
};

static void Idle(struct Core *c);

static ULONG Dw(const struct Core *c, ULONG units)
{
    ULONG three;

    three = units & MORE(c);
    return 4 + c->x_vdw + 2UL * bits[units & TG_ALL] + bits[three & TG_ALL]
         + bits[three & FOUR(c) & TG_ALL];
}

/* A wide vertex's dwords. Every draw of them asks here before its state goes
 * out: the place where a unit's four coordinates end. Under a program or
 * shader that is VProg_Prepare's question, the second one: nothing may be
 * left to send behind the program. */
ULONG Tex13_Dw(struct Core *c, ULONG units)
{
    if (c->q_in != 0 && !VProg_Active(c))
        Idle(c);
    if (c->q_gen != 0)
        Proj_Planes(c);
    return Dw(c, units);
}

ULONG Coord4_ProgDw(struct Core *c, ULONG units)
{
    if (c->q_in != 0)
        Idle(c);
    return Dw(c, units);
}

ULONG Tex13_Fmt1(struct Core *c, ULONG units)
{
    ULONG more;
    ULONG four;
    ULONG f;
    ULONG n;
    ULONG u;

    more = MORE(c);
    four = FOUR(c);
    f = 0;
    for (u = 0; units != 0; u += 3, units >>= 1, more >>= 1, four >>= 1)
    {
        if (!(units & 1))
            continue;
        n = 2 + (more & 1) + (four & 1);
        f |= n << u;
    }
    return f;
}

/* RE_CNTL: STQn_D3D for each drawn cube unit's coordinate set (set u,
 * as Tex13_Fmt1 lays them out), the rest as R2E_RasterDefaults left it */
void Tex13_ReCntl(struct Core *c, ULONG units)
{
    ULONG d3d;
    ULONG u;

    d3d = 0;
    for (u = 0; u < CORE_UNITS; u++)
        if ((units & (c->cube_on | c->vol_on)) & (1UL << u))
            d3d |= R_VTX_STQ0_D3D << (2 * u);
    if (d3d == c->hw_stq_d3d)
        return;
    (void) R2E_Reg(c->cs, R_RE_CNTL, R_PERSPECTIVE_ENABLE | R_SCISSOR_ENABLE | d3d);
    c->hw_stq_d3d = d3d;
}

/* The coordinates v of a vertex at xyz that glTexGen makes, for a unit of q_gen
 * (texproj.c Proj_Own) */
static void Generate(struct Core *c, ULONG u, const ULONG *xyz, ULONG *v)
{
    const float *pos;
    const float *r;
    float *g;
    ULONG k;

    pos = (const float *) (const void *) xyz;
    g = (float *) (void *) v;
    r = c->q_plane + 16 * u;
    for (k = 0; k < 4; k++, r += 4)
        if ((c->tg_on[u] >> k) & 1)
            g[k] = r[0] * pos[0] + r[1] * pos[1] + r[2] * pos[2] + r[3];
}

/* ... v in the stream's byte order */
static void Generated(struct Core *c, ULONG u, const ULONG *xyz, ULONG *v)
{
    ULONG k;

    for (k = 0; c->cs->swap && k < 4; k++)
        R2_SWAPI(v[k]);
    if (c->vp == NULL || !c->vp->active)
        Generate(c, u, xyz, v);
    for (k = 0; c->cs->swap && k < 4; k++)
        R2_SWAPI(v[k]);
}

/* The current coordinates of a unit with a q that has a cube map, a 3D texture
 * or a texgen of ours, as the vertex at xyz carries them (see the top); how
 * many */
static ULONG Odd(struct Core *c, ULONG u, const ULONG *xyz, ULONG *v)
{
    float *g;
    float q;

    v[0] = R2_FBITS(c->cur_st[u][0]);
    v[1] = R2_FBITS(c->cur_st[u][1]);
    v[2] = R2_FBITS(c->cur_r[u]);
    v[3] = c->cur_qx[u] ^ Q_ONE;
    if (((c->q_gen >> u) & 1) && (c->vp == NULL || !c->vp->active))
        Generate(c, u, xyz, v);
    if ((c->vol_on >> u) & 1)
    {
        g = (float *) (void *) v;
        q = g[3];
        if (v[3] == Q_ONE || (q > -1.0e-8f && q < 1.0e-8f))
            return 3;
        g[0] /= q;
        g[1] /= q;
        g[2] /= q;
        return 3;
    }
    if (((c->cube_on >> u) & 1) && (v[3] & Q_SIGN) && (c->vp == NULL || !c->vp->active))
    {
        v[0] ^= Q_SIGN;
        v[1] ^= Q_SIGN;
        v[2] ^= Q_SIGN;
        v[3] ^= Q_SIGN;
    }
    return 4;
}

/* The vertex, once for each byte order of the stream */
#define VERTEX(PUT) \
    PUT(x) \
    PUT(y) \
    PUT(z) \
    if (c->vnorm) \
    { \
        PUT(R2_FBITS(c->cur_normal[0])) \
        PUT(R2_FBITS(c->cur_normal[1])) \
        PUT(R2_FBITS(c->cur_normal[2])) \
    } \
    PUT(c->cur_color) \
    odd = c->cube_on | c->vol_on | c->q_gen; \
    four = c->q_in; \
    units = c->units_on; \
    for (u = 0; units != 0; u++, units >>= 1, odd >>= 1, four >>= 1) \
    { \
        if (!(units & 1)) \
            continue; \
        if ((odd & four) & 1) \
        { \
            if (xyz == NULL) \
            { \
                pos[0] = x; \
                pos[1] = y; \
                pos[2] = z; \
                xyz = pos; \
            } \
            n = Odd(c, u, xyz, v); \
            for (k = 0; k < n; k++) \
                PUT(v[k]) \
            continue; \
        } \
        PUT(R2_FBITS(c->cur_st[u][0])) \
        PUT(R2_FBITS(c->cur_st[u][1])) \
        if (!((odd | four) & 1)) \
            continue; \
        PUT(R2_FBITS(c->cur_r[u])) \
        if (four & 1) \
            PUT(c->cur_qx[u] ^ Q_ONE) \
    }

#define PUT_SWAPPED(b)  { w = (b); R2_SWAPI(w); *p++ = w; }
#define PUT_PLAIN(b)    { *p++ = (b); }

void Tex13_Emit(struct Core *c, ULONG *p, ULONG x, ULONG y, ULONG z)
{
    const ULONG *xyz;
    ULONG pos[3];
    ULONG v[4];
    ULONG units;
    ULONG odd;
    ULONG four;
    ULONG n;
    ULONG u;
    ULONG k;
    ULONG w;

    xyz = NULL;
    if (c->cs->swap)
    {
        VERTEX(PUT_SWAPPED)
    }
    else
    {
        VERTEX(PUT_PLAIN)
    }
}

/* --- Vertices out of arrays, every unit, r and q too ----------------------------------------- */

/* Vertex i's colour into the current one (arrayfetch.h FetchAttribs) */
static void Colour(struct Core *c, ULONG i)
{
    const UBYTE *p;
    ULONG t;

    p = Elem(&c->ca, i);
    t = c->ca.type;
    if (t == MGL_UBYTE_ARGB)
        Core_Color4ub(c, p[1], p[2], p[3], p[0]);
    else if (t == MGL_UBYTE_BGRA)
        Core_Color4ub(c, p[2], p[1], p[0], p[3]);
    else if (t == GL_UNSIGNED_BYTE)
        Core_Color4ub(c, p[0], p[1], p[2], c->ca.size == 4 ? p[3] : 255);
    else
        Core_Color4f(c, Comp(p, t, 0), Comp(p, t, 1), Comp(p, t, 2),
                     c->ca.size == 4 ? Comp(p, t, 3) : 1.0f);
}

/* ... and its texture coordinates: what an array has no component for is
 * 0, and 1 for q */
static void Coords(struct Core *c, ULONG i)
{
    const struct CoreArray *a;
    const ULONG *b;
    const UBYTE *p;
    ULONG *st;
    ULONG *r;
    ULONG n;
    ULONG t;
    ULONG u;

    a = c->ta;
    r = (ULONG *) (void *) c->cur_r;
    for (u = 0; u < CORE_UNITS; u++, a++)
    {
        if (!a->enabled)
            continue;
        p = Elem(a, i);
        n = a->size;
        t = a->type;
        if (t == GL_FLOAT)
        {
            b = (const ULONG *) (const void *) p;
            st = (ULONG *) (void *) c->cur_st[u];
            st[0] = b[0];
            st[1] = (n >= 2) ? b[1] : 0UL;
            r[u] = (n >= 3) ? b[2] : 0UL;
            c->cur_qx[u] = (n >= 4) ? (b[3] ^ Q_ONE) : 0UL;
            continue;
        }
        c->cur_st[u][0] = Comp(p, t, 0);
        c->cur_st[u][1] = (n >= 2) ? Comp(p, t, 1) : 0.0f;
        c->cur_r[u] = (n >= 3) ? Comp(p, t, 2) : 0.0f;
        c->cur_qx[u] = 0;
        if (n >= 4)
        {
            *(float *) (void *) &c->q_word = Comp(p, t, 3);
            c->cur_qx[u] = c->q_word ^ Q_ONE;
        }
    }
}

/* Vertex i's position, divided by its w (arrayfetch.h Fetch) */
static void Position(struct Core *c, ULONG i, float *pos)
{
    const UBYTE *p;
    ULONG t;

    p = Elem(&c->va, i);
    t = c->va.type;
    pos[0] = Comp(p, t, 0);
    pos[1] = Comp(p, t, 1);
    pos[2] = c->va.size >= 3 ? Comp(p, t, 2) : 0.0f;
    if (c->va.size != 4)
        return;
    pos[3] = Comp(p, t, 3);
    if (pos[3] != 1.0f && pos[3] != 0.0f)
    {
        pos[0] /= pos[3];           /* as glVertex4f does (vertex.c) */
        pos[1] /= pos[3];
        pos[2] /= pos[3];
    }
}

/* Vertex i of a wide draw into the current values and pos (pos NULL: the
 * attributes alone, glArrayElement without a vertex array, which must not
 * read the vertex pointer: compat.c's way does the same) */
void Tex13_Fetch(struct Core *c, ULONG i, float *pos)
{
    if (c->ca.enabled)
        Colour(c, i);
    Coords(c, i);
    if (pos != NULL)
        Position(c, i, pos);
}

/* V30 (2026-11-25, docs/concept-v30-le-arrays.md): MGL_ARRAY_TRANSFORMATIONS
 * off promises little-endian arrays -- positions, normals, texture
 * coordinates, float colours; bytes have no byte order, index lists stay
 * native (PiStorm3D gl/src/vertexarray.c v_LoadU32). Tex13_Update routes
 * every array draw here then (wide_on), so this is the one reader to
 * teach: vertex i's elements, swapped into c->le_buf, stand in for the
 * enabled arrays while Tex13_Fetch and FetchNormal read element 0. */
#define LE_ARRAYS (3 + CORE_UNITS)

static struct CoreArray *LeArray(struct Core *c, ULONG k)
{
    if (k == 0)
        return &c->va;
    if (k == 1)
        return &c->ca;
    if (k == 2)
        return &c->na;
    return &c->ta[k - 3];
}

/* the arrays' pointers into save[], each enabled one at its swapped copy */
static void LeIn(struct Core *c, ULONG i, const UBYTE **save)
{
    struct CoreArray *a;
    const UBYTE *p;
    UBYTE *d;
    ULONG k;
    ULONG n;
    ULONG ts;
    ULONG b;
    ULONG j;

    for (k = 0; k < LE_ARRAYS; k++)
    {
        a = LeArray(c, k);
        save[k] = a->ptr;
        if (!a->enabled || a->ptr == NULL)
            continue;
        p = Elem(a, i);
        a->ptr = p;
        ts = TypeSize(a->type);
        if (ts < 2)
            continue;               /* bytes: read where they are */
        d = (UBYTE *) c->le_buf[k];
        n = a->size * ts;           /* at most 4 x 8 bytes */
        for (b = 0; b < n; b += ts)
            for (j = 0; j < ts; j++)
                d[b + j] = p[b + ts - 1 - j];
        a->ptr = d;
    }
}

static void LeOut(struct Core *c, const UBYTE *const *save)
{
    ULONG k;

    for (k = 0; k < LE_ARRAYS; k++)
        LeArray(c, k)->ptr = save[k];
}

static void WideVertex(struct Core *c, ULONG i)
{
    const UBYTE *save[LE_ARRAYS];
    float pos[4];

    if (!c->array_xform)
    {
        LeIn(c, i, save);
        i = 0;
    }
    if (c->vnorm && c->na.enabled)
        FetchNormal(c, i);
    Tex13_Fetch(c, i, pos);
    if (!c->array_xform)
        LeOut(c, save);
    Core_Vertex3f(c, pos[0], pos[1], pos[2]);   /* (divided by w) */
}

/* An array's last q is no current one: GL leaves the current coordinate
 * undefined, and glTexCoord2f may not be able to set it back (q_ask) */
void Coord4_Drawn(struct Core *c)
{
    ULONG u;

    for (u = 0; u < CORE_UNITS; u++)
        if (c->ta[u].enabled)
            c->cur_qx[u] = 0;
}

/* Vertex by vertex. widelock.c's Tex13_DrawArrays and Tex13_DrawElements
 * try the locked fast path first and come here without it. */
void Tex13_DrawArraysEach(struct Core *c, ULONG mode, LONG first, LONG count)
{
    LONG i;

    if (!c->va.enabled || count == 0 || CORE_SCISSOR_EMPTY(c))
        return;
    Core_Begin(c, mode);
    for (i = 0; i < count; i++)
        WideVertex(c, (ULONG) (first + i));
    Core_End(c);
    if (c->q_in != 0)
        Coord4_Drawn(c);
}

void Tex13_DrawElementsEach(struct Core *c, ULONG mode, LONG count, ULONG type, const void *idx)
{
    LONG i;
    ULONG k;

    if (!c->va.enabled || count == 0 || idx == NULL || CORE_SCISSOR_EMPTY(c))
        return;
    Core_Begin(c, mode);
    for (i = 0; i < count; i++)
    {
        if (type == GL_UNSIGNED_BYTE)
            k = ((const UBYTE *) idx)[i];
        else if (type == GL_UNSIGNED_SHORT)
            k = ((const UWORD *) idx)[i];
        else
            k = ((const ULONG *) idx)[i];
        WideVertex(c, k);
    }
    Core_End(c);
    if (c->q_in != 0)
        Coord4_Drawn(c);
}

static void Divide(struct Core *c, ULONG u);

void Tex13_ArrayElement(struct Core *c, LONG i)
{
    const UBYTE *save[LE_ARRAYS];
    float pos[4];
    ULONG k;
    ULONG u;

    if (c->ea.enabled && c->ea.ptr != NULL)
        Core_EdgeFlag(c, c->ea.ptr[(ULONG) i * (c->ea.stride ? c->ea.stride : 1UL)]);
    k = (ULONG) i;
    if (!c->array_xform)
    {
        LeIn(c, k, save);           /* V30's little-endian arrays (above) */
        k = 0;
    }
    if (c->na.enabled)
        FetchNormal(c, k);
    Tex13_Fetch(c, k, c->va.enabled ? pos : NULL);
    if (!c->array_xform)
        LeOut(c, save);
    if (c->q_ask == 2)
        for (u = 0; u < CORE_UNITS; u++)
            if (c->cur_qx[u] != 0)
                Divide(c, u);       /* it stays the current one, see Coord4_Drawn */
    if (c->va.enabled)
        Core_Vertex3f(c, pos[0], pos[1], pos[2]);
}

/* glNormalPointer: three components of GL_BYTE, GL_SHORT, GL_INT, GL_FLOAT
 * or GL_DOUBLE (lighting, light.c). From array.c, whose glTexCoordPointer
 * has its place. */
void Core_NormalPointer(struct Core *c, ULONG type, LONG stride, const void *p)
{
    if (type != GL_BYTE && type != GL_SHORT && type != GL_INT && type != GL_FLOAT && type != GL_DOUBLE)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if (stride < 0)
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    c->lk_valid = 0;                /* (array.c SetArray) */
    c->na.size = 3;
    c->na.type = type;
    c->na.stride = (ULONG) stride;
    c->na.ptr = (const UBYTE *) p;
}

/* --- Units with a q ------------------------------------------------------------------------- */

/* The units whose vertices have four coordinates are others from now on.
 * Marks alone: the next draw's state has the registers. */
static void Switch(struct Core *c, ULONG units)
{
    ULONG d;

    d = c->q_in ^ units;
    if (c->vp != NULL && c->vp->active)
        d = TG_ALL;                 /* what its outputs are divided by follows, too */
    c->q_in = units;
    c->q_idle = 0;
    if ((units | c->q_rows) != 0)
        c->tex_x |= TEX_X_PROJ;
    else
        c->tex_x &= ~TEX_X_PROJ;
    c->fmt_more = 1;
    c->dirty |= d * D_TEX0 | D_VTXFMT;
    Proj_Own(c);
    Tex13_Update(c);                /* wide_on, vslow */
}

/* A draw is about to begin. One that needs no unit's q counts towards their
 * end (never while vertices are collected for the blending, which may ask
 * again behind them). An array of four counts as a need whatever it holds,
 * and while a display list's run has its own array in the unit's place
 * (rgldlist.c DrawRun: the static hints). */
static void Idle(struct Core *c)
{
    ULONG need;
    ULONG u;

    need = (c->static_arrays && c->static_indices) ? c->q_ptr : 0UL;
    for (u = 0; u < CORE_UNITS; u++)
        if (c->cur_qx[u] != 0 || (((c->q_ptr >> u) & 1) && c->ta[u].size == 4))
            need |= 1UL << u;
    if ((c->q_in & ~need) == 0)
    {
        c->q_idle = 0;
        return;
    }
    c->q_idle++;
    if (c->q_idle < Q_IDLE || IN_BEGIN(c) || Core31_VbOn(c))
        return;
    c->q_ptr &= need;
    Switch(c, c->q_in & need);
}

/* A vertex from the layout with the units more and four into that of now:
 * the coordinates it did not have are 0, and 1 for q; those the TCL generated
 * so far are worked out for the units fresh, which have four from now on */
static void Convert(struct Core *c, ULONG more, ULONG four, ULONG fresh, const ULONG *src, ULONG *dst)
{
    ULONG xyz[3];
    ULONG v[4];
    ULONG units;
    ULONG one;
    ULONG was;
    ULONG n;
    ULONG k;
    ULONG u;

    one = Q_ONE;
    if (c->cs->swap)
        R2_SWAPI(one);
    for (k = 0; k < 3; k++)
    {
        xyz[k] = src[k];
        if (c->cs->swap)
            R2_SWAPI(xyz[k]);
    }
    n = 4 + c->x_vdw;
    for (k = 0; k < n; k++)
        *dst++ = *src++;
    units = c->units_on;
    for (u = 0; u < CORE_UNITS; u++)
    {
        if (!((units >> u) & 1))
            continue;
        was = 2 + ((more >> u) & 1) + ((four >> u) & 1);
        n = 2 + ((MORE(c) >> u) & 1) + ((FOUR(c) >> u) & 1);
        for (k = 0; k < 4; k++)
            v[k] = (k < was) ? src[k] : (k == 3) ? one : 0UL;
        src += was;
        if (((fresh & c->q_gen) >> u) & 1)
            Generated(c, u, xyz, v);
        for (k = 0; k < n; k++)
            *dst++ = v[k];
    }
}

/* Where the primitive can be cut behind its n vertices (vertex.c Vtx_Split,
 * which has a full packet): how many are drawn, and which the rest needs,
 * CARRY_FIRST the primitive's first */
#define CARRY_FIRST 0xffffffffUL

static ULONG Cut(ULONG prim, ULONG n, ULONG *carry, ULONG *ncarry)
{
    ULONG keep;
    ULONG from;
    ULONG m;

    keep = n;
    from = n;                       /* ... and all from this one on */
    m = 0;
    switch (prim)
    {
        case GL_POINTS:
            break;
        case GL_LINES:
        case GL_TRIANGLES:
        case GL_QUADS:
            keep = Vtx_Whole(prim, n);
            from = keep;
            break;
        case GL_LINE_STRIP:
            keep = Vtx_Whole(prim, n);
            from = (n != 0) ? n - 1 : 0;
            break;
        case GL_LINE_LOOP:
            /* the last line goes with the rest: glEnd closes no loop of one vertex */
            keep = (n >= 3) ? n - 1 : 0;
            from = (n >= 3) ? n - 2 : 0;
            break;
        case GL_TRIANGLE_STRIP:
            if (n < 3)
            {
                keep = from = 0;
                break;
            }
            from = n - 2;
            if (n & 1)
                carry[m++] = n - 2; /* the winding goes on: one triangle of no size */
            break;
        case GL_QUAD_STRIP:
            keep = (n >= 4) ? (n & ~1UL) : 0;
            from = (n >= 4) ? keep - 2 : 0;
            break;
        default:                    /* fan, polygon */
            if (n < 3)
            {
                keep = from = 0;
                break;
            }
            carry[m++] = CARRY_FIRST;
            from = n - 1;
            break;
    }
    while (from < n)
        carry[m++] = from++;
    *ncarry = m;
    return keep;
}

/* The first q of a unit, inside glBegin and glEnd: the packet ends at a
 * place the primitive allows and goes on with four coordinates. 0 where that
 * cannot be, with vertices that would have to be carried over:
 *   - glBegin's vertices are being collected for the vertex blending
 *     (core31.c), whose weights are kept beside them;
 *   - a polygon mode collects them, and edge flags with them by their place
 *     (polymode.c); under a program or shader also where its state and four
 *     coordinates on many units are more than that buffer holds. */
static ULONG Restart(struct Core *c, ULONG units)
{
    const struct CoreSprite *s;
    const ULONG *src;
    ULONG save[4][VERT_MAX];
    ULONG first[VERT_MAX];
    ULONG carry[4];
    ULONG ncarry;
    ULONG keep;
    ULONG prim;
    ULONG more;
    ULONG four;
    ULONG fresh;
    ULONG vd;
    ULONG n;
    ULONG i;
    ULONG k;
    ULONG *p;

    if (c->vbase == NULL)
    {
        Switch(c, units);           /* nothing of this primitive is drawn */
        return 1;
    }
    prim = c->prim;
    n = c->nverts;
    keep = Cut(prim, n, carry, &ncarry);
    if (c->cs->immd == NULL)
    {
        if (ncarry != 0)
            return 0;
        Core31_VbEnd(c);
        Switch(c, units);
        Core31_VbBegin(c, prim);
        return 1;
    }
    vd = c->vtx_dw;
    if (c->pm_on && ((ncarry != 0 && c->pm_nev != 0)
                     || (VProg_Active(c) && c->vp->room + 2 + (vd + 2UL * bits[units & TG_ALL])
                                                              * (CORE_IMMD_VERTS + 1) > CORE_PM_DW)))
        return 0;
    more = MORE(c);
    four = FOUR(c);
    fresh = units & ~c->q_in;
    for (i = 0; i < ncarry; i++)
    {
        src = (carry[i] == CARRY_FIRST) ? CORE_FIRST(c) : c->vbase + carry[i] * vd;
        for (k = 0; k < vd; k++)
            save[i][k] = src[k];
    }
    for (k = 0; k < vd; k++)
        first[k] = CORE_FIRST(c)[k];    /* (glEnd closes a loop with it) */
    (void) R2E_ImmdCloseN(c->cs, keep, c->hwprim | CNTL_BITS);
    if (keep != 0)
    {
        c->stat_prims++;
        c->stat_verts += keep;
    }
    if (c->pm_on)
        (void) c->cs->need(c->cs, 0);   /* a polygon mode's vertices so far go out (polymode.c
                                         * Drain), while the format is theirs */

    /* as at a glBegin from here on */
    c->prim = CORE_NO_PRIM;
    c->vbase = NULL;
    c->vptr = NULL;
    Switch(c, units);
    s = Core31_Sprite(c, 0);
    if (s != NULL && s->flat)
        Sprite_Points(c, prim);
    if (c->vp != NULL && VProg_Prepare(c))
    {
        c->prim = prim;             /* (refused: glBegin would have been) */
        return 1;
    }
    vd = Tex13_Dw(c, c->units_on);
    c->vtx_dw = vd;
    CORE_ROOM(c, 2 + vd * (CORE_IMMD_VERTS + 1));
    Core_Validate(c);
    Hw_VertexFormat(c, c->units_on);
    Core_MarkTextures(c, c->units_on);
    c->prim = prim;
    p = R2E_ImmdOpen(c->cs, vd, CORE_IMMD_VERTS + 1);
    c->vbase = p;
    c->vptr = p;
    c->vlimit = p;                  /* every vertex to Emit's slow branch (vertex.c Open) */
    c->nverts = 0;
    if (p == NULL)
        return 1;
    c->vlimit_lit = p + vd * CORE_IMMD_VERTS;
    for (i = 0; i < ncarry; i++)
        Convert(c, more, four, fresh, save[i], p + i * vd);
    if (n != 0)
        Convert(c, more, four, fresh, first, CORE_FIRST(c));
    c->vptr = p + ncarry * vd;
    c->nverts = ncarry;
    return 1;
}

/* These units get a q. 0: they cannot have one, the caller divides.
 * array: they come out of an array, which needs none of the table's slots */
static ULONG On(struct Core *c, ULONG units, ULONG array)
{
    if (c->q_ask == 0)
        c->q_ask = (core_coord4_slots == NULL || core_coord4_slots(c)) ? 1UL : 2UL;
    if (c->q_ask == 2 && !array)
        return 0;
    units |= c->q_in;
    if (IN_BEGIN(c))
        return Restart(c, units);
    Switch(c, units);
    return 1;
}

/* The current coordinate divided by its q here, as up to 0.77 (a q of about 0
 * carries no perspective: as it is) */
static void Divide(struct Core *c, ULONG u)
{
    float q;
    float f;

    c->q_word = c->cur_qx[u] ^ Q_ONE;
    c->cur_qx[u] = 0;
    q = *(const float *) (const void *) &c->q_word;
    if (q > -1.0e-8f && q < 1.0e-8f)
        return;
    f = c->cur_st[u][0] / q;        /* float locals: SAS/C passes a float expression as a double */
    c->cur_st[u][0] = f;
    f = c->cur_st[u][1] / q;
    c->cur_st[u][1] = f;
    f = c->cur_r[u] / q;
    c->cur_r[u] = f;
}

/* A unit's current coordinate has a q for the first time in a while, or any q
 * on the shared table, also where an array has put the unit in. The vertices
 * before it had none, Restart sends them with 1. */
static void First(struct Core *c, ULONG u)
{
    ULONG x;

    x = c->cur_qx[u];
    c->cur_qx[u] = 0;
    if (On(c, 1UL << u, 0))
        c->cur_qx[u] = x;
    else
    {
        c->cur_qx[u] = x;
        Divide(c, u);
    }
}

void Core_TexCoord4f(struct Core *c, float s, float t, float r, float q)
{
    ULONG x;

    x = R2_FBITS(q) ^ Q_ONE;
    c->cur_st[0][0] = s;
    c->cur_st[0][1] = t;
    c->cur_r[0] = r;
    c->cur_qx[0] = x;
    if (x != 0 && (c->q_ask != 1 || !(c->q_in & 1)))
        First(c, 0);
}

void Core_MultiTexCoord4f(struct Core *c, ULONG unit, float s, float t, float r, float q)
{
    ULONG x;

    unit -= GL_TEXTURE0_ARB;
    if (unit >= CORE_UNITS)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    x = R2_FBITS(q) ^ Q_ONE;
    c->cur_st[unit][0] = s;
    c->cur_st[unit][1] = t;
    c->cur_r[unit] = r;
    c->cur_qx[unit] = x;
    if (x != 0 && (c->q_ask != 1 || !((c->q_in >> unit) & 1)))
        First(c, unit);
}

/* A quadric's vertex (compat.c): glTexCoord2f, whose r is 0 and q 1 */
void Coord4_TexCoord2f(struct Core *c, float s, float t)
{
    c->cur_st[0][0] = s;
    c->cur_st[0][1] = t;
    c->cur_r[0] = 0.0f;
    c->cur_qx[0] = 0;
}

/* glGet's GL_CURRENT_TEXTURE_COORDS (tex13.c) */
void Coord4_Current(struct Core *c, float *v)
{
    ULONG u;

    u = c->active_unit;
    c->q_word = c->cur_qx[u] ^ Q_ONE;
    v[0] = c->cur_st[u][0];
    v[1] = c->cur_st[u][1];
    v[2] = c->cur_r[u];
    v[3] = *(const float *) (const void *) &c->q_word;
}

/* glTexCoordPointer but for one to three floats, which array.c takes itself */
void Coord4_Pointer(struct Core *c, LONG size, ULONG type, LONG stride, const void *p)
{
    struct CoreArray *a;
    ULONG bit;
    ULONG ts;

    if (type == MGL_UBYTE_ARGB || type == MGL_UBYTE_BGRA)
    {
        Core_Error(c, GL_INVALID_ENUM);         /* colour arrays of four only */
        return;
    }
    if (size < 1 || size > 4 || stride < 0)
    {
        Core_Error(c, GL_INVALID_VALUE);
        return;
    }
    ts = TypeSize(type);
    if (ts == 0)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    a = &c->ta[c->client_unit];
    c->lk_valid = 0;
    a->size = (ULONG) size;
    a->type = type;
    a->stride = (ULONG) stride;
    a->ptr = (const UBYTE *) p;
    if (size != 4)
        return;
    bit = 1UL << c->client_unit;
    c->q_ptr |= bit;
    if ((c->q_in & bit) || On(c, bit, 1))
        return;
    /* inside glBegin and glEnd, where no program calls it: without the q */
    c->q_ptr &= ~bit;
    a->size = 3;
    a->stride = (stride != 0) ? (ULONG) stride : 4 * ts;
}

/* --- Around the draws of others --------------------------------------------------------------- */

/* The texture coordinates a vertex program writes a w for: GL divides them
 * by it. Asked only while the vertices have a q: without one w came out as
 * the program made it and was dropped, as it is up to now. */
ULONG Coord4_Outputs(struct Core *c)
{
    const struct CoreVProg *p;
    const ULONG *w;
    ULONG out;
    ULONG i;

    p = c->vp->prog;
    if (p == c->q_prog && p->serial == c->q_serial)
        return c->q_outputs;
    w = (p->lg != NULL) ? p->lg->instr : p->instr;
    out = 0;
    for (i = 0; i < p->ninstr; i++, w += 4)
        if ((w[0] & R2PVS_OUT_CLASS_MASK) == R2PVS_OUT_CLASS_TEXC && (w[0] & R2PVS_OUT_WRITE_W))
            out |= 1UL << ((w[0] & R2PVS_OUT_INDEX_MASK) >> R2PVS_OUT_INDEX_SHIFT);
    c->q_prog = p;
    c->q_serial = p->serial;
    c->q_outputs = out & TG_ALL;
    return c->q_outputs;
}

/* The draw calls while a polygon mode is on (polymode.c), through
 * glArrayElement: the current values back, r and q with them */
struct Kept
{
    float r[CORE_UNITS];
    ULONG qx[CORE_UNITS];
};

static void Keep(const struct Core *c, struct Kept *k)
{
    ULONG u;

    for (u = 0; u < CORE_UNITS; u++)
    {
        k->r[u] = c->cur_r[u];
        k->qx[u] = c->cur_qx[u];
    }
}

static void Back(struct Core *c, const struct Kept *k)
{
    ULONG u;

    for (u = 0; u < CORE_UNITS; u++)
    {
        c->cur_r[u] = k->r[u];
        c->cur_qx[u] = k->qx[u];
    }
}

void Core_DrawElementsX(struct Core *c, ULONG mode, LONG count, ULONG type, const void *idx)
{
    struct Kept k;

    if (c->q_in == 0)
    {
        Core_DrawElementsXBase(c, mode, count, type, idx);
        return;
    }
    Keep(c, &k);
    Core_DrawElementsXBase(c, mode, count, type, idx);
    Back(c, &k);
}

void Core_DrawArraysX(struct Core *c, ULONG mode, LONG first, LONG count)
{
    struct Kept k;

    if (c->q_in == 0)
    {
        Core_DrawArraysXBase(c, mode, first, count);
        return;
    }
    Keep(c, &k);
    Core_DrawArraysXBase(c, mode, first, count);
    Back(c, &k);
}
