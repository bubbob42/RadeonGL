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
 * Texgen_Update, a unit's texture matrix and planes as the TCL's matrix, came
 * from texfinal.c. What texgen.c says of the registers holds here.
 *
 * Linked behind everything (Makefile CORE_V31, RGL31_LAST), so that no code
 * moves.
 */

#include "core.h"
#include "coreint.h"
#include "r200reg.h"
#include "sprite.h"

/* --- Units that divide ----------------------------------------------------------------- */

/* The units that have their q out of the TCL */
static ULONG Projected(const struct Core *c)
{
    if (c->q_rows == 0 || (c->vp != NULL && c->vp->active))
        return 0;
    return c->q_rows & ~(c->cube_on | c->vol_on);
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
    if (rows != 0)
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

/* SE_TCL_OUTPUT_VTX_FMT_1: as the vertices have them (SE_VTX_FMT_1), but four
 * for a unit with a q row */
ULONG Proj_Fmt1(struct Core *c, ULONG units)
{
    ULONG f;
    ULONG q;
    ULONG u;

    f = Tex13_Fmt1(c, units);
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
    if (c->wide_on || c->hw_stq_d3d != 0)
        Tex13_ReCntl(c, units);
    if ((Projected(c) & units) != 0)
        (void) R2E_Reg(c->cs, R_SE_TCL_OUTPUT_VTX_FMT_1, Proj_Fmt1(c, units));
    c->fmt_more = c->hw_stq_d3d | c->q_rows;
}

/* VProg_Update: a program goes on or off, and what it writes nobody divides:
 * the units with a q row get their other kind with their textures (the
 * vertex format is marked there) */
void Proj_Program(struct Core *c)
{
    Core_UpdateVnorm(c);
    c->dirty |= c->q_rows * D_TEX0;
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
    if ((c->q_rows | c->q_aside) == 0 || IN_BEGIN(c))
        return;
    s = Core31_Sprite(c, 0);
    units = 0;
    if (s != NULL && s->flat)
        units = c->q_rows & (s->sent >> R_PS_GEN_TEX_0_SHIFT) & TG_ALL;
    Aside(c, units);
}

void Sprite_Post(struct Core *c)
{
    Sprite_PostBase(c);
    if (c->q_aside != 0 && !IN_BEGIN(c))
        Aside(c, 0);
}

/* --- Texture coordinate generation and texture matrices --------------------------------- */

#define TG_INPUT_OBJ    8UL
#define TG_INPUT_EYE    9UL
#define TG_INPUT_NORMAL 0xaUL       /* GL_NORMAL_MAP (GL 1.3 phase 1, tex13.c) */
#define TG_INPUT_REFLECT 0xbUL      /* GL_REFLECTION_MAP */
#define TG_INPUT_SPHERE 0xdUL
#define TG_COMP_S       1UL
#define TG_COMP_T       2UL
#define TG_COMP_R       4UL
#define TG_COMP_Q       8UL
#define TG_ON_R         4UL         /* tg_on: S 1, T 2, R 4, Q 8 (Q stored only) */

static const float ident[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };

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
    const float *s;
    const float *t;
    ULONG look;
    ULONG comp;
    ULONG units;
    ULONG input;
    ULONG sh;
    ULONG u;
    ULONG i;
    ULONG mode;
    ULONG need;
    ULONG old;
    ULONG rows;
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
        if ((c->tg_on[u] & 7) != 0)
        {
            mode = TEXGEN_MODE(c, u);
            input &= ~(0xfUL << sh);
            /* the components passed through: Q always, R unless a reflection
             * or normal map generates it (the linear modes take z and w from
             * the position below, where a plane reads them) */
            comp &= ~(0xfUL << sh);
            comp |= (TG_COMP_Q | ((c->tg_on[u] & 1) ? 0 : TG_COMP_S) | ((c->tg_on[u] & 2) ? 0 : TG_COMP_T)
                     | (((c->tg_on[u] & TG_ON_R) && (mode == GL_REFLECTION_MAP || mode == GL_NORMAL_MAP))
                        ? 0 : TG_COMP_R)) << sh;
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
                 * S and T from the planes when generated, else the identity */
                s = (mode == GL_OBJECT_LINEAR) ? c->tg_obj[u][0] : c->tg_eye[u][0];
                t = (mode == GL_OBJECT_LINEAR) ? c->tg_obj[u][1] : c->tg_eye[u][1];
                if (!(c->tg_on[u] & 1))
                    s = ident;
                if (!(c->tg_on[u] & 2))
                    t = ident + 4;
                /* the input's z and w from the position wherever a generated
                 * plane reads them (Mesa r200_need_dis_texgen). R's output is
                 * then 0, GL's default r (the vertex's own r is lost, as in
                 * Mesa, which gives the position's z); Q's the position's w,
                 * 1. Only S or T generated, with the other's axis in its
                 * plane, cannot be done this way (Mesa falls back to software
                 * there): that axis stays the vertex's coordinate. */
                need = 0;
                if (((c->tg_on[u] & 1) && s[2] != 0.0f) || ((c->tg_on[u] & 2) && t[2] != 0.0f))
                    need |= TG_COMP_R;
                if (((c->tg_on[u] & 1) && s[3] != 0.0f) || ((c->tg_on[u] & 2) && t[3] != 0.0f))
                    need |= TG_COMP_Q;
                comp &= ~(need << sh);
                for (i = 0; i < 4; i++)
                {
                    pl[i * 4 + 0] = s[i];
                    pl[i * 4 + 1] = t[i];
                    pl[i * 4 + 2] = (need & TG_COMP_R) ? 0.0f : ident[8 + i];
                    pl[i * 4 + 3] = ident[12 + i];
                }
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
