/*
 * texproj.c -- the texture coordinates the TCL computes (2026-12-28):
 * Texgen_Update, a unit's texture matrix and planes as the TCL's matrix,
 * from texfinal.c. What texgen.c says of the registers holds here.
 *
 * Linked behind everything (Makefile CORE_V31, RGL31_LAST), so that no code
 * moves.
 */

#include "core.h"
#include "coreint.h"
#include "r200reg.h"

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
 * is not the card's to the last */
static void SendRows(struct Core *c, ULONG u, const float *m)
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
    if (n == 0)
        return;
    c->tg_known |= 1UL << u;
    (void) R2E_Vectors(c->cs, R_VS_MATRIX_3_TEX0 + 4 * u + first, 4 * n, &c->hw_tm[u][4 * first]);
}

/* D_TEXGEN: TEX_PROC_CTL and the matrices for the units in tg_look; the others
 * stand as they went out. 1 when the units the TCL computes are others */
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
                SendRows(c, u, tm);
                continue;
            }
        }
        if (!IsIdentity(tm))
        {
            units |= 0x101UL << u;
            SendRows(c, u, tm);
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
    return (old != c->tcl_tex) ? 1UL : 0UL;     /* the vertex format's COMP_SEL changes */
}
