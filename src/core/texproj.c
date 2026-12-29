/*
 * texproj.c -- the texture coordinates the TCL computes, and who divides
 * them by q (2026-12-28).
 *
 * GL's texture coordinates are s'/q' and t'/q' of what comes out of the
 * texture matrix, divided at each pixel. The TCL applies the matrix whole,
 * but up to 0.77 the card showed s' and t' as they are for a matrix with a q
 * row of its own (GLBench's state.envmat.q on Hamiller: the identity with 0.6
 * in its last element, or q' = 1 + t). Two registers keep q' from the
 * division, and Mesa's r200 has both set for every 2D texture:
 *
 *   SE_TCL_OUTPUT_VTX_FMT_1  the coordinates that leave the TCL, 3 bits a
 *                            set: 2 here, s and t. 4: s t r q
 *                            (r200_texstate.c 1429)
 *   PP_TXFORMAT_X_u          the coordinate kind: TEXCOORD_NONPROJ here,
 *                            two coordinates. TEXCOORD_PROJ divides by the
 *                            third (1386), which is q while RE_CNTL's STQu_D3D
 *                            is clear, as it is for a 2D texture (1267)
 *
 * They are set for the units that need them, c->q_rows: the TCL's matrix, the
 * texture matrix times the planes, has a q row other than 0 0 0 1. Everything
 * else is sent as before. Not for
 *   - a cube map: three coordinates, a direction, which a q' above 0 does not
 *     turn. Its third is r (STQu_D3D), as Mesa has it;
 *   - a 3D texture: TEXCOORD_VOLUME takes s t r, and there is no kind that
 *     divides three. Mesa does not divide them either;
 *   - a vertex program: what it writes goes out as it was, two coordinates.
 * A texture whose size is no power of two is a 2D texture here.
 *
 * Who sends what: Texgen_Update sees the matrices, and where q_rows changes it
 * sends the kind (Kind) and has the vertex format go out again; Tex13_TexRegs,
 * from EmitTexture, puts the kind to every texture that is bound meanwhile,
 * for which TEX_X_PROJ in tex_x takes the context to ValidateOnce_W;
 * Proj_Format gives those units four coordinates behind Hw_VertexFormat, which
 * asks it while fmt_more is not 0. fmt_more is never 0 while hw_stq_d3d is
 * not: Proj_Format stands in front of Tex13_ReCntl, too. Under a fragment
 * shader the kinds are the shader's (vprog.c FsSend), the four coordinates
 * stay: it reads the q of the matrix with an STQ swizzle.
 *
 * glTexGen for R and Q. The planes are the rows of the TCL's matrix, and up to
 * 0.77 only S's and T's were: glTexGen took R's and Q's without an error and
 * without an effect. The classic projection, a light's or a shadow's picture
 * thrown on the scene, is all four, with or without a texture matrix behind
 * them.
 * Now they are rows 2 and 3 (Generated, Texgen_Update), and a q row they make
 * is divided by as a texture matrix's own. What the TCL cannot do is under
 * Generated.
 *
 * Texgen_Update, a unit's texture matrix and planes as the TCL's matrix, came
 * from texfinal.c, glTexGen from texgen.c. What texgen.c says of the registers
 * holds here.
 *
 * Linked behind everything (Makefile CORE_V31, RGL31_LAST), so that no code
 * moves.
 */

#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "sprite.h"

/* --- Units that divide ----------------------------------------------------------------- */

/* The units that have their q out of the TCL: a q row's, the vertices' own
 * (coord4.c); under a vertex program those it writes a w for, while the
 * vertices have a q */
static ULONG Projected(struct Core *c)
{
    ULONG q;

    q = c->q_rows | c->q_in;
    if (q == 0)
        return 0;
    if (c->vp != NULL && c->vp->active)
        q = (c->q_in != 0) ? Coord4_Outputs(c) : 0UL;
    return q & ~(c->cube_on | c->vol_on);
}

/* EmitTexture's registers for unit u: tex13.c's part and the kind */
void Tex13_TexRegs(struct Core *c, ULONG u, struct CoreTex *t, struct R2Tex *r)
{
    Tex13_TexRegsBase(c, u, t, r);
    if ((Projected(c) & ~c->q_aside) & (1UL << u))
        r->format_x |= R200_TEXCOORD_PROJ;
}

/* Unit u divides now, or no more, and its texture is the same: TXFORMAT_X
 * alone. A unit that is off gets it with its texture, when it goes on. The
 * shadow may be forgotten while the card has the register (a clear, a
 * present): the value is worked out, not taken from there. */
static void Kind(struct Core *c, ULONG u)
{
    struct R2Tex r;
    struct CoreTex *t;

    if (c->vp != NULL && c->vp->fs_active)
        return;                     /* the shader's; FsOff has the textures sent again */
    if (!c->tex_enabled[u] || ((c->cube_on | c->vol_on) & (1UL << u)))
        return;
    t = Core_Texture(c, u);
    if (t == NULL)
        return;
    r.filter = 0;
    r.format = 0;
    r.format_x = R_LOD_BIAS_CORRECTION;
    r.size = 0;
    r.pitch = 0;
    r.multi = 0;
    r.offset = 0;
    Tex13_TexRegs(c, u, t, &r);
    if (c->hw_tex[u][2] == r.format_x)
        return;
    c->hw_tex[u][2] = r.format_x;
    (void) R2E_Reg(c->cs, R_PP_TXFORMAT_X_0 + u * R_PP_TXUNIT_STRIDE, r.format_x);
}

/* Other units have a q row */
static void Rows(struct Core *c, ULONG rows)
{
    ULONG d;
    ULONG u;

    d = c->q_rows ^ rows;
    c->q_rows = rows;
    if ((rows | c->q_in) != 0)
    {
        c->tex_x |= TEX_X_PROJ;
        c->fmt_more = 1;
    }
    else
        c->tex_x &= ~TEX_X_PROJ;
    for (u = 0; d != 0; u++, d >>= 1)
        if (d & 1)
            Kind(c, u);
}

/* SE_TCL_OUTPUT_VTX_FMT_1: two, three for a cube map or a 3D texture, four for
 * a unit that divides. (The vertices' own, SE_VTX_FMT_1, but for a q row and
 * for a q that does not leave the TCL) */
ULONG Proj_Fmt1(struct Core *c, ULONG units)
{
    ULONG f;
    ULONG q;
    ULONG u;

    f = Tex13_Fmt1(c, units);
    if (c->q_in != 0)
        for (u = 0; u < CORE_UNITS; u++)
            if ((units & c->q_in) & (1UL << u))
                f = (f & ~(7UL << (3 * u)))
                  | ((((c->cube_on | c->vol_on) & (1UL << u)) ? 3UL : 2UL) << (3 * u));
    q = Projected(c) & units;
    for (u = 0; q != 0; u++, q >>= 1)
        if (q & 1)
            f = (f & ~(7UL << (3 * u))) | (4UL << (3 * u));
    return f;
}

/* Behind Hw_VertexFormat, which has just sent the vertices' format for the
 * output's too */
void Proj_Format(struct Core *c, ULONG units)
{
    ULONG f;

    if (c->wide_on || c->hw_stq_d3d != 0)
        Tex13_ReCntl(c, units);
    if (c->q_in != 0 || (Projected(c) & units) != 0)
    {
        f = Proj_Fmt1(c, units);
        if (f != Tex13_Fmt1(c, units))
            (void) R2E_Reg(c->cs, R_SE_TCL_OUTPUT_VTX_FMT_1, f);
    }
    c->fmt_more = c->hw_stq_d3d | c->q_rows | c->q_in;
}

/* VProg_Update: a program goes on or off, or it is another one, and what is
 * divided changes with it: the units get their other kind with their
 * textures (the vertex format is marked there) */
void Proj_Program(struct Core *c)
{
    Core_UpdateVnorm(c);
    c->q_prog = NULL;               /* (an object may lie where a deleted one was) */
    c->dirty |= ((c->q_in != 0) ? TG_ALL : c->q_rows) * D_TEX0;
}

/* Point sprites (sprite.c): the rasteriser makes the coordinates of a unit
 * with GL_COORD_REPLACE_ARB, which no matrix sees. Whether a q goes with them
 * is not known: such a unit does not divide during the draw. */
static void Aside(struct Core *c, ULONG units)
{
    ULONG d;
    ULONG u;

    d = c->q_aside ^ units;
    c->q_aside = units;
    for (u = 0; d != 0; u++, d >>= 1)
        if (d & 1)
            Kind(c, u);
}

void Sprite_Points(struct Core *c, ULONG mode)
{
    const struct CoreSprite *s;
    ULONG units;

    Sprite_PointsBase(c, mode);     /* the state is out behind it, flat: with coordinates of its own */
    if ((c->q_rows | c->q_in | c->q_aside) == 0 || IN_BEGIN(c))
        return;
    s = Core31_Sprite(c, 0);
    units = 0;
    if (s != NULL && s->flat)
        units = ((c->q_in != 0) ? TG_ALL : c->q_rows) & (s->sent >> R_PS_GEN_TEX_0_SHIFT);
    Aside(c, units);
}

void Sprite_Post(struct Core *c)
{
    Sprite_PostBase(c);
    if (c->q_aside != 0 && !IN_BEGIN(c))
        Aside(c, 0);
}

/* --- glTexGen, glEnable(GL_TEXTURE_GEN_S ..) ------------------------------------------------ */

#define TG_INPUT_OBJ    8UL
#define TG_INPUT_EYE    9UL
#define TG_INPUT_NORMAL 0xaUL       /* GL_NORMAL_MAP (GL 1.3 phase 1, tex13.c) */
#define TG_INPUT_REFLECT 0xbUL      /* GL_REFLECTION_MAP */
#define TG_INPUT_SPHERE 0xdUL
#define TG_COMP_S       1UL         /* tg_on's bits, too */
#define TG_COMP_T       2UL
#define TG_COMP_R       4UL
#define TG_COMP_Q       8UL

#define PLANE_BYTES     (CORE_UNITS * 16 * sizeof(float))   /* q_plane */

static const float ident[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };

/* What R and Q have more than struct Core's fields for S and T, from the first
 * plane of theirs a program sets (most set none) */
struct CoreTexgen
{
    ULONG q_mode[CORE_UNITS];           /* 0: GL_EYE_LINEAR (R's: tg_r_mode) */
    float obj[CORE_UNITS][2][4];        /* GL_OBJECT_PLANE of R and Q */
    float eye[CORE_UNITS][2][4];        /* GL_EYE_PLANE, in eye coordinates */
};

/* Coordinate k's plane (0 S .. 3 Q) for a linear mode; R's and Q's are 0 0 0 0
 * until they are set */
static const float *Plane(const struct Core *c, ULONG u, ULONG k, ULONG mode)
{
    static const float none[4] = { 0, 0, 0, 0 };

    if (k < 2)
        return (mode == GL_OBJECT_LINEAR) ? c->tg_obj[u][k] : c->tg_eye[u][k];
    if (c->tg_more == NULL)
        return none;
    return (mode == GL_OBJECT_LINEAR) ? c->tg_more->obj[u][k - 2] : c->tg_more->eye[u][k - 2];
}

static ULONG ModeOf(const struct Core *c, ULONG u, ULONG k)
{
    ULONG mode;

    if (k < 2)
        return c->tg_mode[u][k];
    mode = (k == 2) ? c->tg_r_mode[u] : (c->tg_more != NULL) ? c->tg_more->q_mode[u] : 0UL;
    return (mode != 0) ? mode : (ULONG) GL_EYE_LINEAR;
}

/* A unit's texgen mode: that of the first of S, T, R, Q that is on (they share
 * one input) */
static ULONG Mode(const struct Core *c, ULONG u)
{
    ULONG k;

    for (k = 0; k < 3; k++)
        if ((c->tg_on[u] >> k) & 1)
            break;
    return ModeOf(c, u, k);
}

/* The coordinates the TCL generates of those that are on. S and T are, by the
 * unit's mode. R as a part of a reflection or normal map; R and Q by a plane of
 * their own (Mesa r200_validate_texgen; 2026-12-28, stored only before) when
 * the unit's mode is linear and theirs, too. The planes read the texgen input
 * behind COMP: x and y are the position's only where S and T are generated, so
 * a plane of R or Q with an x beside an S of the vertex cannot be done (Mesa
 * falls back to software), nor a plane beside a sphere, reflection or normal
 * map. Such an R or Q is the vertex's, as up to 0.77 */
static ULONG Generated(const struct Core *c, ULONG u, ULONG mode)
{
    const float *p;
    ULONG on;
    ULONG gen;
    ULONG k;

    on = c->tg_on[u];
    gen = on & (TG_COMP_S | TG_COMP_T);
    if (mode == GL_REFLECTION_MAP || mode == GL_NORMAL_MAP)
        return gen | (on & TG_COMP_R);
    if (mode == GL_SPHERE_MAP)
        return gen;
    for (k = 2; k < 4; k++)
    {
        if (!((on >> k) & 1) || ModeOf(c, u, k) != mode)
            continue;
        p = Plane(c, u, k, mode);
        if ((p[0] == 0.0f || (on & TG_COMP_S)) && (p[1] == 0.0f || (on & TG_COMP_T)))
            gen |= 1UL << k;
    }
    return gen;
}

/* Which units take a sphere map (they need normals and the local viewer),
 * and whether any needs the eye position (sphere or eye linear) */
static void Needs(struct Core *c)
{
    ULONG u;
    ULONG m;

    c->tg_sphere = 0;
    c->tg_eyepos = 0;
    for (u = 0; u < CORE_UNITS; u++)
    {
        if (c->tg_on[u] == 0)
            continue;
        m = Mode(c, u);
        if ((c->tg_on[u] & 7) == 0 && Generated(c, u, m) == 0)
            continue;               /* a Q alone that stays the vertex's */
        /* tg_sphere: the units whose coordinates need the normals (and the
         * local viewer): sphere, reflection and normal maps */
        if (m == GL_SPHERE_MAP || m == GL_REFLECTION_MAP || m == GL_NORMAL_MAP)
            c->tg_sphere |= 1UL << u;
        if (m != GL_OBJECT_LINEAR)
            c->tg_eyepos |= 1UL << u;
    }
}

/* A unit whose vertices have a q, S and T by planes: GL divides what the planes
 * make by the vertex's q. The TCL has one vector for both, and a plane's
 * constant takes the q's place in it, its z the r's. Such a unit's planes are
 * worked out at the vertex (coord4.c Generate), by each coordinate's own mode,
 * and the TCL has all four of the vertex. A generated Q leaves none of the
 * vertex's to lose; sphere, reflection and normal maps have no constant. */
void Proj_Own(struct Core *c)
{
    ULONG own;
    ULONG d;
    ULONG m;
    ULONG u;
    ULONG k;

    own = 0;
    for (u = 0; u < CORE_UNITS; u++)
    {
        if (!((c->q_in >> u) & 1) || c->tg_on[u] == 0 || (Generated(c, u, Mode(c, u)) & TG_COMP_Q))
            continue;
        for (k = 0; k < 4; k++)
        {
            m = ModeOf(c, u, k);
            if (((c->tg_on[u] >> k) & 1) && m != GL_OBJECT_LINEAR && m != GL_EYE_LINEAR)
                break;
        }
        if (k == 4)
            own |= 1UL << u;
    }
    if (own != 0 && c->q_plane == NULL)
        c->q_plane = (float *) c->env.alloc(c->env.env, PLANE_BYTES);
    if (c->q_plane == NULL)
        own = 0;                    /* the TCL's, without the q */
    d = own ^ c->q_gen;
    c->q_gen = own;
    if (d == 0)
        return;
    c->tg_look |= d;
    c->dirty |= D_TEXGEN | D_VTXFMT;
}

/* Their planes on the object's x y z 1, with the modelview the draw has */
void Proj_Planes(struct Core *c)
{
    const float *mv;
    const float *p;
    float *r;
    float f;
    ULONG mode;
    ULONG u;
    ULONG k;
    ULONG i;
    ULONG j;

    mv = c->mv[c->mv_top].m;
    for (u = 0; u < CORE_UNITS; u++)
        for (k = 0; k < 4; k++)
        {
            if (!((c->q_gen >> u) & 1) || !((c->tg_on[u] >> k) & 1))
                continue;
            mode = ModeOf(c, u, k);
            p = Plane(c, u, k, mode);
            r = c->q_plane + 16 * u + 4 * k;
            for (i = 0; i < 4; i++)
            {
                f = p[i];
                if (mode != GL_OBJECT_LINEAR)
                    for (f = 0.0f, j = 0; j < 4; j++)
                        f += p[j] * mv[4 * i + j];
                r[i] = f;
            }
        }
}

static void Changed(struct Core *c)
{
    if ((c->q_in | c->q_gen) != 0)
        Proj_Own(c);                /* (GLQuake's light pass sets two planes a surface) */
    Needs(c);
    Core_UpdateVnorm(c);            /* and Core_Extras: x_eye follows tg_eyepos */
    Core_TexmChanged(c);            /* the active unit is looked at again (texfinal.c) */
    c->dirty |= D_VTXFMT | D_MATRIX | D_LIGHT;
}

void Core_TexGenEnable(struct Core *c, ULONG cap, ULONG on)
{
    ULONG bit;
    ULONG u;

    bit = (cap == GL_TEXTURE_GEN_S) ? 1UL : (cap == GL_TEXTURE_GEN_T) ? 2UL
        : (cap == GL_TEXTURE_GEN_R) ? 4UL : 8UL;
    u = c->active_unit;
    if (((c->tg_on[u] & bit) != 0) == (on != 0))
        return;
    c->tg_on[u] ^= bit;
    Changed(c);
}

/* The inverse of a 4 x 4 column-major matrix by Gauss-Jordan; FALSE when
 * it is singular (out is then the identity) */
static BOOL Invert(float *out, const float *m)
{
    float a[4][8];
    float t;
    float f;
    ULONG r, col, k, p;

    for (r = 0; r < 4; r++)
        for (col = 0; col < 4; col++)
        {
            a[r][col] = m[col * 4 + r];
            a[r][col + 4] = (r == col) ? 1.0f : 0.0f;
        }
    for (col = 0; col < 4; col++)
    {
        p = col;
        for (r = col + 1; r < 4; r++)
            if ((a[r][col] < 0.0f ? -a[r][col] : a[r][col]) > (a[p][col] < 0.0f ? -a[p][col] : a[p][col]))
                p = r;
        if (a[p][col] == 0.0f)
        {
            for (k = 0; k < 16; k++)
                out[k] = ident[k];
            return FALSE;
        }
        if (p != col)
            for (k = 0; k < 8; k++)
            {
                t = a[col][k];
                a[col][k] = a[p][k];
                a[p][k] = t;
            }
        f = 1.0f / a[col][col];
        for (k = 0; k < 8; k++)
            a[col][k] *= f;
        for (r = 0; r < 4; r++)
        {
            if (r == col || a[r][col] == 0.0f)
                continue;
            f = a[r][col];
            for (k = 0; k < 8; k++)
                a[r][k] -= f * a[col][k];
        }
    }
    for (r = 0; r < 4; r++)
        for (col = 0; col < 4; col++)
            out[col * 4 + r] = a[r][col + 4];
    return TRUE;
}

static BOOL More(struct Core *c)
{
    if (c->tg_more == NULL)
        c->tg_more = (struct CoreTexgen *) c->env.alloc(c->env.env, sizeof(struct CoreTexgen));
    if (c->tg_more != NULL)
        return TRUE;
    Core_Error(c, GL_OUT_OF_MEMORY);
    return FALSE;
}

/* Core_Free's call: a context's end */
void Compat_Free(struct Core *c)
{
    if (c->tg_more != NULL)
        c->env.free(c->env.env, c->tg_more, sizeof(struct CoreTexgen));
    c->tg_more = NULL;
    if (c->q_plane != NULL)
        c->env.free(c->env.env, c->q_plane, PLANE_BYTES);
    c->q_plane = NULL;
    Compat_FreeBase(c);
}

/* A rectangle of the library's own (rgl31.c PxBegin): it turns unit 0's S and T
 * off, and a Q by its plane would divide the picture's coordinates. In the
 * answer it is 8, above the bits of vpaside.c */
static void UnitQ(struct Core *c, ULONG on)
{
    ULONG u;

    u = c->active_unit;
    c->active_unit = 0;
    Core_TexGenEnable(c, GL_TEXTURE_GEN_Q, on);
    c->active_unit = u;
}

ULONG VProg_Aside(struct Core *c)
{
    ULONG q;

    q = c->tg_on[0] & TG_COMP_Q;
    if (q)
        UnitQ(c, 0);
    c->q_kept = c->cur_qx[0];       /* the program's current q: its rectangle has 1 (coord4.c) */
    c->cur_qx[0] = 0;
    return VProg_AsideBase(c) | q;
}

void VProg_AsideEnd(struct Core *c, ULONG was)
{
    if (was & TG_COMP_Q)
        UnitQ(c, 1);
    c->cur_qx[0] = c->q_kept;
    VProg_AsideEndBase(c, was & ~TG_COMP_Q);
}

void Core_TexGenfv(struct Core *c, ULONG coord, ULONG pname, const float *v, ULONG n)
{
    ULONG u;
    ULONG k;
    ULONG mode;
    float *p;
    float inv[16];

    if (IN_BEGIN(c))
    {
        Core_Error(c, GL_INVALID_OPERATION);
        return;
    }
    if ((coord != GL_S && coord != GL_T && coord != GL_R && coord != GL_Q) || v == NULL)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    u = c->active_unit;
    k = (coord == GL_S) ? 0 : (coord == GL_T) ? 1 : (coord == GL_R) ? 2 : 3;
    if (pname == GL_TEXTURE_GEN_MODE)
    {
        mode = (ULONG) v[0];
        if (mode != GL_OBJECT_LINEAR && mode != GL_EYE_LINEAR && mode != GL_REFLECTION_MAP
            && mode != GL_NORMAL_MAP && (mode != GL_SPHERE_MAP || coord == GL_Q))
        {
            Core_Error(c, GL_INVALID_ENUM);
            return;
        }
        if (k < 2)
            c->tg_mode[u][k] = mode;
        else if (k == 2)
            c->tg_r_mode[u] = mode;
        else if (ModeOf(c, u, 3) != mode)
        {
            if (!More(c))
                return;
            c->tg_more->q_mode[u] = mode;
        }
    }
    else
    {
        if ((pname != GL_OBJECT_PLANE && pname != GL_EYE_PLANE) || n < 4)
        {
            Core_Error(c, GL_INVALID_ENUM);
            return;
        }
        if (k >= 2 && !More(c))
            return;
        if (pname == GL_OBJECT_PLANE)
        {
            p = (k < 2) ? c->tg_obj[u][k] : c->tg_more->obj[u][k - 2];
            for (n = 0; n < 4; n++)
                p[n] = v[n];
        }
        else
        {
            /* GL: the plane times the inverse of the modelview of the call */
            p = (k < 2) ? c->tg_eye[u][k] : c->tg_more->eye[u][k - 2];
            (void) Invert(inv, c->mv[c->mv_top].m);
            for (n = 0; n < 4; n++)
                p[n] = v[0] * inv[n * 4 + 0] + v[1] * inv[n * 4 + 1]
                     + v[2] * inv[n * 4 + 2] + v[3] * inv[n * 4 + 3];
        }
    }
    Changed(c);
}

void Core_TexGeni(struct Core *c, ULONG coord, ULONG pname, ULONG param)
{
    float f;

    if (pname != GL_TEXTURE_GEN_MODE)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    f = (float) param;
    Core_TexGenfv(c, coord, pname, &f, 1);
}

/* --- Texture coordinate generation and texture matrices --------------------------------- */

static BOOL IsIdentity(const float *m)
{
    const ULONG *a;
    const ULONG *b;
    ULONG i;

    a = (const ULONG *) (const void *) m;
    b = (const ULONG *) (const void *) ident;
    for (i = 0; i < 16; i++)
        if (a[i] != b[i])
            return FALSE;
    return TRUE;
}

/* Unit u's matrix (column-major) into the TCL: the rows from the first that
 * is not the card's to the last. Back: the unit's bit, if its q row is not
 * 0 0 0 1 (a -0 is a 0) */
static ULONG SendRows(struct Core *c, ULONG u, const float *m)
{
    const ULONG *b;
    ULONG *h;
    ULONG first;
    ULONG n;
    ULONG r;

    b = (const ULONG *) (const void *) m;
    h = c->hw_tm[u];
    first = 0;
    n = 0;                          /* rows to send, from first on */
    if (!((c->tg_known >> u) & 1))
        n = 4;
    for (r = 0; r < 4; r++)
    {
        if (h[0] != b[0] || h[1] != b[4] || h[2] != b[8] || h[3] != b[12])
        {
            h[0] = b[0];
            h[1] = b[4];
            h[2] = b[8];
            h[3] = b[12];
            if (n == 0)
                first = r;
            if (n < r + 1 - first)
                n = r + 1 - first;
        }
        h += 4;
        b++;
    }
    if (n != 0)
    {
        c->tg_known |= 1UL << u;
        (void) R2E_Vectors(c->cs, R_VS_MATRIX_3_TEX0 + 4 * u + first, 4 * n, &c->hw_tm[u][4 * first]);
    }
    /* h: behind the last row */
    if ((h[-4] | h[-3] | h[-2] | (h[-1] ^ 0x3f800000UL)) == 0)
        return 0;
    return ((((h[-4] | h[-3] | h[-2]) & 0x7fffffffUL) | (h[-1] ^ 0x3f800000UL)) != 0) ? 1UL << u : 0UL;
}

/* D_TEXGEN: TEX_PROC_CTL and the matrices for the units in tg_look; the others
 * stand as they went out. 1 when the units the TCL computes are others, or
 * those that divide by q: the vertex format goes out again */
ULONG Texgen_Update(struct Core *c)
{
    float m[16];
    float pl[16];
    const float *tm;
    const float *p;
    ULONG look;
    ULONG comp;
    ULONG units;
    ULONG input;
    ULONG sh;
    ULONG u;
    ULONG i;
    ULONG k;
    ULONG mode;
    ULONG gen;
    ULONG need;
    ULONG old;
    ULONG rows;
    ULONG on;
    ULONG v[5];

    look = c->tg_look;
    c->tg_look = 0;                 /* (a buffer's end in here comes with D_INIT: Texgen_Forget) */
#ifdef RGL_PROBES
    if (Texgen_FixUnits)
        look = TG_ALL;
#endif
    comp = c->hw_tg[0];
    units = c->hw_tg[2];
    input = c->hw_tg[3];
    rows = c->q_rows & ~look;
    for (u = 0; look != 0; u++, look >>= 1)
    {
        if (!(look & 1))
            continue;
        /* the vertex's own coordinates, as they come */
        sh = 4 * u;
        comp |= 0xfUL << sh;
        units &= ~(0x101UL << u);
        input = (input & ~(0xfUL << sh)) | (u << sh);
#ifdef RGL_PROBES
        if (Texgen_FixUnits && !(Core_UnitsOn(c) & (1UL << u)))
            continue;               /* RadeonGLTexgenFix: a disabled unit */
#endif
        tm = c->texm[u][c->tex_top[u]].m;
        gen = 0;
        mode = 0;
        on = ((c->q_gen >> u) & 1) ? 0UL : c->tg_on[u];     /* (Proj_Own) */
        if (on != 0)
        {
            mode = Mode(c, u);
            gen = Generated(c, u, mode);
        }
        if (gen != 0 || (on & 7) != 0)
        {
            input &= ~(0xfUL << sh);
            /* the components passed through: all that are not generated (the
             * linear modes take z and w from the position below, where a
             * plane reads them) */
            comp &= ~(gen << sh);
            units |= 1UL << u;
            if (mode == GL_SPHERE_MAP)
                input |= TG_INPUT_SPHERE << sh;
            else if (mode == GL_NORMAL_MAP)
                input |= TG_INPUT_NORMAL << sh;
            else if (mode == GL_REFLECTION_MAP)
            {
                /* the TCL's vector as it comes, lit or not. Mesa r200 negates
                 * it with lighting on ("pretty weird, must only negate when
                 * lighting is enabled?"); 0.22 did too, and a lit ball showed
                 * the cube upside down (GLBench, 2026-11-29). MEASURED on
                 * Hamiller (GLLight, local viewer on as here): unlit and lit
                 * both read +Y, +X, +Z where GL says so; with the negation
                 * lit read -Y, -X, -Z */
                input |= TG_INPUT_REFLECT << sh;
            }
            else
            {
                input |= ((mode == GL_OBJECT_LINEAR) ? TG_INPUT_OBJ : TG_INPUT_EYE) << sh;
                /* the planes as the matrix's rows (Mesa set_texgen_matrix),
                 * the identity's where a coordinate is not generated.
                 * The input's z and w from the position wherever a generated
                 * plane reads them (Mesa r200_need_dis_texgen). R's output is
                 * then 0, GL's default r (the vertex's own r is lost, as in
                 * Mesa, which gives the position's z); Q's the position's w,
                 * 1. Only S or T generated, with the other's axis in its
                 * plane, cannot be done this way (Mesa falls back to software
                 * there): that axis stays the vertex's coordinate. */
                need = 0;
                for (k = 0; k < 4; k++)
                {
                    p = ident + 4 * k;
                    if ((gen >> k) & 1)
                    {
                        p = Plane(c, u, k, mode);
                        if (p[2] != 0.0f)
                            need |= TG_COMP_R;
                        if (p[3] != 0.0f)
                            need |= TG_COMP_Q;
                    }
                    for (i = 0; i < 4; i++)
                        pl[i * 4 + k] = p[i];
                }
                comp &= ~(need << sh);
                if (need & ~gen & TG_COMP_R)
                    pl[2 * 4 + 2] = 0.0f;
                units |= 0x100UL << u;
                if (!IsIdentity(tm))
                {
                    Mat_Mul(m, tm, pl);
                    tm = m;
                }
                else
                    tm = pl;
                rows |= SendRows(c, u, tm);
                continue;
            }
        }
        if (!IsIdentity(tm))
        {
            units |= 0x101UL << u;
            rows |= SendRows(c, u, tm);
        }
    }
    if (comp != c->hw_tg[0] || units != c->hw_tg[2] || input != c->hw_tg[3])
    {
        v[0] = c->hw_tg[0] = comp;
        v[1] = c->hw_tg[1];         /* each unit's own set */
        v[2] = c->hw_tg[2] = units;
        v[3] = c->hw_tg[3] = input;
        v[4] = c->hw_tg[4];
        R2E_Regs(c->cs, R_SE_TCL_TEX_PROC_CTL_2, 5, v);
    }
    old = c->tcl_tex;
    c->tcl_tex = units & TG_ALL;
    if (rows != c->q_rows)
    {
        Rows(c, rows);
        return 1;                               /* the output's coordinates change */
    }
    return (old != c->tcl_tex) ? 1UL : 0UL;     /* the vertex format's COMP_SEL changes */
}
