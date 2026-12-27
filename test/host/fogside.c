/*
 * fogside.c -- the fog's group beside the one it replaced (2026-12-27).
 * src/core/fogfinal.c remembers the words it sends; until then it computed
 * each of them every time. That module is kept here as Ref_*, and this file
 * stands in for core_fogfinal.o in a host test (test_fogsame.c; any other one
 * links with it as well): fogside_mode says which of the two the core calls,
 * or both, one after the other from the same state, with their dwords and the
 * state they leave compared at each call.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define Fog_Emit   New_Emit
#define Fog_Lead   New_Lead
#define Fog_Forget New_Forget
#include "../../src/core/fogfinal.c"
#undef Fog_Emit
#undef Fog_Lead
#undef Fog_Forget
#include "fogside.h"

ULONG fogside_mode = FOGSIDE_BOTH;
ULONG fogside_calls;
ULONG fogside_sent;
ULONG fogside_near;

/* --- fogfinal.c as it was ---------------------------------------------------- */

/* PP_FOG_COLOR for the program's colour */
static ULONG Ref_FogColor(struct Core *c)
{
    return (Core_Unit255(c->fog_color[0]) << 16) | (Core_Unit255(c->fog_color[1]) << 8)
         | Core_Unit255(c->fog_color[2]) | FOG_USE_SPEC_ALPHA;
}

/* PP_MISC: the alpha test's reference and function, as hwvalid.h (D_ALPHA) */
static ULONG Ref_Misc(struct Core *c)
{
    return Core_Unit255(c->alpha_ref) | (Hw_DepthFunc(c->alpha_func) << R_ALPHA_TEST_SHIFT);
}

/* PP_MISC and PP_FOG_COLOR, neighbours: one packet */
static void Ref_Pair(struct Core *c, ULONG col)
{
    ULONG v[2];

    v[0] = Ref_Misc(c);
    v[1] = col;
    R2E_Regs(c->cs, R_PP_MISC, 2, v);
}

/* PP_CNTL as the state block just wrote it, or as a fragment shader's image
 * left it (FsSend keeps the shadow) */
static void Ref_Cntl(struct Core *c)
{
    if (c->hw_ppcntl != 0xffffffffUL)       /* (forgotten: the tests' no_shadow only) */
        R2E_Reg(c->cs, R_PP_CNTL, c->hw_ppcntl);
}

static void Ref_Forget(struct Core *c)
{
    ULONG had;

    had = c->hw_fog[0];
    Fog_ForgetBase(c);
    if (had != NO_FOG)
        c->hw_fog[0] = 0;
}

static void Ref_Emit(struct Core *c)
{
    ULONG had;
    ULONG col;

    had = c->hw_fog[0];
    if (c->enables & EN_FOG)
    {
        col = Ref_FogColor(c);
        c->hw_fog[0] = col;
        Fog_EmitBase(c);
        if (col == had)
            return;
    }
    else
    {
        Fog_EmitBase(c);
        if (had == NO_FOG)
            return;
        col = Ref_FogColor(c);
        c->hw_fog[0] = NO_FOG;
    }
    Ref_Pair(c, col);
    Ref_Cntl(c);
}

static void Ref_Lead(struct Core *c)
{
    Ref_Pair(c, Ref_FogColor(c));
    c->hw_fog[0] = NO_FOG;
    c->dirty |= D_FOG;
}

/* --- both ---------------------------------------------------------------------- */

/* the old one first, into a buffer of its own; then the context as it was, and
 * the module. (The sprites' state beside the context, sprite.c, takes the same
 * value twice.) */
static void Side(struct Core *c, void (*ref)(struct Core *), void (*now)(struct Core *), const char *what)
{
    static struct Core before, after;
    static struct R2Cs cs;
    static ULONG buf[256];
    struct R2Cs *own;
    ULONG *from;
    ULONG n, bad;

    fogside_calls++;
    own = c->cs;
    if (fogside_mode != FOGSIDE_BOTH || own == NULL)
    {
        (*(fogside_mode == FOGSIDE_REF ? ref : now))(c);
        return;
    }
    if (own->end - own->ptr < 64)
        fogside_near++;                 /* the buffer may go in the middle: not the same places then */
    R2Cs_InitBuffer(&cs, buf, sizeof(buf) / 4, own->swap);
    cs.error = own->error;
    before = *c;
    c->cs = &cs;
    (*ref)(c);
    after = *c;
    after.cs = own;
    *c = before;
    from = own->ptr;
    n = (own->end - from < 64);
    (*now)(c);
    if (n)
        return;
    n = (ULONG) (cs.ptr - buf);
    fogside_sent += n;
    after.fog_last = c->fog_last;
    if (own == &c->pm_cs)
        after.pm_cs = c->pm_cs;         /* glPolygonMode's stream lies in the context */
    bad = memcmp(&after, c, sizeof(after)) != 0;
    if ((ULONG) (own->ptr - from) != n || memcmp(from, buf, n * 4) != 0 || bad)
    {
        printf("FAIL fogside %s, call %lu: %lu dwords, the old one's %lu%s\n", what, (unsigned long) fogside_calls,
               (unsigned long) (own->ptr - from), (unsigned long) n, bad ? "; another state behind it" : "");
        exit(20);
    }
}

void Fog_Emit(struct Core *c)   { Side(c, Ref_Emit, New_Emit, "Fog_Emit"); }
void Fog_Lead(struct Core *c)   { Side(c, Ref_Lead, New_Lead, "Fog_Lead"); }
void Fog_Forget(struct Core *c) { Side(c, Ref_Forget, New_Forget, "Fog_Forget"); }
