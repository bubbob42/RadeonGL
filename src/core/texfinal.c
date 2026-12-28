/*
 * texfinal.c -- the texture environment's rare ways and its colours, a new
 * colour alone, a new texture matrix alone (2026-12-28).
 *
 * The rule for GL_TEXTURE_ENV_COLOR, unit u's in PP_TFACTOR_u:
 *
 *   c->hw_tfs[u] == c->tf_color[u] only if the card's PP_TFACTOR_u is that.
 *
 * So whoever writes the register says so in hw_tfs (Colors here, the combiner
 * in tex13.c, Core_CombExtra, a fragment shader's constants in vprog.c), and
 * where the registers are lost (D_INIT: Texgen_Forget) or the colour is new
 * hw_tfs gets the complement. Up to 0.77 it was tex13.c's alone:
 * Core_CombExtra sent GL_BLEND's constant without a word, so a unit that went
 * to GL_COMBINE with the colour of its last GL_COMBINE drew with GL_BLEND's;
 * after the card's state was lost a colour could stay away; and a shader left
 * the shadow 0xffffffff, which is white too.
 *
 * A new colour alone: GLQuake's light pass (gl_dlightpass 1) draws every lit
 * surface again with a new constant colour on unit 0. The colour marked
 * D_COMBINE and forgot the combiner stage, so each of these draws worked out
 * the blend words of every unit again and sent the stage with them. MEASURED
 * on Hamiller (0.77, demo3, 21,900 such draws): 1.58 s in tex13.c and 0.42 s
 * in compat.c, whose Core_TexEnvfv turned each component into its byte twice
 * and divided four times for a copy nothing read. Now the colour has a dirty
 * bit of its own, D_TFACTOR, and PP_TFACTOR_n goes out alone, one register.
 * The combiner looks at hw_tfs whenever it runs (D_COMBINE: a unit switched,
 * another texture, another environment), for the units it runs for; D_TFACTOR
 * is for the draws where nothing of that changed. It is no part of D_ALL:
 * after D_INIT the combiner sends the colours.
 *
 * While a fragment shader runs, PP_TFACTOR_n are its constants: a colour marks
 * nothing then (the rare part of a state block ends in VProg_Rare, which sends
 * a running shader whole). It stays unequal, and the combiner sends it when
 * the shader goes off (vprog.c FsOff marks D_COMBINE).
 *
 * A new texture matrix alone (the light pass loads one before each draw too):
 * any change marked D_TEXGEN, and Texgen_Update (texgen.c up to 0.77) worked
 * out all six units and sent a matrix whole when one element had changed.
 * Now c->tg_look has a bit for each unit whose matrix or texgen changed since
 * Texgen_Update last ran, set where that happens (Core_TexmChanged from
 * matrix.c, texgen.c's calls), and hw_tm is the card's matrix by rows, as
 * bits: only those units are worked out, and from the first row that differs
 * to the last goes out, one packet. c->tg_known has a bit for each unit whose
 * rows hw_tm really has. Where the card's copies are lost both start afresh
 * (Texgen_Forget; ForgetFixedVectors in vpfinal.c, after a vertex program).
 *
 * Hw_Rare came from light.c with this: the rare part of the state block, for
 * D_TFACTOR too. ValidateOnce's test for it names one bit more, the same
 * instruction, so a draw without any of them runs what it ran.
 *
 * Linked behind everything (Makefile CORE_V31), so that no code moves.
 */

#include "core.h"
#include "coreint.h"
#include "r200reg.h"

/* What Core_TexEnvi (state.c) does not take itself: every mode while a unit
 * is in GL_COMBINE, and what is no GL 1.1 mode.
 *
 * A unit that goes from GL_COMBINE to a GL 1.1 mode can change which stages
 * the combiner has: tex13.c packs the units that are on into stages 0.. (its
 * Tex13_PpCntl too), the GL 1.1 combiner gives unit 1 stage 1, with stage 0
 * passing the colour on. With unit 1 on alone these differ. Core_TexEnvi took
 * the unit out of comb_x and marked D_COMBINE alone up to 0.77: the stages
 * went out for the one way while PP_CNTL kept the other's, and the unit's
 * texture was not in the picture until something else sent PP_CNTL (GLBench's
 * state.envmat.steps on Hamiller). The way there, GL_COMBINE in tex13.c,
 * always marked both, and so does whatever switches a unit (DIRTY_UNIT). */
void Core_TexEnvRare(struct Core *c, ULONG target, ULONG pname, LONG param)
{
    ULONG u;
    ULONG bit;

    if (target != GL_TEXTURE_ENV || pname != GL_TEXTURE_ENV_MODE
        || ((ULONG) param != GL_MODULATE && (ULONG) param != GL_REPLACE
            && (ULONG) param != GL_DECAL && (ULONG) param != GL_BLEND
            && (ULONG) param != GL_ADD))
    {
        Tex13_TexEnvi(c, target, pname, param);     /* GL_COMBINE and its values (tex13.c) */
        return;
    }
    u = c->active_unit;
    if (c->tex_env[u] == (ULONG) param)
        return;
    c->tex_env[u] = (ULONG) param;
    c->dirty |= D_COMBINE;
    bit = 1UL << u;
    if ((c->comb_x & bit) != 0)
    {
        c->comb_x ^= bit;
        c->dirty |= D_PPCNTL;
    }
}

/* --- GL_TEXTURE_ENV_COLOR ------------------------------------------------------------- */

void Core_TexEnvfv(struct Core *c, ULONG target, ULONG pname, const float *v)
{
    const float *p;
    float x;
    ULONG col;
    ULONG b;
    ULONG i;
    ULONG u;
    LONG n;

    if (v == NULL)
    {
        Core_Error(c, GL_INVALID_ENUM);
        return;
    }
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_COLOR)
    {
        /* A R G B, each as Core_Unit255 has it. The bits tell 0 and 1, what is
         * outside and a NaN (0) without the FPU; the compare is Core_Floor's:
         * right whichever way the compiler converts */
        col = 0;
        p = v + 3;
        for (i = 0; i < 4; i++)
        {
            b = R2_FBITS(*p);
            if (b >= 0x3f800000UL)
                b = (b <= 0x7f800000UL) ? 255UL : 0UL;
            else if (b != 0)
            {
                x = *p * 255.0f + 0.5f;
                n = (LONG) x;
                if ((float) n > x)
                    n--;
                b = (ULONG) n;
            }
            col = (col << 8) | b;
            p = v + i;
        }
        u = c->active_unit;
        if (col == c->tf_color[u])
            return;
        c->tf_color[u] = col;
        c->hw_tfs[u] = ~col;            /* not on the card */
        if (c->vp == NULL || !c->vp->fs_active)
            c->dirty |= D_TFACTOR;
        return;
    }
    if (target == GL_TEXTURE_ENV && pname == GL_TEXTURE_ENV_MODE)
    {
        Core_TexEnvi(c, target, pname, Core_Floor(v[0] + 0.5f));
        return;
    }
    Tex13_TexEnvfv(c, target, pname, v);    /* the combiner's, the LOD bias (tex13.c) */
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

/* The active unit's texture matrix changed (matrix.c) */
void Core_TexmChanged(struct Core *c)
{
    c->dirty |= D_TEXGEN;           /* the TCL applies it */
    c->tg_look |= 1UL << c->active_unit;
}

/* D_INIT: the texgen registers as R2E_TclDefaults leaves them; the matrices
 * and the environment colours unknown */
void Texgen_Forget(struct Core *c)
{
    ULONG u;

    c->hw_tg[0] = 0x00ffffffUL;
    c->hw_tg[1] = 0x00543210UL;
    c->hw_tg[2] = 0;
    c->hw_tg[3] = 0x00543210UL;
    c->hw_tg[4] = 0;
    c->tg_known = 0;
    c->tg_look = TG_ALL;
    for (u = 0; u < CORE_UNITS; u++)
        c->hw_tfs[u] = ~c->tf_color[u];
}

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

/* --- An environment colour alone -------------------------------------------------------- */

/* D_TFACTOR: the new colours of the units that are on. One that is off gets
 * its colour with its stage, when it is switched on (D_COMBINE) */
static void Colors(struct Core *c)
{
    ULONG u;

    if (c->vp != NULL && c->vp->fs_active)
        return;
    for (u = 0; u < CORE_UNITS; u++)
        if (c->hw_tfs[u] != c->tf_color[u] && c->tex_enabled[u])
        {
            c->hw_tfs[u] = c->tf_color[u];
            (void) R2E_Reg(c->cs, R_PP_TFACTOR_0 + R_PP_TFACTOR_STRIDE * u, c->tf_color[u]);
        }
}

/* --- The rare part of the state block --------------------------------------------------- */

ULONG Hw_Rare(struct Core *c, ULONG d)
{
    if (d & D_TFACTOR)
        Colors(c);
    if (d & D_LIGHT)
        Light_Emit(c);
    if ((d & D_TEXGEN) && Texgen_Update(c))
    {
        Core_Extras(c);
        d |= D_VTXFMT;              /* COMP_SEL names the units the TCL computes */
    }
    if (d & D_FOG)
        Fog_Emit(c);
#ifdef RGL_FOGPROBE
    if ((d & D_FOG) && R2E_FogPend && (R2E_FogProbe & FOGP_FIX) && c->hw_ppcntl != 0xffffffffUL)
    {
        R2E_Reg(c->cs, R_WAIT_UNTIL, R_WAIT_3D_IDLE);
        R2E_Reg(c->cs, R_PP_CNTL, c->hw_ppcntl);
        R2E_FogExtra += 2;
    }
#endif
    if (c->vp != NULL)
        d = VProg_Rare(c, d);       /* r200shaders: a running program back after a rebase (vprog.c) */
    return d;
}
